/* SPDX-License-Identifier: GPL-3.0-only */
#include "style.h"
#include "music_tools.h"
#include "prefs.h"
#include "rv_libc.h"
#include "ui_font.h"
#include "ui_locale.h"
#ifdef __arm__
#include "../../../payload/usb_mode.h"
#else
int cfw_disk_idle(void);
#endif

/* tools/build_renew_style.py writes little-endian, CRC-protected data only.
 * Keep filenames, not directory indices, across mounts and USB transfers. */
enum { PALETTE, FONT, HELP, ROOT };
enum { MAX_FILES = 32, MAX_FONT = 256 * 1024 };
typedef char filename[48];
struct choices {
    uint8_t version;
    filename file[2];
};
struct colors { uint16_t background, accent; };
struct assets {
    struct colors mode[2];
    void *font;
    unsigned bytes;
};
static struct choices selected;
static struct assets active;
static filename *list;
static int page, count;

/* sRGB linear intensity * 10000 at the actual 5- and 6-bit panel levels.
 * Return relative luminance plus .05 for integer contrast comparisons. */
static unsigned luminance(uint16_t rgb)
{
    static const uint16_t rb[] = {
        0,25,54,95,151,223,311,417,542,685,849,1034,1240,1468,1720,1994,
        2293,2616,2964,3338,3738,4165,4619,5100,5610,6148,6715,7312,7938,8595,9282,10000
    };
    static const uint16_t g[] = {
        0,12,25,37,53,71,93,118,147,180,217,257,302,351,405,462,
        525,592,664,740,822,908,1000,1097,1199,1307,1419,1538,1662,1791,1927,2068,
        2215,2367,2526,2691,2862,3039,3223,3412,3608,3811,4020,4235,4457,4686,4921,5164,
        5413,5668,5931,6201,6478,6762,7053,7351,7656,7969,8289,8616,8951,9293,9643,10000
    };
    return 5000000 + 2126 * rb[rgb >> 11] + 7152 * g[(rgb >> 5) & 63] + 722 * rb[rgb & 31];
}

static int readable(struct colors c, int light)
{
    /* Check both normal and selected rows, including secondary text (the
     * primary is always white or black). Require 4.5:1 in the right direction. */
    unsigned bg = luminance(c.background);
    unsigned pill = luminance(ui_blend565_32(c.background, c.accent, 6));
    unsigned accent = luminance(c.accent);
    unsigned text = luminance(ui_blend565_32(c.background, c.accent, 27));
    if (light) return 2 * (bg < pill ? bg : pill) >= 9 * (accent > text ? accent : text);
    return 2 * (accent < text ? accent : text) >= 9 * (bg > pill ? bg : pill);
}

int style_palette(int light, uint16_t *background, uint16_t *accent)
{
    if (!selected.file[PALETTE][0]) return 0;
    *background = active.mode[light].background;
    *accent = active.mode[light].accent;
    return 1;
}

static int valid_name(int kind, const char *s)
{
    if (*s == '.' || *s == ' ') return 0;
    unsigned n = 0;
    while (n < sizeof(filename) && s[n]) {
        if ((uint8_t)s[n] < 32 || s[n] == '/' || s[n] == '\\' || s[n] == ':') return 0;
        ++n;
    }
    return n > 4 && n < sizeof(filename) &&
           !rdb_strcasecmp_utf8(s + n - 4, kind == PALETTE ? ".rnp" : ".rnf");
}

static int read_exact(struct rv_file *f, void *out, unsigned size)
{
    uint32_t got;
    return rv_file_read(renew_shell->owner, f, out, size, &got) == RV_OK && got == size;
}

static int load(struct assets *next, int kind, const char *name)
{
    char path[sizeof "Styles/" + sizeof(filename)];
    rv_format(path, sizeof path, "Styles/%s", name);
    struct rv_file *f;
    if (rv_file_open(renew_shell->owner, path, RV_FILE_READ, &f) != RV_OK) return 0;
    struct { char magic[4]; uint32_t bytes, crc; } h;
    void *body = NULL;
    if (read_exact(f, &h, sizeof h)) {
        if (kind == PALETTE && !memcmp(h.magic, "RNP1", 4) && h.bytes == sizeof next->mode)
            body = next->mode;
        if (kind == FONT && !memcmp(h.magic, "RNF1", 4) && h.bytes && h.bytes <= MAX_FONT)
            body = rv_alloc(renew_shell->owner, h.bytes);
    }
    uint32_t got;
    uint8_t extra;
    int ok = body && read_exact(f, body, h.bytes) &&
             rv_file_read(renew_shell->owner, f, &extra, 1, &got) == RV_OK && !got;
    rv_file_close(renew_shell->owner, f);
    ok = ok && rdb_crc32(body, h.bytes) == h.crc;
    if (kind == PALETTE)
        return ok && readable(next->mode[0], 0) && readable(next->mode[1], 1);
    if (!ok || !ui_font_set_custom(body, h.bytes)) {
        rv_free(renew_shell->owner, body);
        return 0;
    }
    next->font = body;
    next->bytes = h.bytes;
    return 1;
}

void style_open(void)
{
    selected.version = 1;
    if (!cfw_disk_idle()) return;
    struct { struct choices value; uint8_t excess; } saved;
    if (rv_setting_read(renew_shell->owner, KEY_STYLE, &saved, sizeof saved) != sizeof saved.value ||
        saved.value.version != selected.version) return;
    for (int i = PALETTE; i <= FONT; ++i) {
        const char *name = saved.value.file[i];
        if (valid_name(i, name) && load(&active, i, name))
            memcpy(selected.file[i], name, strlen(name) + 1);
    }
}

static void release_list(void)
{
    if (list) rv_free(renew_shell->owner, list);
    list = NULL;
    count = 0;
}

static void release_assets(void)
{
    if (active.font) {
        ui_font_set_custom(NULL, 0);
        rv_free(renew_shell->owner, active.font);
    }
    active = (struct assets){0};
}

void style_close(void)
{
    release_list();
    release_assets();
    selected = (struct choices){0};
}

static int save(const struct choices *next)
{
    if (rv_setting_write(renew_shell->owner, KEY_STYLE, RV_SETTING_TYPE_BLOB, next, sizeof *next) != RV_OK)
        return 0;
    selected = *next;
    return 1;
}

static int choose(int kind, const char *name)
{
    struct assets next = active;
    struct choices prefs = selected;
    memset(prefs.file[kind], 0, sizeof(filename));
    if (name) {
        if (!load(&next, kind, name)) return 0;
        memcpy(prefs.file[kind], name, strlen(name) + 1);
    } else if (kind == FONT) {
        ui_font_set_custom(NULL, 0);
        next.font = NULL;
        next.bytes = 0;
    }
    /* Keep the previous validated blob alive until both the renderer and
     * settings store accept the replacement. */
    if (!save(&prefs)) {
        if (kind == FONT) {
            ui_font_set_custom(active.font, active.bytes);
            rv_free(renew_shell->owner, next.font);
        }
        return 0;
    }
    if (kind == FONT) rv_free(renew_shell->owner, active.font);
    active = next;
    return 1;
}

void style_reset_palette(void)
{
    if (selected.file[PALETTE][0]) choose(PALETTE, NULL);
}

void style_reset(void)
{
    const struct choices empty = {.version = 1};
    if (save(&empty)) release_assets();
}

static void collect(const char *name, int folder, void *arg)
{
    (void)arg;
    if (folder || count == MAX_FILES || !valid_name(page, name)) return;
    int i = count;
    while (i && rdb_strcasecmp_utf8(list[i - 1], name) > 0) --i;
    memmove(list + i + 1, list + i, (count - i) * sizeof(filename));
    memcpy(list[i], name, strlen(name) + 1);
    ++count;
}

static const char *display_name(const char *name)
{
    static filename stem;
    if (!*name) return ui_tr("Built-in");
    size_t n = strlen(name) - 4;
    memcpy(stem, name, n);
    stem[n] = 0;
    return stem;
}

static void root(struct rv_panel *p, int row)
{
    release_list();
    page = ROOT;
    *p = (struct rv_panel){.count = ROOT, .selected = row, .meter = -1};
}

int panel_style(struct rv_panel *p, int event, int arg)
{
    static const char *const labels[] = {"Palette", "Font", "How to Import"};
    static const char *const help[] = {
        "Create palettes (.rnp) and fonts (.rnf) with tools/build_renew_style.py.",
        "Copy up to 32 of each to this folder on your iPod, then eject:",
        "/RenewOS/Data/Styles/",
        "High Contrast uses built-in colors. Choosing a preset or accent replaces your custom palette."
    };
    if (event == RV_PANEL_OPEN) {
        root(p, 0);
    } else if (event == RV_PANEL_DISPOSE) {
        release_list();
    } else if (event == RV_PANEL_BACK) {
        if (page == ROOT) return RV_PANEL_CLOSE;
        root(p, page);
    } else if (event == RV_PANEL_ROW) {
        p->value = NULL;
        if (page == ROOT) {
            p->label = ui_tr(labels[arg]);
            if (arg != HELP) p->value = display_name(selected.file[arg]);
        } else if (page == HELP) {
            p->label = ui_tr(help[arg]);
        } else {
            const char *name = arg ? list[arg - 1] : "";
            p->label = display_name(name);
            if (!rdb_strcasecmp_utf8(selected.file[page], name)) p->value = "\xe2\x9c\x93";
        }
    } else if (event == RV_PANEL_SELECT && page == ROOT) {
        if (arg == HELP) {
            page = HELP;
            *p = (struct rv_panel){.count = sizeof help / sizeof *help, .flags = RV_PANEL_TEXT, .meter = -1};
        } else {
            if (!cfw_disk_idle()) return RV_PANEL_UNAVAILABLE;
            list = rv_alloc(renew_shell->owner, MAX_FILES * sizeof(filename));
            if (!list) return RV_PANEL_UNAVAILABLE;
            page = arg;
            if (rv_folder_list(renew_shell->owner, "Styles", collect, NULL) != RV_OK) {
                root(p, arg);
                return RV_PANEL_UNAVAILABLE;
            }
            *p = (struct rv_panel){.count = count + 1, .meter = -1};
            for (int i = 0; i < count; ++i)
                if (!rdb_strcasecmp_utf8(selected.file[page], list[i])) p->selected = i + 1;
        }
    } else if (event == RV_PANEL_SELECT && page != HELP) {
        if (!cfw_disk_idle() || !choose(page, arg ? list[arg - 1] : NULL))
            return RV_PANEL_UNAVAILABLE;
        root(p, page);
    }
    return RV_PANEL_OK;
}
