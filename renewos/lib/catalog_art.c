/* SPDX-License-Identifier: GPL-3.0-only */
#include "catalog.h"
#include "osos-2.0.5.h"
#include "rv_libc.h"
#include "catalog_decode.inc"

/* Serialized by the art worker. Don't hold an open file, a database pointer,
 * or an allocation between ticks: a scroll may cancel any request. */
struct legacy_path {
    uint16_t volume;
    char text[258];
};

struct cover {
    uint32_t database, time, bytes, checksum;
    struct legacy_path source;
};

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

static int read_pixels(rv_extension_handle self, const char *name, uint16_t *out,
                       uint32_t bytes, uint32_t database)
{
    struct rv_file *f;
    if (rv_file_open(self, name, RV_FILE_READ, &f) != RV_OK)
        return 0;
    struct cover cached;
    int ok = 1;
    if (database) {
        uint32_t stat[0x48 / 4];
        ok = read_all(self, f, &cached, sizeof cached) &&
             cached.database == database && !cached.source.volume &&
             cached.source.text[0] == '/' && !cached.source.text[257] &&
             !File_GetStat(&cached.source, stat, NULL) && stat[2] == cached.time &&
             stat[6] == cached.bytes;
    }
    if (ok)
        ok = read_all(self, f, out, bytes) &&
             (!database || cached.checksum == rdb_crc32(out, bytes));
    rv_file_close(self, f);
    return ok;
}

static void save_pixels(rv_extension_handle self, const char *name, const uint16_t *out,
                        uint32_t bytes, struct cover *cover)
{
    uint32_t stat[0x48 / 4];
    if (File_GetStat(&cover->source, stat, NULL))
        return;
    cover->time = stat[2];
    cover->bytes = stat[6];
    cover->checksum = rdb_crc32(out, bytes);
    struct rv_file *f;
    rv_file_delete(self, name);
    if (rv_file_open(self, name, RV_FILE_WRITE, &f) != RV_OK)
        return;
    int ok = rv_file_write(self, f, cover, sizeof *cover) == RV_OK &&
             rv_file_write(self, f, out, bytes) == RV_OK;
    rv_file_close(self, f);
    if (!ok)
        rv_file_delete(self, name);
}

static int decode(rv_extension_handle self, struct legacy_path *path, int embedded,
                  uint16_t *out, int edge)
{
    static struct art_stream stream;
    void *file;
    if (File_OpenLegacyPath(path, 0x64617461, 1, &file))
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
            ok = decode_stream(&stream, out, edge);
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

struct probe {
    uint32_t database, album, used, track, dir;
    uint8_t name, parent, kind;
};

static struct probe *probe_for(uint32_t database, uint32_t album, enum art_slot_kind kind)
{
    static struct probe probes[ART_QUEUE_CAP];
    static uint32_t clock;
    struct probe *oldest = probes;
    for (unsigned i = 0; i < ART_QUEUE_CAP; i++) {
        struct probe *p = &probes[i];
        if (p->used && p->database == database && p->album == album && p->kind == kind) {
            p->used = ++clock;
            return p;
        }
        if (p->used < oldest->used)
            oldest = p;
    }
    *oldest = (struct probe){.database = database, .album = album, .kind = kind, .used = ++clock};
    return oldest;
}

static const char *track_path(const struct rdb *db, const struct rdb_album *al, unsigned i)
{
    return rdb_str(db, db->tracks[db->album_tracks[al->first_track_idx + i]].path_off);
}

static enum art_decode_result resolve(rv_extension_handle self, const struct rdb *db,
                                       const struct rdb_album *al, struct probe *p,
                                       struct legacy_path *source, uint16_t *out, int edge)
{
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
        if (decode(self, source, embedded, out, edge))
            return ART_DECODE_OK;
    }
    return ART_DECODE_MORE;
}

static int cached(rv_extension_handle self, const struct rdb_album *al, uint32_t album_id,
                  enum art_slot_kind kind, uint16_t *out, uint32_t database)
{
    const char *prefix = kind == ART_KIND_NP ? "np" : "th";
    uint32_t bytes = (kind == ART_KIND_NP ? ART_NP_PIXELS : ART_THUMB_PIXELS) * sizeof *out;
    char name[40];
    if (al->art_kind != RDB_ART_NONE) {
        uint32_t id = al->art_kind == RDB_ART_CACHE ? al->art_offset : album_id;
        rv_format(name, sizeof name, "art/%s_%lu.565", prefix, (unsigned long)id);
        if (read_pixels(self, name, out, bytes, 0))
            return 1;
    }
    rv_format(name, sizeof name, "art/live_%s_%lu.565", prefix, (unsigned long)album_id);
    return read_pixels(self, name, out, bytes, database);
}

/* A missing thumbnail must not negative-cache a valid Now Playing cover.
 * Conversely, upscale a thumb only when no full-quality source is left. */
static int alternate(rv_extension_handle self, const struct rdb_album *al, uint32_t album_id,
                     enum art_slot_kind kind, uint16_t *out, uint32_t database)
{
    if (kind == ART_KIND_THUMB) {
        uint16_t *full = rv_alloc(self, ART_NP_PIXELS * sizeof *full);
        if (!full)
            return 0;
        int ok = cached(self, al, album_id, ART_KIND_NP, full, database);
        if (ok)
            for (unsigned y = 0; y < ART_THUMB_W; y++)
                for (unsigned x = 0; x < ART_THUMB_W; x++)
                    out[y * ART_THUMB_W + x] =
                        full[(y * ART_NP_W / ART_THUMB_W) * ART_NP_W + x * ART_NP_W / ART_THUMB_W];
        rv_free(self, full);
        return ok;
    }
    if (!cached(self, al, album_id, ART_KIND_THUMB, out, database))
        return 0;
    for (unsigned y = ART_NP_W; y--;)
        for (unsigned x = ART_NP_W; x--;)
            out[y * ART_NP_W + x] =
                out[(y * ART_THUMB_W / ART_NP_W) * ART_THUMB_W + x * ART_THUMB_W / ART_NP_W];
    return 1;
}

enum art_decode_result renew_catalog_art(rv_extension_handle self, const struct rdb *db,
                                         uint32_t album_id, enum art_slot_kind kind,
                                         uint16_t *pixels, uint16_t width, uint16_t height)
{
    const struct rdb_album *al = rdb_get_album(db, album_id);
    if (!al || !pixels || width != height || width != (kind == ART_KIND_NP ? ART_NP_W : ART_THUMB_W))
        return ART_DECODE_NO_ART;
    uint32_t crc = ((const struct rdb_header *)db->blob)->crc32;
    struct probe *p = probe_for(crc, album_id, kind);
    struct cover cover = {.database = crc | 1u};
    if (!p->track && !p->dir && !p->name &&
        (cached(self, al, album_id, kind, pixels, cover.database) ||
         (kind == ART_KIND_THUMB && alternate(self, al, album_id, kind, pixels, cover.database)))) {
        p->used = 0;
        return ART_DECODE_OK;
    }
    enum art_decode_result result = resolve(self, db, al, p, &cover.source, pixels, width);
    if (result == ART_DECODE_MORE)
        return result;
    p->used = 0;
    if (result == ART_DECODE_NO_ART)
        return kind == ART_KIND_NP && alternate(self, al, album_id, kind, pixels, cover.database)
                   ? ART_DECODE_OK : ART_DECODE_NO_ART;
    char name[40];
    rv_format(name, sizeof name, "art/live_%s_%lu.565", kind == ART_KIND_NP ? "np" : "th",
              (unsigned long)album_id);
    save_pixels(self, name, pixels, (uint32_t)width * height * sizeof *pixels, &cover);
    return ART_DECODE_OK;
}
