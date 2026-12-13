/* SPDX-License-Identifier: GPL-3.0-only */
#include "catalog.h"
#include "../hal/renewos/player.h"
#include "osos-2.0.5.h"
#include "rv_libc.h"

/* library.db is an optional read-only seed for the original numbered covers.
 * Alternate two snapshots so a failed replacement leaves a mountable RDB1.
 * Neither the Apple database nor the scanner's index is opened for writing. */
#define SEED "library.db"
static const char *const catalogs[] = {"catalog.db", "catalog.bak"};
#define RESERVE (256u * 1024u)
#define MAX_DB (16u * 1024u * 1024u)

struct stamp {
    uint32_t magic, seed_crc, count, records, labels, apple_time, apple_size;
};

struct snapshot {
    struct stamp source;
    uint32_t generation, blob_crc, crc;
};

struct source {
    void *owner, *record;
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

static int header(rv_extension_handle self, struct rv_file *f, struct rdb_header *h)
{
    return read_exact(self, f, h, sizeof *h) && h->magic == RDB_MAGIC &&
           h->version == RDB_VERSION && h->header_size == sizeof *h &&
           h->total_size >= sizeof *h && h->total_size <= MAX_DB && h->track_count <= UINT16_MAX;
}

static uint8_t *load_blob(rv_extension_handle self, struct rv_file *f,
                          const struct rdb_header *h, struct rdb *db)
{
    uint8_t *data = allocate(self, h->total_size);
    if (!data)
        return NULL;
    memcpy(data, h, sizeof *h);
    if (!read_exact(self, f, data + sizeof *h, h->total_size - sizeof *h) ||
        renew_db_mount(db, data, h->total_size) != RDB_OK) {
        rv_free(self, data);
        return NULL;
    }
    return data;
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

static int song(const void *record)
{
    uint32_t kind = RV_FIELD(record, MediaRecord_media_kind, uint32_t);
    if ((kind && !(kind & MediaKind_Music)) || !RV_FIELD(record, MediaRecord_path + 37, uint8_t))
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
static RV_ARM int token_view(void *owner, const void *record, unsigned field, unsigned cache,
                             const uint16_t **text, uint32_t *bytes)
{
    typedef int (*view_fn)(void *, uint32_t, int, const uint16_t **, uint32_t *);
    uint32_t token = RV_FIELD(record, field, uint32_t);
    *text = NULL;
    *bytes = 0;
    return !token || (!((view_fn)CATALOG_TOKEN_VIEW)((uint8_t *)owner + cache, token, 1,
                                                     text, bytes) && *text);
}

static int identify(void *owner, struct stamp *stamp, uint64_t *shared_bytes)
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
    uint32_t left = RV_FIELD(owner, TrackData_record_count, uint32_t);
    uint32_t hash = 2166136261u, labels = 2166136261u;
    uint64_t shared = 0;
    int apple = 0;
    for (void *r = RV_FIELD(owner, TrackData_records, void *); r;
         r = RV_FIELD(r, MediaRecord_next, void *)) {
        if (!left-- || RV_FIELD(r, MediaRecord_track_data, void *) != owner)
            return 0;
        if (!song(r))
            continue;
        uint8_t mode = RV_FIELD(r, MediaRecord_path_mode, uint8_t);
        if (mode != RenewSharedPathMode && mode != RenewSharedLosslessPathMode) {
            apple = 1;
            hash = (hash ^ rdb_crc32((const uint8_t *)r + MediaRecord_path, 38)) * 16777619u;
        } else {
            shared += RV_FIELD(r, MediaRecord_file_size, uint32_t);
        }
        /* Shared dbids identify the entire path. Native token numbers, on the
         * other hand, can be identical after a same-length title change. */
        hash = (hash ^ mode) * 16777619u;
        for (unsigned i = 0; i < sizeof tags / sizeof *tags; i++) {
            const uint16_t *text;
            uint32_t bytes;
            if (!token_view(owner, r, tags[i][0], tags[i][1], &text, &bytes))
                return 0;
            labels = (labels ^ (bytes ? rdb_crc32(text, bytes) : 0)) * 16777619u;
        }
        for (unsigned i = 0; i < sizeof fields / sizeof *fields; i++)
            hash = (hash ^ RV_FIELD(r, fields[i], uint32_t)) * 16777619u;
        hash = (hash ^ RV_FIELD(r, MediaRecord_year, uint16_t)) * 16777619u;
        stamp->count++;
    }
    if (left || stamp->count > UINT16_MAX)
        return 0;
    stamp->labels = labels;
    if (apple)
        file_stamp("/iPod_Control/iTunes/iTunesDB", &stamp->apple_time, &stamp->apple_size);
    stamp->records = hash;
    *shared_bytes = shared;
    return 1;
}

static int tag(const struct source *s, const void *record, unsigned field,
               unsigned cache, char *out, unsigned cap)
{
    uint32_t bytes;
    const uint16_t *text;
    out[0] = 0;
    if (!token_view(s->owner, record, field, cache, &text, &bytes))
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

static const struct rdb_track_input *next_record(void *ctx, uint32_t index)
{
    (void)index;
    struct source *s = ctx;
    void *r = s->record;
    while (r && !song(r))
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
                    !rdb_strcasecmp_utf8(ext, "m4a") || !rdb_strcasecmp_utf8(ext, "aac") ? RDB_CODEC_AAC : RDB_CODEC_UNKNOWN;
    int lossless = codec == RDB_CODEC_FLAC || codec == RDB_CODEC_ALAC ||
                   codec == RDB_CODEC_WAV || codec == RDB_CODEC_AIFF;
    float hz = RV_FIELD(r, MediaRecord_sample_rate, float);
    s->input = (struct rdb_track_input){
        .path = s->path, .title = s->title, .artist = s->artist, .album_artist = s->display,
        .album = s->album, .genre = s->genre, .codec = codec,
        .flags = lossless ? RDB_TRACK_FLAG_LOSSLESS : 0,
        .duration_ms = RV_FIELD(r, MediaRecord_length_ms, uint32_t),
        .sample_rate = hz > 0 && hz < 1000000 ? (uint32_t)hz : 0,
        .track_number = RV_FIELD(r, MediaRecord_track_number, uint16_t),
        .disc_number = RV_FIELD(r, MediaRecord_disc_number, uint16_t),
        .year = RV_FIELD(r, MediaRecord_year, uint16_t),
    };
    return &s->input;
}

static uint8_t *cached_catalog(rv_extension_handle self, struct rdb *db,
                               struct snapshot *next, int available, unsigned *target)
{
    struct rv_file *files[2] = {NULL, NULL};
    struct snapshot saved[2] = {0};
    *target = 0;
    for (unsigned i = 0; i < 2; i++) {
        struct rv_file *f;
        if (rv_file_open(self, catalogs[i], RV_FILE_READ, &f) != RV_OK)
            continue;
        if (read_exact(self, f, &saved[i], sizeof saved[i]) &&
            saved[i].source.magic == next->source.magic &&
            rdb_crc32(&saved[i], offsetof(struct snapshot, crc)) == saved[i].crc) {
            files[i] = f;
        } else {
            /* Preserve a legacy primary during the first upgrade. */
            if (!i)
                *target = 1;
            rv_file_close(self, f);
        }
    }
    unsigned first = files[1] && (!files[0] ||
        (int32_t)(saved[1].generation - saved[0].generation) > 0);
    uint8_t *blob = NULL;
    if (files[first]) {
        *target = first ^ 1;
        next->generation = saved[first].generation + 1;
    }
    for (unsigned attempt = 0; attempt < 2; attempt++) {
        unsigned i = first ^ attempt;
        if (!files[i])
            continue;
        int matches = available ? !memcmp(&saved[i].source, &next->source, sizeof next->source)
                                : saved[i].source.seed_crc == next->source.seed_crc;
        /* Before recycling an older slot on a changed library, make sure
         * the newer slot isn't a torn write. Never read both on a clean hit. */
        if (!matches && (attempt || !files[i ^ 1]))
            continue;
        struct rdb_header h;
        if (header(self, files[i], &h) && h.track_count == saved[i].source.count &&
            h.crc32 == saved[i].blob_crc)
            blob = load_blob(self, files[i], &h, db);
        if (!blob) {
            if (!attempt && files[i ^ 1])
                *target = i;
            continue;
        }
        if (matches)
            break;
        rv_free(self, blob);
        blob = NULL;
    }
    for (unsigned i = 0; i < 2; i++)
        if (files[i])
            rv_file_close(self, files[i]);
    return blob;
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

int renew_catalog_load(rv_extension_handle self, struct rdb *db, uint8_t **blob,
                       uint64_t *shared_bytes)
{
    *blob = NULL;
    *shared_bytes = 0;
    struct rv_file *seed_file = NULL;
    struct rdb_header seed_header;
    struct snapshot next = {.source.magic = 0x32434e52u};
    unsigned target;
    int has_seed = rv_file_open(self, SEED, RV_FILE_READ, &seed_file) == RV_OK;
    if (has_seed) {
        if (header(self, seed_file, &seed_header))
            next.source.seed_crc = seed_header.crc32;
        else {
            rv_file_close(self, seed_file);
            seed_file = NULL;
        }
    }
    void *owner = player_track_data();
    int available = owner && identify(owner, &next.source, shared_bytes);
    if (available || !owner)
        *blob = cached_catalog(self, db, &next, available, &target);
    struct rdb seed;
    uint8_t *original = NULL;
    if (seed_file) {
        if (!*blob)
            original = load_blob(self, seed_file, &seed_header, &seed);
        rv_file_close(self, seed_file);
    }
    if (!*blob && available) {
        struct source *src = allocate(self, sizeof *src);
        if (src) {
            src->owner = owner;
            src->record = RV_FIELD(owner, TrackData_records, void *);
            struct rdb_allocator alloc = {allocate, release, self};
            size_t len;
            enum rdb_status status = renew_db_build_stream(next_record, src, next.source.count,
                                                           original ? &seed : NULL,
                                                           &alloc, blob, &len);
            rv_free(self, src);
            if (status == RDB_OK) {
                if (renew_db_mount(db, *blob, len) == RDB_OK) {
                    if (!has_seed || original)
                        persist(self, &next, target, db);
                } else {
                    rv_free(self, *blob);
                    *blob = NULL;
                }
            }
        }
    }
    if (original) {
        if (*blob)
            rv_free(self, original);
        else {
            *blob = original;
            *db = seed;
        }
    }
    return *blob != NULL;
}
