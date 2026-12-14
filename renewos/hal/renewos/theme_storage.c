/* SPDX-License-Identifier: GPL-3.0-only */
#include "theme_storage.h"
#include "music_tools.h"
#include "prefs.h"
#include "rv_libc.h"
#include "../../../payload/usb_mode.h"

/* Thumbnails are resident only while browsing. A wheel move never reads disk.
 * Retain the installer header while its name pointers are borrowed by the UI. */
static ui_theme_install_t *installed;
static ui_theme_t custom;
static uint16_t *frame, *tiles;
static int loaded = -1;
enum { FRAME_BYTES = UI_THEME_PIXELS * 2, THUMB_BYTES = UI_THEME_THUMB * 2,
       GALLERY_BYTES = UI_THEME_IMAGES * THUMB_BYTES };

void theme_close(ui_shell_t *sh)
{
    if (installed) rv_free(renew_shell->owner, installed);
    if (frame) rv_free(renew_shell->owner, frame);
    if (tiles) rv_free(renew_shell->owner, tiles);
    installed = NULL;
    frame = tiles = NULL;
    loaded = -1;
    sh->themes.installed = NULL;
    sh->themes.scenery = sh->themes.thumbs = NULL;
}

static int read_exact(struct rv_file *f, void *data, unsigned bytes)
{
    uint32_t got;
    return rv_file_read(renew_shell->owner, f, data, bytes, &got) == RV_OK && got == bytes;
}

static void import_theme(ui_shell_t *sh)
{
    struct rv_file *f;
    if (!cfw_disk_idle() || rv_file_open(renew_shell->owner, "Theme.rnt", RV_FILE_READ, &f) != RV_OK) return;
    ui_theme_install_t header;
    if (read_exact(f, &header, sizeof header) && !memcmp(header.magic, "RNT1", 4)) {
        unsigned extra = (header.flags & 64) ? FRAME_BYTES : 0;
        ui_theme_install_t *data = rv_alloc(renew_shell->owner, sizeof header + extra);
        if (data) {
            *data = header;
            uint8_t tail;
            uint32_t got;
            if ((!extra || read_exact(f, data + 1, extra)) &&
                rv_file_read(renew_shell->owner, f, &tail, 1, &got) == RV_OK && !got &&
                rdb_crc32((const uint8_t *)data + 8, sizeof header + extra - 8) == data->crc &&
                ui_theme_install(sh, data, &custom)) installed = data;
            else rv_free(renew_shell->owner, data);
        }
    }
    rv_file_close(renew_shell->owner, f);
}

int theme_save(const ui_shell_t *sh)
{
    ui_theme_record_t record;
    ui_theme_store(sh, &record);
    return rv_setting_write(renew_shell->owner, KEY_THEMES, RV_SETTING_TYPE_BLOB, &record, sizeof record) == RV_OK;
}

int theme_open(ui_shell_t *sh)
{
    struct { ui_theme_record_t data; uint8_t excess; } saved;
    unsigned n = rv_setting_read(renew_shell->owner, KEY_THEMES, &saved, sizeof saved);
    /* Migrate the six-byte original settings once, without disturbing other themes. */
    uint8_t old[sizeof(ui_appearance_t) + 1];
    unsigned bytes = rv_setting_read(renew_shell->owner, KEY_APPEARANCE, old, sizeof old);
    ui_shell_load_appearance(sh, old, bytes);
    import_theme(sh);
    unsigned active = sh->themes.active;
    ui_theme_options_t selected = sh->themes.options[active];
    int restored = n == sizeof saved.data && ui_theme_restore(sh, &saved.data);
    if (!installed || (restored && saved.data.token == installed->token)) return 0;
    /* A new installation selects one look. Subsequent boots respect the last
     * on-device selection and all per-theme edits instead of reapplying it. */
    sh->themes.token = installed->token;
    sh->themes.active = active;
    sh->themes.options[active] = selected;
    sh->settings.appearance.high_contrast = 0;
    return 1;
}

static int read_art(unsigned offset, uint16_t *out, unsigned bytes)
{
    uint32_t got;
    return cfw_disk_idle() && rv_asset_read(renew_shell->owner, "scenery", offset, out, bytes, &got) == RV_OK && got == bytes;
}

static int load_gallery(ui_themes_t *t)
{
    if (tiles) return 1;
    int photo = t->installed && t->installed->image == UI_THEME_IMAGES;
    tiles = rv_alloc(renew_shell->owner, GALLERY_BYTES + (photo ? THUMB_BYTES : 0));
    if (!tiles) return 0;
    if (!read_art(0, tiles, GALLERY_BYTES)) {
        rv_free(renew_shell->owner, tiles);
        tiles = NULL;
        return 0;
    }
    if (photo) {
        const uint16_t *src = (const uint16_t *)(installed + 1);
        uint16_t *dst = tiles + UI_THEME_IMAGES * UI_THEME_THUMB;
        for (unsigned y = 0; y < UI_THEME_THUMB_H; ++y)
            for (unsigned x = 0; x < UI_THEME_THUMB_W; ++x)
                *dst++ = src[(y * UI_FB_H / UI_THEME_THUMB_H) * UI_FB_W + x * UI_FB_W / UI_THEME_THUMB_W];
    }
    t->thumbs = tiles;
    return 1;
}

int theme_prepare(ui_shell_t *sh)
{
    ui_themes_t *t = &sh->themes;
    int picker = ui_shell_screen(sh) == UI_SCREEN_APPEARANCE;
    if (picker && !t->preview) return load_gallery(t);
    if (!picker && tiles) {
        rv_free(renew_shell->owner, tiles);
        t->thumbs = tiles = NULL;
    }
    if (picker && ui_theme_preview_menu(sh)) return 1;
    int image = ui_theme_get(t, picker ? t->candidate : t->active)->image;
    if (image < 0 || image == UI_THEME_IMAGES) {
        if (frame) rv_free(renew_shell->owner, frame);
        frame = NULL;
        loaded = -1;
        t->scenery = image < 0 ? NULL : (const uint16_t *)(installed + 1);
        return 1;
    }
    if (loaded != image) {
        if (!frame) frame = rv_alloc(renew_shell->owner, FRAME_BYTES);
        if (!frame || !read_art(GALLERY_BYTES + image * FRAME_BYTES, frame, FRAME_BYTES)) {
            t->scenery = NULL;
            loaded = -1;
            return 0;
        }
        loaded = image;
    }
    t->scenery = frame;
    return 1;
}
