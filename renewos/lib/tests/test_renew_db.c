/* SPDX-License-Identifier: GPL-3.0-only */
#define _POSIX_C_SOURCE 200809L

#include "../renew_db.h"

#include <assert.h>
#include <inttypes.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

/* --- Tracking allocator (leak & OOM injection detection) --- */

struct test_alloc_ctx {
    size_t live_allocs;
    size_t total_allocs;
    size_t live_bytes;
    size_t peak_bytes;
    size_t fail_at; /* 0 = never fail, N = fail on Nth allocation */
};

static void *test_alloc(void *vctx, size_t size)
{
    struct test_alloc_ctx *ctx = (struct test_alloc_ctx *)vctx;
    ctx->total_allocs++;
    if (ctx->fail_at > 0u && ctx->total_allocs == ctx->fail_at) {
        return NULL;
    }
    size_t *p = malloc(sizeof(*p) + size);
    if (!p) {
        return NULL;
    }
    *p = size;
    ctx->live_allocs++;
    ctx->live_bytes += size;
    if (ctx->live_bytes > ctx->peak_bytes) {
        ctx->peak_bytes = ctx->live_bytes;
    }
    return p + 1;
}

static void test_free(void *vctx, void *ptr)
{
    struct test_alloc_ctx *ctx = (struct test_alloc_ctx *)vctx;
    if (ptr) {
        assert(ctx->live_allocs > 0u);
        size_t *p = (size_t *)ptr - 1;
        ctx->live_allocs--;
        ctx->live_bytes -= *p;
        free(p);
    }
}

static double now_us(void)
{
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (double)ts.tv_sec * 1e6 + (double)ts.tv_nsec / 1e3;
}

static void test_fold_next(void)
{
    const char *s = "ÉЁ\xff" "A\xe2\x82";
    assert(rdb_fold_next(&s) == 0xe9u);
    assert(rdb_fold_next(&s) == 0x451u);
    assert(rdb_fold_next(&s) == 0x1100ffu);
    assert(rdb_fold_next(&s) == 'a');
    assert(rdb_fold_next(&s) == 0x1100e2u);
    assert(rdb_fold_next(&s) == 0x110082u);
    assert(!*s);
}

static void test_spoken_albums(void)
{
    struct test_alloc_ctx actx = {0};
    struct rdb_allocator alloc = {test_alloc, test_free, &actx};
    const struct rdb_track_input tracks[] = {
        {.album = "Same", .artist = "Host", .bitrate_kbps = 320, .bit_depth = 24},
        {.album = "Same", .artist = "Host", .flags = RDB_TRACK_FLAG_AUDIOBOOK},
        {.album = "Same", .artist = "Host", .flags = RDB_TRACK_FLAG_PODCAST,
         .published = 20240229},
        {.album = "Same", .artist = "Host", .flags = RDB_TRACK_FLAG_AUDIOBOOK |
                                                     RDB_TRACK_FLAG_LOSSLESS},
    };
    uint8_t *blob;
    size_t size;
    struct rdb db;
    assert(renew_db_build(tracks, 4, &alloc, &blob, &size) == RDB_OK);
    assert(renew_db_mount(&db, blob, size) == RDB_OK);
    assert(db.album_count == 3 && db.tracks[1].album_id == db.tracks[3].album_id);
    assert(db.tracks[1].album_id != db.tracks[2].album_id);
    assert(db.tracks[0].bitrate_kbps == 320 && db.tracks[0].bit_depth == 24);
    assert(!rdb_published(&db.tracks[0]) && !rdb_published(&db.tracks[1]));
    assert(rdb_published(&db.tracks[2]) == 20240229);
    test_free(&actx, blob);
    assert(!actx.live_allocs);
}

static void test_empty_db(void)
{
    struct test_alloc_ctx actx = {0};
    struct rdb_allocator alloc = {test_alloc, test_free, &actx};
    uint8_t *blob = NULL;
    size_t blob_size = 0u;

    enum rdb_status st = renew_db_build(NULL, 0u, &alloc, &blob, &blob_size);
    assert(st == RDB_OK);
    assert(blob != NULL);
    assert(blob_size >= sizeof(struct rdb_header));
    assert(actx.live_allocs == 1u);

    struct rdb db;
    st = renew_db_mount(&db, blob, blob_size);
    assert(st == RDB_OK);
    assert(db.track_count == 0u);
    assert(db.album_artist_count == 0u);
    assert(db.artist_count == 0u);
    assert(db.album_count == 0u);
    assert(db.genre_count == 0u);
    assert(strcmp(rdb_str(&db, 0u), "") == 0);
    assert(rdb_get_track(&db, 0u) == NULL);
    assert(rdb_album_track_id(&db, 0u, 0u) == RDB_INVALID_ID);

    alloc.free(alloc.ctx, blob);
    assert(actx.live_allocs == 0u);
}

static void test_rockbox_album_artist_and_compilation(void)
{
    /* Verify tag resolution precedence: ALBUMARTIST -> TPE2 -> aART -> ARTIST. */
    struct rdb_artist_tags t1 = {"Various Artists", "TPE2Val", "aARTVal", "TrackArt"};
    assert(strcmp(rdb_resolve_album_artist_tags(&t1), "Various Artists") == 0);

    struct rdb_artist_tags t2 = {"   ", "TPE2Val", "aARTVal", "TrackArt"};
    assert(strcmp(rdb_resolve_album_artist_tags(&t2), "TPE2Val") == 0);

    struct rdb_artist_tags t3 = {NULL, "", "aARTVal", "TrackArt"};
    assert(strcmp(rdb_resolve_album_artist_tags(&t3), "aARTVal") == 0);

    struct rdb_artist_tags t4 = {NULL, NULL, " ", "TrackArt"};
    assert(strcmp(rdb_resolve_album_artist_tags(&t4), "TrackArt") == 0);

    struct rdb_artist_tags t5 = {NULL, NULL, NULL, "  \t"};
    assert(strcmp(rdb_resolve_album_artist_tags(&t5), "Unknown Artist") == 0);

    /*
     * Test:
     * 1. Featuring tracks on "DAMN." with album_artist="Kendrick Lamar" MUST stay 1 album.
     * 2. Compilation "Drive OST" with album_artist="Various Artists" MUST stay 1 album.
     * 3. Same album name "Greatest Hits" under "Queen" vs "ABBA" MUST be 2 separate albums.
     * 4. Case-insensitive merge ("Björk" + "BJÖRK", "Кино" + "КИНО").
     * 5. Multi-disc sorting + tie-breaking by title.
     * 6. Artwork locator (embedded inherits path, folder uses art_path, none = 0).
     */
    const struct rdb_track_input inputs[] = {
        /* Scrambled multi-disc album with featuring artists */
        {.path = "/Music/KL/DAMN/02-01.flac",
         .title = "DUCKWORTH.",
         .artist = "Kendrick Lamar",
         .album_artist = "Kendrick Lamar",
         .album = "DAMN.",
         .genre = "Hip-Hop",
         .duration_ms = 248000u,
         .sample_rate = 44100u,
         .disc_number = 2u,
         .track_number = 1u,
         .year = 2017u,
         .bit_depth = 16u,
         .codec = RDB_CODEC_FLAC,
         .flags = RDB_TRACK_FLAG_LOSSLESS,
         .art_kind = RDB_ART_EMBEDDED,
         .art_path = NULL,
         .art_offset = 1024u,
         .art_length = 45000u},
        {.path = "/Music/KL/DAMN/01-10.flac",
         .title = "LOVE.",
         .artist = "Kendrick Lamar feat. Zacari",
         .album_artist = "Kendrick Lamar",
         .album = "DAMN.",
         .genre = "Hip-Hop",
         .duration_ms = 213000u,
         .disc_number = 1u,
         .track_number = 10u,
         .year = 2017u,
         .codec = RDB_CODEC_FLAC,
         .flags = RDB_TRACK_FLAG_LOSSLESS,
         .art_kind = RDB_ART_NONE},
        {.path = "/Music/KL/DAMN/01-02.flac",
         .title = "LOYALTY.",
         .artist = "Kendrick Lamar feat. Rihanna",
         .album_artist = "kendrick lamar", /* different case! */
         .album = "damn.",                 /* different case! */
         .genre = "hip-hop",
         .duration_ms = 227000u,
         .disc_number = 1u,
         .track_number = 2u,
         .year = 2017u,
         .codec = RDB_CODEC_FLAC,
         .flags = RDB_TRACK_FLAG_LOSSLESS,
         .art_kind = RDB_ART_EMBEDDED,
         .art_path = NULL,
         .art_offset = 512u,
         .art_length = 32000u},
        {.path = "/Music/KL/DAMN/01-01.flac",
         .title = "BLOOD.",
         .artist = "Kendrick Lamar",
         .album_artist = "Kendrick Lamar",
         .album = "DAMN.",
         .genre = "Hip-Hop",
         .duration_ms = 118000u,
         .disc_number = 1u,
         .track_number = 1u,
         .year = 2017u,
         .codec = RDB_CODEC_FLAC,
         .flags = RDB_TRACK_FLAG_LOSSLESS,
         .art_kind = RDB_ART_NONE},

        /* Compilation with distinct track artists */
        {.path = "/Music/Drive/02.mp3",
         .title = "Under Your Spell",
         .artist = "Desire",
         .album_artist = "Various Artists",
         .album = "Drive OST",
         .genre = "Synthwave",
         .disc_number = 1u,
         .track_number = 2u,
         .year = 2011u,
         .flags = RDB_TRACK_FLAG_COMPILATION,
         .art_kind = RDB_ART_FOLDER,
         .art_path = "/Music/Drive/cover.jpg",
         .art_length = 18000u},
        {.path = "/Music/Drive/01.mp3",
         .title = "Nightcall",
         .artist = "Kavinsky",
         .album_artist = "Various Artists",
         .album = "Drive OST",
         .genre = "Synthwave",
         .disc_number = 1u,
         .track_number = 1u,
         .year = 2011u,
         .flags = RDB_TRACK_FLAG_COMPILATION,
         .art_kind = RDB_ART_FOLDER,
         .art_path = "/Music/Drive/cover.jpg",
         .art_length = 18000u},

        /* Two albums with same name, different album artists (fallback to artist) */
        {.path = "/Music/Queen/GH/01.m4a",
         .title = "Bohemian Rhapsody",
         .artist = "Queen",
         .album_artist = NULL,
         .album = "Greatest Hits",
         .genre = "Rock",
         .disc_number = 1u,
         .track_number = 1u,
         .year = 1981u},
        {.path = "/Music/ABBA/GH/01.m4a",
         .title = "SOS",
         .artist = "ABBA",
         .album_artist = "",
         .album = "Greatest Hits",
         .genre = "Pop",
         .disc_number = 1u,
         .track_number = 1u,
         .year = 1975u},

        /* Non-ASCII UTF-8 case folding & duplicate track number tie-break */
        {.path = "/Music/Bjork/02.flac",
         .title = "Jóga",
         .artist = "BJÖRK",
         .album_artist = "BJÖRK",
         .album = "Homogenic",
         .genre = "Electronic",
         .disc_number = 1u,
         .track_number = 1u},
        {.path = "/Music/Bjork/01.flac",
         .title = "Hunter",
         .artist = "Björk",
         .album_artist = "Björk",
         .album = "Homogenic",
         .genre = "Electronic",
         .disc_number = 1u,
         .track_number = 1u},
        {.path = "/Music/Kino/01.mp3",
         .title = "Группа крови",
         .artist = "Кино",
         .album_artist = "КИНО",
         .album = "Группа крови",
         .genre = "Rock",
         .disc_number = 1u,
         .track_number = 1u},
        {.path = "/Music/Utada/01.flac",
         .title = "First Love",
         .artist = "宇多田ヒカル",
         .album_artist = NULL,
         .album = "First Love",
         .genre = "J-Pop",
         .disc_number = 1u,
         .track_number = 1u},
    };

    const uint32_t count = (uint32_t)(sizeof(inputs) / sizeof(inputs[0]));
    struct test_alloc_ctx actx = {0};
    struct rdb_allocator alloc = {test_alloc, test_free, &actx};
    uint8_t *blob = NULL;
    size_t blob_size = 0u;

    enum rdb_status st = renew_db_build(inputs, count, &alloc, &blob, &blob_size);
    assert(st == RDB_OK);
    assert(actx.live_allocs == 1u);

    struct rdb db;
    st = renew_db_mount(&db, blob, blob_size);
    assert(st == RDB_OK);

    assert(db.track_count == count);
    /* Album artists: ABBA, Björk, Kendrick Lamar, Queen, Various Artists, Кино, 宇多田ヒカル (7) */
    assert(db.album_artist_count == 7u);
    /* Track artists: ABBA, Björk, Desire, Kavinsky, Kendrick Lamar, KL feat. Rihanna, KL feat. Zacari, Queen, Кино, 宇多田ヒカル (10) */
    assert(db.artist_count == 10u);
    /* Albums: DAMN., Drive OST, First Love, Greatest Hits (ABBA), Greatest Hits (Queen), Homogenic, Группа крови (7) */
    assert(db.album_count == 7u);

    /* Verify DAMN. is NOT fragmented and tracks are in exact (disc, track) order! */
    const struct rdb_album *damn = &db.albums[0];
    assert(rdb_strcasecmp_utf8(rdb_str(&db, damn->name_off), "DAMN.") == 0);
    assert(damn->track_count == 4u);
    assert(damn->art_kind == RDB_ART_EMBEDDED);
    /* Track 1 (BLOOD.) has no art, Track 2 (LOYALTY.) has embedded art -> selected deterministically! */
    assert(damn->art_offset == 512u);
    assert(damn->art_length == 32000u);

    const char *expected_damn_titles[4] = {"BLOOD.", "LOYALTY.", "LOVE.", "DUCKWORTH."};
    for (uint32_t i = 0u; i < 4u; i++) {
        uint32_t tid = rdb_album_track_id(&db, 0u, i);
        const struct rdb_track *tr = rdb_get_track(&db, tid);
        assert(tr != NULL);
        assert(strcmp(rdb_str(&db, tr->title_off), expected_damn_titles[i]) == 0);
        if (i == 1u) {
            /* Embedded art path deduplicated with track path! */
            assert(damn->art_str_off == tr->path_off);
        }
    }

    /* Verify Drive OST compilation */
    const struct rdb_album *drive = &db.albums[1];
    assert(strcmp(rdb_str(&db, drive->name_off), "Drive OST") == 0);
    assert(drive->track_count == 2u);
    assert((drive->flags & RDB_ALBUM_FLAG_COMPILATION) != 0u);
    assert(drive->art_kind == RDB_ART_FOLDER);
    assert(strcmp(rdb_str(&db, drive->art_str_off), "/Music/Drive/cover.jpg") == 0);
    assert(strcmp(rdb_str(&db, db.album_artists[drive->album_artist_id].name_off),
                  "Various Artists") == 0);

    /* Verify two separate "Greatest Hits" albums ordered by album_artist (ABBA < Queen) */
    const struct rdb_album *gh1 = &db.albums[3];
    const struct rdb_album *gh2 = &db.albums[4];
    assert(strcmp(rdb_str(&db, gh1->name_off), "Greatest Hits") == 0);
    assert(strcmp(rdb_str(&db, gh2->name_off), "Greatest Hits") == 0);
    assert(strcmp(rdb_str(&db, db.album_artists[gh1->album_artist_id].name_off), "ABBA") == 0);
    assert(strcmp(rdb_str(&db, db.album_artists[gh2->album_artist_id].name_off), "Queen") == 0);

    /* Verify Homogenic tie-breaks same (disc=1, track=1) by title ("Hunter" < "Jóga") */
    const struct rdb_album *homo = &db.albums[5];
    assert(strcmp(rdb_str(&db, homo->name_off), "Homogenic") == 0);
    assert(homo->track_count == 2u);
    assert(strcmp(rdb_str(&db, db.tracks[rdb_album_track_id(&db, 5u, 0u)].title_off),
                  "Hunter") == 0);
    assert(strcmp(rdb_str(&db, db.tracks[rdb_album_track_id(&db, 5u, 1u)].title_off),
                  "Jóga") == 0);

    alloc.free(alloc.ctx, blob);
    assert(actx.live_allocs == 0u);
}

static void test_mixed_index_ties(void)
{
    /* The two Alpha albums differ only by album artist. Track IDs 4 and 5
     * tie through the exact title, while 0 differs only by title case. */
    const struct rdb_track_input inputs[] = {
        {.title="echo", .artist="Lead", .album_artist="Z", .album="Alpha", .genre="Rock",
         .disc_number=1, .track_number=2, .year=2000, .art_kind=RDB_ART_EMBEDDED,
         .art_path="/back.jpg", .art_offset=50, .art_length=200},
        {.title="Zulu", .artist="Guest", .album_artist="A", .album="Beta", .genre="rock",
         .disc_number=1, .track_number=1},
        {.title="Echo", .artist="Guest", .album_artist="Z", .album="Alpha", .genre="Jazz",
         .disc_number=1, .track_number=2, .art_kind=RDB_ART_FOLDER,
         .art_path="/front.jpg", .art_length=99},
        {.title="alpha", .artist="Lead", .album_artist="A", .album="Beta", .genre="Jazz",
         .disc_number=1, .track_number=1},
        {.title="Echo", .artist="Lead", .album_artist="Z", .album="alpha", .genre="Rock",
         .disc_number=1, .track_number=2, .year=1996, .art_kind=RDB_ART_CACHE, .art_offset=23},
        {.title="Echo", .artist="Lead", .album_artist="Z", .album="Alpha", .genre="rock",
         .disc_number=1, .track_number=2},
        {.title="Last", .artist="lead", .album_artist="Z", .album="Alpha", .genre="Jazz",
         .disc_number=2, .track_number=1},
        {.title="Intro", .artist="Guest", .album_artist="A", .album="Alpha", .genre="Rock",
         .disc_number=1, .track_number=1},
        {.title="alpha", .artist="Lead", .album_artist="A", .album="Beta", .genre="Rock",
         .disc_number=1, .track_number=1},
        {.title="Alpha", .artist="Lead", .album_artist="A", .album="Beta", .genre="Jazz",
         .disc_number=1, .track_number=1},
        {.title="Intro", .artist="Guest", .album_artist="Z", .album="Alpha", .genre="Rock",
         .disc_number=1, .track_number=1},
        {.title="Intro", .artist="Guest", .album_artist="A", .album="Beta", .genre="Rock",
         .disc_number=2, .track_number=1},
    };
    const uint32_t album[] = {7, 10, 2, 4, 5, 0, 6, 9, 3, 8, 1, 11};
    const uint32_t artist[] = {7, 10, 2, 1, 11, 4, 5, 0, 6, 9, 3, 8};
    const uint32_t genre[] = {9, 3, 2, 6, 7, 8, 1, 11, 10, 4, 5, 0};
    const uint32_t title[] = {9, 3, 8, 2, 4, 5, 0, 7, 10, 11, 6, 1};
    struct test_alloc_ctx actx = {0};
    struct rdb_allocator alloc = {test_alloc, test_free, &actx};
    uint8_t *blob;
    size_t bytes;
    struct rdb db;
    assert(renew_db_build(inputs, sizeof(inputs) / sizeof(*inputs), &alloc,
                          &blob, &bytes) == RDB_OK);
    assert(renew_db_mount(&db, blob, bytes) == RDB_OK);
    assert(!memcmp(db.album_tracks, album, sizeof(album)));
    assert(!memcmp(db.artist_tracks, artist, sizeof(artist)));
    assert(!memcmp(db.genre_tracks, genre, sizeof(genre)));
    assert(!memcmp(db.title_order, title, sizeof(title)));
    const struct rdb_album *al = &db.albums[1];
    assert(al->year == 1996 && al->art_kind == RDB_ART_FOLDER);
    assert(al->art_offset == 0 && al->art_length == 99);
    assert(!strcmp(rdb_str(&db, al->art_str_off), "/front.jpg"));
    test_free(&actx, blob);
    assert(!actx.live_bytes);
}

enum { REFRESH_COUNT = 137 };

struct refresh_source {
    struct rdb_track_input song;
    char artist[32];
    char path[32];
    bool refresh;
    uint32_t stop;
};

static const struct rdb_track_input *next_song(void *ctx, uint32_t index)
{
    struct refresh_source *src = ctx;
    if (index == src->stop) {
        return NULL;
    }
    /* Scramble the stream; remove three artists and add three on refresh. */
    unsigned id = index * 53u % REFRESH_COUNT + (src->refresh ? 3u : 0u);
    snprintf(src->artist, sizeof(src->artist), "%s %03u", src->refresh ? "artist" : "Artist", id);
    snprintf(src->path, sizeof(src->path), "/song%03u.mp3", id);
    src->song = (struct rdb_track_input){
        .path = src->path,
        .album_artist = src->artist,
        .album = src->refresh ? "greatest hits" : "Greatest Hits",
        .art_kind = src->refresh ? RDB_ART_NONE : id % 4u,
        .art_path = "/cover.jpg",
        .art_offset = 500u + id,
    };
    if (src->refresh && id == 7u) {
        src->song.art_kind = RDB_ART_EMBEDDED;
        src->song.art_path = NULL;
    }
    return &src->song;
}

static void test_refresh_art_identity(void)
{
    struct test_alloc_ctx actx = {0};
    struct rdb_allocator alloc = {test_alloc, test_free, &actx};
    uint8_t *old, *fresh;
    size_t bytes;
    struct rdb seed, db;
    struct refresh_source src = {.stop = REFRESH_COUNT};
    assert(renew_db_build_stream(next_song, &src, REFRESH_COUNT, NULL, &alloc,
                                 &old, &bytes) == RDB_OK);
    assert(renew_db_mount(&seed, old, bytes) == RDB_OK);
    src.refresh = true;
    actx.total_allocs = 0;
    assert(renew_db_build_stream(next_song, &src, REFRESH_COUNT, &seed, &alloc,
                                 &fresh, &bytes) == RDB_OK);
    assert(renew_db_mount(&db, fresh, bytes) == RDB_OK);
    assert(db.album_count == REFRESH_COUNT);
    for (uint32_t i = 0; i < db.album_count; i++) {
        const struct rdb_album *al = &db.albums[i];
        unsigned id = i + 3u;
        if (id == 7u) {
            assert(al->art_kind == RDB_ART_EMBEDDED);
            assert(!strcmp(rdb_str(&db, al->art_str_off), "/song007.mp3"));
        } else if (id < REFRESH_COUNT && id % 4u == RDB_ART_CACHE) {
            assert(al->art_kind == RDB_ART_CACHE && al->art_offset == 500u + id);
        } else {
            /* A file locator alone is not proof of a matching cached cover. */
            assert(al->art_kind == RDB_ART_NONE);
        }
    }

    /* Exercise every allocation including rehash, pool growth and final
     * serialization. The borrowed seed must survive every failed refresh. */
    for (size_t fail = 1; fail <= actx.total_allocs; fail++) {
        struct test_alloc_ctx oom_ctx = {.fail_at = fail};
        struct rdb_allocator oom_alloc = {test_alloc, test_free, &oom_ctx};
        uint8_t *out = fresh;
        size_t len = bytes;
        assert(renew_db_build_stream(next_song, &src, REFRESH_COUNT, &seed, &oom_alloc,
                                     &out, &len) == RDB_ERR_NOMEM);
        assert(!out && !len && !oom_ctx.live_allocs && !oom_ctx.live_bytes);
    }
    src.stop = REFRESH_COUNT - 1u;
    uint8_t *out = fresh;
    size_t len = bytes;
    assert(renew_db_build_stream(next_song, &src, REFRESH_COUNT, &seed, &alloc,
                                 &out, &len) == RDB_ERR_CORRUPT);
    assert(!out && !len && actx.live_allocs == 2u);
    assert(renew_db_mount(&seed, old, seed.blob_size) == RDB_OK);
    test_free(&actx, old);
    test_free(&actx, fresh);
    assert(!actx.live_allocs && !actx.live_bytes);
}

static const struct rdb_track_input *repeat_song(void *ctx, uint32_t index)
{
    (void)index;
    return ctx;
}

static size_t peak_for_repeated_track(uint32_t count, uint8_t art_kind)
{
    struct test_alloc_ctx actx = {0};
    struct rdb_allocator alloc = {test_alloc, test_free, &actx};
    struct rdb_track_input song = {.path = "/a.mp3", .art_kind = art_kind};
    uint8_t *blob;
    size_t bytes;
    assert(renew_db_build_stream(repeat_song, &song, count, NULL, &alloc,
                                 &blob, &bytes) == RDB_OK);
    assert(actx.live_bytes == bytes);
    test_free(&actx, blob);
    return actx.peak_bytes - bytes;
}

static void test_peak_staging(void)
{
    /* With identical strings and entities, only the raw track rows grow
     * outside the blob, even when every track supplies a locator. */
    const uint32_t small = 128, large = 1024;
    size_t growth = (large - small) * sizeof(struct rdb_track);
    size_t base = peak_for_repeated_track(small, RDB_ART_NONE);
    assert(peak_for_repeated_track(large, RDB_ART_NONE) <= base + growth);
    assert(peak_for_repeated_track(large, RDB_ART_EMBEDDED) <= base + growth);
}

static void test_corruption_and_validation(void)
{
    const struct rdb_track_input in = {
        .path = "/Music/Test/01.flac",
        .title = "Track One",
        .artist = "Artist",
        .album_artist = "Artist",
        .album = "Album",
        .genre = "Rock",
        .disc_number = 1u,
        .track_number = 1u,
    };
    struct test_alloc_ctx actx = {0};
    struct rdb_allocator alloc = {test_alloc, test_free, &actx};
    uint8_t *blob = NULL;
    size_t blob_size = 0u;
    assert(renew_db_build(&in, 1u, &alloc, &blob, &blob_size) == RDB_OK);

    struct rdb db;
    assert(renew_db_mount(&db, blob, blob_size) == RDB_OK);

    /* Alignment check */
    uint8_t *unaligned = (uint8_t *)malloc(blob_size + 4u);
    assert(unaligned != NULL);
    memcpy(unaligned + 1, blob, blob_size);
    assert(renew_db_mount(&db, unaligned + 1, blob_size) == RDB_ERR_ALIGNMENT);
    free(unaligned);

    /* Truncated */
    assert(renew_db_mount(&db, blob, sizeof(struct rdb_header) - 1u) == RDB_ERR_TRUNCATED);
    assert(renew_db_mount(&db, blob, blob_size - 4u) == RDB_ERR_TRUNCATED);

    /* Bad magic */
    uint8_t *copy = (uint8_t *)malloc(blob_size);
    assert(copy != NULL);

    memcpy(copy, blob, blob_size);
    copy[0] ^= 0x01u;
    assert(renew_db_mount(&db, copy, blob_size) == RDB_ERR_BAD_MAGIC);

    /* Bad version */
    memcpy(copy, blob, blob_size);
    copy[4] ^= 0x02u;
    assert(renew_db_mount(&db, copy, blob_size) == RDB_ERR_BAD_VERSION);

    /* Flip a bit in payload (tracks / string pool) -> CRC failure */
    memcpy(copy, blob, blob_size);
    copy[sizeof(struct rdb_header) + 3u] ^= 0x80u;
    assert(renew_db_mount(&db, copy, blob_size) == RDB_ERR_BAD_CRC);

    memcpy(copy, blob, blob_size);
    copy[blob_size - 2u] ^= 0x04u;
    assert(renew_db_mount(&db, copy, blob_size) == RDB_ERR_BAD_CRC);

    /* Crafted blob with valid CRC32 but out-of-bounds foreign key -> RDB_ERR_CORRUPT */
    memcpy(copy, blob, blob_size);
    struct rdb_header *hdr = (struct rdb_header *)copy;
    struct rdb_track *tr = (struct rdb_track *)(copy + hdr->tracks_off);
    tr->album_id = 999u;
    /* Recompute CRC over header without crc32 + payload */
    uint32_t crc_off = (uint32_t)offsetof(struct rdb_header, crc32);
    uint8_t *tmp = (uint8_t *)malloc(blob_size - 4u);
    assert(tmp != NULL);
    memcpy(tmp, copy, crc_off);
    memcpy(tmp + crc_off, copy + crc_off + 4u, blob_size - crc_off - 4u);
    hdr->crc32 = rdb_crc32(tmp, blob_size - 4u);
    free(tmp);
    assert(renew_db_mount(&db, copy, blob_size) == RDB_ERR_CORRUPT);

    free(copy);
    alloc.free(alloc.ctx, blob);
    assert(actx.live_allocs == 0u);
}

static void test_10000_tracks_and_benchmark(void)
{
    static const char *const k_utf8_artists[] = {
        "Björk",         "Édith Piaf",    "Sigur Rós",       "Mötley Crüe",
        "宇多田ヒカル",  "Кино",          "Łukasz Pawlik",   "Daft Punk",
        "Radiohead",     "Kendrick Lamar","Miles Davis",     "Aphex Twin",
        "Boards of Canada","Nujabes",     "坂本龍一",        "Žižek Collective",
    };
    static const char *const k_genres[] = {
        "Electronic", "Rock", "Hip-Hop", "Jazz", "Ambient",
        "Classical",  "Pop",  "Folk",    "Indie","Synthwave",
        "Metal",      "Soul", "Funk",    "R&B",  "Soundtrack",
        "Experimental"
    };
    const uint32_t num_utf8 = (uint32_t)(sizeof(k_utf8_artists) / sizeof(k_utf8_artists[0]));
    const uint32_t num_genres = (uint32_t)(sizeof(k_genres) / sizeof(k_genres[0]));

    const uint32_t N = 10000u;
    struct rdb_track_input *tracks =
        (struct rdb_track_input *)calloc(N, sizeof(*tracks));
    char (*paths)[64] = calloc(N, sizeof(*paths));
    char (*titles)[64] = calloc(N, sizeof(*titles));
    char (*artists)[64] = calloc(N, sizeof(*artists));
    char (*album_artists)[64] = calloc(N, sizeof(*album_artists));
    char (*albums)[64] = calloc(N, sizeof(*albums));
    char (*art_paths)[64] = calloc(N, sizeof(*art_paths));
    assert(tracks && paths && titles && artists && album_artists && albums && art_paths);

    /*
     * Layout of 10,000 tracks (800 albums total):
     * - Tracks 0..8499   (8,500 tracks): 700 regular albums (~12-13 tracks each,
     *   multi-disc on every 5th album, mixed ASCII + UTF-8, album_artist == artist
     *   or NULL fallback).
     * - Tracks 8500..9999 (1,500 tracks where album_artist != artist!):
     *   * 100 albums (15 tracks each):
     *     - 50 compilation albums: album_artist = "Various Artists", unique guest track artists.
     *     - 50 solo-artist albums with featuring guests: album_artist = "Featured AA %03u",
     *       artist = "Featured AA %03u feat. Guest %02u".
     * Scrambled into pseudo-random input order via coprime stride!
     */
    uint32_t diff_aa_count = 0u;
    for (uint32_t logical = 0u; logical < N; logical++) {
        /* Permutation with gcd(7919, 10000) == 1 so input order is scrambled. */
        uint32_t idx = (logical * 7919u + 137u) % N;

        uint32_t album_num = 0u;
        uint32_t disc = 1u;
        uint32_t trk = 1u;

        if (logical < 8500u) {
            album_num = logical % 700u;
            uint32_t pos_in_album = logical / 700u; /* 0..12 */
            uint32_t aa_num = album_num % 200u;
            if (aa_num < num_utf8) {
                snprintf(artists[idx], sizeof(artists[idx]), "%s",
                         k_utf8_artists[aa_num]);
            } else {
                snprintf(artists[idx], sizeof(artists[idx]), "Artist %03u", aa_num);
            }
            /* Alternate explicit album_artist and NULL fallback */
            if ((logical & 1u) == 0u) {
                snprintf(album_artists[idx], sizeof(album_artists[idx]), "%s",
                         artists[idx]);
                tracks[idx].album_artist = album_artists[idx];
            } else {
                tracks[idx].album_artist = NULL;
            }
            snprintf(albums[idx], sizeof(albums[idx]), "Album %03u (%s)", album_num,
                     (album_num % 7u == 0u) ? "Édition" : "LP");

            if (album_num % 5u == 0u) {
                /* Multi-disc: discs 1, 2, 3 */
                disc = (pos_in_album % 3u) + 1u;
                trk = (pos_in_album / 3u) + 1u;
            } else {
                disc = 1u;
                trk = pos_in_album + 1u;
            }
        } else {
            /* 1,500 tracks where album_artist != artist */
            uint32_t k = logical - 8500u; /* 0..1499 */
            uint32_t special_al = k / 15u; /* 0..99 */
            uint32_t pos_in_album = k % 15u;
            album_num = 700u + special_al;
            diff_aa_count++;

            if (special_al < 50u) {
                snprintf(album_artists[idx], sizeof(album_artists[idx]),
                         "Various Artists");
                snprintf(artists[idx], sizeof(artists[idx]), "Comp Guest %03u",
                         (special_al * 15u + pos_in_album) % 180u);
                snprintf(albums[idx], sizeof(albums[idx]), "Compilation Vol. %02u",
                         special_al + 1u);
                tracks[idx].flags |= RDB_TRACK_FLAG_COMPILATION;
            } else {
                uint32_t solo = special_al - 50u;
                snprintf(album_artists[idx], sizeof(album_artists[idx]),
                         "Headliner %02u", solo);
                snprintf(artists[idx], sizeof(artists[idx]),
                         "Headliner %02u feat. Guest %02u", solo, pos_in_album);
                snprintf(albums[idx], sizeof(albums[idx]), "Feature LP %02u", solo);
            }
            tracks[idx].album_artist = album_artists[idx];
            disc = (pos_in_album >= 8u) ? 2u : 1u;
            trk = (pos_in_album >= 8u) ? (pos_in_album - 7u) : (pos_in_album + 1u);
        }

        snprintf(paths[idx], sizeof(paths[idx]), "/Music/AL%03u/D%u-T%02u-%05u.flac",
                 album_num, disc, trk, logical);
        snprintf(titles[idx], sizeof(titles[idx]), "%s Track %05u",
                 (logical % 11u == 0u) ? "Étoile" : "Song", logical);

        tracks[idx].path = paths[idx];
        tracks[idx].title = titles[idx];
        tracks[idx].artist = artists[idx];
        tracks[idx].album = albums[idx];
        tracks[idx].genre = k_genres[album_num % num_genres];
        tracks[idx].duration_ms = 180000u + (logical % 120u) * 1000u;
        tracks[idx].sample_rate = (logical % 3u == 0u) ? 48000u : 44100u;
        tracks[idx].disc_number = (uint16_t)disc;
        tracks[idx].track_number = (uint16_t)trk;
        tracks[idx].year = (uint16_t)(1970u + (album_num % 55u));
        tracks[idx].bitrate_kbps = 950u;
        tracks[idx].bit_depth = 16u;
        tracks[idx].codec =
            (logical % 4u == 0u) ? RDB_CODEC_ALAC : RDB_CODEC_FLAC;
        tracks[idx].flags |= RDB_TRACK_FLAG_LOSSLESS;

        if (album_num % 3u == 0u) {
            tracks[idx].art_kind = RDB_ART_EMBEDDED;
            tracks[idx].art_path = NULL;
            tracks[idx].art_offset = 4096u;
            tracks[idx].art_length = 24000u;
        } else if (album_num % 3u == 1u) {
            snprintf(art_paths[idx], sizeof(art_paths[idx]), "/Music/AL%03u/cover.jpg",
                     album_num);
            tracks[idx].art_kind = RDB_ART_FOLDER;
            tracks[idx].art_path = art_paths[idx];
            tracks[idx].art_length = 16000u;
        } else {
            tracks[idx].art_kind = RDB_ART_NONE;
        }
    }
    assert(diff_aa_count == 1500u);

    struct test_alloc_ctx actx = {0};
    struct rdb_allocator alloc = {test_alloc, test_free, &actx};
    uint8_t *blob = NULL;
    size_t blob_size = 0u;

    double t_build0 = now_us();
    enum rdb_status st = renew_db_build(tracks, N, &alloc, &blob, &blob_size);
    double t_build_us = now_us() - t_build0;
    assert(st == RDB_OK);
    assert(blob != NULL);
    assert(actx.live_allocs == 1u);

    struct rdb db;
    st = renew_db_mount(&db, blob, blob_size);
    assert(st == RDB_OK);
    assert(db.track_count == N);
    /* Exactly 800 albums: 700 regular + 50 compilations + 50 feature LPs (ZERO fragmentation!) */
    assert(db.album_count == 800u);
    /* Album artists: 200 regular + 1 ("Various Artists") + 50 ("Headliner 00..49") = 251 */
    assert(db.album_artist_count == 251u);
    assert(db.genre_count == num_genres);

    /* Verify album_artists[] sorted case-insensitively and totals sum cleanly. */
    uint32_t total_aa_albums = 0u;
    uint32_t total_aa_tracks = 0u;
    for (uint32_t i = 0u; i < db.album_artist_count; i++) {
        if (i > 0u) {
            assert(rdb_strcasecmp_utf8(rdb_str(&db, db.album_artists[i - 1u].name_off),
                                       rdb_str(&db, db.album_artists[i].name_off)) <= 0);
        }
        total_aa_albums += db.album_artists[i].album_count;
        total_aa_tracks += db.album_artists[i].track_count;

        for (uint32_t j = 0u; j < db.album_artists[i].album_count; j++) {
            uint32_t al_id = rdb_album_artist_album_id(&db, i, j);
            assert(al_id < db.album_count);
            assert(db.albums[al_id].album_artist_id == i);
            if (j > 0u) {
                uint32_t prev_al = rdb_album_artist_album_id(&db, i, j - 1u);
                assert(rdb_strcasecmp_utf8(rdb_str(&db, db.albums[prev_al].name_off),
                                           rdb_str(&db, db.albums[al_id].name_off)) <= 0);
            }
        }
    }
    assert(total_aa_albums == db.album_count);
    assert(total_aa_tracks == N);

    /* Verify artists[] sorted and tracks cover all N. */
    uint32_t total_ar_tracks = 0u;
    for (uint32_t i = 0u; i < db.artist_count; i++) {
        if (i > 0u) {
            assert(rdb_strcasecmp_utf8(rdb_str(&db, db.artists[i - 1u].name_off),
                                       rdb_str(&db, db.artists[i].name_off)) <= 0);
        }
        total_ar_tracks += db.artists[i].track_count;
        for (uint32_t j = 0u; j < db.artists[i].track_count; j++) {
            uint32_t tid = rdb_artist_track_id(&db, i, j);
            assert(db.tracks[tid].artist_id == i);
        }
    }
    assert(total_ar_tracks == N);

    /* Verify albums[] sorted, album_tracks[] visits every track once in (disc, track, title) order. */
    uint8_t *seen = (uint8_t *)calloc(N, 1u);
    assert(seen != NULL);
    uint32_t total_al_tracks = 0u;
    for (uint32_t i = 0u; i < db.album_count; i++) {
        if (i > 0u) {
            int cmp = rdb_strcasecmp_utf8(rdb_str(&db, db.albums[i - 1u].name_off),
                                          rdb_str(&db, db.albums[i].name_off));
            assert(cmp <= 0);
            if (cmp == 0) {
                assert(db.albums[i - 1u].album_artist_id <= db.albums[i].album_artist_id);
            }
        }
        total_al_tracks += db.albums[i].track_count;
        for (uint32_t j = 0u; j < db.albums[i].track_count; j++) {
            uint32_t tid = rdb_album_track_id(&db, i, j);
            assert(tid < N);
            assert(!seen[tid]);
            seen[tid] = 1u;
            assert(db.tracks[tid].album_id == i);
            if (j > 0u) {
                uint32_t prev_tid = rdb_album_track_id(&db, i, j - 1u);
                const struct rdb_track *a = &db.tracks[prev_tid];
                const struct rdb_track *b = &db.tracks[tid];
                assert(a->disc_number < b->disc_number ||
                       (a->disc_number == b->disc_number &&
                        (a->track_number < b->track_number ||
                         (a->track_number == b->track_number &&
                          rdb_strcasecmp_utf8(rdb_str(&db, a->title_off),
                                              rdb_str(&db, b->title_off)) <= 0))));
            }
        }
    }
    assert(total_al_tracks == N);

    /* Verify genres[] sorted and complete. */
    uint32_t total_gn_tracks = 0u;
    for (uint32_t i = 0u; i < db.genre_count; i++) {
        if (i > 0u) {
            assert(rdb_strcasecmp_utf8(rdb_str(&db, db.genres[i - 1u].name_off),
                                       rdb_str(&db, db.genres[i].name_off)) <= 0);
        }
        total_gn_tracks += db.genres[i].track_count;
    }
    assert(total_gn_tracks == N);

    /* Verify title_order[] sorted and complete. */
    memset(seen, 0, N);
    for (uint32_t i = 0u; i < N; i++) {
        uint32_t tid = rdb_title_order_track_id(&db, i);
        assert(tid < N && !seen[tid]);
        seen[tid] = 1u;
        if (i > 0u) {
            uint32_t prev_tid = rdb_title_order_track_id(&db, i - 1u);
            assert(rdb_strcasecmp_utf8(rdb_str(&db, db.tracks[prev_tid].title_off),
                                       rdb_str(&db, db.tracks[tid].title_off)) <= 0);
        }
    }
    free(seen);

    /* Verify CRC corruption on the 10,000-track blob */
    blob[blob_size / 2u] ^= 0x01u;
    assert(renew_db_mount(&db, blob, blob_size) == RDB_ERR_BAD_CRC);
    blob[blob_size / 2u] ^= 0x01u;
    assert(renew_db_mount(&db, blob, blob_size) == RDB_OK);

    /* Benchmark renew_db_mount() across 100 runs */
    const int iters = 100;
    double min_us = 1e18;
    double sum_us = 0.0;
    for (int r = 0; r < iters; r++) {
        struct rdb bench_db;
        double t0 = now_us();
        enum rdb_status bst = renew_db_mount(&bench_db, blob, blob_size);
        double dt = now_us() - t0;
        assert(bst == RDB_OK);
        if (dt < min_us) {
            min_us = dt;
        }
        sum_us += dt;
    }

    printf("[renew_db 10,000 tracks] peak=%zu bytes, blob_size=%zu bytes (%.2f KB), "
           "string_pool=%" PRIu32 " bytes, albums=%" PRIu32 ", "
           "album_artists=%" PRIu32 ", artists=%" PRIu32 ", genres=%" PRIu32 "\n",
           actx.peak_bytes, blob_size, (double)blob_size / 1024.0, db.string_pool_size, db.album_count,
           db.album_artist_count, db.artist_count, db.genre_count);
    printf("[renew_db 10,000 tracks] build=%.2f ms, mount_avg=%.3f ms (%.1f us), "
           "mount_min=%.3f ms (%.1f us)\n",
           t_build_us / 1000.0, (sum_us / (double)iters) / 1000.0,
           sum_us / (double)iters, min_us / 1000.0, min_us);

    alloc.free(alloc.ctx, blob);
    assert(actx.live_allocs == 0u);

    free(tracks);
    free(paths);
    free(titles);
    free(artists);
    free(album_artists);
    free(albums);
    free(art_paths);
}

int main(void)
{
    test_fold_next();
    test_empty_db();
    test_spoken_albums();
    test_rockbox_album_artist_and_compilation();
    test_mixed_index_ties();
    test_refresh_art_identity();
    test_peak_staging();
    test_corruption_and_validation();
    test_10000_tracks_and_benchmark();
    printf("test_renew_db: ALL PASSED\n");
    return 0;
}
