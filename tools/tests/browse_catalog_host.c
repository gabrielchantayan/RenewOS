/* SPDX-License-Identifier: GPL-3.0-only */
/* Native record and extension-folder adapters for the actual RDB builder. */
#include "catalog.h"
#include "osos-2.0.5.h"
#include "rv_libc.h"
#include <assert.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* Separate the two 32-bit pointer slots on this 64-bit host. */
#undef MediaRecord_next
#define MediaRecord_next 0x120
#undef RV_ARM
#define RV_ARM

static _Alignas(8) unsigned char owner[0x920], record[0x130];
static uint16_t title[] = {'O', 'l', 'd'};
static unsigned writes, fail_at, path_reads, fail_token;
static int mounted = 1, mixed;

static int view_token(void *cache, uint32_t token, int unlocked, const uint16_t **text,
                      uint32_t *bytes)
{
    assert(cache == owner + TrackData_title_cache && token == 1 && unlocked);
    if (fail_token && !--fail_token)
        return -1;
    *text = title;
    *bytes = sizeof title;
    return 0;
}
#define CATALOG_TOKEN_VIEW view_token
#include "renewos/lib/catalog.c"

void *player_track_data(void) { return mounted ? owner : NULL; }
int player_path(const void *r, char path[258])
{
    assert(r == record);
    path_reads++;
    strcpy(path, "/Music/song.mp3");
    return 1;
}
int File_GetStat(void *path, void *info, uint16_t *unused)
{
    (void)info;
    (void)unused;
    assert(mixed && !strcmp((char *)path + 2, "/iPod_Control/iTunes/iTunesDB"));
    return -1;
}
uint32_t rv_heap_free_bytes(void) { return 4 * 1024 * 1024; }
void *rv_alloc(rv_extension_handle self, uint32_t bytes) { (void)self; return malloc(bytes); }
void rv_free(rv_extension_handle self, void *ptr) { (void)self; free(ptr); }
static int writable(const char *name)
{
    return !strcmp(name, "catalog.db") || !strcmp(name, "catalog.bak");
}
int rv_file_open(rv_extension_handle self, const char *name, enum rv_file_mode mode,
                 struct rv_file **out)
{
    (void)self;
    assert(writable(name) || (!strcmp(name, "library.db") && mode == RV_FILE_READ));
    *out = (struct rv_file *)fopen(name, mode == RV_FILE_READ ? "rb" : "wb");
    return *out ? RV_OK : RV_NOT_FOUND;
}
int rv_file_delete(rv_extension_handle self, const char *name)
{
    (void)self;
    assert(writable(name));
    return remove(name) ? RV_NOT_FOUND : RV_OK;
}
void rv_file_close(rv_extension_handle self, struct rv_file *f) { (void)self; fclose((FILE *)f); }
int rv_file_read(rv_extension_handle self, struct rv_file *f, void *out, uint32_t n, uint32_t *got)
{
    (void)self;
    *got = fread(out, 1, n > 45 ? 45 : n, (FILE *)f);
    return ferror((FILE *)f) ? RV_NOT_FOUND : RV_OK;
}
int rv_file_write(rv_extension_handle self, struct rv_file *f, const void *data, uint32_t bytes)
{
    (void)self;
    uint32_t n = ++writes == fail_at ? bytes / 2 : bytes;
    return fwrite(data, 1, n, (FILE *)f) == bytes ? RV_OK : RV_NOT_FOUND;
}

static void expect(const char *wanted)
{
    struct rdb db;
    uint64_t shared;
    uint8_t *blob;
    assert(renew_catalog_load(NULL, &db, &blob, &shared));
    assert(db.track_count == (wanted != NULL));
    assert(shared == (wanted && mounted ? 3000000000ULL : 0));
    if (wanted) {
        assert(!strcmp(rdb_str(&db, db.tracks[0].title_off), wanted));
        assert(!strcmp(rdb_str(&db, db.tracks[0].path_off), "/Music/song.mp3"));
    }
    free(blob);
}

int main(void)
{
    RV_FIELD(owner, TrackData_record_count, uint32_t) = 1;
    RV_FIELD(owner, TrackData_records, void *) = record;
    RV_FIELD(record, MediaRecord_track_data, void *) = owner;
    RV_FIELD(record, MediaRecord_path_mode, uint8_t) = RenewSharedPathMode;
    RV_FIELD(record, MediaRecord_path + 37, uint8_t) = 1;
    RV_FIELD(record, MediaRecord_title, uint32_t) = 1;
    RV_FIELD(record, MediaRecord_sample_rate, float) = 44100;
    RV_FIELD(record, MediaRecord_file_size, uint32_t) = 3000000000u;
    /* Count both shared path encodings, without overflowing at 4 GiB. */
    _Alignas(8) unsigned char second[sizeof record];
    memcpy(second, record, sizeof second);
    RV_FIELD(second, MediaRecord_path_mode, uint8_t) = RenewSharedLosslessPathMode;
    RV_FIELD(owner, TrackData_record_count, uint32_t) = 2;
    RV_FIELD(record, MediaRecord_next, void *) = second;
    struct stamp stamp = {0};
    uint64_t bytes;
    assert(identify(owner, &stamp, &bytes) && stamp.count == 2 && bytes == 6000000000ULL);
    mixed = 1;
    RV_FIELD(record, MediaRecord_path_mode, uint8_t) = 1;
    stamp = (struct stamp){0};
    assert(identify(owner, &stamp, &bytes) && stamp.count == 2 && bytes == 3000000000ULL);
    mixed = 0;
    RV_FIELD(record, MediaRecord_path_mode, uint8_t) = RenewSharedPathMode;
    RV_FIELD(record, MediaRecord_next, void *) = NULL;
    RV_FIELD(owner, TrackData_record_count, uint32_t) = 1;
    expect("Old");
    path_reads = writes = 0;
    expect("Old");
    assert(!writes && !path_reads);

    /* Same source size, token, track ID and path; only the title bytes changed. */
    title[0] = 'B';
    fail_token = 2; /* Token disappears between identification and build. */
    struct rdb db;
    uint8_t *blob;
    assert(!renew_catalog_load(NULL, &db, &blob, &bytes) && !writes);
    fail_at = 2;
    expect("Bld");
    assert(writes == fail_at);
    mounted = 0;
    expect("Old");
    mounted = 1;
    fail_at = 0;
    expect("Bld");
    writes = 0;
    expect("Bld");
    assert(!writes);

    /* A replaced header followed by a valid but stale RDB body is not a hit. */
    FILE *f = fopen("catalog.bak", "rb");
    struct snapshot header;
    assert(f && fread(&header, sizeof header, 1, f) == 1 && !fclose(f));
    FILE *old = fopen("catalog.db", "rb");
    assert(old && !fseek(old, sizeof header, SEEK_SET));
    f = fopen("catalog.bak", "wb");
    assert(f && fwrite(&header, sizeof header, 1, f) == 1);
    int c;
    while ((c = fgetc(old)) != EOF)
        assert(fputc(c, f) != EOF);
    assert(!fclose(f) && !fclose(old));
    expect("Bld");
    assert(writes);
    writes = 0;
    /* Valid header, truncated RDB after a reset: recover the previous slot. */
    f = fopen("catalog.bak", "wb");
    assert(f && fwrite(&header, sizeof header, 1, f) == 1 && !fclose(f));
    mounted = 0;
    expect("Old");
    mounted = 1;
    title[0] = 'C';
    fail_at = 2;
    expect("Cld");
    mounted = 0;
    expect("Old");
    mounted = 1;
    fail_at = 0;
    RV_FIELD(owner, TrackData_record_count, uint32_t) = 0;
    RV_FIELD(owner, TrackData_records, void *) = NULL;
    expect(NULL);
    return 0;
}
