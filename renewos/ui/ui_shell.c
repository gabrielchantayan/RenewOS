#include "ui_shell.h"
#include "ui_locale.h"
#include "ui_font.h"
#include "ui_symbols.h"
#include "ui_picker.h"
#ifdef RENEW_DEVICE_SHELL
#include "style.h"
#endif

#include <stddef.h>
#if __STDC_HOSTED__
#include <stdio.h>
#else
#include "rv_libc.h"
#endif

/* Format unsigned integer into buf, returns length */
static int fmt_u32(char *buf, uint32_t v) {
    char tmp[12];
    int n = 0;
    if (v == 0u) {
        buf[0] = '0';
        buf[1] = '\0';
        return 1;
    }
    while (v > 0u) {
        tmp[n++] = (char)('0' + (v % 10u));
        v /= 10u;
    }
    for (int i = 0; i < n; ++i) {
        buf[i] = tmp[n - 1 - i];
    }
    buf[n] = '\0';
    return n;
}

/* Format M:SS or -M:SS */
static void fmt_time(char *buf, uint32_t sec, int negative) {
    int p = 0;
    if (negative) buf[p++] = '-';
    uint32_t mins = sec / 60u;
    uint32_t rem = sec % 60u;
    p += fmt_u32(buf + p, mins);
    buf[p++] = ':';
    buf[p++] = (char)('0' + (rem / 10u));
    buf[p++] = (char)('0' + (rem % 10u));
    buf[p] = '\0';
}

/* Format 01..99 zero-padded track number */
static void fmt_track_num(char *buf, uint16_t num) {
    if (num < 10u) {
        buf[0] = '0';
        buf[1] = (char)('0' + num);
        buf[2] = '\0';
    } else {
        fmt_u32(buf, num);
    }
}

/* The order within each menu is part of the saved visibility record. */
typedef struct {
    const char *label;
    const struct ui_symbol *icon;
    ui_screen_t destination;
} menu_item_t;

enum { HOME_ROWS = 9, MUSIC_ROWS = 8, HOME_BOOKS = 1, HOME_PODCASTS = 2,
       HOME_SHUFFLE = 6, HOME_SETTINGS = 8 };

static const menu_item_t menus[2][HOME_ROWS] = {
    {
        {"Music", &sf_music_menu, UI_SCREEN_MUSIC},
        [HOME_BOOKS] = {"Audiobooks", &sf_audiobooks, UI_SCREEN_PANEL},
        [HOME_PODCASTS] = {"Podcasts", &sf_radio, UI_SCREEN_PANEL},
        {"Playlists", &sf_playlists, UI_SCREEN_PLAYLISTS},
        {"Now Playing", &sf_now_playing, UI_SCREEN_NOW_PLAYING},
        {"Cover Flow", &sf_cover_flow, UI_SCREEN_COVER_FLOW},
        [HOME_SHUFFLE] = {"Shuffle Songs", &sf_menu_shuffle, UI_SCREEN_NOW_PLAYING},
        {"Queue", &sf_queue, UI_SCREEN_QUEUE},
        [HOME_SETTINGS] = {"Settings", &sf_settings, UI_SCREEN_SETTINGS}
    }, {
        {"Cover Flow", &sf_cover_flow, UI_SCREEN_COVER_FLOW},
        {"Artists", &sf_artists, UI_SCREEN_ARTISTS},
        {"Album Artists", &sf_album_artists, UI_SCREEN_ALBUM_ARTISTS},
        {"Albums", &sf_albums, UI_SCREEN_ALBUMS},
        {"Songs", &sf_music_menu, UI_SCREEN_SONGS},
        {"Genres", &sf_genres, UI_SCREEN_GENRES},
        {"Playlists", &sf_playlists, UI_SCREEN_PLAYLISTS},
        {"Explore", &sf_extensions, UI_SCREEN_EXPLORE}
    }
};

static const menu_item_t explore[UI_EXPLORE_COUNT] = {
    [UI_EXPLORE_SEARCH] = {"Search", &sf_sort, UI_SCREEN_PANEL},
    [UI_EXPLORE_FOLDERS] = {"Folders", &sf_albums, UI_SCREEN_PANEL},
    [UI_EXPLORE_LISTENING] = {"Listening", &sf_scrobble, UI_SCREEN_PANEL},
    [UI_EXPLORE_PLAYLISTS] = {"Saved Playlists", &sf_playlists, UI_SCREEN_PANEL},
    [UI_EXPLORE_TRACK] = {"Current Song", &sf_now_playing, UI_SCREEN_PANEL},
    [UI_EXPLORE_HEALTH] = {"Library Health", &sf_info, UI_SCREEN_PANEL}
};

static int menu_rows(int music) {
    return music ? MUSIC_ROWS : HOME_ROWS;
}

static const ui_menus_t default_menus = {.version = 3};

void ui_shell_load_menus(ui_shell_t *sh, const uint8_t *blob, unsigned bytes) {
    ui_menus_t prefs = default_menus;
    if (blob && bytes == sizeof prefs) {
        __builtin_memcpy(&prefs, blob, sizeof prefs);
        if (prefs.version != default_menus.version || prefs.hidden[0] >= (1u << HOME_ROWS) ||
            (prefs.hidden[0] & (1u << HOME_SETTINGS)) || prefs.hidden[1] >= (1u << MUSIC_ROWS) - 1)
            prefs = default_menus;
    } else if (blob && bytes == 3 && (blob[0] == 1 || blob[0] == 2) &&
               !(blob[1] & 0x90) && blob[2] < (blob[0] == 1 ? 127 : 255)) {
        /* v1/v2: Music, Playlists, Now Playing, Cover Flow, Settings,
         * Shuffle, Queue. New entries are visible even on a customized Home. */
        prefs.hidden[0] = (blob[1] & 1) | ((blob[1] & 14) << 2) | ((blob[1] & 96) << 1);
        prefs.hidden[1] = blob[2];
    }
    sh->settings.menus = prefs;
}

static int menu_row(unsigned hidden, int visible) {
    for (int i = 0; i <= visible; ++i)
        if (hidden & (1u << i)) ++visible;
    return visible;
}

static int menu_count(int music, unsigned hidden) {
    int count = menu_rows(music);
    for (; hidden; hidden &= hidden - 1) --count;
    return count;
}

static int menu_locked(int music, unsigned hidden, int row) {
    return music ? (hidden | (1u << row)) == (1u << MUSIC_ROWS) - 1 : row == HOME_SETTINGS;
}

static int page_start(int selected, int count, int visible) {
    if (count <= visible) return 0;
    int start = selected - selected % visible;
    return start > count - visible ? count - visible : start;
}

static void position_list(const ui_shell_t *sh, ui_nav_frame_t *f, int count) {
    int visible = ui_visible_rows(sh, f->screen);
    if (count <= visible) {
        f->scroll = 0;
    } else if (sh->settings.wheel.value[UI_WHEEL_PAGING]) {
        f->scroll = page_start(f->selected, count, visible);
    } else {
        if (f->scroll > count - visible) f->scroll = count - visible;
        if (f->selected < f->scroll) f->scroll = f->selected;
        if (f->selected >= f->scroll + visible) f->scroll = f->selected - visible + 1;
    }
}

static void change_menu(ui_shell_t *sh, int music, int row) {
    uint16_t *mask = &sh->settings.menus.hidden[music];
    if (row != menu_rows(music) && menu_locked(music, *mask, row)) return;
    unsigned next = row == menu_rows(music) ? 0 : *mask ^ (1u << row);
    /* Preserve the logical selection even when a shortcut suspended Music.
     * If that item was hidden, prefer the next one, then the previous. */
    for (int i = 0; i < sh->depth; ++i) {
        ui_nav_frame_t *f = &sh->stack[i];
        if (f->screen != (music ? UI_SCREEN_MUSIC : UI_SCREEN_HOME)) continue;
        int item = menu_row(*mask, f->selected);
        int rank = 0;
        for (int j = 0; j < item; ++j)
            if (!(next & (1u << j))) ++rank;
        int count = menu_count(music, next);
        f->selected = rank < count ? rank : rank - 1;
        position_list(sh, f, count);
    }
    *mask = next;
}

enum ui_spoken_menu ui_home_spoken(const ui_shell_t *sh) {
    if (ui_shell_screen(sh) != UI_SCREEN_HOME) return UI_SPOKEN_NONE;
    int row = menu_row(sh->settings.menus.hidden[0], ui_shell_selected(sh));
    return row == HOME_BOOKS ? UI_BOOKS : row == HOME_PODCASTS ? UI_PODCASTS : UI_SPOKEN_NONE;
}

static int shuffle_selected(const ui_shell_t *sh, const ui_nav_frame_t *f) {
    return f->screen == UI_SCREEN_HOME &&
           menu_row(sh->settings.menus.hidden[0], f->selected) == HOME_SHUFFLE;
}

static const struct {
    const char *label;
    const struct ui_symbol *icon;
    int first;
} groups[UI_GROUP_COUNT + 1] = {
    [UI_GROUP_PLAYBACK] = {"Playback", &sf_play, UI_SETTING_SHUFFLE},
    [UI_GROUP_SOUND] = {"Sound", &sf_eq, UI_SETTING_EQ},
    [UI_GROUP_DISPLAY] = {"Display & Motion", &sf_brightness, UI_SETTING_BRIGHTNESS},
    [UI_GROUP_APPEARANCE] = {"Appearance", &sf_appearance, UI_SETTING_THEMES},
    [UI_GROUP_CONTROLS] = {"Controls", &sf_wheel, UI_SETTING_CLICK_WHEEL},
    [UI_GROUP_LIBRARY] = {"Library", &sf_music_menu, UI_SETTING_HEALTH},
    [UI_GROUP_SYSTEM] = {"System", &sf_settings, UI_SETTING_ABOUT},
    [UI_GROUP_COUNT] = {.first = UI_SETTING_COUNT}
};

static const struct {
    const char *label;
    const struct ui_symbol *icon;
} settings[UI_SETTING_COUNT] = {
    [UI_SETTING_SHUFFLE] = {"Shuffle", &sf_menu_shuffle},
    [UI_SETTING_REPEAT] = {"Repeat", &sf_repeat},
    [UI_SETTING_PLAY_MODE] = {"Play Mode", &sf_play},
    [UI_SETTING_SPEED] = {"Playback Speed", &sf_play},
    [UI_SETTING_AUDIOBOOKS] = {"Audiobooks", &sf_audiobooks},
    [UI_SETTING_SLEEP] = {"Sleep Timer", &sf_date_time},
    [UI_SETTING_EQ] = {"EQ", &sf_eq},
    [UI_SETTING_VOLUME] = {"Volume", &sf_volume_limit},
    [UI_SETTING_VOLUME_LIMIT] = {"Volume Limit", &sf_volume_limit},
    [UI_SETTING_VOLUME_CURVE] = {"Volume Curve", &sf_sound_check},
    [UI_SETTING_SOUND_CHECK] = {"Sound Check", &sf_sound_check},
    [UI_SETTING_AUDIO] = {"Audio Processing", &sf_sound_check},
    [UI_SETTING_BRIGHTNESS] = {"Brightness", &sf_brightness},
    [UI_SETTING_BACKLIGHT] = {"Backlight", &sf_backlight},
    [UI_SETTING_SCREEN_OFF_ON_LOCK] = {"Screen Off on Lock", &sf_backlight},
    [UI_SETTING_REDUCE_MOTION] = {"Reduce Motion", &sf_mode},
    [UI_SETTING_RETURN_DELAY] = {"Return to Now Playing", &sf_now_playing},
    [UI_SETTING_THEMES] = {"Themes", &sf_appearance},
    [UI_SETTING_STYLE] = {"Custom Style", &sf_appearance},
    [UI_SETTING_SCHEDULE] = {"Automatic Mode", &sf_date_time},
    [UI_SETTING_MAIN_MENU] = {"Main Menu", &sf_home},
    [UI_SETTING_MUSIC_MENU] = {"Music Menu", &sf_music_menu},
    [UI_SETTING_CLICK_WHEEL] = {"Click Wheel", &sf_wheel},
    [UI_SETTING_CLICKER] = {"Clicker", &sf_clicker},
    [UI_SETTING_BUTTON_SHORTCUTS] = {"Button Shortcuts", &sf_wheel},
    [UI_SETTING_HEALTH] = {"Library Health", &sf_info},
    [UI_SETTING_SCROBBLING] = {"Last.fm Scrobbling", &sf_scrobble},
    [UI_SETTING_ABOUT] = {"About", &sf_info},
    [UI_SETTING_LANGUAGE] = {"Language", &sf_language},
    [UI_SETTING_DATE_TIME] = {"Date & Time", &sf_date_time},
    [UI_SETTING_RADIO] = {"Radio Regions", &sf_radio},
    [UI_SETTING_UI_MODE] = {"UI Mode", &sf_mode},
    [UI_SETTING_LEGAL] = {"Legal", &sf_legal},
    [UI_SETTING_RESET] = {"Reset Settings", &sf_reset}
};

static int group_count(const ui_settings_t *s, int group) {
    int n = groups[group + 1].first - groups[group].first;
    if (group == UI_GROUP_SOUND) n -= s->hide_volume_limit;
    if (group == UI_GROUP_SYSTEM) n -= s->hide_radio;
    return n + s->provider_count;
}

int ui_setting_at(const ui_shell_t *sh, int row) {
    const ui_settings_t *s = &sh->settings;
    int group = sh->stack[sh->depth - 1].context_idx;
    int id = groups[group].first + row;
    if (group == UI_GROUP_SOUND && s->hide_volume_limit && id >= UI_SETTING_VOLUME_LIMIT) ++id;
    if (group == UI_GROUP_SYSTEM && s->hide_radio && id >= UI_SETTING_RADIO) ++id;
    /* Keep UI Mode, Legal and Reset below USB and extension entries. */
    int insert = group == UI_GROUP_SYSTEM ? UI_SETTING_UI_MODE : groups[group + 1].first;
    if (id < insert) return id;
    if (id >= insert + s->provider_count) return id - s->provider_count;
    int index = s->provider_index(group, id - insert);
    return index < 0 ? -1 : UI_SETTING_COUNT + index;
}

static const char *const k_button_labels[UI_BUTTON_COUNT] = {
    "Hold Menu", "Hold Play", "Hold Center", "Hold Previous", "Hold Next"
};
static const struct {
    const char *label;
    ui_screen_t screen;
} shortcuts[UI_SHORTCUT_COUNT] = {
    [UI_SHORTCUT_OFF] = {.label = "Off"},
    [UI_SHORTCUT_HOME] = {"Home", UI_SCREEN_HOME},
    [UI_SHORTCUT_MUSIC] = {"Music", UI_SCREEN_MUSIC},
    [UI_SHORTCUT_NOW_PLAYING] = {"Now Playing", UI_SCREEN_NOW_PLAYING},
    [UI_SHORTCUT_QUEUE] = {"Queue", UI_SCREEN_QUEUE},
    [UI_SHORTCUT_COVER_FLOW] = {"Cover Flow", UI_SCREEN_COVER_FLOW},
    [UI_SHORTCUT_SETTINGS] = {"Settings", UI_SCREEN_SETTINGS},
    [UI_SHORTCUT_CONTEXT] = {.label = "Context Menu"}
};

_Static_assert(sizeof(ui_shortcuts_t) == 6, "button shortcut record layout");
static const ui_shortcuts_t k_default_shortcuts = {
    .version = 1,
    .action = {
        [UI_BUTTON_MENU] = UI_SHORTCUT_HOME,
        [UI_BUTTON_PLAY] = UI_SHORTCUT_NOW_PLAYING,
        [UI_BUTTON_CENTER] = UI_SHORTCUT_CONTEXT
    }
};

static unsigned shortcut_count(int button) {
    return button == UI_BUTTON_CENTER ? UI_SHORTCUT_COUNT : UI_SHORTCUT_CONTEXT;
}

void ui_shell_load_shortcuts(ui_shell_t *sh, const uint8_t *blob, unsigned bytes) {
    ui_shortcuts_t prefs;
    if (blob && bytes == sizeof prefs && blob[0] == k_default_shortcuts.version) {
        __builtin_memcpy(&prefs, blob, sizeof prefs);
        for (int i = 0; i < UI_BUTTON_COUNT; ++i) {
            if (prefs.action[i] >= shortcut_count(i)) {
                prefs = k_default_shortcuts;
                break;
            }
        }
    } else {
        prefs = k_default_shortcuts;
    }
    sh->settings.shortcuts = prefs;
}

static const char *const k_shuffle_vals[]   = { "Off", "Songs", "Albums" };
static const char *const k_repeat_vals[]    = { "Off", "One", "All" };
static const char *const k_eq_vals[UI_EQ_COUNT] = {
    "Off", "Acoustic", "Bass Booster", "Bass Reducer", "Classical", "Dance", "Deep",
    "Electronic", "Flat", "Hip Hop", "Jazz", "Latin", "Loudness", "Lounge", "Piano",
    "Pop", "R&B", "Rock", "Small Speakers", "Spoken Word", "Treble Booster",
    "Treble Reducer", "Vocal Booster", "Custom"
};
static const char *const k_backlight_vals[UI_BACKLIGHT_COUNT] = {
    "Off", "2s", "5s", "10s", "15s", "20s", "30s", "Always On"
};
static const char *const k_clicker_vals[] = {"Off", "Speaker", "Headphones", "Both"};
static const char *const k_play_vals[] = {"Album Only", "Continue"};

static const struct {
    const char *const *labels;
    unsigned count;
} choices[UI_SETTING_COUNT] = {
    [UI_SETTING_EQ] = {k_eq_vals, UI_EQ_COUNT},
    [UI_SETTING_BACKLIGHT] = {k_backlight_vals, UI_BACKLIGHT_COUNT},
    [UI_SETTING_CLICKER] = {k_clicker_vals, 4},
    [UI_SETTING_PLAY_MODE] = {k_play_vals, 2}
};

static uint8_t *choice_value(ui_settings_t *s, int row) {
    switch (row) {
        case UI_SETTING_EQ: return &s->eq_preset;
        case UI_SETTING_BACKLIGHT: return &s->backlight_idx;
        case UI_SETTING_CLICKER: return &s->clicker;
        default: return &s->continuous;
    }
}

static const char *const k_onoff_vals[]     = { "Off", "On" };
static const char *const k_uimode_vals[]    = { "RenewOS", "Classic" };

static int index_at(ui_index_t list, int row) {
    if (row < 0 || row >= list.count) return -1;
    int i = list.first + row;
    return list.order ? list.order[i] : i;
}

static ui_index_t album_list(const ui_library_t *lib, const ui_nav_frame_t *f) {
    if (!lib) return (ui_index_t){0};
    int idx = f->context_idx;
    if (f->screen == UI_SCREEN_COVER_FLOW) return (ui_index_t){lib->flow_order, 0, lib->album_count};
    if (!f->filter_kind || idx < 0) return (ui_index_t){lib->album_order, 0, lib->album_count};
    if (f->filter_kind == 1 && lib->artist_albums && idx < lib->artist_count)
        return lib->artist_albums[idx];
    if (f->filter_kind == 2 && lib->album_artist_albums && idx < lib->album_artist_count)
        return lib->album_artist_albums[idx];
    return (ui_index_t){0};
}

ui_index_t ui_album_scope(const ui_shell_t *sh) {
    const ui_nav_frame_t *f = &sh->stack[sh->depth - 1];
    if (!sh->settings.continuous || f->screen != UI_SCREEN_ALBUM_TRACKS || sh->depth < 2)
        return (ui_index_t){0};
    --f;
    if (f->screen != UI_SCREEN_ALBUMS && f->screen != UI_SCREEN_COVER_FLOW)
        return (ui_index_t){0};
    return album_list(sh->lib, f);
}

unsigned ui_album_tracks(const ui_library_t *lib, ui_index_t albums, uint16_t *out,
                         unsigned track, unsigned *selected) {
    unsigned n = 0;
    for (int i = 0; i < albums.count; ++i) {
        const ui_album_t *a = &lib->albums[index_at(albums, i)];
        unsigned at = track - a->first_track;
        if (selected && at < a->track_count) *selected = n + at;
        if (out)
            for (unsigned j = 0; j < a->track_count; ++j) out[n + j] = a->first_track + j;
        n += a->track_count;
    }
    return n;
}

int ui_visible_album(const ui_shell_t *sh, int row) {
    const ui_nav_frame_t *f = &sh->stack[sh->depth - 1];
    if (f->screen == UI_SCREEN_COVER_FLOW) return index_at(album_list(sh->lib, f), row);
    if (f->screen != UI_SCREEN_ALBUMS || row <= 0) return -1;
    return index_at(album_list(sh->lib, f), row - 1);
}

static ui_index_t track_list(const ui_library_t *lib, const ui_nav_frame_t *f) {
    if (!lib) return (ui_index_t){0};
    int idx = f->context_idx;
    if (f->screen == UI_SCREEN_SONGS && lib->title_order)
        return (ui_index_t){lib->title_order, 0, lib->track_count};
    if (idx < 0) return (ui_index_t){0};
    if (f->screen == UI_SCREEN_ALBUM_TRACKS && idx < lib->album_count) {
        const ui_album_t *a = &lib->albums[idx];
        return (ui_index_t){NULL, a->first_track, a->track_count};
    }
    if (f->screen == UI_SCREEN_GENRE_TRACKS && idx < lib->genre_count)
        return lib->genres[idx].tracks;
    if (f->screen == UI_SCREEN_PLAYLIST_TRACKS && idx < lib->playlist_count)
        return lib->playlists[idx].tracks;
    return (ui_index_t){0};
}

/* Row zero is an action, never an entry in an index or a playback queue. */
static const char *random_label(ui_screen_t screen) {
    switch (screen) {
        case UI_SCREEN_ARTISTS:       return "Random Artist";
        case UI_SCREEN_ALBUM_ARTISTS: return "Random Album Artist";
        case UI_SCREEN_ALBUMS:        return "Random Album";
        case UI_SCREEN_GENRES:        return "Random Genre";
        case UI_SCREEN_PLAYLISTS:     return "Random Playlist";
        case UI_SCREEN_SONGS:
        case UI_SCREEN_ALBUM_TRACKS:
        case UI_SCREEN_GENRE_TRACKS:
        case UI_SCREEN_PLAYLIST_TRACKS: return "Random Song";
        default: return NULL;
    }
}

/* Resolve only at activation. Keep the cursor on Random when going back.
 * Scale the high bits of the generator, not its short-period low bits. */
static int browse_row(ui_shell_t *sh, const ui_nav_frame_t *f, unsigned entries) {
    if (f->selected) return f->selected - 1;
    sh->random_state = 1664525u * sh->random_state + 1013904223u;
    return (int)(((uint64_t)sh->random_state * entries) >> 32);
}

int ui_shell_queue(ui_shell_t *sh, const uint16_t **order, unsigned *first,
                   unsigned *count, unsigned *selected) {
    const ui_nav_frame_t *f = &sh->stack[sh->depth - 1];
    if (!sh->lib || !sh->lib->track_count) return 0;
    int shuffle = shuffle_selected(sh, f);
    ui_index_t list = shuffle ? (ui_index_t){NULL, 0, sh->lib->track_count}
                              : track_list(sh->lib, f);
    if (!list.count) return 0;
    int row = shuffle ? 0 : browse_row(sh, f, list.count);
    if (row >= list.count) return 0;
    *order = list.order;
    *first = list.first;
    *count = list.count;
    *selected = (unsigned)row;
    return 1;
}

static int entry_count(const ui_shell_t *sh, const ui_nav_frame_t *f) {
    switch (f->screen) {
        case UI_SCREEN_HOME:
        case UI_SCREEN_MUSIC: {
            int music = f->screen == UI_SCREEN_MUSIC;
            return menu_count(music, sh->settings.menus.hidden[music]);
        }
        case UI_SCREEN_EXPLORE:      return UI_EXPLORE_COUNT;
        case UI_SCREEN_MENU_EDITOR:  return menu_rows(f->context_idx) + 1;
        case UI_SCREEN_MENU_RESET:    return 2;
        case UI_SCREEN_QUEUE:         return sh->queue.count;
        case UI_SCREEN_ACTIONS:       return f->context_idx == UI_SCREEN_QUEUE ? 5 :
                                             4 + (!sh->target_albums && sh->target.count == 1);
        case UI_SCREEN_INSERT:        return 5;
        case UI_SCREEN_SETTINGS:      return UI_GROUP_COUNT;
        case UI_SCREEN_SETTING_GROUP: return group_count(&sh->settings, f->context_idx);
        case UI_SCREEN_APPEARANCE:    return sh->themes.custom ? UI_THEME_ROWS : (int)ui_theme_count(&sh->themes);
        case UI_SCREEN_CLICK_WHEEL:   return UI_WHEEL_ROWS;
        case UI_SCREEN_BUTTON_SHORTCUTS: return UI_BUTTON_COUNT;
        case UI_SCREEN_CHOICE:        return choices[f->context_idx].count;
        case UI_SCREEN_PANEL:         return sh->panel.count;
        case UI_SCREEN_ARTISTS:       return sh->lib ? (int)sh->lib->artist_count : 0;
        case UI_SCREEN_ALBUM_ARTISTS: return sh->lib ? (int)sh->lib->album_artist_count : 0;
        case UI_SCREEN_ALBUMS:        return album_list(sh->lib, f).count;
        case UI_SCREEN_GENRES:        return sh->lib ? sh->lib->genre_count : 0;
        case UI_SCREEN_PLAYLISTS:     return sh->lib ? sh->lib->playlist_count : 0;
        case UI_SCREEN_SONGS:
        case UI_SCREEN_GENRE_TRACKS:
        case UI_SCREEN_PLAYLIST_TRACKS:
        case UI_SCREEN_ALBUM_TRACKS:  return track_list(sh->lib, f).count;
        case UI_SCREEN_COVER_FLOW:    return sh->lib ? (int)sh->lib->album_count : 0;
        case UI_SCREEN_ABOUT:
        case UI_SCREEN_NOW_PLAYING:   return 0;
    }
    return 0;
}

ui_index_t ui_browse_index(const ui_shell_t *sh) {
    const ui_nav_frame_t *f = &sh->stack[sh->depth - 1];
    switch (f->screen) {
    case UI_SCREEN_ALBUMS:
    case UI_SCREEN_COVER_FLOW:
        return album_list(sh->lib, f);
    case UI_SCREEN_SONGS:
    case UI_SCREEN_ALBUM_TRACKS:
    case UI_SCREEN_GENRE_TRACKS:
    case UI_SCREEN_PLAYLIST_TRACKS:
        return track_list(sh->lib, f);
    case UI_SCREEN_ARTISTS:
    case UI_SCREEN_ALBUM_ARTISTS:
    case UI_SCREEN_GENRES:
    case UI_SCREEN_PLAYLISTS:
        return (ui_index_t){NULL, 0, (uint16_t)entry_count(sh, f)};
    default:
        return (ui_index_t){0};
    }
}

static int screen_item_count(const ui_shell_t *sh, const ui_nav_frame_t *f) {
    int n = entry_count(sh, f);
    return n + (n && random_label(f->screen));
}

typedef struct {
    uint8_t text_rows, text_pitch, text_h;
    uint8_t album_rows, album_pitch, album_h;
    uint8_t art_size, art_y, title_y, sub_y;
} list_layout_t;

static const list_layout_t *list_layout(const ui_shell_t *sh, ui_screen_t screen) {
    static const list_layout_t regular = {
        7, UI_TEXT_ROW_PITCH, UI_TEXT_ROW_H,
        4, UI_ALBUM_ROW_PITCH, UI_ALBUM_ROW_H,
        UI_ALBUM_ART_SIZE, UI_ALBUM_ART_Y_OFF, UI_ALBUM_TITLE_Y_OFF, UI_ALBUM_SUB_Y_OFF
    };
    static const list_layout_t compact = {8, 25, 24, 5, 40, 39, 32, 3, 1, 21};
    /* Large lyrics and letter panels need the full 25px line box. */
    if (screen == UI_SCREEN_PANEL && (sh->panel.flags & UI_PANEL_LARGE)) return &regular;
    return ui_current_options(sh)->compact ? &compact : &regular;
}

enum { PANEL_LINE_PITCH = 21 };

static int panel_rows(const struct rv_panel *p, const list_layout_t *layout) {
    int rows = layout->text_rows - (p->meter >= 0);
    return p->flags & RV_PANEL_TEXT ? rows * layout->text_pitch / PANEL_LINE_PITCH : rows;
}

int ui_visible_rows(const ui_shell_t *sh, ui_screen_t screen) {
    const list_layout_t *layout = list_layout(sh, screen);
    if (screen == UI_SCREEN_PANEL) return panel_rows(&sh->panel, layout);
    return screen == UI_SCREEN_ALBUMS ? layout->album_rows : layout->text_rows;
}

static void resume_screen(ui_shell_t *sh) {
    ui_nav_frame_t *f = &sh->stack[sh->depth - 1];
    if (f->screen == UI_SCREEN_COVER_FLOW)
        sh->cf_anim_q8 = (int32_t)f->selected * 256;
    /* A shortcut to Music can open another playlist while this one is
     * suspended. The lazy provider keeps just one track list resident. */
    if (f->screen == UI_SCREEN_PLAYLIST_TRACKS && sh->lib && sh->lib->load_playlist &&
        f->context_idx >= 0 && f->context_idx < sh->lib->playlist_count)
        sh->lib->load_playlist((unsigned)f->context_idx);
    if (f->screen == UI_SCREEN_SETTING_GROUP) {
        ui_settings_t *s = &sh->settings;
        s->provider_count = s->provider_index ? s->provider_index(f->context_idx, -1) : 0;
        int count = group_count(s, f->context_idx);
        if (f->selected >= count) f->selected = count - 1;
    }
    /* A theme change can resize the viewport of every suspended list. */
    if ((f->selected || f->scroll) && f->screen != UI_SCREEN_COVER_FLOW &&
        f->screen != UI_SCREEN_APPEARANCE)
        position_list(sh, f, screen_item_count(sh, f));
}

static void push_screen(ui_shell_t *sh, ui_screen_t screen, int context_idx, uint8_t filter_kind) {
    if (screen == UI_SCREEN_PLAYLISTS && sh->lib && sh->lib->discover_playlists)
        sh->lib->discover_playlists();
    if (sh->depth >= UI_NAV_MAX_DEPTH) {
        /* Keep Home reachable even after shortcuts link several deep lists. */
        for (int i = 2; i < UI_NAV_MAX_DEPTH; ++i) {
            sh->stack[i - 1] = sh->stack[i];
        }
        sh->depth = UI_NAV_MAX_DEPTH - 1;
    }
    ui_nav_frame_t *f = &sh->stack[sh->depth++];
    f->screen = screen;
    f->selected = 0;
    f->scroll = 0;
    f->context_idx = context_idx;
    f->filter_kind = filter_kind;
    if (screen == UI_SCREEN_APPEARANCE) {
        sh->themes.candidate = sh->themes.active;
        sh->themes.custom = sh->themes.preview = 0;
        f->selected = ui_theme_index(sh->themes.active);
    }
    resume_screen(sh);
}

void ui_shell_init(ui_shell_t *sh, const ui_library_t *lib) {
    sh->lib = lib;
    sh->status = (ui_status_t){.battery_pct = 82, .hour = 9, .minute = 41};
    sh->panel_fn = NULL;

    sh->settings.shuffle = 0u;
    sh->settings.repeat = 2u;
    sh->settings.eq_preset = 8u;
    sh->settings.backlight_idx = 4u;
    sh->settings.wheel = UI_WHEEL_DEFAULTS;
    sh->gesture = (ui_wheel_state_t){0};
    sh->settings.clicker = 3;
    sh->settings.continuous = 0;
    sh->settings.reduce_motion = 0;
    sh->settings.spoken_quarters = 4;
    ui_shell_load_books(sh, NULL, 0);
    sh->settings.hide_volume_limit = sh->settings.hide_radio = 0;
    sh->settings.provider_count = 0;
    sh->settings.provider_index = NULL;
    sh->settings.system_label = NULL;
    sh->settings.native_value = NULL;
    sh->settings.classic_mode = 0u;
    sh->settings.scrobbling = 0;
    ui_theme_defaults(sh);
    sh->settings.shortcuts = k_default_shortcuts;
    sh->settings.menus = default_menus;

    sh->playback = (ui_playback_t){.track_index = -1};
    sh->progress_bg = NULL;
    sh->queue = (ui_index_t){0};
    sh->current = UINT32_MAX;
    sh->random_state = 0;
    sh->notice = NULL;
    sh->cf_anim_q8 = 0;
    ui_shell_goto(sh, UI_SCREEN_HOME, -1);
}

void ui_show_album(ui_shell_t *sh, unsigned album) {
    if (sh->lib && album < sh->lib->album_count)
        push_screen(sh, UI_SCREEN_ALBUM_TRACKS, album, 0);
}

void ui_show_artist(ui_shell_t *sh, unsigned artist) {
    if (sh->lib && artist < sh->lib->artist_count)
        push_screen(sh, UI_SCREEN_ALBUMS, artist, 1);
}

/* The jump picker follows the visible order, including filtered albums
 * and playlists. Row zero is reserved for Random except in Cover Flow. */
const char *ui_browse_label(const ui_shell_t *sh, int row) {
    const ui_nav_frame_t *f = &sh->stack[sh->depth - 1];
    const ui_library_t *lib = sh->lib;
    if (!lib || row < 0) return NULL;
    if (f->screen == UI_SCREEN_ALBUMS || f->screen == UI_SCREEN_COVER_FLOW) {
        int id = ui_visible_album(sh, row);
        return id < 0 ? NULL : lib->albums[id].title;
    }
    if (!row || row > entry_count(sh, f)) return NULL;
    --row;
    switch (f->screen) {
        case UI_SCREEN_ARTISTS: return lib->artists[row];
        case UI_SCREEN_ALBUM_ARTISTS: return lib->album_artists[row];
        case UI_SCREEN_GENRES: return lib->genres[row].name;
        case UI_SCREEN_PLAYLISTS: return lib->playlists[row].name;
        default: {
            int id = index_at(track_list(lib, f), row);
            return id < 0 ? NULL : lib->tracks[id].title;
        }
    }
}

static void clear_target(ui_shell_t *sh) {
    sh->target = (ui_index_t){0};
    sh->target_albums = 0;
}

void ui_shell_goto(ui_shell_t *sh, ui_screen_t screen, int context_idx) {
    if (sh->panel_fn) ui_panel_event(sh, RV_PANEL_DISPOSE, 0);
    clear_target(sh);
    sh->depth = 0;
    push_screen(sh, screen, context_idx, 0u);
}

int ui_shell_tick(ui_shell_t *sh, uint32_t elapsed_us) {
    if (!sh || sh->depth <= 0 || !elapsed_us) return 0;
    const ui_nav_frame_t *top = &sh->stack[sh->depth - 1];
    if (top->screen != UI_SCREEN_COVER_FLOW) return 0;

    int32_t target = (int32_t)top->selected * 256;
    int32_t diff = target - sh->cf_anim_q8;
    if (!diff) return 0;
    if (sh->settings.reduce_motion) {
        sh->cf_anim_q8 = target;
        return 1;
    }

    /* Ease the last card, not every skipped card. Halve the remaining
     * distance every 2^15 us and interpolate between powers of two in Q8.
     * A late timer jumps directly to this frame, never replaying old ones. */
    int32_t distance = diff < 0 ? -diff : diff;
    if (distance > 256) distance = 256;
    uint32_t halves = elapsed_us >> 15;
    int32_t remaining = 0;
    if (halves < 5) {
        int32_t fraction = (elapsed_us >> 7) & 255;
        remaining = (distance * (512 - fraction)) >> (9 + halves);
        if (remaining <= 8) remaining = 0;
    }
    if (remaining == (diff < 0 ? -diff : diff)) return 0;
    sh->cf_anim_q8 = diff < 0 ? target + remaining : target - remaining;
    return 1;
}
ui_screen_t ui_shell_screen(const ui_shell_t *sh) {
    return sh->stack[sh->depth - 1].screen;
}

int ui_shell_selected(const ui_shell_t *sh) {
    return (int)sh->stack[sh->depth - 1].selected;
}

int ui_shell_scroll(const ui_shell_t *sh) {
    return (int)sh->stack[sh->depth - 1].scroll;
}

int ui_shell_is_classic(const ui_shell_t *sh) {
    return sh->settings.classic_mode != 0u ? 1 : 0;
}

/* Providers may reuse one buffer for every row. Measure on entry and paint
 * each paragraph before requesting the next, without keeping native pointers. */
static int panel_text(const ui_shell_t *sh, ui_fb_t *fb, int top, int visible,
                      uint16_t color, int *index) {
    struct rv_panel row = sh->panel;
    int line = 0, first = 0;
    int capacity = sizeof sh->paragraph_start / sizeof sh->paragraph_start[0];
    if (fb && row.count) {
        /* Legal spans hundreds of lines. Skip whole paragraphs without
         * fetching their resources or walking the font again. */
        int end = row.count < capacity ? row.count : capacity;
        while (first + 1 < end && sh->paragraph_start[first + 1] <= top) ++first;
        line = sh->paragraph_start[first];
    }
    for (int i = first; i < sh->panel.count; ++i) {
        if (index && i < capacity) index[i] = line;
        row.label = row.value = NULL;
        sh->panel_fn(&row, RV_PANEL_ROW, i);
        const char *text = row.label;
        do {
            if (fb && line >= top + visible) return line;
            text = ui_font_flow_line(line < top ? NULL : fb, UI_FONT_16, UI_TEXT_ROW_TEXT_X,
                                     UI_LIST_TOP + (line - top) * PANEL_LINE_PITCH, 272, color, text);
            ++line;
        } while (text);
    }
    return line;
}

void ui_panel_position(ui_shell_t *sh) {
    struct rv_panel *p = &sh->panel;
    ui_nav_frame_t *f = &sh->stack[sh->depth - 1];
    f->selected = p->selected;
    if (p->flags & RV_PANEL_TEXT) {
        sh->text_lines = panel_text(sh, NULL, 0, 0, 0, sh->paragraph_start);
        f->scroll = 0;
    } else {
        position_list(sh, f, p->count);
    }
}

int ui_panel_open(ui_shell_t *sh, rv_panel_fn provider, int root) {
    sh->panel = (struct rv_panel){.meter = -1};
    int result = provider(&sh->panel, RV_PANEL_OPEN, root);
    if (result != RV_PANEL_OK) return result;
    sh->panel_fn = provider;
    push_screen(sh, UI_SCREEN_PANEL, root, 0);
    ui_panel_position(sh);
    return RV_PANEL_OK;
}

int ui_panel_event(ui_shell_t *sh, int event, int arg) {
    if ((sh->panel.flags & RV_PANEL_TEXT) && event != RV_PANEL_BACK && event != RV_PANEL_DISPOSE)
        return RV_PANEL_OK;
    int result = sh->panel_fn(&sh->panel, event, arg);
    if (event == RV_PANEL_DISPOSE || result == RV_PANEL_CLOSE) {
        sh->panel_fn = NULL;
        --sh->depth;
        if (sh->depth && ui_shell_screen(sh) == UI_SCREEN_SETTING_GROUP) resume_screen(sh);
    } else if (result == RV_PANEL_OK) {
        ui_panel_position(sh);
    }
    return result;
}

static int panel_adjust(ui_shell_t *sh, int delta, int wrap) {
    struct rv_panel *p = &sh->panel;
    ui_nav_frame_t *f = &sh->stack[sh->depth - 1];
    if (p->flags & RV_PANEL_ADJUST) {
        ui_panel_event(sh, RV_PANEL_WHEEL, delta);
        return 1;
    }
    int text = p->flags & RV_PANEL_TEXT;
    int scroll = text || (p->flags & RV_PANEL_READONLY);
    int at = scroll ? f->scroll : f->selected;
    int max = (text ? sh->text_lines : p->count) -
              (scroll ? ui_visible_rows(sh, UI_SCREEN_PANEL) : 1);
    if (max <= 0) return 0;
    int next = delta < -at ? 0 : delta > max - at ? max : at + delta;
    if (next == at && wrap && !scroll) next = delta < 0 ? max : 0;
    if (next == at) return 0;
    if (scroll) {
        f->scroll = next;
    } else {
        p->selected = next;
        ui_panel_position(sh);
    }
    return 1;
}

/* One wheel event can span many rows. Compute the viewport only once. */
static int adjust(ui_shell_t *sh, int delta, int wrap) {
    ui_nav_frame_t *top = &sh->stack[sh->depth - 1];
    if (!delta) return 0;
    if (top->screen == UI_SCREEN_PANEL) return panel_adjust(sh, delta, wrap);
    if (top->screen == UI_SCREEN_APPEARANCE) return ui_theme_move(sh, delta, wrap);
    int n = screen_item_count(sh, top);
    if (!n) return 0;
    int at = top->selected;
    int next = delta < -at ? 0 : delta >= n - at ? n - 1 : at + delta;
    if (wrap && at == next && top->screen != UI_SCREEN_COVER_FLOW)
        next = delta < 0 ? n - 1 : 0;
    if (at == next) return 0;
    top->selected = next;
    if (top->screen == UI_SCREEN_COVER_FLOW) return 1;
    position_list(sh, top, n);
    return 1;
}

int ui_shell_adjust(ui_shell_t *sh, int delta) {
    return adjust(sh, delta, 0);
}

int ui_shell_wheel(ui_shell_t *sh, int16_t motion, uint32_t now_us) {
    int delta = ui_wheel_steps(&sh->gesture, &sh->settings.wheel, motion, now_us);
    if (!delta) return 0;
    if (ui_shell_screen(sh) == UI_SCREEN_COVER_FLOW) {
        /* Halve travel after acceleration. Round the first detent up for
         * immediate feedback, then carry odd steps across wheel packets. */
        if (!sh->gesture.repeating) sh->cf_half_step = 1;
        int steps = (delta < 0 ? -delta : delta) + sh->cf_half_step;
        sh->cf_half_step = steps & 1;
        delta = delta < 0 ? -(steps / 2) : steps / 2;
    }
    int moved = adjust(sh, delta, !sh->gesture.repeating && sh->settings.wheel.value[UI_WHEEL_WRAP]);
    /* Don't ease a burst through intermediate covers. The next frame draws
     * only the latest selection. Keep the single-detent glide for fine moves. */
    if (moved && (delta > 1 || delta < -1) && ui_shell_screen(sh) == UI_SCREEN_COVER_FLOW)
        sh->cf_anim_q8 = ui_shell_selected(sh) * 256;
    return moved;
}

void ui_shell_set_queue(ui_shell_t *sh, const uint16_t *rows, unsigned count,
                        unsigned current, int focus_current) {
    sh->queue = (ui_index_t){rows, 0, (uint16_t)count};
    sh->current = current;
    ui_nav_frame_t *f = &sh->stack[sh->depth - 1];
    if (f->screen != UI_SCREEN_QUEUE) return;
    int n = (int)count;
    int visible = ui_visible_rows(sh, f->screen);
    if (focus_current && current < count) {
        f->selected = (int)current;
        f->scroll = f->selected - visible / 2;
    }
    if (f->selected >= n) f->selected = n ? n - 1 : 0;
    if (sh->settings.wheel.value[UI_WHEEL_PAGING])
        f->scroll = page_start(f->selected, n, visible);
    if (f->scroll > n - visible) f->scroll = n - visible;
    if (f->scroll < 0) f->scroll = 0;
}

static void navigate(ui_shell_t *sh, ui_screen_t destination) {
    if (sh->panel_fn) ui_panel_event(sh, RV_PANEL_DISPOSE, 0);
    /* Never return to an edit backed by a borrowed queue or playlist. */
    if (ui_shell_screen(sh) == UI_SCREEN_INSERT) --sh->depth;
    if (sh->depth && ui_shell_screen(sh) == UI_SCREEN_ACTIONS) {
        --sh->depth;
        clear_target(sh);
    }
    for (int i = sh->depth - 1; i >= 0; --i) {
        if (sh->stack[i].screen == destination) {
            sh->depth = i + 1;
            resume_screen(sh);
            return;
        }
    }
    if (destination == UI_SCREEN_HOME) sh->depth = 0;
    push_screen(sh, destination, -1, 0);
}

int ui_shell_shortcut(ui_shell_t *sh, ui_shortcut_t action) {
    if (action == UI_SHORTCUT_CONTEXT) return ui_shell_context(sh);
    if (action == UI_SHORTCUT_OFF || (unsigned)action >= UI_SHORTCUT_COUNT) return 0;
    navigate(sh, shortcuts[action].screen);
    return 1;
}

int ui_shell_context(ui_shell_t *sh) {
    const ui_nav_frame_t *f = &sh->stack[sh->depth - 1];
    const ui_library_t *lib = sh->lib;
    if (f->screen == UI_SCREEN_NOW_PLAYING) {
        navigate(sh, UI_SCREEN_QUEUE);
        return 1;
    }
    int n = entry_count(sh, f);
    if (!lib || !n) return 0;
    int row = random_label(f->screen) ? browse_row(sh, f, n) : f->selected;
    ui_index_t list;
    switch (f->screen) {
    case UI_SCREEN_ARTISTS:
    case UI_SCREEN_ALBUM_ARTISTS: {
        ui_nav_frame_t filter = {.context_idx = row,
            .filter_kind = f->screen == UI_SCREEN_ARTISTS ? 1 : 2};
        list = album_list(lib, &filter);
        break;
    }
    case UI_SCREEN_ALBUMS:
    case UI_SCREEN_COVER_FLOW: {
        int i = index_at(album_list(lib, f), row);
        if (i < 0) return 0;
        const ui_album_t *album = &lib->albums[i];
        list = (ui_index_t){NULL, album->first_track, album->track_count};
        break;
    }
    case UI_SCREEN_GENRES:
        list = lib->genres[row].tracks;
        break;
    case UI_SCREEN_PLAYLISTS:
        if (lib->load_playlist) lib->load_playlist((unsigned)row);
        list = lib->playlists[row].tracks;
        break;
    case UI_SCREEN_QUEUE:
        list = sh->queue;
        break;
    default: {
        int i = index_at(track_list(lib, f), row);
        if (i < 0) return 0;
        list = (ui_index_t){NULL, (uint16_t)i, 1};
        break;
    }
    }
    if (!list.count) return 0;
    sh->target = list;
    sh->target_albums = f->screen == UI_SCREEN_ARTISTS || f->screen == UI_SCREEN_ALBUM_ARTISTS;
    push_screen(sh, UI_SCREEN_ACTIONS, f->screen, 0);
    return 1;
}

void ui_shell_handle_key(ui_shell_t *sh, ui_key_t key) {
    if (key == UI_KEY_NONE) return;
    if (ui_shell_screen(sh) == UI_SCREEN_APPEARANCE && key != UI_KEY_UP && key != UI_KEY_DOWN) {
        if (sh->themes.custom || (key != UI_KEY_SELECT && key != UI_KEY_MENU)) {
            ui_theme_edit(sh, key);
            return;
        }
        if (key == UI_KEY_SELECT) {
            sh->themes.active = sh->themes.candidate;
            key = UI_KEY_MENU;
        }
    }
    if (key == UI_KEY_PLAY) {
        ui_screen_t screen = ui_shell_screen(sh);
        if (screen == UI_SCREEN_ALBUMS || screen == UI_SCREEN_COVER_FLOW) {
            ui_shell_handle_key(sh, UI_KEY_SELECT);
            if (ui_shell_screen(sh) == UI_SCREEN_ALBUM_TRACKS)
                ui_shell_adjust(sh, 1); /* first track, not Random Song */
        }
        return;
    }

    ui_nav_frame_t *top = &sh->stack[sh->depth - 1];

    if (key == UI_KEY_MENU) {
        if (top->screen == UI_SCREEN_PANEL) {
            ui_panel_event(sh, RV_PANEL_BACK, top->selected);
        } else if (sh->depth > 1) {
            if (top->screen == UI_SCREEN_ACTIONS) clear_target(sh);
            sh->depth--;
            resume_screen(sh);
        }
        return;
    }

    if (top->screen == UI_SCREEN_NOW_PLAYING) return;

    if (key == UI_KEY_UP || key == UI_KEY_DOWN) {
        ui_shell_adjust(sh, key == UI_KEY_DOWN ? 1 : -1);
        return;
    }
    int count = entry_count(sh, top);
    if (key == UI_KEY_SELECT) {
        switch (top->screen) {
            case UI_SCREEN_HOME:
            case UI_SCREEN_MUSIC: {
                int music = top->screen == UI_SCREEN_MUSIC;
                int row = menu_row(sh->settings.menus.hidden[music], top->selected);
                if (menus[music][row].destination == UI_SCREEN_PANEL) break; /* HAL provider */
                if (!music && row == HOME_SHUFFLE) {
                    if (!sh->lib || !sh->lib->track_count) break;
                    sh->settings.shuffle = 1u;
                }
                push_screen(sh, menus[music][row].destination, -1, 0);
                break;
            }
            case UI_SCREEN_MENU_EDITOR:
                if (top->selected == menu_rows(top->context_idx))
                    push_screen(sh, UI_SCREEN_MENU_RESET, top->context_idx, 0);
                else
                    change_menu(sh, top->context_idx, top->selected);
                break;
            case UI_SCREEN_MENU_RESET:
                if (top->selected) change_menu(sh, top->context_idx, menu_rows(top->context_idx));
                --sh->depth;
                break;

            case UI_SCREEN_ACTIONS:
                if (top->context_idx == UI_SCREEN_QUEUE || top->selected >= 3) break;
                if (top->selected == 2) {
                    navigate(sh, UI_SCREEN_QUEUE);
                } else {
                    push_screen(sh, UI_SCREEN_INSERT, top->selected, 0);
                }
                break;
            case UI_SCREEN_INSERT:
                break; /* player action */
            case UI_SCREEN_QUEUE:
                if (count) push_screen(sh, UI_SCREEN_NOW_PLAYING, -1, 0);
                break;

            case UI_SCREEN_SETTINGS:
                push_screen(sh, UI_SCREEN_SETTING_GROUP, top->selected, 0);
                break;
            case UI_SCREEN_SETTING_GROUP: {
                ui_settings_t *s = &sh->settings;
                int row = ui_setting_at(sh, top->selected);
                switch (row) {
                case UI_SETTING_SHUFFLE: s->shuffle = (s->shuffle + 1u) % 3u; break;
                case UI_SETTING_REPEAT: s->repeat = (s->repeat + 1u) % 3u; break;
                case UI_SETTING_EQ:
                case UI_SETTING_BACKLIGHT:
                case UI_SETTING_CLICKER:
                case UI_SETTING_PLAY_MODE: {
                    push_screen(sh, UI_SCREEN_CHOICE, row, 0u);
                    ui_shell_adjust(sh, *choice_value(s, row));
                    break;
                }
                case UI_SETTING_MAIN_MENU:
                case UI_SETTING_MUSIC_MENU:
                    push_screen(sh, UI_SCREEN_MENU_EDITOR, row == UI_SETTING_MUSIC_MENU, 0);
                    break;
                case UI_SETTING_CLICK_WHEEL: push_screen(sh, UI_SCREEN_CLICK_WHEEL, -1, 0u); break;
                case UI_SETTING_BUTTON_SHORTCUTS: push_screen(sh, UI_SCREEN_BUTTON_SHORTCUTS, -1, 0u); break;
                case UI_SETTING_UI_MODE: s->classic_mode ^= 1; break;
                case UI_SETTING_SCROBBLING:
                    s->scrobbling = !s->scrobbling;
                    break;
                case UI_SETTING_THEMES: push_screen(sh, UI_SCREEN_APPEARANCE, -1, 0u); break;
                case UI_SETTING_ABOUT: push_screen(sh, UI_SCREEN_ABOUT, -1, 0u); break;
                }
                break;
            }

            case UI_SCREEN_CLICK_WHEEL:
                ui_wheel_cycle(&sh->settings.wheel, top->selected);
                break;

            case UI_SCREEN_BUTTON_SHORTCUTS: {
                uint8_t *action = &sh->settings.shortcuts.action[top->selected];
                if (++*action == shortcut_count(top->selected)) *action = UI_SHORTCUT_OFF;
                break;
            }

            case UI_SCREEN_CHOICE:
                *choice_value(&sh->settings, top->context_idx) = top->selected;
                --sh->depth;
                break;

            case UI_SCREEN_PANEL:
            case UI_SCREEN_EXPLORE: /* Dispatched by the native host. */
                break;

            case UI_SCREEN_APPEARANCE: /* Handled before the generic Play/Menu paths. */
                break;

            case UI_SCREEN_ARTISTS:
            case UI_SCREEN_ALBUM_ARTISTS:
                if (count) push_screen(sh, UI_SCREEN_ALBUMS, browse_row(sh, top, count),
                                       top->screen == UI_SCREEN_ARTISTS ? 1u : 2u);
                break;

            case UI_SCREEN_ALBUMS: {
                if (count) {
                    int row = browse_row(sh, top, count);
                    int album = index_at(album_list(sh->lib, top), row);
                    push_screen(sh, UI_SCREEN_ALBUM_TRACKS, album, 0u);
                }
                break;
            }

            case UI_SCREEN_GENRES:
                if (count) push_screen(sh, UI_SCREEN_GENRE_TRACKS, browse_row(sh, top, count), 0u);
                break;

            case UI_SCREEN_PLAYLISTS:
                if (count) push_screen(sh, UI_SCREEN_PLAYLIST_TRACKS, browse_row(sh, top, count), 0u);
                break;

            case UI_SCREEN_SONGS:
            case UI_SCREEN_GENRE_TRACKS:
            case UI_SCREEN_PLAYLIST_TRACKS:
            case UI_SCREEN_ALBUM_TRACKS:
                if (count) push_screen(sh, UI_SCREEN_NOW_PLAYING, -1, 0u);
                break;

            case UI_SCREEN_COVER_FLOW:
                if (count > 0) {
                    push_screen(sh, UI_SCREEN_ALBUM_TRACKS, ui_visible_album(sh, top->selected), 0u);
                }
                break;

            case UI_SCREEN_ABOUT:
            case UI_SCREEN_NOW_PLAYING:
                break;
        }
    }
}

/* --- Drawing helpers --- */

/* Resolve once per full or partial draw. Never store derived colors in a
 * preference, a shared framebuffer or mutable global renderer state. */
typedef struct {
    uint16_t background, primary, secondary, on_blur;
    uint16_t pill, placeholder, rail, thumb, accent, progress, progress_blur;
    uint8_t contrast, light, fill;
} palette_t;

static palette_t palette(const ui_shell_t *sh) {
    const ui_themes_t *t = &sh->themes;
    int picking = ui_shell_screen(sh) == UI_SCREEN_APPEARANCE;
    const ui_theme_t *p = ui_theme_get(t, picking ? t->candidate : t->active);
    const ui_theme_options_t *o = ui_current_options(sh);
    int player = ui_shell_screen(sh) == UI_SCREEN_NOW_PLAYING ||
                 (picking && t->preview && !ui_theme_preview_menu(sh));
    int light = player ? o->player_light : o->menu_light;
    if (!picking && t->automatic) light = sh->settings.appearance.light;
    if (picking && t->preview && (t->row == UI_THEME_DAY || t->row == UI_THEME_NIGHT))
        light = t->row == UI_THEME_DAY;
    palette_t c;
    c.light = light;
    c.fill = o->fill;
    c.contrast = sh->settings.appearance.high_contrast;
    c.background = c.contrast ? (light ? UI_COL_WHITE : UI_COL_BLACK) : p->background[light];
    c.primary = light ? UI_COL_BLACK : UI_COL_TEXT_PRIMARY;
    c.accent = ui_theme_accent(p, o, light);
#ifdef RENEW_DEVICE_SHELL
    if (!picking && !c.contrast) style_palette(light, &c.background, &c.accent);
#endif
    if (c.background != (light ? UI_COL_WHITE : UI_COL_BLACK) || c.accent != c.primary) {
        /* Mix in RGB565 once per frame. A track remains distinguishable
         * from both the canvas and its active fill, even over blurred art. */
        c.pill = ui_blend565_32(c.background, c.accent, c.contrast ? 9 : 6);
        c.placeholder = ui_blend565_32(c.background, c.accent, 4);
        c.rail = ui_blend565_32(c.background, c.accent, c.contrast ? 8 : 5);
        c.thumb = c.contrast ? c.accent : ui_blend565_32(c.background, c.accent, 21);
        c.progress_blur = ui_blend565_32(c.background, c.accent, 15);
        c.progress = c.contrast ? c.progress_blur : ui_blend565_32(c.background, c.accent, 10);
        c.secondary = c.contrast ? ui_blend565_32(c.accent, c.primary, 14)
                                 : ui_blend565_32(c.background, c.accent, 27);
        c.on_blur = ui_blend565_32(c.accent, c.primary, c.contrast ? 18 : 10);
    } else {
        c.secondary = light ? UI_RGB565(66, 66, 66) : UI_COL_TEXT_SECONDARY;
        c.pill = light ? UI_RGB565(222, 222, 222) : UI_COL_PILL_BG;
        c.placeholder = light ? UI_RGB565(214, 214, 214) : UI_COL_PLACEHOLDER;
        c.rail = light ? UI_RGB565(214, 214, 214) : UI_COL_SCROLL_RAIL;
        c.thumb = light ? UI_RGB565(99, 99, 99) : UI_COL_SCROLL_THUMB;
        c.progress = light ? UI_RGB565(189, 189, 189) : UI_COL_PROG_BG_DARK;
        c.progress_blur = light ? UI_RGB565(148, 148, 148) : UI_COL_PROG_BG_BLUR;
        if (c.contrast) {
            c.secondary = c.primary;
            c.pill = light ? UI_RGB565(206, 206, 206) : UI_RGB565(57, 57, 57);
            c.progress = c.progress_blur;
            c.thumb = c.accent;
        }
        c.on_blur = ui_blend565_32(c.primary, c.secondary, 6);
    }
    return c;
}

typedef struct {
    uint16_t primary, secondary, accent;
} row_ink_t;

static row_ink_t draw_selection(ui_fb_t *fb, int y, int height, int scrollbar, int selected,
                                const palette_t *c) {
    if (selected) {
        int width = scrollbar ? UI_PILL_W : UI_FB_W - 2 * UI_PILL_X;
        ui_fill_rrect(fb, UI_PILL_X, y, width, height, UI_PILL_R, c->fill ? c->accent : c->pill);
        if (c->fill) return (row_ink_t){c->background, c->background, c->background};
    }
    return (row_ink_t){c->primary, c->secondary, c->accent};
}

static void draw_symbol(ui_fb_t *fb, const struct ui_symbol *icon, int x, int y, uint16_t color) {
    const uint8_t *a = icon->alpha;
    for (unsigned j = 0; j < icon->h; ++j)
        for (unsigned i = 0; i < icon->w; ++i, ++a)
            if (*a) ui_blend_pixel(fb, x + (int)i, y + (int)j, color, *a);
}

static void draw_status_bar(const ui_shell_t *sh, ui_fb_t *fb, const palette_t *c) {
    if (sh->status.is_playing)
        draw_symbol(fb, &sf_play, UI_STATUS_PLAY_X, UI_STATUS_PLAY_Y, c->accent);
    else if (sh->playback.track_index >= 0)
        draw_symbol(fb, &sf_pause, UI_STATUS_PAUSE_X, UI_STATUS_PAUSE_Y, c->accent);
    if (sh->status.is_hold)
        draw_symbol(fb, &sf_lock, UI_STATUS_HOLD_X, UI_STATUS_HOLD_Y, c->accent);

    if (!sh->status.hide_time) {
        char clk[8];
        int p = 0;
        unsigned hour = sh->status.hour;
        if (!sh->status.clock_24)
            hour = (hour + 11) % 12 + 1;
        else if (hour < 10)
            clk[p++] = '0';
        p += fmt_u32(clk + p, hour);
        clk[p++] = ':';
        clk[p++] = (char)('0' + (sh->status.minute / 10u));
        clk[p++] = (char)('0' + (sh->status.minute % 10u));
        clk[p] = '\0';
        ui_font_draw_center(fb, UI_FONT_14, UI_STATUS_CLOCK_CX, UI_STATUS_CLOCK_Y, 80, c->primary, clk);
    }

    /* Clip the full symbol over the empty one at the actual charge level.
     * Both masks share the same outline and coordinate system. */
    unsigned split = 3 + (sh->status.battery_pct * 21u + 50) / 100;
    for (unsigned y = 0; y < sf_empty.h; ++y)
        for (unsigned x = 0; x < sf_empty.w; ++x) {
            const uint8_t *mask = x < split ? sf_full.alpha : sf_empty.alpha;
            uint8_t a = mask[y * sf_empty.w + x];
            if (a) ui_blend_pixel(fb, UI_STATUS_BATT_X + x, UI_STATUS_BATT_Y + y, c->accent, a);
        }
}

void ui_draw_art_progress(const ui_shell_t *sh, ui_fb_t *fb, unsigned done, unsigned total) {
    palette_t c = palette(sh);
    ui_fb_clear(fb, c.background);
    draw_status_bar(sh, fb, &c);
    draw_symbol(fb, &sf_albums, (UI_FB_W - sf_albums.w) / 2, 54, c.accent);
    ui_font_draw_center(fb, UI_FONT_20, 160, 86, 300, c.primary, ui_tr("Preparing artwork"));

    char count[16];
    int n = fmt_u32(count, done);
    count[n++] = ' ';
    count[n++] = '/';
    count[n++] = ' ';
    fmt_u32(count + n, total);
    ui_font_draw_center(fb, UI_FONT_14, 160, 115, 288, c.secondary, count);
    ui_fill_rrect(fb, 42, 146, 236, 6, 3, c.progress);
    unsigned width = total ? 236u * done / total : 0;
    if (width)
        ui_fill_rrect(fb, 42, 146, width, 6, width < 6 ? width / 2 : 3, c.accent);
    ui_font_draw_center(fb, UI_FONT_14, 160, 193, 300, c.secondary, ui_tr("Press Menu to skip"));
}

static void draw_scrollbar(ui_fb_t *fb, int total_items, int visible_items, int scroll_idx,
                           const palette_t *c) {
    if (total_items <= visible_items) return;
    ui_fill_rrect(fb, UI_SCROLL_X, UI_SCROLL_Y, UI_SCROLL_W, UI_SCROLL_H,
                  UI_SCROLL_R, c->rail);
    int thumb_h = (UI_SCROLL_H * visible_items) / total_items;
    if (thumb_h < 22) thumb_h = 22;
    int max_scroll = total_items - visible_items;
    int clamped = scroll_idx < 0 ? 0 : (scroll_idx > max_scroll ? max_scroll : scroll_idx);
    int thumb_y = UI_SCROLL_Y + ((UI_SCROLL_H - thumb_h) * clamped) / max_scroll;

    ui_fill_rrect(fb, UI_SCROLL_X, thumb_y, UI_SCROLL_W, thumb_h,
                  UI_SCROLL_R, c->thumb);
}

static void draw_placeholder_cover(ui_fb_t *fb, int x, int y, int size, int r, const palette_t *c) {
    ui_fill_rrect(fb, x, y, size, size, r, c->placeholder);

    const struct ui_symbol *note = size >= 100 ? &sf_note : &sf_thumb;
    draw_symbol(fb, note, x + (size - (int)note->w) / 2, y + (size - (int)note->h) / 2,
                c->secondary);
}

static void draw_lossless_badge(ui_fb_t *fb, int x, int y, uint16_t col) {
    draw_symbol(fb, &sf_wave, x, y + 1, col);
    ui_font_draw_ellipsis(fb, UI_FONT_12, x + 18, y, UI_FB_W - x - 24, col, ui_tr("Lossless"));
}

static const char *settings_value_text(const ui_shell_t *sh, int row) {
    switch (row) {
        case UI_SETTING_SHUFFLE: return k_shuffle_vals[sh->settings.shuffle % 3u];
        case UI_SETTING_REPEAT: return k_repeat_vals[sh->settings.repeat % 3u];
        case UI_SETTING_EQ: return k_eq_vals[sh->settings.eq_preset % UI_EQ_COUNT];
        case UI_SETTING_BACKLIGHT: return k_backlight_vals[sh->settings.backlight_idx % UI_BACKLIGHT_COUNT];
        case UI_SETTING_CLICKER: return k_clicker_vals[sh->settings.clicker];
        case UI_SETTING_PLAY_MODE: return k_play_vals[sh->settings.continuous];
        case UI_SETTING_UI_MODE: return k_uimode_vals[sh->settings.classic_mode & 1u];
        case UI_SETTING_SCROBBLING: return k_onoff_vals[sh->settings.scrobbling];
        case UI_SETTING_THEMES: return ui_theme_get(&sh->themes, sh->themes.active)->name;
        case UI_SETTING_LANGUAGE: return ui_locale_name();
        default: return sh->settings.native_value ? sh->settings.native_value(row) : NULL;
    }
}

static void render_about(const ui_shell_t *sh, ui_fb_t *fb, const palette_t *c) {
    const ui_library_t *lib = sh->lib;
    static const char *const labels[] = {"Songs", "Artists", "Album Artists", "Albums", "Genres"};
    ui_fb_clear(fb, c->background);
    draw_status_bar(sh, fb, c);
    ui_font_draw(fb, UI_FONT_20, UI_TEXT_ROW_TEXT_X, UI_LIST_TOP, c->primary, "RenewOS");
    if (!lib) return;
    const uint16_t counts[] = {lib->track_count, lib->artist_count, lib->album_artist_count,
                               lib->album_count, lib->genre_count};
    for (unsigned i = 0; i < sizeof(counts) / sizeof(counts[0]); i++) {
        int y = UI_LIST_TOP + 43 + (int)i * UI_TEXT_ROW_PITCH;
        char n[6];
        fmt_u32(n, counts[i]);
        int w = ui_font_draw_right(fb, UI_FONT_16, UI_FB_W - UI_TEXT_ROW_TEXT_X, y, 90, c->primary, n);
        ui_font_draw_ellipsis(fb, UI_FONT_16, UI_TEXT_ROW_TEXT_X, y,
                              UI_FB_W - 2 * UI_TEXT_ROW_TEXT_X - w - 10, c->secondary, ui_tr(labels[i]));
    }
}

static void draw_empty(ui_fb_t *fb, const palette_t *c, const char *title) {
    ui_font_draw_center(fb, UI_FONT_20, UI_FB_W / 2, 110, 286, c->primary, ui_tr(title));
}

static int draw_menu_icon(ui_fb_t *fb, const struct ui_symbol *icon, int center_y, uint16_t color) {
    draw_symbol(fb, icon, UI_TEXT_ROW_TEXT_X, center_y - (int)icon->h / 2, color);
    return UI_TRACK_TITLE_X;
}

static void draw_random_row(ui_fb_t *fb, const char *title, int center_y, row_ink_t ink) {
    draw_symbol(fb, &sf_shuffle, UI_TEXT_ROW_TEXT_X - 2, center_y - (int)sf_shuffle.h / 2,
                ink.accent);
    ui_font_draw_ellipsis(fb, UI_FONT_16, UI_TRACK_TITLE_X,
                          center_y - ui_font_line_height(UI_FONT_16) / 2 - 1,
                          UI_TEXT_ROW_VAL_RX - UI_TRACK_TITLE_X, ink.primary, ui_tr(title));
}

static const struct ui_symbol *panel_icon(const char *name) {
    static const struct { const char *label; const struct ui_symbol *icon; } icons[] = {
        {"About", &sf_info}, {"Volume", &sf_volume_limit}, {"Volume Limit", &sf_volume_limit},
        {"Volume Curve", &sf_sound_check},
        {"Sound Check", &sf_sound_check}, {"Radio Regions", &sf_radio},
        {"Sort By", &sf_sort}, {"Legal", &sf_legal}, {"Reset Settings", &sf_reset},
        {"RenewOS Info", &sf_info}, {"USB Mode", &sf_usb}, {"USB Debug", &sf_usb},
        {"Sorting", &sf_sort}, {"Playback Log", &sf_scrobble}
    };
    for (unsigned n = 0; n < sizeof icons / sizeof icons[0]; ++n)
        if (!__builtin_strcmp(name, icons[n].label)) return icons[n].icon;
    return &sf_extensions;
}

static void render_panel(const ui_shell_t *sh, ui_fb_t *fb, const ui_nav_frame_t *f,
                         const palette_t *c) {
    struct rv_panel row = sh->panel;
    const list_layout_t *layout = list_layout(sh, f->screen);
    int visible = panel_rows(&row, layout);
    ui_fb_clear(fb, c->background);
    draw_status_bar(sh, fb, c);
    if (row.flags & RV_PANEL_TEXT) {
        panel_text(sh, fb, f->scroll, visible, c->primary, NULL);
        draw_scrollbar(fb, sh->text_lines, visible, f->scroll, c);
    } else {
        draw_scrollbar(fb, row.count, visible, f->scroll, c);
        for (int i = 0; i < visible && i + f->scroll < sh->panel.count; ++i) {
            int at = f->scroll + i;
            row.label = row.value = NULL;
            sh->panel_fn(&row, RV_PANEL_ROW, at);
            if (!row.label) continue;
            int y = UI_LIST_TOP + i * layout->text_pitch;
            int center = y + layout->text_h / 2;
            int selected = at == f->selected && !(row.flags & RV_PANEL_READONLY);
            row_ink_t ink = draw_selection(fb, y, layout->text_h, row.count > visible, selected, c);
            int x = row.flags & RV_PANEL_DEVICE ?
                    draw_menu_icon(fb, panel_icon(row.label), center, ink.accent) : UI_TEXT_ROW_TEXT_X;
            if (row.flags & RV_PANEL_DEVICE) row.label = ui_tr(row.label);
            ui_font_id_t face = row.flags & UI_PANEL_SMALL ? UI_FONT_14 :
                                row.flags & UI_PANEL_LARGE ? UI_FONT_20 : UI_FONT_16;
            int ty = y + (layout->text_h - ui_font_line_height(face)) / 2 - 1;
            int width = UI_TEXT_ROW_VAL_RX - x;
            if (row.value && !__builtin_strcmp(row.value, "\xe2\x9c\x93")) {
                draw_symbol(fb, &sf_check, UI_TEXT_ROW_VAL_RX - sf_check.w,
                            center - (int)sf_check.h / 2, ink.accent);
                width -= sf_check.w + 10;
            } else if (row.value && *row.value) {
                int label = ui_font_measure(face, row.label);
                int budget = width - (label < 104 ? label : 104) - 10;
                width -= 10 + ui_font_draw_right(fb, UI_FONT_16, UI_TEXT_ROW_VAL_RX, ty,
                                                 budget, ink.secondary, row.value);
            }
            ui_font_draw_ellipsis(fb, face, x, ty, width, ink.primary, row.label);
        }
    }
    if (sh->panel.meter >= 0) {
        int y = UI_LIST_TOP + (layout->text_rows - 1) * layout->text_pitch + 10;
        int width = UI_TEXT_ROW_VAL_RX - UI_TEXT_ROW_TEXT_X;
        ui_fill_rrect(fb, UI_TEXT_ROW_TEXT_X, y, width, 7, 3, c->progress);
        int fill = width * sh->panel.meter / 100;
        if (fill) ui_fill_rrect(fb, UI_TEXT_ROW_TEXT_X, y, fill, 7, 3, c->accent);
    }
}

/* The browser stores decade names like "1980s" in its stable playlist
 * index. Format only the displayed name, using the current language. */
static const char *playlist_label(const ui_playlist_t *playlist) {
    const char *name = playlist->name;
    if (playlist->path) return name;
    if (*name < '0' || *name > '9') return ui_tr(name);
    unsigned year = 0;
    for (int i = 0; i < 4; ++i) {
        if (name[i] < '0' || name[i] > '9') return name;
        year = year * 10 + (name[i] - '0');
    }
    if (name[4] != 's' || name[5]) return name;
    static char label[64];
#if __STDC_HOSTED__
    snprintf(label, sizeof label, ui_tr("%us"), year);
#else
    rv_format(label, sizeof label, ui_tr("%us"), year);
#endif
    return label;
}

static void draw_text_row(const ui_shell_t *sh, const ui_nav_frame_t *f, ui_fb_t *fb,
                          ui_index_t tracks, int idx, int row_y, int height, int scrollbar,
                          const palette_t *c) {
    row_ink_t ink = draw_selection(fb, row_y, height, scrollbar, idx == f->selected, c);
    int center = row_y + height / 2;

    const char *action = random_label(f->screen);
    if (action) {
        if (!idx) {
            draw_random_row(fb, action, center, ink);
            return;
        }
        --idx;
    }
    int ty = center - ui_font_line_height(UI_FONT_16) / 2 - 1;
    int width = UI_TEXT_ROW_VAL_RX - UI_TEXT_ROW_TEXT_X;
    if (f->screen == UI_SCREEN_MENU_EDITOR || f->screen == UI_SCREEN_MENU_RESET) {
        int music = f->context_idx;
        const char *reset = music ? "Reset Music Menu" : "Reset Main Menu";
        if (f->screen == UI_SCREEN_MENU_RESET || idx == menu_rows(music)) {
            ui_font_draw_ellipsis(fb, UI_FONT_16, UI_TEXT_ROW_TEXT_X, ty, width, ink.primary,
                                  ui_tr(idx ? reset : "Cancel"));
        } else {
            const menu_item_t *item = &menus[music][idx];
            unsigned hidden = sh->settings.menus.hidden[music];
            const char *value = menu_locked(music, hidden, idx) ? "Always On" :
                                k_onoff_vals[!(hidden & (1u << idx))];
            int x = draw_menu_icon(fb, item->icon, center, ink.accent);
            int w = ui_font_draw_right(fb, UI_FONT_16, UI_TEXT_ROW_VAL_RX, ty, 112,
                                       ink.secondary, ui_tr(value));
            ui_font_draw_ellipsis(fb, UI_FONT_16, x, ty, UI_TEXT_ROW_VAL_RX - x - w - 10,
                                  ink.primary, ui_tr(item->label));
        }
    } else if (f->screen == UI_SCREEN_CHOICE) {
        ui_font_draw_ellipsis(fb, UI_FONT_16, UI_TEXT_ROW_TEXT_X, ty, width,
                              ink.primary, ui_tr(choices[f->context_idx].labels[idx]));
    } else if (f->screen == UI_SCREEN_SETTINGS) {
        int x = draw_menu_icon(fb, groups[idx].icon, center, ink.accent);
        ui_font_draw_ellipsis(fb, UI_FONT_16, x, ty, UI_TEXT_ROW_VAL_RX - x,
                              ink.primary, ui_tr(groups[idx].label));
    } else if (f->screen == UI_SCREEN_SETTING_GROUP ||
               f->screen == UI_SCREEN_CLICK_WHEEL || f->screen == UI_SCREEN_BUTTON_SHORTCUTS) {
        const char *label, *val;
        int x = UI_TEXT_ROW_TEXT_X;
        if (f->screen == UI_SCREEN_CLICK_WHEEL) {
            label = ui_wheel_label(idx);
            val = ui_wheel_value(&sh->settings.wheel, idx);
        } else if (f->screen == UI_SCREEN_BUTTON_SHORTCUTS) {
            label = k_button_labels[idx];
            val = shortcuts[sh->settings.shortcuts.action[idx]].label;
        } else {
            idx = ui_setting_at(sh, idx);
            if (idx < 0) return;
            if (idx >= UI_SETTING_COUNT) {
                label = sh->settings.system_label(idx - UI_SETTING_COUNT);
                if (!label) return;
                const struct ui_symbol *icon = panel_icon(label);
                x = draw_menu_icon(fb, icon, center, ink.accent);
                if (icon != &sf_extensions) label = ui_tr(label);
                ui_font_draw_ellipsis(fb, UI_FONT_16, x, ty, UI_TEXT_ROW_VAL_RX - x, ink.primary, label);
                return;
            }
            label = settings[idx].label;
            val = settings_value_text(sh, idx);
            x = draw_menu_icon(fb, settings[idx].icon, center, ink.accent);
        }
        label = ui_tr(label);
        int available = UI_TEXT_ROW_VAL_RX - x;
        if (val && *val) {
            int label_w = ui_font_measure(UI_FONT_16, label);
            available -= 10;
            int budget = available - (label_w < 104 ? label_w : 104);
            if (f->screen != UI_SCREEN_SETTING_GROUP || idx != UI_SETTING_THEMES ||
                sh->themes.active < UI_THEME_LANDSCAPE)
                val = ui_tr(val);
            int val_w = ui_font_draw_right(fb, UI_FONT_16, UI_TEXT_ROW_VAL_RX, ty, budget,
                                           ink.secondary, val);
            available -= val_w;
        }
        ui_font_draw_ellipsis(fb, UI_FONT_16, x, ty, available, ink.primary, label);
    } else if (tracks.count) {
        const ui_track_t *tr = &sh->lib->tracks[index_at(tracks, idx)];
        if (f->screen == UI_SCREEN_ALBUM_TRACKS) {
            char numbuf[8];
            fmt_track_num(numbuf, tr->track_num);
            int num_w = ui_font_draw(fb, UI_FONT_16, UI_TRACK_NUM_X, ty,
                                     ink.secondary, numbuf);
            int title_x = UI_TRACK_NUM_X + num_w + 6;
            if (title_x < UI_TRACK_TITLE_X) title_x = UI_TRACK_TITLE_X;
            ui_font_draw_ellipsis(fb, UI_FONT_16, title_x, ty, UI_TEXT_ROW_VAL_RX - title_x,
                                  ink.primary, tr->title);
        } else {
            /* Match the 16px title baseline. A short artist leaves more
             * room for the song; a long one cannot crowd out its title. */
            int artist_w = ui_font_draw_name(fb, UI_FONT_14, UI_TEXT_ROW_VAL_RX, ty + 2,
                                             96, ink.secondary, tr->artist);
            ui_font_draw_ellipsis(fb, UI_FONT_16, UI_TEXT_ROW_TEXT_X, ty,
                                  artist_w ? width - artist_w - 10 : width,
                                  ink.primary, tr->title);
        }
    } else {
        const char *label = "";
        int x = UI_TEXT_ROW_TEXT_X;
        if (f->screen == UI_SCREEN_HOME || f->screen == UI_SCREEN_MUSIC) {
            int music = f->screen == UI_SCREEN_MUSIC;
            int row = menu_row(sh->settings.menus.hidden[music], idx);
            label = ui_tr(menus[music][row].label);
            x = draw_menu_icon(fb, menus[music][row].icon, center, ink.accent);
        } else if (f->screen == UI_SCREEN_EXPLORE) {
            label = ui_tr(explore[idx].label);
            x = draw_menu_icon(fb, explore[idx].icon, center, ink.accent);
        } else if (f->screen == UI_SCREEN_ARTISTS) label = sh->lib->artists[idx];
        else if (f->screen == UI_SCREEN_ALBUM_ARTISTS) label = sh->lib->album_artists[idx];
        else if (f->screen == UI_SCREEN_GENRES) label = sh->lib->genres[idx].name;
        else if (f->screen == UI_SCREEN_PLAYLISTS) {
            label = playlist_label(&sh->lib->playlists[idx]);
        }

        ui_font_draw_ellipsis(fb, UI_FONT_16, x, ty, UI_TEXT_ROW_VAL_RX - x, ink.primary, label);
    }
}

static void render_text_list(const ui_shell_t *sh, const ui_nav_frame_t *f, ui_fb_t *fb,
                             const palette_t *c) {
    ui_fb_clear(fb, c->background);
    draw_status_bar(sh, fb, c);

    int count = screen_item_count(sh, f);
    if (!count) {
        if (f->screen == UI_SCREEN_PLAYLISTS)
            draw_empty(fb, c, "No Playlists");
        else if (f->screen == UI_SCREEN_PLAYLIST_TRACKS)
            draw_empty(fb, c, "No Songs");
        else
            draw_empty(fb, c, "No Music");
        return;
    }
    ui_index_t tracks = track_list(sh->lib, f);
    const list_layout_t *layout = list_layout(sh, f->screen);
    int vis = layout->text_rows;
    draw_scrollbar(fb, count, vis, f->scroll, c);

    for (int i = 0; i < vis; ++i) {
        int idx = f->scroll + i;
        if (idx >= count) break;
        int row_y = UI_LIST_TOP + i * layout->text_pitch;
        draw_text_row(sh, f, fb, tracks, idx, row_y, layout->text_h, count > vis, c);
    }
}

static int row_top(const ui_nav_frame_t *f, const list_layout_t *layout, int row) {
    if (f->screen != UI_SCREEN_ALBUMS)
        return UI_LIST_TOP + (row - f->scroll) * layout->text_pitch;
    int y = UI_LIST_TOP + (row - f->scroll) * layout->album_pitch;
    if (!f->scroll && row) y -= layout->album_pitch - layout->text_pitch;
    return y;
}

static void draw_album_row(const ui_shell_t *sh, const ui_nav_frame_t *f, ui_fb_t *fb,
                           ui_index_t albums, int nth, int row_y, const list_layout_t *layout,
                           const palette_t *c) {
    int scrollbar = albums.count + 1 > layout->album_rows;
    if (!nth) {
        draw_text_row(sh, f, fb, (ui_index_t){0}, nth, row_y, layout->text_h, scrollbar, c);
        return;
    }
    row_ink_t ink = draw_selection(fb, row_y, layout->album_h, scrollbar, nth == f->selected, c);
    const ui_album_t *alb = &sh->lib->albums[index_at(albums, nth - 1)];
    int art_y = row_y + layout->art_y;
    int size = layout->art_size;
    if (alb->art_pixels) {
        ui_blit_rrect_rgb565(fb, UI_ALBUM_ART_X, art_y, size, size, UI_ALBUM_ART_R,
                             alb->art_pixels, alb->art_w, alb->art_h);
    } else {
        draw_placeholder_cover(fb, UI_ALBUM_ART_X, art_y, size, UI_ALBUM_ART_R, c);
    }

    int x = UI_ALBUM_TEXT_X - (UI_ALBUM_ART_SIZE - size);
    int text_max_w = UI_TEXT_ROW_VAL_RX - x;
    ui_font_draw_ellipsis(fb, UI_FONT_16, x, row_y + layout->title_y,
                          text_max_w, ink.primary, alb->title);
    ui_font_draw_ellipsis(fb, UI_FONT_14, x, row_y + layout->sub_y,
                          text_max_w, ink.secondary, alb->album_artist);
}

static void render_albums_list(const ui_shell_t *sh, const ui_nav_frame_t *f, ui_fb_t *fb,
                               const palette_t *c) {
    ui_fb_clear(fb, c->background);
    draw_status_bar(sh, fb, c);

    ui_index_t albums = album_list(sh->lib, f);
    if (!albums.count) {
        draw_empty(fb, c, "No Albums");
        return;
    }
    int count = albums.count + 1;
    const list_layout_t *layout = list_layout(sh, f->screen);
    int vis = layout->album_rows;
    draw_scrollbar(fb, count, vis, f->scroll, c);

    for (int i = 0; i < vis; ++i) {
        int nth = f->scroll + i;
        if (nth >= count) break;
        int row_y = row_top(f, layout, nth);
        draw_album_row(sh, f, fb, albums, nth, row_y, layout, c);
    }
}

static void draw_notice(const ui_shell_t *sh, ui_fb_t *fb, const palette_t *c) {
    if (!sh->notice) return;
    ui_fill_rrect(fb, 8, 196, 304, 36, 10, c->placeholder);
    ui_font_draw_center(fb, UI_FONT_14, UI_FB_W / 2, 205, 284, c->primary, ui_tr(sh->notice));
}

static const ui_track_t *playing_track(const ui_shell_t *sh) {
    int i = sh->playback.track_index;
    return sh->lib && i >= 0 && (i < sh->lib->track_count || i < sh->lib->total_tracks)
           ? &sh->lib->tracks[i] : NULL;
}

static const ui_album_t *playing_album(const ui_shell_t *sh, const ui_track_t *tr) {
    if (!tr || (tr->album_index >= sh->lib->album_count && tr->album_index >= sh->lib->total_albums))
        return NULL;
    return &sh->lib->albums[tr->album_index];
}

/* Reserve at most two lines each for the book and chapter, even with a narrow
 * cover-side column. A NULL framebuffer measures just the first line break. */
static int book_title(ui_fb_t *fb, ui_font_id_t face, int x, int y, int w,
                      uint16_t color, const char *title) {
    if (!title || !*title) return 0;
    int step = ui_font_line_height(face) - 1;
    const char *second = ui_font_flow_line(fb, face, x, y, w, color, title);
    if (!second) return step;
    if (fb) ui_font_draw_ellipsis(fb, face, x, y + step, w, color, second);
    return 2 * step;
}

static void draw_chapter_label(ui_fb_t *fb, const palette_t *c, int x, int y, int w,
                               const ui_book_status_t *book) {
    /* Keep the numbers visible even when the translated label is wide. */
    char position[22];
    int p = fmt_u32(position, book->number);
    position[p++] = '/';
    fmt_u32(position + p, book->count);
    int room = w - ui_font_measure(UI_FONT_14, position) - 5;
    int label = ui_font_draw_ellipsis(fb, UI_FONT_14, x, y, room, c->accent, ui_tr("Chapter"));
    ui_font_draw(fb, UI_FONT_14, x + label + 5, y, c->accent, position);
}

typedef struct {
    const ui_track_t *track;
    const ui_album_t *album;
    const uint16_t *art;
    const ui_theme_options_t *options;
    int sample, backdrop;
} player_media_t;

/* The adapter binds the first music track's art for an idle preview. Without
 * a cover, use Studio's sample and its Solar Flare thumbnail instead. */
static void player_media(const ui_shell_t *sh, player_media_t *m) {
    static const ui_track_t sample = {
        .title = "Slow Motion", .artist = "Velvet Coast", .duration_sec = 268
    };
    m->options = ui_current_options(sh);
    m->track = playing_track(sh);
    m->sample = ui_shell_screen(sh) == UI_SCREEN_APPEARANCE && sh->themes.preview &&
                sh->playback.track_index < 0;
    if (m->sample && sh->lib && sh->lib->track_count) m->track = sh->lib->tracks;
    m->album = playing_album(sh, m->track);
    m->art = m->album ? m->album->art_pixels : NULL;
    if (m->sample && !m->art) {
        m->track = &sample;
        m->album = NULL;
        if (sh->themes.thumbs)
            m->art = sh->themes.thumbs + 14 * UI_THEME_THUMB;
    }
    m->backdrop = sh->themes.scenery || (m->art && m->options->blur);
}

/* One RGB565 pass, directly from the landscape or in place over blurred art.
 * Leave the middle of a poster open, but bring the veil up behind the actual
 * first line: long titles and chapter information reach higher than usual. */
static void player_veil(ui_fb_t *fb, const uint16_t *src, const palette_t *c, int poster_top) {
    int stride = src == fb->pixels ? fb->w : UI_FB_W;
    int fade = poster_top ? poster_top : 110;
    int step = (6 << 16) / (UI_PROGRESS_TOP - fade);
    for (int y = 0; y < fb->h; ++y) {
        int alpha = 20;
        if (y >= UI_PROGRESS_TOP) {
            alpha = 26 + 4 * (y - UI_PROGRESS_TOP) / (UI_FB_H - UI_PROGRESS_TOP - 1);
        } else if (y >= fade) {
            alpha += (y - fade) * step >> 16;
        } else if (poster_top && y > 20) {
            int clear = y - 20;
            if (clear > fade - y) clear = fade - y;
            alpha -= clear >= 40 ? 19 : 19 * clear / 40;
        }
        if (c->contrast && alpha < 28) alpha = 28;
        uint16_t *row = fb->pixels + y * fb->w;
        for (int x = 0; x < fb->w; ++x)
            row[x] = ui_blend565_32(src[x], c->background, alpha);
        src += stride;
    }
}

static void draw_progress(const ui_shell_t *sh, ui_fb_t *fb, const palette_t *c,
                          const player_media_t *m);

static void render_now_playing(const ui_shell_t *sh, ui_fb_t *fb, const palette_t *c) {
    player_media_t m;
    player_media(sh, &m);
    const ui_track_t *tr = m.track;
    const ui_book_status_t *book = &sh->playback.book;
    int reading = !m.sample && book->active;
    int chapters = reading && sh->settings.books.chapter_info && book->number;
    int poster = tr && m.options->poster;
    int cover = m.art || !(reading && sh->settings.books.hide_placeholder);
    int size = poster ? UI_ALBUM_ART_SIZE : UI_NP_ART_SIZE;
    int radius = poster ? 5 : UI_NP_ART_R;
    int x = poster ? UI_NP_ART_X + size + 10 : UI_NP_TEXT_X;
    if (!cover) x = UI_NP_ART_X;
    int w = UI_NP_TEXT_X + UI_NP_TEXT_W - x;
    ui_font_id_t heading = poster ? UI_FONT_16 : UI_FONT_20;
    ui_font_id_t credit = poster ? UI_FONT_14 : UI_FONT_16;
    int gap = poster || chapters ? 3 : 6;
    int title_h = 0, artist_h = 0, h = 0;
    const char *title = tr ? tr->title : NULL;
    if (tr && chapters) {
        /* In a multi-file book the track itself can be the chapter. */
        if (m.album && m.album->track_count > 1) title = m.album->title;
        title_h = book_title(NULL, heading, x, 0, w, 0, title);
        artist_h = ui_font_line_height(credit);
        h = 10 + ui_font_line_height(UI_FONT_14) + 2 + book_title(NULL, credit, x, 0, w, 0, book->title);
    } else if (tr) {
        title_h = ui_font_wrap_lines(heading, w, title) * (ui_font_line_height(heading) - 1);
        artist_h = ui_font_wrap_lines(credit, w, tr->artist) * (ui_font_line_height(credit) - 1);
    }
    h += title_h + gap + artist_h;
    if (tr && tr->lossless && (poster || chapters)) h += 5 + ui_font_line_height(UI_FONT_12);
    /* A missing artist can make the credits shorter than the poster cover.
     * Anchor the taller of the two above the independently refreshed strip. */
    int block = poster && cover && h < size ? size : h;
    int y = poster ? UI_PROGRESS_TOP - 6 - block :
            chapters ? (UI_STATUS_H + UI_PROGRESS_TOP - h) / 2 : 100 - h / 2;

    int art_w = m.album ? m.album->art_w : UI_THEME_THUMB_W;
    int art_h = m.album ? m.album->art_h : UI_THEME_THUMB_H;
    if (sh->themes.scenery) {
        player_veil(fb, sh->themes.scenery, c, poster ? y : 0);
    } else if (m.backdrop) {
        unsigned weight = c->contrast ? UI_NP_ART_WEIGHT_HC : UI_NP_ART_WEIGHT;
        ui_draw_blurred_backdrop(fb, m.art, art_w, art_h, c->background, poster ? 32 : weight, !poster);
        if (poster) player_veil(fb, fb->pixels, c, y);
    } else {
        ui_fb_clear(fb, c->background);
    }
    draw_status_bar(sh, fb, c);

    if (!tr) {
        draw_empty(fb, c, "Not Playing");
    } else {
        int art_y = poster ? y + (block - size) / 2 : UI_NP_ART_Y;
        y += (block - h) / 2;
        if (m.art)
            ui_blit_rrect_rgb565(fb, UI_NP_ART_X, art_y, size, size, radius, m.art, art_w, art_h);
        else if (cover)
            draw_placeholder_cover(fb, UI_NP_ART_X, art_y, size, radius, c);

        uint16_t sub = m.backdrop ? c->on_blur : c->secondary;
        if (chapters) {
            book_title(fb, heading, x, y, w, c->primary, title);
            y += title_h + gap;
            ui_font_draw_ellipsis(fb, credit, x, y, w, sub, tr->artist);
            y += artist_h + 10;
            draw_chapter_label(fb, c, x, y, w, book);
            y += ui_font_line_height(UI_FONT_14) + 2;
            y += book_title(fb, credit, x, y, w, c->primary, book->title);
        } else {
            ui_font_draw_wrapped(fb, heading, x, y, w, -1, c->primary, title);
            y += title_h + gap;
            ui_font_draw_wrapped(fb, credit, x, y, w, -1, sub, tr->artist);
            y += artist_h;
        }
        if (tr->lossless) {
            y += 5;
            if (!poster && !chapters && y < UI_NP_LOSSLESS_Y) y = UI_NP_LOSSLESS_Y;
            draw_lossless_badge(fb, x, y, sub);
        }
    }

    if (sh->progress_bg && fb->w == UI_FB_W && fb->h == UI_FB_H) {
        const uint16_t *src = fb->pixels + UI_PROGRESS_TOP * UI_FB_W;
        __builtin_memcpy(sh->progress_bg, src,
                         (UI_FB_H - UI_PROGRESS_TOP) * UI_FB_W * sizeof(*src));
    }
    draw_progress(sh, fb, c, &m);
}

void ui_draw_progress(const ui_shell_t *sh, ui_fb_t *fb) {
    palette_t colors = palette(sh);
    player_media_t m;
    player_media(sh, &m);
    draw_progress(sh, fb, &colors, &m);
}

void ui_shell_load_books(ui_shell_t *sh, const uint8_t *blob, unsigned bytes) {
    ui_book_prefs_t prefs = {.version = 1, .completion = 1, .chapter_progress = 1,
                             .chapter_info = 1, .hide_placeholder = 1, .hold_chapters = 1};
    if (bytes == sizeof prefs && blob[0] == prefs.version) {
        unsigned i = 1;
        while (i < bytes && blob[i] <= 1) ++i;
        if (i == bytes) __builtin_memcpy(&prefs, blob, bytes);
    }
    sh->settings.books = prefs;
}

int ui_book_panel(struct rv_panel *p, int event, int arg, ui_book_prefs_t *prefs) {
    static const char *const rows[][3] = {
        {"Browse By", "Author", "All Books"},
        {"Show Completion", "Off", "On"},
        {"Progress Bar", "Book", "Chapter"},
        {"Chapter Info", "Off", "On"},
        {"Missing Cover", "Placeholder", "Hide"},
        {"Hold Center", "Queue", "Chapters"}
    };
    uint8_t *values[] = {&prefs->flat, &prefs->completion, &prefs->chapter_progress,
                         &prefs->chapter_info, &prefs->hide_placeholder, &prefs->hold_chapters};
    enum { count = sizeof rows / sizeof *rows };
    _Static_assert(count == sizeof values / sizeof *values, "audiobook settings");
    if (event == RV_PANEL_OPEN) {
        *p = (struct rv_panel){.count = count, .meter = -1};
    } else if (event == RV_PANEL_BACK) {
        return RV_PANEL_CLOSE;
    } else if (event == RV_PANEL_ROW || event == RV_PANEL_SELECT) {
        if ((unsigned)arg >= count) return RV_PANEL_UNAVAILABLE;
        if (event == RV_PANEL_SELECT) *values[arg] ^= 1;
        else {
            p->label = ui_tr(rows[arg][0]);
            p->value = ui_tr(rows[arg][1 + *values[arg]]);
        }
    }
    return RV_PANEL_OK;
}

const char *ui_rate_label(unsigned quarters) {
    static const char *const rates[] = {"0.5×", "0.75×", "1×", "1.25×", "1.5×", "1.75×", "2×"};
    return quarters >= 2 && quarters <= 8 ? rates[quarters - 2] : NULL;
}

int ui_speed_panel(struct rv_panel *p, int event, int arg, uint8_t *quarters) {
    if (event == RV_PANEL_OPEN) {
        *p = (struct rv_panel){.count = 7, .selected = *quarters - 2, .meter = -1};
    } else if (event == RV_PANEL_ROW) {
        p->label = ui_rate_label(arg + 2);
        if (arg + 2 == *quarters) p->value = "\xe2\x9c\x93";
    } else if (event == RV_PANEL_SELECT) {
        *quarters = arg + 2;
        return RV_PANEL_CLOSE;
    } else if (event == RV_PANEL_BACK) {
        return RV_PANEL_CLOSE;
    }
    return RV_PANEL_OK;
}

static void draw_progress(const ui_shell_t *sh, ui_fb_t *fb, const palette_t *c,
                          const player_media_t *m) {
    if (!m->track) {
        draw_notice(sh, fb, c);
        return;
    }
    uint16_t prog_bg = m->backdrop ? c->progress_blur : c->progress;
    ui_fill_rrect(fb, UI_NP_PROG_X, UI_NP_PROG_Y, UI_NP_PROG_W, UI_NP_PROG_H,
                  UI_NP_PROG_R, prog_bg);

    int volume = sh->playback.overlay == UI_OVERLAY_VOLUME;
    const ui_book_status_t *book = &sh->playback.book;
    uint32_t dur = m->track->duration_sec, elap = sh->playback.elapsed_sec;
    if (volume) {
        dur = 100;
        elap = sh->playback.volume_pct;
    } else if (m->sample) {
        elap = (uint64_t)dur * 38 / 100;
    } else if (book->active && book->duration_sec) {
        dur = book->duration_sec;
        elap = book->elapsed_sec;
    }
    if (dur && elap > dur) elap = dur;
    int fill_w = dur ? (int)((uint64_t)elap * UI_NP_PROG_W / dur) : 0;
    if (fill_w >= UI_NP_PROG_H)
        ui_fill_rrect(fb, UI_NP_PROG_X, UI_NP_PROG_Y, fill_w, UI_NP_PROG_H,
                      UI_NP_PROG_R, c->accent);
    ui_fill_rrect(fb, UI_NP_PROG_X + fill_w - 4, UI_NP_PROG_Y - 2, 8, 8, 4, c->accent);

    /* Timestamps at y=209: elapsed left at x=17, remaining right at x=303 */
    char t_elap[16];
    char t_rem[16];
    uint16_t time_col = m->backdrop ? c->on_blur : c->secondary;
    if (volume) {
        int p = fmt_u32(t_rem, elap);
        t_rem[p++] = '%';
        t_rem[p] = '\0';
        ui_font_draw(fb, UI_FONT_12, UI_NP_TIME_LX, UI_NP_TIME_Y, time_col, ui_tr("Volume"));
    } else {
        fmt_time(t_elap, elap, 0);
        ui_font_draw(fb, UI_FONT_12, UI_NP_TIME_LX, UI_NP_TIME_Y, time_col, t_elap);
        if (sh->playback.overlay == UI_OVERLAY_SEEK) {
            ui_font_draw_center(fb, UI_FONT_12, UI_FB_W / 2, UI_NP_TIME_Y, 128, c->primary, ui_tr("Seek"));
        } else if (!m->sample && sh->playback.track_index >= sh->lib->track_count) {
            ui_font_draw_center(fb, UI_FONT_12, UI_FB_W / 2, UI_NP_TIME_Y, 128, c->primary,
                                ui_rate_label(sh->settings.spoken_quarters));
        }
        if (dur) fmt_time(t_rem, dur - elap, 1);
    }
    if (dur) ui_font_draw_right(fb, UI_FONT_12, UI_NP_TIME_RX, UI_NP_TIME_Y, 80, time_col, t_rem);
    draw_notice(sh, fb, c);
}

enum { CF_DEPTH = 5, CF_OFFSET = 71, CF_WIDTH = 54, CF_STEP = 16 };

/* Return the outer edge: deeper cards are only visible beyond it. */
static int draw_cf_card(ui_fb_t *fb, const ui_album_t *alb, int32_t rel_q8,
                        int clip_left, int clip_right, const palette_t *c) {
    int32_t a = rel_q8 < 0 ? -rel_q8 : rel_q8;
    int refl_max_y = UI_CF_TITLE_Y - 1;

    /* Center front-facing card when settled within ~0.03 step of center */
    if (a <= 8) {
        int x0 = UI_CF_CENTER_X + (int)((rel_q8 * CF_OFFSET) / 256);
        if (clip_left < x0) clip_left = x0;
        if (clip_right > x0 + UI_CF_CENTER_SIZE) clip_right = x0 + UI_CF_CENTER_SIZE;
        if (clip_left >= clip_right) return x0;
        if (alb->art_pixels) {
            ui_blit_rrect_rgb565_clip(fb, x0, UI_CF_CENTER_Y,
                                      UI_CF_CENTER_SIZE, UI_CF_CENTER_SIZE, UI_CF_CENTER_R,
                                      alb->art_pixels, alb->art_w, alb->art_h, clip_left, clip_right);
        } else if (clip_left == x0 && (clip_right == x0 + UI_CF_CENTER_SIZE || clip_right >= fb->w)) {
            draw_placeholder_cover(fb, x0, UI_CF_CENTER_Y,
                                   UI_CF_CENTER_SIZE, UI_CF_CENTER_R, c);
        } else {
            /* Only the side-card overlap, well outside the centered note. */
            ui_blit_rrect_rgb565_clip(fb, x0, UI_CF_CENTER_Y,
                                      UI_CF_CENTER_SIZE, UI_CF_CENTER_SIZE, UI_CF_CENTER_R,
                                      &c->placeholder, 1, 1, clip_left, clip_right);
        }
        ui_blit_cover_reflection_flat(fb, clip_left, UI_CF_CENTER_Y,
                                      clip_right - clip_left, UI_CF_CENTER_SIZE,
                                      UI_CF_REFL_H, refl_max_y);
        return x0;
    }

    int dir = (rel_q8 < 0) ? -1 : 1;
    int cx, w, h_inner, h_outer, shade;

    if (a <= 256) {
        /* Smooth continuous glide & inward rotation between center (0) and first stack card (±1) */
        int32_t t = a;
        cx = (UI_FB_W / 2) + dir * (int)((CF_OFFSET * t) / 256);
        w = UI_CF_CENTER_SIZE - (int)(((UI_CF_CENTER_SIZE - CF_WIDTH) * t) / 256);
        h_inner = UI_CF_CENTER_SIZE - (int)(((UI_CF_CENTER_SIZE - 96) * t) / 256);
        h_outer = UI_CF_CENTER_SIZE - (int)(((UI_CF_CENTER_SIZE - 116) * t) / 256);
        shade = 255 - (int)(((255 - 225) * t) / 256);
    } else {
        /* Tight overlapping 5-card floating stack receding into the wings */
        int32_t d = a - 256;
        cx = (UI_FB_W / 2) + dir * (CF_OFFSET + (int)((d * CF_STEP) / 256));
        w = CF_WIDTH;
        h_inner = 96 - (int)((d * 4) / 256);
        h_outer = 116 - (int)((d * 4) / 256);
        shade = 225 - (int)((d * 34) / 256);
        if (h_inner < 64) h_inner = 64;
        if (h_outer < 78) h_outer = 78;
        if (shade < 72) shade = 72;
    }

    /*
     * Authentic iPod OS inward perspective tilt:
     *   LEFT  (dir < 0): outer left edge TALLER (h_outer), inner right edge SHORTER (h_inner)
     *   RIGHT (dir > 0): inner left edge SHORTER (h_inner), outer right edge TALLER (h_outer)
     */
    int h_left  = (dir < 0) ? h_outer : h_inner;
    int h_right = (dir < 0) ? h_inner : h_outer;
    int x0 = cx - w / 2;
    int x1 = x0 + w;

    int cy = UI_CF_CENTER_Y + UI_CF_CENTER_SIZE / 2;
    ui_blit_cover_perspective_refl(fb, x0, x1, cy, h_left, h_right, (uint8_t)shade,
                                   UI_CF_REFL_H, refl_max_y, clip_left, clip_right,
                                   alb->art_pixels, alb->art_w, alb->art_h, c->placeholder);
    return dir < 0 ? x0 : x1;
}

static void render_deck(const ui_shell_t *sh, ui_fb_t *fb, const palette_t *c) {
    int count = sh->lib->album_count;
    int32_t anim_q8 = sh->cf_anim_q8;
    int center = (anim_q8 + 128) / 256;
    if (center < 0) center = 0;
    if (center >= count) center = count - 1;

    /* Each wing recedes by 16px per album. Draw only the exposed slice
     * instead of projecting all 54px of every card. The two gliding
     * cards can cross at their tips, so keep the front card on top. */
    int left = fb->w, right = 0;
    for (int step = 1; step <= CF_DEPTH; ++step) {
        int li = center - step, ri = center + step;
        if (li >= 0 && left > 0)
            left = draw_cf_card(fb, &sh->lib->albums[ui_visible_album(sh, li)],
                                li * 256 - anim_q8, 0, left, c);
        if (ri < count && right < fb->w)
            right = draw_cf_card(fb, &sh->lib->albums[ui_visible_album(sh, ri)],
                                 ri * 256 - anim_q8, right, fb->w, c);
    }
    draw_cf_card(fb, &sh->lib->albums[ui_visible_album(sh, center)],
                 center * 256 - anim_q8, 0, fb->w, c);
}

static void render_cover_flow(const ui_shell_t *sh, const ui_nav_frame_t *f, ui_fb_t *fb,
                              const palette_t *c) {
    ui_fb_clear(fb, c->background);
    draw_status_bar(sh, fb, c);

    if (!sh->lib || sh->lib->album_count == 0u) {
        draw_empty(fb, c, "No Albums");
        return;
    }

    int count = (int)sh->lib->album_count;
    int sel = f->selected;
    if (sel < 0) sel = 0;
    if (sel >= count) sel = count - 1;

    render_deck(sh, fb, c);

    /* Centered Album + Artist caption below mirror floor */
    const ui_album_t *cur = &sh->lib->albums[ui_visible_album(sh, sel)];
    ui_font_draw_center(fb, UI_FONT_16, UI_FB_W / 2, UI_CF_TITLE_Y, 280,
                        c->primary, cur->title);
    ui_font_draw_center(fb, UI_FONT_14, UI_FB_W / 2, UI_CF_ARTIST_Y, 280,
                        c->secondary, cur->album_artist);
}

int ui_shell_redraw_selection(const ui_shell_t *sh, ui_fb_t *fb, int old,
                              int old_scroll, int *y, int *height) {
    const ui_nav_frame_t *f = &sh->stack[sh->depth - 1];
    if (sh->notice || f->screen == UI_SCREEN_PANEL || f->screen == UI_SCREEN_COVER_FLOW ||
        f->screen == UI_SCREEN_APPEARANCE || f->screen == UI_SCREEN_QUEUE ||
        f->screen == UI_SCREEN_ACTIONS || f->screen == UI_SCREEN_INSERT)
        return 0;
    const list_layout_t *layout = list_layout(sh, f->screen);
    int albums = f->screen == UI_SCREEN_ALBUMS;
    int visible = albums ? layout->album_rows : layout->text_rows;
    int shift = f->scroll - old_scroll;
    /* A coalesced reversal can expose a row other than the new selection. */
    if ((albums && shift && (!old_scroll || !f->scroll)) ||
        (shift > 0 && f->selected != f->scroll + visible - 1) ||
        (shift < 0 && f->selected != f->scroll) ||
        shift < -1 || shift > 1 || old < f->scroll || old >= f->scroll + visible)
        return 0;
    palette_t colors = palette(sh);
    int count = screen_item_count(sh, f);
    int pitch = albums ? layout->album_pitch : layout->text_pitch;
    int h = albums ? layout->album_h : layout->text_h;
    int low = old < f->selected ? old : f->selected;
    int high = old > f->selected ? old : f->selected;
    if (shift) {
        /* The old highlight moves with its row. Only it and the newly
         * revealed row need glyphs or artwork rasterized again. */
        int stride = fb->w * pitch;
        uint16_t *top = fb->pixels + UI_LIST_TOP * fb->w;
        __builtin_memmove(top + (shift < 0 ? stride : 0), top + (shift > 0 ? stride : 0),
                          (visible - 1) * stride * sizeof(*top));
        *y = UI_LIST_TOP;
        *height = visible * pitch;
        ui_fill_rect(fb, UI_SCROLL_X, *y, UI_SCROLL_W, *height, colors.background);
        draw_scrollbar(fb, count, visible, f->scroll, &colors);
    } else {
        *y = row_top(f, layout, low);
        *height = row_top(f, layout, high) + (albums && !high ? layout->text_h : h) - *y;
    }
    ui_index_t items = albums ? album_list(sh->lib, f) : track_list(sh->lib, f);
    for (int i = 0; i < 2; i++) {
        int idx = i ? f->selected : old;
        int top = row_top(f, layout, idx);
        ui_fill_rect(fb, 0, top, count > visible ? UI_SCROLL_X : UI_FB_W,
                     albums && !idx ? layout->text_h : h, colors.background);
        if (albums) draw_album_row(sh, f, fb, items, idx, top, layout, &colors);
        else draw_text_row(sh, f, fb, items, idx, top, h, count > visible, &colors);
    }
    return 1;
}

void ui_shell_redraw_deck(const ui_shell_t *sh, ui_fb_t *fb) {
    palette_t colors = palette(sh);
    ui_fill_rect(fb, 0, UI_STATUS_H, UI_FB_W, UI_CF_TITLE_Y - UI_STATUS_H, colors.background);
    render_deck(sh, fb, &colors);
}

int ui_shell_redraw_art(const ui_shell_t *sh, ui_fb_t *fb, unsigned album) {
    if (ui_shell_screen(sh) != UI_SCREEN_COVER_FLOW || !sh->lib ||
        album >= sh->lib->album_count || sh->notice) return 0;
    int center = ui_shell_selected(sh);
    if (sh->cf_anim_q8 != center * 256) return 0;

    int row = center - CF_DEPTH;
    if (row < 0) row = 0;
    int last = center + CF_DEPTH;
    if (last >= sh->lib->album_count) last = sh->lib->album_count - 1;
    while (row <= last && ui_visible_album(sh, row) != (int)album) ++row;
    if (row > last) return 0;

    /* The nearest wing card extends under the rounded front card and
     * its translucent reflection. Recompose just the overlapping columns
     * in the same back-to-front order as render_deck. */
    int delta = row - center;
    int depth = delta < 0 ? -delta : delta;
    int left = UI_CF_CENTER_X, right = left + UI_CF_CENTER_SIZE;
    if (depth) {
        int outer = CF_OFFSET + CF_WIDTH / 2 + (depth - 1) * CF_STEP;
        int width = depth == 1 ? CF_WIDTH : CF_STEP;
        left = UI_FB_W / 2 + (delta < 0 ? -outer : outer - width);
        right = left + width;
    }
    palette_t colors = palette(sh);
    ui_fill_rect(fb, left, UI_CF_CENTER_Y, right - left,
                 UI_CF_TITLE_Y - 1 - UI_CF_CENTER_Y, colors.background);
    if (depth) {
        draw_cf_card(fb, &sh->lib->albums[album], delta * 256, left, right, &colors);
        if (depth > 1) return 1;
    } else {
        for (int side = -1; side <= 1; side += 2) {
            int id = ui_visible_album(sh, center + side);
            if (id >= 0)
                draw_cf_card(fb, &sh->lib->albums[id], side * 256, left, right, &colors);
        }
    }
    draw_cf_card(fb, &sh->lib->albums[ui_visible_album(sh, center)], 0, left, right, &colors);
    return 1;
}

static void render_queue(const ui_shell_t *sh, const ui_nav_frame_t *f, ui_fb_t *fb,
                         const palette_t *c) {
    static const char *const choose[] = {"Add to Playlist", "Queue", "View Queue",
                                         "Jump to Letter", "Song Options"};
    static const char *const edit[] = {"Play", "Remove", "Keep This Song", "Save Queue",
                                       "Song Options"};
    static const char *const add[] = {"Insert", "Insert Next", "Insert Last",
                                      "Insert Shuffled", "Replace"};
    static const char *const once[] = {"Queue", "Queue Next", "Queue Last",
                                       "Queue Shuffled", "Queue Replace"};
    int viewing = f->screen == UI_SCREEN_QUEUE;
    int editing = f->screen == UI_SCREEN_ACTIONS && f->context_idx == UI_SCREEN_QUEUE;
    const char *const *labels = editing ? edit : f->screen == UI_SCREEN_ACTIONS ? choose :
                                f->context_idx == 1 ? once : add;
    ui_fb_clear(fb, c->background);
    draw_status_bar(sh, fb, c);
    int count = screen_item_count(sh, f);
    if (!count) {
        draw_empty(fb, c, "Queue Empty");
        return;
    }
    const list_layout_t *layout = list_layout(sh, f->screen);
    int visible = layout->text_rows;
    draw_scrollbar(fb, count, visible, f->scroll, c);
    int offset = (layout->text_h - ui_font_line_height(UI_FONT_16)) / 2;
    for (int i = f->scroll; i < count && i < f->scroll + visible; ++i) {
        int y = UI_LIST_TOP + (i - f->scroll) * layout->text_pitch;
        row_ink_t ink = draw_selection(fb, y, layout->text_h, count > visible, i == f->selected, c);
        if (viewing) {
            int id = index_at(sh->queue, i);
            const char *title = id >= 0 && (id < sh->lib->track_count || id < sh->lib->total_tracks) ?
                                sh->lib->tracks[id].title : ui_tr("Unavailable");
            char n[12];
            fmt_u32(n, (unsigned)i + 1);
            if ((unsigned)i == sh->current)
                draw_symbol(fb, &sf_dot, 21, y + layout->text_h / 2 - (int)sf_dot.h / 2, ink.accent);
            ui_font_draw_right(fb, UI_FONT_12, 66, y + offset + 2, 38, ink.secondary, n);
            ui_font_draw_ellipsis(fb, UI_FONT_16, 74, y + offset, 202, ink.primary, title);
        } else {
            ui_font_draw_ellipsis(fb, UI_FONT_16, UI_TEXT_ROW_TEXT_X, y + offset,
                                  UI_TEXT_ROW_VAL_RX - UI_TEXT_ROW_TEXT_X, ink.primary, ui_tr(labels[i]));
        }
    }
}

void ui_shell_render(const ui_shell_t *sh, ui_fb_t *fb) {
    if (!sh || !fb || !fb->pixels) return;
    const ui_nav_frame_t *top = &sh->stack[sh->depth - 1];
    palette_t colors = palette(sh);

    switch (top->screen) {
        case UI_SCREEN_PANEL:
            render_panel(sh, fb, top, &colors);
            break;
        case UI_SCREEN_QUEUE:
        case UI_SCREEN_ACTIONS:
        case UI_SCREEN_INSERT:
            render_queue(sh, top, fb, &colors);
            break;

        case UI_SCREEN_HOME:
        case UI_SCREEN_MUSIC:
        case UI_SCREEN_EXPLORE:
        case UI_SCREEN_MENU_EDITOR:
        case UI_SCREEN_MENU_RESET:
        case UI_SCREEN_SETTINGS:
        case UI_SCREEN_CLICK_WHEEL:
        case UI_SCREEN_BUTTON_SHORTCUTS:
        case UI_SCREEN_CHOICE:
        case UI_SCREEN_SETTING_GROUP:
        case UI_SCREEN_ARTISTS:
        case UI_SCREEN_ALBUM_ARTISTS:
        case UI_SCREEN_ALBUM_TRACKS:
        case UI_SCREEN_SONGS:
        case UI_SCREEN_GENRES:
        case UI_SCREEN_GENRE_TRACKS:
        case UI_SCREEN_PLAYLISTS:
        case UI_SCREEN_PLAYLIST_TRACKS:
            render_text_list(sh, top, fb, &colors);
            break;

        case UI_SCREEN_ABOUT:
            render_about(sh, fb, &colors);
            break;

        case UI_SCREEN_ALBUMS:
            render_albums_list(sh, top, fb, &colors);
            break;

        case UI_SCREEN_APPEARANCE:
            if (ui_theme_preview_menu(sh)) {
                ui_nav_frame_t home = {.screen = UI_SCREEN_HOME};
                render_text_list(sh, &home, fb, &colors);
            } else if (sh->themes.preview) {
                render_now_playing(sh, fb, &colors);
                return;
            } else {
                ui_fb_clear(fb, colors.background);
                draw_status_bar(sh, fb, &colors);
                ui_picker_draw(sh, fb, colors.background, colors.primary, colors.accent);
            }
            break;

        case UI_SCREEN_NOW_PLAYING:
            render_now_playing(sh, fb, &colors);
            return;

        case UI_SCREEN_COVER_FLOW:
            render_cover_flow(sh, top, fb, &colors);
            break;
    }
    draw_notice(sh, fb, &colors);
}
