/* SPDX-License-Identifier: GPL-3.0-only */
#include "native_ui.h"
#include "cfw.h"
#include "patch.h"
#include "usb_mode.h"
#include "../../rvx-sdk/rv_libc.h"
#include "../../rvx-sdk/rv_sites.h"

enum { USB_VIEW = 0x72767875, CAPTION_W = 304, CAPTION_H = 26 };

struct bitmap_header {
    uint16_t format, flags, stride, depth;
    int32_t bounds[4];
    uint32_t bytes;
};

_Static_assert(sizeof(struct bitmap_header) == BMap_payload, "BMap header");

#include "usb_symbols.h"

struct label {
    uint32_t resource;
    const char *english;
    const struct bitmap_header *fallback;
};

/* 2.0.5 App_HandleDiskGranted switches to Disconnected ("Ejecting" / "You
 * may now disconnect"). Music loading then switches to Loading ("OK to
 * Disconnect") until App_ExitDiskMode. Neither permission to unplug nor
 * layout changes are inferred from USB traffic or cable presence. */
static const struct {
    uint32_t layout, instances, views;
    const struct bitmap_header *icon;
    struct label title;
} screens[] = {
    {RES_DiskMode_ScreenLayout_Connected, RES_DiskMode_ScreenLayout_Connected_Instances,
     RES_DiskMode_View_Connected, &usb_cable.header,
     {RES_DiskMode_Connected_String, "Connected", &usb_title.header}},
    {RES_DiskMode_ScreenLayout_Synchronizing, RES_DiskMode_ScreenLayout_Synchronizing_Instances,
     RES_DiskMode_View_Synchronizing, &usb_sync.header,
     {RES_DiskMode_Synchronizing_String, "Synchronizing", &usb_sync_title.header}},
    {RES_DiskMode_ScreenLayout_Disconnected, RES_DiskMode_ScreenLayout_Disconnected_Instances,
     RES_DiskMode_View_Disconnected, &usb_eject.header,
     {RES_DiskMode_EjectingPleaseWait_String, "Ejecting", &usb_eject_title.header}},
    {RES_DiskMode_ScreenLayout_Loading, RES_DiskMode_ScreenLayout_Loading_Instances,
     RES_DiskMode_View_Loading, &usb_safe.header,
     {RES_DiskMode_Loading_String, "OK to Disconnect", &usb_safe_title.header}},
};

enum { SCREEN_COUNT = sizeof screens / sizeof screens[0] };
static uint32_t first_canvas;
static uintptr_t view_table[3 + View_vtable_bytes / 4];
static struct caption {
    const char *text;
    struct bitmap_header *mask;
} titles[SCREEN_COUNT];

static void warm_font(uint32_t font[2], const char *text)
{
    /* Font_Construct returns the Font pointer with one flag in its low bit. */
    void *face = (void *)(font[0] & ~1u);
    if (!face)
        return;
    void **vtable = *(void ***)face;
    if (!((int (*)(void *))vtable[Font_uses_glyph_set_method / 4])(face))
        return;
    ((void (*)(void *))vtable[Font_open_method / 4])(face);
    void *set = ((void *(*)(void *))vtable[Font_glyph_set_method / 4])(face);
    NATIVE_CALL(BitSet_AddUtf8)(set, text);
    uint32_t built = 0;
    ((int (*)(void *, uint32_t, uint32_t *))vtable[Font_build_glyphs_method / 4])(
        face, GlyphStrikeKind_Append, &built);
}

/* Take masks only for translations, while the player still owns the disk.
 * The English masks and symbols are already resident. */
static void render_caption(struct caption *c, struct bitmap_header *scratch, const char *text)
{
    *scratch = (struct bitmap_header){.format = BMapFormat_BGRA8888,
                                     .stride = CAPTION_W * 4,
                                     .depth = 32,
                                     .bounds = {0, 0, CAPTION_H, CAPTION_W},
                                     .bytes = CAPTION_W * CAPTION_H * 4};
    uint32_t *pixels = (uint32_t *)(scratch + 1);
    uint32_t bitmap[Bitmap_bytes / 4], gc[GraphicsContext_bytes / 4], font[2];
    NATIVE_CALL(Bitmap_Construct)(bitmap);
    NATIVE_CALL(GraphicsContext_InitFromBitmapResource)(gc, bitmap, scratch);
    osos_font_construct(font, "Helvetica", 0x4b, 1);
    warm_font(font, text);
    osos_graphics_set_font(gc, font);
    int width = osos_graphics_text_width(gc, text);
    if (width > CAPTION_W - 4) {
        osos_font_construct(font, "Helvetica", 0x30, 0);
        warm_font(font, text);
        osos_graphics_set_font(gc, font);
        width = osos_graphics_text_width(gc, text);
    }

    /* A translation too wide even at the smaller size always falls back.
     * A failed measurement or allocation should retry on the next attach. */
    int stride = 0;
    if (width > CAPTION_W - 4) {
        c->text = text;
    } else if (width > 0) {
        width += 4;
        stride = (width + 3) & ~3;
        c->mask = osos_import_alloc(BMap_payload + stride * CAPTION_H);
    }
    struct bitmap_header *mask = c->mask;
    if (mask) {
        for (unsigned i = 0; i < CAPTION_W * CAPTION_H; i++)
            pixels[i] = 0xffffffff;
        static const uint8_t black[] = {0, 0, 0, 255};
        osos_graphics_set_color(gc, black);
        osos_graphics_set_mode(gc, GraphicsDrawMode_Text);
        int ascent = osos_graphics_font_ascent(gc);
        int descent = osos_graphics_font_descent(gc);
        osos_graphics_set_pen(gc, 2, (CAPTION_H + ascent - descent) / 2);
        osos_graphics_draw_text(gc, text);
    }
    NATIVE_CALL(GraphicsContext_Destroy)(gc);
    NATIVE_CALL(Bitmap_Destroy)(bitmap);
    if (!mask)
        return;
    *mask = (struct bitmap_header){.format = BMapFormat_Mask8,
                                   .stride = stride,
                                   .depth = 8,
                                   .bounds = {0, 0, CAPTION_H, width},
                                   .bytes = stride * CAPTION_H};
    uint8_t *out = (uint8_t *)(mask + 1);
    for (int y = 0; y < CAPTION_H; y++)
        for (int x = 0; x < width; x++)
            out[y * stride + x] = 255 - (pixels[y * CAPTION_W + x] & 255);
    c->text = text;
}

static const char *translation(const struct label *label)
{
    if (label->resource == RES_DiskMode_Connected_String) {
        const char *custom = rvx_text(NULL, CORE_TEXT(usb_mode, connected));
        if (*custom && !cfw_string_equal(custom, "USB Connected"))
            return custom;
    }
    const char *text = (const char *)osos_ui_string(label->resource);
    return text && *text && !cfw_string_equal(text, label->english) ? text : NULL;
}

static uint32_t show(uint32_t app, const void *next)
{
    /* A repeated request can return to Connected after the disk was handed
     * off. Keep using the masks already built for that session. */
    if (!RV_FIELD((void *)app, App_in_disk_mode, uint8_t) &&
        RV_FIELD((void *)ADDR_StorageArbiter, StorageArbiter_owner, void *) ==
            (void *)ADDR_DiskClient) {
        /* A native language bank can reuse an address for different text. */
        static char locale[8];
        const char *language = rvx_text_locale();
        int changed = !cfw_string_equal(locale, language);
        if (changed)
            core_put_text(locale, locale + sizeof locale, language);
        struct bitmap_header *scratch = NULL;
        int attempted = 0;
        for (unsigned i = 0; i < SCREEN_COUNT; i++) {
            struct caption *c = &titles[i];
            const char *text = translation(&screens[i].title);
            if (!changed && text == c->text)
                continue;
            if (c->mask)
                osos_import_free(c->mask);
            *c = (struct caption){0};
            if (!text)
                continue;
            if (!attempted) {
                attempted = 1;
                scratch = osos_import_alloc(BMap_payload + CAPTION_W * CAPTION_H * 4);
            }
            if (scratch)
                render_caption(c, scratch, text);
        }
        if (scratch)
            osos_import_free(scratch);
    }
    return rvx_next(next, app, 0, 0, 0, 0, 0);
}

static void centered(int width, int y, const struct bitmap_header *mask, uint32_t color)
{
    rv_gfx_bmap_rows((width - mask->bounds[3]) / 2, y, mask, mask->bounds[2], color);
}

static PATCH_ARM void draw(void *view, void *arg, const int32_t *clip)
{
    (void)arg;
    (void)clip;
    uint32_t gc[GraphicsContext_bytes / 4];
    int32_t bounds[4];
    osos_graphics_construct(gc);
    osos_view_bind_graphics(view, gc);
    osos_view_local_rect(view, bounds);
    rvx_begin_draw(gc, bounds);

    int width = bounds[3] - bounds[1], height = bounds[2] - bounds[0];
    unsigned i = RV_FIELD(view, View_id, uint32_t) - first_canvas;
    int center = height / 2;
    rv_gfx_fill(&(struct rv_rect){0, 0, width, height}, 0xff000000);
    centered(width, center - 48, screens[i].icon, 0xffffffff);
    centered(width, center + 19, titles[i].mask ? titles[i].mask : screens[i].title.fallback,
             0xffffffff);
    rvx_end_draw();
}

static PATCH_ARM void *create(void *owner, void *parent, void *target, const void *desc)
{
    (void)owner;
    uint32_t options[ViewOptions_bytes / 4] = {0};
    osos_view_init_options(desc, options);
    void *view = osos_view_construct(osos_cpp_new(View_bytes), parent, target, options);
    if (view)
        *(uintptr_t **)view = view_table + 3;
    return view;
}

static void visible(struct core_writer *w, uint32_t id, uint8_t show)
{
    uint32_t view = core_write_block_begin(w, id);
    core_write_word(w, 1);
    uint32_t option = core_write_block_begin(w, ViewOption_Visible);
    core_write_bytes(w, &show, sizeof show);
    core_write_block_end(w, option);
    core_write_block_end(w, view);
}

/* RVX progress screens clone Loading. Keep its original status bar/list,
 * bindings and views available to them, with all USB canvases hidden. */
uint32_t rvx_usb_progress_base(void)
{
    return first_canvas;
}

static const struct rvx_hook show_hook = {RV_SITE_App_ShowDiskModeScreen_entry,
                                          (uint32_t)show, 0, RV_HOOK_MODE_FILTER, 0};

/* SetResource returns void. Verify that all disk layouts hide Apple's
 * arrows before suppressing even the disk controller's own timer tick. */
static int install_views(uint32_t type, uint32_t id, const struct core_writer *w)
{
    native_set(type, id, w->out, w->at);
    uint32_t bytes;
    const void *installed = osos_resource_get(rvx_bank, type, id, &bytes);
    return installed && bytes == w->at && !memcmp(installed, w->out, bytes);
}

void rvx_usb_screen_bind(void)
{
    cfw_usb_screen_bound = 0;
    uint32_t bytes, view_bytes, loading_bytes, layout_bytes;
    const void *views =
        osos_resource_get(rvx_bank, Resource_View, RES_DiskMode_View, &view_bytes);
    const void *full =
        osos_resource_get(rvx_bank, Resource_View, RES_FullScreenImage_Template, &bytes);
    const void *loading = osos_resource_get(rvx_bank, Resource_VLyt,
                                            RES_DiskMode_View_Loading, &loading_bytes);
    const void *layout = osos_resource_get(
        rvx_bank, Resource_SLyt, RES_DiskMode_ScreenLayout_Loading, &layout_bytes);
    struct core_block canvas;
    if (!views || !full || !loading || !layout || !core_block_at(full, 0, &canvas) ||
        canvas.bytes < ViewOptions_bytes ||
        view_bytes + SCREEN_COUNT * (8 + ViewOptions_bytes) > CORE_CLONE_SCRATCH_BYTES ||
        loading_bytes + SCREEN_COUNT * 24 > CORE_CLONE_SCRATCH_BYTES)
        return;
    struct core_writer w = {osos_import_alloc(CORE_CLONE_SCRATCH_BYTES), 0};
    if (!w.out)
        return;
    uint32_t base = core_resource_take(SCREEN_COUNT);
    if (!base || rvx_bind_core(&show_hook) != OK) {
        osos_import_free(w.out);
        return;
    }
    first_canvas = base;
    rvx_copy_view_methods(view_table, sizeof view_table / sizeof *view_table);
    view_table[3 + View_draw_method / 4] = (uintptr_t)draw;
    osos_register_view_factory(USB_VIEW, create);

    native_set(Resource_SLyt, base, layout, layout_bytes);
    core_write_bytes(&w, loading, loading_bytes);
    core_write_word_at(&w, 0, core_blocks_count(loading) + SCREEN_COUNT);
    for (unsigned i = 0; i < SCREEN_COUNT; i++)
        visible(&w, base + i, 0);
    native_set(Resource_VLyt, base, w.out, w.at);

    /* Leave Apple's SwitchTo... events in place. Each layout shows only its
     * own canvas, including when another connection interrupts the reload. */
    w.at = 0;
    core_write_word(&w, core_blocks_count(views) + SCREEN_COUNT);
    struct core_block view;
    for (unsigned v = 0; core_block_at(views, v, &view); v++)
        visible(&w, core_word_at(view.data, ViewDescriptor_id), 0);
    uint32_t canvases = w.at;
    int replaced = 1;
    for (unsigned i = 0; i < SCREEN_COUNT; i++) {
        w.at = canvases;
        for (unsigned v = 0; v < SCREEN_COUNT; v++)
            visible(&w, base + v, v == i);
        replaced &= install_views(Resource_VLyt, screens[i].views, &w);
    }

    w.at = 0;
    core_write_bytes(&w, views, view_bytes);
    core_write_word_at(&w, 0, core_blocks_count(views) + SCREEN_COUNT);
    for (unsigned i = 0; i < SCREEN_COUNT; i++) {
        const uint32_t fields[] = {ViewDescriptor_top_offset, 0,
                                   ViewDescriptor_id, base + i,
                                   ViewDescriptor_type, USB_VIEW};
        uint32_t b = core_write_block_begin(&w, USB_VIEW);
        core_write_copy(&w, canvas.data, ViewOptions_bytes, fields, 3);
        core_write_block_end(&w, b);
    }
    replaced &= install_views(Resource_View, RES_DiskMode_View, &w);
    for (unsigned i = 0; i < SCREEN_COUNT; i++) {
        uint32_t list = screens[i].layout == RES_DiskMode_ScreenLayout_Loading
                            ? base
                            : screens[i].instances;
        core_strip_status_bar(screens[i].layout, list, w.out);
    }
    osos_import_free(w.out);
    cfw_usb_screen_bound = replaced;
}
