/* SPDX-License-Identifier: GPL-3.0-only */

/* Equalizer: Apple's EQ presets through a cascade with headroom, and a Custom
 * preset of five bands shaped in the editor screen.
 *
 * The count patches and the band defaults are adapted from RepriseOS
 * payload/patches/patches.c and payload/custom_eq.ui (8fc840d) by lgreitis. */

#include "engine.h"
#include "presets.h"
#include "osos-2.0.5.h"
#include "reprise.h"
#include "rv_libc.h"
#include "rv_menus.h"
#include "rv_sites.h"
#include "rv_ui.h"

rv_extension_handle self; /* also declared by the host test's generated header */
static int ready;

/* Slot zero stays at the original key, including for a legacy import. */
enum { KEY_PROFILE = 3, KEY_EARBUDS, KEY_IN_EAR, KEY_OVER_EAR };
static const uint16_t profile_keys[] = {KEY_VALUES, KEY_EARBUDS, KEY_IN_EAR, KEY_OVER_EAR};
static const rv_text_id profile_labels[] = {
    RV_TEXT_STOCK(default), RV_TEXT(earbuds), RV_TEXT(in_ear), RV_TEXT(over_ear),
};
_Static_assert(RV_COUNT(profile_keys) == RV_COUNT(profile_labels), "profile names");
static unsigned profile;

#include "panel.h"

/* The Custom preset that plays. */
static uint8_t values[EQ_VALUES];

/* A low shelf at 60 Hz, a peak at 1 kHz and a high shelf at 8 kHz, all flat;
 * two bands off at 250 Hz and 4 kHz. */
static const uint8_t defaults[EQ_VALUES] = {
    EQ_PRECUT_AUTO,
    EQ_LOW_SHELF,
    5,
    4,
    24,
    EQ_PEAKING,
    18,
    4,
    24,
    EQ_HIGH_SHELF,
    27,
    4,
    24,
    EQ_OFF,
    12,
    4,
    24,
    EQ_OFF,
    24,
    4,
    24,
};

static int valid(const uint8_t *v)
{
    if (v[EQ_PRECUT] >= eq_choices[EQ_PRECUT])
        return 0;
    for (unsigned int band = 0; band < EQ_BANDS; band++)
        for (unsigned int parameter = EQ_TYPE; parameter < EQ_PARAMETERS; parameter++)
            if (v[eq_slot(band, parameter)] >= eq_choices[parameter])
                return 0;
    return 1;
}

/* dsp_biquad returns identity for Off or zero gain. Remember edits to those
 * bands without redesigning filters or disturbing the running histories. */
static int same_response(const uint8_t *a, const uint8_t *b)
{
    if (a[EQ_PRECUT] != b[EQ_PRECUT])
        return 0;
    for (unsigned i = 0; i < EQ_BANDS; i++, a += EQ_PARAMETERS - 1, b += EQ_PARAMETERS - 1) {
        if ((a[EQ_TYPE] == EQ_OFF || !eq_gain_tenths(a[EQ_GAIN])) &&
            (b[EQ_TYPE] == EQ_OFF || !eq_gain_tenths(b[EQ_GAIN])))
            continue;
        if (memcmp(a + EQ_TYPE, b + EQ_TYPE, EQ_PARAMETERS - 1))
            return 0;
    }
    return 1;
}

static int accept(const uint8_t *choices)
{
    if (ready && !memcmp(values, choices, EQ_VALUES))
        return 1;
    if ((!ready || !same_response(values, choices)) && !eq_publish(choices))
        return 0;
    memcpy(values, choices, EQ_VALUES);
    return 1;
}

static void load_profile(void)
{
    uint8_t stored[EQ_VALUES];
    if (rv_setting_read(self, profile_keys[profile], stored, sizeof stored) != sizeof stored ||
        !valid(stored) || !accept(stored))
        accept(defaults);
}

static void set(const uint8_t *choices)
{
    accept(choices);
}

static void change(unsigned int slot, unsigned int choice)
{
    uint8_t trial[EQ_VALUES];
    memcpy(trial, values, EQ_VALUES);
    trial[slot] = (uint8_t)choice;
    set(trial);
}

static void save(void)
{
    rv_setting_write(self, profile_keys[profile], RV_SETTING_TYPE_BLOB, values, EQ_VALUES);
}

static const struct eq_link link = {values, defaults, change,
                                    set,    save,     eq_custom_response};

/* The Custom EQ record of the earlier core: the EQ_VALUES choices as words in
 * the slot order of shared.h, then a layout word from the Auto precut on. */
enum { LEGACY_KEY = 0x20514543 /* "CEQ " */, LEGACY_LAYOUT_AUTO_PRECUT = 1 };

/* Only the first start imports the old core's Custom EQ record. Whatever it
 * holds, KEY_VALUES is written, so a later boot cannot import it; on a core
 * without the reprise library nothing is imported. The row flag takes its
 * first value from Apple's EQ preference: Custom was the preset selected
 * when that is the row after Apple's last. */
static void import_legacy(void)
{
    uint8_t stored[EQ_VALUES];
    if (reprise_legacy_preference &&
        rv_setting_read(self, KEY_VALUES, stored, sizeof stored) != sizeof stored) {
        uint32_t record[EQ_VALUES + 1];
        uint32_t bytes = (reprise_legacy_preference)(LEGACY_KEY, record, sizeof record);
        int usable = bytes == sizeof record || bytes == sizeof record - 4;
        /* Auto took precut choice 0; earlier layouts start at 0 dB. */
        if (usable &&
            (bytes < sizeof record || record[EQ_VALUES] < LEGACY_LAYOUT_AUTO_PRECUT)) {
            usable = record[EQ_PRECUT] < eq_choices[EQ_PRECUT] - 1u;
            record[EQ_PRECUT]++;
        }
        for (unsigned int i = 0; usable && i < EQ_VALUES; i++) {
            usable = record[i] <= 0xff;
            stored[i] = (uint8_t)record[i];
        }
        rv_setting_write(self, KEY_VALUES, RV_SETTING_TYPE_BLOB,
                           usable && valid(stored) ? stored : defaults, EQ_VALUES);
    }
    int32_t shown;
    if (rv_setting_read(self, KEY_CUSTOM_SHOWN, &shown, sizeof shown) == sizeof shown)
        return;
    void *preferences = PreferencesService_Get();
    if (preferences) {
        typedef uint32_t (*get_fn)(void *, uint32_t, uint32_t);
        shown = RV_METHOD(preferences, Preferences_get_method,
                          get_fn)(preferences, Preference_EQMenuIndex,
                                  Service_Preferences) == EQ_PresetCount;
        rv_setting_write(self, KEY_CUSTOM_SHOWN, RV_SETTING_TYPE_BOOL, &shown,
                           sizeof shown);
    }
}

static void open_editor(const struct rv_context *ctx)
{
    (void)ctx;
    rv_ui_push(self, "editor", (void *)&link);
}

/* The Settings row shows while Custom plays. The stored flag carries over a
 * boot: MediaPlayer_GetInstance builds the player on first use, too early while
 * extensions load, and the preset it then takes is the one stored anyway. */
static uint32_t eq_apply(uintptr_t player, uint32_t settings_id, const void *next)
{
    uint32_t result = rv_hook_next(next, player, settings_id, 0, 0, 0, 0);
    int custom = MediaPlayer_GetEQSettingsId((void *)player) == EQ_CUSTOM_SETTINGS_ID;
    if (rv_setting_get_int(self, KEY_CUSTOM_SHOWN) != custom)
        rv_setting_set_int(self, KEY_CUSTOM_SHOWN, custom);
    return result;
}

static void setting_changed(uint16_t key)
{
    /* ALL comes only after the last hook bound. Ignore recursive settings
     * notifications during import. A reset must not resurrect legacy EQ. */
    if (!ready && key != RV_SETTING_KEY_ALL)
        return;
    if (key == RV_SETTING_KEY_ALL) {
        if (!ready)
            import_legacy();
        else
            rv_setting_write(self, KEY_VALUES, RV_SETTING_TYPE_BLOB, defaults, EQ_VALUES);
    }
    if (key == RV_SETTING_KEY_ALL || key == KEY_PROFILE) {
        unsigned selected = rv_setting_get_int(self, KEY_PROFILE);
        profile = selected < RV_COUNT(profile_keys) ? selected : 0;
    } else if (key != profile_keys[profile]) {
        return;
    }
    load_profile();
    ready = 1;
}

static void unload(void)
{
    /* Apple's code has no row for Custom once the tables are its own again. */
    if (ready && MediaPlayer_GetEQSettingsId(MediaPlayer_GetInstance()) == EQ_CUSTOM_SETTINGS_ID)
        SettingsModel_SelectEQMenuIndex(SettingsModel_GetInstance(), 0);
    eq_engine_stop();
}

/* Bound in this order: the engine before anything can ask for the Custom
 * preset, the tables before the counts that reach into them, the id map last. */
static const struct rv_hook hooks[] = {
    RV_HOOK_REPLACE(RV_SITE_EQ_Process_slot, eq_process),
    RV_HOOK_REPLACE(RV_SITE_EQ_Reset_slot, eq_reset),
    RV_HOOK_REPLACE(RV_SITE_EQ_SetPreset_Load_call, eq_load),
    RV_HOOK_REPLACE(RV_SITE_EQ_SetRate_Load_call, eq_load),
    RV_HOOK_WORD(RV_SITE_EQ_DspCount_word, 0xe3510018), /* cmp r1, #EQ_ROWS */
    RV_HOOK_POINTER(RV_SITE_EQ_MenuIds_literal, eq_preset_ids),
    RV_HOOK_POINTER(RV_SITE_EQ_SettingsIds_literal, eq_preset_ids),
    RV_HOOK_POINTER(RV_SITE_EQ_PreviewTable_literal, eq_preset_rows),
    RV_HOOK_POINTER(RV_SITE_EQ_NameTable_literal, eq_preset_rows),
    RV_HOOK_POINTER(RV_SITE_EQ_ResourceTable_literal, eq_preset_rows),
    RV_HOOK_WORD(RV_SITE_EQ_PreviewCount_word, 0xe3510018),  /* cmp r1, #EQ_ROWS */
    RV_HOOK_WORD(RV_SITE_EQ_NameCount_word, 0xe3510018),     /* cmp r1, #EQ_ROWS */
    RV_HOOK_WORD(RV_SITE_EQ_SettingsCount_word, 0xe3520018), /* cmp r2, #EQ_ROWS */
    RV_HOOK_WORD(RV_SITE_EQ_ProviderCount_word, 0xe3a00018), /* mov r0, #EQ_ROWS */
    RV_HOOK_WORD(RV_SITE_EQ_ResourceCount_word, 0xe3550018), /* cmp r5, #EQ_ROWS */
    RV_HOOK_REPLACE(RV_SITE_EQ_TrackPreset_call, eq_track_preset),
    RV_HOOK_REPLACE(RV_SITE_EQ_SettingsIdToDspPreset_entry, eq_map_preset),
    RV_HOOK_FILTER(RV_SITE_EQ_ApplySettingsId_slot, eq_apply),
};

static const struct rv_setting settings[] = {
    RV_SETTING_BOOL(KEY_CUSTOM_SHOWN, 0, 0),
    RV_SETTING_CHOICE(KEY_PROFILE, RV_TEXT(profile), 0, profile_labels),
};

static const struct rv_menu_entry entries[] = {
    RV_MENU_ENTRY(RV_MENU_SETTINGS, RV_SETTINGS_EQ,
                  RV_ROW_ACTION(RV_TEXT(edit_eq), open_editor),
                  .pane = RV_PANE(.caption = RV_TEXT(adjust_your_sound),
                                  .bitmap = RV_BITMAP("settings-eq")),
                  .shown_by = KEY_CUSTOM_SHOWN, .host = "sound-menu",
                  .host_screen = "sound", .host_after = "eq"),
    RV_MENU_ENTRY(RV_MENU_SETTINGS, RV_SETTINGS_EQ,
                  RV_ROW_SETTING(RV_TEXT(profile), KEY_PROFILE),
                  .pane = RV_PANE(.caption_setting = KEY_PROFILE,
                                  .bitmap = RV_BITMAP("settings-eq")),
                  .shown_by = KEY_CUSTOM_SHOWN, .host = "sound-menu",
                  .host_screen = "sound", .host_after = "eq"),
};

static int panel(struct rv_panel *p, int event, int arg)
{
    return edit_panel(&link, p, event, arg);
}

static const struct rv_equalizer service = {.panel = panel};

static const struct rv_descriptor extension = {
    .size = sizeof extension,
    .service = &service,
    RV_HOOKS(hooks),
    RV_SETTINGS(settings),
    .unload = unload,
    .setting_changed = setting_changed,
    RV_ENTRIES(entries),
};

const struct rv_descriptor *rv_module_entry(rv_extension_handle handle)
{
    self = handle;
    /* The preset name is copied once: a language switch changes it at the next load. */
    eq_presets_start(rv_resource_string(self, rv_text(self, RV_TEXT_STOCK(custom))));
    return &extension;
}
