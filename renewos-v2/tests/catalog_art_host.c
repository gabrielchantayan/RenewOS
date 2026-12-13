/* SPDX-License-Identifier: GPL-3.0-only */
/* Host file adapters for the production v2 art worker callback. */
#include "catalog.h"
#include "osos-2.0.5.h"
#include "rv_libc.h"
#include <assert.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>

void *rv_alloc(rv_extension_handle self, uint32_t bytes)
{
    (void)self;
    return malloc(bytes);
}
void rv_free(rv_extension_handle self, void *p)
{
    (void)self;
    free(p);
}
uint32_t rv_format(char *out, uint32_t size, const char *fmt, ...)
{
    va_list args;
    va_start(args, fmt);
    int n = vsnprintf(out, size, fmt, args);
    va_end(args);
    return (uint32_t)n;
}
static void music_path(void *path, char out[270])
{
    const char *text = (const char *)path + 2;
    assert(!*(uint16_t *)path && *text == '/' && !strstr(text, ".."));
    snprintf(out, 270, "music%s", text);
}
static unsigned probes;
int File_OpenLegacyPath(void *path, uint32_t fork, int mode, void **handle)
{
    probes++;
    char name[270];
    music_path(path, name);
    assert(mode == 1 && fork == 0x64617461);
    *handle = fopen(name, "rb");
    return !*handle;
}
int File_GetStat(void *path, void *data, uint16_t *extra)
{
    assert(!extra);
    char name[270];
    music_path(path, name);
    struct stat s;
    if (stat(name, &s)) return -1;
    ((uint32_t *)data)[2] = s.st_mtime;
    ((uint32_t *)data)[6] = s.st_size;
    return 0;
}
int File_CloseLegacyHandle(void *f) { return fclose(f); }
int File_SeekLegacyHandle64(void *f, int64_t off, int origin) { return fseek(f, (long)off, origin); }
int File_GetLegacyHandleSize(void *f, uint32_t *size)
{
    if (fseek(f, 0, SEEK_END)) return -1;
    *size = ftell(f);
    return fseek(f, 0, SEEK_SET);
}
int File_ReadLegacyHandle(void *f, void *out, uint32_t n, uint32_t flags, uint32_t *got)
{
    assert(!flags);
    *got = fread(out, 1, n, f);
    return ferror(f);
}
int rv_file_open(rv_extension_handle self, const char *name, enum rv_file_mode mode,
                 struct rv_file **out)
{
    (void)self;
    assert(mode == RV_FILE_READ || !strncmp(name, "art/live_", 9));
    *out = (struct rv_file *)fopen(name, mode == RV_FILE_READ ? "rb" : "wb");
    return *out ? RV_OK : RV_NOT_FOUND;
}
void rv_file_close(rv_extension_handle self, struct rv_file *file)
{
    (void)self;
    fclose((FILE *)file);
}
int rv_file_read(rv_extension_handle self, struct rv_file *f, void *out, uint32_t n, uint32_t *got)
{
    (void)self;
    /* Even a successful cache read may be short. */
    return File_ReadLegacyHandle(f, out, n > 1024 ? 1024 : n, 0, got);
}
int rv_file_write(rv_extension_handle self, struct rv_file *f, const void *data, uint32_t n)
{
    (void)self;
    return fwrite(data, 1, n, (FILE *)f) == n ? RV_OK : RV_NOT_FOUND;
}
int rv_file_delete(rv_extension_handle self, const char *name)
{
    (void)self;
    assert(!strncmp(name, "art/live_", 9));
    return remove(name);
}
static void *allocate(void *ctx, size_t n) { (void)ctx; return malloc(n); }
static void release(void *ctx, void *data) { (void)ctx; free(data); }

static void expect(struct rdb *db, unsigned id, enum art_slot_kind kind, int expected)
{
    uint16_t pixels[ART_NP_PIXELS];
    unsigned edge = kind == ART_KIND_NP ? ART_NP_W : ART_THUMB_W;
    enum art_decode_result result;
    unsigned steps = 0;
    do {
        probes = 0;
        memset(pixels, 0, sizeof pixels);
        result = renew_catalog_art(NULL, db, id, kind, pixels, edge, edge);
        assert(++steps <= 32 && probes <= 3);
    } while (result == ART_DECODE_MORE);
    if (expected < 0) {
        assert(result == ART_DECODE_NO_ART);
        return;
    }
    assert(result == ART_DECODE_OK);
    for (unsigned p = 0; p < edge * edge; p++)
        assert(pixels[p] == expected);
}

int main(void)
{
    struct rdb_track_input tracks[] = {
        {.path = "/RedAlbum/01.flac", .album = "A"},
        {.path = "/BlueAlbum/01.flac", .album = "B"},
        {.path = "/apic.mp3", .album = "C"},
        {.path = "/cover.m4a", .album = "D"},
        {.path = "/moved.mp3", .album = "E", .art_kind = RDB_ART_CACHE, .art_offset = 1},
        {.path = "/missing.flac", .album = "F"},
        {.path = "/unsync.mp3", .album = "G"},
        {.path = "/direct.aac", .album = "H"},
        {.path = "/v22.mp3", .album = "I"},
        {.path = "/pcm.wav", .album = "J"},
        {.path = "/BlueAlbum/01.flac", .album = "K", .track_number = 1},
        {.path = "/bad.mp3", .album = "K", .track_number = 2},
        {.path = "/empty.flac", .album = "K", .track_number = 3},
        {.path = "/apic.mp3", .album = "K", .track_number = 4},
        {.path = "/Other/01.flac", .album = "L", .track_number = 1},
        {.path = "/BMP/02.flac", .album = "L", .track_number = 2},
        {.path = "/Artist/Album/Disc 1/01.flac", .album = "M"},
        {.path = "/Artist/Unrelated/01.flac", .album = "N"},
        {.path = "/gone.mp3", .album = "O", .art_kind = RDB_ART_CACHE, .art_offset = 98},
        {.path = "/gone.mp3", .album = "P", .art_kind = RDB_ART_CACHE, .art_offset = 99},
    };
    const int expected[] = {
        0xf800, 0x001f, 0xf800, 0x001f, 0x001f, -1, 0xf800, 0x001f,
        0x001f, 0x001f, 0xf800, 0x07e0, 0x001f, -1, 0x001f, 0xf800
    };
    struct rdb_allocator allocator = {allocate, release, NULL};
    struct rdb db;
    uint8_t *blob;
    size_t bytes;
    assert(!renew_db_build(tracks, sizeof tracks / sizeof *tracks, &allocator, &blob, &bytes));
    assert(!renew_db_mount(&db, blob, bytes));
    assert(db.album_count == sizeof expected / sizeof *expected);
    for (unsigned pass = 0; pass < 2; pass++) {
        for (unsigned i = 0; i < db.album_count; i++) {
            expect(&db, i, ART_KIND_THUMB, expected[i]);
            expect(&db, i, ART_KIND_NP, expected[i]);
        }
    }
    /* A valid live slot is not a substitute for a changed source. */
    assert(!rename("music/BMP/folder.bmp", "music/BlueAlbum/cover.png"));
    expect(&db, 1, ART_KIND_THUMB, 0x07e0);
    free(blob);
    return 0;
}
