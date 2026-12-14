/* SPDX-License-Identifier: GPL-3.0-only */
#include "music_tools.h"
#include "player.h"
#include "browse.h"
#include "ui_locale.h"
#include <assert.h>
#include <stdlib.h>
#include <string.h>

/* Input order, album order and title order are deliberately different. */
static const struct rdb_track_input tracks[] = {
    {.path = "/Music/東京/β.mp3", .title = "Ветер", .artist = "Вера", .album = "Весна"},
    {.path = "/Music/東京/Alpha.mp3", .title = "ве", .artist = "Nina", .album = "Zulu"},
    {.path = "/Music/東京/Disc 2/z.mp3", .title = "Вечер", .artist = "The Band", .album = "Autumn"},
    {.path = "/Music/été.mp3", .title = "Été", .artist = "Été", .album = "Été"},
    {.path = "/Music Box/other.mp3", .title = "Evening", .artist = "Joy", .album = "Mango"},
    {.path = "/iPod_Control/Music/F00/CODE.M4A", .title = "風", .artist = "風", .album = "Apple"},
    {.path = "/music/Été/X.mp3", .title = "Solo", .artist = "Duo", .album = "First"},
};
enum { COUNT = sizeof tracks / sizeof *tracks };
static struct rdb db;
static struct rv_panel panel;
static int blocks, reject, shown;
static const char *artist, *album, *queue[COUNT];
static unsigned queued, current;
const struct renew_system_context *renew_shell = &(const struct renew_system_context){0};

static void *allocate(void *ctx, size_t size) { (void)ctx; return malloc(size); }
static void release(void *ctx, void *p) { (void)ctx; free(p); }
void *rv_alloc(renew_owner self, uint32_t size)
{
    (void)self;
    ++blocks;
    return calloc(1, size);
}
void rv_free(renew_owner self, void *p) { (void)self; --blocks; free(p); }
const char *ui_tr(const char *key) { return key; }
const struct rdb *music_db(void) { return &db; }
const char *music_path(unsigned id) { return rdb_str(&db, db.tracks[db.album_tracks[id]].path_off); }
void music_show_artist(unsigned id) { artist = rdb_str(&db, db.artists[id].name_off); }
void music_show_album(unsigned id) { album = rdb_str(&db, db.albums[id].name_off); }
void music_show_player(void) { ++shown; }
int player_start(const uint16_t *ids, unsigned first, unsigned count, unsigned selected)
{
    assert(count <= COUNT && selected < count);
    if (reject) return 0;
    queued = count;
    current = selected;
    for (unsigned i = 0; i < count; ++i)
        queue[i] = music_path(ids ? ids[first + i] : first + i);
    return 1;
}

static const char *label(rv_panel_fn provider, int i)
{
    struct rv_panel row = panel;
    assert(i < panel.count && provider(&row, RV_PANEL_ROW, i) == RV_PANEL_OK);
    return row.label;
}

static void choose(const char *key)
{
    for (int n = 0; n < 64; ++n) {
        if (!rdb_strcasecmp_utf8(label(panel_search, panel.selected), key)) {
            assert(panel_search(&panel, RV_PANEL_SELECT, panel.selected) == RV_PANEL_OK);
            return;
        }
        assert(panel_search(&panel, RV_PANEL_WHEEL, 1) == RV_PANEL_OK);
    }
    assert(0 && "unreachable wheel entry");
}

static void search_test(void)
{
    assert(panel_search(&panel, RV_PANEL_OPEN, -1) == RV_PANEL_OK);
    choose("風");
    choose("Remove");
    choose("в");
    choose("е");
    choose("Songs");
    assert(panel.count == 3 && !strcmp(label(panel_search, 0), "ве"));
    assert(!strcmp(label(panel_search, 1), "Ветер"));
    assert(!strcmp(label(panel_search, 2), "Вечер"));
    assert(panel_search(&panel, RV_PANEL_BACK, 0) == RV_PANEL_OK);
    choose("Artists");
    assert(panel.count == 1 && panel_search(&panel, RV_PANEL_SELECT, 0) == RV_PANEL_CLOSE);
    assert(!strcmp(artist, "Вера"));
    assert(panel_search(&panel, RV_PANEL_OPEN, -1) == RV_PANEL_OK);
    choose("в");
    choose("Albums");
    assert(panel.count == 1 && panel_search(&panel, RV_PANEL_SELECT, 0) == RV_PANEL_CLOSE);
    assert(!strcmp(album, "Весна"));
    assert(panel_search(&panel, RV_PANEL_OPEN, -1) == RV_PANEL_OK);
    assert(panel_search(&panel, RV_PANEL_WHEEL, -2) == RV_PANEL_OK);
    choose("в");
    choose("Songs");
    assert(panel_search(&panel, RV_PANEL_SELECT, 1) == RV_PANEL_CLOSE);
    assert(shown == 1 && queued == 1 && !strcmp(queue[0], tracks[0].path));
}

static void folder_test(void)
{
    panel = (struct rv_panel){.meter = -1};
    assert(panel_folders(&panel, RV_PANEL_OPEN, -1) == RV_PANEL_OK);
    assert(panel.count == 3 && !strcmp(label(panel_folders, 0), "iPod_Control/"));
    assert(!strcmp(label(panel_folders, 1), "Music/"));
    assert(!strcmp(label(panel_folders, 2), "Music Box/"));
    assert(panel_folders(&panel, RV_PANEL_SELECT, 1) == RV_PANEL_OK);
    assert(panel.count == 3 && !strcmp(label(panel_folders, 0), "Été/"));
    assert(!strcmp(label(panel_folders, 1), "東京/"));
    assert(!strcmp(label(panel_folders, 2), "été.mp3"));
    assert(panel_folders(&panel, RV_PANEL_SELECT, 1) == RV_PANEL_OK);
    assert(panel.count == 3 && !strcmp(label(panel_folders, 0), "Disc 2/"));
    assert(!strcmp(label(panel_folders, 1), "Alpha.mp3"));
    assert(!strcmp(label(panel_folders, 2), "β.mp3"));
    assert(panel_folders(&panel, RV_PANEL_BACK, 0) == RV_PANEL_OK && panel.selected == 1);
    reject = 1;
    assert(panel_folders(&panel, RV_PANEL_PLAY, 1) == RV_PANEL_UNAVAILABLE);
    assert(shown == 1 && panel.selected == 1 && !strcmp(label(panel_folders, 1), "東京/"));
    reject = 0;
    assert(panel_folders(&panel, RV_PANEL_PLAY, 1) == RV_PANEL_CLOSE);
    assert(!blocks && shown == 2 && queued == 3 && current == 0);
    assert(!strcmp(queue[0], tracks[1].path) && !strcmp(queue[1], tracks[2].path));
    assert(!strcmp(queue[2], tracks[0].path));
    assert(panel_folders(&panel, RV_PANEL_OPEN, -1) == RV_PANEL_OK);
    assert(panel_folders(&panel, RV_PANEL_SELECT, 1) == RV_PANEL_OK);
    assert(panel_folders(&panel, RV_PANEL_SELECT, 1) == RV_PANEL_OK);
    assert(panel_folders(&panel, RV_PANEL_SELECT, 2) == RV_PANEL_CLOSE);
    assert(!blocks && shown == 3 && queued == 2 && current == 1);
    assert(!strcmp(queue[0], tracks[1].path) && !strcmp(queue[1], tracks[0].path));
    assert(panel_folders(&panel, RV_PANEL_OPEN, -1) == RV_PANEL_OK);
    assert(panel_folders(&panel, RV_PANEL_SELECT, 1) == RV_PANEL_OK);
    assert(panel_folders(&panel, RV_PANEL_DISPOSE, 0) == RV_PANEL_OK && !blocks);
}

int main(void)
{
    uint8_t *blob;
    size_t size;
    const struct rdb_allocator alloc = {allocate, release, NULL};
    assert(renew_db_build(tracks, COUNT, &alloc, &blob, &size) == RDB_OK);
    assert(renew_db_mount(&db, blob, size) == RDB_OK);
    ui_library_t lib = {.track_count = COUNT, .artist_count = db.artist_count,
                        .album_artist_count = db.album_artist_count, .album_count = db.album_count};
    assert(browse_open(NULL, &db, &lib));
    assert(browse_sort((struct rv_sort_choices){.list = {[RV_SORT_SONGS] = RV_SONG_ALBUM,
                                                        [RV_SORT_ALBUMS] = RV_ALBUM_ARTIST}}, NULL));
    search_test();
    folder_test();
    browse_close();
    free(blob);
    return 0;
}
