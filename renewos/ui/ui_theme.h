/* SPDX-License-Identifier: GPL-3.0-only */
#pragma once
#include <stdint.h>

enum { UI_THEME_LANDSCAPE = 9, UI_THEME_COUNT = 27, UI_THEME_CUSTOM = UI_THEME_COUNT,
       UI_THEME_SLOTS = UI_THEME_COUNT + 1, UI_THEME_IMAGES = UI_THEME_COUNT - UI_THEME_LANDSCAPE,
       UI_THEME_THUMB_W = 160, UI_THEME_THUMB_H = 120, UI_THEME_THUMB = UI_THEME_THUMB_W * UI_THEME_THUMB_H,
       UI_THEME_PIXELS = 320 * 240, UI_THEME_ROWS = 10, UI_THEME_SWATCHES = 8 };

typedef struct {
    uint8_t player_light, menu_light, poster, blur, fill, compact, day, night;
} ui_theme_options_t;

typedef struct {
    const char *name;
    uint16_t background[2], accent[2]; /* Dark then Light */
    const char *accent_name[2];
    int image; /* -1: original, 0..17: bundled scenery, 18: imported */
} ui_theme_t;

typedef struct {
    ui_theme_options_t options[UI_THEME_SLOTS];
    uint8_t active, candidate, custom, preview, row, layout;
    const uint16_t *thumbs, *scenery;
    const ui_theme_t *installed;
    ui_theme_options_t installed_defaults;
    uint32_t token;
    uint8_t automatic;
} ui_themes_t;

/* RVX settings have a 255-byte limit. No pointers, padding or enum widths on disk. */
typedef struct {
    uint8_t version, active, layout, contrast;
    uint32_t token;
    ui_theme_options_t options[UI_THEME_SLOTS];
} ui_theme_record_t;

/* Wire header for Theme.rnt. Both endpoints are little endian. Strings include NUL. */
typedef struct {
    uint8_t magic[4];
    uint32_t crc, token;
    uint8_t base, flags, reserved[2];
    uint16_t dark, night, light, day;
    char name[32], night_name[16], day_name[16];
} ui_theme_install_t;

const ui_theme_t *ui_theme_get(const ui_themes_t *themes, unsigned id);
unsigned ui_theme_count(const ui_themes_t *themes);
unsigned ui_theme_at(unsigned index);
unsigned ui_theme_index(unsigned id);
uint16_t ui_theme_accent(const ui_theme_t *theme, const ui_theme_options_t *options, int light);
const char *ui_theme_accent_name(const ui_theme_t *theme, const ui_theme_options_t *options, int light);
