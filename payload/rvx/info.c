/* SPDX-License-Identifier: GPL-3.0-only */

/* Settings > CFW Info, after Legal: a text page with the version, the build
 * and the credits, and the row's icon pane. The runtime installs the row and
 * the screen with no package as their owner, so their texts come from the
 * runtime's pool. The system font has no "+", so a development build shows
 * "Development" as its version. */

#include "screen.h"
#include "text.h"
#include "../../rvx-sdk/osos-2.0.5.h"
#include "../../rvx-sdk/rv_api.h"

/* The version and the build line are the build's, the others the runtime's
 * texts (translations/en.toml). */
static const uint16_t lines[] = {
    0,
    CORE_TEXT(info, about),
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
    return index == 0 ? "RepriseOS " CFW_VERSION_TEXT
           : index == 2 ? "Build: " CFW_REVISION
                        : NULL;
}

static const struct bitmap icon = {"settings-info"};
static const struct pane pane = {.label = RV_TEXT_MANIFEST_NAME, .bitmap = &icon};

const struct screen rvx_core_screens[] = {
    {.id = "info",
     .title = CORE_TEXT(cfw_info),
     .kind = RV_SCREEN_KIND_TEXT,
     .text = {lines, sizeof lines / sizeof lines[0], line_text}},
};
const u32 rvx_core_screen_count = sizeof rvx_core_screens / sizeof rvx_core_screens[0];

const struct menu_entry rvx_core_entries[] = {
    {.menus = RV_MENU_BIT(RV_MENU_SETTINGS),
     .after = RES_SettingsMenu_Legal_Item,
     .row = {.label = CORE_TEXT(cfw_info), .kind = RV_ROW_KIND_PUSH, .screen = "info"},
     .pane = &pane},
    {.menus = RV_MENU_BIT(RV_MENU_SETTINGS),
     .after = RES_SettingsMenu_Legal_Item,
     .row = {.label = CORE_TEXT(shared_music, title), .kind = RV_ROW_KIND_ACTION,
             .action = rvx_shared_music_settings},
     .available = rvx_shared_music_available},
};
const u32 rvx_core_entry_count = sizeof rvx_core_entries / sizeof rvx_core_entries[0];
