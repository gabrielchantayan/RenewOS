#ifndef RENEWOS_UI_SHELL_H
#define RENEWOS_UI_SHELL_H

#include <stdint.h>
#include "ui_draw.h"
#include "ui_wheel.h"
#include "ui_theme.h"
#include "rv_panel.h"
#include "ui_figma_spec.h"
#include "ui_settings.h"

typedef enum {
    UI_KEY_NONE = 0,
    UI_KEY_UP,
    UI_KEY_DOWN,
    UI_KEY_SELECT,
    UI_KEY_MENU,
    UI_KEY_PLAY,
    UI_KEY_PREVIOUS,
    UI_KEY_NEXT
} ui_key_t;

typedef enum {
    UI_SCREEN_HOME = 0,
    UI_SCREEN_MUSIC,
    UI_SCREEN_SETTINGS,
    UI_SCREEN_ARTISTS,
    UI_SCREEN_ALBUM_ARTISTS,
    UI_SCREEN_ALBUMS,
    UI_SCREEN_ALBUM_TRACKS,
    UI_SCREEN_NOW_PLAYING,
    UI_SCREEN_COVER_FLOW,
    UI_SCREEN_SONGS,
    UI_SCREEN_GENRES,
    UI_SCREEN_GENRE_TRACKS,
    UI_SCREEN_PLAYLISTS,
    UI_SCREEN_PLAYLIST_TRACKS,
    UI_SCREEN_ABOUT,
    UI_SCREEN_QUEUE,
    UI_SCREEN_ACTIONS,
    UI_SCREEN_INSERT,
    UI_SCREEN_APPEARANCE,
    UI_SCREEN_CLICK_WHEEL,
    UI_SCREEN_CHOICE,
    UI_SCREEN_SETTING_GROUP,
    UI_SCREEN_PANEL,
    UI_SCREEN_BUTTON_SHORTCUTS,
    UI_SCREEN_MENU_EDITOR,
    UI_SCREEN_MENU_RESET,
    UI_SCREEN_EXPLORE
} ui_screen_t;

/* Contiguous ranges, in the order shown within each group. Provider rows
 * follow the built-ins and are resolved by the runtime at selection time. */
typedef enum {
    UI_SETTING_SHUFFLE, UI_SETTING_REPEAT, UI_SETTING_PLAY_MODE,
    UI_SETTING_SPEED, UI_SETTING_AUDIOBOOKS, UI_SETTING_SLEEP,

    UI_SETTING_EQ, UI_SETTING_VOLUME, UI_SETTING_VOLUME_LIMIT, UI_SETTING_VOLUME_CURVE,
    UI_SETTING_SOUND_CHECK, UI_SETTING_AUDIO,

    UI_SETTING_BRIGHTNESS, UI_SETTING_BACKLIGHT, UI_SETTING_SCREEN_OFF_ON_LOCK,
    UI_SETTING_REDUCE_MOTION, UI_SETTING_RETURN_DELAY,

    UI_SETTING_THEMES, UI_SETTING_STYLE, UI_SETTING_SCHEDULE,
    UI_SETTING_MAIN_MENU, UI_SETTING_MUSIC_MENU,

    UI_SETTING_CLICK_WHEEL, UI_SETTING_CLICKER, UI_SETTING_BUTTON_SHORTCUTS,

    UI_SETTING_HEALTH, UI_SETTING_SCROBBLING,

    UI_SETTING_ABOUT, UI_SETTING_LANGUAGE, UI_SETTING_DATE_TIME, UI_SETTING_RADIO,
    UI_SETTING_UI_MODE, UI_SETTING_LEGAL, UI_SETTING_RESET,
    UI_SETTING_COUNT
} ui_setting_row_t;

enum ui_explore_row {
    UI_EXPLORE_SEARCH, UI_EXPLORE_FOLDERS, UI_EXPLORE_LISTENING,
    UI_EXPLORE_PLAYLISTS, UI_EXPLORE_TRACK, UI_EXPLORE_HEALTH, UI_EXPLORE_COUNT
};

enum { UI_PANEL_SMALL = 16, UI_PANEL_LARGE = 32 };

/* Button order and action IDs are part of the saved long-press record. */
typedef enum {
    UI_BUTTON_MENU, UI_BUTTON_PLAY, UI_BUTTON_CENTER, UI_BUTTON_PREVIOUS,
    UI_BUTTON_NEXT, UI_BUTTON_COUNT
} ui_button_t;

typedef enum {
    UI_SHORTCUT_OFF, UI_SHORTCUT_HOME, UI_SHORTCUT_MUSIC, UI_SHORTCUT_NOW_PLAYING,
    UI_SHORTCUT_QUEUE, UI_SHORTCUT_COVER_FLOW, UI_SHORTCUT_SETTINGS,
    UI_SHORTCUT_CONTEXT, /* Center only */
    UI_SHORTCUT_COUNT
} ui_shortcut_t;

typedef struct {
    uint8_t version;
    uint8_t action[UI_BUTTON_COUNT];
} ui_shortcuts_t;

typedef struct {
    uint16_t version;
    uint16_t hidden[2]; /* Home, Music; one bit per menu item, not per visible row */
} ui_menus_t;

enum ui_spoken_menu { UI_SPOKEN_NONE, UI_BOOKS, UI_PODCASTS };

enum {
    UI_THEME_LAYOUT, UI_THEME_BACKDROP, UI_THEME_MODE, UI_THEME_DAY, UI_THEME_NIGHT,
    UI_THEME_HIGHLIGHT, UI_THEME_COMPACT, UI_THEME_PICKER, UI_THEME_CONTRAST, UI_THEME_RESET
};

/* IDs are stored in Appearance preferences. Append new choices. */
enum {
    UI_PRESET_ORIGINAL, UI_PRESET_OCEAN, UI_PRESET_PAPER, UI_PRESET_DUSK,
    UI_PRESET_BLOSSOM, UI_PRESET_GROVE, UI_PRESET_GLACIER, UI_PRESET_EMBER,
    UI_PRESET_LAGOON, UI_PRESET_COUNT
};
enum {
    UI_ACCENT_NEUTRAL, UI_ACCENT_BLUE, UI_ACCENT_TEAL, UI_ACCENT_AMBER,
    UI_ACCENT_VIOLET, UI_ACCENT_ROSE, UI_ACCENT_LIME, UI_ACCENT_CORAL,
    UI_ACCENT_MINT, UI_ACCENT_GOLD, UI_ACCENT_INDIGO, UI_ACCENT_COUNT
};

/* The persisted blob is byte-oriented, independent of enum widths and endianness. */
typedef struct {
    uint8_t version;
    uint8_t preset;
    uint8_t light;
    uint8_t accent;
    uint8_t solid;
    uint8_t high_contrast;
} ui_appearance_t;

typedef struct {
    const char     *title;
    const char     *album_artist; /* Rockbox ALBUMARTIST/TPE2/aART fallback ARTIST */
    uint16_t        year;
    const uint16_t *art_pixels;   /* NULL => themed placeholder */
    uint16_t        art_w;
    uint16_t        art_h;
    uint16_t        first_track;
    uint16_t        track_count;
} ui_album_t;

typedef struct {
    const char *title;
    const char *artist;
    uint16_t    album_index;
    uint16_t    track_num;    /* 1-based */
    uint32_t    duration_sec;
    uint8_t     lossless;
} ui_track_t;

/* Orders are in UI coordinates: album indices or album-ordered track indices.
 * A NULL order is a contiguous range starting at first. */
typedef struct {
    const uint16_t *order;
    uint16_t        first;
    uint16_t        count;
} ui_index_t;

typedef struct {
    const char *name;
    ui_index_t  tracks;
} ui_genre_t;

typedef struct {
    const char *name;
    const char *path; /* NULL for library-derived playlists */
    ui_index_t  tracks;
} ui_playlist_t;

typedef struct {
    const char *const *artists;
    uint16_t           artist_count;
    const char *const *album_artists;
    uint16_t           album_artist_count;
    const ui_album_t  *albums;
    uint16_t           album_count;
    const ui_track_t  *tracks;
    uint16_t           track_count;
    /* Music occupies the prefix of both arrays. Player/queue IDs also
     * address the spoken tail; music-only views never index that tail. */
    uint16_t           total_tracks, total_albums;
    const struct rdb  *spoken;
    const uint16_t    *title_order;
    const uint16_t    *album_order;
    const uint16_t    *flow_order;
    const ui_index_t  *artist_albums;
    const ui_index_t  *album_artist_albums;
    const ui_genre_t  *genres;
    uint16_t           genre_count;
    const ui_playlist_t *playlists;
    uint16_t           playlist_count;
    /* Optional lazy providers. Never called from rendering or scrolling. */
    void (*discover_playlists)(void);
    void (*load_playlist)(unsigned index);
} ui_library_t;

typedef struct {
    uint8_t is_playing;
    uint8_t is_hold;
    uint8_t battery_pct; /* 0..100 */
    uint8_t hour;        /* 0..23 */
    uint8_t minute;      /* 0..59 */
    uint8_t clock_24, hide_time;
} ui_status_t;

#define UI_EQ_CUSTOM 23 /* the system equalizer follows the native presets */
#define UI_EQ_COUNT (UI_EQ_CUSTOM + 1)
#define UI_BACKLIGHT_COUNT 8

/* Stored as a byte record, independent of enum widths. */
typedef struct {
    uint8_t version, flat, completion, chapter_progress, chapter_info, hide_placeholder, hold_chapters;
} ui_book_prefs_t;

typedef struct {
    uint8_t shuffle;       /* 0=Off, 1=Songs, 2=Albums */
    uint8_t repeat;        /* 0=Off, 1=One, 2=All */
    uint8_t eq_preset;     /* Native preset menu order, 0=Off */
    uint8_t backlight_idx; /* Off, 2s, 5s, 10s, 15s, 20s, 30s, Always On */
    uint8_t clicker;       /* Off, Speaker, Headphones, Both */
    uint8_t continuous;    /* zero: restrict album playback to its own tracks */
    uint8_t classic_mode;  /* 0=RenewOS, 1=Classic */
    uint8_t reduce_motion;
    uint8_t spoken_quarters;
    ui_book_prefs_t books;
    ui_wheel_prefs_t wheel;
    uint8_t scrobbling;    /* 0=Off, 1=On */
    ui_appearance_t appearance;
    ui_shortcuts_t shortcuts;
    ui_menus_t menus;
    uint8_t hide_volume_limit, hide_radio;
    int provider_count;
    int (*provider_index)(int group, int row);
    const char *(*system_label)(uint32_t index);
    const char *(*native_value)(int setting);
} ui_settings_t;

typedef enum {
    UI_OVERLAY_NONE,
    UI_OVERLAY_VOLUME,
    UI_OVERLAY_SEEK
} ui_overlay_t;

/* Display only. The player clock, resume positions and seeks stay file-relative. */
typedef struct {
    uint8_t active;
    unsigned number, count; /* one-based; zero before the first chapter */
    const char *title;
    uint32_t elapsed_sec, duration_sec; /* zero duration uses the track clock */
} ui_book_status_t;

typedef struct {
    int32_t  track_index; /* -1 if none */
    uint32_t elapsed_sec;
    ui_overlay_t overlay;
    uint8_t  volume_pct;
    ui_book_status_t book;
} ui_playback_t;

#define UI_NAV_MAX_DEPTH 8
#define UI_PROGRESS_TOP 190

typedef struct {
    ui_screen_t screen;
    int         selected;
    int         scroll;
    int         context_idx; /* index in parent list, -1 for unfiltered */
    uint8_t     filter_kind; /* 0 = none, 1 = artist, 2 = album_artist */
} ui_nav_frame_t;

typedef struct {
    const ui_library_t *lib;
    ui_status_t         status;
    ui_settings_t       settings;
    ui_themes_t         themes;
    ui_wheel_state_t    gesture;
    rv_panel_fn         panel_fn;
    struct rv_panel     panel;
    int                 text_lines;
    int                 paragraph_start[80]; /* wrap index, never stores borrowed text */
    ui_playback_t       playback;
    ui_nav_frame_t      stack[UI_NAV_MAX_DEPTH];
    int                 depth;      /* 1..UI_NAV_MAX_DEPTH; top is stack[depth - 1] */
    int32_t             cf_anim_q8; /* Cover Flow visual position in 8.8 fixed-point */
    uint16_t           *progress_bg; /* optional UI_FB_W x (UI_FB_H - UI_PROGRESS_TOP) */
    const char         *notice;      /* transient message owned by the caller */
    ui_index_t          queue;       /* snapshot, owned by the player adapter */
    unsigned            current;     /* queue position, not the song ID */
    ui_index_t          target;      /* held selection: song IDs or album IDs */
    uint8_t             target_albums;
    uint8_t             cf_half_step;
    uint32_t            random_state; /* browse actions only, independent of player shuffle */
} ui_shell_t;

/* Initialize shell with library and sensible defaults. */
void ui_shell_init(ui_shell_t *sh, const ui_library_t *lib);
int ui_visible_rows(const ui_shell_t *sh, ui_screen_t screen);
const ui_theme_options_t *ui_current_options(const ui_shell_t *sh);
void ui_theme_defaults(ui_shell_t *sh);
int ui_theme_restore(ui_shell_t *sh, const ui_theme_record_t *record);
void ui_theme_store(const ui_shell_t *sh, ui_theme_record_t *record);
int ui_theme_install(ui_shell_t *sh, const ui_theme_install_t *file, ui_theme_t *custom);
void ui_theme_edit(ui_shell_t *sh, ui_key_t key);
int ui_theme_move(ui_shell_t *sh, int delta, int wrap);
int ui_theme_preview_menu(const ui_shell_t *sh);

/* Only model callbacks cross into native Settings. Presentation and navigation
 * stay in the active shell. Returns an rv_panel_result. */
int ui_panel_open(ui_shell_t *sh, rv_panel_fn provider, int root);
int ui_panel_event(ui_shell_t *sh, int event, int arg);
void ui_panel_position(ui_shell_t *sh);
void ui_show_album(ui_shell_t *sh, unsigned album);
void ui_show_artist(ui_shell_t *sh, unsigned artist);
const char *ui_browse_label(const ui_shell_t *sh, int row);
ui_index_t ui_browse_index(const ui_shell_t *sh);
enum ui_spoken_menu ui_home_spoken(const ui_shell_t *sh);
const char *ui_rate_label(unsigned quarters);
int ui_speed_panel(struct rv_panel *p, int event, int arg, uint8_t *quarters);
void ui_shell_load_books(ui_shell_t *sh, const uint8_t *blob, unsigned bytes);
int ui_book_panel(struct rv_panel *p, int event, int arg, ui_book_prefs_t *prefs);

/* Missing, malformed and unsupported records restore Original, not partial overrides. */
void ui_shell_load_appearance(ui_shell_t *sh, const uint8_t *blob, unsigned bytes);

/* Invalid or missing records restore all five long-press defaults. */
void ui_shell_load_shortcuts(ui_shell_t *sh, const uint8_t *blob, unsigned bytes);
void ui_shell_load_menus(ui_shell_t *sh, const uint8_t *blob, unsigned bytes);

/* Returns 1 for a handled action. Navigation disposes an active panel;
 * the caller handles panel-specific Context and refreshes Queue on entry. */
int ui_shell_shortcut(ui_shell_t *sh, ui_shortcut_t action);

/* Resolve the highlighted track before Select. The caller starts playback,
 * then dispatches Select on success. Home's Shuffle Songs returns the entire
 * library; the player chooses the random starting position and shuffle mode. */
int ui_shell_queue(ui_shell_t *sh, const uint16_t **order, unsigned *first,
                   unsigned *count, unsigned *selected);

/* Albums in browse order for Continue mode, empty for a track-only selection. */
ui_index_t ui_album_scope(const ui_shell_t *sh);
/* Count, then optionally materialize an album selection. Map `track` from
 * library ID to its playback index when `selected` is supplied. */
unsigned ui_album_tracks(const ui_library_t *lib, ui_index_t albums, uint16_t *out,
                         unsigned track, unsigned *selected);

/* Absolute display row to album ID, or -1 for Random Album or out of range. */
int ui_visible_album(const ui_shell_t *sh, int row);

/* Hold Center on a selection. Queue snapshots remain valid until replaced. */
int ui_shell_context(ui_shell_t *sh);
void ui_shell_set_queue(ui_shell_t *sh, const uint16_t *rows, unsigned count,
                        unsigned current, int focus_current);
int ui_shell_adjust(ui_shell_t *sh, int delta);
int ui_shell_wheel(ui_shell_t *sh, int16_t motion, uint32_t now_us);

/* Handle wheel/button input key. */
void ui_shell_handle_key(ui_shell_t *sh, ui_key_t key);

/* Advance Cover Flow by elapsed time. Returns 1 if the deck needs repainting. */
int ui_shell_tick(ui_shell_t *sh, uint32_t elapsed_us);

/* Opening viewport requests only. The library scan never covers Home. */
void ui_draw_art_progress(const ui_shell_t *sh, ui_fb_t *fb, unsigned done, unsigned total);

/* Render current scene into 320x240 RGB565 framebuffer. */
void ui_shell_render(const ui_shell_t *sh, ui_fb_t *fb);

/* Update a previously rendered frame without repainting untouched rows. */
int ui_shell_redraw_selection(const ui_shell_t *sh, ui_fb_t *fb, int old,
                              int old_scroll, int *y, int *height);
void ui_shell_redraw_deck(const ui_shell_t *sh, ui_fb_t *fb);
int ui_shell_redraw_art(const ui_shell_t *sh, ui_fb_t *fb, unsigned album);

/* After restoring progress_bg, redraw only the Now Playing controls and notice. */
void ui_draw_progress(const ui_shell_t *sh, ui_fb_t *fb);

/* Current active screen. */
ui_screen_t ui_shell_screen(const ui_shell_t *sh);

/* Current selected row/item index on active screen. */
int ui_shell_selected(const ui_shell_t *sh);
/* On a setting group, resolve a visible row to a setting ID or
 * UI_SETTING_COUNT + the native provider index. */
int ui_setting_at(const ui_shell_t *sh, int row);

/* Current top scroll index on active screen. */
int ui_shell_scroll(const ui_shell_t *sh);

/* Returns 1 if Classic mode toggle is active, 0 for RenewOS UI. */
int ui_shell_is_classic(const ui_shell_t *sh);

/* Push or reset to a specific screen (clears stack to root->screen if needed). */
void ui_shell_goto(ui_shell_t *sh, ui_screen_t screen, int context_idx);

#endif /* RENEWOS_UI_SHELL_H */
