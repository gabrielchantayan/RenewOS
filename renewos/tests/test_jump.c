/* SPDX-License-Identifier: GPL-3.0-only */
#ifdef __APPLE__
#define _DARWIN_C_SOURCE
#else
#define _POSIX_C_SOURCE 200809L
#endif
#include "browse.h"
#include "jump.h"
#include <assert.h>
#include <fcntl.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

static void test_hold(void)
{
    struct jump_hold hold = {0};
    uint32_t now = UINT32_MAX - 100000;
    jump_start(&hold, 1, 4, now);
    assert(!jump_tick(&hold, 4, now + 299999));
    now += 300000;
    assert(jump_tick(&hold, 4, now) == 1);
    for (unsigned i = 0; i < 16; ++i) {
        now += i < 11 ? 160000 - i * 10000 : 50000;
        assert(!jump_tick(&hold, 4, now - 1));
        assert(jump_tick(&hold, 4, now) == 1);
    }
    /* A native long press need not send a release. Even between repeats,
     * losing the physical button disarms the gesture permanently. */
    assert(!jump_tick(&hold, 2, now + 1));
    assert(!jump_tick(&hold, 4, now + 50000));
    jump_start(&hold, -1, 2, now);
    assert(!jump_tick(&hold, 2, now + 50000));
    assert(jump_tick(&hold, 2, now + 1000000) == -1);
    assert(!jump_tick(&hold, 2, now + 1000001));
    jump_cancel(&hold);
    assert(!jump_tick(&hold, 2, now + 2000000));
    jump_start(&hold, 1, 4, now);
    assert(!jump_tick(&hold, 0, now + 300000));
    assert(!jump_tick(&hold, 4, now + 600000));
}

/* Apple has a later first-track year and an earlier first-track import than
 * its second track. Artist, title, album and album artist orders differ. */
#define TRACK(n, name, performer, record, credit, style, yr) \
    {.path = "/Music/" #n ".mp3", .title = name, .artist = performer, .album = record, \
     .album_artist = credit, .genre = style, .year = yr, .track_number = n + 1, \
     .flags = RDB_TRACK_FLAG_LOSSLESS}
static const struct rdb_track_input input[] = {
    TRACK(0, "One", "Zelda", "Albatross", "Berlin", "Blues", 2000),
    TRACK(1, "Écho", "Ana", "Apple", "Aria", "Rock", 2020),
    TRACK(2, "étude", "Ana", "Apple", "Aria", "Rock", 1999),
    TRACK(3, "Far", "Aria", "Bloom", "Aria", "Rock", 1999),
    TRACK(4, "Air", "Ana", "Cedar", "Aria", "Rap", 1999),
    TRACK(5, "Beat", "Bruno", "Delta", "Apricot", "Bop", 2011),
    TRACK(6, "Boat", "Berta", "Elm", "Boston", "Rap", 2011),
    TRACK(7, "Song", "Aster", "Fern", "Cedar", "Bop", 0),
    TRACK(8, "Blue", "Aria", "Gecko", "Aria", "Rap", 0),
};
static const struct rdb_track_input spoken[] = {
    {.path = "/Podcasts/Z.mp3", .album = "Z"}, {.path = "/Audiobooks/A.m4b", .album = "A"}
};
enum { N = sizeof input / sizeof *input };
static ui_shell_t sh;
static int date_reads;

static uint32_t added(unsigned song)
{
    static const unsigned day[] = {3, 2, 4, 4, 3, 1, 0, 0, 0};
    ++date_reads;
    return day[song] ? day[song] * 86400 + song : 0;
}

static void jump(int dir, int row)
{
    assert(browse_can_jump(&sh));
    int moved = ui_shell_selected(&sh) != row;
    assert(browse_jump(&sh, dir) == moved);
    assert(ui_shell_selected(&sh) == row);
}

static void test_names(void)
{
    assert(!browse_can_jump(&sh) && !browse_jump(&sh, 1));
    ui_shell_goto(&sh, UI_SCREEN_NOW_PLAYING, -1);
    assert(!browse_can_jump(&sh));
    ui_shell_goto(&sh, UI_SCREEN_ARTISTS, -1);
    jump(1, 1); /* Skip Random without consuming it. */
    jump(1, 4);
    jump(1, 6);
    jump(1, 6);
    jump(-1, 4);
    jump(-1, 1);
    jump(-1, 1);
    assert(!sh.random_state);
    ui_shell_goto(&sh, UI_SCREEN_ALBUM_ARTISTS, -1);
    jump(1, 1);
    jump(1, 3);
    jump(1, 5);
    ui_shell_goto(&sh, UI_SCREEN_GENRES, -1);
    jump(1, 1);
    jump(1, 3);
    jump(1, 4); /* Clamp at the end of the last group. */
    ui_shell_handle_key(&sh, UI_KEY_SELECT);
    assert(ui_shell_screen(&sh) == UI_SCREEN_GENRE_TRACKS);
    jump(1, 1);
    jump(1, 3); /* Rock has a nonzero first offset and two folded É titles. */
    ui_shell_goto(&sh, UI_SCREEN_ALBUM_TRACKS, 1);
    ui_shell_adjust(&sh, 2);
    jump(-1, 1);
    ui_shell_goto(&sh, UI_SCREEN_SONGS, -1);
    ui_shell_adjust(&sh, 9);
    jump(-1, 8);
    jump(-1, 7);
    jump(1, 8);
    assert(ui_shell_scroll(&sh) > 0);
    ui_shell_goto(&sh, UI_SCREEN_COVER_FLOW, -1);
    jump(1, 2);
    jump(-1, 0);
    ui_shell_goto(&sh, UI_SCREEN_ALBUMS, -1);
    jump(1, 1);
    jump(1, 3);
    struct rv_sort_choices prefs = {.list = {RV_FLOW_ARTIST, RV_ALBUM_ARTIST,
                                            RV_ARTIST_NAME, RV_SONG_ARTIST}};
    assert(browse_sort(prefs, NULL));
    ui_shell_goto(&sh, UI_SCREEN_COVER_FLOW, -1);
    jump(1, 5);
    jump(1, 7);
    jump(-1, 5);
    ui_shell_goto(&sh, UI_SCREEN_ALBUMS, -1);
    jump(1, 1);
    jump(1, 6);
    ui_shell_goto(&sh, UI_SCREEN_SONGS, -1);
    jump(1, 1);
    jump(1, 7);
    prefs.list[RV_SORT_SONGS] = RV_SONG_ALBUM;
    assert(browse_sort(prefs, NULL));
    ui_shell_goto(&sh, UI_SCREEN_SONGS, -1);
    jump(1, 1);
    jump(1, 4);
}

static void test_dates(void)
{
    struct rv_sort_choices prefs = {.list = {RV_ALBUM_OLDEST, RV_ALBUM_NEWEST,
                                            RV_ARTIST_NEWEST, RV_SONG_YEAR}};
    assert(browse_sort(prefs, NULL));
    ui_shell_goto(&sh, UI_SCREEN_COVER_FLOW, -1);
    jump(1, 3);
    jump(1, 4);
    jump(1, 6);
    jump(1, 7);
    jump(-1, 6);
    jump(-1, 4);
    ui_shell_goto(&sh, UI_SCREEN_ALBUMS, -1);
    jump(1, 1);
    jump(1, 3);
    jump(1, 4);
    jump(1, 7);
    for (int i = 0; i < 2; ++i) {
        ui_shell_goto(&sh, i ? UI_SCREEN_ARTISTS : UI_SCREEN_ALBUM_ARTISTS, -1);
        ui_shell_adjust(&sh, 2); /* Aria */
        ui_shell_handle_key(&sh, UI_KEY_SELECT);
        assert(ui_shell_screen(&sh) == UI_SCREEN_ALBUMS);
        jump(1, 1);
        jump(1, 4);
        jump(-1, 1);
    }
    ui_shell_goto(&sh, UI_SCREEN_SONGS, -1);
    jump(1, 1);
    jump(1, 4);
    jump(1, 5);
    jump(1, 7);
    jump(1, 8);
    prefs = (struct rv_sort_choices){.list = {RV_ALBUM_ADDED, RV_ALBUM_ADDED,
                                             RV_ARTIST_ADDED, RV_SONG_ADDED}};
    assert(!browse_sort(prefs, NULL));
    jump(-1, 7); /* Failed sort did not change navigation. */
    assert(browse_sort(prefs, added));
    int reads = date_reads;
    ui_shell_goto(&sh, UI_SCREEN_COVER_FLOW, -1);
    jump(1, 2); /* Latest song date per album, grouped by day, not second. */
    jump(1, 4);
    jump(1, 5);
    jump(1, 7);
    jump(-1, 5);
    ui_show_artist(&sh, 1);
    jump(1, 1);
    jump(1, 3);
    ui_shell_goto(&sh, UI_SCREEN_SONGS, -1);
    jump(1, 1);
    jump(1, 3);
    jump(1, 5);
    jump(-1, 3);
    assert(date_reads == reads);
}

static void test_playlists(void)
{
    char volume[] = "/tmp/renew-jump-XXXXXX";
    int cwd = open(".", O_RDONLY);
    assert(cwd >= 0 && mkdtemp(volume) && !chdir(volume));
    const char *names[] = {"A.m3u", "Apple.m3u", "B.m3u"};
    for (int i = 0; i < 3; ++i) {
        FILE *file = fopen(names[i], "wb");
        assert(file && fputs("/Music/5.mp3\n/Podcasts/Z.mp3\n/Music/8.mp3\n/Music/4.mp3\n/Music/6.mp3\n", file) >= 0);
        assert(!fclose(file));
    }
    assert(browse_track_path("/Podcasts/Z.mp3") == N + 1);
    assert(browse_track_path("/Audiobooks/A.m4b") == N);
    assert(browse_track_path("/Music/5.mp3") == 5);
    ui_shell_goto(&sh, UI_SCREEN_PLAYLISTS, -1);
    jump(1, 1);
    jump(1, 3);
    ui_shell_handle_key(&sh, UI_KEY_SELECT);
    assert(ui_browse_index(&sh).count == 4); /* Spoken items never enter Music M3Us. */
    jump(1, 1);
    jump(1, 3); /* Beat, Blue, Air, Boat: retain noncontiguous runs. */
    jump(1, 4);
    jump(-1, 3);
    jump(-1, 1);
    ui_shell_handle_key(&sh, UI_KEY_MENU);
    ui_shell_adjust(&sh, 1);
    ui_shell_handle_key(&sh, UI_KEY_SELECT); /* Lossless follows active song sort. */
    assert(ui_browse_index(&sh).count == N);
    jump(1, 1);
    jump(1, 3);
    for (int i = 0; i < 3; ++i) assert(!unlink(names[i]));
    assert(!fchdir(cwd) && !close(cwd) && !rmdir(volume));
}

static void *allocate(void *ctx, size_t bytes) { (void)ctx; return malloc(bytes); }
static void release(void *ctx, void *p) { (void)ctx; free(p); }

static uint8_t *mount_db(struct rdb *db, const struct rdb_track_input *items, unsigned count)
{
    const struct rdb_allocator alloc = {allocate, release, NULL};
    uint8_t *blob;
    size_t size;
    assert(renew_db_build(items, count, &alloc, &blob, &size) == RDB_OK);
    assert(renew_db_mount(db, blob, size) == RDB_OK);
    return blob;
}

int main(void)
{
    test_hold();
    struct rdb db, books;
    uint8_t *music = mount_db(&db, input, N), *other = mount_db(&books, spoken, 2);
    const char *artists[N], *credits[N];
    ui_album_t albums[N];
    ui_track_t tracks[N];
    for (unsigned i = 0; i < db.artist_count; ++i) artists[i] = rdb_str(&db, db.artists[i].name_off);
    for (unsigned i = 0; i < db.album_artist_count; ++i) credits[i] = rdb_str(&db, db.album_artists[i].name_off);
    for (unsigned i = 0; i < db.album_count; ++i) {
        const struct rdb_album *a = &db.albums[i];
        albums[i] = (ui_album_t){.title = rdb_str(&db, a->name_off), .album_artist = credits[a->album_artist_id],
                                 .year = a->year, .first_track = a->first_track_idx, .track_count = a->track_count};
    }
    for (unsigned i = 0; i < N; ++i) {
        const struct rdb_track *t = &db.tracks[db.album_tracks[i]];
        tracks[i] = (ui_track_t){.title = rdb_str(&db, t->title_off), .artist = artists[t->artist_id],
                                 .album_index = t->album_id};
    }
    ui_library_t lib = {.artists = artists, .artist_count = db.artist_count,
        .album_artists = credits, .album_artist_count = db.album_artist_count,
        .albums = albums, .album_count = db.album_count, .tracks = tracks, .track_count = N,
        .total_tracks = N + 2, .spoken = &books};
    assert(browse_open(NULL, &db, &lib));
    ui_shell_init(&sh, &lib);
    test_names();
    test_dates();
    test_playlists();
    browse_close();
    free(other);
    free(music);
    return 0;
}
