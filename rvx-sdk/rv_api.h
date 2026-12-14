/* SPDX-License-Identifier: GPL-3.0-only */

/* The core services an extension may call, and the structs it declares itself
 * with. The services are exports of the library `core` that every build
 * imports from by name (sdk/core.toml), so a module only pays for the ones it
 * calls, and a core export newer than the manifest's `api` links weak. The
 * structs an extension fills in (descriptor, hooks, settings, screens, rows,
 * entries) keep their layout within a major. The manifest's `api` names the
 * minor a module needs, and an older core leaves the extension off. The major
 * changes when an entry or a layout changes meaning. Apple functions are not
 * here; modules call them directly through the symbols header and linker
 * script of the OSOS build named by RV_FIRMWARE_ID. Until the first release a
 * minor may also change layouts; extensions are rebuilt against the SDK they
 * run with. */

#ifndef RV_API_H
#define RV_API_H
#include "rv_text.h"
#include "rv_panel.h"
#include "rv_shared_catalog.h"
#include <stddef.h>
#include <stdint.h>

#define RV_API_MAJOR 2
#define RV_API_MINOR 19
#define RV_API_VERSION ((RV_API_MAJOR << 16) | RV_API_MINOR)

/* A field of an Apple struct at an offset of the symbols header:
 * RV_FIELD(eq, ThreeBandEQ_preset, uint32_t). */
#define RV_FIELD(base, offset, type) (*(type *)((uint8_t *)(base) + (offset)))

/* The method of an Apple object at a vtable offset of the symbols header, as a
 * function pointer of `type`: RV_METHOD(item, MediaItem_title_method, getter). */
#define RV_METHOD(object, offset, type)                                                        \
    ((type)RV_FIELD(RV_FIELD(object, 0, void *), offset, void *))

/* Calls `function` when the core found it, else gives `fallback`, (void)0 for
 * a void function: RV_OPTIONAL(dsp_peak, 0, c, 5, rate). For an export of an
 * optional library, and for a core export newer than the manifest's api; a
 * bare call to either does not compile. */
#define RV_OPTIONAL(function, fallback, ...)                                                   \
    ((function) ? (function)(__VA_ARGS__) : (fallback))

/* Compiles a function as ARM. Needed for DSP instructions that exist only in ARM
 * state and for calls into Apple routines that return with `mov pc, lr`; the
 * call must not become a tail call, or the routine returns to the Thumb caller in
 * ARM state. */
#define RV_ARM __attribute__((target("arm"), noinline, optimize("no-optimize-sibling-calls")))

/* The loader's record of the extension; passed back to every call. */
typedef struct rv_extension_record *rv_extension_handle;

struct rv_timer;
struct rv_file;
struct rv_context;
struct rv_debug_info;     /* rv_debug.h */
struct rv_asset_provider; /* rv_theme.h */

enum rv_file_mode { RV_FILE_READ = 1, RV_FILE_WRITE = 2 };

enum rv_result {
    RV_OK,
    RV_CONFLICT,   /* a replace handler meets another handler, or the site is exclusive;
                      the music library is busy */
    RV_NO_MEMORY,
    RV_NOT_BOUND,
    RV_BAD_SITE,   /* no site with that id in this core */
    RV_BAD_ARGUMENT,
    RV_NOT_FOUND,
    RV_ALREADY_BOUND, /* the extension's handler is already at the site, or another
                         extension holds the colour roles or the asset provider */
    RV_UNSUPPORTED,   /* this core does not do that */
};

enum rv_hook_mode {
    RV_HOOK_MODE_FILTER,  /* receives `next`; may continue through rv_hook_next or short-circuit */
    RV_HOOK_MODE_REPLACE, /* exclusive; never continues */
};

/* A handler receives the Apple arguments followed by `next` (in the register
 * after the last argument for sites with at most three register arguments, as
 * the first stack argument for four), then any arguments Apple passes on the
 * stack. A site that adds a value of its own, such as the view behind a blit,
 * hands it through rv_hook_added(next). Site ids are RV_SITE_* from
 * rv_sites.h, or RV_RAW_SITE(n) for the n-th [[site]] of the extension's
 * manifest. The struct must live as long as the binding. Word sites use
 * REPLACE mode and the uint32_t word member instead of a handler. The core
 * writes the instruction directly; it is never called. A
 * word site that holds an address takes one of the module's own objects
 * through RV_HOOK_POINTER; the loader relocates it. */
#define RV_RAW_SITE(index) (0xffffff00u | (index))
struct rv_hook {
    uint32_t site;
    union {
        void *handler;
        uint32_t word;
    };
    int16_t priority; /* lower runs first */
    uint8_t mode;     /* rv_hook_mode */
    uint8_t reserved;
};

enum rv_setting_type {
    RV_SETTING_TYPE_BOOL = 1,
    RV_SETTING_TYPE_INT = 2,
    RV_SETTING_TYPE_STRING = 3,
    RV_SETTING_TYPE_BLOB = 4,
};

/* The key the core keeps in every extension's settings for its enabled flag; an
 * extension never writes it. RV_SETTING_KEY_ALL is what setting_changed
 * receives after Reset All Settings emptied the store. */
#define RV_SETTING_KEY_ENABLED 0
#define RV_SETTING_KEY_ALL 0xffff

/* A declared setting: the core applies `fallback` when the store has no record,
 * clears the record on Reset All Settings, and renders it from `label`. An
 * RV_ROW_SETTING row shows a bool as On or Off and flips it; an int with
 * `labels` shows the chosen label (nothing for a multi-choice) and steps to
 * the next one, or with `screen` opens a screen of that kind titled `label`:
 * RV_SCREEN_KIND_CHOICE (the value is the chosen index), RV_SCREEN_KIND_SLIDER
 * (a bar over the labels) or RV_SCREEN_KIND_MULTI_CHOICE (bit n of the value
 * is label n). `captions`, one per label, describe the values: a pane with
 * `caption_setting` shows the caption of the value in place of its label,
 * and a choice screen's pane the caption of the highlighted choice.
 * `label_text` and `caption_text` replace a value's label or caption at run
 * time. Texts are ids (rv_text.h, docs/translations.md); a 0 caption
 * shows the label. */
struct rv_setting {
    uint16_t key;
    uint8_t type;
    uint8_t screen; /* rv_screen_kind, 0 for no screen of its own */
    int32_t fallback;
    int32_t minimum;
    int32_t maximum;
    rv_text_id label;
    uint16_t reserved;
    const rv_text_id *labels; /* one per value; at most 32 for a multi-choice */
    uint32_t label_count;
    const rv_text_id *captions; /* one per label, or NULL; a 0 entry shows the label */
    /* Whether value `value` of a labelled setting shows, asked with only
     * ctx->self set; NULL shows every value. A hidden value has no row on the
     * choice or multi-choice screen and a stepping row skips it. Outside a
     * multi-choice, a stored value that is hidden reads as the fallback, or
     * as the first shown value when that is hidden too, on rows, panes and in
     * rv_setting_get_int. A slider shows every value. */
    int (*available)(const struct rv_context *ctx, uint32_t value);
    /* The label or caption of value `value` as it is now; NULL keeps the
     * declared one. Asked with only ctx->self set whenever a row, pane or
     * screen shows the value: rows and a slider for the label, a pane with
     * caption_setting and a choice screen's pane for the caption. */
    const char *(*label_text)(const struct rv_context *ctx, uint32_t value);
    const char *(*caption_text)(const struct rv_context *ctx, uint32_t value);
};

enum rv_row_kind {
    RV_ROW_KIND_PUSH,    /* opens `screen` */
    RV_ROW_KIND_ACTION,  /* calls `action` */
    RV_ROW_KIND_SETTING, /* the bool or int setting `key`: shows its value; flips a bool, opens
                            the screen of an int with labels and a screen kind, steps one
                            without to its next label */
    RV_ROW_KIND_INFO,    /* shows `label` or `text`; does nothing when chosen */
    RV_ROW_KIND_STOCK,   /* a stock Settings row `stock` moved into a list screen of the main
                            module while the extension runs, with Apple's title, behaviour
                            and pane. `label` 0 */
};

/* What every UI callback receives: where it runs. `controller` is the Apple
 * controller of the screen or menu, for Apple calls. `arg` is what rv_ui_push
 * passed for this screen, NULL for a screen a row opened. In a context menu's
 * action, `item` is the MediaItem (struct MediaItem of the symbols header) of
 * the song, episode, audiobook or video the menu opened on, NULL for an album
 * or artist, `row` the model row the menu opened on (-1 for an album or
 * artist list's "All" row) and `list` the controller of the list it opened on
 * (NULL for Now Playing). A screen the menu's row or action opens keeps all
 * three for every callback until it closed, and so does a screen opened above
 * it; elsewhere `item` and `list` are NULL and `row` -1. A row that opens a screen from a
 * context menu follows the menu with no frame of the screen underneath. Valid
 * during the callback only. */
struct rv_context {
    rv_extension_handle self;
    void *controller;
    void *arg;
    const void *item;
    int32_t row;
    void *list;
};

/* One row of a list screen or an entry in a menu. `text`, when set, gives the
 * label each time the row is drawn, for a value that changes; `label` still
 * names the row and is what a context menu shows. */
struct rv_row {
    rv_text_id label;
    uint8_t kind;
    uint8_t reserved;
    uint16_t key;
    uint16_t reserved2;
    union {
        const char *screen;
        uint32_t stock; /* an RV_SETTINGS_* anchor of rv_menus.h */
    };
    void (*action)(const struct rv_context *ctx);
    const char *(*text)(const struct rv_context *ctx);
    /* A name other extensions anchor their hosted rows on (rv_menu_entry
     * host_after); NULL for a row none can follow. */
    const char *id;
};

/* A row of a screen's long-press menu. `available` is asked each time the menu
 * opens; 0 leaves the row out, NULL always shows it. Its callbacks and the
 * row's get ctx->row, the row highlighted when the menu opened: on a list its
 * index in `rows`, -1 on a hosted row. */
struct rv_context_row {
    struct rv_row row;
    int (*available)(const struct rv_context *ctx);
};

enum rv_screen_kind {
    RV_SCREEN_KIND_LIST,         /* rows from `list` */
    RV_SCREEN_KIND_CHOICE,       /* one checkmark among `choice.labels`; stores the index in
                               the int setting `choice.key` and pops */
    RV_SCREEN_KIND_SLIDER,       /* a bar over `choice.labels`; wheel and Previous/Next change
                               the int setting `choice.key` */
    RV_SCREEN_KIND_TEXT,         /* the paragraphs of `text` */
    RV_SCREEN_KIND_CANVAS,       /* the extension draws and reads input */
    RV_SCREEN_KIND_DYNAMIC_LIST, /* rows from callbacks, for data known only at run time */
    RV_SCREEN_KIND_MULTI_CHOICE, /* a checkmark per label; bit n of the int setting `choice.key`
                               is label n (at most 32), Select flips it */
    RV_SCREEN_KIND_STOCK,        /* one of Apple's screens, `stock.screen`, under the
                               extension's title; Apple's controller and bindings */
    RV_SCREEN_KIND_DIALOG,       /* a question over `dialog.buttons`, as the stock EU Volume
                               Limit question */
    RV_SCREEN_KIND_PROGRESS,     /* work in progress: the sync spinner, `progress.message`
                               and an optional bar, as the stock disk-mode screen */
};

/* The stock screens an extension may show under a title of its own. */
enum rv_stock_screen {
    RV_STOCK_SCREEN_GAMES = 1, /* the Games list, over the games service's list */
};

/* How a list screen (list, choice, multi-choice, dynamic list) is laid out.
 * Left at AUTO it follows the screen it opens from: split under Settings or a
 * split list, full width elsewhere, as the stock menus do. */
enum rv_layout {
    RV_LAYOUT_AUTO,
    RV_LAYOUT_FULL,  /* the list over the whole screen */
    RV_LAYOUT_SPLIT, /* the list on the left, the Settings preview pane on the right */
};

/* How a slider or canvas screen opens. */
enum rv_transition {
    RV_TRANSITION_SLIDE,     /* slides in from the right, as Settings > About */
    RV_TRANSITION_FROM_PANE, /* opened from a split list, it starts where the preview pane is
                             and slides into place, as Extras > Stopwatch; from anywhere
                             else as RV_TRANSITION_SLIDE. The whole screen moves, so this
                             suits a screen whose picture continues what the pane showed.
                             It closes as Settings > About does */
    RV_TRANSITION_REVEAL,    /* the screen it opens over slides away to the left and reveals it,
                             as Music > Cover Flow opens. The title bar drops in when the
                             slide ends. On close the screen below slides back over it.
                             This works over the Main, Music and Videos menus. Over any
                             other screen it opens as RV_TRANSITION_SLIDE */
};

/* A bitmap asset of the extension by name, from a PNG in manifest.toml:
 * `.bitmap = RV_BITMAP("eq-icon")`. A menu pane's bitmap is an asset with
 * `kind = "icon"`, a 78 x 121 coverage mask the system draws in its own colour
 * like the stock Settings icons, or `kind = "picture"`, a colour picture of one
 * of the pane sizes; its badge is a `kind = "badge"` asset. A status
 * indicator's icon is a `kind = "indicator"` mask. The core decodes only the
 * ones shown. */
struct rv_bitmap {
    const char *asset;
};
#define RV_BITMAP(name) (&(const struct rv_bitmap){.asset = (name)})

/* Drawing, for canvas screens. Coordinates count from the top left of the
 * canvas, below the title bar; the canvas is clipped for the extension. */
struct rv_rect {
    int16_t x, y, width, height;
};

typedef uint32_t rv_color; /* 0xAARRGGBB */

/* The stock colours of the list screens; a theme may change what a role is. */
enum rv_color_role {
    RV_COLOR_BACKGROUND,
    RV_COLOR_TEXT,
    RV_COLOR_HIGHLIGHT,      /* the selected row */
    RV_COLOR_HIGHLIGHT_TEXT, /* text on the selected row */
    RV_COLOR_DIM,            /* secondary text, such as a row's detail */
    RV_COLOR_PARAGRAPH,      /* the text of a text page */
    RV_COLOR_ACCENT_TEXT,    /* the highlight's colour as text, such as the Search box's caret */
    /* The selection bar rv_gfx_bar draws: its top line, the gradient from
     * `start` at the top to `end` at the bottom, and its bottom line. */
    RV_COLOR_SELECTION_TOP_LINE,
    RV_COLOR_SELECTION_START,
    RV_COLOR_SELECTION_END,
    RV_COLOR_SELECTION_BOTTOM_LINE,
    RV_COLOR_FILL,        /* faint fills and grid lines, such as a bar's groove */
    RV_COLOR_SEPARATOR,   /* lines between cells */
    RV_COLOR_ACCENT_WASH, /* the background tinted toward the accent: a selected cell */
    RV_COLOR_ROLE_COUNT,
};

/* What a canvas shows behind its drawing. The core paints it over the whole
 * screen, the strip behind the title bar too, and paints it again under each
 * draw. Build one with RV_BACKGROUND_ROLE, RV_BACKGROUND_BITMAP or
 * RV_BACKGROUND_ABOUT (rv_ui.h). */
enum rv_background_kind {
    RV_BACKGROUND_KIND_ROLE,   /* colour role `role` */
    RV_BACKGROUND_KIND_BITMAP, /* `bitmap` with its top left at the screen's, on
                                  RV_COLOR_BACKGROUND */
    RV_BACKGROUND_KIND_ABOUT,  /* the background of Settings > About, under
                                  rv_gfx_about_top */
};
struct rv_background {
    uint8_t kind; /* rv_background_kind */
    uint8_t role; /* rv_color_role, RV_BACKGROUND_KIND_ROLE only */
    uint8_t reserved[2];
    const struct rv_bitmap *bitmap; /* RV_BACKGROUND_KIND_BITMAP only */
};

/* The stock fonts: the title bar's, the text pages' and the preview pane's
 * large caption. */
enum rv_font { RV_FONT_TITLE, RV_FONT_TEXT, RV_FONT_LARGE, RV_FONT_COUNT };

/* Where rv_gfx_text_in puts the text across its rectangle. */
enum rv_align { RV_ALIGN_LEFT = -1, RV_ALIGN_CENTER, RV_ALIGN_RIGHT };

/* The height of a row drawn by rv_gfx_row, as the stock list rows. */
#define RV_GFX_ROW_HEIGHT 25
/* The `y` of rv_gfx_about_top where Settings > About has its band. */
#define RV_GFX_ABOUT_TOP_Y 41

/* What a canvas draws with, inside its draw callback: the drawing exports
 * below act on the canvas being drawn. Outside a draw callback they draw
 * nothing. rv_gfx_measure and rv_gfx_line_height return 0 there.
 * rv_gfx_paragraph returns `y` there. rv_gfx_clip returns an empty rect
 * there. rv_gfx_color, rv_gfx_mix, rv_gfx_stock_text and rv_gfx_stock_tint
 * work anywhere. */
rv_color (rv_gfx_color)(uint8_t role);
/* Each channel of `from` moved toward `to` by weight/255, rounded to
 * nearest; opaque. For the greys and tints between two roles. */
rv_color (rv_gfx_mix)(rv_color from, rv_color to, uint8_t weight);
/* The colour a stock label drawn in `c` takes in the current look. `c`'s
 * alpha stays. For text in a fixed stock colour, such as white on the About
 * band. */
rv_color (rv_gfx_stock_text)(rv_color c);
/* The colour a stock icon mask tinted `c` takes in the current look while it
 * is not highlighted, such as the Settings menu icons. `c`'s alpha stays. */
rv_color (rv_gfx_stock_tint)(rv_color c);
/* A rectangle in `color`; an alpha below 0xff blends it over what is there. */
void (rv_gfx_fill)(const struct rv_rect *rect, rv_color color);
/* The stock selection bar across `rect`: the RV_COLOR_SELECTION_* top line, the
 * gradient and the bottom line; under three rows, the gradient alone. */
void (rv_gfx_bar)(const struct rv_rect *rect);
/* `y` is the top of the text line. */
void (rv_gfx_text)(int x, int y, uint8_t font, rv_color color, const char *utf8);
/* `utf8` on one line in `rect`: vertically centred, across it by `align`
 * (rv_align). Nothing is clipped to the rectangle. */
void (rv_gfx_text_in)(const struct rv_rect *rect, uint8_t font, rv_color color, const char *utf8,
                      int8_t align);
int (rv_gfx_measure)(uint8_t font, const char *utf8); /* width in pixels */
int (rv_gfx_line_height)(uint8_t font);
/* `utf8` wrapped at spaces to `width` from (x, y), at most `lines` lines;
 * returns the y below the last. */
int (rv_gfx_paragraph)(int x, int y, int width, uint8_t font, rv_color color, const char *utf8,
                       uint32_t lines);
/* A bitmap asset with its top left at (x, y); nothing when it is missing.
 * The core decodes it on first use and keeps it until the canvas closes. */
void (rv_gfx_bitmap)(int x, int y, const struct rv_bitmap *bitmap);
/* A BMap the extension made or holds itself. */
void (rv_gfx_bmap)(int x, int y, const void *bmap);
/* The top `rows` of a BMap at (x, y); a coverage mask draws in `tint`. */
void (rv_gfx_bmap_rows)(int x, int y, const void *bmap, int rows, rv_color tint);
/* rv_gfx_bmap_rows for a picture that fades, at `alpha`/255 of its opacity;
 * a coverage mask draws nothing. */
void (rv_gfx_bmap_rows_blend)(int x, int y, const void *bmap, int rows, uint8_t alpha);
/* A BMap repeated across `width` columns from (x, y), the last copy cut to fit. */
void (rv_gfx_bmap_tile)(int x, int y, int width, const void *bmap);
/* A list row RV_GFX_ROW_HEIGHT tall at `y` across `width`: the label left,
 * `value` (may be NULL) right, on the stock highlight when `highlighted`. */
void (rv_gfx_row)(int y, int width, const char *label, const char *value, int highlighted);
/* The top of Settings > About, on RV_BACKGROUND_ABOUT: its band, 39 rows
 * from `y` across the canvas, `icon` (a menu bitmap of the extension, NULL for
 * none) on the box of the Settings icons centred on the band, and `left` and
 * `right` centred in the stock frames on either side of it. The band, the
 * background, the labels and a mask icon follow the theme. */
void (rv_gfx_about_top)(int y, int width, const char *left, const char *right,
                        const struct rv_bitmap *icon);
/* The part of the canvas this draw covers, in canvas coordinates: the
 * whole canvas, or what rv_ui_invalidate asked for cut to it. Drawing
 * outside it is clipped away, so a canvas may skip it. */
const struct rv_rect *(rv_gfx_clip)(void);

/* RV_INPUT_HOLD: the hold switch moved; `delta` is 1 when it locked, 0 when it
 * unlocked. What the input callback returns for it is ignored.
 * RV_INPUT_LONG_PRESS: `button` has been held for about a second; it comes once,
 * and no release follows it. Menu goes to the system unless menu_hold is set.
 * RV_INPUT_MOTION: opt-in signed click-wheel movement before list acceleration.
 * Consume it to handle the gesture, or return 0 to request normal wheel steps. */
enum rv_input_kind {
    RV_INPUT_WHEEL, RV_INPUT_PRESS, RV_INPUT_RELEASE, RV_INPUT_HOLD, RV_INPUT_LONG_PRESS,
    RV_INPUT_MOTION
};
enum rv_button { RV_BUTTON_CENTER, RV_BUTTON_MENU, RV_BUTTON_PREVIOUS, RV_BUTTON_NEXT, RV_BUTTON_PLAY };

struct rv_input {
    uint8_t kind;
    uint8_t button; /* rv_button for presses and releases */
    int16_t delta;  /* wheel steps, signed */
};

/* Where a dynamic list row shows its detail. */
enum rv_detail {
    RV_DETAIL_BESIDE,        /* on the right of the label, as a setting's value */
    RV_DETAIL_BELOW,         /* a second line under the label */
    RV_DETAIL_BELOW_SUBMENU, /* a second line, and the row shows it opens a screen */
};

/* A stock status symbol at the trailing edge of a dynamic-list row. */
enum rv_row_status {
    RV_ROW_STATUS_NONE,
    RV_ROW_STATUS_PLAYING,
};

/* What a pane shows while a row is highlighted: a caption and a bitmap, or
 * from the callbacks as they are now. An entry's pane is the menu's pane
 * (docs/sdk/menus.md); a list screen's per-row pane is the Settings preview
 * pane beside it, a caption line and an icon on the system's box, or without
 * the box for a row without a bitmap or with `plain_icon`. */
struct rv_pane {
    rv_text_id caption;
    uint16_t reserved;
    const struct rv_bitmap *bitmap;
    const char *(*caption_text)(const struct rv_context *ctx);
    const struct rv_bitmap *(*bitmap_for)(const struct rv_context *ctx);
    uint8_t plain_icon; /* 1 shows the bitmap without the system's box */
    /* With neither caption_text nor caption, the key of a declared setting
     * whose value the caption shows: its label, or On or Off for a bool or an
     * unlabelled int, following the setting when it changes. */
    uint16_t caption_setting;
};

/* The parts of a menu pane only some shapes have, each static or computed:
 * the line over the 130 x 128 picture, the number in large digits under it,
 * and the 20 x 16 badge (`kind = "badge"`) before the 146 x 110 pane's
 * caption. A NULL result of line_text or number_text shows `line` or
 * `number`. */
struct rv_pane_extra {
    rv_text_id line;
    rv_text_id number;
    const char *(*line_text)(const struct rv_context *ctx);
    const char *(*number_text)(const struct rv_context *ctx);
    const struct rv_bitmap *badge;
    const struct rv_bitmap *(*badge_for)(const struct rv_context *ctx);
};

/* A screen the core registers for the extension. `id` is what RV_ROW_PUSH,
 * rv_ui_push and a module's manifest trigger call it, local to the extension.
 * Texts are ids into the extension's pool (rv_text.h); the `_text` callbacks
 * beside them give a text as it is now, read whenever the screen draws it,
 * and NULL or a NULL result falls back to the id. Nothing is copied. */
struct rv_screen {
    const char *id;
    rv_text_id title;
    uint8_t kind;
    uint8_t layout;     /* rv_layout, list kinds only */
    uint8_t transition; /* rv_transition, slider and canvas only */
    uint8_t wheel_motion; /* canvas only: offer RV_INPUT_MOTION before RV_INPUT_WHEEL */
    uint8_t menu_hold;    /* canvas only: offer a held Menu to the input callback */
    uint8_t reserved;
    const char *(*title_text)(const struct rv_context *ctx);
    union {
        struct {
            const struct rv_row *rows;
            uint32_t count;
            const struct rv_pane *panes; /* one per row for the split layout, or NULL */
            /* Whether row `row` (its index in `rows`) shows, asked each time
             * the screen opens and on rv_ui_refresh; NULL shows every row. A
             * hidden row keeps its index, its pane and its id: rows hosted
             * after it take its place. */
            int (*available)(const struct rv_context *ctx, uint32_t row);
        } list;
        struct {
            uint16_t key;
            uint16_t reserved;
            const rv_text_id *labels;
            uint32_t count;
        } choice;
        struct {
            const rv_text_id *paragraphs;
            uint32_t count;
            /* Paragraph `index` as it is now, for one made at run time. */
            const char *(*paragraph_text)(const struct rv_context *ctx, uint32_t index);
        } text;
        struct {
            /* Draws the canvas, `width` by `height` pixels, over the background
             * the core painted; input returns 1 when consumed, 0 to leave the
             * key to the system. A release goes where its press went whatever
             * input returns for it. */
            void (*draw)(const struct rv_context *ctx, int width, int height);
            int (*input)(const struct rv_context *ctx, const struct rv_input *input);
            const struct rv_background *background; /* NULL: RV_COLOR_BACKGROUND */
        } canvas;
        struct {
            uint32_t (*count)(const struct rv_context *ctx);
            /* Row `index`; a detail text goes to *detail (NULL for none). */
            const char *(*row)(const struct rv_context *ctx, uint32_t index,
                               const char **detail);
            int (*select)(const struct rv_context *ctx, uint32_t index); /* 1 pops the screen */
            /* The row highlighted when the screen opens; NULL keeps the list's
             * own, which may be a row of the last list shown. */
            uint32_t (*initial)(const struct rv_context *ctx);
            uint8_t detail;                /* rv_detail: where the detail goes */
            /* NULL shows no status; normal and selected artwork follows the row. */
            enum rv_row_status (*status)(const struct rv_context *ctx, uint32_t index);
            rv_text_id empty; /* centered text while count is zero, 0 for none */
        } dynamic;
        struct {
            uint8_t screen; /* rv_stock_screen */
        } stock;
        struct {
            rv_text_id message; /* the question, in bold */
            rv_text_id detail;  /* the text under it, 0 for none */
            const rv_text_id *buttons;
            uint8_t count;   /* buttons, 1 to 3 */
            uint8_t initial; /* the button highlighted when the dialog opens */
            uint8_t reserved[2];
            const char *(*message_text)(const struct rv_context *ctx);
            const char *(*detail_text)(const struct rv_context *ctx);
            /* Select on button `index`. 1 pops the dialog; 0 leaves it up until
             * something pops it. May be NULL: Select pops. Menu pops it without
             * calling chosen. */
            int (*chosen)(const struct rv_context *ctx, uint32_t index);
        } dialog;
        struct {
            rv_text_id message; /* the large line */
            rv_text_id detail;  /* the small line under it, 0 for none; it
                                   gives way to the bar once that reports a
                                   maximum, and returns when it reports 0 */
            const char *(*message_text)(const struct rv_context *ctx);
            const char *(*detail_text)(const struct rv_context *ctx);
            /* Asked every 250 ms while the screen shows and on rv_ui_refresh: the
             * bar shows *value of *maximum. NULL shows no bar. It must not
             * push or pop a screen. */
            void (*bar)(const struct rv_context *ctx, uint32_t *value, uint32_t *maximum);
            /* Menu. 1 closes the screen; 0 leaves it up until rv_ui_pop, and 0
             * when it pushed or popped a screen itself. NULL: Menu does
             * nothing. The other buttons do nothing either way. */
            int (*cancel)(const struct rv_context *ctx);
        } progress;
    };
    /* A list in the split layout shows these in the preview pane beside the
     * title: a line of text and an icon on the system's box; 0 and NULL show
     * nothing. A choice screen's line names the highlighted choice, as
     * Settings > EQ does. */
    rv_text_id caption;
    uint16_t reserved2;
    const char *(*caption_text)(const struct rv_context *ctx);
    const struct rv_bitmap *bitmap;
    /* After the screen was pushed, and after it closed for good: for a canvas
     * after the last call of its draw callback, so what it draws with can be
     * freed there. Either may be NULL. On a core that turns extensions off
     * while it runs, closed is not called when the extension unloads under an
     * open screen; unload covers that. A screen of any other kind may still
     * get callbacks during its slide-out after closed. Those calls get a NULL
     * controller, arg, item and list, and row -1. */
    void (*opened)(const struct rv_context *ctx);
    void (*closed)(const struct rv_context *ctx);
    /* Slider and canvas screens: once the open transition has ended and
     * opened has returned, while the screen is still active. Called at most once
     * per push. With RV_TRANSITION_REVEAL the title bar starts its 90 ms drop
     * then. May be NULL. */
    void (*settled)(const struct rv_context *ctx);
    /* List and dynamic-list screens: the rows a long press of Select offers,
     * at most 16, before the system's Cancel row. */
    const struct rv_context_row *context;
    uint32_t context_count;
};

/* The menus an entry can add a row to, as bits of its `menus` (RV_MENU_BIT):
 * Main, Music, Extras, Settings and Videos, and the context menus, the ones a
 * long press of Select opens on Now Playing or on a row of a media list: songs
 * (song, playlist and Genius lists), albums, artists, podcast and iTunes U
 * episodes, audiobooks, movies, TV episodes and video playlist entries. Movies
 * and TV episodes have no stock context menu; the core opens one for the
 * extensions' rows. Every menu but album and artist hands its action the
 * item (ctx->item). */
enum rv_menu {
    RV_MENU_MAIN,
    RV_MENU_MUSIC,
    RV_MENU_EXTRAS,
    RV_MENU_SETTINGS,
    RV_MENU_VIDEOS,
    RV_MENU_NOW_PLAYING_CONTEXT,
    RV_MENU_SONG_CONTEXT,
    RV_MENU_ALBUM_CONTEXT,
    RV_MENU_ARTIST_CONTEXT,
    RV_MENU_PODCAST_EPISODE_CONTEXT,
    RV_MENU_ITUNES_U_EPISODE_CONTEXT,
    RV_MENU_AUDIOBOOK_CONTEXT,
    RV_MENU_MOVIE_CONTEXT,
    RV_MENU_TV_EPISODE_CONTEXT,
    RV_MENU_VIDEO_PLAYLIST_CONTEXT,
};
#define RV_MENU_BIT(menu) ((uint16_t)1 << (menu))

/* The stock pane a music or video item shows while its row is highlighted,
 * as the stock Music and Videos rows do: the note or the film picture with the
 * library's song or video count beneath, the artwork when Menu Covers shows it
 * and "No Music" or "No Videos" for an empty library. A Music row is a music
 * item and a Videos row a video item; a Main row says which it is in `preview`. */
enum rv_preview {
    RV_PREVIEW_NONE,
    RV_PREVIEW_MUSIC,
    RV_PREVIEW_VIDEOS,
};

/* A row the extension adds to every menu in `menus`, at least one unless
 * `host` is set. `after` is a stock row of that menu from rv_menus.h
 * (RV_SETTINGS_LEGAL), 0 for the end and the only value for several menus.
 * While the row is highlighted the menu's pane shows `pane`: under Settings
 * the label, the caption as the line below and the bitmap, an icon, on the box
 * the system draws behind stock Settings icons unless the pane's `plain_icon`
 * is set; under Main, Music, Videos and Extras the picture with the caption,
 * or without one the label, in the pane shape the picture's size picks
 * (docs/sdk/menus.md), with `extra` where the shape has room for it. A music
 * or video item (a Music or Videos row, a Main row with `preview`) with
 * neither `pane` nor `extra` shows the stock pane of its kind instead
 * (rv_preview). With `shown_by`, the key of a declared bool setting, the row
 * shows while that setting is on; under Main and Music, Settings > Main Menu
 * and Music Menu list the row and flip it. Without, the row always shows. */
struct rv_menu_entry {
    uint16_t menus;    /* RV_MENU_BIT of each rv_menu */
    uint16_t shown_by; /* a bool setting key, 0 for always shown */
    uint32_t after;
    struct rv_row row;
    const struct rv_pane *pane;
    const struct rv_pane_extra *extra;
    /* Context menus: asked each time the menu opens, with the item and row it
     * opened on; 0 leaves the row out. NULL always shows it. */
    int (*available)(const struct rv_context *ctx);
    /* Main rows only: the stock pane the row shows without a pane of its own.
     * A Music or Videos row has its menu's. */
    uint8_t preview; /* rv_preview */
    /* A hosted row: while the extension with manifest id `host` runs, the row
     * is in its main module's list screen `host_screen`, after the row whose
     * id is `host_after` (NULL: after the last row); otherwise in the menus
     * after `after`. `menus` may then be 0 (no row while the host is off) or
     * one menu. The pane and shown_by apply in both places.
     * NULL `host` for a row of the menus alone. */
    const char *host;
    const char *host_screen;
    const char *host_after;
};

/* A status indicator on Now Playing, before Apple's shuffle and repeat glyphs:
 * `text`, then `icon`. The text takes the glyphs' font. Both take the glyphs'
 * ink, so a theme reaches them. Indicators follow the extensions' load order,
 * then their list order. Those past 160 px are left out. `available` (NULL:
 * always) and `text` (NULL or a NULL result: no text) get only ctx->self set.
 * The core asks them on the UI task whenever Now Playing asks for its glyphs
 * and on rv_ui_refresh(self, NULL); they must not call rv_ui_refresh. `icon` is
 * a `kind = "indicator"` asset, a mask of at most 32 x 14. */
struct rv_indicator {
    const char *(*text)(const struct rv_context *ctx);
    const struct rv_bitmap *icon;
    int (*available)(const struct rv_context *ctx);
};

/* Returned by a module's entry; everything it points to lives as long as the
 * module is loaded. The main module's declares everything. A screen or
 * manual module's declares only its own hooks, screens and unload: the core
 * binds and registers them when it loads and drops them when it unloads, so
 * a screen module's screens, and the code they call, take no memory until one
 * of them is opened. Its screen ids are the ones its manifest entry lists. */
struct rv_descriptor {
    uint32_t size; /* sizeof(struct rv_descriptor) when built */
    const struct rv_hook *hooks;
    uint32_t hook_count;
    const struct rv_setting *settings;
    uint32_t setting_count;
    void (*unload)(void); /* before the hooks are unbound; may be NULL */
    /* After a setting changed, whether from a row, a choice or slider screen or
     * the extension's own write; RV_SETTING_KEY_ALL once the main module has
     * loaded and after Reset All Settings. UI task; may be NULL. */
    void (*setting_changed)(uint16_t key);
    const struct rv_screen *screens;
    uint32_t screen_count;
    const struct rv_menu_entry *entries;
    uint32_t entry_count;
    const struct rv_indicator *indicators;
    uint32_t indicator_count;
    /* A table of the module's own functions for the extension's other modules,
     * read with rv_module_service; may be NULL. */
    const void *service;
};

/* Core services. Each is an export of the library `core`, which rv.mk hands
 * every build: a call becomes an import the loader fills in by name when the
 * module loads. The name stands in parentheses so the guard rv.mk generates
 * for an export newer than the manifest's api (sdk/core.toml, `since`) leaves
 * the declaration alone; such an export is weak, and a bare call to it fails
 * to compile: use RV_OPTIONAL, or test it and call `(name)(...)`. The rv_
 * prefix belongs to the core and the SDK's inline helpers. UI task unless
 * said otherwise. */

/* Bind beyond the descriptor; unbind only what rv_hook_bind bound (the
 * descriptor's hooks are unbound by the loader). A handler the extension
 * already has at the site returns RV_ALREADY_BOUND and binds nothing. A
 * handler may unbind itself once its rv_hook_next has returned: the core
 * reads nothing of the hook after the call. */
int (rv_hook_bind)(rv_extension_handle self, const struct rv_hook *hook);
int (rv_hook_unbind)(rv_extension_handle self, const struct rv_hook *hook);
/* Continue a filter chain; pass 0 for the arguments the site lacks. Any
 * task. `next` is valid during the handler call only. */
uint32_t (rv_hook_next)(const void *next, uint32_t a, uint32_t b, uint32_t c, uint32_t d,
                        uint32_t e, uint32_t f);

/* A bool or int setting: its value, the declared fallback when the store
 * has none. rv_setting_set_int clamps to the declared minimum and maximum (0
 * and 1 for a bool; a multi-choice keeps only its labels' bits) and stores;
 * when the value changed it redraws the rows that show it and calls
 * setting_changed. Inside the main module's entry the declarations are
 * not known yet: no fallback, no clamp, no callback. */
int32_t (rv_setting_get_int)(rv_extension_handle self, uint16_t key);
int (rv_setting_set_int)(rv_extension_handle self, uint16_t key, int32_t value);
/* Any setting as bytes, for strings and blobs: rv_setting_read copies at most
 * `capacity` bytes and returns how many, 0 when absent; rv_setting_write
 * stores at most 255 bytes and calls setting_changed when they changed.
 * Neither applies a fallback. The core's keys are refused. */
uint32_t (rv_setting_read)(rv_extension_handle self, uint16_t key, void *out, uint32_t capacity);
int (rv_setting_write)(rv_extension_handle self, uint16_t key, uint8_t type, const void *data,
                       uint32_t bytes);
/* Writes the settings store to disk when it holds unsaved changes. */
void (rv_setting_flush)(void);
/* API 2.19. Write this extension's changes and check them by reopening the
 * records, including changes written by a prior flush. An error leaves the
 * unverified change pending. */
int (rv_setting_commit)(rv_extension_handle self);
/* API 2.19. UI task, after confirmation only. The same Reset All Settings as
 * Classic, including protected volume limits. RV_CONFLICT during disk mode.
 * The caller must present the language picker after success. */
int (rv_settings_reset_all)(void);

/* Zeroed memory from the Apple heap, counted against the extension. On a
 * core that turns extensions off while it runs, what is not freed when the
 * extension unloads is freed after its unload callbacks, so nothing outside
 * it may point there by then. */
void *(rv_alloc)(rv_extension_handle self, uint32_t bytes);
void (rv_free)(rv_extension_handle self, void *block);
/* Bytes free on the Apple heap at the call, across all its free blocks.
 * The largest single block may be smaller. Any task. */
uint32_t (rv_heap_free_bytes)(void);

/* Masks IRQ and FIQ and returns the state before; rv_irq_restore puts that
 * state back. For a handoff to an interrupt or audio handler that must not
 * see it half done, such as swapping a coefficient table; keep the masked
 * stretch to a few instructions. Any task. */
uint32_t (rv_irq_save)(void);
void (rv_irq_restore)(uint32_t state);

/* Manual-trigger modules by their index in the manifest. rv_module_load
 * returns RV_OK at once for a loaded module; rv_module_unload releases it,
 * and it unloads once no screen of it is open and its preload class does
 * not keep it (docs/sdk/modules.md). */
int (rv_module_load)(rv_extension_handle self, uint32_t module);
void (rv_module_unload)(rv_extension_handle self, uint32_t module);
/* The `service` of the module at `module` in the manifest, 0 for main, or
 * NULL while it is not loaded. Modules share no symbols, so this is how
 * one calls another: main reaches a manual module between its rv_module_load
 * and rv_module_unload, and that module reaches main's table, valid for as
 * long as the extension is loaded, from its own entry. One module owns
 * each load and unload pair. */
const void *(rv_module_service)(rv_extension_handle self, uint32_t module);
/* The `service` of the main module of the loaded extension with manifest
 * id `id`, or NULL while no such extension runs or it has none. Use it at
 * once: on a core that turns extensions off while it runs, the table goes
 * when that extension unloads. For a dependency the caller can live
 * without; a required one is a library. */
const void *(rv_extension_service)(const char *id);

/* Calls `callback(arg)` on the UI task after `ms`, and every `ms` after
 * that when `repeat` is set; NULL when the heap is full. rv_timer_stop ends
 * it; a one-shot timer ends by itself once it fired, and must not be
 * stopped after that. The core stops a module's timers before the module
 * unloads. */
struct rv_timer *(rv_timer_start)(rv_extension_handle self, uint32_t ms, int repeat,
                                  void (*callback)(void *arg), void *arg);
void (rv_timer_stop)(rv_extension_handle self, struct rv_timer *timer);

/* Screens by id, from code on the UI task: rows, timers, hooks there.
 * rv_ui_push opens one above the top screen, loading the screen's module
 * first; `arg` reaches the screen's callbacks as ctx->arg. RV_NOT_FOUND
 * for an unknown id. rv_ui_pop closes the top screen when it is the
 * extension's. */
int (rv_ui_push)(rv_extension_handle self, const char *screen, void *arg);
/* Visible extra Settings entries, excluding stock and already hosted rows.
 * UI task only. The borrowed label is NULL past the end. */
const char *(rv_ui_settings_label)(uint32_t index);
int (rv_ui_settings_panel)(rv_extension_handle self, struct rv_panel *panel, int event, int arg);
int (rv_ui_settings_visible)(uint32_t item);
/* Main (0) and Music (1) editors. Locate yields the native index or
 * RV_MENU_TOGGLE_ROW + the extension's index. Rows and labels are borrowed. */
#define RV_MENU_TOGGLE_ROW 0x40000000u
unsigned (rv_menu_visible_rows)(unsigned menu);
uint32_t (rv_menu_visible_locate)(unsigned menu, uint32_t position, uint32_t *anchor);
int (rv_menu_visible_row)(unsigned menu, unsigned row, const char **label);
void (rv_menu_toggle_row)(unsigned menu, unsigned row);
void (rv_ui_pop)(rv_extension_handle self);
/* Redraws the rows of screen `screen` whose text changed and asks a list's
 * `available` again. NULL reads every open screen of the extension again,
 * the panes that last showed a row of it (caption_text, line_text,
 * number_text, bitmap_for, badge_for and caption_setting) and its status
 * indicators. */
void (rv_ui_refresh)(rv_extension_handle self, const char *screen);
/* Highlight a dynamic-list row, clamped to its current count. If covered
 * by another screen, apply on return. An empty list has no selection. */
void (rv_ui_select)(rv_extension_handle self, const char *screen, uint32_t row);
/* Redraws the canvas on top when it is the extension's: `rect` of it, in
 * its coordinates, or the whole canvas for NULL. The draw callback runs
 * with rv_gfx_clip at the rectangle. */
void (rv_ui_invalidate)(rv_extension_handle self, const struct rv_rect *rect);
/* Redraws everything on screen, for a change that touched colours or
 * artwork the stock views already drew. */
void (rv_ui_redraw)(rv_extension_handle self);
/* How many times rv_ui_redraw has run this boot: it changes whenever the
 * colours or the stock artwork may have changed, for an extension that
 * keeps something made from them. Any task. */
uint32_t (rv_ui_redraw_count)(void);
/* The colour roles canvases draw with (rv_gfx_color), RV_COLOR_ROLE_COUNT
 * values that stay valid for as long as they are set: in the main module
 * or the heap, since the core clears them when the module holding them
 * unloads. NULL restores the stock colours. One extension at a time:
 * RV_ALREADY_BOUND while another holds them. */
int (rv_ui_set_colors)(rv_extension_handle self, const rv_color *roles);
/* The id of the stock view a view of a picture pane was copied from, for
 * a hook that tells views apart by their stock id (View_id): the 142 x 87,
 * 130 x 128, 146 x 110 and 132 x 145 panes are copies of Apple templates
 * whose views take new ids. `view` itself for every other view. */
uint32_t (rv_ui_stock_view)(uint32_t view);

/* A string resource id that resolves to a copy of `text`, for a place in
 * Apple's UI that names its text by resource id, such as a row of a table a
 * hook extends. One of the extension's 4,096 ids; the copy is freed with
 * the extension. 0 when the ids or the heap run out. */
uint32_t (rv_resource_string)(rv_extension_handle self, const char *text);
/* A bitmap resource id that resolves to a copy of the BMap `bmap`, for a
 * place in Apple's UI that names its bitmap by resource id, such as a
 * bitmap view's property. One of the extension's 4,096 ids; the copy is
 * freed with the extension. 0 for a partial BMap or when the ids or the
 * heap run out. */
uint32_t (rv_resource_bmap)(rv_extension_handle self, const void *bmap);
/* Stores the BMap `bmap` behind `id`, an id rv_resource_bmap returned to this
 * extension. One of the same size is copied over the old copy in place,
 * and the views on it draw the new pixels when they next redraw; one of
 * another size replaces the copy, so no view may show `id` until the call
 * returns. 1 when stored; 0 for a partial BMap, another extension's id or
 * when the heap runs out. */
int (rv_resource_bmap_update)(rv_extension_handle self, uint32_t id, const void *bmap);

/* Assets from manifest.toml by name. rv_asset_load returns the decoded asset
 * in a block from rv_alloc, *bytes its size, or NULL when it is missing,
 * damaged or does not fit; free it with rv_free. A preloaded asset is copied
 * from RAM. rv_asset_read copies up to `bytes` from `offset` of an asset
 * stored raw (compress = false), *got the count; RV_BAD_ARGUMENT for a
 * compressed one, RV_NOT_FOUND when it is missing or unreadable. */
void *(rv_asset_load)(rv_extension_handle self, const char *name, uint32_t *bytes);
int (rv_asset_read)(rv_extension_handle self, const char *name, uint32_t offset, void *out,
                    uint32_t bytes, uint32_t *got);
/* An asset stored raw (compress = false) as a file handle for rv_file_read,
 * rv_file_seek and rv_file_close, with offsets from the asset's start, for
 * streaming through it without reopening the extension's file on every
 * read as rv_asset_read does. RV_BAD_ARGUMENT for a compressed asset or one
 * whose preload is not never (rv_asset_load, rv_asset_read), RV_NOT_FOUND
 * when it is missing or unreadable. */
int (rv_asset_open)(rv_extension_handle self, const char *name, struct rv_file **file);
/* Before the core decodes a bitmap asset for a Settings pane or a canvas
 * it asks `provider` (rv_theme.h; any function may be NULL, and a
 * replacement needs replacement and replacement_read) for a replacement,
 * and offers what it decoded itself for adjustment. The table and its
 * functions live in the main module or the heap: the core releases the
 * provider when the module or block holding the table goes.
 * A replacement is counted to the holder's memory. One extension at a
 * time: RV_ALREADY_BOUND while another holds it; NULL releases. Setting
 * or releasing it decodes the bitmaps on screen again. */
int (rv_asset_set_provider)(rv_extension_handle self, const struct rv_asset_provider *provider);

/* Files in the extension's data folder, /RenewOS/Data/Extensions/<id>/.
 * `name` is a path inside it ("presets/rock.bin") without "..". rv_file_open
 * with RV_FILE_WRITE creates the folders above it and a missing file; to
 * replace a file, delete it first. rv_file_read sets *got, short at the end.
 * rv_folder_list calls `each` for every entry of a folder ("" for the data
 * folder), nothing when it is missing. On a core that turns extensions off
 * while it runs, the core closes what is still open when the extension
 * unloads. RV_BAD_ARGUMENT for a bad name or handle,
 * RV_NOT_FOUND when the file layer refuses. */
int (rv_file_open)(rv_extension_handle self, const char *name, enum rv_file_mode mode,
                   struct rv_file **file);
int (rv_file_read)(rv_extension_handle self, struct rv_file *file, void *out, uint32_t bytes,
                   uint32_t *got);
int (rv_file_write)(rv_extension_handle self, struct rv_file *file, const void *data,
                    uint32_t bytes);
int (rv_file_seek)(rv_extension_handle self, struct rv_file *file, uint32_t offset);
void (rv_file_close)(rv_extension_handle self, struct rv_file *file);
int (rv_file_delete)(rv_extension_handle self, const char *name);
int (rv_folder_list)(rv_extension_handle self, const char *name,
                     void (*each)(const char *entry, int is_folder, void *arg), void *arg);
/* Files of the content folders the manifest names under /RenewOS/
 * (`content = "Themes"`): what a listener copies onto the iPod for the
 * extension to find. `name` starts with the folder ("Themes/example.rvt");
 * rv_content_open opens for reading, and rv_file_read, rv_file_seek and
 * rv_file_close work on the handle, closed on unload like a data file.
 * rv_content_list is rv_folder_list for a folder there ("Themes" for the
 * folder itself). A folder has one owner: an extension naming one another
 * holds does not load. RV_BAD_ARGUMENT for a bad name or a folder the
 * manifest does not name, RV_NOT_FOUND when the file layer refuses. */
int (rv_content_open)(rv_extension_handle self, const char *name, struct rv_file **file);
int (rv_content_list)(rv_extension_handle self, const char *name,
                      void (*each)(const char *entry, int is_folder, void *arg), void *arg);
/* The booted firmware image, /RenewOS/Firmware/renewos.bin, open for reading
 * as a handle for rv_file_read, rv_file_seek and rv_file_close, closed on
 * unload like a data file: where a theme reads the stock artwork from.
 * RV_NOT_FOUND when the file layer refuses. */
int (rv_firmware_open)(rv_extension_handle self, struct rv_file **file);

/* Text into `out`, NUL-terminated within `capacity`; the length. A number
 * with thousands separators ("12,345"); bytes as KB or MB with one decimal
 * ("6.0 KB"). Any task. */
uint32_t (rv_format_number)(char *out, uint32_t capacity, uint32_t value);
uint32_t (rv_format_size)(char *out, uint32_t capacity, uint32_t bytes);
/* The text of `id` in the iPod's language (rv_text.h, docs/translations.md):
 * a key of the extension's translations/en.toml, or a stock word of the
 * core's. "" for 0 and for an id the pool lacks. The pointer stays valid
 * while the extension is loaded, across language switches; a switch leaves it
 * on the old language and a new call gives the new one. Any task. */
const char *(rv_text)(rv_extension_handle self, rv_text_id id);
/* The iPod's locale as Apple names it, such as "en_US" or "de_DE", or the
 * tag of rv_language_set. Any task. */
const char *(rv_text_locale)(void);
/* A language Apple lacks: `tag`, such as "uk_UA" (2 to 7 characters),
 * replaces the iPod's locale, so the core and every extension read the pools
 * of that tag, then its language, then English. Apple's language preference
 * stays as stored. A NULL tag returns to Apple's language. On a core that
 * unloads extensions, the tag ends when the extension unloads. RV_CONFLICT
 * while another extension holds a tag, RV_BAD_ARGUMENT for a bad tag.
 * RV_NO_MEMORY or RV_NOT_FOUND leaves the owner, locale and text pools
 * unchanged. UI task. */
int (rv_language_set)(rv_extension_handle self, const char *tag);

/* Apple's music reload, as after disk mode: playback stops, the core's
 * loading screen, titled with the extension's name, shows the load's
 * progress, and the load ends on the main menu. RV_OK when it started;
 * RV_CONFLICT while a sync, disk mode or a load is in progress;
 * RV_NO_MEMORY when the loading screen cannot open. */
int (rv_media_library_reload)(rv_extension_handle self);
/* Opens the core's dialog "Reload the music library?" with `title` and
 * `detail` (NULL for none) and the buttons Reload and Later, Later
 * highlighted. Reload runs the reload, whose loading screen opens above
 * the dialog under `title` and the load's finish pops both. Later calls
 * `later(arg)` (may be NULL), which must not push or pop a screen, and
 * closes the dialog; Menu closes it without calling `later`. The strings
 * stay the caller's and must live until the dialog closes; when the module
 * or heap block holding them goes the dialog forgets them, and closes when
 * it is on top. RV_OK; RV_CONFLICT while the dialog is open or the
 * library is busy; RV_NO_MEMORY when it cannot open; RV_BAD_ARGUMENT
 * without `title`. */
int (rv_media_library_reload_offer)(rv_extension_handle self, const char *title,
                                    const char *detail, void (*later)(void *arg), void *arg);

/* Kept for the emulator; nothing on the device shows it. Any task. */
void (rv_log)(const char *text);
/* Where the core's state is in memory, for a debugger (rv_debug.h). May
 * return NULL on a core without a debugger record. */
const struct rv_debug_info *(rv_debug_info)(void);

/* Stops `*timer` when it runs and clears it; for a timer the extension keeps. */
static inline void rv_timer_cancel(rv_extension_handle self, struct rv_timer **timer)
{
    if (*timer)
        rv_timer_stop(self, *timer);
    *timer = NULL;
}

/* The value a site adds after Apple's arguments, on a site whose table row
 * names one: the view behind an artwork blit, the entry an artist or album
 * filter compare judges. Readable during the whole handler call. Pass nothing
 * of it to rv_hook_next. Meaningless on other sites. */
static inline uint32_t rv_hook_added(const void *next)
{
    return ((const uint32_t *)next)[1];
}

/* Every module exports this as rv_module_entry. The main module returns its
 * descriptor; another module may return NULL when it declares nothing. */
typedef const struct rv_descriptor *(*rv_module_entry_fn)(rv_extension_handle self);

#endif
