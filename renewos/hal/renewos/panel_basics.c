/* SPDX-License-Identifier: GPL-3.0-only */

#include "osos-2.0.5.h"
#include "rv_api.h"
#include "rv_libc.h"
#include "osos_veneers.h"
#include "prefs.h"
#include "ui_locale.h"
#include "ui_shell.h"
#include "../../../payload/usb_mode.h"

extern rv_extension_handle g_self;

/* One open panel on the UI task. The model and all its strings are borrowed. */
static void *model;
static int page, current;
static const char check[] = "\xe2\x9c\x93";

enum {
    LANGUAGE_ROWS = 0x8916,
    STOCK_LANGUAGES = 21,
    PREF_BRIGHTNESS = 0x6056,
    PLAYER_APPLY_SPEED = 0x90, PLAYER_SAVE_SPEED = 0x98, PLAYER_GET_SPEED = 0x9c
};

/* Classic refreshes the model's brightness field only on entry through its
 * Settings controller. Read the actual Ui32 as AdjustBrightness does. */
static RV_ARM int brightness(void)
{
    typedef uint32_t (*get_fn)(void *, uint32_t, uint32_t, uint32_t);
    void *prefs = RV_FIELD(model, Preferences_object, void *);
    return RV_METHOD(prefs, Preferences_get_typed_method, get_fn)(
        prefs, PREF_BRIGHTNESS, Service_Preferences, PreferenceType_Uint32);
}

/* TCSettings_AudiobookSettings (0821a954 / 0821a9c0): the slow setting
 * crosses the player ABI as 0xff. Persist the byte and apply it to playback. */
static RV_ARM int speed_index(void)
{
    typedef uint8_t (*get_fn)(void *);
    void *player = MediaPlayer_GetInstance();
    uint8_t speed = RV_METHOD(player, PLAYER_GET_SPEED, get_fn)(player);
    return speed == 0 ? 1 : speed == 1 ? 2 : 0;
}

static RV_ARM void set_speed(int row)
{
    typedef void (*set_fn)(void *, uint8_t);
    void *player = MediaPlayer_GetInstance();
    uint8_t speed = (uint8_t)(row - 1);
    RV_METHOD(player, PLAYER_SAVE_SPEED, set_fn)(player, speed);
    RV_METHOD(player, PLAYER_APPLY_SPEED, set_fn)(player, speed);
}

static const char *row_label(unsigned property, unsigned index)
{
    uintptr_t label = 0;
    SettingsModel_GetIndexedProperty(model, Property_String, property, index, &label);
    return (const char *)label;
}

/* The shell owns an RVX locale only while displaying Armenian. Leave the
 * iPod's preference and any added rows from the Languages extension intact.
 * A language change in Classic supersedes our saved override. */
static int owns_locale, armenian_row;
static const char armenian_name[] = "Հայերեն";

void renew_language_close(void)
{
    if (owns_locale && rv_language_set(g_self, NULL) == RV_OK) {
        owns_locale = 0;
        ui_locale_set(rv_text_locale());
    }
}

void renew_language_open(void)
{
    uint32_t base = rv_setting_get_int(g_self, KEY_ARMENIAN_BASE);
    if (base && base == Preferences_GetLanguage()) {
        owns_locale = rv_language_set(g_self, "hy_AM") == RV_OK;
    } else {
        renew_language_close();
        if (base && rv_setting_set_int(g_self, KEY_ARMENIAN_BASE, 0) == RV_OK)
            rv_setting_flush();
    }
    ui_locale_set(rv_text_locale());
}

/* Keep even a deferred sleep flush from persisting a rejected choice. The
 * previous integer fits the record already allocated for the new one. */
static int save_base(uint32_t next)
{
    uint32_t before = rv_setting_get_int(g_self, KEY_ARMENIAN_BASE);
    if (before == next)
        return 1;
    if (rv_setting_set_int(g_self, KEY_ARMENIAN_BASE, next) != RV_OK)
        return 0;
    if (rv_setting_commit(g_self) == RV_OK)
        return 1;
    rv_setting_set_int(g_self, KEY_ARMENIAN_BASE, before);
    rv_setting_flush();
    return 0;
}

/* SetLanguage stores the native preference before its language hook runs.
 * Acquire the target pools first, then hand them back to that same bank.
 * Rows supplied by Languages remain entirely under its own hook. */
static int select_language(int index)
{
    if (!cfw_disk_idle())
        return RV_PANEL_UNAVAILABLE;
    int armenian = index == armenian_row;
    int stock = !armenian && index < STOCK_LANGUAGES;
    char tag[] = "en_US";
    if (stock) {
        const uint8_t *row = Settings_LanguageTable + index * SettingsLanguage_bytes;
        uint32_t code = RV_FIELD(row, SettingsLanguage_code, uint32_t);
        if (code) {
            tag[0] = (char)(code >> 24);
            tag[1] = (char)(code >> 16);
            tag[3] = (char)(code >> 8);
            tag[4] = (char)code;
        }
    }
    int switched = 0;
    if (armenian || stock || owns_locale) {
        int result = rv_language_set(g_self, armenian ? "hy_AM" : stock ? tag : NULL);
        /* An active Languages override releases its own tag on a stock row. */
        if (result != RV_OK && !(stock && result == RV_CONFLICT))
            return RV_PANEL_UNAVAILABLE;
        switched = result == RV_OK;
    }
    if (!save_base(armenian ? Preferences_GetLanguage() : 0)) {
        if (switched)
            rv_language_set(g_self, owns_locale ? "hy_AM" : NULL);
        return RV_PANEL_UNAVAILABLE;
    }
    owns_locale = armenian;
    if (!armenian) {
        osos_veneer_SettingsModel_SetLanguage(model, index);
        if (stock && switched)
            rv_language_set(g_self, NULL);
        /* rv_setting_flush only saves RVX settings. Use the same Preferences
         * file as MediaDatabase_FlushPersistentState, not the UI service. */
        void *browser = RV_FIELD(App, App_browser, void *);
        Preferences_FlushIfDirty(RV_FIELD(browser, MediaBrowser_preferences, void *));
        rv_setting_flush();
    }
    ui_locale_set(rv_text_locale());
    return RV_PANEL_CLOSE;
}

static int language_index(void)
{
    /* Preference IDs are not in menu order. Only Apple's original rows live
     * in this table; the count and indexed label calls can be extended. */
    uint32_t preference = Preferences_GetLanguage();
    const uint8_t *row = Settings_LanguageTable;
    for (int i = 0; i < STOCK_LANGUAGES; ++i, row += SettingsLanguage_bytes)
        if (RV_FIELD(row, SettingsLanguage_preference, uint32_t) == preference)
            return i;
    return 0;
}

const char *ui_locale_name(void)
{
    if (ui_locale_armenian()) return armenian_name;
    const uint8_t *row = Settings_LanguageTable;
    row += language_index() * SettingsLanguage_bytes;
    return ResourceService_GetString(UI_GetResourceService(),
                                     RV_FIELD(row, SettingsLanguage_name, uint32_t));
}

int panel_basics(struct rv_panel *p, int event, int arg)
{
    static const char *const speeds[] = {"Slower", "Normal", "Faster"};
    static char percent[5];
    if (event == RV_PANEL_OPEN) {
        page = arg;
        model = SettingsModel_GetInstance();
        switch (page) {
        case UI_SETTING_BRIGHTNESS:
            p->count = 1;
            p->flags = RV_PANEL_ADJUST;
            p->meter = brightness();
            break;
        case UI_SETTING_AUDIOBOOKS:
            p->count = sizeof speeds / sizeof speeds[0];
            p->selected = current = speed_index();
            break;
        case UI_SETTING_LANGUAGE: {
            uintptr_t count = 0;
            SettingsModel_GetProperty(model, Property_Count, LANGUAGE_ROWS, &count);
            armenian_row = count;
            current = language_index();
            for (int i = STOCK_LANGUAGES; i < (int)count; ++i) {
                const char *name = row_label(LANGUAGE_ROWS, i);
                if (name && !strcmp(name, armenian_name)) {
                    armenian_row = -1;
                    if (ui_locale_armenian()) current = i;
                    break;
                }
            }
            p->count = count + (armenian_row >= 0);
            if (armenian_row >= 0 && ui_locale_armenian()) current = armenian_row;
            p->selected = current;
            break;
        }
        default:
            return RV_PANEL_UNAVAILABLE;
        }
        return RV_PANEL_OK;
    }
    if (event == RV_PANEL_DISPOSE || event == RV_PANEL_BACK) {
        page = UI_SETTING_COUNT;
        return event == RV_PANEL_BACK ? RV_PANEL_CLOSE : RV_PANEL_OK;
    }
    if (page == UI_SETTING_BRIGHTNESS) {
        if (event == RV_PANEL_WHEEL) {
            SettingsModel_AdjustBrightness(model, arg);
            p->meter = brightness();
        } else if (event == RV_PANEL_ROW) {
            rv_format(percent, sizeof percent, "%d%%", (int)p->meter);
            p->label = ui_tr("Brightness");
            p->value = percent;
        } else if (event == RV_PANEL_SELECT) {
            return RV_PANEL_CLOSE;
        }
    } else if (event == RV_PANEL_ROW) {
        p->label = page == UI_SETTING_AUDIOBOOKS ? ui_tr(speeds[arg]) :
                   arg == armenian_row ? armenian_name : row_label(LANGUAGE_ROWS, arg);
        if (arg == current) p->value = check;
    } else if (event == RV_PANEL_SELECT) {
        if (page == UI_SETTING_LANGUAGE) return select_language(arg);
        set_speed(arg);
        return RV_PANEL_CLOSE;
    }
    return RV_PANEL_OK;
}
