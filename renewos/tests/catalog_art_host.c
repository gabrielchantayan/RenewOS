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

static unsigned allocations, active, open_media, media_reads, source_stats;
static uint32_t micros, clock_step;
uint32_t Clock_GetMicroseconds(void)
{
    micros += clock_step;
    return micros;
}
static int fail_alloc, fail_media, fail_cache, fail_open, fail_stat, short_media;
static char last_live[40];
static struct art_worker *clear_during_thumb;
void *rv_alloc(rv_extension_handle self, uint32_t bytes)
{
    (void)self;
    if (fail_alloc)
        return NULL;
    allocations++;
    active++;
    return calloc(1, bytes);
}
void rv_free(rv_extension_handle self, void *p)
{
    (void)self;
    assert(p && active);
    active--;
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
static unsigned probes, reads, writes, read_bytes, deletes, space_checks, open_cache;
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
    *handle = fail_open ? NULL : fopen(name, "rb");
    if (*handle)
        open_media++;
    return !*handle;
}
int File_GetStat(void *path, void *data, uint16_t *extra)
{
    assert(!extra);
    source_stats++;
    char name[270];
    music_path(path, name);
    struct stat s;
    if (fail_stat || stat(name, &s)) return -1;
    ((uint32_t *)data)[2] = s.st_mtime;
    ((uint32_t *)data)[6] = s.st_size;
    return 0;
}
int File_CloseLegacyHandle(void *f)
{
    assert(open_media);
    open_media--;
    return fclose(f);
}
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
    media_reads++;
    if (fail_media)
        return -1;
    *got = fread(out, 1, short_media ? 1 : n, f);
    return ferror(f);
}
static bool writable_cache(const char *name)
{
    if (!strncmp(name, "art/live_", 9))
        return true;
    if (strncmp(name, "previews_", 9))
        return false;
    size_t digits = strspn(name + 9, "0123456789");
    return digits && !strcmp(name + 9 + digits, ".bin");
}
int rv_file_open(rv_extension_handle self, const char *name, enum rv_file_mode mode,
                 struct rv_file **out)
{
    (void)self;
    assert(mode == RV_FILE_READ || writable_cache(name));
    if (!strncmp(name, "art/live_", 9)) {
        assert(strlen(name) < sizeof last_live);
        strcpy(last_live, name);
    }
    if (mode == RV_FILE_READ) reads++;
    else writes++;
    *out = (struct rv_file *)fopen(name, mode == RV_FILE_READ ? "rb" : "wb");
    if (*out)
        open_cache++;
    return *out ? RV_OK : RV_NOT_FOUND;
}
void rv_file_close(rv_extension_handle self, struct rv_file *file)
{
    (void)self;
    assert(open_cache);
    open_cache--;
    fclose((FILE *)file);
}
int rv_file_read(rv_extension_handle self, struct rv_file *f, void *out, uint32_t n, uint32_t *got)
{
    (void)self;
    /* Even a successful cache read may be short. */
    if (fail_cache)
        return RV_NOT_FOUND;
    *got = fread(out, 1, n > 1024 ? 1024 : n, (FILE *)f);
    if (clear_during_thumb && n == ART_THUMB_PIXELS * 2) {
        art_worker_clear_caches(clear_during_thumb);
        clear_during_thumb = NULL;
    }
    read_bytes += *got;
    return ferror((FILE *)f);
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
    assert(writable_cache(name));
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
    renew_catalog_art_reset(&cache);
    assert(!active && !open_media && !open_cache);
    art_worker_init(&worker, NULL, NULL);
    probes = reads = writes = read_bytes = deletes = space_checks = allocations = 0;
    source_stats = media_reads = micros = clock_step = 0;
    available = 1ull << 32;
    fail_write = fail_alloc = fail_media = fail_cache = fail_open = fail_stat = 0;
}

static unsigned decoders(void)
{
    return active - (cache.session != NULL) - (cache.page != NULL);
}

static void bounded(unsigned p, unsigned r, unsigned max_writes)
{
    assert(probes - p <= 1 && reads - r <= 2);
    assert((reads == r || probes == p) && writes <= max_writes);
    assert(!open_media && !open_cache && decoders() <= 1 && media_reads <= 32);
    media_reads = 0;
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
        if (step(db)) {
            assert(cache.published_album == id);
            paints++;
        }
        assert(++steps <= 256);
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
        assert(++steps <= 256 && !worker.queue_count);
    } while (result == ART_DECODE_MORE);
    return result;
}

static void flush(void)
{
    assert(renew_catalog_art_pending(&cache));
    unsigned p = probes, r = reads, w = writes;
    renew_catalog_art_flush(NULL, &worker, &cache);
    assert(probes == p && reads == r && writes - w <= 1 && !open_cache);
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
    unsigned stats = source_stats;
    expect(db, 3, ART_KIND_NP, 0x001f);
    assert(source_stats == stats);
    reopen();
    assert(warm(db, 3) == ART_DECODE_OK && cache.stats.disk_hits == 1);
    assert(!probes && !space_checks && !renew_catalog_art_pending(&cache));
    assert(read_bytes == sizeof(struct catalog_art_header));
    assert(warm(db, 4) == ART_DECODE_OK && read_bytes == sizeof(struct catalog_art_header));
    assert(warm(db, 1) == ART_DECODE_OK);
    assert(read_bytes == 2 * sizeof(struct catalog_art_header));
    stats = source_stats;
    expect(db, 1, ART_KIND_THUMB, 0x001f);
    expect(db, 1, ART_KIND_NP, 0x001f);
    assert(source_stats == stats);
    art_worker_invalidate_album(&worker, 1);
    expect(db, 1, ART_KIND_NP, 0x001f);
    assert(source_stats > stats);

    /* A thumb-only host export still wins when a full scan was canceled. */
    art_worker_request_np(&worker, 15, NULL);
    assert(!step(db) && !step(db));
    art_worker_bump_generation(&worker);
    expect(db, 15, ART_KIND_THUMB, 0xf800);
    assert(!probes);

    /* Session storage is optional. Still verify ownership and freshness
     * when it cannot be allocated. */
    reopen();
    fail_alloc = 1;
    assert(warm(db, 1) == ART_DECODE_OK && !active);
    stats = source_stats;
    expect(db, 1, ART_KIND_NP, 0x001f);
    assert(source_stats > stats);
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
    assert(stat(last_live, &s) && !cache.stats.writes);

    /* Replacing an invalidated slot with another album before writeback
     * must not put the new pixels under the old album's name. */
    reopen();
    expect(db, 6, ART_KIND_NP, 0xf800);
    art_worker_invalidate_album(&worker, 6);
    expect(db, 4, ART_KIND_NP, 0x001f);
    flush();
    assert(!writes && !space_checks && !renew_catalog_art_pending(&cache));
}

static void corrupt(const char *name, long at)
{
    FILE *f = fopen(name, "r+b");
    assert(f && !fseek(f, at, SEEK_SET));
    int byte = fgetc(f);
    assert(byte != EOF && !fseek(f, at, SEEK_SET));
    assert(fputc(byte ^ 1, f) != EOF && !fclose(f));
}

enum { SCAN_ALBUMS = 17 }; /* One full page and a one-record tail. */

static void start_scan(void)
{
    static struct art_preview previews[SCAN_ALBUMS];
    reopen();
    art_worker_set_previews(&worker, previews, SCAN_ALBUMS);
    cache.scanning = true;
}

static void scan_turn(struct rdb *db)
{
    assert(cache.scanning && !worker.queue_count);
    if (renew_catalog_art_pending(&cache)) {
        flush();
        return;
    }
    unsigned p = probes, r = reads, w = writes;
    renew_catalog_art_scan(NULL, db, &worker, &cache);
    bounded(p, r, w + 1);
}

static void finish_scan(struct rdb *db, const uint16_t *expected)
{
    for (unsigned n = 0; cache.scanning; n++) {
        assert(n < 256 * SCAN_ALBUMS);
        scan_turn(db);
    }
    assert(cache.next_album == SCAN_ALBUMS && !renew_catalog_art_pending(&cache));
    assert(!cache.page && !decoders() && !worker.queue_count);
    for (unsigned id = 0; id < SCAN_ALBUMS; id++) {
        const uint16_t *pixels = art_worker_lookup_thumb(&worker, id);
        assert(pixels);
        for (unsigned i = 0; i < ART_THUMB_PIXELS; i++)
            assert(pixels[i] == expected[id]);
    }
}

static void test_scan_pages(const struct rdb_allocator *allocator)
{
    /* Private album keys keep the cold pass independent of other slide tests. */
    struct rdb_track_input tracks[SCAN_ALBUMS] = {0};
    char titles[SCAN_ALBUMS][12];
    uint16_t expected[SCAN_ALBUMS];
    for (unsigned i = 0; i < SCAN_ALBUMS; i++) {
        snprintf(titles[i], sizeof titles[i], "Page %02u", i);
        tracks[i].album = titles[i];
        tracks[i].path = i % 2 ? "/cover.m4a" : "/RedAlbum/01.flac";
        expected[i] = i % 2 ? 0x001f : 0xf800;
    }
    tracks[16].path = "/v22.mp3";
    expected[16] = 0x001f;
    struct rdb db;
    uint8_t *blob;
    size_t bytes;
    assert(!renew_db_build(tracks, SCAN_ALBUMS, allocator, &blob, &bytes));
    assert(!renew_db_mount(&db, blob, bytes) && db.album_count == SCAN_ALBUMS);

    /* Foreground navigation takes the first held cover before writeback,
     * without advancing the background cursor or losing the page. */
    start_scan();
    for (unsigned n = 0; !renew_catalog_art_pending(&cache); n++) {
        assert(n < 256);
        scan_turn(&db);
    }
    assert(cache.next_album == 1 && cache.page);
    art_worker_bump_generation(&worker);
    expect(&db, 0, ART_KIND_NP, expected[0]);
    assert(cache.next_album == 1);
    finish_scan(&db, expected);
    assert(!cache.stats.page_hits && cache.stats.writes == SCAN_ALBUMS);

    /* Close with a page still resident. The next open must release all
     * allocations and read both pages without opening individual slides. */
    start_scan();
    for (unsigned n = 0; !cache.next_album; n++) {
        assert(n < 256);
        scan_turn(&db);
    }
    assert(cache.page && cache.stats.page_hits);
    start_scan();
    finish_scan(&db, expected);
    assert(cache.stats.page_hits == SCAN_ALBUMS && reads <= 2 && !probes && !writes);

    /* Early jumps can use both pages before the sequential pass reaches
     * them, including a nonzero row within the first page. */
    start_scan();
    expect(&db, 13, ART_KIND_THUMB, expected[13]);
    expect(&db, 16, ART_KIND_THUMB, expected[16]);
    assert(!cache.next_album && cache.stats.page_hits == 2 && !probes && !writes);

    /* Even with neither a session index nor a page buffer, live slides
     * still supply all pictures without touching the original songs. */
    start_scan();
    fail_alloc = 1;
    finish_scan(&db, expected);
    assert(!active && !cache.stats.page_hits && !probes && !writes);

    /* Put a valid red record in the blue tail's slot. Missing and misfiled
     * pages both rebuild from slides, never from unverified page pixels. */
    assert(!rename("previews_0.bin", "previews_1.bin"));
    start_scan();
    finish_scan(&db, expected);
    assert(!cache.stats.page_hits && !probes);

    /* One torn thumbnail and one replaced source leave all other rows
     * usable. Only the stale slide needs a fresh media decode. */
    corrupt("previews_0.bin", sizeof(struct catalog_art_header) + 1);
    start_scan();
    expect(&db, 0, ART_KIND_THUMB, expected[0]);
    assert(!cache.stats.page_hits && !probes && !writes);
    assert(!rename("music/v22.mp3", "music/saved-v22.mp3"));
    assert(!rename("music/apic.mp3", "music/v22.mp3"));
    expected[16] = 0xf800;
    start_scan();
    finish_scan(&db, expected);
    assert(cache.stats.page_hits == SCAN_ALBUMS - 2 && reads <= 4 && probes);
    assert(!rename("music/v22.mp3", "music/apic.mp3"));
    assert(!rename("music/saved-v22.mp3", "music/v22.mp3"));
    reopen();
    free(blob);
}

static void test_previews(struct rdb *db)
{
    static struct art_preview previews[16];
    reopen();
    art_worker_set_previews(&worker, previews, 16);
    assert(warm(db, 1) == ART_DECODE_OK);
    assert(read_bytes == sizeof(struct catalog_art_header) + ART_THUMB_PIXELS * 2);
    assert(!renew_catalog_art_pending(&cache) && !art_worker_lookup_np(&worker, 1));
    assert(art_worker_lookup_thumb(&worker, 1)[0] == 0x001f);

    /* A corrupt preview is not visible until rebuilt from checked pixels. */
    corrupt(last_live, sizeof(struct catalog_art_header) + 1);
    reopen();
    cache.preparing = true;
    art_worker_set_previews(&worker, previews, 16);
    assert(warm(db, 1) == ART_DECODE_OK && !art_worker_lookup_thumb(&worker, 1));
    flush();
    assert(!probes && writes == 1 && art_worker_lookup_thumb(&worker, 1)[0] == 0x001f);

    /* Newly decoded art, host thumbnails, and fallback from a truncated
     * host thumbnail all become available without a foreground request. */
    assert(warm(db, 8) == ART_DECODE_OK);
    flush();
    assert(art_worker_lookup_thumb(&worker, 8)[0] == 0x001f);
    assert(writes == 2 && space_checks == 1);
    unsigned before = read_bytes;
    assert(warm(db, 4) == ART_DECODE_OK && read_bytes - before == ART_THUMB_PIXELS * 2);
    assert(art_worker_lookup_thumb(&worker, 4)[0] == 0x001f);
    assert(warm(db, 14) == ART_DECODE_OK && art_worker_lookup_thumb(&worker, 14)[0] == 0x001f);
    assert(warm(db, 15) == ART_DECODE_OK && art_worker_lookup_thumb(&worker, 15)[0] == 0xf800);

    /* Invalidation during I/O must not publish stale bytes. */
    art_worker_invalidate_album(&worker, 1);
    clear_during_thumb = &worker;
    for (unsigned i = 0; clear_during_thumb; i++)
        assert(i < 10 && renew_catalog_art_warm(NULL, db, &worker, &cache, 1) == ART_DECODE_MORE);
    assert(!art_worker_lookup_thumb(&worker, 1));
}

static void test_validity(struct rdb *db)
{
    reopen();
    expect(db, 0, ART_KIND_NP, 0xf800);
    char red[40], blue[40];
    strcpy(red, last_live);
    expect(db, 1, ART_KIND_NP, 0x001f);
    strcpy(blue, last_live);
    assert(strcmp(red, blue));
    /* A damaged header or requested payload must not publish bad pixels. */
    const long offsets[] = {
        offsetof(struct catalog_art_header, source),
        sizeof(struct catalog_art_header) + 1,
        sizeof(struct catalog_art_header) + ART_THUMB_PIXELS * 2 + 1,
    };
    for (unsigned i = 0; i < sizeof offsets / sizeof *offsets; ++i) {
        corrupt(red, offsets[i]);
        reopen();
        if (i) {
            assert(warm(db, 0) == ART_DECODE_OK && !probes && !decoders());
            assert(read_bytes == sizeof(struct catalog_art_header));
            assert(!art_worker_lookup_np(&worker, 0));
        }
        unsigned hits = cache.stats.disk_hits;
        expect(db, 0, i == 1 ? ART_KIND_THUMB : ART_KIND_NP, 0xf800);
        if (i == 1)
            assert(!probes && cache.stats.disk_hits == hits + 1); /* derive from checked full pixels */
        else
            assert(probes && cache.stats.disk_hits == hits);
        flush();
    }
    /* A filename collision cannot authorize use or replacement, even
     * when the other header is internally consistent. */
    reopen();
    assert(warm(db, 0) == ART_DECODE_OK);
    unsigned hits = cache.stats.disk_hits;
    FILE *slide = fopen(red, "r+b");
    struct catalog_art_header h;
    assert(slide && fread(&h, sizeof h, 1, slide) == 1);
    h.key.artist_crc ^= 1;
    h.header_crc = rdb_crc32(&h, offsetof(struct catalog_art_header, header_crc));
    rewind(slide);
    assert(fwrite(&h, sizeof h, 1, slide) == 1 && !fclose(slide));
    expect(db, 0, ART_KIND_NP, 0xf800);
    assert(probes && cache.stats.disk_hits == hits && !renew_catalog_art_pending(&cache));

    /* A valid checksum for a different album must not suffice. */
    assert(!rename(red, blue));
    reopen();
    expect(db, 1, ART_KIND_NP, 0x001f);
    assert(probes && !cache.stats.disk_hits);
    flush();

    /* A higher-priority picture appears without touching the cached
     * folder source. Never keep showing the old picture on a cache hit. */
    assert(!rename("music/BMP/folder.bmp", "music/BlueAlbum/cover.jpg"));
    reopen();
    expect(db, 1, ART_KIND_NP, 0x07e0);
    assert(probes && !cache.stats.disk_hits);
    assert(!rename("music/BlueAlbum/cover.jpg", "music/BMP/folder.bmp"));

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

static void test_retry_and_cancel(struct rdb *db)
{
    const unsigned id = 16;
    reopen();
    assert(warm(db, 5) == ART_DECODE_NO_ART && art_worker_is_negative(&worker, 5));
    assert(art_worker_request_thumb(&worker, id, NULL) == ART_REQ_QUEUED);
    for (unsigned i = 0; !decoders(); i++)
        assert(i < 20 && !step(db));
    assert(!step(db) && !step(db) && decoders() == 1);
    assert(!art_worker_lookup_np(&worker, id) && !art_worker_lookup_thumb(&worker, id));
    art_worker_bump_thumb_gen(&worker);
    assert(!decoders() && !worker.queue_count && !renew_catalog_art_pending(&cache));

    /* A fresh attempt may fail anywhere between open and publication.
     * Stop retrying until requested, but never remember a negative. */
    int *faults[] = {&fail_alloc, &fail_media, &fail_open, &fail_stat};
    for (unsigned i = 0; i < sizeof faults / sizeof *faults; i++) {
        *faults[i] = 1;
        assert(art_worker_request_np(&worker, id, NULL) == ART_REQ_QUEUED);
        for (unsigned n = 0; worker.queue_count; n++)
            assert(n < 20 && !step(db));
        assert(!decoders() && !art_worker_is_negative(&worker, id));
        assert(!art_worker_lookup_np(&worker, id) && !renew_catalog_art_pending(&cache));
        assert(worker.stats.decoded_io_err == i + 1);
        *faults[i] = 0;
    }
    fail_media = 1;
    assert(warm(db, id) == ART_DECODE_IO_ERROR && !art_worker_is_negative(&worker, id));
    fail_media = 0;
    clock_step = 10000;
    for (unsigned n = 0; !decoders(); n++)
        assert(n < 20 && renew_catalog_art_warm(NULL, db, &worker, &cache, id) == ART_DECODE_MORE);
    assert(renew_catalog_art_warm(NULL, db, &worker, &cache, id) == ART_DECODE_MORE);
    assert(decoders() && !open_media);
    reopen(); /* an idle decode can be interrupted by closing the library */
    art_worker_request_thumb(&worker, id, NULL);
    for (unsigned n = 0; !active; n++)
        assert(n < 20 && !step(db));
    /* A newly visible center preempts the partial list image. The list
     * must restart on its own buffer without damaging the new center. */
    art_worker_request_np(&worker, 4, NULL);
    assert(step(db) && cache.published_album == 4 && !active);
    assert(art_worker_lookup_np(&worker, 4)[0] == 0x001f);
    expect(db, id, ART_KIND_THUMB, 0xf800);
    expect(db, id, ART_KIND_NP, 0xf800);
    assert(art_worker_lookup_np(&worker, 4)[0] == 0x001f);
    assert(probes > 10 && !active);
    flush();

    reopen();
    fail_cache = 1;
    art_worker_request_np(&worker, id, NULL);
    assert(!step(db) && !worker.queue_count && !art_worker_is_negative(&worker, id));
    fail_cache = 0;
    expect(db, id, ART_KIND_NP, 0xf800);
    assert(!probes && !allocations);

    /* A BMP header cannot fit in one bounded turn of one-byte reads.
     * A later request must still be allowed to decode the same source. */
    reopen();
    short_media = 1;
    assert(warm(db, 11) == ART_DECODE_IO_ERROR && !art_worker_is_negative(&worker, 11));
    short_media = 0;
    assert(warm(db, 11) == ART_DECODE_OK);
    expect(db, 11, ART_KIND_NP, 0x07e0);
}

static void be32(FILE *f, unsigned n)
{
    for (int i = 24; i >= 0; i -= 8)
        assert(fputc((n >> i) & 255, f) != EOF);
}

static void test_sparse_jpeg(const struct rdb_allocator *allocator)
{
    /* Enough sparse metadata to span many input budgets; then a 256x256
     * grayscale JPEG with one zero DC difference and EOB per 8x8 block. */
    FILE *f = fopen("music/padded.flac", "wb");
    assert(f && fwrite("fLaC", 1, 4, f) == 4);
    for (unsigned i = 0; i < 48; i++) {
        be32(f, 0x01001000); /* 4 KiB padding */
        assert(!fseek(f, 4096, SEEK_CUR));
    }
    static const uint8_t jpeg[] = {
        0xff, 0xd8,
        0xff, 0xdb, 0, 67, 0,
        1,1,1,1,1,1,1,1,1,1,1,1,1,1,1,1,1,1,1,1,1,1,1,1,1,1,1,1,1,1,1,1,
        1,1,1,1,1,1,1,1,1,1,1,1,1,1,1,1,1,1,1,1,1,1,1,1,1,1,1,1,1,1,1,1,
        0xff, 0xc0, 0, 11, 8, 1, 0, 1, 0, 1, 1, 0x11, 0,
        0xff, 0xc4, 0, 38,
        0,    1,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0, 0,
        0x10, 1,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0, 0,
        0xff, 0xda, 0, 8, 1, 1, 0, 0, 63, 0,
    };
    unsigned bytes = sizeof jpeg + 256 + 2;
    be32(f, 0x86000000u | (32 + bytes));
    be32(f, 3);
    for (unsigned i = 0; i < 6; i++)
        be32(f, 0);
    be32(f, bytes);
    assert(fwrite(jpeg, 1, sizeof jpeg, f) == sizeof jpeg);
    assert(!fseek(f, 256, SEEK_CUR));
    assert(fputc(0xff, f) != EOF && fputc(0xd9, f) != EOF && !fclose(f));

    struct rdb_track_input tr = {.path = "/padded.flac", .album = "Sparse"};
    struct rdb db;
    uint8_t *blob;
    size_t size;
    assert(!renew_db_build(&tr, 1, allocator, &blob, &size));
    assert(!renew_db_mount(&db, blob, size));
    reopen();
    art_worker_request_np(&worker, 0, NULL);
    for (unsigned i = 0; !active; i++)
        assert(i < 20 && !step(&db));
    assert(probes > 2 && !step(&db) && !art_worker_lookup_np(&worker, 0));
    art_worker_bump_generation(&worker);
    assert(!active && !renew_catalog_art_pending(&cache));
    expect(&db, 0, ART_KIND_NP, 0x8410);
    assert(!active && probes > 30);

    /* A slow CPU yields between blocks, but buffered entropy does not
     * require 32 more reopens or seeks of the original song. */
    reopen();
    clock_step = 10000;
    assert(warm(&db, 0) == ART_DECODE_OK && probes <= 10);
    assert(!decoders() && renew_catalog_art_pending(&cache));
    expect(&db, 0, ART_KIND_NP, 0x8410);
    reopen();
    assert(!remove("music/padded.flac"));
    free(blob);
}

static void test_session_misses(const struct rdb_allocator *allocator, struct rdb *original)
{
    enum { count = ART_NEG_SLOTS + 1 };
    struct rdb_track_input tracks[count] = {0};
    char titles[count][12];
    for (unsigned i = 0; i < count; i++) {
        snprintf(titles[i], sizeof titles[i], "Miss %u", i);
        tracks[i].album = titles[i];
        tracks[i].path = "/missing.flac";
    }
    struct rdb db;
    uint8_t *blob;
    size_t bytes;
    assert(!renew_db_build(tracks, count, allocator, &blob, &bytes));
    assert(!renew_db_mount(&db, blob, bytes));
    reopen();
    for (unsigned i = 0; i < count; i++)
        assert(warm(&db, i) == ART_DECODE_NO_ART);
    assert(!art_worker_is_negative(&worker, 0));
    unsigned p = probes, r = reads, stats = source_stats;
    expect(&db, 0, ART_KIND_NP, -1);
    assert(probes == p && reads == r && source_stats == stats);
    art_worker_invalidate_album(&worker, 0);
    assert(warm(&db, 0) == ART_DECODE_NO_ART && probes > p);

    /* A new library reusing the same album index must not inherit a miss. */
    art_worker_init(&worker, NULL, NULL);
    expect(original, 0, ART_KIND_NP, 0xf800);
    assert(!active);
    free(blob);
}

static void test_reorder(const struct rdb_allocator *allocator)
{
    /* Moving the same album to slot 1 must reuse its live slide. The new
     * album at slot 0 cannot inherit a positional host export. */
    struct rdb_track_input tracks[] = {
        {.path = "/BlueAlbum/01.flac", .album = "0", .art_kind = RDB_ART_FOLDER,
         .art_path = "/BlueAlbum/cover.png"},
        {.path = "/RedAlbum/01.flac", .album = "A"},
    };
    struct rdb db;
    uint8_t *blob;
    size_t bytes;
    assert(!renew_db_build(tracks, 2, allocator, &blob, &bytes));
    assert(!renew_db_mount(&db, blob, bytes));
    reopen();
    expect(&db, 1, ART_KIND_NP, 0xf800);
    assert(!probes && cache.stats.disk_hits == 1);
    expect(&db, 0, ART_KIND_NP, 0x001f);
    assert(probes && cache.stats.disk_hits == 1);
    free(blob);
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
        {.path = "/Large/01.flac", .album = "Q"},
    };
    const int expected[] = {
        0xf800, 0x001f, 0xf800, 0x001f, 0x001f, -1, 0xf800, 0x001f,
        0x001f, 0x001f, 0xf800, 0x07e0, 0x001f, -1, 0x001f, 0xf800, 0xf800
    };
    struct rdb_allocator allocator = {allocate, release, NULL};
    struct rdb db;
    uint8_t *blob;
    size_t bytes;
    assert(!renew_db_build(tracks, sizeof tracks / sizeof *tracks, &allocator, &blob, &bytes));
    assert(!renew_db_mount(&db, blob, bytes));
    assert(db.album_count == sizeof expected / sizeof *expected);
    /* Album K's first and fourth tracks have different covers. */
    reopen();
    cache.spoken = &db;
    expect(&db, db.album_count + 10, ART_KIND_NP, 0x001f);
    expect(&db, db.album_count + 13, ART_KIND_NP, 0xf800);
    assert(!writes && !renew_catalog_art_pending(&cache));
    test_scan_pages(&allocator);
    test_reuse(&db);
    test_previews(&db);
    test_save_failures(&db);
    test_retry_and_cancel(&db);
    test_sparse_jpeg(&allocator);
    test_session_misses(&allocator, &db);
    test_reorder(&allocator);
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
    reopen();
    free(blob);
    return 0;
}
