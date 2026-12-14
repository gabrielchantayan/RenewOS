/* SPDX-License-Identifier: GPL-3.0-only */
#include <assert.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include "rv_libc.h"
#include <string.h>
#include "payload/usb_mode.h"

static int owned = 1;
#define cfw_disk_idle() owned
#include "renewos/hal/renewos/sets.c"

const struct renew_system_context *renew_shell = &(const struct renew_system_context){0};
static int allocations, fail_write, fail_read, writes, captured, shown, reversed, missing;
static struct rv_panel panel;
static const char *const filenames[] = {"/Music/A.mp3", "/Music/B-long.flac"};
static const ui_track_t tracks[] = {{.title = "A"}, {.title = "B"}};
static const ui_library_t lib = {.track_count = 2, .tracks = tracks};
static const ui_shell_t shell = {.lib = &lib};

const char *ui_tr(const char *key) { return key; }
const ui_shell_t *music_shell(void) { return &shell; }
const char *music_path(unsigned id) { assert(id < 2); return filenames[id ^ reversed]; }
void music_show_player(void) { ++shown; }
int browse_track_path(const char *path)
{
    for (unsigned i = 0; i < 2; ++i)
        if (!strcmp(path, music_path(i)) && !(missing && i == 0)) return i;
    return -1;
}

int player_queue_capture(const uint16_t **rows, unsigned *count, unsigned *current)
{
    static const uint16_t active[] = {0, 1, 0};
    if (!captured++) return -1;
    *rows = active;
    *count = 3;
    *current = 2;
    return 0;
}

int player_start(const uint16_t *rows, unsigned first, unsigned count, unsigned selected)
{
    assert(!first && count == 2 && selected == 0 && rows[0] == 0 && rows[1] == 1);
    return 1;
}

int player_restore(const uint16_t *rows, unsigned count, unsigned selected)
{
    assert(reversed && !missing && count == 3 && selected == 2);
    assert(rows[0] == 1 && rows[1] == 0 && rows[2] == 1);
    return 1;
}

void *rv_alloc(rv_extension_handle self, uint32_t n) { (void)self; ++allocations; return calloc(1, n); }
void rv_free(rv_extension_handle self, void *p) { (void)self; --allocations; free(p); }
uint32_t rv_format(char *out, uint32_t cap, const char *fmt, ...)
{
    va_list ap;
    va_start(ap, fmt);
    int n = vsnprintf(out, cap, fmt, ap);
    va_end(ap);
    return n;
}

int rv_folder_list(rv_extension_handle self, const char *path,
                   void (*each)(const char *, int, void *), void *arg)
{
    (void)self;
    assert(!*path && owned);
    for (unsigned i = 0; i < 2; ++i) {
        FILE *f = fopen(slots[i], "rb");
        if (f) { each(slots[i], 0, arg); fclose(f); }
    }
    return RV_OK;
}

int rv_file_open(rv_extension_handle self, const char *name, enum rv_file_mode mode, struct rv_file **out)
{
    (void)self;
    assert(owned && !strchr(name, '/') && !strncmp(name, "playlist", 8));
    *out = (struct rv_file *)fopen(name, mode == RV_FILE_READ ? "rb" : "wbx");
    return *out ? RV_OK : RV_NOT_FOUND;
}
void rv_file_close(rv_extension_handle self, struct rv_file *file) { (void)self; fclose((FILE *)file); }
int rv_file_read(rv_extension_handle self, struct rv_file *file, void *out, uint32_t n, uint32_t *got)
{
    (void)self;
    if (fail_read) return RV_NOT_FOUND;
    *got = fread(out, 1, n > 13 ? 13 : n, (FILE *)file);
    return ferror((FILE *)file) ? RV_NOT_FOUND : RV_OK;
}
int rv_file_write(rv_extension_handle self, struct rv_file *file, const void *data, uint32_t n)
{
    (void)self;
    unsigned size = ++writes == fail_write ? n / 2 : n;
    return fwrite(data, 1, size, (FILE *)file) == n ? RV_OK : RV_NOT_FOUND;
}
int rv_file_delete(rv_extension_handle self, const char *name)
{
    (void)self;
    assert(owned && !strchr(name, '/') && !strncmp(name, "playlist", 8));
    return remove(name) ? RV_NOT_FOUND : RV_OK;
}

static int event(int what, int row)
{
    if (what == RV_PANEL_OPEN) {
        assert(!allocations);
        panel = (struct rv_panel){.meter = -1};
    }
    if (what == RV_PANEL_SELECT || what == RV_PANEL_PLAY) {
        assert(row >= 0 && row < panel.count);
        panel.selected = row;
    }
    int result = panel_sets(&panel, what, row);
    if (result == RV_PANEL_CLOSE) assert(!allocations);
    return result;
}

static void choose(int row) { assert(event(RV_PANEL_SELECT, row) == RV_PANEL_OK); }
static void open_panel(int source_id) { assert(event(RV_PANEL_OPEN, source_id) == RV_PANEL_OK); }
static void label(int row, const char *expected)
{
    struct rv_panel draw_panel = panel;
    owned = 0;
    assert(panel_sets(&draw_panel, RV_PANEL_ROW, row) == RV_PANEL_OK);
    assert(!strcmp(draw_panel.label, expected));
    owned = 1;
}

int main(void)
{
    open_panel(-1);
    label(1, "Seed");
    choose(1);
    assert(event(RV_PANEL_SELECT, PLAY) == RV_PANEL_CLOSE && shown == 1);

    open_panel(-2);
    assert(!captured && event(RV_PANEL_SELECT, SAVE) == RV_PANEL_UNAVAILABLE && !writes);
    assert(event(RV_PANEL_SELECT, SAVE) == RV_PANEL_CLOSE && captured == 2);
    reversed = missing = 1;
    open_panel(-1);
    choose(2);
    label(PLAY, "Restore Queue");
    label(FIRST_SONG + 1, "Missing Song");
    assert(event(RV_PANEL_SELECT, PLAY) == RV_PANEL_UNAVAILABLE && shown == 1);
    event(RV_PANEL_DISPOSE, 0);
    missing = 0;
    open_panel(-1);
    assert(event(RV_PANEL_PLAY, 2) == RV_PANEL_CLOSE && shown == 2);

    open_panel(-1);
    choose(2);
    choose(FIRST_SONG + 2);
    choose(1); /* move the selected duplicate to the front */
    choose(0);
    choose(FIRST_SONG + 1);
    choose(2); /* remove the other occurrence */
    choose(RENAME);
    choose(CLEAR);
    choose(TYPE);
    event(RV_PANEL_WHEEL, 25);
    choose(TYPE);
    choose(SAVE);
    event(RV_PANEL_DISPOSE, 0);
    open_panel(1);
    assert(event(RV_PANEL_SELECT, 2) == RV_PANEL_CLOSE);

    open_panel(-1);
    choose(0);
    choose(SAVE);
    choose(ADD);
    choose(0);
    choose(POSITION);
    choose(0);
    label(2, "Seed");
    label(3, "Z");
    choose(1);
    choose(DELETE_ROW);
    choose(1);
    assert(panel.count == 3);
    event(RV_PANEL_DISPOSE, 0);

    for (int i = 1; i <= 2; ++i) {
        open_panel(0);
        fail_write = writes + i;
        choose(2);
        label(0, "Could not save playlist");
        assert(event(RV_PANEL_BACK, 0) == RV_PANEL_CLOSE);
    }
    fail_read = 1;
    assert(event(RV_PANEL_OPEN, -1) == RV_PANEL_UNAVAILABLE);
    fail_read = 0;
    open_panel(-1);
    label(2, "Z");
    choose(2);
    assert(panel.count == FIRST_SONG + 3);
    event(RV_PANEL_DISPOSE, 0);
    assert(!allocations);
    return 0;
}
