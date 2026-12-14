/* SPDX-License-Identifier: GPL-3.0-only */
#include "ui_picker.h"
#include "ui_font.h"
#include "ui_locale.h"

enum { MARGIN = 14, RIGHT = UI_FB_W - MARGIN, CENTER = UI_STATUS_CLOCK_CX,
       HEADER = UI_STATUS_H + 10, FOOTER = 223, ROW_TOP = 56 };

typedef struct {
    ui_fb_t *fb;
    const ui_themes_t *themes;
    const ui_theme_t *theme;
    const ui_theme_options_t *options;
    uint16_t background, primary, accent, tint;
    int contrast;
} picker_t;

static const char *mode(int light) { return light ? "Light" : "Dark"; }
static const char *toggle(int on) { return on ? "On" : "Off"; }

/* Original palettes have localized names. Leave artwork titles and the
 * installed theme's name alone, even if a title matches a UI key. */
static const char *theme_name(const picker_t *p, const ui_theme_t *theme) {
    return theme->image < 0 && theme != p->themes->installed ? ui_tr(theme->name) : theme->name;
}

static int line_y(ui_font_id_t font, int cy) {
    return cy - ui_font_line_height(font) / 2;
}

/* Moon and sun, at the 12 px size of the mode badge. */
static const uint8_t mode_icon[2][12 * 12] = {{
    0,0,0,0,0,13,0,0,0,0,0,0,
    0,0,4,119,229,122,0,0,0,0,0,0,
    0,4,182,220,233,86,0,0,0,0,0,0,
    0,119,220,21,194,109,0,0,0,0,0,0,
    0,229,87,0,126,198,1,0,0,0,0,0,
    26,255,19,0,19,233,130,1,0,0,0,0,
    26,255,19,0,0,55,233,198,109,86,122,13,
    0,229,87,0,0,0,19,126,194,233,229,0,
    0,119,220,21,0,0,0,0,21,220,119,0,
    0,4,182,220,87,19,19,87,220,182,4,0,
    0,0,4,119,229,255,255,229,119,4,0,0,
    0,0,0,0,0,26,26,0,0,0,0,0
}, {
    0,0,0,0,0,91,91,0,0,0,0,0,
    0,0,22,0,0,144,144,0,0,22,0,0,
    0,22,244,71,0,43,43,0,71,244,22,0,
    0,0,71,79,164,251,251,164,79,71,0,0,
    0,0,0,164,192,38,38,192,164,0,0,0,
    91,144,43,251,38,0,0,38,251,43,144,91,
    91,144,43,251,38,0,0,38,251,43,144,91,
    0,0,0,164,192,38,38,192,164,0,0,0,
    0,0,71,79,164,251,251,164,79,71,0,0,
    0,22,244,71,0,43,43,0,71,244,22,0,
    0,0,22,0,0,144,144,0,0,22,0,0,
    0,0,0,0,0,91,91,0,0,0,0,0
}};

static void header(const picker_t *p, int index, int total) {
    ui_fb_t *fb = p->fb;
    int y = line_y(UI_FONT_12, HEADER);
    uint16_t secondary = p->contrast ? p->primary : ui_blend565_32(p->primary, p->accent, 20);
    if (p->themes->custom) {
        int width = ui_font_draw_right(fb, UI_FONT_12, RIGHT, y, 140, secondary, theme_name(p, p->theme));
        ui_font_draw_ellipsis(fb, UI_FONT_16, MARGIN, line_y(UI_FONT_16, HEADER),
                              RIGHT - width - MARGIN - 8, p->primary, ui_tr("Customize"));
        return;
    }

    int light = p->options->menu_light;
    const char *label = ui_tr(mode(light));
    int half = (ui_font_measure(UI_FONT_12, label) + 27) / 2;
    if (half < 32) half = 32;
    if (half > 62) half = 62;
    ui_font_draw_ellipsis(fb, UI_FONT_16, MARGIN, line_y(UI_FONT_16, HEADER),
                          CENTER - half - MARGIN - 8, p->primary, ui_tr("Themes"));
    ui_fill_rrect(fb, CENTER - half, HEADER - 10, 2 * half, 20, 10, p->tint);
    const uint8_t *icon = mode_icon[light];
    for (int j = 0; j < 12; ++j)
        for (int i = 0; i < 12; ++i, ++icon)
            if (*icon) ui_blend_pixel(fb, CENTER - half + 8 + i, HEADER - 6 + j, p->accent, *icon);
    ui_font_draw_center(fb, UI_FONT_12, CENTER + 8, y, 2 * half - 26, p->accent, label);

    /* Both gallery counts fit two digits, including an installed theme. */
    int n = index + 1;
    char count[] = {'0' + n / 10, '0' + n % 10, ' ', '/', ' ',
                    '0' + total / 10, '0' + total % 10, '\0'};
    ui_font_draw_right(fb, UI_FONT_12, RIGHT, y, 80, secondary, count + (n < 10));
}

/* x is the vertical edge. A negative width points towards Previous. */
static void triangle(const picker_t *p, int x, int width, int half_height) {
    int dir = width < 0 ? -1 : 1;
    int slope = dir * width * 256 / half_height;
    for (int i = 0; i < half_height; ++i) {
        int extent = i * slope + slope / 2;
        int w = extent >> 8;
        int left = dir < 0 ? x - w + 1 : x;
        for (int side = 0; side < 2; ++side) {
            int y = FOOTER + (side ? half_height - 1 - i : i - half_height);
            ui_fill_rect(p->fb, left, y, w, 1, p->accent);
            ui_blend_pixel(p->fb, x + dir * w, y, p->accent, (uint8_t)extent);
        }
    }
}

static void footer(const picker_t *p) {
    int y = line_y(UI_FONT_12, FOOTER);
    triangle(p, MARGIN, 10, 6);
    int next = p->options->menu_light;
    const char *target = p->theme->image < 0 ? mode(!next) : next ? "Dark menus" : "Light menus";
    int w = ui_font_draw_right(p->fb, UI_FONT_12, RIGHT, y, 128, p->accent, ui_tr(target));
    int x = RIGHT - w - 21;
    ui_font_draw_ellipsis(p->fb, UI_FONT_12, MARGIN + 16, y, x - MARGIN - 24, p->accent,
                          ui_tr(p->themes->custom ? "Preview" : "Customize"));
    ui_fill_rect(p->fb, x + (next ? 14 : 0), FOOTER - 5, 2, 10, p->accent);
    triangle(p, x + (next ? 0 : 15), next ? 7 : -7, 5);
    triangle(p, x + (next ? 7 : 8), next ? 7 : -7, 5);
}

/* A print uses its own menu colors, not the highlighted theme's palette. */
typedef struct {
    const ui_theme_t *theme;
    uint16_t background, accent;
} print_t;

static print_t gallery_print(const picker_t *p, int index) {
    unsigned id = ui_theme_at(index);
    const ui_theme_t *theme = ui_theme_get(p->themes, id);
    const ui_theme_options_t *o = &p->themes->options[id];
    return (print_t){theme, theme->background[o->menu_light], ui_theme_accent(theme, o, o->menu_light)};
}

static void swatch(ui_fb_t *fb, int x, int cy, uint16_t color, uint16_t edge) {
    ui_fill_rrect(fb, x, cy - 6, 12, 12, 6, edge);
    ui_fill_rrect(fb, x + 1, cy - 5, 10, 10, 5, color);
}

static void dots(const picker_t *p, const print_t *print, int x, int cy, int step) {
    uint16_t edge = ui_blend565_32(p->background, p->primary, 10);
    swatch(p->fb, x, cy, print->background, edge);
    swatch(p->fb, x + step, cy, ui_blend565_32(print->background, print->accent, 13), edge);
    swatch(p->fb, x + 2 * step, cy, print->accent, edge);
}

typedef struct { int x, y, w, h, r; } card_t;

static void outline(const picker_t *p, card_t b) {
    ui_fill_rrect(p->fb, b.x - 4, b.y - 4, b.w + 8, b.h + 8, b.r + 4, p->accent);
    ui_fill_rrect(p->fb, b.x - 2, b.y - 2, b.w + 4, b.h + 4, b.r + 2, p->background);
}

/* Coverage in 32nds at a rounded corner, fading across one pixel. */
static unsigned coverage(card_t b, int x, int y) {
    int dx = x < b.w / 2 ? x : b.w - 1 - x;
    int dy = y < b.h / 2 ? y : b.h - 1 - y;
    if (dx >= b.r || dy >= b.r) return 32;
    dx = 2 * (b.r - dx) - 1;
    dy = 2 * (b.r - dy) - 1;
    int d = 4 * b.r * b.r - dx * dx - dy * dy;
    if (d >= 4 * b.r) return 32;
    if (d <= -4 * b.r) return 0;
    return 16 + 4 * d / b.r;
}

/* Originals: a diagonal wash under repeating elliptical bands centered at
 * (115%, 140%). Moving right always approaches the center, so only compare
 * against the current squared radius, without a sqrt or per-pixel divide. */
static void original(ui_fb_t *fb, card_t b, const print_t *print, int left, int right) {
    static const int edges[] = {0, 95*95, 170*170, 265*265, 340*340, 435*435,
                                510*510, 605*605, 680*680, 775*775, 850*850, 945*945};
    int sx = (70700 << 12) / (115 * b.w), sy = (70700 << 12) / (140 * b.h);
    int wash = (18 << 16) / (b.w + b.h);
    for (int y = 0; y < b.h; ++y) {
        uint16_t *dst = fb->pixels + (b.y + y) * fb->w + (b.x + left);
        int ry = 707 - ((y * sy) >> 12);
        int band = sizeof(edges) / sizeof(edges[0]) - 1;
        for (int x = left; x < right; ++x, ++dst) {
            int rx = 707 - ((x * sx) >> 12);
            int d = rx * rx + ry * ry;
            while (d < edges[band]) --band;
            int weight = ((x + y) * wash + 32768) >> 16;
            if (band & 1) weight += ((32 - weight) * 5 + 16) >> 5;
            uint16_t color = ui_blend565_32(print->background, print->accent, weight);
            *dst = ui_blend565_32(*dst, color, coverage(b, x, y));
        }
    }
}

enum card_style { FEATURED, SIDE, GRID, MINI };

static void card(const picker_t *p, card_t b, const print_t *print, enum card_style style) {
    ui_fb_t *fb = p->fb;
    int left = b.x < 0 ? -b.x : 0;
    int right = b.x + b.w > fb->w ? fb->w - b.x : b.w;
    int image = print->theme->image;
    /* The full-size frame belongs to the last preview or playing theme.
     * Scrolling only changes the candidate, never that cached frame. */
    if (image >= 0 && p->themes->thumbs) {
        const uint16_t *src = p->themes->thumbs + image * UI_THEME_THUMB;
        int w = UI_THEME_THUMB_W, h = UI_THEME_THUMB_H;
        /* All cards are at least as wide as 4:3. Trim rows symmetrically
         * before scaling, retaining the source stride and the full width. */
        int crop = (w * b.h + b.w / 2) / b.w;
        src += (h - crop) / 2 * w;
        ui_blit_rrect_rgb565(fb, b.x, b.y, b.w, b.h, b.r, src, w, crop);
    } else {
        original(fb, b, print, left, right);
    }
    if (style == SIDE) {
        for (int y = 0; y < b.h; ++y) {
            uint16_t *dst = fb->pixels + (b.y + y) * fb->w + (b.x + left);
            for (int x = left; x < right; ++x, ++dst)
                *dst = ui_blend565_32(*dst, p->background, 13);
        }
    } else if (style == GRID) {
        /* A dark ramp keeps the white label readable on light artwork. */
        for (int i = 0; i < 30; ++i) {
            int y = b.h - 1 - i;
            uint16_t *dst = fb->pixels + (b.y + y) * fb->w + b.x;
            for (int x = 0; x < b.w; ++x)
                dst[x] = ui_blend565_32(dst[x], UI_COL_BLACK, (30 - i) * coverage(b, x, y) >> 5);
        }
        ui_font_draw_center(fb, UI_FONT_12, b.x + b.w / 2, line_y(UI_FONT_12, b.y + b.h - 11),
                            b.w - 6, UI_COL_WHITE, theme_name(p, print->theme));
    }
}

static void carousel(const picker_t *p, int index, int total) {
    print_t prev = gallery_print(p, index ? index - 1 : total - 1);
    print_t next = gallery_print(p, index + 1 == total ? 0 : index + 1);
    print_t current = gallery_print(p, index);
    card_t main = {66, 67, 188, 116, 10};
    card(p, (card_t){-133, 77, 188, 96, 10}, &prev, SIDE);
    card(p, (card_t){265, 77, 188, 96, 10}, &next, SIDE);
    outline(p, main);
    card(p, main, &current, FEATURED);

    const char *name = theme_name(p, current.theme);
    int width = ui_font_measure(UI_FONT_16, name);
    if (width > 248) width = 248;
    int x = CENTER - (width + 42) / 2;
    ui_font_draw_ellipsis(p->fb, UI_FONT_16, x, line_y(UI_FONT_16, 201), width,
                          p->primary, name);
    dots(p, &current, x + width + 10, 201, 10);
}

static void grid(const picker_t *p, int index, int total) {
    int first = index / 6 * 6;
    if (first > total - 6) first = total - 6;
    for (int i = 0; i < 6; ++i) {
        card_t b = {MARGIN + (i % 3) * 100, 62 + (i / 3) * 77, 92, 68, 6};
        print_t print = gallery_print(p, first + i);
        if (first + i == index) outline(p, b);
        card(p, b, &print, GRID);
    }
}

static int first_row(int selected, int total, int visible) {
    int first = selected - visible / 2;
    if (first < 0) return 0;
    return first > total - visible ? total - visible : first;
}

static void selection(const picker_t *p, int x, int y, int w, int h) {
    ui_fill_rrect(p->fb, x, y, w, h, 6, p->tint);
}

static void list(const picker_t *p, int index, int total) {
    int compact = p->options->compact;
    int visible = compact ? 6 : 5, pitch = compact ? 26 : 31;
    int first = first_row(index, total, visible);
    ui_font_id_t font = compact ? UI_FONT_14 : UI_FONT_16;
    for (int i = 0; i < visible; ++i) {
        int y = ROW_TOP + i * pitch, cy = y + pitch / 2;
        print_t print = gallery_print(p, first + i);
        if (first + i == index) selection(p, MARGIN, y, RIGHT - MARGIN, pitch);
        int h = compact ? 20 : 23;
        card(p, (card_t){25, cy - h / 2, 35, h, 4}, &print, MINI);
        ui_font_draw_ellipsis(p->fb, font, 70, line_y(font, cy), 173, p->primary, theme_name(p, print.theme));
        dots(p, &print, 251, cy, 16);
    }
}

static void customize(const picker_t *p) {
    const ui_theme_options_t *o = p->options;
    int landscape = p->theme->image >= 0;
    static const char *const layouts[] = {"Carousel", "Grid", "List"};
    const char *labels[UI_THEME_ROWS] = {
        "Layout", landscape ? "Player mode" : "Backdrop", landscape ? "Menu mode" : "Mode",
        "Light accent", "Dark accent", "Highlight", "Compact rows", "Picker layout",
        "High Contrast", "Reset theme"
    };
    const char *values[UI_THEME_ROWS] = {
        o->poster ? "Poster" : "Split", landscape ? mode(o->player_light) : o->blur ? "Blur" : "Solid",
        mode(o->menu_light), ui_theme_accent_name(p->theme, o, 1), ui_theme_accent_name(p->theme, o, 0),
        o->fill ? "Fill" : "Tint", toggle(o->compact), layouts[p->themes->layout], toggle(p->contrast), 0
    };
    int visible = o->compact ? 8 : 7, pitch = o->compact ? 19 : 22;
    int first = first_row(p->themes->row, UI_THEME_ROWS, visible);
    ui_font_id_t font = o->compact ? UI_FONT_12 : UI_FONT_14;
    for (int i = 0; i < visible; ++i) {
        int row = first + i, y = ROW_TOP + i * pitch, cy = y + pitch / 2;
        int selected = row == p->themes->row;
        if (selected) selection(p, 10, y, 287, pitch);
        int right = 290;
        if (values[row]) {
            right -= ui_font_draw_right(p->fb, UI_FONT_12, right, line_y(UI_FONT_12, cy), 133,
                                        selected && p->contrast ? p->primary : p->accent, ui_tr(values[row]));
            if (row == UI_THEME_DAY || row == UI_THEME_NIGHT) {
                uint16_t color = ui_theme_accent(p->theme, o, row == UI_THEME_DAY);
                swatch(p->fb, right - 17, cy, color, ui_blend565_32(p->background, p->primary, 13));
                right -= 26;
                if (!(row == UI_THEME_DAY ? o->day : o->night))
                    right -= ui_font_draw_right(p->fb, UI_FONT_12, right, line_y(UI_FONT_12, cy),
                                                64, p->primary, ui_tr("Theme"));
            }
            right -= 8;
        }
        ui_font_draw_ellipsis(p->fb, font, 19, line_y(font, cy), right - 19, p->primary, ui_tr(labels[row]));
    }
    int h = visible * pitch - 8, thumb = h * visible / UI_THEME_ROWS;
    int offset = first * (h - thumb) / (UI_THEME_ROWS - visible);
    ui_fill_rrect(p->fb, UI_SCROLL_X, ROW_TOP + 4, UI_SCROLL_W, h, UI_SCROLL_R, p->tint);
    ui_fill_rrect(p->fb, UI_SCROLL_X, ROW_TOP + 4 + offset, UI_SCROLL_W, thumb, UI_SCROLL_R, p->accent);
}

void ui_picker_draw(const ui_shell_t *sh, ui_fb_t *fb, uint16_t background,
                    uint16_t primary, uint16_t accent) {
    const ui_themes_t *themes = &sh->themes;
    int contrast = sh->settings.appearance.high_contrast;
    picker_t p = {fb, themes, ui_theme_get(themes, themes->candidate), ui_current_options(sh),
                  background, primary, accent, ui_blend565_32(background, accent, contrast ? 9 : 6), contrast};
    int index = ui_theme_index(themes->candidate), total = ui_theme_count(themes);
    header(&p, index, total);
    if (themes->custom) customize(&p);
    else if (themes->layout == 1) grid(&p, index, total);
    else if (themes->layout == 2) list(&p, index, total);
    else carousel(&p, index, total);
    footer(&p);
}
