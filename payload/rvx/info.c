/* SPDX-License-Identifier: GPL-3.0-only */

/* Settings > RenewOS Info, after Legal: a text page with the version, the build
 * and the credits, and the row's icon pane. The runtime installs the row and
 * the screen with no package as their owner, so their texts come from the
 * runtime's pool. The system font has no "+", so a development build shows
 * "Development" as its version. */

#include "screen.h"
#include "text.h"
#include "../store.h"
#include "../usb_mode.h"
#include "../../rvx-sdk/osos-2.0.5.h"
#include "../../rvx-sdk/rv_api.h"

/* Version, build and system status are dynamic; the remaining lines are
 * taken directly from the runtime's text pool. */
static const uint16_t lines[] = {
    0,
    CORE_TEXT(info, about),
    0,
    0,
    CORE_TEXT(info, project),
    CORE_TEXT(info, issues),
    CORE_TEXT(info, back_up),
    CORE_TEXT(info, warranty),
    CORE_TEXT(info, credits),
    CORE_TEXT(info, contributors),
    CORE_TEXT(info, rockbox),
    CORE_TEXT(info, wind3x),
    CORE_TEXT(info, giek),
};

static const char *line_text(const struct context *ctx, u32 index)
{
    (void)ctx;
    if (index == 0)
        return "RenewOS " CFW_VERSION_TEXT;
    if (index == 2)
        return "Build: " CFW_REVISION;
    if (index != 3)
        return NULL;

    const Pkg *p = rvx_packages;
    if (!p || !p->system)
        return rvx_text(NULL, CORE_TEXT(system, inactive));
    for (; p && p->system; p = p->next)
        if (p->state != 2)
            return rvx_text(NULL, CORE_TEXT(system, failed));
    return rvx_text(NULL, CORE_TEXT(system, ready));
}

static const struct bitmap icon = {"settings-info"};
static const struct pane pane = {.label = RV_TEXT_MANIFEST_NAME, .bitmap = &icon};

enum { USB_CURRENT_ROW = CFW_USB_MODE_CHARGE_ONLY + 1 };
static const uint16_t usb_mode_choices[] = {
    [CFW_USB_MODE_MASS_STORAGE] = CORE_TEXT(usb_mode, mass_storage),
    [CFW_USB_MODE_CHARGE_ONLY] = CORE_TEXT(usb_mode, charge_only),
    [USB_CURRENT_ROW] = CORE_TEXT(usb_mode, current),
    CORE_TEXT(usb_mode, help),
};
static const uint16_t usb_active_labels[] = {
    [USB_INACTIVE] = CORE_TEXT(usb_mode, inactive),
    [USB_STORAGE] = CORE_TEXT(usb_mode, mass_storage),
    [USB_CHARGE] = CORE_TEXT(usb_mode, charge_only),
    [USB_DEBUGGING] = CORE_TEXT(usb_mode, debug_only),
    [USB_DEBUGGING_STORAGE] = CORE_TEXT(usb_mode, debug_storage),
};
static const uint16_t usb_mode_help_lines[] = {CORE_TEXT(usb_mode, override)};
static const struct screen usb_mode_help = {
    .id = "core.usb-mode-help",
    .title = CORE_TEXT(usb_mode, title),
    .kind = RV_SCREEN_KIND_TEXT,
    .text = {usb_mode_help_lines, sizeof usb_mode_help_lines / sizeof *usb_mode_help_lines},
};

static u32 usb_mode_initial(const struct context *ctx)
{
    (void)ctx;
    return cfw_usb_mode_status().saved;
}

static u32 usb_mode_count(const struct context *ctx)
{
    (void)ctx;
    return sizeof usb_mode_choices / sizeof *usb_mode_choices;
}

static const char *usb_mode_row(const struct context *ctx, u32 index, const char **detail)
{
    (void)ctx;
    struct usb_mode_status status = cfw_usb_mode_status();
    *detail = index == status.saved ? rvx_text(NULL, CORE_TEXT(default))
              : index == USB_CURRENT_ROW ? rvx_text(NULL, usb_active_labels[status.current])
                                         : NULL;
    return rvx_text(NULL, usb_mode_choices[index]);
}

const struct screen *rvx_usb_mode_choose(u32 index)
{
    if (index > CFW_USB_MODE_CHARGE_ONLY)
        return &usb_mode_help;
    cfw_usb_mode_set((uint8_t)index);
    return NULL;
}

static int usb_mode_select(const struct context *ctx, u32 index)
{
    const struct screen *help = rvx_usb_mode_choose(index);
    if (help)
        rvx_open_core(help, NULL, ctx->controller);
    return !help;
}

const struct screen rvx_core_screens[] = {
    {.id = "info",
     .title = CORE_TEXT(cfw_info),
     .kind = RV_SCREEN_KIND_TEXT,
     .text = {lines, sizeof lines / sizeof lines[0], line_text}},
    {.id = "core.usb-mode",
     .title = CORE_TEXT(usb_mode, title),
     .kind = RV_SCREEN_KIND_DYNAMIC_LIST,
     .dynamic = {.count = usb_mode_count, .row = usb_mode_row,
                 .select = usb_mode_select, .initial = usb_mode_initial}},
};
const u32 rvx_core_screen_count = sizeof rvx_core_screens / sizeof rvx_core_screens[0];

const struct menu_entry rvx_core_entries[] = {
    {.menus = RV_MENU_BIT(RV_MENU_SETTINGS),
     .after = RES_SettingsMenu_Legal_Item,
     .row = {.label = CORE_TEXT(cfw_info), .kind = RV_ROW_KIND_PUSH, .screen = "info"},
     .pane = &pane},
    {.menus = RV_MENU_BIT(RV_MENU_SETTINGS),
     .after = RES_SettingsMenu_Legal_Item,
     .row = {.label = CORE_TEXT(usb_mode, title), .kind = RV_ROW_KIND_PUSH,
             .screen = "core.usb-mode"}},
};
const u32 rvx_core_entry_count = sizeof rvx_core_entries / sizeof rvx_core_entries[0];
