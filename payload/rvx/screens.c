/* SPDX-License-Identifier: GPL-3.0-only */
#include "native_ui.h"
#include "push.h"
#include "cfw.h"
#include "osos.h"
#include "patch.h"

struct frame *rvx_top;
struct frame *rvx_closing;
struct frame *rvx_drawing;
/* The canvas popped last, until the next push or its retirement. A pop
 * deactivates the controller before the transition draws the leaving screen
 * once more, into the copy that slides out. The status bar's children then
 * leave on layers of their own, and the strip they uncover draws the
 * background again; the frame keeps its bitmaps for that until it retires. */
static struct frame *popped_canvas;
static uint8_t popped_waiting; /* popped_canvas's `closed` has not run yet */
const struct context *rvx_origin;
/* Wheel motion per step, as the stock menu lists count it: their MenuView
 * overrides the accumulator's threshold with 4 for an ordinary row height and
 * raises the multiplier ceiling to 32. */
enum { WHEEL_THRESHOLD = 4, WHEEL_INTERVAL = 350, WHEEL_MAX_MULTIPLIER = 32 };
static u32 wheel[WheelAccumulator_bytes / 4];
/* The buttons whose press the screen on top consumed, so their release is its
 * too, and the screen that saw them. */
static uint8_t pressed;
static const struct frame *pressed_frame;

/* The top frame, not counting one being popped. */
struct frame *rvx_shown(void)
{
    struct frame *f = rvx_top;
    while (f && f->leaving)
        f = f->parent;
    return f;
}

/* Runs the screen's `closed`. Callbacks after it get a NULL arg, item and
 * list, and row -1. Destroy clears the controller. */
static void screen_closed(struct frame *f)
{
    if (f->screen->closed)
        f->screen->closed(&f->ctx);
    f->ctx.arg = f->ctx.list = NULL;
    f->ctx.item = NULL;
    f->ctx.row = -1;
}

/* Runs the popped canvas's `closed` once. */
static void canvas_closed(void)
{
    if (popped_canvas && popped_waiting) {
        popped_waiting = 0;
        screen_closed(popped_canvas);
    }
}

/* Runs the popped canvas's `closed` if it is due and forgets it. */
static void drop_popped_canvas(void)
{
    canvas_closed();
    popped_canvas = NULL;
}

static PATCH_ARM u32 destroy(void *controller, u32 mode);
static PATCH_ARM u32 deactivate(void *controller, u32 leaving);
static struct frame *lookup(void *controller);
static PATCH_ARM int event(void *controller, void *e);

/* The transition that opens slider or canvas `f` on `screen` over the layout
 * on screen now; *layout is changed when `f` opens on another of its layouts.
 * - It slides in as Settings > About does, through its template's styles;
 *   from a split list it may instead start at the pane, as Extras >
 *   Stopwatch opens, with Stopwatch's enter style. It leaves by the
 *   template's style, as Settings > About does.
 * - One that reveals itself opens and closes as Music > Cover Flow over the
 *   Main, Music and Videos menus, with or without covers, by the kind and
 *   styles of its layouts (native_layout.c). It opens on its layout without
 *   the status bar. Over other screens it slides in as Settings > About
 *   does: their panes would show and hide in place. A Main row's own copy of
 *   a pane counts as another screen.
 * - Over another full screen or Cover Flow's kind the two share the
 *   template, which then would not move, so the whole screen slides. */
static int slide_in(struct frame *f, u32 screen, u32 *layout,
                    enum core_template template, uint8_t from)
{
    u32 t = core_template(template);
    uint8_t transition = f->screen->transition;
    u32 shown = RV_FIELD(NATIVE_CALL(UI_GetLayoutManager)(), LayoutManager_layout, u32);
    int reveal = transition == RV_TRANSITION_REVEAL &&
                 (from == LayoutKind_Menu ||
                  (from == LayoutKind_SplitList && core_templates_coverless(shown)));
    if (transition == RV_TRANSITION_REVEAL)
        core_clone_reveal(screen, t, reveal);
    else
        core_clone_set_style(screen + 1, t,
                             transition == RV_TRANSITION_FROM_PANE &&
                                     from == LayoutKind_SplitList
                                 ? core_templates_enter_style(RES_Stopwatch_Template,
                                                              LayoutKind_SplitList)
                                 : -1,
                             -1);
    if (from == LayoutKind_FullScreen || from == LayoutKind_CoverFlow)
        return Transition_ScreenPush;
    if (reveal)
        *layout = screen + CORE_REVEAL_LAYOUT;
    return Transition_Standard;
}

/* The controller on top of the navigation stack. */
static void *top_controller(void)
{
    void *nav = ((void *(*)(void))ADDR_Navigator_Get)();
    return nav ? RV_FIELD(nav, Navigator_top_controller, void *) : NULL;
}

/* LayoutChanged can arrive inside the native push or opened itself. Both
 * must return before we change layouts or deliver settled. Consume each
 * milestone once; switching the layout can synchronously notify us again. */
static void advance_push(struct frame *f, void *controller,
                         enum push_milestone milestone)
{
    if (!push_ready(&f->push_wait, milestone) || f->leaving ||
        top_controller() != controller)
        return;
    if (f->reveal_layout)
        RV_METHOD(controller, ScreenController_switch_layout_method,
                  void (*)(void *, u32, u32, u32))(controller, f->reveal_layout, 0, 0);
    if (lookup(controller) != f || f->leaving || top_controller() != controller)
        return;
    if (f->screen->settled)
        f->screen->settled(&f->ctx);
}

static void push_ended(struct frame *f, void *controller, void *e)
{
    if (!(f->push_wait & PUSH_LAYOUT_CHANGED) ||
        RV_FIELD(e, Event_kind, u32) != Event_Notification)
        return;
    void *notification = RV_FIELD(e, Event_notification, void *);
    if (notification &&
        RV_FIELD(notification, Notification_code, u32) == Notification_LayoutChanged) {
        advance_push(f, controller, PUSH_LAYOUT_CHANGED);
    }
}

/* The layout a list screen opens in from `controller`'s screen: what it
 * declares, else its parent's: a split list of the runtime or one of Apple's
 * Settings lists (the Settings menu and its submenus share one class) gives
 * split, anything else full width. */
static int split_from(const struct screen *s, void *controller)
{
    if (s->layout != RV_LAYOUT_AUTO)
        return s->layout == RV_LAYOUT_SPLIT;
    const struct frame *parent = lookup(controller);
    if (parent)
        return core_lists_kind(parent->screen->kind) && parent->split;
    return RV_FIELD(controller, 0, const void *) ==
           (const void *)ADDR_SettingsMenuListScreenController_vtable;
}

static void select_row(struct frame *f, u32 row)
{
    u32 rows = rvx_row_count(f);
    if (!rows)
        return;
    f->selected = row < rows ? row : rows - 1;
    osos_ui_list_select(f->selected);
}

/* A list that shows again takes the row ui_select asked for while it was
 * covered; the stock activation restores its saved row first. */
static PATCH_ARM u32 activate(void *controller, u32 entering)
{
    struct frame *f = lookup(controller);
    typedef u32 (*Activate)(void *, u32);
    Activate stock =
        f ? (Activate)f->native_methods[ScreenController_activate_method / 4] : NULL;
    u32 result = stock ? stock(controller, entering) : 0;
    f = f ? lookup(controller) : NULL;
    if (f && f->select_pending) {
        f->select_pending = 0;
        select_row(f, f->selected);
    }
    return result;
}

static int present(struct frame *f, void *parent)
{
    drop_popped_canvas();
    if (!parent) {
        void *nav = ((void *(*)(void))0x08104d00)();
        parent = nav ? *(void **)((uint8_t *)nav + 4) : NULL;
    }
    if (!parent) {
        osos_import_free(f);
        return NOT_FOUND;
    }
    f->parent = rvx_top;
    uint8_t from =
        RV_FIELD(NATIVE_CALL(UI_GetLayoutManager)(), LayoutManager_kind, uint8_t);
    f->split = core_lists_kind(f->screen->kind) && split_from(f->screen, parent);
    int native = f->screen->kind != RV_SCREEN_KIND_CANVAS &&
                 f->screen->kind != RV_SCREEN_KIND_STOCK;
    int dialog = f->screen->kind == RV_SCREEN_KIND_DIALOG;
    int progress = f->screen->kind == RV_SCREEN_KIND_PROGRESS;
    if ((dialog && !rvx_dialog_valid(f->screen)) ||
        (progress && !f->screen->progress.message && !f->screen->progress.message_text)) {
        osos_import_free(f);
        return BAD_ARGUMENT;
    }
    if (f->screen->kind == RV_SCREEN_KIND_CHOICE) {
        int32_t row =
            rvx_row_of_choice(f, rvx_shown_value(f->ctx.self, f->screen->choice.key));
        f->selected = row >= 0 && (u32)row < rvx_row_count(f) ? (u32)row : 0;
    } else if (f->screen->kind == RV_SCREEN_KIND_SLIDER) {
        u32 value = rvx_shown_value(f->ctx.self, f->screen->choice.key);
        f->selected = value < f->screen->choice.count ? value : 0;
    }
    osos_wheel_accumulator_init(wheel, WHEEL_THRESHOLD, 1, WHEEL_INTERVAL);
    typedef void (*SetMax)(void *, int);
    ((SetMax)ADDR_WheelAccumulator_SetMaxMultiplier)(wheel, WHEEL_MAX_MULTIPLIER);
    void *c = NULL;
    if (native || f->screen->kind == RV_SCREEN_KIND_STOCK) {
        if (!native && f->screen->stock.screen != RV_STOCK_SCREEN_GAMES) {
            osos_import_free(f);
            return NOT_FOUND;
        }
        f->stock_methods = osos_import_alloc(12 + 0x200);
        if (f->stock_methods) {
            u32 screen, layout;
            if (!rvx_prepare_native(f, &screen, &layout)) {
                osos_import_free(f->stock_methods);
                osos_import_free(f);
                return NO_MEMORY;
            }
            rvx_top = f;
            /* A dialog comes up over the screen as the stock EU Volume Limit
             * question does. */
            int transition = dialog     ? Transition_ForegroundPush
                             : f->split ? Transition_Standard
                                        : Transition_ScreenPush;
            u32 opens_on = layout;
            if (f->screen->kind == RV_SCREEN_KIND_SLIDER)
                transition = slide_in(f, screen, &opens_on, CORE_TEMPLATE_SLIDER, from);
            c = osos_create_screen_controller(osos_controller_registry(), screen,
                                              opens_on, transition);
            if (c && f->screen->kind == RV_SCREEN_KIND_SLIDER) {
                f->push_wait = PUSH_OPENED | PUSH_LAYOUT_CHANGED;
                f->reveal_layout = opens_on != layout ? layout : 0;
            }
            if (c) {
                f->native_methods = *(const uintptr_t **)c;
                for (unsigned i = 0; i < (12 + 0x200) / 4; i++)
                    f->stock_methods[i] = (f->native_methods - 3)[i];
                f->stock_methods[4] = (uintptr_t)destroy;
                f->stock_methods[3 + ScreenController_deactivate_method / 4] =
                    (uintptr_t)deactivate;
                if (native && f->screen->kind != RV_SCREEN_KIND_TEXT &&
                    f->screen->kind != RV_SCREEN_KIND_SLIDER && !dialog && !progress)
                    f->stock_methods[3 + ScreenController_action_method / 4] =
                        (uintptr_t)rvx_native_action;
                if (f->screen->kind == RV_SCREEN_KIND_SLIDER)
                    f->stock_methods[3 + ScreenController_event_method / 4] =
                        (uintptr_t)event;
                if (core_lists_kind(f->screen->kind))
                    f->stock_methods[3 + ScreenController_activate_method / 4] =
                        (uintptr_t)activate;
                if (dialog)
                    rvx_dialog_attach(f);
                if (progress)
                    rvx_progress_attach(f);
                *(uintptr_t **)c = f->stock_methods + 3;
            } else {
                rvx_top = f->parent;
                osos_import_free(f->stock_methods);
            }
        }
    } else {
        u32 screen, layout;
        rvx_top = f;
        if (rvx_prepare_native(f, &screen, &layout)) {
            u32 opens_on = layout;
            u32 transition = slide_in(f, screen, &opens_on, CORE_TEMPLATE_CANVAS, from);
            c = osos_create_screen_controller(osos_controller_registry(), screen,
                                              opens_on, transition);
            if (c) {
                f->push_wait = PUSH_OPENED | PUSH_LAYOUT_CHANGED;
                f->reveal_layout = opens_on != layout ? layout : 0;
            }
        }
    }
    if (!c) {
        rvx_top = f->parent;
        rvx_clear_bitmaps(f);
        osos_import_free(f);
        return NO_MEMORY;
    }
    f->ctx.controller = c;
    rvx_top = f;
    /* Settings > Language makes every text view read its string again, also
     * while its screen is closed. A closed screen answers with nothing. Its
     * views then lay out at zero height and skip their draw. The views of a
     * text page or a dialog read their strings again each time it opens. */
    if (f->screen->kind == RV_SCREEN_KIND_TEXT || dialog)
        rvx_native_refresh(f);
    if (f->screen->kind == RV_SCREEN_KIND_DYNAMIC_LIST && f->screen->dynamic.initial)
        f->selected = f->screen->dynamic.initial(&f->ctx);
    osos_controller_push(parent, c);
    if (lookup(c) != f || f->leaving)
        return OK;
    if ((f->screen->kind == RV_SCREEN_KIND_CHOICE ||
         (f->screen->kind == RV_SCREEN_KIND_DYNAMIC_LIST &&
          f->screen->dynamic.initial)) &&
        f->selected < rvx_row_count(f))
        osos_ui_list_select(f->selected);
    int track_push = f->push_wait & PUSH_OPENED;
    if (f->screen->opened)
        f->screen->opened(&f->ctx);
    if (track_push && lookup(c) == f)
        advance_push(f, c, PUSH_OPENED);
    return OK;
}

static struct frame *frame(Pkg *p, void *arg)
{
    struct frame *f = osos_import_alloc(sizeof *f);
    if (f) {
        if (rvx_origin)
            f->ctx = *rvx_origin;
        else if (rvx_top)
            f->ctx = rvx_top->ctx;
        else
            f->ctx.row = -1;
        if (f->ctx.item) {
            for (unsigned i = 0; i < 6; i++)
                f->media_item[i] = ((const u32 *)f->ctx.item)[i];
            f->ctx.item = f->media_item;
        }
        f->ctx.self = p;
        f->ctx.arg = arg;
    }
    return f;
}

int rvx_open_core(const struct screen *s, void *arg, void *controller)
{
    struct frame *f = frame(NULL, arg);
    if (!f)
        return NO_MEMORY;
    f->module = 0;
    f->screen = s;
    return present(f, controller);
}

static int open_id(Pkg *p, const char *id, void *arg, void *controller)
{
    if (!id)
        return BAD_ARGUMENT;
    if (!p) {
        for (u32 j = 0; j < rvx_core_screen_count; j++)
            if (cfw_string_equal(rvx_core_screens[j].id, id))
                return rvx_open_core(rvx_core_screens + j, arg, controller);
        return NOT_FOUND;
    }
    for (unsigned i = 0; i < p->manifest->modules; i++) {
        struct rvx_module *m = p->modules + i;
        if (!m->image && p->records[i].trigger == 1) {
            const char *s = p->strings + p->records[i].first_screen;
            for (unsigned j = 0; j < p->records[i].screens; j++) {
                if (cfw_string_equal(s, id)) {
                    if (rvx_load_module(p, i) != OK)
                        return NOT_FOUND;
                    break;
                }
                while (*s++) {
                }
            }
        }
        if (!m->desc)
            continue;
        const struct screen *screens = m->desc->screens;
        for (u32 j = 0; j < m->desc->screen_count; j++)
            if (cfw_string_equal(screens[j].id, id)) {
                struct frame *f = frame(p, arg);
                if (!f)
                    return NO_MEMORY;
                f->module = i;
                f->screen = screens + j;
                return present(f, controller);
            }
    }
    return NOT_FOUND;
}

int rvx_push(Pkg *p, const char *id, void *arg)
{
    return open_id(p, id, arg, rvx_origin ? rvx_origin->controller : NULL);
}

void rvx_pop(Pkg *p)
{
    struct frame *f = rvx_shown();
    if (f && f->ctx.self == p)
        ((int (*)(void *, u32))0x081034f0)(f->ctx.controller, 0);
}

/* ui_select: a dynamic list's row, clamped to its count; on a covered list it
 * is applied when the list shows again. */
void rvx_select(Pkg *p, const char *id, u32 row)
{
    if (rvx_panel_select(p, id, row))
        return;
    for (struct frame *f = rvx_top; f; f = f->parent)
        if (f->ctx.self == p && id && f->screen->kind == RV_SCREEN_KIND_DYNAMIC_LIST &&
            cfw_string_equal(f->screen->id, id)) {
            if (f->ctx.controller == top_controller()) {
                select_row(f, row);
            } else {
                f->selected = row;
                f->select_pending = 1;
            }
            break;
        }
}

/* Apple's Volume Limit control and lock-screen layouts leave with a pop to
 * the Settings menu, which is below the list holding the moved row. */
u32 rvx_pop_to_screen(u32 screen, u32 push_history, u32 skip_history, const void *next)
{
    for (struct frame *f = rvx_top; screen == RES_SettingsMenu_Main_Screen && f;
         f = f->parent)
        if (f->native && f->screen->kind == RV_SCREEN_KIND_LIST &&
            core_lists_stock_count(f->screen)) {
            screen = core_lists_screen_id(f->native, f->split);
            break;
        }
    return rvx_next(next, screen, push_history, skip_history, 0, 0, 0);
}

/* A declared choice, multi-choice or slider screen for the setting, with its
 * own title and icon, instead of the one the core would make from the setting. */
static const struct screen *declared_setting_screen(Pkg *p, uint16_t key,
                                                    unsigned *module)
{
    for (unsigned i = 0; i < p->manifest->modules; i++) {
        const struct rvx_module *m = p->modules + i;
        if (!m->desc)
            continue;
        const struct screen *screens = m->desc->screens;
        for (u32 j = 0; j < m->desc->screen_count; j++) {
            const struct screen *s = screens + j;
            if ((s->kind == RV_SCREEN_KIND_CHOICE ||
                 s->kind == RV_SCREEN_KIND_MULTI_CHOICE ||
                 s->kind == RV_SCREEN_KIND_SLIDER) &&
                s->choice.key == key) {
                *module = i;
                return s;
            }
        }
    }
    return NULL;
}

/* Runs a row's selection; for a row that opens a screen, whether it did. */
int rvx_act(const struct context *ctx, const struct row *r, const struct pane *pane)
{
    Pkg *p = ctx->self;
    switch (r->kind) {
    case 0:
        return open_id(p, r->screen, NULL, ctx->controller);
    case 1:
        if (r->action)
            r->action(ctx);
        break;
    case 2: {
        /* A choice, multi-choice or slider screen of the setting opens: a
         * declared one, else the one a labelled int with a screen kind makes.
         * Otherwise Select steps a labelled int from the label the row shows
         * to the next shown one, as stock Shuffle and Repeat do, and flips
         * anything else. */
        const struct rvx_setting *s = rvx_declaration(p, r->key);
        unsigned module = 0;
        const struct screen *declared = declared_setting_screen(p, r->key, &module);
        int generated = s && s->type == RV_SETTING_TYPE_INT && s->labels &&
                        s->label_count && s->screen;
        if (!declared && !generated) {
            int32_t v = rvx_shown_value(p, r->key);
            if (s && s->labels && s->label_count) {
                for (u32 n = 0; n < s->label_count; n++) {
                    v = (u32)v + 1 >= s->label_count ? 0 : v + 1;
                    if (rvx_value_shown(p, s, (u32)v))
                        break;
                }
            } else {
                v = !v;
            }
            rvx_write_setting(p, r->key, RV_SETTING_TYPE_INT, &v, sizeof v);
        } else {
            struct frame *f = frame(p, NULL);
            if (!f)
                break;
            if (declared) {
                f->module = module;
                f->screen = declared;
            } else {
                f->screen = &f->setting_screen;
                f->setting_screen.title = s->label;
                f->setting_screen.kind = s->screen;
                f->setting_screen.choice.key = r->key;
                f->setting_screen.choice.labels = s->labels;
                f->setting_screen.choice.count = s->label_count;
                /* The opener's picture; a computed one gives none. */
                f->setting_screen.bitmap = pane && !pane->image ? pane->bitmap : NULL;
            }
            present(f, ctx->controller);
        }
        osos_ui_invalidate();
        break;
    }
    }
    return OK;
}

int rvx_value_shown(Pkg *p, const struct rvx_setting *s, u32 value)
{
    if (!s || !s->available)
        return 1;
    struct context ctx = {p, NULL, NULL, NULL, -1, NULL};
    return s->available(&ctx, value) != 0;
}

int32_t rvx_shown_value(Pkg *p, uint16_t key)
{
    const struct rvx_setting *s = rvx_declaration(p, key);
    int32_t v = rvx_get_int(p, key);
    if (!s || !s->labels || !s->label_count || s->screen == RV_SCREEN_KIND_MULTI_CHOICE)
        return v;
    if ((u32)v >= s->label_count)
        v = s->fallback;
    if (s->screen == RV_SCREEN_KIND_SLIDER || rvx_value_shown(p, s, (u32)v))
        return v;
    if (rvx_value_shown(p, s, (u32)s->fallback))
        return s->fallback;
    for (u32 i = 0; i < s->label_count; i++)
        if (rvx_value_shown(p, s, i))
            return (int32_t)i;
    return v;
}

/* A setting's value as text: the label of the value its rows show, with
 * `caption` its caption when the setting has one, On or Off without labels,
 * NULL for a multi-choice. */
static const char *value_text(Pkg *p, uint16_t key, int caption)
{
    const struct rvx_setting *s = rvx_declaration(p, key);
    if (!s || !s->labels)
        return rvx_text(NULL, rvx_get_int(p, key) ? CORE_TEXT(on) : CORE_TEXT(off));
    if (s->screen == RV_SCREEN_KIND_MULTI_CHOICE)
        return NULL;
    int32_t n = rvx_shown_value(p, key);
    if ((u32)n >= s->label_count)
        return NULL;
    return rvx_value_text(p, s, (u32)n, caption);
}

const char *rvx_value_text(Pkg *p, const struct rvx_setting *s, u32 value, int caption)
{
    const char *(*now)(const struct context *, u32) =
        caption ? s->caption_text : s->label_text;
    if (now) {
        struct context ctx = {p, NULL, NULL, NULL, -1, NULL};
        const char *text = now(&ctx, value);
        if (text)
            return text;
    }
    if (caption && s->captions && s->captions[value])
        return rvx_text(p, s->captions[value]);
    return rvx_text(p, s->labels[value]);
}

const char *rvx_setting_label(Pkg *p, uint16_t key)
{
    return value_text(p, key, 0);
}

const char *rvx_setting_caption(Pkg *p, uint16_t key)
{
    return value_text(p, key, 1);
}

/* A pane's caption: computed, static or the caption or label of its setting;
 * NULL for none. */
const char *rvx_pane_caption(const struct pane *pane, Pkg *p, const struct context *ctx)
{
    if (pane->text)
        return pane->text(ctx);
    if (pane->label)
        return rvx_text(p, pane->label);
    return pane->caption ? rvx_setting_caption(p, pane->caption) : NULL;
}

static void slide(struct frame *f, int steps)
{
    const struct screen *s = f->screen;
    int value = rvx_shown_value(f->ctx.self, s->choice.key);
    int last = (int)s->choice.count - 1;
    if (last < 0)
        return;
    value = value < 0 ? 0 : value > last ? last : value;
    int next = value + steps < 0 ? 0 : value + steps > last ? last : value + steps;
    if (next != value)
        rvx_set_int(f->ctx.self, s->choice.key, next);
}

static int key_of(u32 key)
{
    switch (key) {
    case UIKey_Center:
        return RV_BUTTON_CENTER;
    case UIKey_Menu:
        return RV_BUTTON_MENU;
    case UIKey_Previous:
        return RV_BUTTON_PREVIOUS;
    case UIKey_Next:
        return RV_BUTTON_NEXT;
    case UIKey_Play:
        return RV_BUTTON_PLAY;
    default:
        return -1;
    }
}

/* 1 when the screen consumed the event; what it leaves goes to Apple's
 * handler, which runs the layout's bindings (Menu pops). A release goes where
 * its press went. */
static int rvx_input(struct frame *f, u32 kind, void *e)
{
    const struct screen *s = f->screen;
    struct input in = {0};
    if (kind == InputEvent_Wheel) {
        u32 speed = ((u32(*)(void *))ADDR_WheelEvent_GetSpeed)(e);
        osos_wheel_decode(e);
        int motion = RV_FIELD(e, InputEvent_wheel_delta, int32_t);
        int steps = osos_wheel_accumulator_step(wheel, motion, speed);
        /* Keep the stock accumulator primed for controls such as volume.
         * A canvas can consume decoded motion instead of accelerated steps. */
        if (motion && s->kind == RV_SCREEN_KIND_CANVAS && s->wheel_motion && s->canvas.input) {
            void *controller = f->ctx.controller;
            struct input raw = {RV_INPUT_MOTION, 0, (int16_t)motion};
            if (s->canvas.input(&f->ctx, &raw) || lookup(controller) != f)
                return 1;
        }
        if (!steps)
            return 1;
        /* One detent moves one step, as a stock list does, unless the wheel
         * turns fast enough to scroll by more. */
        if (((int (*)(void *, u32))ADDR_WheelAccumulator_IsSlowTurn)(wheel, speed))
            steps = steps > 0 ? 1 : -1;
        if (s->kind == RV_SCREEN_KIND_SLIDER) {
            slide(f, steps);
            return 1;
        }
        in.kind = RV_INPUT_WHEEL;
        in.delta = (int16_t)steps;
    } else if (kind == InputEvent_ButtonDown || kind == InputEvent_ButtonUp ||
               kind == InputEvent_ButtonPressAndHold) {
        int key = key_of(osos_button_ui_key(e));
        /* Preserve the system escape on ordinary canvases and native lists. */
        if (key < 0 || (kind == InputEvent_ButtonPressAndHold && key == RV_BUTTON_MENU &&
                        !(s->kind == RV_SCREEN_KIND_CANVAS && s->menu_hold)))
            return 0;
        if (s->kind == RV_SCREEN_KIND_SLIDER) {
            if ((key != RV_BUTTON_PREVIOUS && key != RV_BUTTON_NEXT) ||
                kind == InputEvent_ButtonPressAndHold)
                return 0;
            if (kind == InputEvent_ButtonDown)
                slide(f, key == RV_BUTTON_NEXT ? 1 : -1);
            return 1;
        }
        in.kind = kind == InputEvent_ButtonDown           ? RV_INPUT_PRESS
                  : kind == InputEvent_ButtonPressAndHold ? RV_INPUT_LONG_PRESS
                                                          : RV_INPUT_RELEASE;
        in.button = (uint8_t)key;
    } else {
        return 0;
    }
    void *controller = f->ctx.controller;
    int consumed = s->kind == RV_SCREEN_KIND_CANVAS && s->canvas.input &&
                   s->canvas.input(&f->ctx, &in);
    if (lookup(controller) != f) /* the callback closed the screen */
        return 1;
    if (in.kind == RV_INPUT_WHEEL || in.kind == RV_INPUT_LONG_PRESS)
        return consumed;
    uint8_t bit = (uint8_t)(1u << in.button);
    if (f != pressed_frame) {
        pressed = 0;
        pressed_frame = f;
    }
    if (in.kind == RV_INPUT_PRESS) {
        pressed = consumed ? pressed | bit : pressed & ~bit;
        return consumed;
    }
    consumed = (pressed & bit) != 0;
    pressed &= ~bit;
    return consumed;
}

static struct frame *lookup(void *controller)
{
    for (struct frame *f = rvx_top; f; f = f->parent)
        if (f->ctx.controller == controller)
            return f;
    return NULL;
}

static PATCH_ARM int event(void *controller, void *e)
{
    struct frame *f = lookup(controller);
    if (f) {
        push_ended(f, controller, e);
        if (lookup(controller) != f)
            return 1; /* settled closed the screen */
    }
    if (f && rvx_input(f, RV_FIELD(e, InputEvent_kind, u32), e))
        return 1; /* also when the callback closed the screen */
    if (f && f->native_methods) {
        typedef int (*Event)(void *, void *);
        return ((Event)f->native_methods[ScreenController_event_method / 4])(controller,
                                                                             e);
    }
    return osos_controller_handle_event(controller, e);
}

static PATCH_ARM void draw(void *view, void *arg, const int32_t *clip)
{
    /* Canvas screens share the template's two views, the canvas and the strip
     * behind the title bar. A transition draws each screen through them in
     * turn, with the views bound to that screen's sources: the bound property
     * names the canvas. A popped canvas draws once more, into the copy that
     * slides out; after its `closed` only its background is painted. */
    int strip = RV_FIELD(view, View_id, u32) == core_template(CORE_TEMPLATE_CANVAS) + 2;
    struct frame *f = rvx_owner_of(RV_FIELD(view, View_property, u32));
    if (f && f->screen->kind != RV_SCREEN_KIND_CANVAS)
        f = NULL;
    int leaving = f && !f->ctx.controller;
    int waiting = leaving && f == popped_canvas && popped_waiting;
    if (f && !leaving && !strip)
        f->view = view;
    if (!f || !f->screen->canvas.draw) {
        typedef void (*Draw)(void *, void *, const int32_t *);
        ((const Draw *)OSOS_VIEW_VTABLE)[View_draw_method / 4](view, arg, clip);
        return;
    }
    u32 context[GraphicsContext_bytes / 4];
    int32_t bounds[4];
    osos_graphics_construct(context);
    osos_view_bind_graphics(view, context);
    osos_view_local_rect(view, bounds);
    rvx_begin_draw(context, bounds);
    struct frame *outer = rvx_drawing;
    rvx_drawing = f;
    int full_canvas = !f->screen->title && !f->screen->title_text;
    rvx_paint_background(strip ? 0 : RVX_TITLE_BAR);
    if ((!strip || full_canvas) && (!leaving || waiting))
        f->screen->canvas.draw(&f->ctx, bounds[3] - bounds[1], bounds[2] - bounds[0]);
    rvx_drawing = outer;
    if (waiting && !strip)
        canvas_closed(); /* the last call of the draw callback */
}

static uintptr_t view_table[(12 + 0x104) / 4], controller_table[(12 + 0x128) / 4];

static PATCH_ARM void *create_view(void *owner, void *parent, void *target,
                                   const void *desc)
{
    (void)owner;
    u32 opts[0x5c / 4];
    for (unsigned i = 0; i < sizeof opts / 4; i++)
        opts[i] = 0;
    osos_view_init_options(desc, opts);
    void *v = osos_view_construct(osos_cpp_new(0xa4), parent, target, opts);
    if (v)
        *(uintptr_t **)v = view_table + 3;
    return v;
}

static PATCH_ARM u32 destroy(void *controller, u32 mode)
{
    struct frame *f = lookup(controller);
    typedef u32 (*Destroy)(void *, u32);
    Destroy orig = ((const Destroy *)OSOS_CONTROLLER_SCREEN_VTABLE)[1];
    if (f && f->stock_methods)
        orig = (Destroy)f->native_methods[1];
    if (f)
        f->push_wait = 0;
    /* A popped canvas draws once more: its `closed` waits for that draw or
     * the second grace tick. */
    int popped = f && f->screen->kind == RV_SCREEN_KIND_CANVAS;
    if (f && !popped)
        screen_closed(f);
    u32 result = orig(controller, mode);
    if (popped) {
        drop_popped_canvas();
        popped_canvas = f;
        popped_waiting = 1;
    }
    if (f) {
        struct frame **link = &rvx_top;
        while (*link && *link != f)
            link = &(*link)->parent;
        if (*link)
            *link = f->parent;
        if (pressed_frame == f)
            pressed_frame = NULL;
        /* The pop destroys the controller before the transition draws the
         * screen once more, so the frame answers its properties for two more
         * grace ticks. */
        f->ctx.controller = NULL;
        f->retiring = 2;
        f->parent = rvx_closing;
        rvx_closing = f;
        rvx_retire_later();
    }
    return result;
}

int rvx_module_open(const Pkg *p, u32 module)
{
    for (struct frame *f = rvx_top; f; f = f->parent)
        if (f->ctx.self == p && f->module == module)
            return 1;
    for (struct frame *f = rvx_closing; f; f = f->parent)
        if (f->ctx.self == p && f->module == module)
            return 1;
    return 0;
}

static void retire(struct frame *f)
{
    if (f->stock_methods)
        osos_import_free(f->stock_methods);
    Pkg *p = f->ctx.self;
    unsigned module = f->module;
    if (f->context_actions)
        osos_import_free(f->context_actions);
    rvx_clear_bitmaps(f);
    osos_import_free(f);
    if (module &&
        (p->records[module].trigger == 1 || p->modules[module].pending_unload) &&
        p->records[module].preload != 0 && !rvx_module_open(p, module))
        rvx_release_screen(p, module);
}

int rvx_retire_frames(void)
{
    int waiting = 0;
    /* A popped canvas that retires this tick runs `closed` while its frame
     * keeps its module loaded, and is forgotten before it is freed. */
    if (popped_canvas && popped_canvas->retiring == 1)
        drop_popped_canvas();
    for (struct frame **link = &rvx_closing; *link;) {
        struct frame *f = *link;
        if (--f->retiring == 0) {
            *link = f->parent;
            retire(f);
            continue;
        }
        waiting = 1;
        link = &f->parent;
    }
    return waiting;
}

/* A pop deactivates and destroys the controller before the transition draws
 * the screens once more. Canvases and the frames' copies of a stock class
 * both pass here. */
static PATCH_ARM u32 deactivate(void *controller, u32 leaving)
{
    typedef u32 (*Deactivate)(void *, u32);
    const Deactivate *canvas = (const Deactivate *)OSOS_CONTROLLER_SCREEN_VTABLE;
    struct frame *f = lookup(controller);
    Deactivate stock =
        f && f->native_methods
            ? (Deactivate)f->native_methods[ScreenController_deactivate_method / 4]
            : canvas[ScreenController_deactivate_method / 4];
    if (f && leaving)
        f->push_wait = 0;
    u32 result = stock(controller, leaving);
    if (f && leaving)
        f->leaving = 1;
    return result;
}

static PATCH_ARM void *create_controller(const char *name, u32 screen, u32 layout,
                                         u32 transition)
{
    void *c = osos_controller_create_screen(name, screen, layout, transition);
    if (c)
        *(uintptr_t **)c = controller_table + 3;
    return c;
}

static __attribute__((noinline, noclone)) void
copy_methods(uintptr_t *dest, const uintptr_t *src, unsigned count)
{
    while (count--)
        *dest++ = *src++;
}

void rvx_copy_view_methods(uintptr_t *dest, unsigned count)
{
    copy_methods(dest, (const uintptr_t *)(OSOS_VIEW_VTABLE - 12), count);
}

/* The system UI consumes the hold switch before any screen controller sees
 * it; the top canvas screen receives it as input kind 3 afterwards. */
static u32 hold_changed(u32 system, u32 locked, const void *next)
{
    u32 result = rvx_next(next, system, locked, 0, 0, 0, 0);
    struct frame *f = rvx_shown();
    if (f && f->screen->kind == RV_SCREEN_KIND_CANVAS && f->screen->canvas.input) {
        struct input in = {RV_INPUT_HOLD, 0, !!locked};
        f->screen->canvas.input(&f->ctx, &in);
    }
    return result;
}

static const struct rvx_hook hold_hook = {
    0x5fa8f8b9 /* SystemUI_HandleHoldChange_call */, (u32)hold_changed, 0, 0, 0};

void rvx_register_controller(void)
{
    rvx_copy_view_methods(view_table, sizeof view_table / sizeof *view_table);
    copy_methods(controller_table,
                 (const uintptr_t *)(OSOS_CONTROLLER_SCREEN_VTABLE - 12),
                 sizeof controller_table / sizeof *controller_table);
    view_table[3 + View_draw_method / 4] = (uintptr_t)draw;
    controller_table[3 + ScreenController_event_method / 4] = (uintptr_t)event;
    controller_table[4] = (uintptr_t)destroy;
    controller_table[3 + ScreenController_deactivate_method / 4] =
        (uintptr_t)deactivate;
    osos_register_view_factory(CORE_VIEW_CANVAS, create_view);
    osos_ui_register_controllers(osos_controller_registry(), CORE_CANVAS_FACTORY, NULL,
                                 create_controller);
    rvx_bind_core(&hold_hook);
}
