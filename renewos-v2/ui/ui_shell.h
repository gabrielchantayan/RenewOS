#ifndef RENEWOS_V2_UI_SHELL_H
#define RENEWOS_V2_UI_SHELL_H

#include <stdint.h>
#include "ui_draw.h"
#include "ui_figma_spec.h"

typedef enum {
    UI_KEY_NONE = 0,
    UI_KEY_UP,
    UI_KEY_DOWN,
    UI_KEY_SELECT,
    UI_KEY_MENU,
    UI_KEY_PLAY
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
    UI_SCREEN_INSERT
} ui_screen_t;

typedef struct {
    const char     *title;
    const char     *album_artist; /* Rockbox ALBUMARTIST/TPE2/aART fallback ARTIST */
    uint16_t        year;
    const uint16_t *art_pixels;   /* NULL => #1C1C1C placeholder */
    uint16_t        art_w;
    uint16_t        art_h;
    uint16_t        first_track;
    uint16_t        track_count;
} ui_album_t;

typedef struct {
    const char *title;
    const char *artist;
    const char *album;
    const char *album_artist;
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
    const uint16_t    *title_order;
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
    uint8_t hour_12;     /* 1..12 */
    uint8_t minute;      /* 0..59 */
} ui_status_t;

#define UI_EQ_COUNT 23
#define UI_BACKLIGHT_COUNT 8

typedef struct {
    uint8_t shuffle;       /* 0=Off, 1=Songs, 2=Albums */
    uint8_t repeat;        /* 0=Off, 1=One, 2=All */
    uint8_t eq_preset;     /* Native preset menu order, 0=Off */
    uint8_t backlight_idx; /* Off, 2s, 5s, 10s, 15s, 20s, 30s, Always On */
    uint8_t clicker;       /* 0=Off, 1=On */
    uint8_t classic_mode;  /* 0=RenewOS, 1=Classic */
    int8_t scrobbling;     /* -1=logger unavailable, 0=Off, 1=On */
} ui_settings_t;

typedef enum {
    UI_OVERLAY_NONE,
    UI_OVERLAY_VOLUME,
    UI_OVERLAY_SEEK
} ui_overlay_t;

typedef struct {
    int32_t  track_index; /* -1 if none */
    uint32_t elapsed_sec;
    ui_overlay_t overlay;
    uint8_t  volume_pct;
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
    uint32_t            random_state; /* browse actions only, independent of player shuffle */
} ui_shell_t;

/* Initialize shell with library and sensible defaults. */
void ui_shell_init(ui_shell_t *sh, const ui_library_t *lib);

/* Resolve the highlighted track before Select. The caller starts playback,
 * then dispatches Select on success. Home's Shuffle Songs returns the entire
 * library; the player chooses the random starting position and shuffle mode. */
int ui_shell_queue(ui_shell_t *sh, const uint16_t **order, unsigned *first,
                   unsigned *count, unsigned *selected);

/* Absolute display row to album ID, or -1 for Random Album or out of range. */
int ui_visible_album(const ui_shell_t *sh, int row);

/* Hold Center on a selection. Queue snapshots remain valid until replaced. */
int ui_shell_context(ui_shell_t *sh);
void ui_shell_set_queue(ui_shell_t *sh, const uint16_t *rows, unsigned count,
                        unsigned current, int focus_current);
int ui_shell_adjust(ui_shell_t *sh, int delta);

/* Handle wheel/button input key. */
void ui_shell_handle_key(ui_shell_t *sh, ui_key_t key);

/* Step smooth UI animations (e.g. Cover Flow glide). Returns 1 while animating, 0 when settled. */
int ui_shell_tick(ui_shell_t *sh);

/* Render current scene into 320x240 RGB565 framebuffer. */
void ui_shell_render(const ui_shell_t *sh, ui_fb_t *fb);

/* Update a previously rendered frame without repainting untouched rows. */
int ui_shell_redraw_selection(const ui_shell_t *sh, ui_fb_t *fb, int old,
                              int old_scroll, int *y, int *height);
void ui_shell_redraw_deck(const ui_shell_t *sh, ui_fb_t *fb);

/* After restoring progress_bg, redraw only the Now Playing controls and notice. */
void ui_draw_progress(const ui_shell_t *sh, ui_fb_t *fb);

/* Current active screen. */
ui_screen_t ui_shell_screen(const ui_shell_t *sh);

/* Current selected row/item index on active screen. */
int ui_shell_selected(const ui_shell_t *sh);

/* Current top scroll index on active screen. */
int ui_shell_scroll(const ui_shell_t *sh);

/* Returns 1 if Classic mode toggle is active, 0 for RenewOS UI. */
int ui_shell_is_classic(const ui_shell_t *sh);

/* Push or reset to a specific screen (clears stack to root->screen if needed). */
void ui_shell_goto(ui_shell_t *sh, ui_screen_t screen, int context_idx);

#endif /* RENEWOS_V2_UI_SHELL_H */
