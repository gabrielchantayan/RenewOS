/* SPDX-License-Identifier: GPL-3.0-only */
/* Native record and RenewOS data-folder adapters for the actual RDB builder. */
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
#undef MediaRecord_extension
#define MediaRecord_extension 0x128
#undef RV_ARM
#define RV_ARM

static _Alignas(8) unsigned char owner[0x920], record[0x130];
static _Alignas(8) unsigned char apple[sizeof record];
static uint16_t title[] = {'O', 'l', 'd'};
static unsigned writes, fail_at, path_reads, fail_token, token_reads;
static uint32_t heap_bytes = 4 * 1024 * 1024, now = UINT32_MAX - 20;
static const char *song_path = "/Music/song.mp3", *kind;
static int mounted = 1, mixed;

static int view_token(void *cache, uint32_t token, int unlocked, const uint16_t **text,
                      uint32_t *bytes)
{
    assert(token == 1 && unlocked);
    token_reads++;
    if (fail_token && !--fail_token)
        return -1;
    /* Each native call can replace the previous view, even across caches. */
    static uint16_t view[32];
    if (cache == owner + TrackData_title_cache) {
        memcpy(view, title, sizeof title);
        *bytes = sizeof title;
    } else {
        assert(cache == owner + TrackData_artist_cache || cache == owner + TrackData_kind_cache ||
               cache == owner + TrackData_series_name_cache);
        const char *s = cache == owner + TrackData_artist_cache ? "Art" :
                        cache == owner + TrackData_series_name_cache ? "Show" : kind;
        *bytes = strlen(s) * 2;
        for (unsigned i = 0; s[i]; i++)
            view[i] = s[i];
    }
    *text = view;
    return 0;
}
#define CATALOG_TOKEN_VIEW view_token
#include "renewos/lib/catalog.c"

void *player_track_data(void) { return mounted ? owner : NULL; }
int player_path(const void *r, char path[258])
{
    assert(r == record || r == apple);
    path_reads++;
    strcpy(path, r == apple ? "/iPod_Control/Music/F01/ABCD.m4a" : song_path);
    return 1;
}
int File_GetStat(void *path, void *info, uint16_t *unused)
{
    (void)info;
    (void)unused;
    assert(mixed && !strcmp((char *)path + 2, "/iPod_Control/iTunes/iTunesDB"));
    return -1;
}
uint32_t Clock_GetMicroseconds(void) { return now += 17; }
uint32_t rv_heap_free_bytes(void) { return heap_bytes; }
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
        assert(!strcmp(rdb_str(&db, db.tracks[0].path_off), song_path));
        assert(!strcmp(rdb_str(&db, db.tracks[0].artist_off), "Art"));
        bool compilation = (RV_FIELD(record, MediaRecord_flags_15, uint8_t) & 2) != 0;
        assert(!!(db.tracks[0].flags & RDB_TRACK_FLAG_COMPILATION) == compilation);
        assert(!!(db.albums[0].flags & RDB_ALBUM_FLAG_COMPILATION) == compilation);
        if (kind)
            assert(db.tracks[0].codec == (!strcmp(kind, "Opus audio file")
                                           ? RDB_CODEC_OPUS : RDB_CODEC_OGG));
    }
    free(blob);
}

static void write_seed(const void *data, size_t size)
{
    FILE *f = fopen("library.db", "wb");
    assert(f && fwrite(data, 1, size, f) == size && !fclose(f));
}

static void spoken_catalog(void)
{
    struct rdb db;
    uint8_t *blob;
    unsigned before = writes;
    assert(renew_spoken_load(NULL, &db, &blob) && !db.track_count && !blob);
    _Alignas(4) unsigned char extra[SongRecordExtension_bytes] = {0};
    memcpy(apple, record, sizeof record);
    RV_FIELD(apple, MediaRecord_path_mode, uint8_t) = 1;
    RV_FIELD(apple, MediaRecord_media_kind, uint32_t) = MediaKind_Podcast;
    RV_FIELD(apple, MediaRecord_extension, void *) = extra;
    RV_FIELD(extra, SongRecordExtension_series_name, uint32_t) = 1;
    RV_FIELD(extra, SongRecordExtension_release_date, uint32_t) = 2082844800u;
    RV_FIELD(owner, TrackData_record_count, uint32_t) = 2;
    RV_FIELD(record, MediaRecord_next, void *) = apple;
    RV_FIELD(record, MediaRecord_media_kind, uint32_t) = MediaKind_Audiobook;
    RV_FIELD(record, MediaRecord_date_modified, uint32_t) = (30u * 1461 + 59) * 86400;
    song_path = "/Audiobooks/Book.M4B";
    assert(renew_spoken_load(NULL, &db, &blob) && db.track_count == 2);
    assert(db.tracks[0].flags == RDB_TRACK_FLAG_AUDIOBOOK && db.tracks[0].codec == RDB_CODEC_AAC);
    assert(!strcmp(rdb_str(&db, db.tracks[0].album_off), "Old"));
    assert(rdb_published(&db.tracks[0]) == 20240229);
    assert(db.tracks[1].flags == RDB_TRACK_FLAG_PODCAST);
    assert(!strcmp(rdb_str(&db, db.tracks[1].album_off), "Show"));
    assert(rdb_published(&db.tracks[1]) == 19700101);
    free(blob);
    uint64_t bytes;
    struct stamp stamp = {0};
    assert(identify(owner, &stamp, &bytes) == CATALOG_OK && !stamp.count);
    assert(bytes == RV_FIELD(record, MediaRecord_file_size, uint32_t));
    RV_FIELD(apple, MediaRecord_media_kind, uint32_t) |= MediaKind_Movie;
    RV_FIELD(record, MediaRecord_media_kind, uint32_t) = MediaKind_ITunesU | MediaKind_Podcast;
    assert(renew_spoken_load(NULL, &db, &blob) && !db.track_count && !blob);
    RV_FIELD(owner, TrackData_record_count, uint32_t) = 1;
    assert(!renew_spoken_load(NULL, &db, &blob) && !db.blob && !blob);
    RV_FIELD(record, MediaRecord_next, void *) = NULL;
    RV_FIELD(record, MediaRecord_media_kind, uint32_t) = 0;
    RV_FIELD(record, MediaRecord_date_modified, uint32_t) = 0;
    song_path = "/Music/song.mp3";
    assert(writes == before);
}

static void legacy_mixed_seed(void)
{
    const struct rdb_track_input tracks[] = {
        {.path = "/Podcast/one.mp3"}, {.path = "/AudioBooks/Author/two.mp3"},
        {.path = "/Other/three.M4B"}, {.path = "/Podcasts Live/four.mp3", .title = "Music",
         .art_kind = RDB_ART_CACHE, .art_offset = 45, .album = "Keep"},
    };
    struct rdb_allocator alloc = {allocate, release, NULL};
    size_t size;
    uint8_t *blob;
    assert(renew_db_build(tracks, 4, &alloc, &blob, &size) == RDB_OK);
    write_seed(blob, size);
    free(blob);
    uint64_t bytes;
    struct rdb db;
    assert(renew_catalog_load(NULL, &db, &blob, &bytes) && !bytes);
    assert(db.track_count == 1 && db.album_count == 1 && db.albums[0].art_offset == 45);
    assert(!strcmp(rdb_str(&db, db.tracks[0].title_off), "Music"));
    free(blob);
    assert(renew_spoken_load(NULL, &db, &blob) && !db.blob && !blob);
    assert(!remove("library.db"));
}

static void seed_recovery(void)
{
    struct rdb db;
    uint8_t *blob;
    uint64_t bytes;
    assert(renew_catalog_load(NULL, &db, &blob, &bytes));
    const struct rdb_header *seed = (const struct rdb_header *)blob;
    /* Invalid header does not disable snapshot persistence. */
    write_seed(seed, 5);
    title[0] = 'D';
    writes = 0;
    expect("Dld");
    assert(writes && renew_catalog_status()->seed_failure == CATALOG_INVALID_DB);
    /* A truncated body must not masquerade as the restored seed. */
    write_seed(seed, sizeof *seed);
    writes = 0;
    title[0] = 'E';
    expect("Eld");
    assert(writes);
    writes = 0;
    expect("Eld");
    assert(!writes && renew_catalog_status()->cache_hit);
    write_seed(seed, seed->total_size);
    expect("Eld");
    assert(writes && renew_catalog_status()->seed_failure == CATALOG_OK);
    fail_token = 1;
    uint8_t *fallback;
    assert(renew_catalog_load(NULL, &db, &fallback, &bytes));
    assert(!bytes && db.blob_size == seed->total_size && !memcmp(fallback, seed, db.blob_size));
    assert(renew_catalog_status()->seed_fallback &&
           renew_catalog_status()->failure == CATALOG_INVALID_SOURCE);
    free(fallback);

    assert(!remove("catalog.db") && !remove("catalog.bak"));
    mounted = 0;
    /* A legacy snapshot can have a perfectly valid body but no compilation
     * information. Do not expose it when TrackData is unavailable. */
    assert(!remove("library.db"));
    uint32_t legacy[] = {0x32434e52u, 0, 1, 0, 0, 0, 0, 1, seed->crc32, 0};
    legacy[9] = rdb_crc32(legacy, sizeof legacy - sizeof *legacy);
    FILE *f = fopen("catalog.db", "wb");
    assert(f && fwrite(legacy, 1, sizeof legacy, f) == sizeof legacy);
    assert(fwrite(blob, 1, seed->total_size, f) == seed->total_size && !fclose(f));
    assert(!renew_catalog_load(NULL, &db, &fallback, &bytes));
    assert(renew_catalog_status()->failure == CATALOG_INVALID_DB && !fallback);
    assert(!remove("catalog.db"));
    legacy_mixed_seed();

    struct rdb_header invalid = *seed;
    free(blob);
    invalid.track_count = CATALOG_MAX_TRACKS + 1u;
    write_seed(&invalid, sizeof invalid);
    assert(!renew_catalog_load(NULL, &db, &blob, &bytes) && !blob && !db.blob);
    assert(renew_catalog_status()->failure == CATALOG_TRACK_LIMIT &&
           renew_catalog_status()->tracks == invalid.track_count);
    invalid.track_count = 1;
    invalid.total_size = CATALOG_MAX_BYTES + 1u;
    write_seed(&invalid, sizeof invalid);
    assert(!renew_catalog_load(NULL, &db, &blob, &bytes));
    assert(renew_catalog_status()->failure == CATALOG_SIZE_LIMIT);
    assert(!remove("library.db"));
    mounted = 1;
    heap_bytes = RESERVE;
    assert(!renew_catalog_load(NULL, &db, &blob, &bytes));
    assert(renew_catalog_status()->failure == CATALOG_NO_MEMORY);
    heap_bytes = 4 * 1024 * 1024;
}

int main(void)
{
    RV_FIELD(owner, TrackData_record_count, uint32_t) = 1;
    RV_FIELD(owner, TrackData_records, void *) = record;
    RV_FIELD(record, MediaRecord_track_data, void *) = owner;
    RV_FIELD(record, MediaRecord_path_mode, uint8_t) = RenewSharedPathMode;
    RV_FIELD(record, MediaRecord_path + 37, uint8_t) = 1;
    RV_FIELD(record, MediaRecord_title, uint32_t) = 1;
    RV_FIELD(record, MediaRecord_artist, uint32_t) = 1;
    RV_FIELD(record, MediaRecord_sample_rate, float) = 44100;
    RV_FIELD(record, MediaRecord_file_size, uint32_t) = 3000000000u;
    spoken_catalog();
    token_reads = 0;
    /* Count both shared path encodings, without overflowing at 4 GiB. */
    _Alignas(8) unsigned char second[sizeof record];
    memcpy(second, record, sizeof second);
    RV_FIELD(second, MediaRecord_path_mode, uint8_t) = RenewSharedLosslessPathMode;
    RV_FIELD(owner, TrackData_record_count, uint32_t) = 2;
    RV_FIELD(record, MediaRecord_next, void *) = second;
    struct stamp stamp = {0};
    uint64_t bytes;
    assert(identify(owner, &stamp, &bytes) == CATALOG_OK &&
           stamp.count == 2 && bytes == 6000000000ULL);
    assert(token_reads == 2); /* Same token in two distinct caches; both records share each. */
    mixed = 1;
    RV_FIELD(record, MediaRecord_path_mode, uint8_t) = 1;
    stamp = (struct stamp){0};
    assert(identify(owner, &stamp, &bytes) == CATALOG_OK &&
           stamp.count == 2 && bytes == 3000000000ULL);
    assert(token_reads == 4);
    mixed = 0;
    RV_FIELD(record, MediaRecord_path_mode, uint8_t) = RenewSharedPathMode;
    RV_FIELD(record, MediaRecord_next, void *) = NULL;
    RV_FIELD(owner, TrackData_record_count, uint32_t) = 1;
    expect("Old");
    assert(renew_catalog_status()->fingerprint_us == 17 && renew_catalog_status()->build_us == 17);
    path_reads = writes = 0;
    expect("Old");
    assert(!writes && !path_reads && renew_catalog_status()->cache_hit &&
           !renew_catalog_status()->build_us);

    /* Same source size, token, track ID and path; only the title bytes changed. */
    title[0] = 'B';
    fail_token = 3; /* Token disappears between identification and build. */
    struct rdb db;
    uint8_t *blob;
    assert(!renew_catalog_load(NULL, &db, &blob, &bytes) && !writes);
    assert(renew_catalog_status()->failure == CATALOG_INVALID_SOURCE);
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
    expect("Cld");
    seed_recovery();

    RV_FIELD(record, MediaRecord_flags_15, uint8_t) = 2;
    expect("Eld");
    writes = 0;
    RV_FIELD(record, MediaRecord_flags_15, uint8_t) = 6;
    expect("Eld");
    assert(!writes);
    RV_FIELD(record, MediaRecord_flags_15, uint8_t) = 4;
    expect("Eld");
    assert(writes);
    RV_FIELD(record, MediaRecord_kind, uint32_t) = 1;
    song_path = "/Music/song.ogg";
    kind = "Opus audio file";
    expect("Eld");
    kind = "Ogg Vorbis audio file";
    expect("Eld");
    RV_FIELD(owner, TrackData_record_count, uint32_t) = 0;
    RV_FIELD(owner, TrackData_records, void *) = NULL;
    expect(NULL);
    return 0;
}
