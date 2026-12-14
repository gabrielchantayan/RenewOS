/* SPDX-License-Identifier: GPL-3.0-only */
#include "native_ui.h"
#include "patch.h"
#include "usb_mode.h"
#include "../../rvx-sdk/rv_libc.h"

/* OSOS 2.0.5: the powered idle path at 0819b694 calls 081c05f8. It opens
 * ChargingMode_Progress_Screen on Charged only for charger state 3 (081c0694).
 * TChargingModeCntlr switches the two layouts via SEVT on subsequent changes.
 * Keep that decision, not a guess from the gauge or the animated progress bar.
 * These are the bank's ChargingMode resources, not the LowPower warning. */
enum {
    POWER_VIEW = 0x72767870, /* rvxp */
    RES_ChargingMode_Progress_Template = 0x0dad0e36,
    RES_ChargingMode_Toggle_View_Charging = 0x0dad0e38,
    RES_ChargingMode_Toggle_View_Charged = 0x0dad0e39,
    RES_ChargingMode_Progress_Layout_Charging = 0x0dad0e3a,
    RES_ChargingMode_Progress_Layout_Charged = 0x0dad0e3b,
    RES_ChargingMode_Progress_ScreenLayout_Charging = 0x0dad0e3d,
    RES_ChargingMode_Progress_ScreenLayout_Charged = 0x0dad0e3e,
    RES_ChargingMode_Progress_ScreenLayout_Charging_Instances = 0x1c5,
    RES_ChargingMode_Progress_ScreenLayout_Charged_Instances = 0x1c6,
};

struct bitmap_header {
    uint16_t format, flags, stride, depth;
    int32_t bounds[4];
    uint32_t bytes;
};

_Static_assert(sizeof(struct bitmap_header) == BMap_payload, "BMap header");

#include "power_symbols.h"

static uintptr_t view_table[3 + View_vtable_bytes / 4];

static void centered(const struct bitmap_header *mask, int width, int y, rv_color tint)
{
    rv_gfx_bmap_rows((width - mask->bounds[3]) / 2, y, mask, mask->bounds[2], tint);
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
    int charged = RV_FIELD(view, View_id, uint32_t) == RES_ChargingMode_Toggle_View_Charged;
    const struct bitmap_header *glyph = charged ? &power_full.header : &power_bolt.header;
    const struct bitmap_header *title = charged ? &power_charged.header : &power_charging.header;
    rv_gfx_fill(&(struct rv_rect){0, 0, width, height}, 0xff000000);
    centered(glyph, width, height / 2 - 22 - glyph->bounds[2] / 2, 0xffffffff);
    centered(title, width, height / 2 + 19, 0xffffffff);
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

/* The two stock VLyt lists contain only the progress bar and the two mutually
 * exclusive toggles. Drop the bar from both the template and the layouts. */
static const uint32_t toggles[] = {RES_ChargingMode_Toggle_View_Charging,
                                   RES_ChargingMode_Toggle_View_Charged};
enum { TOGGLE_COUNT = sizeof toggles / sizeof *toggles };

static void layout(uint8_t *scratch, uint32_t id, uint32_t active)
{
    struct core_writer w = {scratch, 0};
    core_write_word(&w, TOGGLE_COUNT);
    for (unsigned i = 0; i < TOGGLE_COUNT; i++) {
        uint32_t view = core_write_block_begin(&w, toggles[i]);
        core_write_word(&w, 1);
        uint32_t option = core_write_block_begin(&w, ViewOption_Visible);
        const uint8_t visible = toggles[i] == active;
        core_write_bytes(&w, &visible, sizeof visible);
        core_write_block_end(&w, option);
        core_write_block_end(&w, view);
    }
    native_set(Resource_VLyt, id, scratch, w.at);
}

void rvx_power_screen_bind(void)
{
    cfw_power_screen_bound = 0;
    uint32_t bytes;
    const void *full =
        osos_resource_get(rvx_bank, Resource_View, RES_FullScreenImage_Template, &bytes);
    struct core_block canvas;
    if (!full || !core_block_at(full, 0, &canvas) || canvas.bytes < ViewOptions_bytes)
        return;
    uint8_t *scratch = osos_import_alloc(CORE_CLONE_SCRATCH_BYTES);
    if (!scratch)
        return;
    rvx_copy_view_methods(view_table, sizeof view_table / sizeof *view_table);
    view_table[3 + View_draw_method / 4] = (uintptr_t)draw;
    osos_register_view_factory(POWER_VIEW, create);

    struct core_writer w = {scratch, 0};
    core_write_word(&w, TOGGLE_COUNT);
    for (unsigned i = 0; i < TOGGLE_COUNT; i++) {
        const uint32_t fields[] = {ViewDescriptor_id, toggles[i],
                                   ViewDescriptor_type, POWER_VIEW};
        uint32_t view = core_write_block_begin(&w, POWER_VIEW);
        core_write_copy(&w, canvas.data, ViewOptions_bytes, fields, 2);
        core_write_block_end(&w, view);
    }
    native_set(Resource_View, RES_ChargingMode_Progress_Template, scratch, w.at);
    /* SetResource has no result. Suppress bar notifications only when the
     * bank actually serves the two-toggle template without the bar. */
    const void *installed =
        osos_resource_get(rvx_bank, Resource_View, RES_ChargingMode_Progress_Template, &bytes);
    int replaced = installed && bytes == w.at && !memcmp(installed, scratch, bytes);
    layout(scratch, RES_ChargingMode_Progress_Layout_Charging,
           RES_ChargingMode_Toggle_View_Charging);
    layout(scratch, RES_ChargingMode_Progress_Layout_Charged,
           RES_ChargingMode_Toggle_View_Charged);
    core_strip_status_bar(RES_ChargingMode_Progress_ScreenLayout_Charging,
                          RES_ChargingMode_Progress_ScreenLayout_Charging_Instances, scratch);
    core_strip_status_bar(RES_ChargingMode_Progress_ScreenLayout_Charged,
                          RES_ChargingMode_Progress_ScreenLayout_Charged_Instances, scratch);
    osos_import_free(scratch);
    cfw_power_screen_bound = replaced;
}
