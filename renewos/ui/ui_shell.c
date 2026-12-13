#include "ui_shell.h"
#include "ui_font.h"
#include "ui_symbols.h"

#include <stddef.h>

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

/* Static menu tables */
static const char *const k_home_items[] = {
    "Music",
    "Playlists",
    "Now Playing",
    "Cover Flow",
    "Settings",
    "Shuffle Songs",
    "Queue"
};
#define HOME_ITEM_COUNT 7

static const char *const k_music_items[] = {
    "Cover Flow",
    "Artists",
    "Album Artists",
    "Albums",
    "Songs",
    "Genres",
    "Playlists"
};
#define MUSIC_ITEM_COUNT 7

static const char *const k_settings_items[] = {
    "Shuffle",
    "Repeat",
    "EQ",
    "Backlight",
    "Clicker",
    "UI Mode",
    "Last.fm Scrobbling",
    "About"
};
#define SETTINGS_ITEM_COUNT ((int)(sizeof k_settings_items / sizeof *k_settings_items))

static const char *const k_shuffle_vals[]   = { "Off", "Songs", "Albums" };
static const char *const k_repeat_vals[]    = { "Off", "One", "All" };
static const char *const k_eq_vals[UI_EQ_COUNT] = {
    "Off", "Acoustic", "Bass Booster", "Bass Reducer", "Classical", "Dance", "Deep",
    "Electronic", "Flat", "Hip Hop", "Jazz", "Latin", "Loudness", "Lounge", "Piano",
    "Pop", "R&B", "Rock", "Small Speakers", "Spoken Word", "Treble Booster",
    "Treble Reducer", "Vocal Booster"
};
static const char *const k_backlight_vals[UI_BACKLIGHT_COUNT] = {
    "Off", "2s", "5s", "10s", "15s", "20s", "30s", "Always On"
};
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
    if (!f->filter_kind || idx < 0) return (ui_index_t){NULL, 0, lib->album_count};
    if (f->filter_kind == 1 && lib->artist_albums && idx < lib->artist_count)
        return lib->artist_albums[idx];
    if (f->filter_kind == 2 && lib->album_artist_albums && idx < lib->album_artist_count)
        return lib->album_artist_albums[idx];
    return (ui_index_t){0};
}

int ui_visible_album(const ui_shell_t *sh, int row) {
    const ui_nav_frame_t *f = &sh->stack[sh->depth - 1];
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
    int shuffle = f->screen == UI_SCREEN_HOME && f->selected == 5;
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
        case UI_SCREEN_HOME:          return HOME_ITEM_COUNT;
        case UI_SCREEN_QUEUE:         return sh->queue.count;
        case UI_SCREEN_ACTIONS:       return f->context_idx == UI_SCREEN_QUEUE ? 2 : 3;
        case UI_SCREEN_INSERT:        return 5;
        case UI_SCREEN_MUSIC:         return MUSIC_ITEM_COUNT;
        case UI_SCREEN_SETTINGS:      return SETTINGS_ITEM_COUNT;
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

static int screen_item_count(const ui_shell_t *sh, const ui_nav_frame_t *f) {
    int n = entry_count(sh, f);
    return n + (n && random_label(f->screen));
}

static int screen_visible_rows(ui_screen_t s) {
    if (s == UI_SCREEN_ALBUMS) return 4; /* 48px rows @ 49px pitch in 198px viewport */
    return 7;                            /* 26px rows @ 28px pitch in 198px viewport */
}

static void push_screen(ui_shell_t *sh, ui_screen_t screen, int context_idx, uint8_t filter_kind) {
    if (screen == UI_SCREEN_PLAYLISTS && sh->lib && sh->lib->discover_playlists)
        sh->lib->discover_playlists();
    if (screen == UI_SCREEN_PLAYLIST_TRACKS && sh->lib && sh->lib->load_playlist &&
        context_idx >= 0 && context_idx < sh->lib->playlist_count)
        sh->lib->load_playlist((unsigned)context_idx);
    if (sh->depth >= UI_NAV_MAX_DEPTH) {
        /* Shift down if full */
        for (int i = 1; i < UI_NAV_MAX_DEPTH; ++i) {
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
    if (screen == UI_SCREEN_COVER_FLOW) {
        sh->cf_anim_q8 = 0;
    }
}

void ui_shell_init(ui_shell_t *sh, const ui_library_t *lib) {
    sh->lib = lib;
    sh->status.is_playing = 0u;
    sh->status.is_hold = 0u;
    sh->status.battery_pct = 82u;
    sh->status.hour_12 = 9u;
    sh->status.minute = 41u;

    sh->settings.shuffle = 0u;
    sh->settings.repeat = 2u;
    sh->settings.eq_preset = 8u;
    sh->settings.backlight_idx = 4u;
    sh->settings.clicker = 1u;
    sh->settings.classic_mode = 0u;
    sh->settings.scrobbling = 0;

    sh->playback = (ui_playback_t){.track_index = -1};
    sh->progress_bg = NULL;
    sh->queue = sh->target = (ui_index_t){0};
    sh->current = UINT32_MAX;
    sh->random_state = 0;
    sh->target_albums = 0;
    sh->notice = NULL;
    sh->cf_anim_q8 = 0;
    ui_shell_goto(sh, UI_SCREEN_HOME, -1);
}

void ui_shell_goto(ui_shell_t *sh, ui_screen_t screen, int context_idx) {
    sh->depth = 0;
    push_screen(sh, screen, context_idx, 0u);
}

int ui_shell_tick(ui_shell_t *sh) {
    if (!sh || sh->depth <= 0) return 0;
    const ui_nav_frame_t *top = &sh->stack[sh->depth - 1];
    if (top->screen != UI_SCREEN_COVER_FLOW) return 0;

    int32_t target = (int32_t)top->selected * 256;
    int32_t diff = target - sh->cf_anim_q8;
    if (diff == 0) return 0;

    /* Keep at most half a card of wheel backlog. Ease out on the last
     * card, then settle instead of rendering subpixel steps. */
    int32_t distance = diff < 0 ? -diff : diff;
    int32_t remaining = distance <= 16 ? 0 : distance / 2;
    if (remaining > 128) remaining = 128;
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

/* One wheel event can span many rows. Compute the viewport only once. */
int ui_shell_adjust(ui_shell_t *sh, int delta) {
    ui_nav_frame_t *top = &sh->stack[sh->depth - 1];
    int n = screen_item_count(sh, top);
    if (!n || !delta) return 0;
    int at = top->selected;
    int next = delta < -at ? 0 : delta >= n - at ? n - 1 : at + delta;
    if (at == next) return 0;
    top->selected = next;
    int visible = screen_visible_rows(top->screen);
    if (next < top->scroll) top->scroll = next;
    if (top->screen != UI_SCREEN_COVER_FLOW && next >= top->scroll + visible)
        top->scroll = next - visible + 1;
    return 1;
}

void ui_shell_set_queue(ui_shell_t *sh, const uint16_t *rows, unsigned count,
                        unsigned current, int focus_current) {
    sh->queue = (ui_index_t){rows, 0, (uint16_t)count};
    sh->current = current;
    ui_nav_frame_t *f = &sh->stack[sh->depth - 1];
    if (f->screen != UI_SCREEN_QUEUE) return;
    int n = (int)count;
    int visible = screen_visible_rows(f->screen);
    if (focus_current && current < count) {
        f->selected = (int)current;
        f->scroll = f->selected - visible / 2;
    }
    if (f->selected >= n) f->selected = n ? n - 1 : 0;
    if (f->scroll > n - visible) f->scroll = n - visible;
    if (f->scroll < 0) f->scroll = 0;
}

int ui_shell_context(ui_shell_t *sh) {
    const ui_nav_frame_t *f = &sh->stack[sh->depth - 1];
    const ui_library_t *lib = sh->lib;
    if (f->screen == UI_SCREEN_NOW_PLAYING) {
        if (sh->depth > 1 && f[-1].screen == UI_SCREEN_QUEUE)
            sh->depth--;
        else
            push_screen(sh, UI_SCREEN_QUEUE, -1, 0);
        return 1;
    }
    int n = entry_count(sh, f);
    if (!lib || !n) return 0;
    int row = random_label(f->screen) ? browse_row(sh, f, n) : f->selected;
    ui_index_t list;
    sh->target_albums = 0;
    switch (f->screen) {
    case UI_SCREEN_ARTISTS:
    case UI_SCREEN_ALBUM_ARTISTS: {
        ui_nav_frame_t filter = {.context_idx = row,
            .filter_kind = f->screen == UI_SCREEN_ARTISTS ? 1 : 2};
        list = album_list(lib, &filter);
        sh->target_albums = 1;
        break;
    }
    case UI_SCREEN_ALBUMS:
    case UI_SCREEN_COVER_FLOW: {
        int i = f->screen == UI_SCREEN_ALBUMS ? index_at(album_list(lib, f), row) : row;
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
    push_screen(sh, UI_SCREEN_ACTIONS, f->screen, 0);
    return 1;
}

void ui_shell_handle_key(ui_shell_t *sh, ui_key_t key) {
    if (key == UI_KEY_NONE || key == UI_KEY_PLAY) return;

    ui_nav_frame_t *top = &sh->stack[sh->depth - 1];

    if (key == UI_KEY_MENU) {
        if (sh->depth > 1) {
            sh->depth--;
            if (sh->stack[sh->depth - 1].screen == UI_SCREEN_COVER_FLOW) {
                sh->cf_anim_q8 = (int32_t)sh->stack[sh->depth - 1].selected * 256;
            }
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
                if (top->selected == 0) push_screen(sh, UI_SCREEN_MUSIC, -1, 0u);
                else if (top->selected == 1) push_screen(sh, UI_SCREEN_PLAYLISTS, -1, 0u);
                else if (top->selected == 2) push_screen(sh, UI_SCREEN_NOW_PLAYING, -1, 0u);
                else if (top->selected == 3) push_screen(sh, UI_SCREEN_COVER_FLOW, -1, 0u);
                else if (top->selected == 4) push_screen(sh, UI_SCREEN_SETTINGS, -1, 0u);
                else if (top->selected == 6) push_screen(sh, UI_SCREEN_QUEUE, -1, 0u);
                else if (top->selected == 5 && sh->lib && sh->lib->track_count) {
                    sh->settings.shuffle = 1u;
                    push_screen(sh, UI_SCREEN_NOW_PLAYING, -1, 0u);
                }
                break;

            case UI_SCREEN_ACTIONS:
                if (top->context_idx == UI_SCREEN_QUEUE) break; /* player action */
                if (top->selected == 2) {
                    sh->depth--;
                    push_screen(sh, UI_SCREEN_QUEUE, -1, 0);
                } else {
                    push_screen(sh, UI_SCREEN_INSERT, top->selected, 0);
                }
                break;
            case UI_SCREEN_INSERT:
                break; /* player action */
            case UI_SCREEN_QUEUE:
                if (count) push_screen(sh, UI_SCREEN_NOW_PLAYING, -1, 0);
                break;

            case UI_SCREEN_MUSIC:
                if (top->selected == 0) push_screen(sh, UI_SCREEN_COVER_FLOW, -1, 0u);
                else if (top->selected == 1) push_screen(sh, UI_SCREEN_ARTISTS, -1, 0u);
                else if (top->selected == 2) push_screen(sh, UI_SCREEN_ALBUM_ARTISTS, -1, 0u);
                else if (top->selected == 3) push_screen(sh, UI_SCREEN_ALBUMS, -1, 0u);
                else if (top->selected == 4) push_screen(sh, UI_SCREEN_SONGS, -1, 0u);
                else if (top->selected == 5) push_screen(sh, UI_SCREEN_GENRES, -1, 0u);
                else if (top->selected == 6) push_screen(sh, UI_SCREEN_PLAYLISTS, -1, 0u);
                break;

            case UI_SCREEN_SETTINGS:
                if (top->selected == 0) sh->settings.shuffle = (uint8_t)((sh->settings.shuffle + 1u) % 3u);
                else if (top->selected == 1) sh->settings.repeat = (uint8_t)((sh->settings.repeat + 1u) % 3u);
                else if (top->selected == 2) sh->settings.eq_preset = (uint8_t)((sh->settings.eq_preset + 1u) % UI_EQ_COUNT);
                else if (top->selected == 3) sh->settings.backlight_idx = (uint8_t)((sh->settings.backlight_idx + 1u) % UI_BACKLIGHT_COUNT);
                else if (top->selected == 4) sh->settings.clicker = sh->settings.clicker ? 0u : 1u;
                else if (top->selected == 5) sh->settings.classic_mode = sh->settings.classic_mode ? 0u : 1u;
                else if (top->selected == 6 && sh->settings.scrobbling >= 0)
                    sh->settings.scrobbling = !sh->settings.scrobbling;
                else if (top->selected == 7) push_screen(sh, UI_SCREEN_ABOUT, -1, 0u);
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
                    push_screen(sh, UI_SCREEN_ALBUM_TRACKS, top->selected, 0u);
                }
                break;

            case UI_SCREEN_ABOUT:
            case UI_SCREEN_NOW_PLAYING:
                break;
        }
    }
}

/* --- Drawing helpers --- */

static void draw_symbol(ui_fb_t *fb, const struct ui_symbol *icon, int x, int y, uint16_t color) {
    const uint8_t *a = icon->alpha;
    for (unsigned j = 0; j < icon->h; ++j)
        for (unsigned i = 0; i < icon->w; ++i, ++a)
            if (*a) ui_blend_pixel(fb, x + (int)i, y + (int)j, color, *a);
}

static void draw_status_bar(const ui_shell_t *sh, ui_fb_t *fb) {
    if (sh->status.is_playing)
        draw_symbol(fb, &sf_play, UI_STATUS_PLAY_X, UI_STATUS_PLAY_Y, UI_COL_WHITE);
    else if (sh->playback.track_index >= 0)
        draw_symbol(fb, &sf_pause, UI_STATUS_PAUSE_X, UI_STATUS_PAUSE_Y, UI_COL_WHITE);
    if (sh->status.is_hold)
        draw_symbol(fb, &sf_lock, UI_STATUS_HOLD_X, UI_STATUS_HOLD_Y, UI_COL_WHITE);

    /* Centered 12h clock (ZERO title text!) */
    char clk[8];
    int p = 0;
    uint8_t hr = sh->status.hour_12;
    if (hr == 0u || hr > 12u) hr = 12u;
    p += fmt_u32(clk + p, hr);
    clk[p++] = ':';
    clk[p++] = (char)('0' + (sh->status.minute / 10u));
    clk[p++] = (char)('0' + (sh->status.minute % 10u));
    clk[p] = '\0';
    ui_font_draw_center(fb, UI_FONT_14, UI_STATUS_CLOCK_CX, UI_STATUS_CLOCK_Y, 80, UI_COL_WHITE, clk);

    /* Clip the full symbol over the empty one at the actual charge level.
     * Both masks share the same outline and coordinate system. */
    unsigned split = 3 + (sh->status.battery_pct * 21u + 50) / 100;
    for (unsigned y = 0; y < sf_empty.h; ++y)
        for (unsigned x = 0; x < sf_empty.w; ++x) {
            const uint8_t *mask = x < split ? sf_full.alpha : sf_empty.alpha;
            uint8_t a = mask[y * sf_empty.w + x];
            if (a) ui_blend_pixel(fb, UI_STATUS_BATT_X + x, UI_STATUS_BATT_Y + y, UI_COL_WHITE, a);
        }
}

static void draw_scrollbar(ui_fb_t *fb, int total_items, int visible_items, int scroll_idx) {
    if (total_items <= visible_items) return;
    ui_fill_rrect(fb, UI_SCROLL_X, UI_SCROLL_Y, UI_SCROLL_W, UI_SCROLL_H,
                  UI_SCROLL_R, UI_COL_SCROLL_RAIL);
    int thumb_h = (UI_SCROLL_H * visible_items) / total_items;
    if (thumb_h < 22) thumb_h = 22;
    int max_scroll = total_items - visible_items;
    int clamped = scroll_idx < 0 ? 0 : (scroll_idx > max_scroll ? max_scroll : scroll_idx);
    int thumb_y = UI_SCROLL_Y + ((UI_SCROLL_H - thumb_h) * clamped) / max_scroll;

    ui_fill_rrect(fb, UI_SCROLL_X, thumb_y, UI_SCROLL_W, thumb_h,
                  UI_SCROLL_R, UI_COL_SCROLL_THUMB);
}

static void draw_placeholder_cover(ui_fb_t *fb, int x, int y, int size, int r) {
    ui_fill_rrect(fb, x, y, size, size, r, UI_COL_PLACEHOLDER);

    const struct ui_symbol *note = size >= 100 ? &sf_note : &sf_thumb;
    draw_symbol(fb, note, x + (size - (int)note->w) / 2, y + (size - (int)note->h) / 2,
                UI_RGB565(0x55, 0x55, 0x55));
}

static void draw_lossless_badge(ui_fb_t *fb, int x, int y, int on_blur) {
    uint16_t col = on_blur ? UI_RGB565(0xD4, 0xD4, 0xD4) : UI_COL_TEXT_SECONDARY;
    draw_symbol(fb, &sf_wave, x, y + 1, col);
    ui_font_draw(fb, UI_FONT_12, x + 18, y, col, "Lossless");
}

static const char *settings_value_text(const ui_shell_t *sh, int row) {
    switch (row) {
        case 0: return k_shuffle_vals[sh->settings.shuffle % 3u];
        case 1: return k_repeat_vals[sh->settings.repeat % 3u];
        case 2: return k_eq_vals[sh->settings.eq_preset % UI_EQ_COUNT];
        case 3: return k_backlight_vals[sh->settings.backlight_idx % UI_BACKLIGHT_COUNT];
        case 4: return k_onoff_vals[sh->settings.clicker & 1u];
        case 5: return k_uimode_vals[sh->settings.classic_mode & 1u];
        case 6: return sh->settings.scrobbling < 0 ? "Unavailable" : k_onoff_vals[sh->settings.scrobbling];
        case 7: return "RenewOS";
        default: return "";
    }
}

static void render_about(const ui_shell_t *sh, ui_fb_t *fb) {
    const ui_library_t *lib = sh->lib;
    static const char *const labels[] = {"Songs", "Artists", "Album Artists", "Albums", "Genres"};
    ui_fb_clear(fb, UI_COL_BLACK);
    draw_status_bar(sh, fb);
    ui_font_draw(fb, UI_FONT_20, UI_TEXT_ROW_TEXT_X, UI_LIST_TOP, UI_COL_WHITE, "RenewOS");
    if (!lib) return;
    const uint16_t counts[] = {lib->track_count, lib->artist_count, lib->album_artist_count,
                               lib->album_count, lib->genre_count};
    for (unsigned i = 0; i < sizeof(counts) / sizeof(counts[0]); i++) {
        int y = 85 + (int)i * UI_TEXT_ROW_PITCH;
        char n[6];
        fmt_u32(n, counts[i]);
        ui_font_draw(fb, UI_FONT_16, UI_TEXT_ROW_TEXT_X, y, UI_COL_TEXT_SECONDARY, labels[i]);
        ui_font_draw_right(fb, UI_FONT_16, UI_FB_W - UI_TEXT_ROW_TEXT_X, y, 90, UI_COL_WHITE, n);
    }
}

static void draw_empty(ui_fb_t *fb, const char *title, const char *detail) {
    ui_font_draw_center(fb, UI_FONT_20, UI_FB_W / 2, 102, 286, UI_COL_TEXT_PRIMARY, title);
    ui_font_draw_center(fb, UI_FONT_14, UI_FB_W / 2, 135, 286, UI_COL_TEXT_SECONDARY, detail);
}

static void draw_random_row(ui_fb_t *fb, const char *title, int center_y) {
    draw_symbol(fb, &sf_shuffle, UI_TEXT_ROW_TEXT_X - 2, center_y - (int)sf_shuffle.h / 2,
                UI_COL_TEXT_PRIMARY);
    ui_font_draw(fb, UI_FONT_16, UI_TRACK_TITLE_X, center_y - ui_font_line_height(UI_FONT_16) / 2 - 1,
                 UI_COL_TEXT_PRIMARY, title);
}

static void draw_text_row(const ui_shell_t *sh, const ui_nav_frame_t *f, ui_fb_t *fb,
                          ui_index_t tracks, int idx, int row_y) {
    if (idx == f->selected) {
        ui_fill_rrect(fb, UI_PILL_X, row_y, UI_PILL_W, UI_TEXT_ROW_H,
                      UI_PILL_R, UI_COL_PILL_BG);
    }

    const char *action = random_label(f->screen);
    if (action) {
        if (!idx) {
            draw_random_row(fb, action, row_y + UI_TEXT_ROW_H / 2);
            return;
        }
        --idx;
    }
    int ty = row_y + (UI_TEXT_ROW_H - ui_font_line_height(UI_FONT_16)) / 2 - 1;
    int width = UI_TEXT_ROW_VAL_RX - UI_TEXT_ROW_TEXT_X;
    if (f->screen == UI_SCREEN_SETTINGS) {
        const char *val = settings_value_text(sh, idx);
        int val_w = ui_font_measure(UI_FONT_16, val);
        ui_font_draw_ellipsis(fb, UI_FONT_16, UI_TEXT_ROW_TEXT_X, ty, width - val_w - 10,
                              UI_COL_TEXT_PRIMARY, k_settings_items[idx]);
        ui_font_draw(fb, UI_FONT_16, UI_TEXT_ROW_VAL_RX - val_w, ty,
                     UI_COL_TEXT_SECONDARY, val);
    } else if (tracks.count) {
        const ui_track_t *tr = &sh->lib->tracks[index_at(tracks, idx)];
        if (f->screen == UI_SCREEN_ALBUM_TRACKS) {
            char numbuf[8];
            fmt_track_num(numbuf, tr->track_num);
            int num_w = ui_font_draw(fb, UI_FONT_16, UI_TRACK_NUM_X, ty,
                                     UI_COL_TEXT_SECONDARY, numbuf);
            int title_x = UI_TRACK_NUM_X + num_w + 6;
            if (title_x < UI_TRACK_TITLE_X) title_x = UI_TRACK_TITLE_X;
            ui_font_draw_ellipsis(fb, UI_FONT_16, title_x, ty, UI_TEXT_ROW_VAL_RX - title_x,
                                  UI_COL_TEXT_PRIMARY, tr->title);
        } else {
            /* Match the 16px title baseline. A short artist leaves more
             * room for the song; a long one cannot crowd out its title. */
            int artist_w = ui_font_measure(UI_FONT_14, tr->artist);
            if (artist_w > 96) {
                artist_w = 96;
                ui_font_draw_ellipsis(fb, UI_FONT_14, UI_TEXT_ROW_VAL_RX - artist_w,
                                      ty + 2, artist_w, UI_COL_TEXT_SECONDARY, tr->artist);
            } else {
                ui_font_draw(fb, UI_FONT_14, UI_TEXT_ROW_VAL_RX - artist_w, ty + 2,
                             UI_COL_TEXT_SECONDARY, tr->artist);
            }
            ui_font_draw_ellipsis(fb, UI_FONT_16, UI_TEXT_ROW_TEXT_X, ty,
                                  artist_w ? width - artist_w - 10 : width,
                                  UI_COL_TEXT_PRIMARY, tr->title);
        }
    } else {
        const char *label = "";
        if (f->screen == UI_SCREEN_HOME) label = k_home_items[idx];
        else if (f->screen == UI_SCREEN_MUSIC) label = k_music_items[idx];
        else if (f->screen == UI_SCREEN_ARTISTS) label = sh->lib->artists[idx];
        else if (f->screen == UI_SCREEN_ALBUM_ARTISTS) label = sh->lib->album_artists[idx];
        else if (f->screen == UI_SCREEN_GENRES) label = sh->lib->genres[idx].name;
        else if (f->screen == UI_SCREEN_PLAYLISTS) label = sh->lib->playlists[idx].name;

        ui_font_draw_ellipsis(fb, UI_FONT_16, UI_TEXT_ROW_TEXT_X, ty, width,
                              UI_COL_TEXT_PRIMARY, label);
    }
}

static void render_text_list(const ui_shell_t *sh, const ui_nav_frame_t *f, ui_fb_t *fb) {
    ui_fb_clear(fb, UI_COL_BLACK);
    draw_status_bar(sh, fb);

    int count = screen_item_count(sh, f);
    if (!count) {
        if (f->screen == UI_SCREEN_PLAYLISTS)
            draw_empty(fb, "No Playlists", "Add M3U files to /Playlists.");
        else if (f->screen == UI_SCREEN_PLAYLIST_TRACKS)
            draw_empty(fb, "No Songs", "No playlist entries match this library.");
        else
            draw_empty(fb, "No Music", "Add songs to your library.");
        return;
    }
    ui_index_t tracks = track_list(sh->lib, f);
    int vis = screen_visible_rows(f->screen);
    draw_scrollbar(fb, count, vis, f->scroll);

    for (int i = 0; i < vis; ++i) {
        int idx = f->scroll + i;
        if (idx >= count) break;
        int row_y = UI_LIST_TOP + i * UI_TEXT_ROW_PITCH;
        if (row_y + UI_TEXT_ROW_H > UI_FB_H) break;
        draw_text_row(sh, f, fb, tracks, idx, row_y);
    }
}

static int row_top(const ui_nav_frame_t *f, int row) {
    if (f->screen != UI_SCREEN_ALBUMS)
        return UI_LIST_TOP + (row - f->scroll) * UI_TEXT_ROW_PITCH;
    int y = UI_LIST_TOP + (row - f->scroll) * UI_ALBUM_ROW_PITCH;
    if (!f->scroll && row) y -= UI_ALBUM_ROW_PITCH - UI_TEXT_ROW_PITCH;
    return y;
}

static void draw_album_row(const ui_shell_t *sh, const ui_nav_frame_t *f, ui_fb_t *fb,
                           ui_index_t albums, int nth, int row_y) {
    if (!nth) {
        draw_text_row(sh, f, fb, (ui_index_t){0}, nth, row_y);
        return;
    }
    if (nth == f->selected)
        ui_fill_rrect(fb, UI_PILL_X, row_y, UI_PILL_W, UI_ALBUM_ROW_H,
                      UI_PILL_R, UI_COL_PILL_BG);
    const ui_album_t *alb = &sh->lib->albums[index_at(albums, nth - 1)];
    if (alb->art_pixels) {
        ui_blit_rrect_rgb565(fb, UI_ALBUM_ART_X, row_y + UI_ALBUM_ART_Y_OFF,
                             UI_ALBUM_ART_SIZE, UI_ALBUM_ART_SIZE, UI_ALBUM_ART_R,
                             alb->art_pixels, alb->art_w, alb->art_h);
    } else {
        draw_placeholder_cover(fb, UI_ALBUM_ART_X, row_y + UI_ALBUM_ART_Y_OFF,
                               UI_ALBUM_ART_SIZE, UI_ALBUM_ART_R);
    }

    int text_max_w = UI_TEXT_ROW_VAL_RX - UI_ALBUM_TEXT_X;
    ui_font_draw_ellipsis(fb, UI_FONT_16, UI_ALBUM_TEXT_X, row_y + UI_ALBUM_TITLE_Y_OFF,
                          text_max_w, UI_COL_TEXT_PRIMARY, alb->title);
    ui_font_draw_ellipsis(fb, UI_FONT_14, UI_ALBUM_TEXT_X, row_y + UI_ALBUM_SUB_Y_OFF,
                          text_max_w, UI_COL_TEXT_SECONDARY, alb->album_artist);
}

static void render_albums_list(const ui_shell_t *sh, const ui_nav_frame_t *f, ui_fb_t *fb) {
    ui_fb_clear(fb, UI_COL_BLACK);
    draw_status_bar(sh, fb);

    ui_index_t albums = album_list(sh->lib, f);
    if (!albums.count) {
        draw_empty(fb, "No Albums", "No albums in this list.");
        return;
    }
    int count = albums.count + 1;
    int vis = screen_visible_rows(UI_SCREEN_ALBUMS);
    draw_scrollbar(fb, count, vis, f->scroll);

    for (int i = 0; i < vis; ++i) {
        int nth = f->scroll + i;
        if (nth >= count) break;
        int row_y = row_top(f, nth);
        if (row_y + UI_ALBUM_ROW_H > UI_FB_H) break;
        draw_album_row(sh, f, fb, albums, nth, row_y);
    }
}

static void draw_notice(const ui_shell_t *sh, ui_fb_t *fb) {
    if (!sh->notice) return;
    ui_fill_rrect(fb, 8, 196, 304, 36, 10, UI_COL_PLACEHOLDER);
    ui_font_draw_center(fb, UI_FONT_14, UI_FB_W / 2, 205, 284, UI_COL_WHITE, sh->notice);
}

static void render_now_playing(const ui_shell_t *sh, ui_fb_t *fb) {
    const ui_track_t *tr = (const ui_track_t *)0;
    const ui_album_t *alb = (const ui_album_t *)0;
    if (sh->lib && sh->playback.track_index >= 0 &&
        sh->playback.track_index < (int32_t)sh->lib->track_count) {
        tr = &sh->lib->tracks[sh->playback.track_index];
        if (tr->album_index < sh->lib->album_count) {
            alb = &sh->lib->albums[tr->album_index];
        }
    }

    int has_art = (alb && alb->art_pixels != (const uint16_t *)0);

    if (has_art) {
        ui_draw_blurred_backdrop(fb, alb->art_pixels, alb->art_w, alb->art_h);
    } else {
        ui_fb_clear(fb, UI_COL_BLACK);
    }

    draw_status_bar(sh, fb);

    if (!tr) {
        draw_empty(fb, "Not Playing", "Choose a song from Music or Playlists.");
        draw_notice(sh, fb);
        return;
    }
    int art_y = UI_NP_ART_Y;

    if (has_art) {
        ui_blit_rrect_rgb565(fb, UI_NP_ART_X, art_y, UI_NP_ART_SIZE, UI_NP_ART_SIZE,
                             UI_NP_ART_R, alb->art_pixels, alb->art_w, alb->art_h);
    } else {
        draw_placeholder_cover(fb, UI_NP_ART_X, art_y, UI_NP_ART_SIZE, UI_NP_ART_R);
    }

    /* Center the whole credit block. Six lines still leave the badge above
     * the independently refreshed transport strip. */
    int title_lines = ui_font_wrap_lines(UI_FONT_20, UI_NP_TEXT_W, tr->title);
    int artist_lines = ui_font_wrap_lines(UI_FONT_16, UI_NP_TEXT_W, tr->artist);
    int title_h = title_lines * (ui_font_line_height(UI_FONT_20) - 1);
    int artist_h = artist_lines * (ui_font_line_height(UI_FONT_16) - 1);
    int y = 100 - (title_h + artist_h + 6) / 2;
    ui_font_draw_wrapped(fb, UI_FONT_20, UI_NP_TEXT_X, y, UI_NP_TEXT_W, -1,
                         UI_COL_TEXT_PRIMARY, tr->title);
    y += title_h + 6;
    uint16_t sub_col = has_art ? UI_RGB565(0xC8, 0xC8, 0xC8) : UI_COL_TEXT_SECONDARY;
    ui_font_draw_wrapped(fb, UI_FONT_16, UI_NP_TEXT_X, y, UI_NP_TEXT_W, -1, sub_col, tr->artist);
    if (tr->lossless) {
        int badge_y = y + artist_h + 5;
        if (badge_y < UI_NP_LOSSLESS_Y) badge_y = UI_NP_LOSSLESS_Y;
        draw_lossless_badge(fb, UI_NP_LOSSLESS_X, badge_y, has_art);
    }

    if (sh->progress_bg && fb->w == UI_FB_W && fb->h == UI_FB_H) {
        const uint16_t *src = fb->pixels + UI_PROGRESS_TOP * UI_FB_W;
        __builtin_memcpy(sh->progress_bg, src,
                         (UI_FB_H - UI_PROGRESS_TOP) * UI_FB_W * sizeof(*src));
    }
    ui_draw_progress(sh, fb);
}

void ui_draw_progress(const ui_shell_t *sh, ui_fb_t *fb) {
    if (!sh->lib || sh->playback.track_index < 0 ||
        sh->playback.track_index >= sh->lib->track_count) {
        draw_notice(sh, fb);
        return;
    }
    const ui_track_t *tr = &sh->lib->tracks[sh->playback.track_index];
    int has_art = tr->album_index < sh->lib->album_count &&
                  sh->lib->albums[tr->album_index].art_pixels;

    /* Progress bar 288x4 r=2 at (16, 198) */
    uint16_t prog_bg = has_art ? UI_COL_PROG_BG_BLUR : UI_COL_PROG_BG_DARK;
    ui_fill_rrect(fb, UI_NP_PROG_X, UI_NP_PROG_Y, UI_NP_PROG_W, UI_NP_PROG_H,
                  UI_NP_PROG_R, prog_bg);

    int volume = sh->playback.overlay == UI_OVERLAY_VOLUME;
    uint32_t dur = volume ? 100u : tr->duration_sec;
    uint32_t elap = volume ? sh->playback.volume_pct : sh->playback.elapsed_sec;
    if (dur && elap > dur) elap = dur;
    int fill_w = dur ? (int)((elap * (uint32_t)UI_NP_PROG_W) / dur) : 0;
    if (fill_w > 0) {
        if (fill_w < 4) fill_w = 4;
        ui_fill_rrect(fb, UI_NP_PROG_X, UI_NP_PROG_Y, fill_w, UI_NP_PROG_H,
                      UI_NP_PROG_R, UI_COL_PROG_FILL);
    }

    /* Timestamps at y=209: elapsed left at x=17, remaining right at x=303 */
    char t_elap[16];
    char t_rem[16];
    uint16_t time_col = has_art ? UI_RGB565(0xD8, 0xD8, 0xD8) : UI_COL_TEXT_SECONDARY;
    if (volume) {
        int p = fmt_u32(t_rem, elap);
        t_rem[p++] = '%';
        t_rem[p] = '\0';
        ui_font_draw(fb, UI_FONT_12, UI_NP_TIME_LX, UI_NP_TIME_Y, time_col, "Volume");
    } else {
        fmt_time(t_elap, elap, 0);
        ui_font_draw(fb, UI_FONT_12, UI_NP_TIME_LX, UI_NP_TIME_Y, time_col, t_elap);
        if (sh->playback.overlay == UI_OVERLAY_SEEK) {
            ui_fill_rrect(fb, UI_NP_PROG_X + fill_w - 4, UI_NP_PROG_Y - 2, 8, 8, 4, UI_COL_WHITE);
            ui_font_draw_center(fb, UI_FONT_12, UI_FB_W / 2, UI_NP_TIME_Y, 80, UI_COL_WHITE, "Seek");
        }
        if (dur) fmt_time(t_rem, dur - elap, 1);
    }
    if (dur) ui_font_draw_right(fb, UI_FONT_12, UI_NP_TIME_RX, UI_NP_TIME_Y, 80, time_col, t_rem);
    draw_notice(sh, fb);
}

/* Return the outer edge: deeper cards are only visible beyond it. */
static int draw_cf_card(ui_fb_t *fb, const ui_album_t *alb, int32_t rel_q8,
                        int clip_left, int clip_right) {
    int32_t a = rel_q8 < 0 ? -rel_q8 : rel_q8;
    int refl_max_y = UI_CF_TITLE_Y - 1;

    /* Center front-facing card when settled within ~0.03 step of center */
    if (a <= 8) {
        int x0 = UI_CF_CENTER_X + (int)((rel_q8 * 71) / 256);
        if (alb->art_pixels) {
            ui_blit_rrect_rgb565(fb, x0, UI_CF_CENTER_Y,
                                 UI_CF_CENTER_SIZE, UI_CF_CENTER_SIZE, UI_CF_CENTER_R,
                                 alb->art_pixels, alb->art_w, alb->art_h);
        } else {
            draw_placeholder_cover(fb, x0, UI_CF_CENTER_Y,
                                   UI_CF_CENTER_SIZE, UI_CF_CENTER_R);
        }
        ui_blit_cover_reflection_flat(fb, x0, UI_CF_CENTER_Y,
                                      UI_CF_CENTER_SIZE, UI_CF_CENTER_SIZE,
                                      UI_CF_REFL_H, refl_max_y);
        return x0;
    }

    int dir = (rel_q8 < 0) ? -1 : 1;
    int cx, w, h_inner, h_outer, shade;

    if (a <= 256) {
        /* Smooth continuous glide & inward rotation between center (0) and first stack card (±1) */
        int32_t t = a;
        cx = (UI_FB_W / 2) + dir * (int)((71 * t) / 256);
        w = UI_CF_CENTER_SIZE - (int)(((UI_CF_CENTER_SIZE - 54) * t) / 256);
        h_inner = UI_CF_CENTER_SIZE - (int)(((UI_CF_CENTER_SIZE - 96) * t) / 256);
        h_outer = UI_CF_CENTER_SIZE - (int)(((UI_CF_CENTER_SIZE - 116) * t) / 256);
        shade = 255 - (int)(((255 - 225) * t) / 256);
    } else {
        /* Tight overlapping 5-card floating stack receding into the wings */
        int32_t d = a - 256;
        cx = (UI_FB_W / 2) + dir * (71 + (int)((d * 16) / 256));
        w = 54;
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
                                   alb->art_pixels, alb->art_w, alb->art_h);
    return dir < 0 ? x0 : x1;
}

static void render_deck(const ui_shell_t *sh, ui_fb_t *fb) {
    int count = sh->lib->album_count;
    int32_t anim_q8 = sh->cf_anim_q8;
    int center = (anim_q8 + 128) / 256;
    if (center < 0) center = 0;
    if (center >= count) center = count - 1;

    /* Each wing recedes by 16px per album. Draw only the exposed slice
     * instead of projecting all 54px of every card. The two gliding
     * cards can cross at their tips, so keep the front card on top. */
    int left = fb->w, right = 0;
    for (int step = 1; step <= 5; ++step) {
        int li = center - step, ri = center + step;
        if (li >= 0 && left > 0)
            left = draw_cf_card(fb, &sh->lib->albums[li], li * 256 - anim_q8, 0, left);
        if (ri < count && right < fb->w)
            right = draw_cf_card(fb, &sh->lib->albums[ri], ri * 256 - anim_q8, right, fb->w);
    }
    draw_cf_card(fb, &sh->lib->albums[center], center * 256 - anim_q8, 0, fb->w);
}

static void render_cover_flow(const ui_shell_t *sh, const ui_nav_frame_t *f, ui_fb_t *fb) {
    ui_fb_clear(fb, UI_COL_BLACK);
    draw_status_bar(sh, fb);

    if (!sh->lib || sh->lib->album_count == 0u) {
        draw_empty(fb, "No Albums", "Add songs to your library.");
        return;
    }

    int count = (int)sh->lib->album_count;
    int sel = f->selected;
    if (sel < 0) sel = 0;
    if (sel >= count) sel = count - 1;

    render_deck(sh, fb);

    /* Centered Album + Artist caption on pure #000000 below mirror floor */
    const ui_album_t *cur = &sh->lib->albums[sel];
    ui_font_draw_center(fb, UI_FONT_16, UI_FB_W / 2, UI_CF_TITLE_Y, 280,
                        UI_COL_TEXT_PRIMARY, cur->title);
    ui_font_draw_center(fb, UI_FONT_14, UI_FB_W / 2, UI_CF_ARTIST_Y, 280,
                        UI_COL_TEXT_SECONDARY, cur->album_artist);
}

int ui_shell_redraw_selection(const ui_shell_t *sh, ui_fb_t *fb, int old,
                              int old_scroll, int *y, int *height) {
    const ui_nav_frame_t *f = &sh->stack[sh->depth - 1];
    int albums = f->screen == UI_SCREEN_ALBUMS;
    int visible = screen_visible_rows(f->screen);
    int shift = f->scroll - old_scroll;
    if (sh->notice || f->screen == UI_SCREEN_COVER_FLOW || f->screen == UI_SCREEN_QUEUE ||
        f->screen == UI_SCREEN_ACTIONS || f->screen == UI_SCREEN_INSERT ||
        (albums && shift && (!old_scroll || !f->scroll)) ||
        shift < -1 || shift > 1 || old < f->scroll || old >= f->scroll + visible)
        return 0;
    int pitch = albums ? UI_ALBUM_ROW_PITCH : UI_TEXT_ROW_PITCH;
    int h = albums ? UI_ALBUM_ROW_H : UI_TEXT_ROW_H;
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
        ui_fill_rect(fb, UI_SCROLL_X, *y, UI_SCROLL_W, *height, UI_COL_BLACK);
        draw_scrollbar(fb, screen_item_count(sh, f), visible, f->scroll);
    } else {
        *y = row_top(f, low);
        *height = row_top(f, high) + h - *y;
    }
    ui_index_t items = albums ? album_list(sh->lib, f) : track_list(sh->lib, f);
    for (int i = 0; i < 2; i++) {
        int idx = i ? f->selected : old;
        int top = row_top(f, idx);
        ui_fill_rect(fb, 0, top, UI_SCROLL_X, albums && !idx ? UI_TEXT_ROW_H : h, UI_COL_BLACK);
        if (albums) draw_album_row(sh, f, fb, items, idx, top);
        else draw_text_row(sh, f, fb, items, idx, top);
    }
    return 1;
}

void ui_shell_redraw_deck(const ui_shell_t *sh, ui_fb_t *fb) {
    ui_fill_rect(fb, 0, UI_STATUS_H, UI_FB_W, UI_CF_TITLE_Y - UI_STATUS_H, UI_COL_BLACK);
    render_deck(sh, fb);
}

static void render_queue(const ui_shell_t *sh, const ui_nav_frame_t *f, ui_fb_t *fb) {
    static const char *const choose[] = {"Add to Playlist", "Queue", "View Queue"};
    static const char *const edit[] = {"Play", "Remove"};
    static const char *const add[] = {"Insert", "Insert Next", "Insert Last",
                                      "Insert Shuffled", "Replace"};
    static const char *const once[] = {"Queue", "Queue Next", "Queue Last",
                                       "Queue Shuffled", "Queue Replace"};
    int viewing = f->screen == UI_SCREEN_QUEUE;
    int editing = f->screen == UI_SCREEN_ACTIONS && f->context_idx == UI_SCREEN_QUEUE;
    const char *const *labels = editing ? edit : f->screen == UI_SCREEN_ACTIONS ? choose :
                                f->context_idx == 1 ? once : add;
    ui_fb_clear(fb, UI_COL_BLACK);
    draw_status_bar(sh, fb);
    int count = screen_item_count(sh, f);
    if (!count) {
        draw_empty(fb, "Queue Empty", "Hold Center on a song or album.");
        return;
    }
    int visible = screen_visible_rows(f->screen);
    draw_scrollbar(fb, count, visible, f->scroll);
    int offset = (UI_TEXT_ROW_H - ui_font_line_height(UI_FONT_16)) / 2;
    for (int i = f->scroll; i < count && i < f->scroll + visible; ++i) {
        int y = UI_LIST_TOP + (i - f->scroll) * UI_TEXT_ROW_PITCH;
        if (i == f->selected)
            ui_fill_rrect(fb, UI_PILL_X, y, UI_PILL_W, UI_TEXT_ROW_H, UI_PILL_R, UI_COL_PILL_BG);
        if (viewing) {
            int id = index_at(sh->queue, i);
            const char *title = id >= 0 && id < sh->lib->track_count ?
                                sh->lib->tracks[id].title : "Unavailable";
            char n[12];
            fmt_u32(n, (unsigned)i + 1);
            if ((unsigned)i == sh->current)
                draw_symbol(fb, &sf_dot, 21, y + 10, UI_COL_WHITE);
            ui_font_draw_right(fb, UI_FONT_12, 66, y + offset + 2, 38, UI_COL_TEXT_SECONDARY, n);
            ui_font_draw_ellipsis(fb, UI_FONT_16, 74, y + offset, 202, UI_COL_WHITE, title);
        } else {
            ui_font_draw(fb, UI_FONT_16, UI_TEXT_ROW_TEXT_X, y + offset, UI_COL_WHITE, labels[i]);
        }
    }
}

void ui_shell_render(const ui_shell_t *sh, ui_fb_t *fb) {
    if (!sh || !fb || !fb->pixels) return;
    const ui_nav_frame_t *top = &sh->stack[sh->depth - 1];

    switch (top->screen) {
        case UI_SCREEN_QUEUE:
        case UI_SCREEN_ACTIONS:
        case UI_SCREEN_INSERT:
            render_queue(sh, top, fb);
            break;

        case UI_SCREEN_HOME:
        case UI_SCREEN_MUSIC:
        case UI_SCREEN_SETTINGS:
        case UI_SCREEN_ARTISTS:
        case UI_SCREEN_ALBUM_ARTISTS:
        case UI_SCREEN_ALBUM_TRACKS:
        case UI_SCREEN_SONGS:
        case UI_SCREEN_GENRES:
        case UI_SCREEN_GENRE_TRACKS:
        case UI_SCREEN_PLAYLISTS:
        case UI_SCREEN_PLAYLIST_TRACKS:
            render_text_list(sh, top, fb);
            break;

        case UI_SCREEN_ABOUT:
            render_about(sh, fb);
            break;

        case UI_SCREEN_ALBUMS:
            render_albums_list(sh, top, fb);
            break;

        case UI_SCREEN_NOW_PLAYING:
            render_now_playing(sh, fb);
            return;

        case UI_SCREEN_COVER_FLOW:
            render_cover_flow(sh, top, fb);
            break;
    }
    draw_notice(sh, fb);
}
