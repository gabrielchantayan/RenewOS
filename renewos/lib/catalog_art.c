/* SPDX-License-Identifier: GPL-3.0-only */
#include "catalog.h"
#include "osos-2.0.5.h"
#include "rv_libc.h"
#include "catalog_decode.inc"

static int read_all(rv_extension_handle self, struct rv_file *f, void *dest, uint32_t bytes)
{
    uint8_t *p = dest;
    while (bytes) {
        uint32_t got = 0;
        if (rv_file_read(self, f, p, bytes, &got) != RV_OK || !got)
            return 0;
        p += got;
        bytes -= got;
    }
    return 1;
}

#define SLIDE_MAGIC 0x31444c53u /* SLD1 */
#define THUMB_BYTES (ART_THUMB_PIXELS * sizeof(uint16_t))
#define FULL_BYTES  (ART_NP_PIXELS * sizeof(uint16_t))
#define WARM_BIT    (1u << ART_NP_SLOTS)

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

static void live_path(char name[40], uint32_t album)
{
    rv_format(name, 40, "art/live_np_%lu.565", (unsigned long)album);
}

static int source_current(struct catalog_art_header *h)
{
    uint32_t stat[0x48 / 4];
    return !File_GetStat(&h->source, stat, NULL) && stat[2] == h->time && stat[6] == h->bytes;
}

static int exported(rv_extension_handle self, uint32_t id, enum art_slot_kind kind, uint16_t *out)
{
    char name[40];
    int np = kind == ART_KIND_NP;
    rv_format(name, sizeof name, "art/%s_%lu.565", np ? "np" : "th", (unsigned long)id);
    struct rv_file *f;
    if (rv_file_open(self, name, RV_FILE_READ, &f) != RV_OK)
        return 0;
    int ok = read_all(self, f, out, np ? FULL_BYTES : THUMB_BYTES);
    rv_file_close(self, f);
    return ok;
}

/* The header CRC covers both pixel checksums, the exact RDB CRC (including
 * bit zero), album ID and source stamp. Never stat a torn header. A list
 * hit reads only 40x40 pixels; a full hit skips them and checks its own CRC. */
static enum art_decode_result read_live(rv_extension_handle self, struct catalog_art_cache *cache,
                                        uint32_t album, enum art_slot_kind kind,
                                        uint16_t *out, uint16_t *full)
{
    char name[40];
    live_path(name, album);
    struct rv_file *f;
    if (rv_file_open(self, name, RV_FILE_READ, &f) != RV_OK)
        return ART_DECODE_MORE;
    struct catalog_art_header *h = &cache->staging;
    int ok = read_all(self, f, h, sizeof *h) &&
             h->magic == SLIDE_MAGIC && h->database == cache->database && h->album == album &&
             h->header_crc == rdb_crc32(h, offsetof(struct catalog_art_header, header_crc)) &&
             !h->source.volume && h->source.text[0] == '/' && !h->source.text[257] &&
             source_current(h);
    enum art_decode_result result = ART_DECODE_MORE;
    if (ok) {
        if (kind == ART_KIND_THUMB && read_all(self, f, out, THUMB_BYTES) &&
            h->thumb_crc == rdb_crc32(out, THUMB_BYTES)) {
            result = ART_DECODE_OK;
        } else if (rv_file_seek(self, f, sizeof *h + THUMB_BYTES) == RV_OK &&
                   read_all(self, f, full, FULL_BYTES) && h->full_crc == rdb_crc32(full, FULL_BYTES)) {
            /* A broken thumbnail can be repaired without opening the
             * original media when the full representation is intact. */
            result = kind == ART_KIND_THUMB ? ART_DECODE_FULL : ART_DECODE_OK;
        }
    }
    rv_file_close(self, f);
    return result;
}

static int write_live(rv_extension_handle self, struct catalog_art_header *h,
                      const uint16_t *thumb, const uint16_t *full)
{
    /* Don't delete even a stale slide when the volume is nearly full. */
    if (disk_free_bytes() < 32u * 1024u * 1024u + sizeof *h + THUMB_BYTES + FULL_BYTES)
        return 0;
    char name[40];
    live_path(name, h->album);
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

static int decode(rv_extension_handle self, struct catalog_art_header *h, int embedded,
                  uint16_t *out)
{
    static struct art_stream stream;
    void *file;
    if (File_OpenLegacyPath(&h->source, 0x64617461, 1, &file))
        return 0;
    int ok = 0;
    uint32_t size;
    if (!File_GetLegacyHandleSize(file, &size)) {
        stream.self = self;
        stream.file = file;
        stream.next = UINT32_MAX;
        stream_slice(&stream, 0, size, 0);
        uint32_t offset = 0, length = size;
        int unsync = 0;
        if ((!embedded || find_embedded(&stream, &offset, &length, &unsync)) &&
            length >= 16 && length <= 8u * 1024u * 1024u && offset <= size &&
            length <= size - offset) {
            if (embedded)
                stream_slice(&stream, offset, length, unsync);
            /* Bind a deferred save to this source before decoding. Flush
             * compares it again before touching the extension data file. */
            uint32_t stat[0x48 / 4];
            h->magic = 0;
            if (!File_GetStat(&h->source, stat, NULL) && stat[6] == size) {
                h->magic = SLIDE_MAGIC;
                h->time = stat[2];
                h->bytes = size;
            }
            ok = decode_stream(&stream, out, ART_NP_W);
        }
    }
    File_CloseLegacyHandle(file);
    return ok;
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

/* Serialized by the art worker. Don't hold an open file, a database pointer,
 * or an allocation between ticks: a scroll may cancel any request. */
enum probe_phase { EXPORTED, LIVE, SOURCE, THUMB_FALLBACK, MISSING };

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

static enum art_decode_result resolve(rv_extension_handle self, const struct rdb *db,
                                       const struct rdb_album *al, struct catalog_art_probe *p,
                                       struct catalog_art_header *h, uint16_t *out)
{
    struct legacy_path *source = &h->source;
    /* Advance every time, including on malformed paths and missing files.
     * A long compilation must not monopolize a UI callback. */
    for (unsigned tries = 0; tries < 3; tries++) {
        int embedded = p->track < al->track_count;
        if (!embedded && p->dir >= al->track_count)
            return ART_DECODE_NO_ART;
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
        /* At most one media file (including failed opens) per UI turn. */
        return decode(self, h, embedded, out) ? ART_DECODE_OK : ART_DECODE_MORE;
    }
    return ART_DECODE_MORE;
}

void renew_catalog_art_reset(struct catalog_art_cache *cache)
{
    memset(cache, 0, sizeof *cache);
}

static void sync_probes(struct catalog_art_cache *cache, const struct art_worker *worker,
                        const struct rdb *db)
{
    uint32_t database = ((const struct rdb_header *)db->blob)->crc32;
    if (cache->database != database || cache->invalidation != worker->invalidation) {
        memset(cache->probes, 0, sizeof cache->probes);
        /* Regular jobs also have a worker slot serial to verify at flush. */
        cache->dirty = cache->database == database ? cache->dirty & ~WARM_BIT : 0;
        cache->database = database;
        cache->invalidation = worker->invalidation;
    }
}

struct art_turn {
    rv_extension_handle self;
    const struct rdb *db;
    struct art_worker *worker;
    struct catalog_art_cache *cache;
    bool save;
};

/* At most two read-only exported file opens, one live slide, or one media
 * probe per turn. A valid cache hit never creates a pending write. */
static enum art_decode_result load(struct art_turn *turn, uint32_t album,
                                   enum art_slot_kind kind, uint16_t *out, uint16_t *full)
{
    const struct rdb_album *al = rdb_get_album(turn->db, album);
    if (!al)
        return ART_DECODE_NO_ART;
    struct catalog_art_cache *cache = turn->cache;
    struct catalog_art_probe *p = probe_for(cache, album);
    uint32_t id = al->art_kind == RDB_ART_CACHE ? al->art_offset : album;
    enum art_decode_result result = ART_DECODE_OK;
    if (al->art_kind != RDB_ART_NONE) {
        /* The user can leave a still-searching center for a list that
         * already has an exported thumbnail. Don't strand it behind the
         * rest of the source scan, or turn that miss into a negative. */
        if (kind == ART_KIND_THUMB && !p->checked_thumb) {
            if (exported(turn->self, id, ART_KIND_THUMB, out))
                goto hit;
            p->checked_thumb = 1;
            if (p->phase != EXPORTED)
                return ART_DECODE_MORE;
        }
        if (p->phase == EXPORTED) {
            p->phase = LIVE;
            if (exported(turn->self, id, ART_KIND_NP, full)) {
                if (kind == ART_KIND_THUMB)
                    result = ART_DECODE_FULL;
                goto hit;
            }
            return ART_DECODE_MORE;
        }
    } else if (p->phase == EXPORTED) {
        p->phase = LIVE;
    }
    if (p->phase == LIVE) {
        result = read_live(turn->self, cache, album, kind, out, full);
        if (result != ART_DECODE_MORE) {
            turn->save = result == ART_DECODE_FULL && !cache->write_disabled;
            goto hit;
        }
        p->phase = SOURCE;
        return ART_DECODE_MORE;
    }
    if (p->phase == SOURCE) {
        struct catalog_art_header *h = &cache->staging;
        memset(&h->source, 0, sizeof h->source);
        result = resolve(turn->self, turn->db, al, p, h, full);
        if (result == ART_DECODE_MORE)
            return result;
        if (result == ART_DECODE_OK) {
            p->used = 0;
            if (h->magic && !cache->write_disabled) {
                h->database = cache->database;
                h->album = album;
                turn->save = true;
            }
            return kind == ART_KIND_THUMB ? ART_DECODE_FULL : ART_DECODE_OK;
        }
        if (!p->checked_thumb && al->art_kind != RDB_ART_NONE) {
            p->phase = THUMB_FALLBACK;
            return ART_DECODE_MORE;
        }
    } else if (p->phase == THUMB_FALLBACK && exported(turn->self, id, ART_KIND_THUMB, out)) {
        /* Only upscale a host thumbnail when no original survives. */
        if (kind == ART_KIND_NP) {
            for (unsigned y = ART_NP_H; y--;)
                for (unsigned x = ART_NP_W; x--;)
                    out[y * ART_NP_W + x] =
                        out[(y * ART_THUMB_H / ART_NP_H) * ART_THUMB_W + x * ART_THUMB_W / ART_NP_W];
        }
        goto hit;
    }
    p->phase = MISSING;
    return ART_DECODE_NO_ART;

hit:
    p->used = 0;
    cache->stats.disk_hits++;
    return result;
}

static enum art_decode_result decode_request(void *ctx, uint32_t album, enum art_slot_kind kind,
                                             uint16_t *out, uint16_t width, uint16_t height)
{
    (void)width;
    (void)height;
    struct art_turn *turn = ctx;
    struct art_worker *worker = turn->worker;
    struct catalog_art_cache *cache = turn->cache;
    /* Navigation can request a slide between its idle decode and write.
     * Transfer the buffer, not the pixels, into the ordinary publish path. */
    struct catalog_art_header *warm = &cache->jobs[ART_NP_SLOTS];
    if ((cache->dirty & WARM_BIT) && warm->album == album) {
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
    struct art_turn turn = {self, db, worker, cache, false};
    uint32_t before = worker->stats.decoded_ok;
    art_worker_step(worker, decode_request, &turn);
    if (turn.save && worker->stats.decoded_ok != before) {
        /* Only bind jobs after the worker accepts the generation. Saving
         * a later occupant of the same slot would silently poison the disk. */
        for (unsigned i = 0; i < ART_NP_SLOTS; i++) {
            const struct art_np_slot *slot = &worker->np[i];
            if (slot->valid && slot->album_id == cache->staging.album) {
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
    const uint16_t *full, *thumb = NULL;
    if (i == ART_NP_SLOTS) {
        if (worker->invalidation != cache->invalidation)
            return;
        full = worker->warm_pixels;
    } else {
        const struct art_np_slot *slot = &worker->np[i];
        if (!slot->valid || slot->album_id != h->album || slot->serial != cache->serial[i])
            return;
        full = slot->pixels;
        /* Saving a slide must not promote it over a currently visible one. */
        for (unsigned j = 0; j < ART_THUMB_SLOTS; j++)
            if (worker->thumbs[j].valid && worker->thumbs[j].album_id == h->album) {
                thumb = worker->thumbs[j].pixels;
                break;
            }
    }
    if (!source_current(h)) {
        art_worker_invalidate_album(worker, h->album);
        return;
    }
    if (!thumb) {
        art_make_thumb(worker->thumb_scratch, full);
        thumb = worker->thumb_scratch;
    }
    if (write_live(self, h, thumb, full)) {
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
        return cache->jobs[ART_NP_SLOTS].album == album_id ? ART_DECODE_OK : ART_DECODE_MORE;
    if (art_worker_is_negative(worker, album_id))
        return ART_DECODE_NO_ART;
    for (unsigned i = 0; i < ART_NP_SLOTS; i++)
        if (worker->np[i].valid && worker->np[i].album_id == album_id)
            return ART_DECODE_OK;
    struct art_turn turn = {self, db, worker, cache, false};
    enum art_decode_result result = load(&turn, album_id, ART_KIND_NP,
                                         worker->warm_pixels, worker->warm_pixels);
    if (turn.save) {
        cache->jobs[ART_NP_SLOTS] = cache->staging;
        cache->dirty |= WARM_BIT;
        cache->stats.warms++;
    }
    return result;
}
