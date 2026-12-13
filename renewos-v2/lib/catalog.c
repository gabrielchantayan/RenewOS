/* SPDX-License-Identifier: GPL-3.0-only */
#include "catalog.h"
#include "../hal/renewos_v2_rvx/player.h"
#include "osos-2.0.5.h"
#include "rv_libc.h"

/* library.db is an optional read-only seed for the original numbered covers.
 * catalog.db holds a source stamp followed by one validated RDB1. Neither the
 * Apple database nor the scanner's index ever needs to be opened for writing. */
#define SEED "library.db"
#define CATALOG "catalog.db"
#define RESERVE (256u * 1024u)
#define MAX_DB (16u * 1024u * 1024u)

struct stamp {
    uint32_t magic, seed_crc, count, records, shared_time, shared_size, apple_time, apple_size;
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
 * +24. Checking these two small files is independent of the track count. */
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

static int identify(void *owner, struct stamp *stamp)
{
    /* Do not key on play count, last played, rating, memory addresses or
     * generation: these change even when the browseable library does not. */
    static const uint16_t fields[] = {
        MediaRecord_dbid, MediaRecord_dbid + 4, MediaRecord_file_size,
        MediaRecord_date_modified, MediaRecord_length_ms, MediaRecord_title,
        MediaRecord_artist, MediaRecord_display_artist, MediaRecord_album, MediaRecord_genre,
        MediaRecord_track_number, MediaRecord_disc_number,
    };
    uint32_t left = RV_FIELD(owner, TrackData_record_count, uint32_t);
    uint32_t hash = 2166136261u;
    int apple = 0, shared = 0;
    for (void *r = RV_FIELD(owner, TrackData_records, void *); r;
         r = RV_FIELD(r, MediaRecord_next, void *)) {
        if (!left-- || RV_FIELD(r, MediaRecord_track_data, void *) != owner)
            return 0;
        if (!song(r))
            continue;
        uint8_t mode = RV_FIELD(r, MediaRecord_path_mode, uint8_t);
        if (mode == RenewSharedPathMode || mode == RenewSharedLosslessPathMode)
            shared = 1;
        else
            apple = 1;
        for (unsigned i = 0; i < sizeof fields / sizeof *fields; i++)
            hash = (hash ^ RV_FIELD(r, fields[i], uint32_t)) * 16777619u;
        hash = (hash ^ RV_FIELD(r, MediaRecord_year, uint16_t)) * 16777619u;
        stamp->count++;
    }
    if (left || stamp->count > UINT16_MAX)
        return 0;
    if (shared)
        file_stamp("/Reprise/shared_catalog.idx", &stamp->shared_time, &stamp->shared_size);
    if (apple)
        file_stamp("/iPod_Control/iTunes/iTunesDB", &stamp->apple_time, &stamp->apple_size);
    stamp->records = hash;
    return 1;
}

/* Same unlocked read-only view as shared_catalog.c. Convert immediately:
 * no native string/cache pointer escapes the current call. */
static RV_ARM void tag(const struct source *s, const void *record, unsigned field,
                       unsigned cache, char *out, unsigned cap)
{
    typedef int (*view_fn)(void *, uint32_t, int, const uint16_t **, uint32_t *);
    view_fn view = (view_fn)0x080cbf60;
    uint32_t token = RV_FIELD(record, field, uint32_t), bytes = 0;
    const uint16_t *text = NULL;
    out[0] = 0;
    if (!token || view((uint8_t *)s->owner + cache, token, 1, &text, &bytes) || !text)
        return;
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
    TAG(title, title);
    TAG(artist, artist);
    TAG(display, display_artist);
    TAG(album, album);
    TAG(genre, genre);
    TAG(kind, kind);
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

static void persist(rv_extension_handle self, const struct stamp *stamp, const struct rdb *db)
{
    struct rv_file *f;
    rv_file_delete(self, CATALOG);
    if (rv_file_open(self, CATALOG, RV_FILE_WRITE, &f) != RV_OK)
        return;
    int ok = rv_file_write(self, f, stamp, sizeof *stamp) == RV_OK;
    for (uint32_t pos = 0; ok && pos < db->blob_size;) {
        uint32_t n = db->blob_size - pos;
        if (n > 32768)
            n = 32768;
        ok = rv_file_write(self, f, db->blob + pos, n) == RV_OK;
        pos += n;
    }
    rv_file_close(self, f);
    if (!ok)
        rv_file_delete(self, CATALOG);
}

int renew_catalog_load(rv_extension_handle self, struct rdb *db, uint8_t **blob, uint32_t *size)
{
    *blob = NULL;
    *size = 0;
    struct rv_file *seed_file = NULL, *cached;
    struct rdb_header seed_header, h;
    struct stamp current = {.magic = 0x31434e52u}, previous;
    if (rv_file_open(self, SEED, RV_FILE_READ, &seed_file) == RV_OK) {
        if (header(self, seed_file, &seed_header))
            current.seed_crc = seed_header.crc32;
        else {
            rv_file_close(self, seed_file);
            seed_file = NULL;
        }
    }
    void *owner = player_track_data();
    int available = owner && identify(owner, &current);
    if (rv_file_open(self, CATALOG, RV_FILE_READ, &cached) == RV_OK) {
        if (read_exact(self, cached, &previous, sizeof previous) &&
            previous.magic == current.magic && previous.seed_crc == current.seed_crc &&
            (!available || !memcmp(&previous, &current, sizeof current)) &&
            header(self, cached, &h) && h.track_count == previous.count)
            *blob = load_blob(self, cached, &h, db);
        rv_file_close(self, cached);
    }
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
            enum rdb_status status = renew_db_build_stream(next_record, src, current.count,
                                                           original ? &seed : NULL,
                                                           &alloc, blob, &len);
            rv_free(self, src);
            if (status == RDB_OK) {
                if (renew_db_mount(db, *blob, len) == RDB_OK)
                    persist(self, &current, db);
                else {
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
    if (!*blob)
        return 0;
    *size = db->blob_size;
    return 1;
}
