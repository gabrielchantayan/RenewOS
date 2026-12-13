/* SPDX-License-Identifier: GPL-3.0-only */
/* Host file adapters for the production art worker callback. */
#include "catalog.h"
#include "osos-2.0.5.h"
#include "rv_libc.h"
#include <assert.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>

static unsigned allocations;
void *rv_alloc(rv_extension_handle self, uint32_t bytes)
{
    allocations++;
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
static unsigned probes, reads, writes, read_bytes, deletes, space_checks;
static uint64_t available;
static int fail_write;
uint64_t disk_free_bytes(void)
{
    space_checks++;
    return available;
}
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
    if (mode == RV_FILE_READ) reads++;
    else writes++;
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
    int rc = File_ReadLegacyHandle(f, out, n > 1024 ? 1024 : n, 0, got);
    read_bytes += *got;
    return rc;
}
int rv_file_seek(rv_extension_handle self, struct rv_file *f, uint32_t offset)
{
    (void)self;
    return fseek((FILE *)f, offset, SEEK_SET) ? RV_NOT_FOUND : RV_OK;
}
int rv_file_write(rv_extension_handle self, struct rv_file *f, const void *data, uint32_t n)
{
    (void)self;
    if (fail_write && n > sizeof(struct catalog_art_header))
        return RV_NOT_FOUND;
    return fwrite(data, 1, n, (FILE *)f) == n ? RV_OK : RV_NOT_FOUND;
}
int rv_file_delete(rv_extension_handle self, const char *name)
{
    (void)self;
    assert(!strncmp(name, "art/live_", 9));
    deletes++;
    return remove(name);
}
static void *allocate(void *ctx, size_t n) { (void)ctx; return malloc(n); }
static void release(void *ctx, void *data) { (void)ctx; free(data); }

static struct art_worker worker;
static struct catalog_art_cache cache;

/* The previous runtime used 237 KiB in its worker plus the open slide and
 * resolver cursors. Include the idle holding buffer and all jobs here. */
_Static_assert(sizeof worker + sizeof cache <= (237u + 450u) * 1024u, "art RAM budget");

static void reopen(void)
{
    art_worker_init(&worker, NULL, NULL);
    renew_catalog_art_reset(&cache);
    probes = reads = writes = read_bytes = deletes = space_checks = allocations = 0;
    available = 1ull << 32;
    fail_write = 0;
}

static void bounded(unsigned p, unsigned r, unsigned w)
{
    assert(probes - p <= 1 && reads - r <= 2);
    assert((reads == r || probes == p) && writes == w);
}

static int step(struct rdb *db)
{
    unsigned p = probes, r = reads, w = writes;
    int changed = renew_catalog_art_step(NULL, db, &worker, &cache);
    bounded(p, r, w);
    return changed;
}

static void expect(struct rdb *db, unsigned id, enum art_slot_kind kind, int expected)
{
    const uint16_t *pixels;
    enum art_request_status status = kind == ART_KIND_NP ?
        art_worker_request_np(&worker, id, &pixels) :
        art_worker_request_thumb(&worker, id, &pixels);
    unsigned steps = 0, paints = 0;
    while (worker.queue_count) {
        paints += step(db);
        assert(++steps <= 48);
    }
    if (expected < 0) {
        assert(art_worker_is_negative(&worker, id) && !paints);
        return;
    }
    if (status != ART_REQ_HIT) {
        assert(status == ART_REQ_QUEUED && paints == 1);
        pixels = kind == ART_KIND_NP ? art_worker_lookup_np(&worker, id) :
                                       art_worker_lookup_thumb(&worker, id);
    }
    assert(pixels);
    unsigned n = kind == ART_KIND_NP ? ART_NP_PIXELS : ART_THUMB_PIXELS;
    for (unsigned p = 0; p < n; p++)
        assert(pixels[p] == expected);
}

static enum art_decode_result warm(struct rdb *db, unsigned id)
{
    enum art_decode_result result;
    unsigned steps = 0;
    do {
        unsigned p = probes, r = reads, w = writes;
        result = renew_catalog_art_warm(NULL, db, &worker, &cache, id);
        bounded(p, r, w);
        assert(++steps <= 48 && !worker.queue_count);
    } while (result == ART_DECODE_MORE);
    return result;
}

static void flush(void)
{
    assert(renew_catalog_art_pending(&cache));
    unsigned p = probes, r = reads, w = writes;
    renew_catalog_art_flush(NULL, &worker, &cache);
    assert(probes == p && reads == r && writes - w <= 1);
}

static void test_reuse(struct rdb *db)
{
    reopen();
    expect(db, 0, ART_KIND_THUMB, 0xf800);
    unsigned p = probes, r = reads, a = allocations;
    expect(db, 0, ART_KIND_NP, 0xf800);
    assert(p == probes && r == reads && a == allocations);
    assert(!space_checks && !writes && renew_catalog_art_pending(&cache));

    /* Switch from a list to the center during a folder search. Resume
     * after the untagged first track, without re-opening the disk cache. */
    art_worker_bump_generation(&worker);
    art_worker_request_thumb(&worker, 1, NULL);
    assert(!step(db) && !step(db));
    assert(probes == p + 1 && reads == r + 1);
    art_worker_bump_generation(&worker);
    expect(db, 1, ART_KIND_NP, 0x001f);
    assert(reads == r + 1);
    art_worker_bump_generation(&worker);
    flush();
    flush();
    assert(writes == 2 && !renew_catalog_art_pending(&cache));

    /* Simulated reboot: the small record does not read the full payload.
     * A subsequent Now Playing hit needs neither media nor a new save. */
    reopen();
    expect(db, 0, ART_KIND_THUMB, 0xf800);
    assert(read_bytes == sizeof(struct catalog_art_header) + ART_THUMB_PIXELS * 2);
    expect(db, 0, ART_KIND_NP, 0xf800);
    assert(reads == 2 && cache.stats.disk_hits == 2 && !allocations && !probes);
    assert(!renew_catalog_art_pending(&cache) && !space_checks);

    /* Warm an album without displacing the active cover. Navigate to it
     * before the save: publish the held buffer without I/O or redecoding. */
    const uint16_t *cover = art_worker_lookup_np(&worker, 0);
    assert(warm(db, 2) == ART_DECODE_OK && cache.stats.warms == 1);
    assert(!art_worker_lookup_np(&worker, 2) && art_worker_lookup_np(&worker, 0) == cover);
    expect(db, 4, ART_KIND_NP, 0x001f);
    p = probes;
    r = reads;
    expect(db, 2, ART_KIND_THUMB, 0xf800);
    assert(p == probes && r == reads);
    flush();
    assert(writes == 1 && !renew_catalog_art_pending(&cache));
    assert(warm(db, 3) == ART_DECODE_OK);
    art_worker_bump_generation(&worker);
    flush();
    assert(cache.stats.writes == 2 && !art_worker_lookup_np(&worker, 3));
    reopen();
    assert(warm(db, 3) == ART_DECODE_OK && cache.stats.disk_hits == 1);
    assert(!probes && !space_checks && !renew_catalog_art_pending(&cache));

    /* A thumb-only host export still wins when a full scan was canceled. */
    art_worker_request_np(&worker, 15, NULL);
    assert(!step(db) && !step(db));
    art_worker_bump_generation(&worker);
    expect(db, 15, ART_KIND_THUMB, 0xf800);
    assert(!probes);
}

static void test_save_failures(struct rdb *db)
{
    reopen();
    assert(warm(db, 6) == ART_DECODE_OK);
    available = 4096;
    flush();
    assert(space_checks == 1 && !deletes && !writes && cache.write_disabled);
    assert(warm(db, 7) == ART_DECODE_IO_ERROR && !renew_catalog_art_pending(&cache));
    expect(db, 7, ART_KIND_NP, 0x001f);
    assert(!renew_catalog_art_pending(&cache) && space_checks == 1);

    reopen();
    assert(warm(db, 6) == ART_DECODE_OK);
    fail_write = 1;
    flush();
    assert(cache.write_disabled && !renew_catalog_art_pending(&cache));
    struct stat s;
    assert(stat("art/live_np_6.565", &s) && !cache.stats.writes);

    /* Replacing an invalidated slot with another album before writeback
     * must not put the new pixels under the old album's name. */
    reopen();
    expect(db, 6, ART_KIND_NP, 0xf800);
    art_worker_invalidate_album(&worker, 6);
    expect(db, 4, ART_KIND_NP, 0x001f);
    flush();
    assert(!writes && !space_checks && !renew_catalog_art_pending(&cache));
}

static void corrupt(long at)
{
    FILE *f = fopen("art/live_np_0.565", "r+b");
    assert(f && !fseek(f, at, SEEK_SET));
    int byte = fgetc(f);
    assert(byte != EOF && !fseek(f, at, SEEK_SET));
    assert(fputc(byte ^ 1, f) != EOF && !fclose(f));
}

static void test_validity(struct rdb *db)
{
    /* A damaged header or requested payload must not publish bad pixels. */
    const long offsets[] = {
        offsetof(struct catalog_art_header, source),
        sizeof(struct catalog_art_header) + 1,
        sizeof(struct catalog_art_header) + ART_THUMB_PIXELS * 2 + 1,
    };
    for (unsigned i = 0; i < sizeof offsets / sizeof *offsets; ++i) {
        corrupt(offsets[i]);
        reopen();
        expect(db, 0, i == 1 ? ART_KIND_THUMB : ART_KIND_NP, 0xf800);
        if (i == 1)
            assert(!probes && cache.stats.disk_hits == 1); /* derive from checked full pixels */
        else
            assert(probes && !cache.stats.disk_hits);
        flush();
    }
    /* The old format overloaded database bit zero as a pending flag. Even
     * a self-consistent slide from that neighboring database must miss. */
    FILE *slide = fopen("art/live_np_0.565", "r+b");
    struct catalog_art_header h;
    assert(slide && fread(&h, sizeof h, 1, slide) == 1);
    h.database ^= 1;
    h.header_crc = rdb_crc32(&h, offsetof(struct catalog_art_header, header_crc));
    rewind(slide);
    assert(fwrite(&h, sizeof h, 1, slide) == 1 && !fclose(slide));
    reopen();
    expect(db, 0, ART_KIND_NP, 0xf800);
    assert(probes && !cache.stats.disk_hits);
    flush();

    /* A valid checksum for a different album must not suffice. */
    assert(!rename("art/live_np_0.565", "art/live_np_1.565"));
    reopen();
    expect(db, 1, ART_KIND_NP, 0x001f);
    assert(probes && !cache.stats.disk_hits);
    flush();

    /* File size changed even if the FAT time tick didn't. Then replace
     * the source between decode and save and reject the staged pixels. */
    FILE *f = fopen("music/BlueAlbum/cover.png", "ab");
    assert(f && fputc(0, f) != EOF && !fclose(f));
    reopen();
    expect(db, 1, ART_KIND_NP, 0x001f);
    assert(probes && renew_catalog_art_pending(&cache));
    assert(!rename("music/BMP/folder.bmp", "music/BlueAlbum/cover.png"));
    flush();
    assert(!writes && !art_worker_lookup_np(&worker, 1) && !art_worker_lookup_thumb(&worker, 1));
    expect(db, 1, ART_KIND_THUMB, 0x07e0);
    flush();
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
    test_reuse(&db);
    test_save_failures(&db);
    for (unsigned pass = 0; pass < 2; pass++) {
        reopen();
        for (unsigned i = 0; i < db.album_count; i++) {
            expect(&db, i, ART_KIND_THUMB, expected[i]);
            expect(&db, i, ART_KIND_NP, expected[i]);
            if (renew_catalog_art_pending(&cache))
                flush();
        }
        if (pass)
            assert(!writes && !space_checks);
    }
    test_validity(&db);
    free(blob);
    return 0;
}
