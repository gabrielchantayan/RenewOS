/* SPDX-License-Identifier: GPL-3.0-only */
#include "catalog.h"
#include "catalog_status.h"
#include "../hal/renewos/player.h"
#include "osos-2.0.5.h"
#include "rv_libc.h"

/* library.db is an optional read-only seed for the original numbered covers.
 * Alternate two snapshots so a failed replacement leaves a mountable RDB1.
 * Neither the Apple database nor the scanner's index is opened for writing. */
#define SEED "library.db"
static const char *const catalogs[] = {"catalog.db", "catalog.bak"};
enum { SNAPSHOT_SLOTS = sizeof catalogs / sizeof *catalogs };
#define RESERVE (256u * 1024u)
#define SNAPSHOT_MAGIC 0x34434e52u /* RNC4: pre-split snapshots may include spoken paths */

struct stamp {
    uint32_t magic, seed_crc, count, records, labels, apple_time, apple_size, seed_size;
};

struct snapshot {
    struct stamp source;
    uint32_t generation, blob_crc, crc;
};

static struct catalog_status last_load;

const struct catalog_status *renew_catalog_status(void)
{
    return &last_load;
}

struct source {
    void *owner, *record;
    bool spoken;
    struct rdb_track_input input;
    char path[258], title[256], artist[256], display[256], album[256], genre[256], kind[64];
};

static void *allocate(void *ctx, size_t size)
{
    uint32_t available = rv_heap_free_bytes();
    if (available <= RESERVE || size > available - RESERVE)
        return NULL;
    return rv_alloc(ctx, (uint32_t)size);
}

static void release(void *ctx, void *p)
{
    rv_free(ctx, p);
}

static int read_exact(rv_extension_handle self, struct rv_file *f, void *out, uint32_t len)
{
    uint8_t *dst = out;
    while (len) {
        uint32_t got = 0;
        if (rv_file_read(self, f, dst, len, &got) != RV_OK || !got)
            return 0;
        dst += got;
        len -= got;
    }
    return 1;
}

static enum catalog_failure header(rv_extension_handle self, struct rv_file *f,
                                   struct rdb_header *h)
{
    if (!read_exact(self, f, h, sizeof *h) || h->magic != RDB_MAGIC ||
        h->version != RDB_VERSION || h->header_size != sizeof *h || h->total_size < sizeof *h)
        return CATALOG_INVALID_DB;
    if (h->track_count > CATALOG_MAX_TRACKS)
        return CATALOG_TRACK_LIMIT;
    return h->total_size > CATALOG_MAX_BYTES ? CATALOG_SIZE_LIMIT : CATALOG_OK;
}

static enum catalog_failure load_blob(rv_extension_handle self, struct rv_file *f,
                                      const struct rdb_header *h, struct rdb *db,
                                      uint8_t **blob)
{
    uint8_t *data = allocate(self, h->total_size);
    if (!data)
        return CATALOG_NO_MEMORY;
    memcpy(data, h, sizeof *h);
    if (!read_exact(self, f, data + sizeof *h, h->total_size - sizeof *h) ||
        renew_db_mount(db, data, h->total_size) != RDB_OK) {
        rv_free(self, data);
        return CATALOG_INVALID_DB;
    }
    *blob = data;
    return CATALOG_OK;
}

/* OSOS 2.0.5 File_GetStat writes the modification time at +8 and size at
 * +24. The shared library is identified from live records, not the time
 * or size of an index file that might not even have been written. */
static void file_stamp(const char *name, uint32_t *time, uint32_t *bytes)
{
    struct { uint16_t volume; char text[258]; } path;
    path.volume = 0;
    memcpy(path.text, name, strlen(name) + 1);
    uint32_t info[0x48 / 4];
    if (!File_GetStat(&path, info, NULL)) {
        *time = info[2];
        *bytes = info[6];
    }
}

static uint8_t spoken_kind(const void *record)
{
    if (!RV_FIELD(record, MediaRecord_path + 37, uint8_t))
        return 0;
    /* Podcast can also be set on a movie or iTunes U item. Only tolerate
     * the generic audio bit alongside one unambiguous spoken kind. */
    switch (RV_FIELD(record, MediaRecord_media_kind, uint32_t) & ~MediaKind_Music) {
    case MediaKind_Audiobook: return RDB_TRACK_FLAG_AUDIOBOOK;
    case MediaKind_Podcast: return RDB_TRACK_FLAG_PODCAST;
    default: return 0;
    }
}

static int song(const void *record)
{
    uint32_t kind = RV_FIELD(record, MediaRecord_media_kind, uint32_t);
    if ((kind && !(kind & MediaKind_Music)) || (kind & (MediaKind_Podcast | MediaKind_Audiobook)) ||
        !RV_FIELD(record, MediaRecord_path + 37, uint8_t))
        return 0;
    uint8_t mode = RV_FIELD(record, MediaRecord_path_mode, uint8_t);
    if (mode == RenewSharedPathMode || mode == RenewSharedLosslessPathMode)
        return 1;
    /* The recorder appends its own voice memos to TrackData after the
     * music load, even on a device without an Apple music database. */
    char path[258];
    static const char recordings[] = "/Recordings/";
    return player_path(record, path) &&
           (strlen(path) < sizeof recordings - 1 || memcmp(path, recordings, sizeof recordings - 1));
}

/* Same unlocked read-only view as shared_catalog.c. Consume before another
 * native call; never retain a pointer into a movable string cache. */
#ifndef CATALOG_TOKEN_VIEW
#define CATALOG_TOKEN_VIEW 0x080cbf60
#endif
static RV_ARM int token_view(void *owner, unsigned cache, uint32_t token,
                             const uint16_t **text, uint32_t *bytes)
{
    typedef int (*view_fn)(void *, uint32_t, int, const uint16_t **, uint32_t *);
    *text = NULL;
    *bytes = 0;
    return !((view_fn)CATALOG_TOKEN_VIEW)((uint8_t *)owner + cache, token, 1,
                                          text, bytes) && *text;
}

static uint8_t compilation_flag(const void *record)
{
    return RV_FIELD(record, MediaRecord_flags_15, uint8_t) & (1u << 1)
               ? RDB_TRACK_FLAG_COMPILATION : 0;
}

static enum catalog_failure identify(void *owner, struct stamp *stamp, uint64_t *shared_bytes)
{
    /* Do not key on play count, last played, rating, memory addresses or
     * generation: these change even when the browseable library does not. */
    static const uint16_t fields[] = {
        MediaRecord_dbid, MediaRecord_dbid + 4, MediaRecord_file_size,
        MediaRecord_date_modified, MediaRecord_length_ms, MediaRecord_sample_rate,
        MediaRecord_track_number, MediaRecord_disc_number,
    };
    static const uint16_t tags[][2] = {
        {MediaRecord_title, TrackData_title_cache},
        {MediaRecord_artist, TrackData_artist_cache},
        {MediaRecord_display_artist, TrackData_display_artist_cache},
        {MediaRecord_album, TrackData_album_cache},
        {MediaRecord_genre, TrackData_genre_cache},
        {MediaRecord_kind, TrackData_kind_cache},
    };
    /* Tokens are local to one native cache and can be reused on reload.
     * Keep eight CRCs per field for this pass only. A collision costs a
     * lookup, never a false hit. Zero is the native empty-string token. */
    enum { SLOT_BITS = 3 };
    struct token_crc { uint32_t token, crc; };
    struct token_crc recent[sizeof tags / sizeof *tags][1u << SLOT_BITS] = {0};
    uint32_t left = RV_FIELD(owner, TrackData_record_count, uint32_t);
    uint32_t hash = 2166136261u, labels = 2166136261u;
    uint64_t shared = 0;
    int apple = 0;
    for (void *r = RV_FIELD(owner, TrackData_records, void *); r;
         r = RV_FIELD(r, MediaRecord_next, void *)) {
        if (!left-- || RV_FIELD(r, MediaRecord_track_data, void *) != owner)
            return CATALOG_INVALID_SOURCE;
        uint8_t mode = RV_FIELD(r, MediaRecord_path_mode, uint8_t);
        int imported = mode == RenewSharedPathMode || mode == RenewSharedLosslessPathMode;
        if (imported)
            shared += RV_FIELD(r, MediaRecord_file_size, uint32_t);
        if (!song(r))
            continue;
        if (++stamp->count > CATALOG_MAX_TRACKS)
            continue; /* Count the rest for diagnostics without hashing them. */
        if (imported) {
            ++last_load.shared_songs;
        } else {
            apple = 1;
            hash = (hash ^ rdb_crc32((const uint8_t *)r + MediaRecord_path, 38)) * 16777619u;
        }
        /* Shared dbids identify the entire path. Native token numbers, on the
         * other hand, can be identical after a same-length title change. */
        hash = (hash ^ mode) * 16777619u;
        hash = (hash ^ compilation_flag(r)) * 16777619u;
        for (unsigned i = 0; i < sizeof tags / sizeof *tags; i++) {
            uint32_t token = RV_FIELD(r, tags[i][0], uint32_t);
            uint32_t crc = 0;
            if (token) {
                struct token_crc *slot = &recent[i][(token * 2654435769u) >> (32 - SLOT_BITS)];
                if (slot->token != token) {
                    const uint16_t *text;
                    uint32_t bytes;
                    if (!token_view(owner, tags[i][1], token, &text, &bytes))
                        return CATALOG_INVALID_SOURCE;
                    slot->crc = bytes ? rdb_crc32(text, bytes) : 0;
                    slot->token = token;
                }
                crc = slot->crc;
            }
            labels = (labels ^ crc) * 16777619u;
        }
        for (unsigned i = 0; i < sizeof fields / sizeof *fields; i++)
            hash = (hash ^ RV_FIELD(r, fields[i], uint32_t)) * 16777619u;
        hash = (hash ^ RV_FIELD(r, MediaRecord_year, uint16_t)) * 16777619u;
    }
    if (left)
        return CATALOG_INVALID_SOURCE;
    if (stamp->count > CATALOG_MAX_TRACKS)
        return CATALOG_TRACK_LIMIT;
    stamp->labels = labels;
    if (apple)
        file_stamp("/iPod_Control/iTunes/iTunesDB", &stamp->apple_time, &stamp->apple_size);
    stamp->records = hash;
    *shared_bytes = shared;
    return CATALOG_OK;
}

static int tag(const struct source *s, const void *record, unsigned field,
               unsigned cache, char *out, unsigned cap)
{
    uint32_t bytes;
    const uint16_t *text;
    out[0] = 0;
    uint32_t token = RV_FIELD(record, field, uint32_t);
    if (!token)
        return 1;
    if (!token_view(s->owner, cache, token, &text, &bytes))
        return 0;
    unsigned used = 0;
    for (uint32_t i = 0; i < bytes / 2 && text[i]; i++) {
        unsigned cp = text[i];
        if (cp >= 0xd800 && cp <= 0xdfff) {
            if (cp < 0xdc00 && i + 1 < bytes / 2 && text[i+1] >= 0xdc00 && text[i+1] <= 0xdfff)
                cp = 0x10000 + ((cp - 0xd800) << 10) + text[++i] - 0xdc00;
            else
                cp = 0xfffd;
        }
        unsigned n = cp < 128 ? 1 : cp < 2048 ? 2 : cp < 65536 ? 3 : 4;
        if (used + n >= cap)
            break;
        for (unsigned j = n - 1; j; j--) {
            out[used + j] = (char)(0x80 | (cp & 63));
            cp >>= 6;
        }
        out[used] = (char)(cp | (n == 1 ? 0 : n == 2 ? 0xc0 : n == 3 ? 0xe0 : 0xf0));
        used += n;
    }
    out[used] = 0;
    return 1;
}

/* Apple release dates and shared spoken dates are HFS seconds. From
 * 1904 to the uint32_t rollover in 2040 every fourth year is a leap year. */
static uint32_t publication_date(uint32_t seconds)
{
    if (!seconds)
        return 0;
    static const uint8_t lengths[] = {31,28,31,30,31,30,31,31,30,31,30,31};
    unsigned days = seconds / 86400u;
    unsigned year = 1904 + days / 1461u * 4;
    days %= 1461u;
    if (days >= 366) {
        days -= 366;
        year += 1 + days / 365;
        days %= 365;
    }
    for (unsigned m = 0; m < 12; m++) {
        unsigned n = lengths[m] + (m == 1 && !(year % 4));
        if (days < n)
            return year * 10000 + (m + 1) * 100 + days + 1;
        days -= n;
    }
    return 0;
}

static void spoken_tags(struct source *s, const void *record, uint8_t mode)
{
    struct rdb_track_input *in = &s->input;
    uint8_t kind = spoken_kind(record);
    in->flags |= kind;
    uint32_t seconds = 0;
    if (mode == RenewSharedPathMode || mode == RenewSharedLosslessPathMode) {
        /* The importer already fills missing shared tags from the original
         * folder hierarchy. Never interpret Apple's Fxx folders as authors. */
        seconds = RV_FIELD(record, MediaRecord_date_modified, uint32_t);
    } else {
        const void *extra = RV_FIELD(record, MediaRecord_extension, void *);
        if (extra) {
            seconds = RV_FIELD(extra, SongRecordExtension_release_date, uint32_t);
            if (!*s->album && kind == RDB_TRACK_FLAG_PODCAST)
                tag(s, extra, SongRecordExtension_series_name, TrackData_series_name_cache,
                    s->album, sizeof s->album);
        }
    }
    in->published = publication_date(seconds);
    if (!*s->album) {
        if (kind == RDB_TRACK_FLAG_PODCAST && (*s->display || *s->artist))
            in->album = *s->display ? s->display : s->artist;
        else if (*s->title)
            in->album = s->title;
        else {
            in->album = s->path;
            for (const char *p = s->path; *p; p++)
                if (*p == '/')
                    in->album = p + 1;
        }
    }
}

static const struct rdb_track_input *next_record(void *ctx, uint32_t index)
{
    (void)index;
    struct source *s = ctx;
    void *r = s->record;
    while (r && !(s->spoken ? spoken_kind(r) : song(r)))
        r = RV_FIELD(r, MediaRecord_next, void *);
    if (!r || !player_path(r, s->path))
        return NULL;
    s->record = RV_FIELD(r, MediaRecord_next, void *);
#define TAG(member, field) tag(s, r, MediaRecord_##field, TrackData_##field##_cache, \
                               s->member, sizeof s->member)
    if (!TAG(title, title) || !TAG(artist, artist) || !TAG(display, display_artist) ||
        !TAG(album, album) || !TAG(genre, genre) || !TAG(kind, kind))
        return NULL;
#undef TAG
    const char *ext = "";
    for (const char *p = s->path; *p; p++)
        if (*p == '.')
            ext = p + 1;
    uint8_t mode = RV_FIELD(r, MediaRecord_path_mode, uint8_t);
    uint8_t codec = !rdb_strcasecmp_utf8(ext, "flac") ? RDB_CODEC_FLAC :
                    !rdb_strcasecmp_utf8(ext, "mp3") ? RDB_CODEC_MP3 :
                    !rdb_strcasecmp_utf8(ext, "wav") ? RDB_CODEC_WAV :
                    !rdb_strcasecmp_utf8(ext, "aiff") || !rdb_strcasecmp_utf8(ext, "aif") ? RDB_CODEC_AIFF :
                    mode == RenewSharedLosslessPathMode || !strcmp(s->kind, "Apple Lossless audio file") ? RDB_CODEC_ALAC :
                    !rdb_strcasecmp_utf8(ext, "m4a") || !rdb_strcasecmp_utf8(ext, "aac") ||
                    (s->spoken && (!rdb_strcasecmp_utf8(ext, "m4b") ||
                                   !rdb_strcasecmp_utf8(ext, "mp4"))) ? RDB_CODEC_AAC :
                    !strcmp(s->kind, "Opus audio file") ? RDB_CODEC_OPUS :
                    !strcmp(s->kind, "Ogg Vorbis audio file") ? RDB_CODEC_OGG : RDB_CODEC_UNKNOWN;
    int lossless = codec == RDB_CODEC_FLAC || codec == RDB_CODEC_ALAC ||
                   codec == RDB_CODEC_WAV || codec == RDB_CODEC_AIFF;
    float hz = RV_FIELD(r, MediaRecord_sample_rate, float);
    s->input = (struct rdb_track_input){
        .path = s->path, .title = s->title, .artist = s->artist, .album_artist = s->display,
        .album = s->album, .genre = s->genre, .codec = codec,
        .flags = compilation_flag(r) | (lossless ? RDB_TRACK_FLAG_LOSSLESS : 0),
        .duration_ms = RV_FIELD(r, MediaRecord_length_ms, uint32_t),
        .sample_rate = hz > 0 && hz < 1000000 ? (uint32_t)hz : 0,
        .track_number = RV_FIELD(r, MediaRecord_track_number, uint16_t),
        .disc_number = RV_FIELD(r, MediaRecord_disc_number, uint16_t),
        .year = RV_FIELD(r, MediaRecord_year, uint16_t),
    };
    if (s->spoken)
        spoken_tags(s, r, mode);
    return &s->input;
}

static enum catalog_failure cached_catalog(rv_extension_handle self, struct rdb *db,
                                           struct snapshot *next, int available,
                                           unsigned *target, uint8_t **blob)
{
    struct rv_file *files[SNAPSHOT_SLOTS] = {NULL};
    struct snapshot saved[SNAPSHOT_SLOTS] = {0};
    enum catalog_failure result = CATALOG_UNAVAILABLE;
    *target = 0;
    for (unsigned i = 0; i < SNAPSHOT_SLOTS; i++) {
        struct rv_file *f;
        if (rv_file_open(self, catalogs[i], RV_FILE_READ, &f) != RV_OK)
            continue;
        if (read_exact(self, f, &saved[i], sizeof saved[i]) &&
            saved[i].source.magic == next->source.magic &&
            rdb_crc32(&saved[i], offsetof(struct snapshot, crc)) == saved[i].crc) {
            files[i] = f;
        } else {
            result = CATALOG_INVALID_DB;
            /* Preserve a legacy primary during the first upgrade. */
            if (!i)
                *target = 1;
            rv_file_close(self, f);
        }
    }
    unsigned first = files[1] && (!files[0] ||
        (int32_t)(saved[1].generation - saved[0].generation) > 0);
    if (files[first]) {
        *target = first ^ 1;
        next->generation = saved[first].generation + 1;
    }
    for (unsigned attempt = 0; attempt < SNAPSHOT_SLOTS; attempt++) {
        unsigned i = first ^ attempt;
        if (!files[i])
            continue;
        int matches = available ? !memcmp(&saved[i].source, &next->source, sizeof next->source)
                                : saved[i].source.seed_crc == next->source.seed_crc &&
                                  saved[i].source.seed_size == next->source.seed_size;
        /* Before recycling an older slot on a changed library, make sure
         * the newer slot isn't a torn write. Never read both on a clean hit. */
        if (!matches && (attempt || !files[i ^ 1]))
            continue;
        struct rdb_header h;
        enum catalog_failure failure = header(self, files[i], &h);
        if (failure == CATALOG_OK) {
            if (h.track_count != saved[i].source.count || h.crc32 != saved[i].blob_crc)
                failure = CATALOG_INVALID_DB;
            else
                failure = load_blob(self, files[i], &h, db, blob);
        }
        if (failure != CATALOG_OK) {
            if (matches)
                result = failure;
            /* Low heap is not proof of a torn slot. Protect both then. */
            if (!attempt && files[i ^ 1])
                *target = failure == CATALOG_NO_MEMORY ? SNAPSHOT_SLOTS : i;
            continue;
        }
        if (matches) {
            result = CATALOG_OK;
            break;
        }
        rv_free(self, *blob);
        *blob = NULL;
    }
    for (unsigned i = 0; i < SNAPSHOT_SLOTS; i++)
        if (files[i])
            rv_file_close(self, files[i]);
    return result;
}

static void persist(rv_extension_handle self, struct snapshot *next, unsigned target,
                    const struct rdb *db)
{
    struct rv_file *f;
    rv_file_delete(self, catalogs[target]);
    if (rv_file_open(self, catalogs[target], RV_FILE_WRITE, &f) != RV_OK)
        return;
    /* Bind the stamp to this body even if an old file wasn't truncated. */
    next->blob_crc = ((const struct rdb_header *)db->blob)->crc32;
    next->crc = rdb_crc32(next, offsetof(struct snapshot, crc));
    int ok = rv_file_write(self, f, next, sizeof *next) == RV_OK;
    for (uint32_t pos = 0; ok && pos < db->blob_size;) {
        uint32_t n = db->blob_size - pos;
        if (n > 32768)
            n = 32768;
        ok = rv_file_write(self, f, db->blob + pos, n) == RV_OK;
        pos += n;
    }
    rv_file_close(self, f);
    if (!ok)
        rv_file_delete(self, catalogs[target]);
}

static enum catalog_failure build_stream(rv_extension_handle self, rdb_source_fn read,
                                         void *src, uint32_t count, const struct rdb *seed,
                                         struct rdb *db, uint8_t **blob)
{
    struct rdb_allocator alloc = {allocate, release, self};
    size_t len;
    enum rdb_status status = renew_db_build_stream(read, src, count, seed, &alloc, blob, &len);
    if (status == RDB_ERR_NOMEM)
        return CATALOG_NO_MEMORY;
    if (status == RDB_ERR_OVERFLOW)
        return CATALOG_SIZE_LIMIT;
    if (status != RDB_OK)
        return CATALOG_INVALID_SOURCE;
    if (renew_db_mount(db, *blob, len) != RDB_OK) {
        rv_free(self, *blob);
        *blob = NULL;
        return CATALOG_INVALID_DB;
    }
    return CATALOG_OK;
}

static enum catalog_failure build_catalog(rv_extension_handle self, void *owner, bool spoken,
                                          uint32_t count, const struct rdb *seed,
                                          struct rdb *db, uint8_t **blob)
{
    struct source *src = count ? allocate(self, sizeof *src) : NULL;
    if (count && !src)
        return CATALOG_NO_MEMORY;
    if (src) {
        src->owner = owner;
        src->record = RV_FIELD(owner, TrackData_records, void *);
        src->spoken = spoken;
    }
    enum catalog_failure result = build_stream(self, next_record, src, count, seed, db, blob);
    if (src)
        rv_free(self, src);
    return result;
}

int renew_spoken_load(rv_extension_handle self, struct rdb *db, uint8_t **blob)
{
    *db = (struct rdb){0};
    *blob = NULL;
    void *owner = player_track_data();
    if (!owner)
        return 1;
    uint32_t left = RV_FIELD(owner, TrackData_record_count, uint32_t);
    uint32_t count = 0;
    for (void *r = RV_FIELD(owner, TrackData_records, void *); r;
         r = RV_FIELD(r, MediaRecord_next, void *)) {
        if (!left-- || RV_FIELD(r, MediaRecord_track_data, void *) != owner)
            return 0;
        if (spoken_kind(r) && ++count > CATALOG_MAX_TRACKS)
            return 0;
    }
    return !left && (!count || build_catalog(self, owner, true, count, NULL, db, blob) == CATALOG_OK);
}

/* Older library.db files indexed all shared audio as music. Keep the
 * original read-only; rebuild only a mixed seed actually used as fallback. */
static bool seed_song(const struct rdb *seed, const struct rdb_track *t)
{
    if (t->flags & RDB_TRACK_FLAG_SPOKEN)
        return false;
    const char *path = rdb_str(seed, t->path_off);
    size_t n = strlen(path);
    if (n >= 4 && !rdb_strcasecmp_utf8(path + n - 4, ".m4b"))
        return false;
    if (*path == '/')
        path++;
    char root[sizeof "audiobooks"];
    unsigned i = 0;
    while (i < sizeof root - 1 && path[i] && path[i] != '/') {
        root[i] = path[i];
        i++;
    }
    if (path[i] != '/')
        return true;
    root[i] = 0;
    return rdb_strcasecmp_utf8(root, "audiobooks") && rdb_strcasecmp_utf8(root, "audiobook") &&
           rdb_strcasecmp_utf8(root, "podcasts") && rdb_strcasecmp_utf8(root, "podcast");
}

struct seed_reader {
    const struct rdb *db;
    uint32_t pos;
    struct rdb_track_input input;
};

static const struct rdb_track_input *next_seed_song(void *ctx, uint32_t index)
{
    (void)index;
    struct seed_reader *s = ctx;
    const struct rdb *db = s->db;
    const struct rdb_track *t;
    do {
        t = &db->tracks[s->pos++];
    } while (!seed_song(db, t));
    const struct rdb_album *a = &db->albums[t->album_id];
    s->input = (struct rdb_track_input){
        .path = rdb_str(db, t->path_off), .title = rdb_str(db, t->title_off),
        .artist = rdb_str(db, t->artist_off), .album_artist = rdb_str(db, t->album_artist_off),
        .album = rdb_str(db, t->album_off), .genre = rdb_str(db, t->genre_off),
        .duration_ms = t->duration_ms, .sample_rate = t->sample_rate,
        .disc_number = t->disc_number, .track_number = t->track_number, .year = t->year,
        .bitrate_kbps = t->bitrate_kbps, .bit_depth = t->bit_depth, .codec = t->codec,
        .flags = t->flags, .art_kind = a->art_kind, .art_path = rdb_str(db, a->art_str_off),
        .art_offset = a->art_offset, .art_length = a->art_length,
    };
    return &s->input;
}

int renew_catalog_load(rv_extension_handle self, struct rdb *db, uint8_t **blob,
                       uint64_t *shared_bytes)
{
    *blob = NULL;
    *shared_bytes = 0;
    last_load = (struct catalog_status){.failure = CATALOG_UNAVAILABLE};
    struct rv_file *seed_file = NULL;
    struct rdb_header seed_header;
    struct snapshot next = {.source.magic = SNAPSHOT_MAGIC};
    if (rv_file_open(self, SEED, RV_FILE_READ, &seed_file) == RV_OK) {
        last_load.seed_failure = header(self, seed_file, &seed_header);
        if (last_load.seed_failure == CATALOG_OK) {
            next.source.seed_crc = seed_header.crc32;
            next.source.seed_size = seed_header.total_size;
        } else {
            rv_file_close(self, seed_file);
            seed_file = NULL;
        }
    }

    void *owner = player_track_data();
    if (owner) {
        uint32_t start = Clock_GetMicroseconds();
        last_load.failure = identify(owner, &next.source, shared_bytes);
        last_load.fingerprint_us = Clock_GetMicroseconds() - start;
        last_load.tracks = next.source.count;
    }
    int available = last_load.failure == CATALOG_OK;
    unsigned target = 0;
    struct rdb seed;
    uint8_t *original = NULL;
    for (;;) {
        if (available || !owner) {
            enum catalog_failure cached = cached_catalog(self, db, &next, available, &target, blob);
            if (!owner)
                last_load.failure = cached;
            last_load.cache_hit = cached == CATALOG_OK;
        }
        if (*blob || !seed_file)
            break;
        last_load.seed_failure = load_blob(self, seed_file, &seed_header, &seed, &original);
        if (last_load.seed_failure != CATALOG_INVALID_DB)
            break;
        /* A damaged body may still advertise the CRC of a future repair.
         * Retry the slots once without the seed. Never publish a seedless
         * build under that CRC or modify the host's read-only library.db. */
        rv_file_close(self, seed_file);
        seed_file = NULL;
        next.source.seed_crc = next.source.seed_size = 0;
    }
    if (seed_file)
        rv_file_close(self, seed_file);

    if (!*blob && available) {
        uint32_t start = Clock_GetMicroseconds();
        last_load.failure = build_catalog(self, owner, false, next.source.count,
                                          original ? &seed : NULL, db, blob);
        last_load.build_us = Clock_GetMicroseconds() - start;
        if (*blob) {
            last_load.oversized = db->blob_size > CATALOG_MAX_BYTES;
            if (!last_load.oversized && target < SNAPSHOT_SLOTS &&
                last_load.seed_failure != CATALOG_NO_MEMORY)
                persist(self, &next, target, db);
        }
    }
    if (original && !*blob) {
        uint32_t count = 0;
        for (uint32_t i = 0; i < seed.track_count; i++)
            count += seed_song(&seed, &seed.tracks[i]);
        if (count == seed.track_count) {
            *blob = original;
            *db = seed;
            original = NULL;
        } else {
            struct seed_reader reader = {.db = &seed};
            last_load.seed_failure = build_stream(self, next_seed_song, &reader, count,
                                                  NULL, db, blob);
        }
        last_load.seed_fallback = *blob != NULL;
    }
    if (original)
        rv_free(self, original);
    if (!owner && *blob)
        last_load.tracks = db->track_count;
    if (!*blob) {
        *db = (struct rdb){0};
        if (!owner && last_load.seed_failure != CATALOG_OK) {
            last_load.failure = last_load.seed_failure;
            if (last_load.failure == CATALOG_TRACK_LIMIT)
                last_load.tracks = seed_header.track_count;
        }
    }
    return *blob != NULL;
}
