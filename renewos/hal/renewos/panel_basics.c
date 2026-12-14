/* SPDX-License-Identifier: GPL-3.0-only */

#include "osos-2.0.5.h"
#include "rv_api.h"
#include "rv_libc.h"
#include "osos_veneers.h"
#include "prefs.h"
#include "renew_system.h"
#include "ui_locale.h"
#include "ui_shell.h"
#include "../../../payload/usb_mode.h"

/* One open panel on the UI task. The model and all its strings are borrowed. */
static void *model;
static int page, current;
static const char check[] = "\xe2\x9c\x93";

enum {
    LANGUAGE_ROWS = 0x8916,
    STOCK_LANGUAGES = 21,
    PREF_BRIGHTNESS = 0x6056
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

static const char *row_label(unsigned property, unsigned index)
{
    uintptr_t label = 0;
    SettingsModel_GetIndexedProperty(model, Property_String, property, index, &label);
    return (const char *)label;
}

/* Shell-only choices keep the iPod's native language as their base. A
 * subsequent language change in Classic supersedes the saved override. */
enum { VIETNAMESE_FLAG = 1u << 16 };
static const char *owns_locale;
static struct {
    const char *tag, *name;
    int row;
} extra_languages[UI_LANGUAGE_COUNT] = {
    [UI_ARMENIAN] = {"hy_AM", UI_ARMENIAN_NAME, -1},
    [UI_VIETNAMESE] = {"vi_VN", UI_VIETNAMESE_NAME, -1}
};

static enum ui_language language_at(int row)
{
    for (int i = 1; i < UI_LANGUAGE_COUNT; ++i)
        if (extra_languages[i].row == row) return i;
    return UI_STOCK;
}

void renew_language_close(void)
{
    if (owns_locale && rv_language_set(renew_shell->owner, NULL) == RV_OK) {
        owns_locale = NULL;
        ui_locale_set(rv_text_locale());
    }
}

void renew_language_open(void)
{
    uint32_t base = rv_setting_get_int(renew_shell->owner, KEY_ARMENIAN_BASE);
    if (base && (base & ~VIETNAMESE_FLAG) == Preferences_GetLanguage()) {
        const char *tag = extra_languages[base & VIETNAMESE_FLAG ? UI_VIETNAMESE : UI_ARMENIAN].tag;
        if (rv_language_set(renew_shell->owner, tag) == RV_OK) owns_locale = tag;
    } else {
        renew_language_close();
        if (base && rv_setting_set_int(renew_shell->owner, KEY_ARMENIAN_BASE, 0) == RV_OK)
            rv_setting_flush();
    }
    ui_locale_set(rv_text_locale());
}

/* Keep even a deferred sleep flush from persisting a rejected choice. The
 * previous integer fits the record already allocated for the new one. */
static int save_base(uint32_t next)
{
    uint32_t before = rv_setting_get_int(renew_shell->owner, KEY_ARMENIAN_BASE);
    if (before == next)
        return 1;
    if (rv_setting_set_int(renew_shell->owner, KEY_ARMENIAN_BASE, next) != RV_OK)
        return 0;
    if (rv_setting_commit(renew_shell->owner) == RV_OK)
        return 1;
    rv_setting_set_int(renew_shell->owner, KEY_ARMENIAN_BASE, before);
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
    enum ui_language choice = language_at(index);
    const char *override = extra_languages[choice].tag;
    int stock = index < STOCK_LANGUAGES;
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
    if (override || stock || owns_locale) {
        int result = rv_language_set(renew_shell->owner, stock ? tag : override);
        /* An active Languages override releases its own tag on a stock row. */
        if (result != RV_OK && !(stock && result == RV_CONFLICT))
            return RV_PANEL_UNAVAILABLE;
        switched = result == RV_OK;
    }
    uint32_t base = override ? Preferences_GetLanguage() : 0;
    if (choice == UI_VIETNAMESE) base |= VIETNAMESE_FLAG;
    if (!save_base(base)) {
        if (switched) rv_language_set(renew_shell->owner, owns_locale);
        return RV_PANEL_UNAVAILABLE;
    }
    owns_locale = override;
    if (!override) {
        osos_veneer_SettingsModel_SetLanguage(model, index);
        if (stock && switched)
            rv_language_set(renew_shell->owner, NULL);
        /* rv_setting_flush only saves RenewOS settings. Use the same Preferences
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
    enum ui_language language = ui_locale_custom();
    if (language) return extra_languages[language].name;
    const uint8_t *row = Settings_LanguageTable;
    row += language_index() * SettingsLanguage_bytes;
    return ResourceService_GetString(UI_GetResourceService(),
                                     RV_FIELD(row, SettingsLanguage_name, uint32_t));
}

int panel_basics(struct rv_panel *p, int event, int arg)
{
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
        case UI_SETTING_LANGUAGE: {
            uintptr_t count = 0;
            SettingsModel_GetProperty(model, Property_Count, LANGUAGE_ROWS, &count);
            current = language_index();
            p->count = count;
            enum ui_language active = ui_locale_custom();
            /* Don't duplicate or intercept a Languages extension row. */
            for (enum ui_language lang = UI_ARMENIAN; lang < UI_LANGUAGE_COUNT; ++lang) {
                int row = STOCK_LANGUAGES;
                for (; row < (int)count; ++row) {
                    const char *name = row_label(LANGUAGE_ROWS, row);
                    if (name && !strcmp(name, extra_languages[lang].name)) break;
                }
                if (row < (int)count) {
                    extra_languages[lang].row = -1;
                } else {
                    extra_languages[lang].row = row = p->count++;
                }
                if (lang == active) current = row;
            }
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
        enum ui_language lang = language_at(arg);
        p->label = lang ? extra_languages[lang].name : row_label(LANGUAGE_ROWS, arg);
        if (arg == current) p->value = check;
    } else if (event == RV_PANEL_SELECT) {
        return select_language(arg);
    }
    return RV_PANEL_OK;
}
