/* SPDX-License-Identifier: GPL-3.0-only */

#include "osos-2.0.5.h"
#include "rv_api.h"
#include "rv_libc.h"
#include "ui_shell.h"

/* One open panel on the UI task. The model and all its strings are borrowed. */
static void *model;
static int page, current, confirming;
static const char check[] = "\xe2\x9c\x93";

enum {
    MAIN_ROWS = 0x8909, MUSIC_ROWS = 0x890a, LANGUAGE_ROWS = 0x8916,
    STOCK_LANGUAGES = 21,
    PREF_BRIGHTNESS = 0x6056,
    PLAYER_APPLY_SPEED = 0x90, PLAYER_SAVE_SPEED = 0x98, PLAYER_GET_SPEED = 0x9c,
    APP_SERVICE = 0x3280, MAIN_RESET = 0xd4, MAIN_LEAVE = 0xd8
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

/* 081d228c and 081d2320 call these service methods after a Main Menu
 * reset and on deactivation, respectively. Music Menu has neither call. */
static RV_ARM void main_menu_notify(unsigned method)
{
    typedef void (*notify_fn)(void *);
    void *app = Object_GetInterface(UI_FindServiceById(APP_SERVICE), APP_SERVICE);
    RV_METHOD(app, method, notify_fn)(app);
}

static const char *row_label(unsigned property, unsigned index)
{
    uintptr_t label = 0;
    SettingsModel_GetIndexedProperty(model, Property_String, property, index, &label);
    return (const char *)label;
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

static int menu_count(unsigned music)
{
    return (music ? MusicMenuSettings_row_count : MainMenuSettings_row_count) +
           rv_menu_visible_rows(music);
}

static void menu_event(struct rv_panel *p, int event, int arg)
{
    unsigned music = page == UI_SETTING_MUSIC_MENU;
    if (confirming) {
        if (event == RV_PANEL_ROW) {
            p->label = arg ? (music ? "Reset Music Menu" : "Reset Main Menu") : "Cancel";
        } else if (event == RV_PANEL_BACK || event == RV_PANEL_SELECT) {
            if (event == RV_PANEL_SELECT && arg == 1) {
                if (music) {
                    SettingsModel_ResetMusicMenu(model);
                } else {
                    SettingsModel_ResetMainMenu(model);
                    main_menu_notify(MAIN_RESET);
                }
            }
            confirming = 0;
            p->count = menu_count(music);
            p->selected = p->count - 1;
        }
        return;
    }
    if (event != RV_PANEL_ROW && event != RV_PANEL_SELECT) return;

    /* Extension rows follow their native anchor, before Reset Menu. Never
     * pass a displayed position or extension index to a native toggle. */
    uint32_t anchor;
    uint32_t row = rv_menu_visible_locate(music, arg, &anchor);
    if (row & RV_MENU_TOGGLE_ROW) {
        row -= RV_MENU_TOGGLE_ROW;
        if (event == RV_PANEL_SELECT)
            rv_menu_toggle_row(music, row);
        else if (rv_menu_visible_row(music, row, &p->label))
            p->value = check;
        return;
    }
    if (event == RV_PANEL_ROW) {
        const uint32_t *rows = music ? MusicMenuSettingsRows : MainMenuSettingsRows;
        p->label = row_label(music ? MUSIC_ROWS : MAIN_ROWS, row);
        if (RV_FIELD(rows, row * MenuSettingsRow_bytes + MenuSettingsRow_visible, uint8_t))
            p->value = check;
    } else if (arg == p->count - 1) {
        confirming = 1;
        p->count = 2;
        p->selected = 0;
    } else if (music) {
        SettingsModel_ToggleMusicMenuItem(model, row);
    } else {
        SettingsModel_ToggleMainMenuItem(model, row);
    }
}

int panel_basics(struct rv_panel *p, int event, int arg)
{
    static const char *const speeds[] = {"Slower", "Normal", "Faster"};
    static char percent[5];
    if (event == RV_PANEL_OPEN) {
        page = arg;
        confirming = 0;
        model = SettingsModel_GetInstance();
        switch (page) {
        case UI_SETTING_MAIN_MENU:
        case UI_SETTING_MUSIC_MENU:
            p->count = menu_count(page == UI_SETTING_MUSIC_MENU);
            break;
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
            p->count = count;
            p->selected = current = language_index();
            break;
        }
        default:
            return RV_PANEL_UNAVAILABLE;
        }
        return RV_PANEL_OK;
    }
    if (event == RV_PANEL_DISPOSE || (event == RV_PANEL_BACK && !confirming)) {
        if (page == UI_SETTING_MAIN_MENU) main_menu_notify(MAIN_LEAVE);
        page = UI_SETTING_COUNT;
        return event == RV_PANEL_BACK ? RV_PANEL_CLOSE : RV_PANEL_OK;
    }
    if (page == UI_SETTING_MAIN_MENU || page == UI_SETTING_MUSIC_MENU) {
        menu_event(p, event, arg);
    } else if (page == UI_SETTING_BRIGHTNESS) {
        if (event == RV_PANEL_WHEEL) {
            SettingsModel_AdjustBrightness(model, arg);
            p->meter = brightness();
        } else if (event == RV_PANEL_ROW) {
            rv_format(percent, sizeof percent, "%d%%", (int)p->meter);
            p->label = "Brightness";
            p->value = percent;
        } else if (event == RV_PANEL_SELECT) {
            return RV_PANEL_CLOSE;
        }
    } else if (event == RV_PANEL_ROW) {
        p->label = page == UI_SETTING_AUDIOBOOKS ? speeds[arg] : row_label(LANGUAGE_ROWS, arg);
        if (arg == current) p->value = check;
    } else if (event == RV_PANEL_SELECT) {
        if (page == UI_SETTING_AUDIOBOOKS)
            set_speed(arg);
        else
            SettingsModel_SetLanguage(model, arg);
        return RV_PANEL_CLOSE;
    }
    return RV_PANEL_OK;
}
