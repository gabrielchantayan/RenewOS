/* SPDX-License-Identifier: GPL-3.0-only */
/* Host file service adapters. Run inside the temporary volume made by
 * test_build_renew_style.py, with the production panel, font and locale. */
#include "style.h"
#include "prefs.h"
#include "rv_api.h"
#include "renew_system.h"
#include "rv_libc.h"
#include "ui_font.h"
#include "ui_figma_spec.h"
#include <assert.h>
#include <dirent.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

const struct renew_system_context *renew_shell = &(const struct renew_system_context){0};
static int mounted = 1, blocks;

int cfw_disk_idle(void) { return mounted; }

void *rv_alloc(renew_owner self, uint32_t bytes)
{
    (void)self;
    assert(bytes <= 256 * 1024);
    ++blocks;
    return calloc(1, bytes);
}

void rv_free(renew_owner self, void *block)
{
    (void)self;
    if (block) --blocks;
    free(block);
}

uint32_t rv_format(char *out, uint32_t size, const char *fmt, ...)
{
    va_list ap;
    va_start(ap, fmt);
    int n = vsnprintf(out, size, fmt, ap);
    va_end(ap);
    return n;
}

int rv_folder_list(renew_owner self, const char *name,
                   void (*each)(const char *, int, void *), void *arg)
{
    (void)self;
    assert(mounted);
    DIR *dir = opendir(name);
    if (!dir) return RV_NOT_FOUND;
    struct dirent *entry;
    while ((entry = readdir(dir))) {
        struct stat st;
        assert(!fstatat(dirfd(dir), entry->d_name, &st, 0));
        each(entry->d_name, S_ISDIR(st.st_mode), arg);
    }
    closedir(dir);
    return RV_OK;
}

int rv_file_open(renew_owner self, const char *name, enum rv_file_mode mode,
                 struct rv_file **file)
{
    (void)self;
    assert(mounted && mode == RV_FILE_READ && !strncmp(name, "Styles/", 7));
    assert(!strchr(name + 7, '/') && !strchr(name + 7, '\\'));
    *file = (struct rv_file *)fopen(name, "rb");
    return *file ? RV_OK : RV_NOT_FOUND;
}

int rv_file_read(renew_owner self, struct rv_file *f, void *data,
                 uint32_t bytes, uint32_t *got)
{
    (void)self;
    assert(mounted);
    *got = fread(data, 1, bytes, (FILE *)f);
    return ferror((FILE *)f) ? RV_NOT_FOUND : RV_OK;
}

void rv_file_close(renew_owner self, struct rv_file *file)
{
    (void)self;
    fclose((FILE *)file);
}

uint32_t rv_setting_read(renew_owner self, uint16_t key, void *out, uint32_t size)
{
    (void)self;
    assert(mounted && key == KEY_STYLE);
    FILE *f = fopen("prefs", "rb");
    if (!f) return 0;
    size_t got = fread(out, 1, size, f);
    fclose(f);
    return got;
}

int rv_setting_write(renew_owner self, uint16_t key, uint8_t type,
                     const void *data, uint32_t size)
{
    (void)self;
    assert(mounted && key == KEY_STYLE && type == RV_SETTING_TYPE_BLOB && size <= 255);
    FILE *f = fopen("prefs", "wb");
    if (!f) return RV_NOT_FOUND;
    assert(fwrite(data, 1, size, f) == size);
    fclose(f);
    return RV_OK;
}

static struct rv_panel panel;

static void select_row(int row)
{
    assert(row >= 0 && row < panel.count);
    assert(panel_style(&panel, RV_PANEL_SELECT, row) == RV_PANEL_OK);
}

static int find_row(const char *name)
{
    mounted = 0; /* A repaint must not consult the filesystem. */
    for (int i = 0; i < panel.count; ++i) {
        struct rv_panel row = panel;
        assert(panel_style(&row, RV_PANEL_ROW, i) == RV_PANEL_OK);
        if (!strcmp(row.label, name)) {
            mounted = 1;
            return i;
        }
    }
    mounted = 1;
    return -1;
}

static void reject(const char *name)
{
    int row = find_row(name);
    assert(row >= 0 && panel_style(&panel, RV_PANEL_SELECT, row) == RV_PANEL_UNAVAILABLE);
}

static void check_sky(void)
{
    uint16_t bg, accent;
    mounted = 0;
    assert(style_palette(0, &bg, &accent));
    assert(bg == UI_RGB565(8, 24, 48) && accent == UI_RGB565(187, 234, 255));
    assert(style_palette(1, &bg, &accent));
    assert(bg == UI_RGB565(242, 246, 255) && accent == UI_RGB565(24, 50, 104));
    mounted = 1;
}

int main(void)
{
    uint16_t bg, accent, before[64 * 24] = {0}, after[64 * 24] = {0};
    ui_fb_t fb = {before, 64, 24};
    int original = ui_font_draw(&fb, UI_FONT_16, 0, 0, 65535, "AbC");
    int fallback = ui_font_measure(UI_FONT_16, "Ж");
    style_open();
    assert(!style_palette(1, &bg, &accent));
    assert(panel_style(&panel, RV_PANEL_OPEN, -1) == RV_PANEL_OK);
    select_row(0);
    assert(find_row(".hidden") < 0 && find_row("Folder") < 0);
    select_row(find_row("Sky"));
    select_row(0);
    reject("Damaged");
    reject("Dim");
    reject("Long");
    reject("Short");
    check_sky();
    assert(panel_style(&panel, RV_PANEL_BACK, 0) == RV_PANEL_OK);
    select_row(1);
    select_row(find_row("Tiny"));
    for (int id = UI_FONT_12; id <= UI_FONT_20; ++id)
        assert(ui_font_measure(id, "AbC") == 9);
    assert(ui_font_measure(UI_FONT_16, "Ж") == fallback);
    select_row(1);
    reject("Huge");
    reject("Malformed");
    /* Write failure after validation must retain the previous borrowed font. */
    assert(!rename("prefs", "saved") && !mkdir("prefs", 0700));
    reject("Wide");
    assert(!rmdir("prefs") && !rename("saved", "prefs"));
    assert(ui_font_measure(UI_FONT_16, "AbC") == 9);
    assert(panel_style(&panel, RV_PANEL_DISPOSE, 0) == RV_PANEL_OK);
    style_close();
    assert(!blocks);
    style_open();
    check_sky();
    style_reset_palette();
    assert(!style_palette(0, &bg, &accent));
    assert(ui_font_measure(UI_FONT_16, "AbC") == 9);
    style_close();
    assert(!unlink("Styles/Tiny.rnf"));
    style_open();
    fb.pixels = after;
    assert(ui_font_draw(&fb, UI_FONT_16, 0, 0, 65535, "AbC") == original);
    assert(!memcmp(before, after, sizeof before));
    assert(panel_style(&panel, RV_PANEL_OPEN, -1) == RV_PANEL_OK);
    select_row(1);
    select_row(find_row("Wide"));
    assert(ui_font_measure(UI_FONT_16, "AbC") == 21);
    style_reset();
    assert(ui_font_measure(UI_FONT_16, "AbC") == original);
    style_close();
    assert(!blocks);
    return 0;
}
