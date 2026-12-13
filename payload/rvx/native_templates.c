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

/* The empty string the text views of the text page and the empty message are
 * bound to until a screen rebinds them; made for the first template that
 * needs it. */
static uint32_t empty_string(void)
{
    static uint32_t id;
    if (!id && (id = core_resource_take(1)) != 0) {
        uint32_t source[6] = {
            1, 12, Resource_SORC, Service_String, id, SourceDestination_Title};
        set(Resource_SORC, id, source, sizeof source);
        set(Resource_String, id, "", 1);
    }
    return id;
}

/* Writes the View resource of a template whose first id is `id`; 0 when a
 * stock view it copies is missing. */
typedef int (*template_writer)(struct core_writer *w, uint32_t id, const void *views);

/* A TMLT's record for layout kind `kind`, or NULL. */
static uint8_t *style_record(const void *tmlt, uint32_t kind)
{
    struct core_block block;
    if (!tmlt || !core_block_at(tmlt, 0, &block) ||
        block.bytes < TemplateResource_styles + (kind + 1) * TemplateStyle_bytes)
        return NULL;
    return (uint8_t *)block.data + TemplateResource_styles + kind * TemplateStyle_bytes;
}

int16_t core_templates_enter_style(uint32_t template, uint32_t kind)
{
    uint32_t bytes;
    const uint8_t *record = style_record(stock(Resource_TMLT, template, &bytes), kind);
    if (!record)
        return -1;
    return (int16_t)(record[TemplateStyle_enter] | record[TemplateStyle_enter + 1]
                                                       << 8);
}

/* Panes of the Main, Music and Videos menus without covers, which have no
 * styles for a full screen. */
static const uint32_t coverless_panes[] = {
    RES_MediaMenuPreview_Template,
    RES_VoiceMemoIcon_Template,
    RES_PreviewArea_MainMenu_Shuffle_Template,
    RES_PreviewArea_MainMenu_Backlight_Template,
    RES_PreviewArea_MainMenu_Sleep_Template,
};

static uint8_t *template_view(uint32_t template)
{
    return NATIVE_CALL(UI_ResolveTemplateView)(NATIVE_CALL(UI_GetLayoutManager)(),
                                               template, NULL);
}

int core_templates_coverless(uint32_t layout)
{
    uint32_t bytes;
    struct core_block list, instance;
    const void *slyt = stock(Resource_SLyt, layout, &bytes);
    for (uint32_t l = 0; slyt && core_block_at(slyt, l, &list); l++) {
        const void *ssin = stock(Resource_SSin, core_word_at(list.data, 0), &bytes);
        for (uint32_t n = 0; ssin && core_block_at(ssin, n, &instance); n++)
            for (uint32_t i = 0; i < sizeof coverless_panes / sizeof coverless_panes[0];
                 i++)
                if (core_word_at(instance.data, SsinInstance_template) ==
                    coverless_panes[i])
                    return 1;
    }
    return 0;
}

/* Apple's templates copy their styles from their TMLT when they are built at
 * UI start, before the first layout shows. Stock gives the menus without
 * covers no styles for a full screen or Cover Flow, so their pane and
 * background show and hide in place while a full screen slides in or out, or
 * Cover Flow leaves. They take these styles:
 * - A pane without covers slides out and back in with the list for a full
 *   screen, by the Settings pane's styles for Settings > About. For Cover Flow
 *   it enters as the pane with covers does and leaves with the list, staying
 *   in place on the window that slides away.
 * - The background returns from a full screen with the Settings pane. For
 *   Cover Flow it leaves and returns in place with the list.
 * - Cover Flow stays on screen until the menu without covers slid back, by
 *   its style for the menu with covers.
 */
static void restyle_templates(void)
{
    const uint8_t *settings = template_view(RES_SettingsPreview_Template);
    const uint8_t *covers = template_view(RES_MenuPreview_Artwork_Template);
    uint8_t *background = template_view(RES_Background_Template);
    uint8_t *flow = template_view(RES_CoverFlow_Template);
    if (settings && covers && background && flow) {
        for (uint32_t i = 0; i < sizeof coverless_panes / sizeof coverless_panes[0];
             i++) {
            uint8_t *pane = template_view(coverless_panes[i]);
            if (!pane)
                continue;
            pane[TemplateView_enter_styles + LayoutKind_FullScreen] =
                settings[TemplateView_enter_styles + LayoutKind_FullScreen];
            pane[TemplateView_leave_styles + LayoutKind_FullScreen] =
                settings[TemplateView_leave_styles + LayoutKind_FullScreen];
            /* The pane with covers enters by its entry 0 for Cover Flow's kind. */
            pane[TemplateView_enter_styles + LayoutKind_CoverFlow] =
                covers[TemplateView_enter_styles];
            pane[TemplateView_leave_styles + LayoutKind_CoverFlow] =
                InstanceStyle_InPlaceAfterSlides;
        }
        background[TemplateView_enter_styles + LayoutKind_FullScreen] =
            settings[TemplateView_enter_styles + LayoutKind_FullScreen];
        background[TemplateView_enter_styles + LayoutKind_CoverFlow] =
            InstanceStyle_InPlace;
        background[TemplateView_leave_styles + LayoutKind_CoverFlow] =
            InstanceStyle_InPlaceAfterSlides;
        flow[TemplateView_leave_styles + LayoutKind_SplitList] =
            flow[TemplateView_leave_styles + LayoutKind_Menu];
    }
}

/* The templates take their styles on the first prepared layout. */
static u32 restyle(u32 manager, u32 layout, const void *next)
{
    static uint8_t count;
    if (count < 3u) {
        count++;
        if (count == 1u)
            rvx_boot_log_sync_flush(1);
        rvx_boot_log_u32("20 UI: DISPLAY_LAYOUT #", count);
        if (count == 1u) {
            rvx_boot_log("21 UI: RESTYLE_TEMPLATES");
            restyle_templates();
            rvx_boot_log("22 UI: CALL NEXT LAYOUT #1");
        }
        u32 r = rvx_next(next, manager, layout, 0, 0, 0, 0);
        rvx_boot_log_u32("23 UI: LAYOUT RETURNED #", count);
        if (count >= 2u) {
            rvx_boot_log_sync_flush(0);
            rvx_boot_log_done();
        }
        return r;
    }
    return rvx_next(next, manager, layout, 0, 0, 0, 0);
}

static const struct rvx_hook restyle_hook = {
    0xd21f3e6a /* UI_DisplayPreparedLayout_call */, (u32)restyle, 0, 0, 0};

void core_templates_register(void)
{
    rvx_bind_core(&restyle_hook);
}

/* Stock firmware gives the Brightness template enter and leave styles only for
 * a split list (the window slides in from the right and back out); template
 * `id`'s copy gets them for every list kind a core screen opens from. The
 * bank's copy is changed in place, before the template is built from it. */
static void slide_like_brightness(uint32_t id)
{
    static const uint8_t kinds[] = {LayoutKind_Menu, LayoutKind_SplitList,
                                    LayoutKind_List};
    uint32_t bytes;
    const uint8_t *from =
        style_record(stock(Resource_TMLT, RES_Settings_Brightness_Template, &bytes),
                     LayoutKind_SplitList);
    const void *copy = stock(Resource_TMLT, id, &bytes);
    struct core_block block;
    if (!from || !copy || !core_block_at(copy, 0, &block))
        return;
    for (uint32_t i = 0; i < sizeof kinds; i++) {
        uint8_t *to = style_record(copy, kinds[i]);
        if (!to)
            return;
        for (uint32_t b = 0; b < 2; b++) {
            to[TemplateStyle_enter + b] = from[TemplateStyle_enter + b];
            to[TemplateStyle_leave + b] = from[TemplateStyle_leave + b];
        }
    }
    ((uint8_t *)block.data)[TemplateResource_has_styles] = 1;
}

/* A template's container carries its View's id with the top bit set, which is
 * how UI_FindTemplateView finds it among the owner's children. */
#define CONTAINER_ID 0x80000000u

/* A view draws its children in list order. Moves `template`, the last of its
 * parent's children, to just before the status bar's template, so the bar
 * draws over it. */
static void below_status_bar(uint8_t *template)
{
    uint8_t *parent = RV_FIELD(template, View_parent, uint8_t *);
    uint32_t count = RV_FIELD(parent, View_child_count, uint32_t);
    uint8_t **children = RV_FIELD(parent, View_child_items, uint8_t **);
    uint32_t bar = count;
    for (uint32_t i = 0; children && i < count && bar == count; i++)
        if (children[i] && RV_FIELD(children[i], View_id, uint32_t) ==
                               (CONTAINER_ID | RES_StatusBar_Template))
            bar = i;
    if (bar == count || children[count - 1] != template)
        return;
    for (uint32_t i = count - 1; i > bar; i--)
        children[i] = children[i - 1];
    children[bar] = template;
}

/* Builds the template of View `id` as UI_InitializeViewTemplates builds each
 * stock one: a zeroed options block whose edge offsets are the owner's bounds
 * (its parent's when it has one), the owner as event target when it has one,
 * and the standard kind. The owner's children are walked in order when a
 * template is looked up, so one appended now is found. 0 when Apple hands no
 * template view back.
 *
 * A template's views attach while their parent is still unknown to them, so
 * they wait for the owner's enable and show passes, which at UI start follow
 * the enumeration; the first layout then hides every template it does not
 * show. A template built now gets the same three steps, or its views never
 * leave the waiting state and a layout showing them finds nothing to show. */
static int construct(uint32_t id, int under_status_bar)
{
    uint8_t *owner = RV_FIELD(NATIVE_CALL(UI_GetLayoutManager)(),
                              LayoutManager_template_owner, uint8_t *);
    uint8_t *parent = RV_FIELD(owner, View_parent, uint8_t *);
    const uint8_t *bounds = (parent ? parent : owner) + View_bounds;
    uint32_t *options = osos_import_alloc(ViewOptions_bytes);
    if (!options)
        return 0;
    options[ViewOptions_left_offset / 4] = RV_FIELD(bounds, Rect_left, uint32_t);
    options[ViewOptions_top_offset / 4] = RV_FIELD(bounds, Rect_top, uint32_t);
    options[ViewOptions_bottom_offset / 4] = RV_FIELD(bounds, Rect_bottom, uint32_t);
    options[ViewOptions_right_offset / 4] = RV_FIELD(bounds, Rect_right, uint32_t);
    int (*has_target)(void *) =
        RV_FIELD(RV_FIELD(owner, 0, void **), View_has_event_target_method, void *);
    void *built = NATIVE_CALL(UI_CreateTemplateFromResource)(
        RV_FIELD(owner, TemplateOwner_context, void *), owner,
        has_target(owner) ? owner : NULL, options, id, 0);
    osos_import_free(options);
    uint8_t *view =
        built ? NATIVE_CALL(Object_GetInterface)(built, Interface_Template) : NULL;
    if (!view)
        return 0;
    view[TemplateView_kind] = TemplateKind_Standard;
    uint8_t *root = RV_FIELD(view, View_parent, uint8_t *);
    void **methods = RV_FIELD(root, 0, void **);
    void (*enabled)(void *, int) =
        RV_FIELD(methods, View_parent_enabled_method, void *);
    void (*shown)(void *, int) = RV_FIELD(methods, View_parent_shown_method, void *);
    void (*show)(void *, int) = RV_FIELD(methods, View_show_method, void *);
    enabled(root, 1);
    shown(root, 1);
    show(root, 0);
    if (under_status_bar)
        below_status_bar(root);
    return 1;
}

/* The stock Settings pane keeps its background BMap between layouts. Give RVX
 * its own instance so hiding a row's artwork cannot clear the stock tile. */
uint32_t core_pane_template(void)
{
    static uint32_t pane;
    if (pane)
        return pane;
    uint32_t id = core_resource_take(1), size;
    if (!id)
        return 0;
    const uint32_t types[] = {Resource_View, Resource_TMLT};
    for (unsigned i = 0; i < sizeof types / sizeof types[0]; i++) {
        const void *data = stock(types[i], RES_SettingsPreview_Template, &size);
        if (!data)
            return 0;
        set(types[i], id, data, size);
    }
    if (construct(id, 0))
        pane = id;
    return pane;
}

/* Takes `ids` ids, writes the View with `write` (measured first), stores it
 * with the stock template's TMLT and builds the template from them. The bank
 * keeps the only copy of the View: the template builds its child views from
 * it. 0 when a stock resource is missing or the heap is full. */
static uint32_t build(uint32_t stock_template, uint32_t ids, template_writer write)
{
    uint32_t bytes;
    const void *views = stock(Resource_View, stock_template, &bytes);
    struct core_writer w = {NULL, 0};
    if (!views || !write(&w, 0, views))
        return 0;
    uint32_t id = core_resource_take(ids);
    if (!id)
        return 0;
    w.out = osos_import_alloc(w.at);
    if (!w.out)
        return 0;
    w.at = 0;
    write(&w, id, views);
    set(Resource_View, id, w.out, w.at);
    osos_import_free(w.out);
    const void *tmlt = stock(Resource_TMLT, stock_template, &bytes);
    if (tmlt)
        set(Resource_TMLT, id, tmlt, bytes);
    return id;
}

/* Text page: the stock Legal template's second block is a paragraph, its last
 * the bottom margin; each paragraph hangs below the one before. View offsets
 * count from the template's top edge under the title bar, so the first
 * paragraph keeps the stock page's 15 px top margin. */
#define TEXT_TOP 15
#define PARAGRAPH_GAP 12

static int write_text(struct core_writer *w, uint32_t t, const void *views,
                      uint32_t rows, uint32_t count)
{
    struct core_block paragraph, margin;
    if (!core_block_at(views, 1, &paragraph) ||
        !core_block_at(views, core_blocks_count(views) - 1, &margin))
        return 0;
    core_write_word(w, count + 1);
    uint32_t previous = 0;
    for (uint32_t i = 0; i < count; i++) {
        uint32_t id = t + 1 + i;
        uint32_t words[10] = {ViewDescriptor_top_offset,
                              previous ? PARAGRAPH_GAP : TEXT_TOP,
                              ViewDescriptor_top_reference_view,
                              previous,
                              ViewDescriptor_top_anchor_mode,
                              previous ? AnchorMode_Bottom : 0,
                              ViewDescriptor_id,
                              id,
                              TextViewDescriptor_source,
                              rows + i};
        uint32_t begin = core_write_block_begin(w, paragraph.kind);
        core_write_copy(w, paragraph.data, paragraph.bytes, words, 5);
        core_write_block_end(w, begin);
        previous = id;
    }
    uint32_t words[4] = {ViewDescriptor_top_reference_view, previous, ViewDescriptor_id,
                         t + 1 + count};
    uint32_t begin = core_write_block_begin(w, margin.kind);
    core_write_copy(w, margin.data, margin.bytes, words, 2);
    core_write_block_end(w, begin);
    return 1;
}

/* The Calendar empty-day message without its background image. */
static int write_empty(struct core_writer *w, uint32_t t, const void *views)
{
    uint32_t bytes;
    const void *text =
        core_block_with_word(views, ViewDescriptor_id, RES_Calendar_Empty_Text, &bytes);
    uint32_t source = empty_string();
    if (!text || !source)
        return 0;
    core_write_word(w, 1);
    uint32_t words[] = {ViewDescriptor_id, t + 1, TextViewDescriptor_source, source};
    uint32_t begin = core_write_block_begin(w, 0);
    core_write_copy(w, text, bytes, words, 2);
    core_write_block_end(w, begin);
    return 1;
}

/* Slider: the Brightness bar and value text with new ids. They keep the stock
 * sources, the brightness properties Apple's own template binds at boot. */
static int write_slider(struct core_writer *w, uint32_t t, const void *views)
{
    static const uint32_t stock_views[2] = {RES_Settings_Brightness_Bar,
                                            RES_Settings_Brightness_Value_Text};
    static const uint32_t types[2] = {ViewType_Progress, ViewType_Text};
    core_write_word(w, 2);
    for (uint32_t i = 0; i < 2; i++) {
        uint32_t bytes;
        const uint8_t *view =
            core_block_with_word(views, ViewDescriptor_id, stock_views[i], &bytes);
        if (!view || core_word_at(view, ViewDescriptor_type) != types[i])
            return 0;
        uint32_t words[2] = {ViewDescriptor_id, t + 1 + i};
        uint32_t begin = core_write_block_begin(w, types[i]);
        core_write_copy(w, view, bytes, words, 1);
        core_write_block_end(w, begin);
    }
    return 1;
}

/* Canvas: two copies of the full-screen image view with the canvas type. The
 * first is the canvas below the title bar; the second is the strip behind the
 * bar, where the runtime paints only the background. The template sits under
 * the status bar's (below_status_bar). Zero edge offsets with mode 0 fill the
 * parent. */
static int write_canvas(struct core_writer *w, uint32_t t, const void *views)
{
    struct core_block image;
    if (!core_block_at(views, 0, &image) || image.bytes < View_options_bytes)
        return 0;
    uint32_t canvas[] = {ViewDescriptor_top_offset, RVX_TITLE_BAR,
                         ViewDescriptor_id,         t + 1,
                         ViewDescriptor_type,       CORE_VIEW_CANVAS};
    uint32_t strip[] = {ViewDescriptor_bottom_offset,
                        RVX_TITLE_BAR,
                        ViewDescriptor_bottom_anchor_mode,
                        AnchorMode_Height,
                        ViewDescriptor_id,
                        t + 2,
                        ViewDescriptor_type,
                        CORE_VIEW_CANVAS};
    core_write_word(w, 2);
    uint32_t begin = core_write_block_begin(w, CORE_VIEW_CANVAS);
    core_write_copy(w, image.data, image.bytes, canvas,
                    sizeof canvas / sizeof canvas[0] / 2);
    core_write_block_end(w, begin);
    begin = core_write_block_begin(w, CORE_VIEW_CANVAS);
    core_write_copy(w, image.data, image.bytes, strip,
                    sizeof strip / sizeof strip[0] / 2);
    core_write_block_end(w, begin);
    return 1;
}

static const void *copy_second; /* views appended to the stock ones by write_copy */
static int copy_replaced; /* view replaced by an image view in its box, -1 for none */

/* View `i` of the stock template, then of the second one. */
static int copied_view(const void *views, uint32_t i, struct core_block *view)
{
    uint32_t count = core_blocks_count(views);
    const void *from = i < count ? views : copy_second;
    return from && core_block_at(from, i < count ? i : i - count, view) &&
           view->bytes >= ViewDescriptor_id + 4;
}

/* Every view of the stock template, then of the second one, with the id after
 * `t` that its position has; an edge anchored to another copied view stays
 * anchored to its copy. The replaced view becomes the Games pane's image view
 * in the replaced view's box: its four edges, each an offset, a reference view
 * and an anchor mode. */
static int write_copy(struct core_writer *w, uint32_t t, const void *views)
{
    static const uint8_t edges[4][3] = {
        {ViewDescriptor_left_offset, ViewDescriptor_left_reference_view,
         ViewDescriptor_left_anchor_mode},
        {ViewDescriptor_top_offset, ViewDescriptor_top_reference_view,
         ViewDescriptor_top_anchor_mode},
        {ViewDescriptor_bottom_offset, ViewDescriptor_bottom_reference_view,
         ViewDescriptor_bottom_anchor_mode},
        {ViewDescriptor_right_offset, ViewDescriptor_right_reference_view,
         ViewDescriptor_right_anchor_mode},
    };
    struct core_block view, other, image;
    uint32_t bytes, count = core_blocks_count(views) +
                            (copy_second ? core_blocks_count(copy_second) : 0);
    const void *games = stock(Resource_View, RES_ExtrasPreview_Games_Template, &bytes);
    if (copy_replaced >= 0 && !(games && core_block_at(games, 0, &image)))
        return 0;
    core_write_word(w, count);
    for (uint32_t i = 0; i < count; i++) {
        if (!copied_view(views, i, &view))
            return 0;
        uint32_t words[26];
        words[0] = ViewDescriptor_id;
        words[1] = t + 1 + i;
        for (uint32_t e = 0; e < 4; e++)
            for (uint32_t f = 0; f < 3; f++) {
                uint32_t value = core_word_at(view.data, edges[e][f]);
                for (uint32_t j = 0; f == 1 && value && j < count; j++)
                    if (copied_view(views, j, &other) &&
                        core_word_at(other.data, ViewDescriptor_id) == value)
                        value = t + 1 + j;
                words[2 + 2 * (3 * e + f)] = edges[e][f];
                words[3 + 2 * (3 * e + f)] = value;
            }
        const struct core_block *from = (int)i == copy_replaced ? &image : &view;
        uint32_t begin = core_write_block_begin(w, from->kind);
        core_write_copy(w, from->data, from->bytes, words, 13);
        core_write_block_end(w, begin);
    }
    return 1;
}

/* The copies made so far, for rvx_stock_view. */
static struct {
    uint32_t id, stock, second, views;
    int replaced;
} copies[8];

static unsigned copies_made;

uint32_t core_templates_copy(uint32_t stock_template, uint32_t second_template,
                             int replaced)
{
    uint32_t bytes, ids;
    const void *views = stock(Resource_View, stock_template, &bytes);
    copy_second =
        second_template ? stock(Resource_View, second_template, &bytes) : NULL;
    copy_replaced = replaced;
    if (!views || (second_template && !copy_second) ||
        copies_made == sizeof copies / sizeof copies[0])
        return 0;
    ids = 1 + core_blocks_count(views) +
          (copy_second ? core_blocks_count(copy_second) : 0);
    uint32_t id = build(stock_template, ids, write_copy);
    if (!id || !construct(id, 0))
        return 0;
    copies[copies_made].id = id;
    copies[copies_made].stock = stock_template;
    copies[copies_made].second = second_template;
    copies[copies_made].views = ids - 1;
    copies[copies_made].replaced = replaced;
    copies_made++;
    return id;
}

uint32_t rvx_stock_view(uint32_t view)
{
    uint32_t bytes;
    struct core_block block;
    for (unsigned c = 0; c < copies_made; c++) {
        uint32_t i = view - (copies[c].id + 1);
        if (i >= copies[c].views)
            continue;
        const void *views = stock(Resource_View, copies[c].stock, &bytes);
        uint32_t count = views ? core_blocks_count(views) : 0;
        if ((int)i == copies[c].replaced) { /* the Games pane's image view */
            views = stock(Resource_View, RES_ExtrasPreview_Games_Template, &bytes);
            i = 0;
        } else if (i >= count) {
            views = copies[c].second ? stock(Resource_View, copies[c].second, &bytes)
                                     : NULL;
            i -= count;
        }
        if (views && core_block_at(views, i, &block) &&
            block.bytes >= ViewDescriptor_id + 4)
            return core_word_at(block.data, ViewDescriptor_id);
    }
    return view;
}

uint32_t core_text_template(struct core_screen *s)
{
    uint32_t count = s->declaration->text.count, size;
    const void *views = stock(Resource_View, RES_Settings_Legal_Template, &size);
    if (!views)
        return 0;
    struct core_writer w = {0};
    uint32_t rows = CORE_SCREEN_ROWS(s);
    if (!write_text(&w, 0, views, rows, count))
        return 0;
    uint32_t id = core_resource_take(count + 2);
    if (!id || !(w.out = osos_import_alloc(w.at)))
        return 0;
    w.at = 0;
    write_text(&w, id, views, rows, count);
    set(Resource_View, id, w.out, w.at);
    osos_import_free(w.out);
    const void *tmlt = stock(Resource_TMLT, RES_Settings_Legal_Template, &size);
    if (!tmlt)
        return 0;
    set(Resource_TMLT, id, tmlt, size);
    return construct(id, 0) ? id : 0;
}

static const struct {
    uint32_t stock, ids;
    template_writer write;
    uint8_t slides;
} templates[CORE_TEMPLATES] = {
    [CORE_TEMPLATE_SLIDER] = {RES_Settings_Brightness_Template, 3, write_slider, 1},
    [CORE_TEMPLATE_EMPTY] = {RES_Calendar_Empty_Template, 2, write_empty, 0},
    [CORE_TEMPLATE_CANVAS] = {RES_FullScreenImage_Template, 3, write_canvas, 1},
};

static uint32_t built[CORE_TEMPLATES]; /* 0 until built */

uint32_t core_template(enum core_template which)
{
    if (built[which])
        return built[which];
    uint32_t id =
        build(templates[which].stock, templates[which].ids, templates[which].write);
    if (id && templates[which].slides)
        slide_like_brightness(id);
    if (id && construct(id, which == CORE_TEMPLATE_CANVAS))
        built[which] = id;
    return built[which];
}
