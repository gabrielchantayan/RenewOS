/* SPDX-License-Identifier: GPL-3.0-only */
#pragma once
#include "internal.h"

struct context {
    Pkg *self;
    void *controller, *arg;
    const void *item;
    int32_t row;
    void *list;
};

/* Texts are ids into the owner's pool (text.c); the _text callbacks beside
 * them give the text as it is now. */
struct row {
    uint16_t label;
    uint8_t kind, reserved;
    uint16_t key, reserved2;

    union {
        const char *screen;
        u32 stock;
    };

    void (*action)(const struct context *);
    const char *(*text)(const struct context *);
    const char *id;
};

struct context_row {
    struct row row;
    int (*available)(const struct context *);
};
struct bitmap;

struct pane {
    uint16_t label, reserved;
    const struct bitmap *bitmap;
    const char *(*text)(const struct context *);
    const struct bitmap *(*image)(const struct context *);
    uint8_t plain;
    uint16_t caption;
};

struct pane_extra {
    uint16_t line, number;
    const char *(*line_text)(const struct context *);
    const char *(*number_text)(const struct context *);
    const struct bitmap *badge;
    const struct bitmap *(*image)(const struct context *);
};

struct menu_entry {
    uint16_t menus, shown;
    u32 after;
    struct row row;
    const struct pane *pane;
    const struct pane_extra *extra;
    int (*available)(const struct context *);
    uint8_t preview;
    const char *host, *host_screen, *host_after;
};

struct input {
    uint8_t kind, button;
    int16_t delta;
};

struct rect {
    int16_t x, y, w, h;
};

struct bitmap {
    const char *name;
};

struct background {
    uint8_t kind, role, reserved[2];
    const struct bitmap *bitmap;
};

struct screen {
    const char *id;
    uint16_t title;
    uint8_t kind, layout, transition, wheel_motion, menu_hold, reserved;
    const char *(*title_text)(const struct context *);

    union {
        struct {
            const struct row *rows;
            u32 count;
            const struct pane *panes;
            int (*available)(const struct context *, u32);
        } list;

        struct {
            uint16_t key, reserved;
            const uint16_t *labels;
            u32 count;
        } choice;

        struct {
            const uint16_t *lines;
            u32 count;
            const char *(*line_text)(const struct context *, u32);
        } text;

        struct {
            void (*draw)(const struct context *, int, int);
            int (*input)(const struct context *, const struct input *);
            const struct background *background;
        } canvas;

        struct {
            u32 (*count)(const struct context *);
            const char *(*row)(const struct context *, u32, const char **);
            int (*select)(const struct context *, u32);
            u32 (*initial)(const struct context *);
            uint8_t detail;
            int (*status)(const struct context *, u32);
            uint16_t empty;
        } dynamic;

        struct {
            uint8_t screen;
        } stock;

        struct {
            uint16_t message, detail;
            const uint16_t *buttons;
            uint8_t count, initial, reserved[2];
            const char *(*message_text)(const struct context *);
            const char *(*detail_text)(const struct context *);
            int (*chosen)(const struct context *, u32);
        } dialog;

        struct {
            uint16_t message, detail;
            const char *(*message_text)(const struct context *);
            const char *(*detail_text)(const struct context *);
            void (*bar)(const struct context *, u32 *, u32 *);
            int (*cancel)(const struct context *);
        } progress;
    };

    uint16_t caption, reserved2;
    const char *(*caption_text)(const struct context *);
    const struct bitmap *bitmap;
    void (*opened)(const struct context *), (*closed)(const struct context *);
    void (*settled)(const struct context *);
    const struct context_row *context_rows;
    u32 context_count;
};

struct frame {
    struct frame *parent;
    struct context ctx;
    const struct screen *screen;
    struct screen setting_screen;
    u32 selected, module;
    u32 reveal_layout; /* full layout after a reveal, zero for an ordinary push */
    u32 media_item[6];
    struct core_screen *native;
    char (*context_actions)[11];
    int32_t range[3];
    void *view; /* the canvas's view below the title bar */
    struct cached_bitmap *bitmaps;
    uintptr_t *stock_methods;
    const uintptr_t *native_methods;
    int split;
    uint8_t push_wait;      /* outstanding push milestones for a slider or canvas */
    uint8_t leaving;        /* popped: its controller is deactivated until destroyed */
    uint8_t select_pending; /* ui_select while covered: `selected` on the next show */
    uint8_t bar_layout;     /* a progress screen on its bar layout */
    uint8_t retiring;       /* closing: grace ticks left before it is freed */
};
extern struct frame *rvx_top;
/* Frames whose controller was destroyed, newest first through `parent`, kept
 * until rvx_retire_frames frees them. */
extern struct frame *rvx_closing;
/* The canvas frame whose draw callback runs, NULL outside it. */
extern struct frame *rvx_drawing;
/* One grace tick for the closing frames: frees those whose ticks ran out and
 * releases a screen module that no open or closing frame shows. Returns
 * whether any is left. */
int rvx_retire_frames(void);
/* Arms the grace timer that retires closing frames and stopped extension
 * timers. */
void rvx_retire_later(void);
/* Whether an open or closing frame shows a screen of the module. */
int rvx_module_open(const Pkg *, u32 module);
extern void *rvx_bank;
/* NavigatorAction_PopToScreen filter: a pop to the Settings menu ends on the
 * newest open list holding a moved Settings row. */
u32 rvx_pop_to_screen(u32 screen, u32 push_history, u32 skip_history, const void *next);
void rvx_register_controller(void);
void rvx_copy_view_methods(uintptr_t *dest, unsigned count);
struct frame *rvx_shown(void);

/* The screen's height and the title bar's across its top, which a canvas's
 * drawing starts below. */
enum { RVX_SCREEN_HEIGHT = 240, RVX_TITLE_BAR = 20 };
/* Makes `context`, bound to the canvas view, the one the rv_gfx_ exports draw
 * into, with `bounds` {top, left, bottom, right} as the canvas origin;
 * rvx_end_draw leaves them drawing nothing. */
void rvx_begin_draw(void *context, const int32_t *bounds);
void rvx_end_draw(void);
/* Paints the background rvx_drawing's screen declares over the view bound by
 * rvx_begin_draw, whose top lies `screen_y` px below the screen's. */
void rvx_paint_background(int screen_y);
int rvx_prepare_native(struct frame *, u32 *screen, u32 *layout);
int rvx_native_property(u32, u32, uintptr_t *);
/* The open or closing frame whose screen owns resource `id`, else NULL. */
struct frame *rvx_owner_of(u32 id);
int rvx_dialog_valid(const struct screen *);
void rvx_dialog_attach(struct frame *);
void rvx_progress_attach(struct frame *);
/* Opens a screen of the runtime's own, with no package as its owner, over
 * `controller` or the top screen when NULL. */
int rvx_open_core(const struct screen *, void *arg, void *controller);
int rvx_native_action(void *, const char *, u32);
void rvx_native_refresh(struct frame *);
/* Tells the views bound to Settings model property `id` to read it again. */
void rvx_native_notify(u32 id);
u32 rvx_row_count(struct frame *);
const char *rvx_setting_label(Pkg *, uint16_t);
/* What a pane with caption_setting shows: rvx_setting_label, or the value's
 * caption when the setting has captions. */
const char *rvx_setting_caption(Pkg *, uint16_t);
/* The text of value `value` of setting `s` of the package: its label_text or,
 * with `caption`, caption_text answer, else with `caption` its caption when it
 * has one, else its label. `value` is below label_count. */
const char *rvx_value_text(Pkg *, const struct rvx_setting *s, u32 value, int caption);
/* Whether setting `s` of the package shows value `value`: its `available`,
 * 1 without one or for a NULL setting. */
int rvx_value_shown(Pkg *, const struct rvx_setting *s, u32 value);
/* The value a labelled setting's rows show: the fallback for a value without
 * a label or one `available` hides (a slider hides none), the first shown
 * value when the fallback is hidden too. A multi-choice or unlabelled
 * setting's value as stored. */
int32_t rvx_shown_value(Pkg *, uint16_t);
/* The choice of row `row` of a choice or multi-choice screen, which is the
 * row's index unless its setting's `available` hides choices before it; the
 * choice count past the last shown one. */
u32 rvx_choice_of_row(const struct frame *, u32 row);
/* The row of choice `value` on a choice screen, -1 when hidden. */
int32_t rvx_row_of_choice(const struct frame *, int32_t value);
const char *rvx_pane_caption(const struct pane *, Pkg *, const struct context *);
const char *rvx_entry_label(const struct menu_entry *, Pkg *);
int rvx_settings_provider(int group, int row);
const void *rvx_frame_bitmap(struct frame *, const struct bitmap *, u32 *size);
int rvx_is_pane_icon(const u32 *image, u32 bytes);
int rvx_push(Pkg *, const char *, void *);
/* The runtime's own screens and rows (info.c), owned by no package. */
extern const struct screen rvx_core_screens[];
extern const u32 rvx_core_screen_count;
extern const struct menu_entry rvx_core_entries[];
extern const u32 rvx_core_entry_count;
/* Apply a USB mode, or return the help page for the caller to present. */
const struct screen *rvx_usb_mode_choose(u32 index);
/* A dynamic list callback may select a row in its canvas-hosted panel. */
int rvx_panel_select(Pkg *, const char *, u32);
void rvx_pop(Pkg *);
void rvx_select(Pkg *, const char *, u32);
int rvx_colors(Pkg *, const u32 *);
int rvx_provider(Pkg *, const void *);
/* Runs a row's selection. `pane` is the pane that shows the row, NULL for
 * none: a screen generated for a setting row shows its picture. */
int rvx_act(const struct context *, const struct row *, const struct pane *pane);
extern const struct context *rvx_origin;
const struct rvx_setting *rvx_declaration(Pkg *, uint16_t);

void rvx_refresh_pane(Pkg *);
/* After a language switch: the row labels the runtime copied into resources
 * (menus.c), and the labels of every built long-press menu (native_screens.c). */
void rvx_menus_relabel(void);
void rvx_screens_relabel(void);
void rvx_clear_bitmaps(struct frame *);
void rvx_theme_changed(void);
