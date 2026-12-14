/* SPDX-License-Identifier: GPL-3.0-only */
#include "spoken.h"
#include "music_tools.h"
#include "player.h"
#include "progress.h"
#include "osos-2.0.5.h"
#include "ui_locale.h"
#include <assert.h>
#include <stdlib.h>
#include <string.h>

/* Raw, album and playback order are different. A book and a show even
 * share a credit and title, while episodes have different guest credits. */
#define BOOK RDB_TRACK_FLAG_AUDIOBOOK
#define SHOW RDB_TRACK_FLAG_PODCAST
static const struct rdb_track_input tracks[] = {
    {.flags = BOOK, .artist = "Ada", .album = "Volume", .path = "/Audiobooks/Ada/Volume/Part 10.mp3",
     .duration_ms = 240000},
    {.flags = SHOW, .artist = "Ada", .album = "Volume", .path = "/Podcasts/Volume/Part 2.m4a"},
    {.flags = BOOK, .artist = "Bo", .album = "Volume", .path = "/Audiobooks/Bo/Volume.m4b",
     .duration_ms = 80000},
    {.flags = BOOK, .artist = "Ada", .album = "Volume", .path = "/Audiobooks/Ada/Volume/part 02.mp3",
     .duration_ms = 60000},
    {.flags = SHOW, .artist = "Bo", .album = "Volume", .path = "/Podcasts/Volume/1.mp3",
     .title = "Latest", .published = 20260302},
    {.flags = BOOK, .artist = "Ada", .album = "Other", .path = "/Audiobooks/Ada/Other/1.mp3",
     .track_number = 2},
    {.flags = SHOW, .artist = "Ada", .album = "Volume", .path = "/Podcasts/Volume/Part 10.m4a"},
    {.flags = BOOK, .artist = "Ada", .album = "Other", .path = "/Audiobooks/Ada/Other/2.mp3",
     .track_number = 1, .duration_ms = 60000},
    {.flags = SHOW, .artist = "Ada", .album = "Volume", .path = "/Podcasts/Volume/9.mp3",
     .title = "Earlier", .published = 20260228},
    {.flags = SHOW, .artist = "Ada", .album = "Another", .path = "/Podcasts/Another/full.mp3"},
    {.flags = BOOK, .artist = "Ada", .album = "Zen", .path = "/Audiobooks/Ada/Zen.mp3",
     .duration_ms = 72000000},
};
enum { COUNT = sizeof tracks / sizeof *tracks, MUSIC = 17 };
static struct rdb db;
static int mounted, blocks, reject, shown, fail_alloc;
static ui_shell_t shell = {.settings.books.completion = 1};
static struct rv_panel panel;
static struct spoken_progress progress[COUNT];
static unsigned queue[COUNT], queued, current;
static uint32_t seek;
const struct renew_system_context *renew_shell = &(const struct renew_system_context){0};

static void *allocate(void *ctx, size_t bytes) { (void)ctx; return malloc(bytes); }
static void release(void *ctx, void *p) { (void)ctx; free(p); }
void *rv_alloc(renew_owner self, uint32_t bytes)
{
    (void)self;
    if (fail_alloc) return NULL;
    ++blocks;
    return malloc(bytes);
}
void rv_free(renew_owner self, void *p)
{
    (void)self;
    assert(p && blocks);
    --blocks;
    free(p);
}
const char *ui_tr(const char *key) { return key; }
const struct rdb *spoken_db(void) { return mounted ? &db : NULL; }
unsigned music_count(void) { return MUSIC; }
static unsigned raw(unsigned id)
{
    assert(id >= MUSIC && id < MUSIC + COUNT);
    return db.album_tracks[id - MUSIC];
}
const struct rdb_track *music_track(unsigned id) { return db.tracks + raw(id); }
const char *music_path(unsigned id) { return rdb_str(&db, music_track(id)->path_off); }
struct spoken_progress progress_get(unsigned id) { return progress[raw(id)]; }
void progress_start(unsigned id, uint32_t ms)
{
    assert(!reject && raw(id) == queue[current]);
    seek = ms;
}
int player_start_spoken(const uint16_t *ids, unsigned count, unsigned selected)
{
    assert(count <= COUNT && selected < count);
    if (reject) return 0;
    queued = count;
    current = selected;
    for (unsigned i = 0; i < count; ++i) queue[i] = raw(ids[i]);
    return 1;
}
void music_show_player(void) { ++shown; }

/* An unopened, not-current M4B, with a Nero v0 table. */
static const uint8_t book[] = {
    0,0,0,53, 'm','o','o','v', 0,0,0,45, 'u','d','t','a', 0,0,0,37, 'c','h','p','l',
    0,0,0,0, 2, 0,0,0,0,0,0,0,0, 3,'O','n','e', 0,0,0,0,0,0x98,0x96,0x80, 3,'T','w','o'
};
static unsigned cursor;
int File_OpenLegacyPath(void *path, uint32_t fork, int mode, void **file)
{
    assert(mode == 1 && fork == 0x64617461 && !strcmp((char *)path + 2, tracks[2].path));
    *file = &cursor;
    cursor = 0;
    return 0;
}
int File_GetLegacyHandleSize(void *file, uint32_t *size)
{
    assert(file == &cursor);
    *size = sizeof book;
    return 0;
}
int File_ReadLegacyHandle(void *file, void *out, uint32_t n, uint32_t flags, uint32_t *got)
{
    assert(file == &cursor && !flags && n <= sizeof book - cursor);
    memcpy(out, book + cursor, n);
    *got = n;
    cursor += n;
    return 0;
}
int File_SeekLegacyHandle64(void *file, int64_t pos, int origin)
{
    assert(file == &cursor && !origin && pos >= 0 && pos <= (int64_t)sizeof book);
    cursor = pos;
    return 0;
}
int File_CloseLegacyHandle(void *file) { assert(file == &cursor); return 0; }
/* No calls to the running player's seek or sleep timer during pre-play browsing. */
const ui_shell_t *music_shell(void) { return &shell; }
uint32_t player_elapsed_ms(void) { abort(); }
int player_seek_to(unsigned id, uint32_t ms) { (void)id; (void)ms; abort(); }
uint32_t SleepTimerChoices[12];
void *UI_FindServiceById(uint32_t id) { (void)id; abort(); }
void AlarmsService_SelectSleepTimer(void *s, uint32_t i) { (void)s; (void)i; abort(); }

static void expect(rv_panel_fn fn, int index, const char *title, const char *value)
{
    struct rv_panel row = panel;
    assert(index < panel.count && fn(&row, RV_PANEL_ROW, index) == RV_PANEL_OK);
    assert(!strcmp(row.label, title));
    if (value) assert(row.value && !strcmp(row.value, value));
    else assert(!row.value);
}

static void books(void)
{
    progress[0] = (struct spoken_progress){3, 90, 0};
    progress[3] = (struct spoken_progress){2, 0, 1};
    assert(panel_books(&panel, RV_PANEL_OPEN, 0) == RV_PANEL_OK && panel.count == 2);
    expect(panel_books, 0, "Ada", NULL);
    expect(panel_books, 1, "Bo", NULL);
    assert(spoken_jump_delta(&panel, 1) == 1 && !spoken_jump_delta(&panel, -1));
    assert(panel_books(&panel, RV_PANEL_SELECT, 0) == RV_PANEL_OK && panel.count == 3);
    expect(panel_books, 0, "Other", "0%");
    expect(panel_books, 1, "Volume", "50%");
    expect(panel_books, 2, "Zen", "0%");
    assert(panel_books(&panel, RV_PANEL_SELECT, 1) == RV_PANEL_OK && panel.count == 2);
    expect(panel_books, 0, "part 02.mp3", "Played");
    expect(panel_books, 1, "Part 10.mp3", "1:30");
    assert(panel.selected == 1);
    assert(panel_books(&panel, RV_PANEL_BACK, 0) == RV_PANEL_OK && panel.selected == 1);
    reject = 1;
    assert(panel_books(&panel, RV_PANEL_PLAY, 1) == RV_PANEL_UNAVAILABLE && !shown);
    expect(panel_books, 1, "Volume", "50%");
    reject = 0;
    assert(panel_books(&panel, RV_PANEL_PLAY, 1) == RV_PANEL_CLOSE && shown == 1 && !blocks);
    assert(queued == 2 && queue[0] == 3 && queue[1] == 0 && current == 1 && seek == UINT32_MAX);
    assert(panel_books(&panel, RV_PANEL_OPEN, 0) == RV_PANEL_OK);
    assert(panel_books(&panel, RV_PANEL_SELECT, 0) == RV_PANEL_OK);
    assert(panel_books(&panel, RV_PANEL_SELECT, 0) == RV_PANEL_OK);
    assert(panel_books(&panel, RV_PANEL_SELECT, 1) == RV_PANEL_CLOSE && !blocks);
    assert(queued == 2 && queue[0] == 7 && queue[1] == 5 && current == 1);
    shell.settings.books.completion = 0;
    assert(panel_books(&panel, RV_PANEL_OPEN, 0) == RV_PANEL_OK);
    assert(panel_books(&panel, RV_PANEL_SELECT, 0) == RV_PANEL_OK);
    expect(panel_books, 1, "Volume", NULL);
    assert(panel_books(&panel, RV_PANEL_DISPOSE, 0) == RV_PANEL_OK && !blocks);
    shell.settings.books.completion = 1;
}

static void embedded(void)
{
    progress[2] = (struct spoken_progress){4, 20, 0};
    assert(panel_books(&panel, RV_PANEL_OPEN, 0) == RV_PANEL_OK);
    assert(panel_books(&panel, RV_PANEL_SELECT, 1) == RV_PANEL_OK && panel.count == 1);
    assert(panel_books(&panel, RV_PANEL_SELECT, 0) == RV_PANEL_OK && panel.count == 3);
    expect(panel_books, 0, "Continue", "0:20");
    expect(panel_books, 1, "One", "0:00");
    expect(panel_books, 2, "Two", "0:01");
    assert(spoken_jump_delta(&panel, 1) == 1);
    assert(panel_books(&panel, RV_PANEL_BACK, 0) == RV_PANEL_OK && panel.count == 1);
    assert(panel_books(&panel, RV_PANEL_BACK, 0) == RV_PANEL_OK && panel.selected == 1);
    assert(panel_books(&panel, RV_PANEL_SELECT, 1) == RV_PANEL_OK);
    assert(panel_books(&panel, RV_PANEL_SELECT, 0) == RV_PANEL_OK);
    assert(panel_books(&panel, RV_PANEL_SELECT, 2) == RV_PANEL_CLOSE && !blocks);
    assert(queued == 1 && queue[0] == 2 && seek == 1000);
}

static void all_books(void)
{
    shell.settings.books.flat = 1;
    progress[0] = (struct spoken_progress){3, 90, 0};
    progress[3] = (struct spoken_progress){2, 0, 1};
    progress[2] = (struct spoken_progress){4, 20, 0};
    progress[7] = (struct spoken_progress){5, 0, 1};
    progress[10] = (struct spoken_progress){6, 54000, 0};
    assert(panel_books(&panel, RV_PANEL_OPEN, 0) == RV_PANEL_OK && panel.count == 4);
    expect(panel_books, 0, "Other", "In Progress");
    expect(panel_books, 1, "Volume (Ada)", "50%");
    expect(panel_books, 2, "Volume (Bo)", "25%");
    expect(panel_books, 3, "Zen", "75%");
    panel.selected = 1;
    assert(spoken_jump_delta(&panel, 1) == 2);
    panel.selected = 3;
    assert(spoken_jump_delta(&panel, -1) == -2);
    assert(panel_books(&panel, RV_PANEL_SELECT, 2) == RV_PANEL_OK && panel.count == 3);
    expect(panel_books, 2, "Two", "0:01");
    assert(panel_books(&panel, RV_PANEL_BACK, 0) == RV_PANEL_OK && panel.selected == 2);
    assert(panel_books(&panel, RV_PANEL_SELECT, 1) == RV_PANEL_OK && panel.selected == 1);
    expect(panel_books, 1, "Part 10.mp3", "1:30");
    assert(panel_books(&panel, RV_PANEL_BACK, 0) == RV_PANEL_OK && panel.selected == 1);
    progress[5] = (struct spoken_progress){7, 0, 1};
    expect(panel_books, 0, "Other", "100%");
    assert(panel_books(&panel, RV_PANEL_BACK, 0) == RV_PANEL_CLOSE && !blocks);

    shell.settings.books.completion = 0;
    assert(panel_books(&panel, RV_PANEL_OPEN, 0) == RV_PANEL_OK);
    expect(panel_books, 1, "Volume (Ada)", NULL);
    expect(panel_books, 2, "Volume (Bo)", NULL);
    assert(panel_books(&panel, RV_PANEL_PLAY, 1) == RV_PANEL_CLOSE && !blocks);
    assert(queued == 2 && queue[0] == 3 && queue[1] == 0 && current == 1 && seek == UINT32_MAX);
    shell.settings.books.completion = 1;
}

static unsigned global_id(unsigned track)
{
    for (unsigned i = MUSIC; i < MUSIC + COUNT; ++i)
        if (raw(i) == track) return i;
    abort();
}

static void lookup_book(void)
{
    unsigned count, selected, id = global_id(0);
    assert(!book_files(MUSIC - 1, &count, &selected));
    assert(!book_files(MUSIC + COUNT, &count, &selected));
    assert(!book_files(global_id(1), &count, &selected));
    fail_alloc = 1;
    assert(!book_files(id, &count, &selected));
    fail_alloc = 0;
    uint16_t *ids = book_files(id, &count, &selected);
    assert(ids && count == 2 && selected == 1 && ids[1] == id && raw(ids[0]) == 3);
    rv_free(renew_shell->owner, ids);
}

static void podcasts(void)
{
    progress[4] = (struct spoken_progress){1, 0, 1};
    progress[8] = (struct spoken_progress){3, 74, 0};
    assert(panel_podcasts(&panel, RV_PANEL_OPEN, 0) == RV_PANEL_OK && panel.count == 2);
    expect(panel_podcasts, 1, "Volume", NULL);
    assert(panel_podcasts(&panel, RV_PANEL_SELECT, 1) == RV_PANEL_OK && panel.count == 4);
    lookup_book(); /* Now Playing must not disturb an open show or inherit its reverse sort. */
    expect(panel_podcasts, 0, "Latest", "2026-03-02  Played");
    expect(panel_podcasts, 1, "Earlier", "2026-02-28  1:14");
    expect(panel_podcasts, 2, "Part 10.m4a", "Unplayed");
    expect(panel_podcasts, 3, "Part 2.m4a", "Unplayed");
    assert(spoken_jump_delta(&panel, 1) == 1 && spoken_jump_delta(&panel, -1) == -1);
    assert(panel_podcasts(&panel, RV_PANEL_BACK, 0) == RV_PANEL_OK && panel.selected == 1);
    assert(panel_podcasts(&panel, RV_PANEL_PLAY, 1) == RV_PANEL_CLOSE && !blocks);
    assert(queued == 4 && current == 1 && queue[0] == 4 && queue[1] == 8 && seek == UINT32_MAX);
    assert(panel_podcasts(&panel, RV_PANEL_OPEN, 0) == RV_PANEL_OK);
    assert(panel_podcasts(&panel, RV_PANEL_SELECT, 1) == RV_PANEL_OK);
    assert(panel_podcasts(&panel, RV_PANEL_SELECT, 3) == RV_PANEL_CLOSE && !blocks);
    assert(queued == 4 && current == 3 && queue[2] == 6 && queue[3] == 1);
    assert(spoken_play_from(global_id(6)) && !blocks && queued == 4 && current == 2 && queue[2] == 6);
    assert(spoken_play_from(global_id(3)) && !blocks && queued == 2 && current == 0);
    assert(queue[0] == 3 && queue[1] == 0);
}

int main(void)
{
    assert(panel_books(&panel, RV_PANEL_OPEN, 0) == RV_PANEL_OK && panel.flags & RV_PANEL_TEXT);
    expect(panel_books, 0, "No Audiobooks", NULL);
    expect(panel_books, 1, "/Audiobooks/Author/Book/", NULL);
    expect(panel_books, 2, "Rockbox scan paths or database.ignore can exclude this folder.", NULL);
    assert(panel_books(&panel, RV_PANEL_BACK, 0) == RV_PANEL_CLOSE);
    uint8_t *blob;
    size_t size;
    const struct rdb_allocator alloc = {allocate, release, NULL};
    assert(renew_db_build(tracks, COUNT, &alloc, &blob, &size) == RDB_OK);
    assert(renew_db_mount(&db, blob, size) == RDB_OK);
    mounted = 1;
    books();
    embedded();
    all_books();
    podcasts();
    assert(panel_books(&panel, RV_PANEL_OPEN, 0) == RV_PANEL_OK);
    assert(panel_books(&panel, RV_PANEL_DISPOSE, 0) == RV_PANEL_OK && !blocks);
    free(blob);
    return 0;
}
