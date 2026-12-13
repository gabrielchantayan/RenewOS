/* SPDX-License-Identifier: GPL-3.0-only */
/* Exercise the actual packed RNWC reader/writer in an isolated temp folder.
 * Only the volume-0 cache is writable; an audio or Apple DB write fails. */
#define _Static_assert(condition, message) _Static_assert(sizeof(void *) != 4 || (condition), message)
#include "payload/osos.h"
#include "payload/rvx/internal.h"
#include "rvx-sdk/rv_libc.h"
#undef _Static_assert
#include <assert.h>
#include <errno.h>
#include <time.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static const char *local(const struct osos_path *p)
{
    assert(!p->volume);
    if (!strcmp(p->text, "/Reprise/shared_catalog.idx"))
        return "shared_catalog.idx";
    assert(!strcmp(p->text, "/Reprise/shared_catalog.bak"));
    return "shared_catalog.bak";
}
static unsigned writes, short_write;

static int file_delete(const struct osos_path *p)
{
    return !remove(local(p)) ? 0 : errno == ENOENT ? -43 : -1;
}
static int file_open(const struct osos_path *p, unsigned mode, void **file)
{
    *file = fopen(local(p), mode == 1 ? "rb" : "wb");
    return *file ? 0 : errno == ENOENT ? -43 : -1;
}
static int file_size(FILE *f, uint32_t *bytes)
{
    if (fseek(f, 0, SEEK_END)) return -1;
    *bytes = ftell(f);
    return fseek(f, 0, SEEK_SET);
}
static int file_read(FILE *f, void *out, unsigned n, uint32_t *got)
{
    *got = fread(out, 1, n, f);
    return ferror(f);
}
static int file_write(FILE *f, const void *data, unsigned n, uint32_t *wrote)
{
    if (++writes == short_write)
        n /= 2;
    *wrote = fwrite(data, 1, n, f);
    return ferror(f);
}
#define osos_file_open file_open
#define osos_file_size file_size
#define osos_file_read file_read
#define osos_file_write file_write
#define osos_file_delete file_delete
#define osos_file_close fclose
#define osos_import_alloc malloc
#define osos_import_free free
#undef NATIVE_CALL
#define NATIVE_CALL(name) name
#include "payload/rvx/shared_catalog.c"

static _Alignas(8) uint8_t owner[0x920], record[0x120];
static unsigned clock_reads, audio_opens, imported;
void *SongRecord_Allocate(void *data, uint32_t kind, uint32_t flags, uint32_t date)
{
    assert(data == owner && kind == 0x46494c45 && !flags);
    memset(record, 0, sizeof record);
    if (!date)
        date = 42 + clock_reads++;
    RV_FIELD(record, MediaRecord_date_added, uint32_t) = date;
    return record;
}
void SongRecord_Destroy(void *r) { (void)r; assert(0); }
int StringCache_Insert(void *cache, const void *text, uint32_t n, uint32_t *token)
{
    if (cache == owner + TrackData_title_cache) {
        const uint16_t expected[] = {'W', 'a', 'r', 'm'};
        assert(n == sizeof expected && !memcmp(text, expected, n));
    }
    *token = 1;
    return 0;
}
int rvx_shared_path_set(void *r, const char *name, int lossless)
{
    assert(r == record && !lossless && !strncmp(name, "/Music/", 7));
    return 1;
}
struct MediaEntry *MediaList_AddRecordEntry(struct MediaList *list, void *r, void *cursor)
{
    (void)list;
    assert(!cursor && r == record);
    assert(RV_FIELD(r, MediaRecord_date_added, uint32_t) == 42);
    assert(RV_FIELD(r, MediaRecord_length_ms, uint32_t) == 120000);
    assert(RV_FIELD(r, MediaRecord_sample_rate, float) == 44100);
    imported++;
    return r;
}
int rvx_shared_track_read(const struct osos_path *path, unsigned extension, int flac,
                          struct shared_track *t)
{
    (void)path;
    (void)extension;
    (void)flac;
    (void)t;
    audio_opens++;
    return -1; /* Simulated unreadable replacement. */
}
void rvx_boot_log_u32(const char *prefix, uint32_t count) { (void)prefix; (void)count; }

static void append(struct cache *c, const char *name, const char *title, const uint32_t meta[3])
{
    struct cache_entry e = {.size = meta[0], .path_len = strlen(name), .title_len = strlen(title),
                            .format = SHARED_MP3, .duration_ms = 120000, .sample_rate = 44100};
    uint32_t stamp = digest(2166136261u, meta, 12);
    cache_write(c, &e, sizeof e);
    cache_write(c, name, e.path_len);
    cache_write(c, title, e.title_len);
    cache_write(c, &stamp, sizeof stamp);
    c->count++;
}

static int lookup(struct cache *c, const char *name, const uint32_t meta[3], const char *title)
{
    struct shared_track track;
    if (!cache_find(c, name, strlen(name), meta, digest(2166136261u, meta, 12), &track))
        return 0;
    assert(!strcmp(track.title, title) && track.duration_ms == 120000);
    return 1;
}

static void warm_cache(const uint32_t meta[3])
{
    struct cache out = {0};
    struct import scan = {.track_data = owner};
    struct osos_path live = {0};
    char *path = live.text;
    for (unsigned i = 0; i < 8165; i++) {
        snprintf(path, sizeof live.text, "/Music/Artist %u/Album %u/%u.mp3", i / 30, i / 10, i);
        append(&out, path, "Warm", meta);
    }
    cache_save(&out, 0);
    cache_free(&out);
    writes = 0;
    clock_t start = clock();
    cache_load(&scan.cache);
    for (unsigned i = 0; i < 8165; i++) {
        snprintf(path, sizeof live.text, "/Music/Artist %u/Album %u/%u.mp3", i / 30, i / 10, i);
        assert(!add_track(&scan, &live, strlen(path), strrchr(path, '/') + 1 - path,
                          strlen(path) - 3, meta));
    }
    cache_save(&scan.cache, 0);
    assert(!writes && !audio_opens && !scan.cache.index && scan.hits == 8165 &&
           imported == 8165 && clock_reads == 1);
    printf("8165 RNWC hits, 1 timestamp, 0 audio reads/writes, %.2f ms host CPU (native adapters)\n",
           1000.0 * (clock() - start) / CLOCKS_PER_SEC);
    uint32_t edited[] = {meta[0], meta[1] + 1, meta[2]};
    assert(!add_track(&scan, &live, strlen(path), strrchr(path, '/') + 1 - path,
                      strlen(path) - 3, edited));
    assert(audio_opens == 1 && scan.cache.failed);
    cache_save(&scan.cache, 0);
    assert(!writes);
    free(scan.ids);
    cache_free(&scan.cache);
}

int main(void)
{
    const uint32_t old[] = {1032014, 45, 10}, newer[] = {1032014, 55, 10};
    struct cache out = {0}, input = {0}, updated = {0}, bad = {0};
    append(&out, "/first.mp3", "First", old);
    append(&out, "/last.mp3", "Last", old);
    cache_save(&out, 0);
    cache_free(&out);
    cache_load(&input);
    assert(lookup(&input, "/last.mp3", old, "Last"));
    assert(!lookup(&input, "/last.mp3", newer, "Last"));
    assert(!lookup(&input, "/moved.mp3", old, "Last"));
    assert(lookup(&input, "/first.mp3", old, "First"));
    writes = 0;
    input.prefix = input.size;
    input.count = 2;
    cache_save(&input, 0);
    assert(!writes);
    /* Drop the removed tail and append a renamed song. */
    input.prefix = sizeof(struct cache_entry) + strlen("/first.mp3First") + 4;
    input.count = 1;
    append(&input, "/moved.mp3", "New", newer);
    cache_save(&input, 0);
    cache_free(&input);
    cache_load(&updated);
    assert(lookup(&updated, "/first.mp3", old, "First"));
    assert(lookup(&updated, "/moved.mp3", newer, "New"));
    assert(!lookup(&updated, "/last.mp3", old, "Last"));
    /* The new slot must survive a short write to the former primary. */
    updated.prefix = updated.size;
    updated.count = 2;
    append(&updated, "/incomplete.mp3", "Never", old);
    writes = 0;
    short_write = 3;
    cache_save(&updated, 0);
    assert(writes == short_write);
    short_write = 0;
    cache_free(&updated);
    struct cache retained = {0};
    cache_load(&retained);
    assert(lookup(&retained, "/moved.mp3", newer, "New"));
    assert(!lookup(&retained, "/incomplete.mp3", old, "Never"));
    retained.prefix = retained.size;
    retained.count = 2;
    append(&retained, "/third.mp3", "Third", old);
    cache_save(&retained, 0);
    cache_free(&retained);
    FILE *f = fopen("shared_catalog.idx", "r+b");
    assert(f && !fseek(f, -1, SEEK_END));
    int last = fgetc(f);
    assert(last >= 0 && !fseek(f, -1, SEEK_END));
    fputc(last ^ 1, f);
    fclose(f);
    cache_load(&bad);
    assert(lookup(&bad, "/moved.mp3", newer, "New"));
    assert(!lookup(&bad, "/third.mp3", old, "Third"));
    cache_free(&bad);
    assert(!remove("shared_catalog.bak"));
    struct cache corrupt = {0};
    cache_load(&corrupt);
    assert(!lookup(&corrupt, "/first.mp3", old, "First"));
    cache_free(&corrupt);

    /* v2 files on existing players are reusable without rereading audio.
     * v1 has no time stamp and must not validate solely by file size. */
    struct cache legacy = {0};
    append(&legacy, "/old.mp3", "Old", old);
    for (unsigned version = 1; version <= 2; version++) {
        unsigned bytes = legacy.first->used - (version == 1 ? 4 : 0);
        struct cache_header hdr = {
            CACHE_MAGIC, version, 0, digest(2166136261u, legacy.first->buf, bytes), 1,
        };
        f = fopen("shared_catalog.idx", "wb");
        assert(f && fwrite(&hdr, sizeof hdr, 1, f) == 1);
        assert(fwrite(legacy.first->buf, bytes, 1, f) == 1 && !fclose(f));
        struct cache migrated = {0};
        cache_load(&migrated);
        assert(lookup(&migrated, "/old.mp3", old, "Old") == (version == 2));
        assert(!lookup(&migrated, "/old.mp3", newer, "Old"));
        cache_free(&migrated);
    }
    cache_free(&legacy);
    warm_cache(old);
    return 0;
}
