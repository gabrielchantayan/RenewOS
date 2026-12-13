/* SPDX-License-Identifier: GPL-3.0-only */
#include "native_ui.h"
#include "cfw.h"
#include "patch.h"
#include "../../rvx-sdk/rv_sites.h"

/* The native controller still switches between Connected and Synchronizing.
 * Both layouts show the same canvas in the ConnectedIcon slot. Disconnected
 * and Loading already hide that slot; their views and layout events stay stock. */
enum { USB_VIEW = 0x72767875, CAPTION_W = 240, CAPTION_H = 26 };

struct bitmap_header {
    uint16_t format, flags, stride, depth;
    int32_t bounds[4];
    uint32_t bytes;
};

_Static_assert(sizeof(struct bitmap_header) == BMap_payload, "BMap header");

#include "usb_symbols.h"

static struct {
    struct bitmap_header header;
    uint8_t pixels[CAPTION_W * CAPTION_H];
} caption;
static const char *caption_text;
static uintptr_t view_table[3 + View_vtable_bytes / 4];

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

/* Take a mask of the label while the player still owns the disk. Apple's font
 * close and volume release can then happen without affecting any redraw. */
static void prepare_caption(const char *text)
{
    struct bitmap_header *scratch = osos_import_alloc(
        BMap_payload + CAPTION_W * CAPTION_H * sizeof(uint32_t));
    if (!scratch)
        return;
    *scratch = (struct bitmap_header){.format = BMapFormat_BGRA8888,
                                     .stride = CAPTION_W * 4,
                                     .depth = 32,
                                     .bounds = {0, 0, CAPTION_H, CAPTION_W},
                                     .bytes = CAPTION_W * CAPTION_H * 4};
    uint32_t *pixels = (uint32_t *)(scratch + 1);
    for (unsigned i = 0; i < CAPTION_W * CAPTION_H; i++)
        pixels[i] = 0xffffffff;
    uint32_t bitmap[Bitmap_bytes / 4], gc[GraphicsContext_bytes / 4], font[2];
    NATIVE_CALL(Bitmap_Construct)(bitmap);
    NATIVE_CALL(GraphicsContext_InitFromBitmapResource)(gc, bitmap, scratch);
    osos_font_construct(font, "Helvetica", 0x4b, 1); /* disk mode's large font */
    warm_font(font, text);
    osos_graphics_set_font(gc, font);
    int width = osos_graphics_text_width(gc, text) + 4;
    if (width > CAPTION_W)
        width = CAPTION_W;
    static const uint8_t black[] = {0, 0, 0, 255};
    osos_graphics_set_color(gc, black);
    osos_graphics_set_mode(gc, GraphicsDrawMode_Text);
    int ascent = osos_graphics_font_ascent(gc);
    int descent = osos_graphics_font_descent(gc);
    osos_graphics_set_pen(gc, 2, (CAPTION_H + ascent - descent) / 2);
    osos_graphics_draw_text(gc, text);
    NATIVE_CALL(GraphicsContext_Destroy)(gc);
    NATIVE_CALL(Bitmap_Destroy)(bitmap);

    int stride = (width + 3) & ~3;
    caption.header = (struct bitmap_header){.format = BMapFormat_Mask8,
                                            .stride = stride,
                                            .depth = 8,
                                            .bounds = {0, 0, CAPTION_H, width},
                                            .bytes = stride * CAPTION_H};
    for (int y = 0; y < CAPTION_H; y++)
        for (int x = 0; x < width; x++)
            caption.pixels[y * stride + x] = 255 - (pixels[y * CAPTION_W + x] & 255);
    osos_import_free(scratch);
    caption_text = text;
}

static uint32_t show(uint32_t app, const void *next)
{
    /* A repeated request can return to Connected after the disk was handed
     * off. Keep using the mask already built for that session. */
    if (!RV_FIELD((void *)app, App_in_disk_mode, uint8_t) &&
        RV_FIELD((void *)ADDR_StorageArbiter, StorageArbiter_owner, void *) ==
            (void *)ADDR_DiskClient) {
        const char *text = rvx_text(NULL, CORE_TEXT(usb_mode, connected));
        if (!*text || cfw_string_equal(text, "USB Connected"))
            caption_text = NULL;
        else if (text != caption_text)
            prepare_caption(text);
    }
    return rvx_next(next, app, 0, 0, 0, 0, 0);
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
    /* All masks are resident: drawing is safe while the computer owns FAT. */
    int center = height / 2;
    rv_gfx_fill(&(struct rv_rect){0, 0, width, height}, 0xff000000);
    rv_gfx_bmap_rows((width - usb_cable.header.bounds[3]) / 2, center - 63,
                     &usb_cable, usb_cable.header.bounds[2], 0xffffffff);
    const struct bitmap_header *title = caption_text ? &caption.header : &usb_title.header;
    rv_gfx_bmap_rows((width - title->bounds[3]) / 2, center + 4,
                     title, title->bounds[2], 0xffffffff);
    if (!caption_text)
        rv_gfx_bmap_rows((width - usb_hint.header.bounds[3]) / 2, center + 38,
                         &usb_hint, usb_hint.header.bounds[2], 0xff999999);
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

static void write_views(struct core_writer *w, const void *views,
                        const struct core_block *canvas)
{
    struct core_block view;
    const uint32_t fields[] = {ViewDescriptor_top_offset, 0,
                               ViewDescriptor_id, RES_DiskMode_ConnectedIcon_Image,
                               ViewDescriptor_type, USB_VIEW};
    core_write_word(w, core_blocks_count(views));
    for (uint32_t i = 0; core_block_at(views, i, &view); i++) {
        if (core_word_at(view.data, ViewDescriptor_id) == RES_DiskMode_ConnectedIcon_Image) {
            uint32_t b = core_write_block_begin(w, USB_VIEW);
            core_write_copy(w, canvas->data, ViewOptions_bytes, fields, 3);
            core_write_block_end(w, b);
        } else {
            uint32_t b = core_write_block_begin(w, view.kind);
            core_write_bytes(w, view.data, view.bytes);
            core_write_block_end(w, b);
        }
    }
}

static void connected_layouts(void)
{
    static const uint32_t ids[] = {RES_DiskMode_SyncIcon_Image,
                                   RES_DiskMode_ConnectedIcon_Image,
                                   RES_DiskMode_SyncArrows_Image,
                                   RES_DiskMode_DisconnectIcon_Image,
                                   RES_DiskMode_Text1,
                                   RES_DiskMode_Text2,
                                   RES_DiskMode_Progress_View};
    uint32_t layout[1 + 6 * (sizeof ids / sizeof ids[0])];
    struct core_writer w = {(uint8_t *)layout, 0};
    core_write_word(&w, sizeof ids / sizeof ids[0]);
    for (unsigned i = 0; i < sizeof ids / sizeof ids[0]; i++) {
        uint32_t view = core_write_block_begin(&w, ids[i]);
        core_write_word(&w, 1);
        uint32_t option = core_write_block_begin(&w, ViewOption_Visible);
        const uint8_t visible = ids[i] == RES_DiskMode_ConnectedIcon_Image;
        core_write_bytes(&w, &visible, sizeof visible);
        core_write_block_end(&w, option);
        core_write_block_end(&w, view);
    }
    native_set(Resource_VLyt, RES_DiskMode_View_Connected, layout, w.at);
    native_set(Resource_VLyt, RES_DiskMode_View_Synchronizing, layout, w.at);
}

static const struct rvx_hook show_hook = {RV_SITE_App_ShowDiskModeScreen_entry,
                                          (uint32_t)show, 0, RV_HOOK_MODE_FILTER, 0};

void rvx_usb_screen_bind(void)
{
    uint32_t bytes;
    const void *views =
        osos_resource_get(rvx_bank, Resource_View, RES_DiskMode_View, &bytes);
    const void *full =
        osos_resource_get(rvx_bank, Resource_View, RES_FullScreenImage_Template, &bytes);
    struct core_block canvas;
    if (!views || !full || !core_block_at(full, 0, &canvas) ||
        canvas.bytes < ViewOptions_bytes)
        return;
    struct core_writer w = {NULL, 0};
    write_views(&w, views, &canvas);
    w.out = osos_import_alloc(w.at < CORE_CLONE_SCRATCH_BYTES ? CORE_CLONE_SCRATCH_BYTES : w.at);
    if (!w.out)
        return;
    if (rvx_bind_core(&show_hook) == OK) {
        rvx_copy_view_methods(view_table, sizeof view_table / sizeof *view_table);
        view_table[3 + View_draw_method / 4] = (uintptr_t)draw;
        osos_register_view_factory(USB_VIEW, create);
        w.at = 0;
        write_views(&w, views, &canvas);
        native_set(Resource_View, RES_DiskMode_View, w.out, w.at);
        connected_layouts();
        core_strip_status_bar(RES_DiskMode_ScreenLayout_Connected,
                              RES_DiskMode_ScreenLayout_Connected_Instances, w.out);
        core_strip_status_bar(RES_DiskMode_ScreenLayout_Synchronizing,
                              RES_DiskMode_ScreenLayout_Synchronizing_Instances, w.out);
    }
    osos_import_free(w.out);
}
