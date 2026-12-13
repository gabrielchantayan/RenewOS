/* SPDX-License-Identifier: GPL-3.0-only
 * Copyright 2026 the RepriseOS and RevolaOS authors.
 * Based on RepriseOS UI resources by lgreitis.
 */
#include "native_ui.h"

static const void *stock(uint32_t type, uint32_t id, uint32_t *bytes)
{
    return osos_resource_get(rvx_bank, type, id, bytes);
}

static void set(uint32_t type, uint32_t id, const void *data, uint32_t bytes)
{
    native_set(type, id, data, bytes);
}

uint32_t core_clone_ids(const struct screen *d)
{
    switch (d->kind) {
    case RV_SCREEN_KIND_LIST:
        if (d->list.count > 0x100000)
            return 0;
        /* screen, layout, title, items, 4 for layout clones, 2 per row, the
         * stock rows' layout clones, the long-press menu, then the split
         * layout's ids (native_ui.h) */
        return 8 + 2 * d->list.count + CORE_LIST_STOCK_IDS * core_lists_stock_count(d) +
               core_lists_context_ids(d) + CORE_LIST_SPLIT_IDS;
    case RV_SCREEN_KIND_TEXT:
        if (d->text.count > 0x100000)
            return 0;
        /* screen, layout, title, 5 for layout clones, one source per paragraph */
        return 8 + d->text.count;
    case RV_SCREEN_KIND_SLIDER:
    case RV_SCREEN_KIND_CANVAS:
        /* screen, layout, title, 5 for layout clones, the sources of the
         * template's two views, and when it reveals itself the layout without
         * the status bar and its instance list */
        return d->transition == RV_TRANSITION_REVEAL ? CORE_REVEAL_LAYOUT + 2 : 10;
    case RV_SCREEN_KIND_STOCK:
        /* screen, layout, title, 5 for layout clones */
        return 8;
    case RV_SCREEN_KIND_DIALOG:
        /* screen, layout, title, 4 for layout clones, the VLyt, the message's,
         * detail's and buttons' sources, a property per button */
        return 11 + d->dialog.count;
    case RV_SCREEN_KIND_PROGRESS:
        /* screen, layout, title, 4 for layout clones, the VLyt, the message's,
         * detail's and bar's sources; the bar's layout, its clones and VLyt
         * beside a detail */
        return CORE_PROGRESS_DETAIL(d) && d->progress.bar ? 17 : 11;
    case RV_SCREEN_KIND_CHOICE:
    case RV_SCREEN_KIND_MULTI_CHOICE:
    case RV_SCREEN_KIND_DYNAMIC_LIST:
        /* screen, layout, title, items, 4 for layout clones, the row and its source,
         * the long-press menu, then the split layout's ids */
        return 10 + core_lists_context_ids(d) + CORE_LIST_SPLIT_IDS;
    default:
        return 8;
    }
}

static void put_word(uint8_t *at, uint32_t value)
{
    for (unsigned b = 0; b < 4; b++)
        at[b] = (uint8_t)(value >> (8 * b));
}

/* 1 for a stock binding block the clone keeps: every one unless the instance's
 * template is swapped for another (`swapped`), when only the item table and the
 * `extra` views stay. Apple applies each block to the view with its id and
 * does not check that the template has one. */
static int kept(const struct core_block *view, const struct view_sources *extra,
                int swapped)
{
    return !swapped || view->kind == ViewBinding_ItemTable ||
           view->kind - extra->view < extra->count;
}

/* The VCvs of one instance with the title view's source and the item table
 * rebound and `extra` sources applied: a block per view holding option blocks,
 * or one ViewBinding_ItemTable block naming the ITEM table. `titled` says the
 * instance's template has the title view. That view gets the title also where
 * the stock VCvs binds it to no source. `vcvs` may be NULL when the instance
 * has none. Returns the bytes written, 0 when nothing changed. */
static uint32_t rebind_views(struct core_writer *w, const void *vcvs,
                             const struct layout_clone *c,
                             const struct view_sources *extra, int titled)
{
    uint32_t start = w->at, changed = 0, count = vcvs ? core_blocks_count(vcvs) : 0;
    uint32_t bound = 0, kept_count = 0,
             added = 0; /* extra views the stock VCvs gives a source, as a bit each */
    int swapped = extra && c->to != c->from;
    int title_block = 0, title_bound = 0;
    struct core_block view, option;
    for (uint32_t i = 0; i < count && core_block_at(vcvs, i, &view); i++) {
        kept_count += kept(&view, extra, swapped);
        if (titled && view.kind == c->title_view) {
            title_block = 1;
            for (uint32_t o = 0; core_block_at(view.data, o, &option); o++)
                title_bound |= option.kind == Resource_SORC;
        }
        for (uint32_t o = 0; extra && view.kind - extra->view < extra->count &&
                             core_block_at(view.data, o, &option);
             o++)
            if (option.kind == Resource_SORC)
                bound |= 1u << (view.kind - extra->view);
    }
    for (uint32_t i = 0; extra && i < extra->count; i++)
        added += !(bound >> i & 1);
    added += titled && !title_block;
    changed = kept_count != count;
    core_write_word(w, kept_count + added);
    for (uint32_t i = 0; i < count; i++) {
        if (!core_block_at(vcvs, i, &view))
            break;
        if (!kept(&view, extra, swapped))
            continue;
        uint32_t begin = core_write_block_begin(w, view.kind);
        if (view.kind == ViewBinding_ItemTable) {
            uint32_t words[2] = {ItemTableBinding_item_table, c->items};
            core_write_copy(w, view.data, view.bytes, words,
                            c->items && view.bytes >= 8);
            changed |= c->items != 0;
            core_write_block_end(w, begin);
            continue;
        }
        uint32_t source = view.kind == c->title_view ? c->title : 0;
        if (extra && view.kind - extra->view < extra->count)
            source = extra->source + (view.kind - extra->view);
        int unbound = titled && view.kind == c->title_view && !title_bound;
        core_write_word(w, core_blocks_count(view.data) + unbound);
        for (uint32_t o = 0;; o++) {
            struct core_block option;
            if (!core_block_at(view.data, o, &option))
                break;
            uint32_t b = core_write_block_begin(w, option.kind);
            if (option.kind == Resource_SORC && source) {
                core_write_word(w, source);
                changed = 1;
            } else {
                core_write_bytes(w, option.data, option.bytes);
            }
            core_write_block_end(w, b);
        }
        if (unbound) {
            uint32_t b = core_write_block_begin(w, Resource_SORC);
            core_write_word(w, c->title);
            core_write_block_end(w, b);
            changed = 1;
        }
        core_write_block_end(w, begin);
    }
    if (titled && !title_block) {
        uint32_t begin = core_write_block_begin(w, c->title_view);
        core_write_word(w, 1);
        uint32_t option = core_write_block_begin(w, Resource_SORC);
        core_write_word(w, c->title);
        core_write_block_end(w, option);
        core_write_block_end(w, begin);
        changed = 1;
    }
    for (uint32_t i = 0; extra && i < extra->count; i++) {
        if (bound >> i & 1)
            continue;
        uint32_t begin = core_write_block_begin(w, extra->view + i);
        core_write_word(w, 1);
        uint32_t option = core_write_block_begin(w, Resource_SORC);
        core_write_word(w, extra->source + i);
        core_write_block_end(w, option);
        core_write_block_end(w, begin);
        changed = 1;
    }
    return changed ? w->at - start : 0;
}

/* 1 when the stock template has a view with id `view`. */
static int has_view(uint32_t template, uint32_t view)
{
    uint32_t bytes;
    const void *views = stock(Resource_View, template, &bytes);
    return views &&
           core_block_with_word(views, ViewDescriptor_id, view, &bytes) != NULL;
}

/* Clones a stock layout: every SSin list and the VCvs of instances whose
 * bindings change. Uses ids from `next`. The clone is stored as it is built, so
 * the scratch holds one layout, one SSin and one VCvs. */
int core_clone_layout(const struct layout_clone *c, uint32_t *next, uint8_t *scratch,
                      uint32_t scratch_bytes)
{
    uint32_t bytes, lists;
    const void *slyt = stock(Resource_SLyt, c->stock, &bytes);
    if (!slyt || bytes > scratch_bytes)
        return 0;
    uint8_t *layout_copy = scratch;
    for (uint32_t i = 0; i < bytes; i++)
        layout_copy[i] = ((const uint8_t *)slyt)[i];
    lists = core_blocks_count(slyt);
    for (uint32_t l = 0; l < lists; l++) {
        struct core_block list;
        if (!core_block_at(layout_copy, l, &list))
            return 0;
        uint32_t ssin_bytes;
        const void *ssin =
            stock(Resource_SSin, core_word_at(list.data, 0), &ssin_bytes);
        if (!ssin || bytes + ssin_bytes > scratch_bytes)
            return 0;
        uint8_t *ssin_copy = scratch + bytes;
        for (uint32_t i = 0; i < ssin_bytes; i++)
            ssin_copy[i] = ((const uint8_t *)ssin)[i];
        for (uint32_t n = 0;; n++) {
            struct core_block instance;
            if (!core_block_at(ssin_copy, n, &instance))
                break;
            uint8_t *words = (uint8_t *)instance.data;
            uint32_t template = core_word_at(words, SsinInstance_template);
            uint32_t view_id = core_word_at(words, SsinInstance_view_bindings),
                     vcvs_bytes;
            const void *vcvs =
                view_id ? stock(Resource_VCvs, view_id, &vcvs_bytes) : NULL;
            const struct view_sources *sources =
                c->from && template == c->from ? c->extra : NULL;
            int titled = c->title && has_view(template, c->title_view);
            if (vcvs || sources || titled) {
                struct core_writer measure = {NULL, 0};
                if (rebind_views(&measure, vcvs, c, sources, titled)) {
                    uint8_t *out = scratch + bytes + ssin_bytes;
                    if (bytes + ssin_bytes + measure.at > scratch_bytes)
                        return 0;
                    struct core_writer w = {out, 0};
                    rebind_views(&w, vcvs, c, sources, titled);
                    uint32_t id = (*next)++;
                    set(Resource_VCvs, id, out, w.at);
                    /* The stock instance's frame, keyed by its VCvs id. */
                    uint32_t vcrv_bytes;
                    const void *vcrv =
                        view_id ? stock(Resource_VCrv, view_id, &vcrv_bytes) : NULL;
                    if (vcrv)
                        set(Resource_VCrv, id, vcrv, vcrv_bytes);
                    put_word(words + SsinInstance_view_bindings, id);
                }
            }
            for (uint32_t offset = SsinInstance_template;
                 offset <= SsinInstance_layout_events_id; offset += 4)
                if (c->from && core_word_at(words, offset) == c->from)
                    put_word(words + offset, c->to);
            if (c->bindings && template == c->from)
                put_word(words + SsinInstance_layout_events_id, c->bindings);
        }
        uint32_t list_id = (*next)++;
        set(Resource_SSin, list_id, ssin_copy, ssin_bytes);
        put_word((uint8_t *)list.data, list_id);
    }
    set(Resource_SLyt, c->layout, layout_copy, bytes);
    return 1;
}

int core_clone_screen(uint32_t screen, uint32_t layout, uint32_t controller_screen,
                      uint32_t layouts_screen, uint32_t entries_screen,
                      const struct core_layout_entry *layouts, uint32_t count,
                      const void *events, uint32_t event_bytes, uint8_t *scratch,
                      uint32_t scratch_bytes)
{
    uint32_t bytes, entry_bytes;
    const void *scst = stock(Resource_SCST, controller_screen, &bytes);
    if (!scst)
        return 0;
    set(Resource_SCST, screen, scst, bytes);
    const void *slst = stock(Resource_SLst, layouts_screen, &bytes);
    const void *entries =
        count ? stock(Resource_SLst, entries_screen, &entry_bytes) : NULL;
    if (!slst || bytes + count * (8 + ScreenLayoutEntry_bytes) > scratch_bytes)
        return 0;
    struct core_writer w = {scratch, 0};
    uint32_t words[2] = {
        12, layout}; /* word 0 of the first block: count, bytes, kind before it */
    core_write_copy(&w, slst, bytes, words, 1);
    /* A clone's entry is its stock layout's, which carries the layout kind,
     * with the id replaced. */
    for (uint32_t i = 0; i < count; i++) {
        const uint8_t *entry =
            entries ? core_block_with_word(entries, ScreenLayoutEntry_layout,
                                           layouts[i].stock, &entry_bytes)
                    : NULL;
        if (!entry || entry_bytes != ScreenLayoutEntry_bytes)
            return 0;
        uint32_t begin = core_write_block_begin(&w, 0);
        uint32_t id[2] = {ScreenLayoutEntry_layout, layouts[i].clone};
        core_write_copy(&w, entry, entry_bytes, id, 1);
        core_write_block_end(&w, begin);
    }
    core_write_word_at(&w, 0, core_blocks_count(slst) + count);
    set(Resource_SLst, screen, scratch, w.at);
    set(Resource_CEVT, screen, events, event_bytes);
    return 1;
}

void core_clone_set_style(uint32_t layout, uint32_t template, int16_t enter,
                          int16_t leave)
{
    uint32_t bytes;
    const void *slyt = stock(Resource_SLyt, layout, &bytes);
    for (uint32_t l = 0; slyt && l < core_blocks_count(slyt); l++) {
        struct core_block list, instance;
        if (!core_block_at(slyt, l, &list))
            return;
        const void *ssin = stock(Resource_SSin, core_word_at(list.data, 0), &bytes);
        for (uint32_t n = 0; ssin && core_block_at(ssin, n, &instance); n++) {
            uint8_t *words = (uint8_t *)instance.data;
            if (core_word_at(words, SsinInstance_template) != template)
                continue;
            for (uint32_t b = 0; b < 2; b++) {
                words[SsinInstance_enter_style + b] =
                    (uint8_t)((uint16_t)enter >> (8 * b));
                words[SsinInstance_leave_style + b] =
                    (uint8_t)((uint16_t)leave >> (8 * b));
            }
        }
    }
}

/* Menu pops the screen, holding it returns to the main menu. */
void core_clone_layout_events(struct core_writer *w)
{
    core_write_word(w, 2);
    core_write_event(w, "button.menu.up", "", "navigator.PopTopScreen", NULL, 0);
    core_write_event(w, "button.menu.pressandhold", "", "navigator.PopToMainScreen",
                     NULL, 0);
}

/* An event of a stream: a count, then per event a length-prefixed name, the
 * byte '1', a length-prefixed handler, a word that says whether an action
 * follows, and the length-prefixed action with a count of length-prefixed
 * arguments. Words are unaligned. */
struct event {
    const uint8_t *name;
    uint32_t name_bytes;
    struct core_event binding;
};

static const uint8_t *skip_string(const uint8_t *at)
{
    return at + 4 + core_word_at(at, 0);
}

static const uint8_t *read_event(const uint8_t *at, struct event *e)
{
    e->name_bytes = core_word_at(at, 0);
    e->name = at + 4;
    at = skip_string(at) + 1;
    e->binding.handler_bytes = core_word_at(at, 0);
    e->binding.handler = at + 4;
    at = skip_string(at);
    e->binding.argument = NULL;
    e->binding.argument_bytes = 0;
    if (core_word_at(at, 0)) {
        at = skip_string(at + 4);
        uint32_t arguments = core_word_at(at, 0);
        at += 4;
        if (arguments) {
            e->binding.argument_bytes = core_word_at(at, 0);
            e->binding.argument = at + 4;
        }
        while (arguments--)
            at = skip_string(at);
    } else {
        at += 4;
    }
    return at;
}

/* 1 when the event's name starts with `text`, or equals it with `whole`. */
static int named(const struct event *e, const char *text, int whole)
{
    uint32_t i = 0;
    for (; text[i]; i++)
        if (i >= e->name_bytes || e->name[i] != (uint8_t)text[i])
            return 0;
    return !whole || i == e->name_bytes;
}

uint32_t core_clone_copy_events(struct core_writer *w, const void *stream,
                                const char *name, int whole)
{
    uint32_t copied = 0;
    if (!stream)
        return 0;
    const uint8_t *at = (const uint8_t *)stream + 4;
    for (uint32_t n = core_word_at(stream, 0); n--;) {
        struct event e;
        const uint8_t *start = at;
        at = read_event(at, &e);
        if (!named(&e, name, whole))
            continue;
        core_write_bytes(w, start, (uint32_t)(at - start));
        copied++;
    }
    return copied;
}

int core_clone_find_event(const void *stream, const char *name, struct core_event *out)
{
    if (!stream)
        return 0;
    const uint8_t *at = (const uint8_t *)stream + 4;
    for (uint32_t n = core_word_at(stream, 0); n--;) {
        struct event e;
        at = read_event(at, &e);
        if (!named(&e, name, 1))
            continue;
        *out = e.binding;
        return 1;
    }
    return 0;
}

void core_clone_name_layout(uint32_t layout)
{
    char name[11];
    uint32_t string[CppString_bytes / 4], allocator = 0;
    core_screens_handler_name(name, layout);
    NATIVE_CALL(CppString_InitBytes)(string, name, 10, &allocator);
    *NATIVE_CALL(ResourceNames_FindOrInsertSlot)((void *)ADDR_ResourceNameMap, string) =
        layout;
    NATIVE_CALL(CppString_Destroy)(string);
}

/* Ids of a text page: id screen, +1 layout, +2 title, +3.. layout clones, +8..
 * one source per paragraph, bound to the text template's views by the layout. */
int core_clone_text(struct core_screen *s)
{
    uint32_t next = s->id + 3, rows = CORE_SCREEN_ROWS(s);
    uint8_t *scratch = osos_import_alloc(CORE_CLONE_SCRATCH_BYTES);
    if (!scratch)
        return 0;

    for (uint32_t i = 0; i < s->declaration->text.count; i++)
        core_set_source(rows + i, rows + i, 1);
    if (!s->text_template)
        s->text_template = core_text_template(s);
    uint32_t template = s->text_template;
    if (!template) {
        osos_import_free(scratch);
        return 0;
    }
    core_set_source(s->id + 2, s->id + 2, 1);

    uint32_t none = 0; /* the Legal controller handles Menu itself: no layout events */
    struct layout_clone c = {RES_Settings_Legal_Layout,
                             s->id + 1,
                             RES_StatusBarWhite_Text,
                             s->id + 2,
                             0,
                             RES_Settings_Legal_Template,
                             template,
                             NULL,
                             0};
    int built =
        core_clone_layout(&c, &next, scratch, CORE_CLONE_SCRATCH_BYTES) && next <= rows;
    if (built) {
        set(Resource_SEVT, s->id + 1, &none, 4);
        built = core_clone_screen(s->id, s->id + 1, RES_Settings_Legal_Screen,
                                  RES_Settings_Legal_Screen, 0, NULL, 0, &none, 4,
                                  scratch, CORE_CLONE_SCRATCH_BYTES);
    }
    osos_import_free(scratch);
    return built;
}

/* Copies layout `from` into `to` without the status bar's and the full-screen
 * background's instances. The background would slide out with layer 0. The
 * copy's instance list takes id `list`. */
static int clone_bare(uint32_t from, uint32_t to, uint32_t list, uint8_t *scratch)
{
    uint32_t bytes, ssin_bytes, kept = 0;
    struct core_block block, instance;
    const void *slyt = stock(Resource_SLyt, from, &bytes);
    if (!slyt || core_blocks_count(slyt) != 1 || !core_block_at(slyt, 0, &block))
        return 0;
    const void *ssin = stock(Resource_SSin, core_word_at(block.data, 0), &ssin_bytes);
    if (!ssin || ssin_bytes > CORE_CLONE_SCRATCH_BYTES)
        return 0;
    struct core_writer w = {scratch, 4};
    for (uint32_t n = 0; core_block_at(ssin, n, &instance); n++) {
        uint32_t template = core_word_at(instance.data, SsinInstance_template);
        if (template == RES_StatusBar_Template ||
            template == RES_FullScreenImage_Template)
            continue;
        uint32_t begin = core_write_block_begin(&w, instance.kind);
        core_write_bytes(&w, instance.data, instance.bytes);
        core_write_block_end(&w, begin);
        kept++;
    }
    core_write_word_at(&w, 0, kept);
    set(Resource_SSin, list, scratch, w.at);
    uint32_t words[2] = {12, list}; /* word 0 of the first block */
    w.at = 0;
    core_write_copy(&w, slyt, bytes, words, 1);
    set(Resource_SLyt, to, scratch, w.at);
    return 1;
}

/* A new list isolates a clone. Disk layouts can reuse their instance lists
 * except Loading, whose original list also supplies RVX progress screens. */
int core_strip_status_bar(uint32_t layout, uint32_t list, uint8_t *scratch)
{
    uint32_t bytes, ssin_bytes, kept = 0;
    struct core_block block, instance;
    const void *slyt = stock(Resource_SLyt, layout, &bytes);
    if (!slyt || core_blocks_count(slyt) != 1 || !core_block_at(slyt, 0, &block))
        return 0;
    const void *ssin = stock(Resource_SSin, core_word_at(block.data, 0), &ssin_bytes);
    if (!ssin || ssin_bytes > CORE_CLONE_SCRATCH_BYTES)
        return 0;
    struct core_writer w = {scratch, 4};
    for (uint32_t n = 0; core_block_at(ssin, n, &instance); n++) {
        if (core_word_at(instance.data, SsinInstance_template) == RES_StatusBar_Template)
            continue;
        uint32_t begin = core_write_block_begin(&w, instance.kind);
        core_write_bytes(&w, instance.data, instance.bytes);
        core_write_block_end(&w, begin);
        kept++;
    }
    core_write_word_at(&w, 0, kept);
    int reuse = list == core_word_at(block.data, 0);
    set(Resource_SSin, list, scratch, w.at);
    if (reuse)
        return 1;
    uint32_t words[2] = {12, list};
    w.at = 0;
    core_write_copy(&w, slyt, bytes, words, 1);
    set(Resource_SLyt, layout, scratch, w.at);
    return 1;
}

/* The menus a screen opens over pick how they leave by its layout's kind:
 * sets layout `layout` of screen `screen` to `kind`. The bank's SLst copy is
 * changed in place: a controller created afterwards reads it there. */
static void set_kind(uint32_t screen, uint32_t layout, uint32_t kind)
{
    uint32_t bytes;
    const void *slst = stock(Resource_SLst, screen, &bytes);
    uint8_t *entry = slst ? (uint8_t *)core_block_with_word(
                                slst, ScreenLayoutEntry_layout, layout, &bytes)
                          : NULL;
    if (entry)
        *(uint32_t *)(entry + ScreenLayoutEntry_kind) = kind;
}

/* Ids of a slider or canvas: id screen, +1 layout, +2 title, +3.. layout clones,
 * +8 the bar's or canvas view's source, +9 the value text's or strip's, +10 the
 * layout a screen that reveals itself opens on and +11 its instance list. Both
 * are the Brightness layout over a plain resource screen controller, whose
 * event slot screens.c replaces. The full-screen background stays under a canvas too: Settings
 * shares it, so it holds still when the screen opens or closes. Otherwise it
 * enters into the window on a pop, in front of the layer the leaving screen
 * slides out on.
 *
 * A screen that reveals itself opens as Cover Flow does:
 * - It opens on a layout without the status bar and the full-screen
 *   background, and switches to its full layout when the push ends
 *   (screens.c). The bar then enters as Cover Flow's does.
 * - Its layouts take Cover Flow's kind. The menus it opens over pick how they
 *   leave by that kind, so they slide away on layer 0 as they do for Cover Flow.
 * - Cover Flow draws on a hardware layer of its own. The screen's template
 *   stays still in layer 2, below layer 0, while it enters and leaves. */
static int clone_brightness(struct core_screen *s, uint32_t template,
                            const struct view_sources *views, const void *events,
                            uint32_t event_bytes)
{
    uint32_t next = s->id + 3;
    if (!template)
        return 0;
    uint8_t *scratch = osos_import_alloc(CORE_CLONE_SCRATCH_BYTES);
    if (!scratch)
        return 0;
    int full_canvas = s->declaration->kind == RV_SCREEN_KIND_CANVAS &&
                      !s->declaration->title && !s->declaration->title_text;
    core_set_source(s->id + 2, s->id + 2, 1);
    struct layout_clone c = {RES_Settings_Brightness_Screen_Default,
                             s->id + 1,
                             RES_StatusBar_Title_Text,
                             full_canvas ? 0 : s->id + 2,
                             0,
                             RES_Settings_Brightness_Template,
                             template,
                             views,
                             0};
    int built = core_clone_layout(&c, &next, scratch, CORE_CLONE_SCRATCH_BYTES) &&
                next <= CORE_SCREEN_ROWS(s);
    if (built && full_canvas && next < CORE_SCREEN_ROWS(s))
        built = core_strip_status_bar(s->id + 1, next++, scratch);
    int reveals = s->declaration->transition == RV_TRANSITION_REVEAL;
    struct core_layout_entry bare = {RES_Settings_Brightness_Screen_Default,
                                     s->id + CORE_REVEAL_LAYOUT};
    if (built && reveals) {
        core_clone_set_style(s->id + 1, template, InstanceStyle_StillLayer2,
                             InstanceStyle_StillLayer2);
        built = clone_bare(s->id + 1, bare.clone, bare.clone + 1, scratch);
        set(Resource_SEVT, bare.clone, events, event_bytes);
    }
    if (built) {
        uint32_t none = 0;
        set(Resource_SEVT, s->id + 1, events, event_bytes);
        built = core_clone_screen(
            s->id, s->id + 1, RES_Settings_Legal_Screen, RES_Settings_Brightness_Screen,
            RES_Settings_Brightness_Screen, &bare, (uint32_t)reveals, &none, 4, scratch,
            CORE_CLONE_SCRATCH_BYTES);
    }
    if (built && reveals)
        set_kind(s->id, bare.clone, LayoutKind_CoverFlow);
    osos_import_free(scratch);
    return built;
}

void core_clone_reveal(uint32_t screen, uint32_t template, int over_menu)
{
    set_kind(screen, screen + 1,
             over_menu ? LayoutKind_CoverFlow : LayoutKind_FullScreen);
    int16_t still = over_menu ? InstanceStyle_StillLayer2 : -1;
    core_clone_set_style(screen + 1, template, still, still);
    /* Cover Flow's bar has no style for Cover Flow's kind and takes its kind-0 one. */
    core_clone_set_style(screen + 1, RES_StatusBar_Template,
                         over_menu ? core_templates_enter_style(
                                         RES_NowPlaying_StatusBarWhite_Template, 0)
                                   : -1,
                         -1);
}

/* The stock layout's events: Select pops, as on the Brightness page. */
int core_clone_slider(struct core_screen *s)
{
    uint32_t rows = CORE_SCREEN_ROWS(s), bytes,
             template = core_template(CORE_TEMPLATE_SLIDER);
    const void *events =
        stock(Resource_SEVT, RES_Settings_Brightness_Screen_Default, &bytes);
    struct view_sources views = {template + 1, rows, 2};
    if (!events)
        return 0;
    core_set_source(rows, rows, 1);
    core_set_source(rows + 1, rows + 1, 1);
    return clone_brightness(s, template, &views, events, bytes);
}

/* A canvas's screen: the Brightness layout with the canvas template in the
 * bar's place, Menu popping and held Menu going to the main menu; the canvas
 * controller class (screens.c) sees every other key first. The template's two
 * views bind to the screen's own sources (screens.c). */
int core_clone_canvas(struct core_screen *s)
{
    uint32_t template = core_template(CORE_TEMPLATE_CANVAS);
    struct core_writer measure = {NULL, 0};
    core_clone_layout_events(&measure);
    uint8_t *events = template ? osos_import_alloc(measure.at) : NULL;
    if (!events)
        return 0;
    struct core_writer w = {events, 0};
    core_clone_layout_events(&w);
    uint32_t rows = CORE_SCREEN_ROWS(s);
    struct view_sources views = {template + 1, rows, 2};
    core_set_source(rows, rows, 1);
    core_set_source(rows + 1, rows + 1, 1);
    int built = clone_brightness(s, template, &views, events, w.at);
    osos_import_free(events);
    if (!built)
        return 0;
    set(Resource_SCST, s->id, CORE_CANVAS_FACTORY, sizeof CORE_CANVAS_FACTORY - 1);
    return 1;
}

/* Ids of a dialog: id screen, +1 layout, +2 title, +3.. layout clones, +7 the
 * dialog VLyt, +8 the message's source, +9 the detail's, +10 the buttons', +11..
 * a property per button. The stock EU Volume Limit question with its VLyt's
 * sources replaced and the stock controller class, events and screen events;
 * dialog.c gives the controller Select. The option bar draws one label per
 * entry of its source. */
int core_clone_dialog(struct core_screen *s)
{
    uint32_t next = s->id + 3, layout = s->id + 7, rows = CORE_SCREEN_ROWS(s), bytes,
             event_bytes;
    uint32_t count = s->declaration->dialog.count;
    const uint32_t notice = RES_SettingsMenus_DialogNotice_EULimitConfirmation_Layout;
    const void *vlyt = stock(Resource_VLyt, notice, &bytes);
    const void *tevt = stock(Resource_TEVT, notice, &event_bytes);
    if (!vlyt || !tevt || bytes > CORE_CLONE_SCRATCH_BYTES)
        return 0;
    uint8_t *scratch = osos_import_alloc(CORE_CLONE_SCRATCH_BYTES);
    if (!scratch)
        return 0;
    core_set_source(s->id + 2, s->id + 2, 1);
    core_set_source(rows, rows, 1);
    core_set_source(rows + 1, rows + 1, 1);
    struct core_writer w = {scratch, 0};
    core_write_word(&w, count);
    for (uint32_t i = 0; i < count; i++) {
        uint32_t b = core_write_block_begin(&w, Resource_SORC);
        core_write_word(&w, Service_Settings);
        core_write_word(&w, rows + 3 + i);
        core_write_word(&w, SourceDestination_Title);
        core_write_block_end(&w, b);
    }
    set(Resource_SORC, rows + 2, scratch, w.at);
    /* The message, detail and option bar views take the three sources in that
     * order. */
    static const struct layout_clone none;
    struct view_sources views = {RES_DialogNotice_View, rows, 3};
    w.at = 0;
    rebind_views(&w, vlyt, &none, &views, 0);
    set(Resource_VLyt, layout, scratch, w.at);
    set(Resource_TEVT, layout, tevt, event_bytes);
    struct layout_clone c = {RES_SettingsMenus_EUVolume_Confirmation_Screen_Default,
                             s->id + 1,
                             RES_StatusBarWhite_Text,
                             s->id + 2,
                             0,
                             RES_SettingsMenus_DialogNotice_Template,
                             RES_SettingsMenus_DialogNotice_Template,
                             NULL,
                             layout};
    int built = core_clone_layout(&c, &next, scratch, CORE_CLONE_SCRATCH_BYTES) &&
                next <= layout;
    const void *events =
        stock(Resource_SEVT, RES_SettingsMenus_EUVolume_Confirmation_Screen_Default,
              &event_bytes);
    const void *cevt =
        stock(Resource_CEVT, RES_SettingsMenus_EUVolume_Confirmation_Screen, &bytes);
    if (built && events && cevt) {
        set(Resource_SEVT, s->id + 1, events, event_bytes);
        built = core_clone_screen(
            s->id, s->id + 1, RES_SettingsMenus_EUVolume_Confirmation_Screen,
            RES_SettingsMenus_EUVolume_Confirmation_Screen, 0, NULL, 0, cevt, bytes,
            scratch, CORE_CLONE_SCRATCH_BYTES);
    } else {
        built = 0;
    }
    osos_import_free(scratch);
    return built;
}

/* One view of the disk-mode view layout as a progress screen shows it:
 * `visible` 0 or 1 replaces the view's ViewOption_Visible, -1 keeps it;
 * `source` replaces or adds its SORC option, 0 keeps the stock binding. */
static void rewrite_view(struct core_writer *w, const struct core_block *view,
                         int visible, uint32_t source)
{
    uint32_t count = core_blocks_count(view->data), has_source = 0;
    struct core_block option;
    for (uint32_t o = 0; core_block_at(view->data, o, &option); o++)
        has_source |= option.kind == Resource_SORC;
    uint32_t begin = core_write_block_begin(w, view->kind);
    core_write_word(w, count + (source && !has_source));
    for (uint32_t o = 0; core_block_at(view->data, o, &option); o++) {
        uint32_t b = core_write_block_begin(w, option.kind);
        if (option.kind == ViewOption_Visible && visible >= 0)
            core_write_word(w, (uint32_t)visible);
        else if (option.kind == Resource_SORC && source)
            core_write_word(w, source);
        else
            core_write_bytes(w, option.data, option.bytes);
        core_write_block_end(w, b);
    }
    if (source && !has_source) {
        uint32_t b = core_write_block_begin(w, Resource_SORC);
        core_write_word(w, source);
        core_write_block_end(w, b);
    }
    core_write_block_end(w, begin);
}

/* One layout of a progress screen at `layout`, its clones from `next` up to
 * its view layout at `views`: the stock disk-mode Loading layout, its view
 * layout with the sync arrows in place of the eject icon, the lines on the
 * runtime's sources and the detail line or the bar, which share a place. The
 * sync arrows keep Apple's binding to DiskModeProperty_SyncArrows. */
static int progress_layout(struct core_screen *s, const void *vlyt, uint32_t layout,
                           uint32_t next, uint32_t views, int bar, uint8_t *scratch)
{
    uint32_t rows = CORE_SCREEN_ROWS(s), none = 0;
    struct core_writer w = {scratch, 0};
    struct core_block view;
    core_write_word(&w, core_blocks_count(vlyt));
    for (uint32_t i = 0; core_block_at(vlyt, i, &view); i++) {
        int visible = -1;
        uint32_t source = 0;
        if (view.kind == RES_DiskMode_SyncArrows_Image)
            visible = 1;
        else if (view.kind == RES_DiskMode_DisconnectIcon_Image)
            visible = 0;
        else if (view.kind == RES_DiskMode_Text1)
            source = rows;
        else if (view.kind == RES_DiskMode_Text2)
            visible = !bar, source = rows + 1;
        else if (view.kind == RES_DiskMode_Progress_View)
            visible = bar, source = rows + 2;
        rewrite_view(&w, &view, visible, source);
    }
    set(Resource_VLyt, views, scratch, w.at);
    set(Resource_TEVT, views, &none, 4);
    set(Resource_SEVT, layout, &none, 4);
    uint32_t base = rvx_usb_progress_base();
    struct layout_clone c = {base ? base : RES_DiskMode_ScreenLayout_Loading,
                             layout,
                             RES_StatusBar_Title_Text,
                             s->id + 2,
                             0,
                             RES_DiskMode_View,
                             RES_DiskMode_View,
                             NULL,
                             views};
    return core_clone_layout(&c, &next, scratch, CORE_CLONE_SCRATCH_BYTES) &&
           next <= views;
}

/* Ids of a progress screen: id screen, +1 its layout, +2 title, +3.. layout
 * clones, +7 the view layout, +8 the message's source, +9 the detail's, +10
 * the bar's, and with both a detail and a bar +11 the bar's layout, +12..
 * its clones, +16 its view layout. The first layout shows the detail line
 * when there is one. Over a plain resource screen controller whose event
 * slot progress.c replaces. */
int core_clone_progress(struct core_screen *s)
{
    uint32_t rows = CORE_SCREEN_ROWS(s), bytes, none = 0;
    const struct screen *d = s->declaration;
    uint32_t base = rvx_usb_progress_base();
    const void *vlyt = stock(Resource_VLyt, base ? base : RES_DiskMode_View_Loading, &bytes);
    /* room for the three SORC options rewrite_view may add, 12 bytes each */
    if (!vlyt || bytes + 3 * 12 > CORE_CLONE_SCRATCH_BYTES)
        return 0;
    uint8_t *scratch = osos_import_alloc(CORE_CLONE_SCRATCH_BYTES);
    if (!scratch)
        return 0;
    core_set_source(s->id + 2, s->id + 2, 1);
    for (uint32_t i = 0; i < 3; i++)
        core_set_source(rows + i, rows + i, 1);
    int built = progress_layout(s, vlyt, s->id + 1, s->id + 3, s->id + 7,
                                d->progress.bar && !CORE_PROGRESS_DETAIL(d), scratch);
    /* The screen lists the bar's layout too, or switching to it aborts. */
    struct core_layout_entry bar = {RES_DiskMode_ScreenLayout_Loading,
                                    s->id + CORE_PROGRESS_BAR_LAYOUT};
    uint32_t switches = CORE_PROGRESS_DETAIL(d) && d->progress.bar;
    if (built && switches)
        built = progress_layout(s, vlyt, bar.clone, bar.clone + 1, bar.clone + 5, 1,
                                scratch);
    if (built)
        built =
            core_clone_screen(s->id, s->id + 1, RES_Settings_Legal_Screen,
                              RES_DiskMode_Screen, RES_DiskMode_Screen, &bar, switches,
                              &none, 4, scratch, CORE_CLONE_SCRATCH_BYTES);
    osos_import_free(scratch);
    return built;
}

/* Ids of a stock screen: id screen, +1 layout, +2 title, +3.. layout clones. The
 * stock screen's controller class, list binding and events over a layout clone
 * whose title is the extension's; the stock layout's events are stored under the
 * clone, as the controller's handlers are bound by layout id. */
int core_clone_stock(struct core_screen *s)
{
    static const struct {
        uint32_t screen, layout, title_view;
    } stocks[] = {
        [RV_STOCK_SCREEN_GAMES] = {RES_Games_Menu_Screen, RES_Games_Menu_Layout,
                                   RES_StatusBarWhite_Text},
    };

    uint32_t which = s->declaration->stock.screen, next = s->id + 3, event_bytes,
             cevt_bytes;
    if (which >= sizeof stocks / sizeof stocks[0] || !stocks[which].screen)
        return 0;
    const void *events = stock(Resource_SEVT, stocks[which].layout, &event_bytes);
    const void *cevt = stock(Resource_CEVT, stocks[which].screen, &cevt_bytes);
    if (!events || !cevt)
        return 0;
    uint8_t *scratch = osos_import_alloc(CORE_CLONE_SCRATCH_BYTES);
    if (!scratch)
        return 0;
    core_set_source(s->id + 2, s->id + 2, 1);
    struct layout_clone c = {stocks[which].layout,
                             s->id + 1,
                             stocks[which].title_view,
                             s->id + 2,
                             0,
                             0,
                             0,
                             NULL,
                             0};
    int built = core_clone_layout(&c, &next, scratch, CORE_CLONE_SCRATCH_BYTES) &&
                next <= CORE_SCREEN_ROWS(s);
    if (built) {
        set(Resource_SEVT, s->id + 1, events, event_bytes);
        built = core_clone_screen(s->id, s->id + 1, stocks[which].screen,
                                  stocks[which].screen, 0, NULL, 0, cevt, cevt_bytes,
                                  scratch, CORE_CLONE_SCRATCH_BYTES);
    }
    osos_import_free(scratch);
    return built;
}
