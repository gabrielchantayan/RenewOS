/* SPDX-License-Identifier: GPL-3.0-only */
#include "catalog.h"
#include "osos-2.0.5.h"
#include "rv_libc.h"
#include "catalog_decode.inc"

static int read_all(rv_extension_handle self, struct rv_file *f, void *dest, uint32_t bytes)
{
    uint8_t *p = dest;
    /* Do not turn a pathological series of short reads into thousands
     * of calls from one UI tick. Treat a stalled transfer as transient. */
    for (unsigned calls = 0; bytes; calls++) {
        if (calls == 64)
            return -1;
        uint32_t got = 0;
        if (rv_file_read(self, f, p, bytes, &got) != RV_OK)
            return -1;
        if (!got)
            return 0;
        p += got;
        bytes -= got;
    }
    return 1;
}

#define SLIDE_MAGIC 0x32444c53u /* SLD2 */
#define THUMB_BYTES (ART_THUMB_PIXELS * sizeof(uint16_t))
#define FULL_BYTES  (ART_NP_PIXELS * sizeof(uint16_t))
#define WARM_BIT    (1u << ART_NP_SLOTS)
#define SESSION_MISSING UINT32_MAX

_Static_assert(ART_NP_SLOTS < 32, "slide writeback mask");

#ifdef __arm__
static RV_ARM uint64_t disk_free_bytes(void)
{
    /* OSOS 2.0.5 CapacityView, bytes available on the data volume. */
    return ((uint64_t (*)(void))0x0804b124)();
}
#else
/* Host file adapter. */
extern uint64_t disk_free_bytes(void);
#endif

/* A filename is a locator, not proof of ownership. Independently verify
 * both names and the exact selected source (including its priority). */
static struct catalog_art_key album_key(const struct rdb *db, const struct rdb_album *al)
{
    const char *artist = rdb_str(db, db->album_artists[al->album_artist_id].name_off);
    const char *title = rdb_str(db, al->name_off);
    uint64_t hash = UINT64_C(14695981039346656037);
    const char *fields[] = {artist, title};
    for (unsigned i = 0; i < 2; i++) {
        const unsigned char *p = (const unsigned char *)fields[i];
        do {
            hash = (hash ^ *p) * UINT64_C(1099511628211);
        } while (*p++);
    }
    return (struct catalog_art_key){hash >> 32, (uint32_t)hash,
                                    rdb_crc32(artist, strlen(artist)),
                                    rdb_crc32(title, strlen(title))};
}

static void live_path(char name[40], const struct catalog_art_key *key)
{
    rv_format(name, 40, "art/live_np_%08lx%08lx.565",
              (unsigned long)key->high, (unsigned long)key->low);
}

static int source_current(struct catalog_art_header *h)
{
    uint32_t stat[0x48 / 4];
    return !File_GetStat(&h->source, stat, NULL) && stat[2] == h->time && stat[6] == h->bytes;
}

static int exported(rv_extension_handle self, uint32_t id, enum art_slot_kind kind,
                    uint16_t *out, bool idle)
{
    char name[40];
    int np = kind == ART_KIND_NP;
    rv_format(name, sizeof name, "art/%s_%lu.565", np ? "np" : "th", (unsigned long)id);
    struct rv_file *f;
    int status = rv_file_open(self, name, RV_FILE_READ, &f);
    if (status != RV_OK)
        return status == RV_NOT_FOUND ? 0 : -1;
    int ok = idle ? 1 : read_all(self, f, out, np ? FULL_BYTES : THUMB_BYTES);
    rv_file_close(self, f);
    return ok;
}

static int reserve_write(struct catalog_art_cache *cache, uint32_t bytes)
{
    /* OSOS may walk the volume for free space. Budget 128 KiB per slide
     * or page for cluster rounding and directory growth. Discard the
     * estimate at disk handoff, and never spend the last 32 MiB. */
    if (!cache->reserved_writes) {
        const uint32_t reserve = 32u * 1024u * 1024u;
        uint64_t available = disk_free_bytes();
        if (available < reserve + bytes)
            return 0;
        if ((cache->scanning || cache->preparing) && available >= reserve + 2u * 1024u * 1024u) {
            uint64_t count = (available - reserve - 1024u * 1024u) >> 17;
            cache->reserved_writes = count > 512 ? 512 : (uint16_t)count;
        }
    }
    if (cache->reserved_writes)
        cache->reserved_writes--;
    return 1;
}

/* Opening each of hundreds of individual slides repeatedly walks a long
 * FAT directory. A page holds only their checked prefixes, never a second
 * full-size image. Stale, missing and torn pages fall back per album. */
enum { PAGE_ALBUMS = 16 };
struct preview_record {
    struct catalog_art_header header;
    uint16_t pixels[ART_THUMB_PIXELS];
};
struct catalog_art_page {
    uint32_t first, count;
    bool dirty, tried;
    struct preview_record rows[PAGE_ALBUMS];
};

static void page_path(char name[40], uint32_t first)
{
    rv_format(name, 40, "previews_%lu.bin", (unsigned long)(first / PAGE_ALBUMS));
}

static void remember_preview(struct catalog_art_cache *cache, uint32_t id,
                             const struct catalog_art_header *h, const uint16_t *pixels)
{
    struct catalog_art_page *page = cache->page;
    if (!page || id - page->first >= page->count || h->preceding)
        return;
    struct preview_record *r = &page->rows[id - page->first];
    r->header = *h;
    memcpy(r->pixels, pixels, THUMB_BYTES);
    page->dirty = true;
}

static int write_live(rv_extension_handle self, struct catalog_art_cache *cache,
                      struct catalog_art_header *h, const uint16_t *thumb, const uint16_t *full)
{
    if (!reserve_write(cache, sizeof *h + THUMB_BYTES + FULL_BYTES))
        return 0;
    char name[40];
    live_path(name, &h->key);
    h->thumb_crc = rdb_crc32(thumb, THUMB_BYTES);
    h->full_crc = rdb_crc32(full, FULL_BYTES);
    h->header_crc = rdb_crc32(h, offsetof(struct catalog_art_header, header_crc));
    struct rv_file *f;
    rv_file_delete(self, name);
    if (rv_file_open(self, name, RV_FILE_WRITE, &f) != RV_OK)
        return 0;
    int ok = rv_file_write(self, f, h, sizeof *h) == RV_OK &&
             rv_file_write(self, f, thumb, THUMB_BYTES) == RV_OK &&
             rv_file_write(self, f, full, FULL_BYTES) == RV_OK;
    rv_file_close(self, f);
    if (!ok)
        rv_file_delete(self, name);
    return ok;
}

struct art_turn {
    rv_extension_handle self;
    const struct rdb *db;
    struct art_worker *worker;
    struct catalog_art_cache *cache;
    uint32_t album;
    uint16_t *preview;
    bool idle, save, preview_ready;
};

static void discard_decoder(void *ctx)
{
    struct art_stream *s = ctx;
    if (s->codec)
        rv_free(s->self, s->codec);
    s->codec = NULL;
    s->format = FORMAT_NONE;
    s->ahead = NULL;
    s->source = NULL;
}

/* A slice owns no file across a tick. Resume the saved stream only after
 * rechecking its stamp. Failed reads and allocation are not evidence that
 * a picture is absent: stop here and try again on the next demand. */
static enum art_decode_result decode(struct art_turn *turn, struct catalog_art_header *h,
                                      int embedded, uint16_t *out)
{
    struct art_stream *s = &turn->cache->stream;
    enum art_decode_result result = ART_DECODE_IO_ERROR;
    if (s->format && (s->time != h->time || s->bytes != h->bytes))
        goto done;
    uint32_t start = turn->idle ? Clock_GetMicroseconds() : 0;
    s->source = &h->source;
    if (!s->ahead && File_OpenLegacyPath(s->source, 0x64617461, 1, &s->file)) {
        s->file = NULL;
        goto done;
    }
    s->refills = 0;
    s->seek = true;
    if (!s->format) {
        uint32_t size;
        if (File_GetLegacyHandleSize(s->file, &size) || size != h->bytes)
            goto close;
        s->self = turn->self;
        s->album = turn->album;
        s->time = h->time;
        s->bytes = size;
        s->row = 0;
        s->io_error = false;
        stream_slice(s, 0, size, 0);
        s->header_done = false;
        if (embedded) {
            s->locator = (struct art_locator){.end = size};
            s->format = FORMAT_LOCATE;
        }
    }
    if (s->format == FORMAT_LOCATE) {
        int located = find_embedded(s);
        if (s->io_error)
            goto close;
        if (located != IMAGE_DONE) {
            result = located == IMAGE_PARTIAL ? ART_DECODE_SLICE : ART_DECODE_NO_ART;
            goto close;
        }
        stream_slice(s, s->locator.offset, s->locator.length, s->locator.unsync);
        s->format = FORMAT_NONE;
    }
    if (!s->format && (s->len < 16 || s->len > 8u * 1024u * 1024u)) {
        result = ART_DECODE_NO_ART;
        goto close;
    }
    if (!s->format && turn->idle)
        s->ahead = (uint8_t *)turn->worker->decode_scratch;
    /* Reuse the open file for more CPU work, not more I/O. Foreground
     * always yields after one unit. Keep a hard bound even on a stuck clock. */
    int image = decode_stream(s, out);
    for (unsigned units = 1; turn->idle && image == IMAGE_PARTIAL && !s->io_error &&
                             units < 64 && s->refills < SLICE_REFILLS &&
                             Clock_GetMicroseconds() - start < 10000u; units++)
        image = decode_stream(s, out);
    if (!s->io_error)
        result = image == IMAGE_PARTIAL ? ART_DECODE_SLICE :
                 image == IMAGE_DONE ? ART_DECODE_OK : ART_DECODE_NO_ART;
close:
    if (s->file)
        File_CloseLegacyHandle(s->file);
    s->file = NULL;
    if (s->ahead && result == ART_DECODE_NO_ART && !source_current(h))
        result = ART_DECODE_IO_ERROR;
done:
    if (result == ART_DECODE_SLICE) {
        turn->worker->cancel_decode = discard_decoder;
        turn->worker->decode_ctx = s;
        turn->worker->decode_idle = turn->idle;
    } else {
        discard_decoder(s);
    }
    return result;
}

/* Embedded covers win across the album, then try each track directory.
 * FAT lookup ignores case. Only ascend from a disc folder: cover.jpg
 * in an artist directory need not belong to the current album. */
static const char *const names[] = {
    "cover.jpg", "folder.jpg", "front.jpg", "album.jpg", "cover.png", "folder.png",
    "front.png", "cover.jpeg", "folder.jpeg", "albumart.jpg", "cover.bmp", "folder.bmp",
    "album.png", "front.jpeg", "album.jpeg", "front.bmp", "album.bmp",
};

static unsigned directory(const char *path, unsigned length)
{
    while (length && path[length - 1] != '/')
        length--;
    return length;
}

static unsigned disc_parent(const char *path, unsigned prefix)
{
    unsigned parent = directory(path, prefix - 1);
    if (parent <= 1)
        return 0;
    const char *p = path + parent;
    char label[5];
    unsigned n = 0;
    while (n < sizeof label - 1 && ((*p >= 'A' && *p <= 'Z') || (*p >= 'a' && *p <= 'z')))
        label[n++] = (char)(*p++ | 32);
    label[n] = 0;
    if (strcmp(label, "cd") && strcmp(label, "disc") && strcmp(label, "disk"))
        return 0;
    while (*p == ' ' || *p == '-' || *p == '_')
        p++;
    return *p >= '0' && *p <= '9' ? parent : 0;
}

enum probe_phase { EXPORTED, LIVE, SOURCE, THUMB_FALLBACK };

/* Once resolution reaches the media, a thumbnail, a new center and an
 * interrupted idle scan all want the very same full-size source. */
static struct catalog_art_probe *probe_for(struct catalog_art_cache *cache, uint32_t album)
{
    struct catalog_art_probe *oldest = cache->probes;
    for (unsigned i = 0; i < ART_QUEUE_CAP; i++) {
        struct catalog_art_probe *p = &cache->probes[i];
        if (p->used && p->album == album) {
            p->used = ++cache->clock;
            return p;
        }
        if (p->used < oldest->used)
            oldest = p;
    }
    *oldest = (struct catalog_art_probe){.album = album, .used = ++cache->clock};
    return oldest;
}

static const char *track_path(const struct rdb *db, const struct rdb_album *al, unsigned i)
{
    return rdb_str(db, db->tracks[db->album_tracks[al->first_track_idx + i]].path_off);
}

/* The resolver and slide verifier must enumerate the same candidates in
 * the same order, including absent files that might appear after a sync. */
enum candidate { END, SKIPPED, EMBEDDED, FOLDER };

static enum candidate next_source(const struct rdb *db, const struct rdb_album *al,
                                  struct catalog_art_cursor *p, struct legacy_path *source)
{
    /* Advance every time, including on malformed paths and missing files.
     * A long compilation must not monopolize a UI callback. */
    for (unsigned tries = 0; tries < 3; tries++) {
        int embedded = p->track < al->track_count;
        if (!embedded && p->dir >= al->track_count)
            return END;
        const char *path = track_path(db, al, embedded ? p->track++ : p->dir);
        unsigned len = strlen(path);
        if (*path != '/' || len >= sizeof source->text) {
            if (!embedded)
                p->dir++;
            continue;
        }
        if (embedded) {
            memcpy(source->text, path, len + 1);
        } else {
            unsigned prefix = directory(path, len);
            if (!p->name && !p->parent && p->dir) {
                const char *prev = track_path(db, al, p->dir - 1);
                if (directory(prev, strlen(prev)) == prefix && !memcmp(prev, path, prefix)) {
                    p->dir++;
                    continue;
                }
            }
            if (p->parent)
                prefix = disc_parent(path, prefix);
            const char *name = names[p->name++];
            if (p->name == sizeof names / sizeof *names) {
                p->name = 0;
                if (!p->parent && disc_parent(path, prefix))
                    p->parent = 1;
                else {
                    p->parent = 0;
                    p->dir++;
                }
            }
            unsigned n = strlen(name) + 1;
            if (prefix + n > sizeof source->text)
                continue;
            memcpy(source->text, path, prefix);
            memcpy(source->text + prefix, name, n);
        }
        return embedded ? EMBEDDED : FOLDER;
    }
    return SKIPPED;
}

static void advance(struct catalog_art_cursor *cursor, const struct legacy_path *path,
                    enum candidate kind, const uint32_t *stat)
{
    uint32_t fields[] = {cursor->priority_crc, rdb_crc32(path->text, strlen(path->text)),
                         kind, stat != NULL, stat ? stat[2] : 0, stat ? stat[6] : 0};
    cursor->priority_crc = rdb_crc32(fields, sizeof fields);
    cursor->preceding++;
}

static enum art_decode_result resolve(struct art_turn *turn, const struct rdb_album *al,
                                       struct catalog_art_probe *p, uint16_t *out)
{
    struct catalog_art_header *h = &turn->cache->staging;
    struct catalog_art_cursor next = p->cursor;
    memset(&h->source, 0, sizeof h->source);
    enum candidate kind = next_source(turn->db, al, &next, &h->source);
    if (kind == END)
        return ART_DECODE_NO_ART;
    if (kind != SKIPPED) {
        uint32_t stat[0x48 / 4];
        struct art_stream *s = &turn->cache->stream;
        bool exists = s->ahead || !File_GetStat(&h->source, stat, NULL);
        if (exists) {
            if (s->ahead) {
                stat[2] = s->time;
                stat[6] = s->bytes;
            }
            h->time = stat[2];
            h->bytes = stat[6];
            enum art_decode_result result = decode(turn, h, kind == EMBEDDED, out);
            if (result == ART_DECODE_OK) {
                h->magic = SLIDE_MAGIC;
                h->key = album_key(turn->db, al);
                h->preceding = p->cursor.preceding;
                h->priority_crc = p->cursor.priority_crc;
            }
            if (result != ART_DECODE_NO_ART)
                return result;
        } else {
            if (turn->cache->stream.format) {
                discard_decoder(&turn->cache->stream);
                return ART_DECODE_IO_ERROR;
            }
            /* Legacy stat does not distinguish absence from I/O failure.
             * If the path still opens, do not record an absent candidate. */
            void *file;
            if (!File_OpenLegacyPath(&h->source, 0x64617461, 1, &file)) {
                File_CloseLegacyHandle(file);
                return ART_DECODE_IO_ERROR;
            }
        }
        advance(&next, &h->source, kind, exists ? stat : NULL);
    }
    p->cursor = next;
    return ART_DECODE_MORE;
}

/* Replay only metadata, never tag or image data. A new embedded cover
 * or a higher-priority folder picture must supersede an unchanged source.
 * Limit the stats per tick even for a compilation with thousands of songs. */
static enum art_decode_result verify_source(struct art_turn *turn, const struct rdb_album *al,
                                             struct catalog_art_cursor *cursor,
                                             struct catalog_art_header *h)
{
    struct legacy_path expected = {0};
    for (unsigned i = 0; i < 8; i++) {
        enum candidate kind = next_source(turn->db, al, cursor, &expected);
        if (kind == END)
            return ART_DECODE_NO_ART;
        if (kind == SKIPPED)
            continue;
        if (cursor->preceding == h->preceding) {
            if (cursor->priority_crc != h->priority_crc || strcmp(expected.text, h->source.text))
                return ART_DECODE_NO_ART;
            return source_current(h) ? ART_DECODE_OK : ART_DECODE_NO_ART;
        }
        uint32_t stat[0x48 / 4];
        bool exists = !File_GetStat(&expected, stat, NULL);
        advance(cursor, &expected, kind, exists ? stat : NULL);
    }
    return ART_DECODE_MORE;
}

/* One zeroed word per album: unknown, a confirmed miss, or the checksum
 * of the exact slide header verified this session. Reserved checksums
 * take the ordinary verification path. Allocation failure costs only I/O. */
static void start_session(rv_extension_handle self, struct catalog_art_cache *cache,
                          const struct rdb *db)
{
    if (!cache->session_count && db->album_count) {
        cache->session_count = db->album_count;
        cache->session_owner = self;
        cache->session = rv_alloc(self, db->album_count * sizeof *cache->session);
    }
}

static void end_session(struct catalog_art_cache *cache)
{
    if (cache->session)
        rv_free(cache->session_owner, cache->session);
    cache->session = NULL;
    cache->session_count = 0;
}

static void remember_slide(struct catalog_art_cache *cache, uint32_t album,
                           const struct catalog_art_header *h)
{
    if (cache->session)
        cache->session[album] = h->header_crc == SESSION_MISSING ? 0 : h->header_crc;
}

/* Only read pixels into a requested destination. A warm pass without
 * preview space checks identity, ownership and freshness alone. */
static enum art_decode_result read_live(struct art_turn *turn, const struct rdb_album *al,
                                        struct catalog_art_probe *p, enum art_slot_kind kind,
                                        uint16_t *out, uint16_t *full)
{
    struct catalog_art_key key = album_key(turn->db, al);
    char name[40];
    live_path(name, &key);
    struct rv_file *f;
    rv_extension_handle self = turn->self;
    int status = rv_file_open(self, name, RV_FILE_READ, &f);
    if (status != RV_OK)
        return status == RV_NOT_FOUND ? ART_DECODE_NO_ART : ART_DECODE_IO_ERROR;
    struct catalog_art_header *h = &turn->cache->staging;
    int read = read_all(self, f, h, sizeof *h);
    enum art_decode_result result = read < 0 ? ART_DECODE_IO_ERROR : ART_DECODE_NO_ART;
    if (read <= 0 || h->magic != SLIDE_MAGIC ||
        h->header_crc != rdb_crc32(h, offsetof(struct catalog_art_header, header_crc)) ||
        h->source.volume || h->source.text[0] != '/' || h->source.text[257])
        goto close;
    if (memcmp(&key, &h->key, sizeof key)) {
        /* Never replace another album's valid entry on a filename collision. */
        p->collision = key.high == h->key.high && key.low == h->key.low;
        goto close;
    }
    if (turn->cache->session && h->header_crc &&
        turn->cache->session[turn->album] == h->header_crc) {
        result = ART_DECODE_OK;
    } else {
        result = verify_source(turn, al, &p->cursor, h);
        if (result == ART_DECODE_OK)
            remember_slide(turn->cache, turn->album, h);
    }
    if (result != ART_DECODE_OK || (turn->idle && !turn->preview))
        goto close;
    if (kind == ART_KIND_THUMB || turn->preview) {
        uint16_t *thumb = turn->preview ? turn->preview : out;
        read = read_all(self, f, thumb, THUMB_BYTES);
        if (read < 0) {
            result = ART_DECODE_IO_ERROR;
            goto close;
        }
        if (read && h->thumb_crc == rdb_crc32(thumb, THUMB_BYTES)) {
            turn->preview_ready = turn->preview != NULL;
            if (turn->preview_ready)
                remember_preview(turn->cache, turn->album, h, thumb);
            goto close;
        }
    }
    if (rv_file_seek(self, f, sizeof *h + THUMB_BYTES) != RV_OK) {
        result = ART_DECODE_IO_ERROR;
        goto close;
    }
    read = read_all(self, f, full, FULL_BYTES);
    if (read < 0)
        result = ART_DECODE_IO_ERROR;
    else if (!read || h->full_crc != rdb_crc32(full, FULL_BYTES))
        result = ART_DECODE_NO_ART;
    else if (kind == ART_KIND_THUMB || turn->preview)
        result = ART_DECODE_FULL; /* regenerate the damaged thumbnail */
close:
    rv_file_close(self, f);
    return result;
}

void renew_catalog_art_reset(struct catalog_art_cache *cache)
{
    if (cache->page)
        rv_free(cache->session_owner, cache->page);
    discard_decoder(&cache->stream);
    end_session(cache);
    memset(cache, 0, sizeof *cache);
}

static void sync_probes(struct catalog_art_cache *cache, const struct art_worker *worker,
                        const struct rdb *db)
{
    uint32_t database = ((const struct rdb_header *)db->blob)->crc32;
    bool changed = cache->database != database ||
                   (cache->session_count && cache->session_count != db->album_count);
    if (changed || cache->invalidation != worker->invalidation) {
        discard_decoder(&cache->stream);
        if (cache->page) {
            rv_free(cache->session_owner, cache->page);
            cache->page = NULL;
        }
        end_session(cache);
        if (changed) {
            cache->next_album = 0;
            cache->page_attempted = false;
        }
        memset(cache->probes, 0, sizeof cache->probes);
        /* Regular jobs also have a worker slot serial to verify at flush. */
        cache->dirty = changed ? 0 : cache->dirty & ~WARM_BIT;
        cache->database = database;
        cache->invalidation = worker->invalidation;
    }
}

/* Only the first embedded candidate can be verified with a single stat.
 * Longer priority chains stay on the ordinary resumable resolver. */
static bool valid_preview(const struct rdb *db, const struct rdb_album *al,
                          struct catalog_art_header *h, const uint16_t *pixels)
{
    if (al->art_kind == RDB_ART_CACHE || !al->track_count || h->magic != SLIDE_MAGIC ||
        h->preceding || h->priority_crc || h->source.volume || h->source.text[0] != '/' ||
        h->source.text[257] ||
        h->header_crc != rdb_crc32(h, offsetof(struct catalog_art_header, header_crc)))
        return false;
    struct catalog_art_key key = album_key(db, al);
    return !memcmp(&key, &h->key, sizeof key) &&
           !strcmp(track_path(db, al, 0), h->source.text) &&
           h->thumb_crc == rdb_crc32(pixels, THUMB_BYTES) && source_current(h);
}

/* The sort orders can be unrelated. Jump straight to a visible row without
 * disturbing the sequential scan, and publish only through the worker. */
static bool read_preview(struct art_turn *turn, const struct rdb_album *al, uint16_t *out)
{
    char name[40];
    page_path(name, turn->album);
    struct rv_file *f;
    rv_extension_handle self = turn->self;
    if (rv_file_open(self, name, RV_FILE_READ, &f) != RV_OK)
        return false;
    uint32_t offset = (turn->album % PAGE_ALBUMS) * sizeof(struct preview_record);
    struct catalog_art_header *h = &turn->cache->staging;
    bool read = (!offset || rv_file_seek(self, f, offset) == RV_OK) &&
                read_all(self, f, h, sizeof *h) == 1 &&
                read_all(self, f, out, THUMB_BYTES) == 1;
    rv_file_close(self, f);
    if (!read || !valid_preview(turn->db, al, h, out))
        return false;
    turn->cache->stats.page_hits++;
    return true;
}

/* At most two cache opens or one media probe per turn. A valid cache hit
 * never creates a pending write. */
static enum art_decode_result load(struct art_turn *turn, uint32_t album,
                                   enum art_slot_kind kind, uint16_t *out, uint16_t *full)
{
    const struct rdb_album *al = rdb_get_album(turn->db, album);
    if (!al)
        return ART_DECODE_NO_ART;
    struct catalog_art_cache *cache = turn->cache;
    if (cache->session && cache->session[album] == SESSION_MISSING)
        return ART_DECODE_NO_ART;
    struct catalog_art_probe *p = probe_for(cache, album);
    uint32_t id = al->art_offset;
    enum art_decode_result result = ART_DECODE_OK;
    int found;
    if (al->art_kind == RDB_ART_CACHE) {
        /* The user can leave a still-searching center for a list that
         * already has an exported thumbnail. Don't strand it behind the
         * rest of the source scan, or turn that miss into a negative. */
        if (kind == ART_KIND_THUMB && !p->checked_thumb) {
            found = exported(turn->self, id, ART_KIND_THUMB, out, turn->idle);
            if (found < 0)
                goto transient;
            if (found)
                goto hit;
            p->checked_thumb = 1;
            if (p->phase != EXPORTED)
                return ART_DECODE_MORE;
        }
        if (p->phase == EXPORTED) {
            p->phase = LIVE;
            /* A host thumbnail wins even if the full cover needs a
             * separate search. Only read the full export to derive one. */
            if (turn->preview) {
                found = exported(turn->self, id, ART_KIND_THUMB, turn->preview, false);
                if (found < 0)
                    goto transient;
                turn->preview_ready = found;
            }
            bool derive = turn->preview && !turn->preview_ready;
            found = exported(turn->self, id, ART_KIND_NP, full, turn->idle && !derive);
            if (found < 0)
                goto transient;
            if (found) {
                if (derive) {
                    art_make_thumb(turn->preview, full);
                    turn->preview_ready = true;
                }
                if (kind == ART_KIND_THUMB)
                    result = ART_DECODE_FULL;
                goto hit;
            }
            return ART_DECODE_MORE;
        }
    } else if (p->phase == EXPORTED) {
        p->phase = LIVE;
        if (kind == ART_KIND_THUMB && cache->scanning && read_preview(turn, al, out))
            goto hit;
    }
    if (p->phase == LIVE) {
        result = read_live(turn, al, p, kind, out, full);
        if (result == ART_DECODE_IO_ERROR)
            goto transient;
        if (result == ART_DECODE_MORE)
            return result;
        if (result != ART_DECODE_NO_ART) {
            turn->save = result == ART_DECODE_FULL && !cache->write_disabled;
            goto hit;
        }
        p->cursor = (struct catalog_art_cursor){0};
        p->phase = SOURCE;
        return ART_DECODE_MORE;
    }
    if (p->phase == SOURCE) {
        result = resolve(turn, al, p, full);
        if (result == ART_DECODE_IO_ERROR)
            goto transient;
        if (result == ART_DECODE_MORE || result == ART_DECODE_SLICE)
            return result;
        if (result == ART_DECODE_OK) {
            p->used = 0;
            turn->save = !p->collision && !cache->write_disabled;
            return kind == ART_KIND_THUMB ? ART_DECODE_FULL : ART_DECODE_OK;
        }
        if (!p->checked_thumb && al->art_kind == RDB_ART_CACHE) {
            p->phase = THUMB_FALLBACK;
            return ART_DECODE_MORE;
        }
    } else if (p->phase == THUMB_FALLBACK) {
        found = exported(turn->self, id, ART_KIND_THUMB, turn->preview ? turn->preview : out,
                         turn->idle && !turn->preview);
        if (found < 0)
            goto transient;
        if (!found)
            goto missing;
        turn->preview_ready = turn->preview != NULL;
        /* Only upscale a host thumbnail when no original survives. */
        if (!turn->idle && kind == ART_KIND_NP) {
            for (unsigned y = ART_NP_H; y--;)
                for (unsigned x = ART_NP_W; x--;)
                    out[y * ART_NP_W + x] =
                        out[(y * ART_THUMB_H / ART_NP_H) * ART_THUMB_W + x * ART_THUMB_W / ART_NP_W];
        }
        goto hit;
    }
missing:
    p->used = 0;
    return ART_DECODE_NO_ART;

transient:
    p->used = 0;
    return ART_DECODE_IO_ERROR;

hit:
    p->used = 0;
    cache->stats.disk_hits++;
    return result;
}

static void begin_turn(struct art_turn *turn, uint32_t album, enum art_slot_kind kind)
{
    struct art_worker *worker = turn->worker;
    struct art_stream *s = &turn->cache->stream;
    turn->album = album;
    /* Detach while executing: a generation change inside I/O must not
     * release storage still on the decoder's call stack. */
    worker->cancel_decode = NULL;
    if (s->format && (s->album != album || worker->decode_idle != turn->idle ||
                      worker->decode_kind != kind))
        discard_decoder(s);
    worker->decode_kind = kind;
}

static enum art_decode_result decode_request(void *ctx, uint32_t album, enum art_slot_kind kind,
                                             uint16_t *out, uint16_t width, uint16_t height)
{
    (void)width;
    (void)height;
    struct art_turn *turn = ctx;
    begin_turn(turn, album, kind);
    struct art_worker *worker = turn->worker;
    struct catalog_art_cache *cache = turn->cache;
    if (album >= turn->db->album_count && cache->spoken) {
        /* Episode requests use per-track keys after the music slots. Never
         * save these as album-wide slides or probe a sibling episode. */
        unsigned row = album - turn->db->album_count;
        turn->db = cache->spoken;
        if (row >= turn->db->track_count || kind != ART_KIND_NP)
            return ART_DECODE_NO_ART;
        const struct rdb_track *t = &turn->db->tracks[turn->db->album_tracks[row]];
        struct rdb_album single = turn->db->albums[t->album_id];
        single.first_track_idx = row;
        single.track_count = 1;
        struct catalog_art_probe *p = probe_for(cache, album);
        enum art_decode_result result = resolve(turn, &single, p, out);
        if (result != ART_DECODE_MORE && result != ART_DECODE_SLICE) p->used = 0;
        return result;
    }
    /* Navigation can request a slide between its idle decode and write.
     * Transfer the buffer, not the pixels, into the ordinary publish path. */
    struct catalog_art_header *warm = &cache->jobs[ART_NP_SLOTS];
    if ((cache->dirty & WARM_BIT) && cache->job_album[ART_NP_SLOTS] == album) {
        cache->dirty &= ~WARM_BIT;
        if (source_current(warm)) {
            uint16_t *old = worker->decode_scratch;
            worker->decode_scratch = worker->warm_pixels;
            worker->warm_pixels = old;
            cache->staging = *warm;
            turn->save = true;
            return kind == ART_KIND_THUMB ? ART_DECODE_FULL : ART_DECODE_OK;
        }
    }
    return load(turn, album, kind, out, worker->decode_scratch);
}

bool renew_catalog_art_step(rv_extension_handle self, const struct rdb *db,
                            struct art_worker *worker, struct catalog_art_cache *cache)
{
    sync_probes(cache, worker, db);
    struct art_turn turn = {.self = self, .db = db, .worker = worker, .cache = cache};
    uint32_t before = worker->stats.decoded_ok, missing = worker->stats.decoded_no_art;
    art_worker_step(worker, decode_request, &turn);
    if (db->album_count > ART_NEG_SLOTS && worker->stats.decoded_no_art != missing &&
        turn.album < db->album_count && art_worker_is_negative(worker, turn.album)) {
        start_session(self, cache, db);
        if (cache->session)
            cache->session[turn.album] = SESSION_MISSING;
    }
    if (worker->stats.decoded_ok != before)
        cache->published_album = turn.album;
    if (turn.save && worker->stats.decoded_ok != before) {
        /* Only bind jobs after the worker accepts the generation. Saving
         * a later occupant of the same slot would silently poison the disk. */
        for (unsigned i = 0; i < ART_NP_SLOTS; i++) {
            const struct art_np_slot *slot = &worker->np[i];
            if (slot->valid && slot->album_id == turn.album) {
                cache->job_album[i] = turn.album;
                cache->jobs[i] = cache->staging;
                cache->serial[i] = slot->serial;
                cache->dirty |= 1u << i;
                break;
            }
        }
    }
    return worker->published_visible;
}

bool renew_catalog_art_pending(const struct catalog_art_cache *cache)
{
    return cache->dirty != 0;
}

void renew_catalog_art_flush(rv_extension_handle self, struct art_worker *worker,
                             struct catalog_art_cache *cache)
{
    if (!cache->dirty)
        return;
    unsigned i = 0;
    while (!(cache->dirty & (1u << i)))
        i++;
    cache->dirty &= ~(1u << i);
    struct catalog_art_header *h = &cache->jobs[i];
    uint32_t album = cache->job_album[i];
    uint32_t epoch = worker->invalidation;
    const uint16_t *full, *thumb = NULL;
    if (i == ART_NP_SLOTS) {
        if (worker->invalidation != cache->invalidation)
            return;
        full = worker->warm_pixels;
    } else {
        const struct art_np_slot *slot = &worker->np[i];
        if (!slot->valid || slot->album_id != album || slot->serial != cache->serial[i])
            return;
        full = slot->pixels;
        /* Saving a slide must not promote it over a currently visible one. */
        for (unsigned j = 0; j < ART_THUMB_SLOTS; j++)
            if (worker->thumbs[j].valid && worker->thumbs[j].album_id == album) {
                thumb = worker->thumbs[j].pixels;
                break;
            }
    }
    if (!source_current(h)) {
        art_worker_invalidate_album(worker, album);
        return;
    }
    if (epoch != worker->invalidation)
        return;
    uint16_t *preview = art_worker_thumb_buffer(worker, album);
    if (preview) {
        if (thumb)
            memcpy(preview, thumb, THUMB_BYTES);
        else
            art_make_thumb(preview, full);
        art_worker_thumb_ready(worker, album);
        thumb = preview;
    } else if (!thumb) {
        art_make_thumb(worker->thumb_scratch, full);
        thumb = worker->thumb_scratch;
    }
    if (write_live(self, cache, h, thumb, full)) {
        remember_slide(cache, album, h);
        remember_preview(cache, album, h, thumb);
        cache->stats.writes++;
    } else {
        /* A full or read-only volume is not a reason to keep waking up. */
        cache->write_disabled = true;
        cache->dirty = 0;
    }
}

enum art_decode_result renew_catalog_art_warm(rv_extension_handle self, const struct rdb *db,
                                              struct art_worker *worker,
                                              struct catalog_art_cache *cache,
                                              uint32_t album_id)
{
    if (cache->write_disabled)
        return ART_DECODE_IO_ERROR;
    sync_probes(cache, worker, db);
    if (cache->dirty & WARM_BIT)
        return cache->job_album[ART_NP_SLOTS] == album_id ? ART_DECODE_OK : ART_DECODE_MORE;
    if (album_id >= db->album_count || art_worker_is_negative(worker, album_id))
        return ART_DECODE_NO_ART;
    start_session(self, cache, db);
    for (unsigned i = 0; i < ART_NP_SLOTS; i++)
        if (worker->np[i].valid && worker->np[i].album_id == album_id)
            return ART_DECODE_OK;
    struct art_turn turn = {.self = self, .db = db, .worker = worker, .cache = cache, .idle = true};
    uint32_t epoch = worker->invalidation, np = worker->np_gen, thumb = worker->thumb_gen;
    begin_turn(&turn, album_id, ART_KIND_NP);
    turn.preview = art_worker_thumb_buffer(worker, album_id);
    enum art_decode_result result = load(&turn, album_id, ART_KIND_NP,
                                         worker->warm_pixels, worker->warm_pixels);
    if (epoch != worker->invalidation || np != worker->np_gen || thumb != worker->thumb_gen) {
        discard_decoder(&cache->stream);
        worker->cancel_decode = NULL;
        return ART_DECODE_MORE;
    }
    if (turn.preview_ready && result != ART_DECODE_IO_ERROR)
        art_worker_thumb_ready(worker, album_id);
    if (result == ART_DECODE_FULL)
        result = ART_DECODE_OK;
    if (result == ART_DECODE_SLICE)
        return ART_DECODE_MORE;
    if (result == ART_DECODE_NO_ART) {
        art_worker_remember_missing(worker, album_id);
        if (cache->session && art_worker_is_negative(worker, album_id))
            cache->session[album_id] = SESSION_MISSING;
    }
    if (turn.save) {
        cache->job_album[ART_NP_SLOTS] = album_id;
        cache->jobs[ART_NP_SLOTS] = cache->staging;
        cache->dirty |= WARM_BIT;
        cache->stats.warms++;
    }
    return result;
}

static void save_page(rv_extension_handle self, struct catalog_art_cache *cache)
{
    struct catalog_art_page *page = cache->page;
    uint32_t bytes = page->count * sizeof *page->rows;
    if (!page->dirty || cache->write_disabled || !reserve_write(cache, bytes))
        return;
    char name[40];
    page_path(name, page->first);
    struct rv_file *f;
    rv_file_delete(self, name);
    if (rv_file_open(self, name, RV_FILE_WRITE, &f) != RV_OK)
        return;
    int status = rv_file_write(self, f, page->rows, bytes);
    rv_file_close(self, f);
    if (status != RV_OK)
        rv_file_delete(self, name);
}

static void load_page(rv_extension_handle self, struct catalog_art_page *page,
                      uint32_t first, uint32_t remaining)
{
    page->first = first;
    page->count = remaining < PAGE_ALBUMS ? remaining : PAGE_ALBUMS;
    page->dirty = page->tried = false;
    uint32_t bytes = page->count * sizeof *page->rows;
    char name[40];
    page_path(name, first);
    struct rv_file *f;
    if (rv_file_open(self, name, RV_FILE_READ, &f) == RV_OK) {
        int read = read_all(self, f, page->rows, bytes);
        rv_file_close(self, f);
        if (read == 1)
            return;
    }
    memset(page->rows, 0, bytes);
}

static bool use_preview(const struct rdb *db, struct art_worker *worker,
                        struct catalog_art_cache *cache, unsigned id)
{
    struct preview_record *r = &cache->page->rows[id - cache->page->first];
    struct catalog_art_header *h = &r->header;
    uint32_t epoch = worker->invalidation;
    if (!valid_preview(db, &db->albums[id], h, r->pixels) || epoch != worker->invalidation)
        return false;
    uint16_t *out = art_worker_thumb_buffer(worker, id);
    if (out) {
        memcpy(out, r->pixels, THUMB_BYTES);
        art_worker_thumb_ready(worker, id);
    }
    remember_slide(cache, id, h);
    cache->stats.page_hits++;
    cache->stats.disk_hits++;
    return true;
}

void renew_catalog_art_scan(rv_extension_handle self, const struct rdb *db,
                            struct art_worker *worker, struct catalog_art_cache *cache)
{
    sync_probes(cache, worker, db);
    unsigned id = cache->next_album;
    struct catalog_art_page *page = cache->page;
    if (page && page->count && id == page->first + page->count) {
        bool save = page->dirty;
        if (save)
            save_page(self, cache);
        page->count = 0;
        if (save)
            return;
    }
    if (id >= db->album_count || cache->write_disabled) {
        if (page)
            rv_free(self, page);
        cache->page = NULL;
        cache->scanning = false;
        cache->reserved_writes = 0;
        return;
    }
    if (!id && !cache->page_attempted && worker->preview_count == db->album_count) {
        cache->page_attempted = true;
        start_session(self, cache, db);
        cache->page = page = rv_alloc(self, sizeof *page);
    }
    if (page && !page->count) {
        load_page(self, page, id, db->album_count - id);
        return;
    }
    if (page && !page->tried) {
        if (use_preview(db, worker, cache, id)) {
            cache->next_album++;
            return;
        }
        page->tried = true;
    }
    if (renew_catalog_art_warm(self, db, worker, cache, id) != ART_DECODE_MORE) {
        if (page)
            page->tried = false;
        cache->next_album++;
    }
}
