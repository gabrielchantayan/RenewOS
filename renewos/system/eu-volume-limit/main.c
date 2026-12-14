/* SPDX-License-Identifier: GPL-3.0-only */

#include "rv_api.h"
#include "rv_menus.h"
#include "rv_sites.h"
#include "rv_ui.h"

enum { KEY_RANGE = 1, STOCK = 0, EXTENDED = 1 };

/* Only the EU-off ceiling. Never raise a saved or default user limit or
 * change the region, startup, warning or exposure policy. */
static const struct rv_hook hooks[] = {
    RV_HOOK_WORD(RV_SITE_Volume_EUOffCeiling_word, 0x03a00c01), /* moveq r0, #256 */
};

static const rv_text_id labels[] = {RV_TEXT(stock), RV_TEXT(extend)};
static const struct rv_setting settings[] = {
    RV_SETTING_CHOICE(KEY_RANGE, RV_TEXT(range), STOCK, labels),
};
static const struct rv_row rows[] = {
    RV_ROW_SETTING(RV_TEXT(range), KEY_RANGE),
    RV_ROW_INFO(RV_TEXT(warning), NULL),
    RV_ROW_INFO(RV_TEXT(risk), NULL),
    RV_ROW_INFO(RV_TEXT(user_limit), NULL),
};
static const struct rv_screen screens[] = {
    RV_SCREEN_LIST("range", RV_TEXT(title), rows, .layout = RV_LAYOUT_FULL),
};
static const struct rv_menu_entry entries[] = {
    RV_MENU_ENTRY(RV_MENU_SETTINGS, RV_SETTINGS_VOLUME_LIMIT,
                  RV_ROW_PUSH(RV_TEXT(title), "range"),
                  .pane = RV_PANE(.caption = RV_TEXT(warning),
                                  .bitmap = RV_BITMAP("settings-eu-volume-limit"))),
};

static void changed(uint16_t key)
{
    if (key == KEY_RANGE)
        rv_setting_flush();
}

static struct rv_descriptor extension = {
    .size = sizeof extension,
    RV_SETTINGS(settings),
    RV_SCREENS(screens),
    RV_ENTRIES(entries),
    .setting_changed = changed,
};

const struct rv_descriptor *rv_module_entry(rv_extension_handle handle)
{
    /* Hooks are fixed for this boot; installing the package is not consent. */
    int extended = rv_setting_get_int(handle, KEY_RANGE) == EXTENDED;
    extension.hooks = extended ? hooks : NULL;
    extension.hook_count = extended ? RV_COUNT(hooks) : 0;
    return &extension;
}
