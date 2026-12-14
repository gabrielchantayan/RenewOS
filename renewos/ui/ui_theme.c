/* SPDX-License-Identifier: GPL-3.0-only */
#include "ui_shell.h"
#include <stddef.h>

static const ui_theme_t presets[UI_THEME_COUNT] = {
#include "theme_data.inc"
};

struct swatch { uint16_t color; const char *name; };
#define COLOR(v, name) {UI_RGB565((v) >> 16, (v) >> 8, (v)), name}
/* Index zero is always the theme's own shade. Keep the older accent values
 * readable after an upgrade without making either mode depend on the other. */
static const struct swatch swatches[2][UI_THEME_SWATCHES + UI_ACCENT_COUNT] = {
    {COLOR(0xffffff,"White"), COLOR(0xffc17a,"Apricot"), COLOR(0xff978d,"Coral"), COLOR(0xf39fc7,"Rose"),
     COLOR(0xd0aeff,"Lilac"), COLOR(0x90d9ff,"Sky"), COLOR(0x81f5ca,"Mint"), COLOR(0xd3ed79,"Lime"),
     COLOR(0xffffff,"White"), COLOR(0x80d0ff,"Azure"), COLOR(0x58e8d0,"Turquoise"), COLOR(0xffd468,"Gold"),
     COLOR(0xd4b0ff,"Iris"), COLOR(0xffa4c4,"Pink"), COLOR(0xc0f470,"Pear"), COLOR(0xff8060,"Salmon"),
     COLOR(0x60ff98,"Spring"), COLOR(0xf8f828,"Lemon"), COLOR(0x9098ff,"Periwinkle")},
    {COLOR(0x101010,"Ink"), COLOR(0x763408,"Copper"), COLOR(0x982f17,"Brick"), COLOR(0x8c184a,"Berry"),
     COLOR(0x532389,"Violet"), COLOR(0x0b447d,"Ocean"), COLOR(0x094c40,"Pine"), COLOR(0x355416,"Moss"),
     COLOR(0x000000,"Black"), COLOR(0x003478,"Sapphire"), COLOR(0x004840,"Teal"), COLOR(0x683000,"Umber"),
     COLOR(0x501c90,"Grape"), COLOR(0x980c40,"Ruby"), COLOR(0x285400,"Fern"), COLOR(0xa02408,"Paprika"),
     COLOR(0x005838,"Emerald"), COLOR(0x504800,"Olive"), COLOR(0x201890,"Indigo")}
};

const ui_theme_t *ui_theme_get(const ui_themes_t *t, unsigned id) {
    return id == UI_THEME_CUSTOM ? t->installed : &presets[id];
}
unsigned ui_theme_count(const ui_themes_t *t) { return UI_THEME_COUNT + (t->installed != NULL); }
unsigned ui_theme_at(unsigned i) {
    if (i == UI_THEME_CUSTOM) return i;
    return i < UI_THEME_IMAGES ? i + UI_THEME_LANDSCAPE : i - UI_THEME_IMAGES;
}
unsigned ui_theme_index(unsigned id) {
    if (id == UI_THEME_CUSTOM) return id;
    return id < UI_THEME_LANDSCAPE ? id + UI_THEME_IMAGES : id - UI_THEME_LANDSCAPE;
}
const ui_theme_options_t *ui_current_options(const ui_shell_t *sh) {
    const ui_themes_t *t = &sh->themes;
    return &t->options[sh->depth && ui_shell_screen(sh) == UI_SCREEN_APPEARANCE ? t->candidate : t->active];
}
uint16_t ui_theme_accent(const ui_theme_t *p, const ui_theme_options_t *o, int light) {
    unsigned i = light ? o->day : o->night;
    return i ? swatches[light][i-1].color : p->accent[light];
}
const char *ui_theme_accent_name(const ui_theme_t *p, const ui_theme_options_t *o, int light) {
    unsigned i = light ? o->day : o->night;
    return i ? swatches[light][i-1].name : p->accent_name[light];
}

static ui_theme_options_t defaults(unsigned id) {
    int photo = id >= UI_THEME_LANDSCAPE;
    return (ui_theme_options_t){.poster = photo, .fill = photo, .blur = id == UI_PRESET_ORIGINAL};
}
void ui_theme_defaults(ui_shell_t *sh) {
    sh->themes = (ui_themes_t){0};
    for (unsigned i = 0; i < UI_THEME_COUNT; i++) sh->themes.options[i] = defaults(i);
    sh->settings.appearance = (ui_appearance_t){.version = 1};
}
void ui_shell_load_appearance(ui_shell_t *sh, const uint8_t *blob, unsigned bytes) {
    ui_theme_defaults(sh);
    ui_appearance_t a;
    if (bytes != sizeof a) return;
    __builtin_memcpy(&a, blob, sizeof a);
    if (a.version != 1 || a.preset >= UI_PRESET_COUNT || a.light > 1 ||
        a.accent >= UI_ACCENT_COUNT || a.solid > 1 || a.high_contrast > 1) return;
    sh->settings.appearance = a;
    sh->themes.active = a.preset;
    ui_theme_options_t *o = &sh->themes.options[a.preset];
    o->player_light = o->menu_light = a.light;
    o->blur = !a.solid;
    o->night = o->day = UI_THEME_SWATCHES + 1 + a.accent;
    if (ui_theme_accent(&presets[a.preset], o, 0) == presets[a.preset].accent[0] &&
        ui_theme_accent(&presets[a.preset], o, 1) == presets[a.preset].accent[1]) o->night = o->day = 0;
}

_Static_assert(sizeof(ui_theme_record_t) == 232, "theme settings layout");
void ui_theme_store(const ui_shell_t *sh, ui_theme_record_t *r) {
    const ui_themes_t *t = &sh->themes;
    r->version = 1;
    r->active = t->active;
    r->layout = t->layout;
    r->contrast = sh->settings.appearance.high_contrast;
    r->token = t->token;
    __builtin_memcpy(r->options, t->options, sizeof r->options);
}
int ui_theme_restore(ui_shell_t *sh, const ui_theme_record_t *r) {
    if (r->version != 1 || r->active >= UI_THEME_SLOTS || r->layout >= 3 || r->contrast > 1) return 0;
    for (unsigned i = 0; i < UI_THEME_SLOTS; ++i) {
        const ui_theme_options_t *o = &r->options[i];
        if ((o->player_light | o->menu_light | o->poster | o->blur | o->fill | o->compact) > 1 ||
            o->day > UI_THEME_SWATCHES + UI_ACCENT_COUNT || o->night > UI_THEME_SWATCHES + UI_ACCENT_COUNT ||
            (i < UI_THEME_LANDSCAPE && o->player_light != o->menu_light) ||
            (i >= UI_THEME_LANDSCAPE && i < UI_THEME_CUSTOM && o->blur)) return 0;
    }
    ui_themes_t *t = &sh->themes;
    t->active = r->active == UI_THEME_CUSTOM && !t->installed ? UI_PRESET_ORIGINAL : r->active;
    t->layout = r->layout;
    t->token = r->token;
    sh->settings.appearance.high_contrast = r->contrast;
    __builtin_memcpy(t->options, r->options, sizeof r->options);
    return 1;
}

_Static_assert(sizeof(ui_theme_install_t) == 88, "installer theme header");
int ui_theme_install(ui_shell_t *sh, const ui_theme_install_t *f, ui_theme_t *custom) {
    unsigned base = f->base, flags = f->flags;
    if (!f->token || base >= UI_THEME_COUNT || flags >= 128 || f->reserved[0] || f->reserved[1] ||
        f->name[31] || f->night_name[15] || f->day_name[15] || !f->night_name[0] || !f->day_name[0] ||
        (!f->name[0] && (flags & 64))) return 0;
    int image = flags & 64 ? UI_THEME_IMAGES : presets[base].image;
    ui_theme_options_t o = {.player_light = flags & 1, .menu_light = !!(flags & 2),
        .poster = !!(flags & 4), .blur = !!(flags & 8), .fill = !!(flags & 16), .compact = !!(flags & 32)};
    if (image < 0 ? o.player_light != o.menu_light : o.blur) return 0;
    ui_themes_t *t = &sh->themes;
    if (f->name[0]) {
        *custom = (ui_theme_t){f->name, {f->dark,f->light}, {f->night,f->day},
                               {f->night_name,f->day_name}, image};
        t->installed = custom;
        t->installed_defaults = o;
        base = UI_THEME_CUSTOM;
    }
    t->active = base;
    t->token = f->token;
    t->options[base] = o;
    return 1;
}

int ui_theme_preview_menu(const ui_shell_t *sh) {
    const ui_themes_t *t = &sh->themes;
    return t->preview && (t->row == UI_THEME_MODE || t->row == UI_THEME_HIGHLIGHT ||
                          t->row == UI_THEME_COMPACT || t->row == UI_THEME_CONTRAST);
}
int ui_theme_move(ui_shell_t *sh, int delta, int wrap) {
    ui_themes_t *t = &sh->themes;
    if (t->preview) return 0;
    int count = t->custom ? UI_THEME_ROWS : (int)ui_theme_count(t);
    int old = t->custom ? t->row : (int)ui_theme_index(t->candidate);
    int next = delta < -old ? 0 : delta >= count - old ? count - 1 : old + delta;
    if (old == next && (wrap || !t->custom)) next = delta < 0 ? count - 1 : 0;
    if (old == next) return 0;
    if (t->custom) t->row = next;
    else t->candidate = ui_theme_at(next);
    sh->stack[sh->depth - 1].selected = next;
    return 1;
}
static void cycle_accent(uint8_t *slot, const ui_theme_t *p, int light) {
    if (*slot >= UI_THEME_SWATCHES) *slot = 0;
    else {
        ++*slot;
        if (swatches[light][*slot - 1].color == p->accent[light])
            *slot = *slot == UI_THEME_SWATCHES ? 0 : *slot + 1;
    }
}
void ui_theme_edit(ui_shell_t *sh, ui_key_t key) {
    ui_themes_t *t = &sh->themes;
    ui_theme_options_t *o = &t->options[t->candidate];
    const ui_theme_t *p = ui_theme_get(t, t->candidate);
    if (t->preview) {
        if (key == UI_KEY_MENU || key == UI_KEY_PLAY || key == UI_KEY_SELECT) t->preview = 0;
        return;
    }
    if (key == UI_KEY_MENU) t->custom = 0;
    else if (key == UI_KEY_PLAY) {
        if (t->custom) t->preview = 1;
        else { t->custom = 1; t->row = 0; }
    } else if (key == UI_KEY_PREVIOUS || key == UI_KEY_NEXT) {
        o->menu_light = key == UI_KEY_PREVIOUS;
        if (p->image < 0) o->player_light = o->menu_light;
    } else if (key == UI_KEY_SELECT) {
        switch (t->row) {
        case UI_THEME_LAYOUT: o->poster ^= 1; break;
        case UI_THEME_BACKDROP: if (p->image >= 0) o->player_light ^= 1; else o->blur ^= 1; break;
        case UI_THEME_MODE:
            o->menu_light ^= 1;
            if (p->image < 0) o->player_light = o->menu_light;
            break;
        case UI_THEME_DAY: cycle_accent(&o->day, p, 1); break;
        case UI_THEME_NIGHT: cycle_accent(&o->night, p, 0); break;
        case UI_THEME_HIGHLIGHT: o->fill ^= 1; break;
        case UI_THEME_COMPACT: o->compact ^= 1; break;
        case UI_THEME_PICKER: t->layout = (t->layout + 1) % 3; break;
        case UI_THEME_CONTRAST: sh->settings.appearance.high_contrast ^= 1; break;
        case UI_THEME_RESET:
            *o = t->candidate == UI_THEME_CUSTOM ? t->installed_defaults : defaults(t->candidate);
            sh->settings.appearance.high_contrast = 0;
            break;
        }
    }
    sh->stack[sh->depth - 1].selected = t->custom ? t->row : (int)ui_theme_index(t->candidate);
}
