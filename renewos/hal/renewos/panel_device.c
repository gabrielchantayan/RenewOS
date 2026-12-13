/* SPDX-License-Identifier: GPL-3.0-only */

#include "osos-2.0.5.h"
#include "rv_api.h"
#include "rv_libc.h"
#include "rv_menus.h"
#include "rv_library_sorting.h"
#include "player.h"
#include "ui_locale.h"
#include "ui_shell.h"

extern int panel_volume(struct rv_panel *, int event, int arg);
extern int panel_basics(struct rv_panel *, int event, int arg);
extern unsigned panel_media_count(unsigned index);
extern uint64_t panel_shared_bytes(void);
extern unsigned panel_sort_value(unsigned list);
extern int panel_sort_set(unsigned list, unsigned choice);

enum item { ABOUT, VOLUME, CAP, CURVE, SOUND, RADIO, SORT, LEGAL, RESET };
enum page { DEVICE, STORAGE, COUNTS, BASIC, ACCESSORY, LIBRARY, LIMIT, REGIONS,
            NOTICES, CONFIRM, LANGUAGE, SORT_LISTS, SORT_CHOICES };

static const char *const labels[] = {
    "About", "Volume", "Volume Limit", "Volume Curve", "Sound Check", "Radio Regions",
    "Sort By", "Legal", "Reset Settings"
};
enum { ITEM_COUNT = sizeof labels / sizeof labels[0] };
static void *model;
static enum page page;
static uint8_t items[ITEM_COUNT];
static enum item parent_item;
static int region;

static int sort_list;
static const char *const sort_labels[] = {"Cover Flow", "Albums", "Artist's Albums", "Songs"};
static const char *const sort_values[RV_SORT_COUNT][5] = {
    [RV_SORT_FLOW] = {"Album Artist", "Name", "Oldest", "Newest", "Last Added"},
    [RV_SORT_ALBUMS] = {"Name", "Album Artist", "Oldest", "Newest", "Last Added"},
    [RV_SORT_BY_ARTIST] = {"Name", "Oldest", "Newest", "Last Added"},
    [RV_SORT_SONGS] = {"Name", "Artist", "Album", "Year", "Last Added"}
};

static void show_sort_lists(struct rv_panel *p, int selected)
{
    page = SORT_LISTS;
    *p = (struct rv_panel){.count = RV_SORT_COUNT, .meter = -1, .selected = selected};
}

/* 2.0.5 SettingsModel method used by Settings_HandleAction. */
static RV_ARM void toggle_sound(void)
{
    typedef void (*toggle_fn)(void *);
    ((toggle_fn)0x081e37e0u)(model);
}

/* TCSettings_RadioRegions passes the list index, not the tuner region code,
 * to the radio model. That method applies the region and saves the preference. */
static RV_ARM void set_region(int index)
{
    typedef void *(*get_fn)(void);
    typedef void (*set_fn)(void *, int);
    void *radio = ((get_fn)0x081105dc)();
    RV_METHOD(radio, 0xac, set_fn)(radio, index);
}

static const char *region_label(int index)
{
    return ResourceService_GetString(UI_GetResourceService(), 0x0dad0bb5 + index);
}

static const char *display_region(int index)
{
    static const char *const names[] = {"Americas", "Asia", "Australia", "Europe", "Japan"};
    return ui_locale_armenian() ? ui_tr(names[index]) : region_label(index);
}

static void device(struct rv_panel *p)
{
    page = DEVICE;
    int n = 0, selected = 0;
    for (int i = 0; i < ITEM_COUNT; ++i) {
        if (i == CAP && !rv_ui_settings_visible(RV_SETTINGS_VOLUME_LIMIT)) continue;
        if (i == RADIO && !rv_ui_settings_visible(RV_SETTINGS_RADIO_REGIONS)) continue;
        if (i == (int)parent_item) selected = n;
        items[n++] = i;
    }
    *p = (struct rv_panel){.flags = RV_PANEL_DEVICE, .count = n, .meter = -1,
                           .selected = selected};
}

static void device_row(struct rv_panel *p, enum item item)
{
    p->label = labels[item];
    unsigned property;
    switch (item) {
    case VOLUME: {
        static char value[5];
        rv_format(value, sizeof value, "%d%%", player_volume_percent());
        p->value = value;
        return;
    }
    case CURVE:
        p->value = ui_tr(player_volume_perceptual() ? "Perceptual" : "Native");
        return;
    case SOUND: property = 0x8910; break;
    case RADIO: property = 0x890e; break;
    default: return;
    }
    p->value = ResourceService_GetString(model, property);
    if (ui_locale_armenian() && p->value) {
        if (item == RADIO) {
            for (int i = 0; i < 5; ++i)
                if (!strcmp(p->value, region_label(i))) {
                    p->value = display_region(i);
                    break;
                }
        } else {
            const char *on = ResourceService_GetString(UI_GetResourceService(), RES_Settings_On_String);
            p->value = ui_tr(!strcmp(p->value, on) ? "On" : "Off");
        }
    }
}

/* SettingsMenu_About_Screen uses these services' Str properties. App and
 * SettingsModel each reuse a scratch string, so read only the row being drawn. */
static RV_ARM int has_accessory(void)
{
    typedef int (*present_fn)(void *);
    void *accessory = RV_FIELD(App, 0x440, void *);
    return RV_METHOD(accessory, 0x74, present_fn)(accessory);
}

/* Match the four CapacityView_Draw (08137738) segments, including the
 * difference of the two video counters. Snapshot once, not per paint. */
static uint64_t space[6];
static RV_ARM void load_space(void)
{
    typedef uint64_t (*disk_fn)(void);
    typedef uint64_t (*size_fn)(void *);
    void *browser = RV_FIELD(App, App_browser, void *);
    uint64_t free_bytes = ((disk_fn)0x0804b124)();
    uint64_t total = ((disk_fn)0x0804b108)();
    uint64_t video = ((size_fn)0x08047168)(browser);
    uint64_t excluded = ((size_fn)0x08047118)(browser);
    space[0] = total > free_bytes ? total - free_bytes : 0;
    space[1] = free_bytes;
    /* The Apple capacity counters exclude the in-memory shared tail. */
    space[2] = ((size_fn)0x080470f0)(browser) + panel_shared_bytes();
    space[3] = video > excluded ? video - excluded : 0;
    space[4] = ((size_fn)0x08047134)(browser);
    uint64_t media = space[2] + space[3] + space[4];
    space[5] = space[0] > media ? space[0] - media : 0;
}

static RV_ARM const char *format_space(uint64_t bytes)
{
    /* SettingsModel's localized byte formatter takes bytes in r2:r3. */
    typedef const char *(*format_fn)(void *, uint64_t);
    return ((format_fn)0x081e35c0)(model, bytes);
}

static void about(struct rv_panel *p, enum page next)
{
    if (next == ACCESSORY && !has_accessory()) next = LIBRARY;
    page = next;
    *p = (struct rv_panel){.flags = RV_PANEL_READONLY, .meter = -1};
    static const uint8_t rows[] = {[STORAGE] = 6, [COUNTS] = 7, [BASIC] = 3,
                                   [ACCESSORY] = 5, [LIBRARY] = 4};
    if (page == STORAGE) load_space();
    p->count = rows[page];
}

static void about_row(struct rv_panel *p, int row)
{
    static const char *const storage[] = {"Used", "Free", "Audio", "Video", "Photos", "Other"};
    static const char *const counts[] = {
        "Songs", "Videos", "Podcasts", "iTunes U", "Photos", "Games", "Contacts"
    };
    static const uint16_t count_ids[] = {0x63ce, 0x63d0, 0x63d2, 0x63cc, 0x63d4, 0x6d55};
    static const char *const basic[] = {"Serial Number", "Model", "Version"};
    static const uint16_t basic_ids[] = {0x6404, 0x6405, 0x6402};
    static const char *const accessory[] = {"Name", "Model", "Manufacturer", "Serial Number", "Version"};
    static const char *const library[] = {"Songs", "Artists", "Albums", "Genres"};
    static char number[12];
    switch (page) {
    case STORAGE:
        p->label = ui_tr(storage[row]);
        p->value = format_space(space[row]);
        break;
    case COUNTS:
        p->label = ui_tr(counts[row]);
        if (!row) {
            rv_format(number, sizeof number, "%u", panel_media_count(0));
            p->value = number;
        } else {
            p->value = ResourceService_GetString(row == 6 ? UI_FindServiceById(0x6d00) : App,
                                                 count_ids[row - 1]);
        }
        break;
    case BASIC:
        p->label = ui_tr(basic[row]);
        p->value = ResourceService_GetString(App, basic_ids[row]);
        break;
    case ACCESSORY:
        p->label = ui_tr(accessory[row]);
        p->value = ResourceService_GetString(RV_FIELD(App, 0x440, void *), 0x9281 + row);
        break;
    case LIBRARY:
        p->label = ui_tr(library[row]);
        rv_format(number, sizeof number, "%u", panel_media_count(row));
        p->value = number;
        break;
    default: break;
    }
}

/* Legal_Line1_String, then the 66 odd-numbered Str resources 0047..00c9.
 * The presenter wraps the borrowed strings directly, including long notices. */
static const char *notice_row(int row)
{
    unsigned id = row ? 0x0dad0045 + 2 * row : 0x0dad0044;
    return ResourceService_GetString(UI_GetResourceService(), id);
}

static int child(struct rv_panel *p, int event, int arg)
{
    /* As on 08212820, after a confirmed reset language selection is mandatory. */
    if (page == LANGUAGE && event == RV_PANEL_BACK) return RV_PANEL_OK;
    int result = page == LIMIT ? panel_volume(p, event, arg) : panel_basics(p, event, arg);
    if (page == LIMIT && result == RV_PANEL_UNAVAILABLE && event == RV_PANEL_OPEN) device(p);
    if (result != RV_PANEL_CLOSE) return result;
    device(p);
    return RV_PANEL_OK;
}

int panel_device(struct rv_panel *p, int event, int arg)
{
    if (event == RV_PANEL_OPEN) {
        model = SettingsModel_GetInstance();
        parent_item = ABOUT;
        device(p);
    } else if (page == LIMIT || page == LANGUAGE) {
        return child(p, event, arg);
    } else if (event == RV_PANEL_BACK) {
        if (page == DEVICE) return RV_PANEL_CLOSE;
        if (page == SORT_CHOICES) show_sort_lists(p, sort_list);
        else device(p);
    } else if (event == RV_PANEL_ROW) {
        switch (page) {
        case DEVICE: device_row(p, items[arg]); break;
        case SORT_LISTS:
            p->label = ui_tr(sort_labels[arg]);
            p->value = ui_tr(sort_values[arg][panel_sort_value(arg)]);
            break;
        case SORT_CHOICES:
            p->label = ui_tr(sort_values[sort_list][arg]);
            if (panel_sort_value(sort_list) == (unsigned)arg) p->value = "\xe2\x9c\x93";
            break;
        case NOTICES: p->label = notice_row(arg); break;
        case CONFIRM: p->label = ui_tr(arg ? "Reset All Settings" : "Cancel"); break;
        case REGIONS:
            p->label = display_region(arg);
            if (region == arg) p->value = "\xe2\x9c\x93";
            break;
        default: about_row(p, arg); break;
        }
    } else if (event == RV_PANEL_SELECT) {
        if (page == DEVICE) {
            parent_item = items[arg];
            switch (parent_item) {
            case ABOUT: about(p, STORAGE); break;
            case VOLUME:
            case CAP:
                page = LIMIT;
                return child(p, RV_PANEL_OPEN, parent_item == VOLUME);
            case CURVE:
                if (!player_volume_toggle_curve()) return RV_PANEL_UNAVAILABLE;
                break;
            case SOUND:
                toggle_sound();
                break;
            case SORT:
                show_sort_lists(p, 0);
                break;
            case RADIO: {
                const char *current = ResourceService_GetString(model, 0x890e);
                page = REGIONS;
                region = -1;
                for (int i = 0; i < 5; ++i)
                    if (!strcmp(current, region_label(i))) region = i;
                *p = (struct rv_panel){.count = 5, .selected = region < 0 ? 0 : region, .meter = -1};
                break;
            }
            case LEGAL:
                page = NOTICES;
                *p = (struct rv_panel){.count = 67, .flags = RV_PANEL_TEXT, .meter = -1};
                break;
            case RESET:
                page = CONFIRM;
                *p = (struct rv_panel){.count = 2, .meter = -1};
                break;
            }
        } else if (page == SORT_LISTS) {
            page = SORT_CHOICES;
            sort_list = arg;
            *p = (struct rv_panel){.count = arg == RV_SORT_BY_ARTIST ? 4 : 5, .meter = -1,
                                   .selected = panel_sort_value(arg)};
        } else if (page == SORT_CHOICES) {
            if (!panel_sort_set(sort_list, arg)) return RV_PANEL_UNAVAILABLE;
            show_sort_lists(p, sort_list);
        } else if (page == REGIONS) {
            set_region(arg);
            device(p);
        } else if (page == CONFIRM) {
            if (arg == 1) {
                for (unsigned i = 0; i < RV_SORT_COUNT; ++i)
                    if (panel_sort_value(i) && !panel_sort_set(i, 0)) return RV_PANEL_UNAVAILABLE;
                SettingsModel_ResetAllSettings(model);
                page = LANGUAGE;
                *p = (struct rv_panel){.meter = -1};
                return child(p, RV_PANEL_OPEN, UI_SETTING_LANGUAGE);
            }
            device(p);
        } else if (page >= STORAGE && page <= LIBRARY) {
            about(p, page == LIBRARY ? STORAGE : page + 1);
        }
    }
    return RV_PANEL_OK;
}
