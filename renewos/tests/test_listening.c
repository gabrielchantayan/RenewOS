/* SPDX-License-Identifier: GPL-3.0-only */
/* Real RDB, browse index and listening panel, with the device file API backed
 * by a private temporary directory and a controllable playback clock. */
#ifdef __APPLE__
#define _DARWIN_C_SOURCE
#else
#define _POSIX_C_SOURCE 200809L
#endif
#include "rv_libc.h"
#include <assert.h>
#include <fcntl.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include "../../payload/usb_mode.h"

static int mounted = 1;
#define cfw_disk_idle() mounted
#include "listening.c"

rv_extension_handle g_self;
static ui_shell_t shell;
static ui_library_t library;
static struct rdb catalog, spoken;
static uint8_t *blob, *spoken_blob;
static unsigned allocations, writes, now, selected_id, sought_ms, seeks, history_opens;
static int short_write, history_setting, saved_setting, ready, showing_player;

const ui_shell_t *music_shell(void) { return &shell; }
unsigned music_count(void) { return library.track_count; }
unsigned media_count(void) { return library.total_tracks; }
const char *music_path(unsigned id)
{
    assert(id < media_count());
    const struct rdb *db = &catalog;
    if (id >= music_count()) {
        id -= music_count();
        db = &spoken;
    }
    return rdb_str(db, db->tracks[db->album_tracks[id]].path_off);
}
void music_show_player(void) { showing_player = 1; }
uint32_t Clock_GetMicroseconds(void) { return now; }
const char *ui_tr(const char *s) { return s; }
uint32_t rv_format_number(char *out, uint32_t size, uint32_t value)
{
    return snprintf(out, size, "%u", (unsigned)value);
}
uint32_t rv_format_duration(char *out, uint32_t size, uint32_t seconds)
{
    return snprintf(out, size, "%u:%02u", (unsigned)seconds / 60, (unsigned)seconds % 60);
}

void *rv_alloc(rv_extension_handle self, uint32_t bytes)
{
    (void)self;
    ++allocations;
    return calloc(1, bytes);
}
void rv_free(rv_extension_handle self, void *ptr)
{
    (void)self;
    assert(ptr && allocations);
    --allocations;
    free(ptr);
}
int rv_file_open(rv_extension_handle self, const char *name, enum rv_file_mode mode,
                 struct rv_file **out)
{
    (void)self;
    assert(mounted);
    if (!strcmp(name, "history.bin")) ++history_opens;
    else assert(!strcmp(name, "marks.bin") || !strcmp(name, "progress.bin"));
    FILE *fp = fopen(name, mode == RV_FILE_WRITE ? "r+b" : "rb");
    if (!fp && mode == RV_FILE_WRITE) fp = fopen(name, "w+b");
    *out = (struct rv_file *)fp;
    return fp ? RV_OK : RV_NOT_FOUND;
}
int rv_file_write(rv_extension_handle self, struct rv_file *f, const void *ptr, uint32_t n)
{
    (void)self;
    ++writes;
    return fwrite(ptr, 1, short_write ? n / 2 : n, (FILE *)f) == n ? RV_OK : RV_NOT_FOUND;
}
int rv_file_read(rv_extension_handle self, struct rv_file *f, void *ptr, uint32_t n, uint32_t *got)
{
    (void)self;
    *got = fread(ptr, 1, n, (FILE *)f);
    return ferror((FILE *)f) ? RV_NOT_FOUND : RV_OK;
}
int rv_file_seek(rv_extension_handle self, struct rv_file *f, uint32_t offset)
{
    (void)self;
    return fseek((FILE *)f, offset, SEEK_SET);
}
void rv_file_close(rv_extension_handle self, struct rv_file *f)
{
    (void)self;
    assert(!fclose((FILE *)f));
}
int rv_file_delete(rv_extension_handle self, const char *name)
{
    (void)self;
    assert(mounted);
    return unlink(name);
}
int32_t rv_setting_get_int(rv_extension_handle self, uint16_t key)
{
    (void)self;
    assert(key == KEY_HISTORY);
    return history_setting;
}
int rv_setting_set_int(rv_extension_handle self, uint16_t key, int32_t value)
{
    (void)self;
    assert(key == KEY_HISTORY);
    history_setting = value;
    return RV_OK;
}
void rv_setting_flush(void) { saved_setting = history_setting; }
int player_start(const uint16_t *order, unsigned first, unsigned n, unsigned pos)
{
    assert(pos < n);
    selected_id = order ? order[first + pos] : first + pos;
    return 1;
}
int spoken_play_from(unsigned id)
{
    assert(id >= music_count() && id < media_count());
    selected_id = id;
    return 1;
}
uint32_t player_seek_serial(void) { return seeks; }
int player_seek_to(unsigned id, uint32_t ms)
{
    assert((int)id == shell.playback.track_index);
    if (ready) {
        sought_ms = ms;
        ++seeks;
    }
    return ready;
}

static void *host_alloc(void *ctx, size_t n) { (void)ctx; return malloc(n); }
static void host_free(void *ctx, void *p) { (void)ctx; free(p); }

/* Two albums. Inserting a replacement file keeps every tag identical; renaming
 * the album changes every UI index without changing any file's path. */
static void start(int reordered, int replacement, unsigned size)
{
    static const struct rdb_track_input voices[] = {
        {.path = "/Audiobooks/Book/1.m4b", .album = "Book", .title = "Part 1",
         .track_number = 1, .duration_ms = 120000, .flags = RDB_TRACK_FLAG_AUDIOBOOK},
        {.path = "/Audiobooks/Book/2.mp3", .album = "Book", .title = "Part 2",
         .track_number = 2, .duration_ms = 120000, .flags = RDB_TRACK_FLAG_AUDIOBOOK},
        {.path = "/iPod_Control/Music/F00/EPIS.m4a", .album = "Show", .title = "Episode",
         .duration_ms = 120000, .flags = RDB_TRACK_FLAG_PODCAST},
    };
    enum { MAX_SONGS = 100, VOICES = sizeof(voices) / sizeof(*voices) };
    static ui_track_t tracks[MAX_SONGS + VOICES];
    static ui_album_t albums[2 + VOICES];
    char paths[MAX_SONGS][32];
    struct rdb_track_input input[MAX_SONGS];
    assert(size <= MAX_SONGS);
    for (unsigned i = 0; i < size; ++i) {
        snprintf(paths[i], sizeof(paths[i]), "/Music/%u.mp3", !i && replacement ? 999 : i);
        input[i] = (struct rdb_track_input){
            .path = paths[i], .artist = "Reader", .title = "Chapter", .duration_ms = 120000,
            .album = i < 2 ? (reordered ? "Zulu" : "Alpha") : "Beta", .track_number = i + 1
        };
    }
    struct rdb_allocator a = {host_alloc, host_free, NULL};
    size_t bytes;
    assert(renew_db_build(input, size, &a, &blob, &bytes) == RDB_OK);
    assert(renew_db_mount(&catalog, blob, bytes) == RDB_OK);
    assert(renew_db_build(voices, VOICES, &a, &spoken_blob, &bytes) == RDB_OK);
    assert(renew_db_mount(&spoken, spoken_blob, bytes) == RDB_OK);
    library = (ui_library_t){.tracks = tracks, .albums = albums, .track_count = size,
                             .album_count = catalog.album_count, .artist_count = catalog.artist_count,
                             .album_artist_count = catalog.album_artist_count, .spoken = &spoken,
                             .total_tracks = size + spoken.track_count,
                             .total_albums = catalog.album_count + spoken.album_count};
    for (unsigned i = 0; i < library.total_albums; ++i) {
        int voice = i >= catalog.album_count;
        const struct rdb *db = voice ? &spoken : &catalog;
        const struct rdb_album *album = &db->albums[voice ? i - catalog.album_count : i];
        albums[i] = (ui_album_t){.title = rdb_str(db, album->name_off),
                                 .first_track = album->first_track_idx + (voice ? size : 0),
                                 .track_count = album->track_count};
    }
    for (unsigned i = 0; i < media_count(); ++i) {
        const struct rdb *db = i < size ? &catalog : &spoken;
        const struct rdb_track *t = &db->tracks[db->album_tracks[i < size ? i : i - size]];
        tracks[i] = (ui_track_t){.album_index = t->album_id + (i < size ? 0 : catalog.album_count),
                                 .title = rdb_str(db, t->title_off),
                                 .duration_sec = t->duration_ms / 1000};
    }
    assert(browse_open(g_self, &catalog, &library));
    shell = (ui_shell_t){.lib = &library, .playback.track_index = -1};
    history_setting = saved_setting;
    listening_open();
}

static void stop(void)
{
    listening_close();
    browse_close();
    free(spoken_blob);
    free(blob);
    assert(!allocations);
}

static struct rv_panel panel;
static void open_panel(void) { assert(panel_listening(&panel, RV_PANEL_OPEN, -1) == RV_PANEL_OK); }
static void choose(int i)
{
    assert(i >= 0 && i < panel.count);
    assert(panel_listening(&panel, RV_PANEL_SELECT, i) == RV_PANEL_OK);
}
static void back(void) { assert(panel_listening(&panel, RV_PANEL_BACK, 0) == RV_PANEL_OK); }
static void play_row(int i, const char *path)
{
    showing_player = 0;
    assert(panel_listening(&panel, RV_PANEL_SELECT, i) == RV_PANEL_CLOSE);
    assert(showing_player && !strcmp(music_path(selected_id), path));
}
static void tick(int id, unsigned seconds, int playing)
{
    now += 200000;
    shell.playback.track_index = id;
    shell.playback.elapsed_sec = seconds;
    shell.status.is_playing = playing;
    listening_update();
}

static void marks_across_restart(void)
{
    start(0, 0, 3);
    mounted = 0;
    assert(listening_is_favorite(0) == -1 && !listening_favorite(0));
    mounted = 1;
    assert(listening_favorite(0) && listening_bookmark(0, 119));
    short_write = 1;
    assert(!listening_favorite(0) && listening_is_favorite(0) == 1);
    assert(!listening_bookmark(1, 30));
    short_write = 0;
    stop();

    start(0, 1, 3);
    assert(listening_is_favorite(0) == 0);
    open_panel();
    choose(BOOKMARKS);
    assert(panel.flags & RV_PANEL_READONLY);
    assert(listening_bookmark(1, 0));
    stop();

    start(1, 0, 3);
    assert(listening_is_favorite(1) == 1 && listening_is_favorite(0) == 0);
    open_panel();
    choose(BOOKMARKS);
    assert(panel.count == 2);
    play_row(1, "/Music/0.mp3");
    tick(-1, 0, 0);
    tick(1, 0, 1);
    assert(!sought_ms);
    ready = 1;
    tick(1, 0, 1);
    assert(sought_ms == 119000); /* manual bookmark even at the very end */
    sought_ms = 0;
    open_panel();
    choose(BOOKMARKS);
    play_row(1, "/Music/0.mp3");
    tick(0, 1, 1);
    tick(1, 3, 1);
    assert(!sought_ms); /* changed tracks before the pending seek */
    stop();
    assert(access("history.bin", F_OK) != 0);
}

static void history_across_restart(void)
{
    start(1, 0, 3);
    open_panel();
    choose(OPTIONS);
    choose(1);
    unsigned before = writes;
    tick(1, 20, 0);
    tick(1, 20, 1);
    for (unsigned i = 0; i < 50; ++i) tick(1, 20 + i / 5, 1);
    assert(writes == before);
    tick(1, 30, 0);
    tick(1, 30, 1);
    tick(1, 50, 1);
    tick(2, 0, 1);
    tick(2, 10, 1);
    tick(1, 0, 1);
    tick(1, 119, 1);
    stop();

    start(0, 0, 3);
    open_panel();
    choose(MOST);
    assert(panel.count == 2);
    assert(panel_listening(&panel, RV_PANEL_ROW, 0) == RV_PANEL_OK);
    assert(!strcmp(panel.value, "2")); /* pause/resume did not add a play */
    back();
    choose(CONTINUE);
    assert(panel.count == 1);
    play_row(0, "/Music/1.mp3");
    tick(1, 0, 1);
    assert(sought_ms == 10000);
    open_panel();
    choose(ALBUMS);
    play_row(0, "/Music/1.mp3"); /* completed chapter rolls into the next */
    open_panel();
    play_row(RANDOM, "/Music/2.mp3");
    open_panel();
    choose(OPTIONS);
    choose(0);
    before = writes;
    tick(0, 10, 1);
    tick(0, 30, 1);
    tick(1, 3, 1);
    stop();
    assert(writes == before);

    start(0, 0, 3);
    open_panel();
    choose(OPTIONS);
    choose(2);
    choose(1);
    assert(access("history.bin", F_OK) != 0);
    back();
    choose(BOOKMARKS);
    assert(panel.count == 2);
    assert(panel_listening(&panel, RV_PANEL_HOLD, 1) == RV_PANEL_OK);
    choose(1);
    assert(panel.count == 1 && listening_is_favorite(0) == 1);
    stop();
}

static void spoken_across_restart(void)
{
    unsigned opens = history_opens;
    start(0, 0, 32); /* first spoken bookmark is on a separate sparse page */
    int book = music_count(), next = book + 1, episode = book + 2;
    assert(!saved_setting && !progress_get(episode).serial);
    assert(!listening_favorite(book) && listening_is_favorite(book) < 0);
    assert(listening_bookmark(book, 7));
    now = UINT32_MAX - 1000000u;
    unsigned before = writes;
    tick(book, 0, 1);
    tick(book, 23, 1);
    assert(writes == before && progress_get(book).seconds == 23);
    now += 60000000;
    tick(book, 64, 1);
    assert(writes == before + 1);
    tick(book, 65, 1);
    tick(next, 0, 1);
    tick(next, 41, 1);
    tick(episode, 0, 1);
    tick(episode, 54, 1);
    mounted = 0;
    tick(episode, 54, 0);
    mounted = 1;
    tick(episode, 54, 0);
    assert(progress_get(episode).serial > progress_get(next).serial);
    tick(episode, 55, 1);
    stop();
    assert(history_opens == opens && !saved_setting);

    /* Rebuild with a different music offset. Neither a queue advance nor
     * adoption on reboot passes through the spoken browser. */
    start(1, 0, 3);
    book = music_count();
    next = book + 1;
    episode = book + 2;
    assert(progress_get(episode).seconds == 55 && !progress_get(episode).played);
    assert(!progress_get(1).serial);
    unsigned sent = seeks;
    ready = 0;
    tick(book, 0, 1);
    tick(book, 1, 1);
    assert(seeks == sent);
    ready = 1;
    tick(book, 1, 1);
    assert(seeks == sent + 1 && sought_ms == 65000);
    tick(book, 1, 1);
    assert(progress_get(book).seconds == 65);
    tick(book, 65, 1);
    tick(book, 119, 1);
    tick(next, 0, 1);
    assert(seeks == sent + 2 && sought_ms == 41000);
    tick(next, 41, 1);
    tick(next, 60, 1);
    tick(episode, 0, 1);
    assert(seeks == sent + 3 && sought_ms == 55000);
    tick(episode, 55, 1);
    tick(episode, 119, 1);
    tick(-1, 0, 0);
    assert(progress_get(book).played && !progress_get(book).seconds);
    assert(progress_get(episode).played && !progress_get(episode).seconds);
    stop();

    start(0, 0, 3);
    assert(progress_get(episode).played);
    progress_start(episode, UINT32_MAX);
    tick(episode, 0, 1);
    tick(episode, 10, 1);
    assert(seeks == sent + 3 && !progress_get(episode).played);
    assert(progress_get(episode).seconds == 10);
    open_panel();
    choose(BOOKMARKS);
    play_row(0, "/Audiobooks/Book/1.m4b");
    tick(-1, 0, 0);
    tick(book, 0, 1);
    assert(seeks == sent + 4 && sought_ms == 7000);
    tick(book, 7, 1);
    tick(book, 32, 1);
    stop();
    assert(history_opens == opens && !saved_setting && access("history.bin", F_OK));
}

static void spoken_interruptions(void)
{
    start(0, 0, 3);
    int book = music_count(), next = book + 1, episode = book + 2;
    unsigned sent = seeks;
    progress_start(book, 0); /* an explicit first chapter beats automatic resume */
    tick(book, 0, 1);
    assert(seeks == sent + 1 && sought_ms == 0);
    tick(book, 0, 1);
    tick(book, 15, 1);
    progress_start(book, 72125);
    tick(book, 0, 1);
    assert(seeks == sent + 2 && sought_ms == 72125);
    tick(book, 72, 0);
    assert(progress_get(book).seconds == 72);
    assert(player_seek_to(book, 0));
    tick(book, 72, 0); /* paused seek isn't reflected until the following poll */
    tick(book, 0, 0);
    assert(!progress_get(book).seconds);
    ready = 0;
    tick(next, 0, 1);
    ready = 1;
    assert(player_seek_to(next, 37000));
    tick(next, 37, 1);
    assert(seeks == sent + 4 && progress_get(next).seconds == 37);
    tick(next, 38, 0);
    short_write = 1;
    tick(next, 39, 1);
    tick(next, 42, 1);
    stop();
    short_write = 0;

    start(0, 0, 3);
    assert(!progress_get(book).seconds && progress_get(next).seconds == 38);
    sent = seeks;
    tick(next, 52, 1); /* already-running native position wins */
    tick(next, 53, 1);
    open_panel();
    choose(OPTIONS);
    choose(1);
    tick(next, 54, 1);
    tick(0, 0, 1);
    tick(0, 17, 1);
    tick(episode, 0, 1);
    assert(seeks == sent + 1 && sought_ms == 10000);
    tick(episode, 10, 1);
    tick(episode, 19, 1);
    open_panel();
    choose(MOST);
    assert(panel.count == 1);
    play_row(0, "/Music/0.mp3");
    tick(0, 0, 1);
    tick(episode, 0, 1);
    assert(seeks == sent + 2 && sought_ms == 19000);
    tick(episode, 19, 1);
    tick(episode, 25, 1);
    open_panel();
    choose(OPTIONS);
    choose(2);
    choose(1);
    choose(0);
    tick(episode, 26, 1);
    stop();

    start(0, 0, 3);
    assert(!saved_setting && access("history.bin", F_OK));
    assert(progress_get(next).seconds == 54 && progress_get(episode).seconds == 26);
    /* The clock can clear just before a stop. A deliberate seek to zero,
     * even from the very end while paused, must instead clear the position. */
    tick(next, 61, 1);
    tick(next, 0, 1);
    tick(-1, 0, 0);
    assert(progress_get(next).seconds == 61);
    tick(book, 119, 1);
    tick(book, 119, 0);
    assert(progress_get(book).played);
    assert(player_seek_to(book, 0));
    tick(book, 119, 0);
    tick(book, 0, 0);
    stop();

    start(0, 0, 3);
    assert(!progress_get(book).played && !progress_get(book).seconds);
    stop();
    assert(!unlink("progress.bin"));
}

int main(void)
{
    int cwd = open(".", O_RDONLY);
    char tmp[] = "/tmp/renewos-listening-XXXXXX";
    assert(cwd >= 0 && mkdtemp(tmp) && !chdir(tmp));
    marks_across_restart();
    history_across_restart();
    spoken_across_restart();
    spoken_interruptions();
    /* Exercise a path record split across two read buffers. */
    start(0, 0, 100);
    for (unsigned i = 1; i < 100; ++i) assert(listening_favorite(i));
    stop();
    start(1, 0, 100);
    open_panel();
    choose(FAVORITES);
    assert(panel.count == 100);
    stop();
    assert(!unlink("marks.bin"));
    assert(!fchdir(cwd) && !close(cwd) && !rmdir(tmp));
    puts("listening: restart, interrupted writes, privacy, spoken queues and resume passed");
    return 0;
}
