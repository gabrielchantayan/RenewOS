/* SPDX-License-Identifier: GPL-3.0-only */

/*
 * RenewOS RepriseOS HAL Extension (id = "renewos-v2", api = "2.16")
 *
 * Launches the owned 320x240 RGB565 UI shell after the main layout is published with
 * zero hooks into Apple's View/MenuList/RowBank/Scroller classes. Large runtime
 * buffers (320x240 RGB565 BMap, art_worker LRU caches, RDB1 library blob and
 * lightweight bridge tables) are dynamically allocated via rv_alloc() on screen
 * open and released via rv_free() on close/unload to keep idle memory near zero.
 */

#include "osos-2.0.5.h"
#include "rv_api.h"
#include "rv_canvas.h"
#include "rv_libc.h"
#include "rv_media.h"
#include "rv_menus.h"
#include "rv_playback_log.h"
#include "rv_sites.h"
#include "rv_ui.h"

#include "art_worker.h"
#include "boot_diag.h"
#include "osos_veneers.h"
#include "renew_db.h"
#include "ui_draw.h"
#include "ui_shell.h"
#include "browse.h"
#include "catalog.h"
#include "player.h"

_Static_assert(RV_CANVAS_BMAP_PITCH(UI_FB_W) == UI_FB_W,
               "BMap pixel pitch must match UI_FB_W for direct 1:1 rendering");

#define PROGRESS_BYTES (UI_FB_W * (UI_FB_H - UI_PROGRESS_TOP) * sizeof(uint16_t))
#define RENEW_TICK_IDLE_MS        200u
#define RENEW_ART_SETTLE_US       90000u
#define RENEW_TICK_ANIM_MS        33u
#define RENEW_BATTERY_STEPS       22
#define RENEW_WHEEL_CLAMP         8

rv_extension_handle g_self;

/* Lightweight static control state (all large buffers live on rv_alloc heap). */
static void              *g_bmap;
static uint16_t          *g_fb_pixels;
static struct art_worker *g_art_worker;

static uint8_t           *g_db_blob;
static uint32_t           g_db_blob_size;
static struct rdb         g_db;
static uint8_t            g_db_mounted;

static const char       **g_artists;
static const char       **g_album_artists;
static ui_album_t        *g_albums;
static ui_track_t        *g_tracks;

static ui_library_t       g_lib;
static ui_shell_t         g_shell;
static struct rv_timer   *g_timer;
static uint32_t           g_timer_period_ms;

static struct renew_boot_ring g_boot_ring;
static uint32_t               g_boot_seq;
static uint32_t           g_status_at, g_overlay_at, g_notice_at;
static uint8_t            g_open, g_frame_ready, g_center_down;
static uint32_t           g_moved_at;
static uint16_t          *g_queue;
static unsigned           g_queue_capacity;
static uint8_t            g_idle_suspended;
static struct rv_timer   *g_launch;

enum { KEY_CLASSIC = 1, KEY_MODES };

static void free_library_state(void)
{
    player_close();
    browse_close();
    if (g_queue) {
        rv_free(g_self, g_queue);
        g_queue = NULL;
        g_queue_capacity = 0;
    }
    if (g_tracks) {
        rv_free(g_self, g_tracks);
        g_tracks = NULL;
    }
    if (g_albums) {
        rv_free(g_self, g_albums);
        g_albums = NULL;
    }
    if (g_album_artists) {
        rv_free(g_self, g_album_artists);
        g_album_artists = NULL;
    }
    if (g_artists) {
        rv_free(g_self, g_artists);
        g_artists = NULL;
    }
    if (g_db_blob) {
        rv_free(g_self, g_db_blob);
        g_db_blob = NULL;
    }
    g_db_blob_size = 0u;
    g_db_mounted = 0u;
    memset(&g_db, 0, sizeof(g_db));
    memset(&g_lib, 0, sizeof(g_lib));
}

static void release_resources(void)
{
    if (g_idle_suspended && NowPlayingModel_Instance &&
        RV_FIELD(NowPlayingModel_Instance, NowPlayingModel_idle_timer, void *))
        NowPlayingModel_RestartIdleTimer(NowPlayingModel_Instance);
    g_idle_suspended = 0;
    g_open = 0u;
    g_center_down = 0;
    g_moved_at = 0;
    g_frame_ready = 0u;
    g_timer_period_ms = 0u;

    if (g_self) {
        rv_timer_cancel(g_self, &g_timer);
        if (g_shell.progress_bg) {
            rv_free(g_self, g_shell.progress_bg);
            g_shell.progress_bg = NULL;
        }
        free_library_state();
        if (g_art_worker) {
            rv_free(g_self, g_art_worker);
            g_art_worker = NULL;
        }
        if (g_bmap) {
            rv_free(g_self, g_bmap);
            g_bmap = NULL;
            g_fb_pixels = NULL;
        }
    }
}

/* UI indices are in album order, not native record or on-disk track order. */
static void load_library_db(void)
{
    if (!renew_catalog_load(g_self, &g_db, &g_db_blob, &g_db_blob_size))
        return;
    uint32_t ar_cnt = g_db.artist_count > 0xFFFFu ? 0xFFFFu : g_db.artist_count;
    uint32_t aa_cnt = g_db.album_artist_count > 0xFFFFu ? 0xFFFFu : g_db.album_artist_count;
    uint32_t al_cnt = g_db.album_count > 0xFFFFu ? 0xFFFFu : g_db.album_count;
    uint32_t tr_cnt = g_db.track_count > 0xFFFFu ? 0xFFFFu : g_db.track_count;

    if (ar_cnt > 0u) {
        g_artists = rv_alloc(g_self, ar_cnt * (uint32_t)sizeof(*g_artists));
        if (!g_artists) {
            free_library_state();
            return;
        }
        for (uint32_t i = 0; i < ar_cnt; i++)
            g_artists[i] = rdb_str(&g_db, g_db.artists[i].name_off);
    }

    if (aa_cnt > 0u) {
        g_album_artists = rv_alloc(g_self, aa_cnt * (uint32_t)sizeof(*g_album_artists));
        if (!g_album_artists) {
            free_library_state();
            return;
        }
        for (uint32_t i = 0; i < aa_cnt; i++)
            g_album_artists[i] = rdb_str(&g_db, g_db.album_artists[i].name_off);
    }

    if (al_cnt > 0u) {
        g_albums = rv_alloc(g_self, al_cnt * (uint32_t)sizeof(*g_albums));
        if (!g_albums) {
            free_library_state();
            return;
        }
        for (uint32_t i = 0; i < al_cnt; i++) {
            const struct rdb_album *al = &g_db.albums[i];
            const char *aa_name = "";
            if (al->album_artist_id < g_db.album_artist_count)
                aa_name = rdb_str(&g_db, g_db.album_artists[al->album_artist_id].name_off);
            uint32_t first = al->first_track_idx < tr_cnt ? al->first_track_idx : 0u;
            uint32_t count = al->track_count;
            if (first + count > tr_cnt)
                count = (first < tr_cnt) ? (tr_cnt - first) : 0u;

            g_albums[i].title = rdb_str(&g_db, al->name_off);
            g_albums[i].album_artist = aa_name;
            g_albums[i].year = al->year;
            g_albums[i].art_pixels = NULL;
            g_albums[i].art_w = 0u;
            g_albums[i].art_h = 0u;
            g_albums[i].first_track = (uint16_t)first;
            g_albums[i].track_count = (uint16_t)count;
        }
    }

    if (tr_cnt > 0u) {
        g_tracks = rv_alloc(g_self, tr_cnt * (uint32_t)sizeof(*g_tracks));
        if (!g_tracks) {
            free_library_state();
            return;
        }
        for (uint32_t i = 0; i < tr_cnt; i++) {
            uint32_t tid = g_db.album_tracks[i];
            const struct rdb_track *tr = rdb_get_track(&g_db, tid);
            if (!tr)
                continue;
            g_tracks[i].title = rdb_str(&g_db, tr->title_off);
            g_tracks[i].artist = rdb_str(&g_db, tr->artist_off);
            g_tracks[i].album = rdb_str(&g_db, tr->album_off);
            g_tracks[i].album_artist = rdb_str(&g_db, tr->album_artist_off);
            g_tracks[i].album_index = (uint16_t)(tr->album_id < al_cnt ? tr->album_id : 0u);
            g_tracks[i].track_num = tr->track_number;
            g_tracks[i].duration_sec = tr->duration_ms / 1000u;
            g_tracks[i].lossless = (uint8_t)((tr->flags & RDB_TRACK_FLAG_LOSSLESS) != 0u);
        }
    }

    g_lib.artists = g_artists;
    g_lib.artist_count = (uint16_t)ar_cnt;
    g_lib.album_artists = g_album_artists;
    g_lib.album_artist_count = (uint16_t)aa_cnt;
    g_lib.albums = g_albums;
    g_lib.album_count = (uint16_t)al_cnt;
    g_lib.tracks = g_tracks;
    g_lib.track_count = (uint16_t)tr_cnt;
    g_db_mounted = 1u;
    browse_open(g_self, &g_db, &g_lib);
    player_open(&g_db);
}

static enum art_decode_result decode_album_art(void *ctx,
                                               uint32_t album_id,
                                               enum art_slot_kind kind,
                                               uint16_t *out_pixels,
                                               uint16_t width,
                                               uint16_t height)
{
    if (ui_shell_screen(&g_shell) == UI_SCREEN_COVER_FLOW) {
        int offset = (int)album_id - ui_shell_selected(&g_shell);
        *(int *)ctx = offset >= -5 && offset <= 5;
    }
    return renew_catalog_art(g_self, &g_db, album_id, kind, out_pixels, width, height);
}

static void sync_single_album_art(uint32_t album_id, int prefer_np, int enqueue)
{
    if (!g_art_worker || !g_albums || album_id >= g_lib.album_count)
        return;

    const uint16_t *px = NULL;
    uint16_t w = 0u, h = 0u;

    px = art_worker_lookup_np(g_art_worker, album_id);
    if (px) {
        w = ART_NP_W;
        h = ART_NP_H;
    } else {
        px = art_worker_lookup_thumb(g_art_worker, album_id);
        if (px) {
            w = ART_THUMB_W;
            h = ART_THUMB_H;
        }
        if (enqueue) {
            if (prefer_np)
                art_worker_request_np(g_art_worker, album_id, NULL);
            else if (!px)
                art_worker_request_thumb(g_art_worker, album_id, NULL);
        }
    }
    g_albums[album_id].art_pixels = px;
    g_albums[album_id].art_w = w;
    g_albums[album_id].art_h = h;
}

/* Ensure visible album pointers match current LRU cache slots (never stale). */
static void sync_visible_art(int enqueue)
{
    if (!g_art_worker || !g_albums || g_lib.album_count == 0u || g_shell.depth <= 0)
        return;

    const ui_nav_frame_t *top = &g_shell.stack[g_shell.depth - 1];
    switch (top->screen) {
    case UI_SCREEN_NOW_PLAYING:
        if (g_shell.playback.track_index >= 0 &&
            g_shell.playback.track_index < (int32_t)g_lib.track_count) {
            uint32_t alb_id = g_tracks[g_shell.playback.track_index].album_index;
            sync_single_album_art(alb_id, 1, enqueue);
        }
        break;

    case UI_SCREEN_ALBUMS: {
        for (int row = top->scroll; row < top->scroll + 4; ++row) {
            int album = ui_visible_album(&g_shell, row);
            if (album < 0)
                continue;
            sync_single_album_art((uint32_t)album, 0, enqueue);
        }
        break;
    }

    case UI_SCREEN_COVER_FLOW: {
        int sel = enqueue ? top->selected : (g_shell.cf_anim_q8 + 128) / 256;
        if (sel < 0)
            sel = 0;
        if (sel >= (int)g_lib.album_count)
            sel = (int)g_lib.album_count - 1;
        sync_single_album_art((uint32_t)sel, 1, enqueue);
        for (int d = 1; d <= 5; d++) {
            if (sel >= d)
                sync_single_album_art((uint32_t)(sel - d), 0, enqueue);
            if (sel + d < (int)g_lib.album_count)
                sync_single_album_art((uint32_t)(sel + d), 0, enqueue);
        }
        /* Fetch visible covers first. Fill the remaining LRU with neighboring
         * thumbnails while stationary, without painting off-screen loads. */
        if (enqueue) {
            for (int d = 6; d < (int)ART_THUMB_SLOTS / 2; ++d) {
                if (sel >= d && g_db.albums[sel - d].art_kind == RDB_ART_CACHE)
                    art_worker_request_thumb(g_art_worker, sel - d, NULL);
                if (sel + d < g_lib.album_count && g_db.albums[sel + d].art_kind == RDB_ART_CACHE)
                    art_worker_request_thumb(g_art_worker, sel + d, NULL);
            }
        }
        break;
    }

    default:
        break;
    }
}

static void sync_live_status(uint32_t now)
{
    player_sync(&g_shell.playback, &g_shell.status);
    if (now - g_status_at >= 1000000u) {
        g_status_at = now;
        /* OSOS restarts this timer on input. Its expiry pushes the native
         * Now Playing controller over the canvas (081eedf4). Leave the
         * separate power and backlight timers alone. */
        void *model = NowPlayingModel_Instance;
        void *idle = model ? RV_FIELD(model, NowPlayingModel_idle_timer, void *) : NULL;
        if (idle && Timer_IsRunning(idle)) {
            Timer_Stop(idle);
            g_idle_suspended = 1;
        }
        int gauge = GameSystem_GetBatteryLevel();
        if (gauge >= 0 && gauge <= RENEW_BATTERY_STEPS)
            g_shell.status.battery_pct = (uint8_t)((gauge * 100) / RENEW_BATTERY_STEPS);

        uint8_t dt[16] __attribute__((aligned(4)));
        memset(dt, 0xFF, sizeof(dt));
        (void)RTC_ReadDateTime((struct DateTime *)dt);
        uint8_t hr24 = dt[DateTime_hour];
        uint8_t min = dt[DateTime_minute];
        if (hr24 < 24u && min < 60u) {
            uint8_t hr12 = (uint8_t)(hr24 % 12u);
            g_shell.status.hour_12 = (hr12 == 0u) ? 12u : hr12;
            g_shell.status.minute = min;
        }
    }
}

static void flush_boot_ring(void)
{
    uint8_t sector[RENEW_BOOT_SECTOR_SIZE];
    if (!renew_boot_ring_serialize(&g_boot_ring, sector))
        return;

    (void)rv_file_delete(g_self, "boot_ring.bin");
    struct rv_file *f = NULL;
    if (rv_file_open(g_self, "boot_ring.bin", RV_FILE_WRITE, &f) == RV_OK && f) {
        (void)rv_file_write(g_self, f, sector, sizeof(sector));
        rv_file_close(g_self, f);
    }
}

static void on_tick(void *arg);

static void set_timer_period(uint32_t period_ms)
{
    if (!g_open || !g_self || g_timer_period_ms == period_ms)
        return;
    rv_timer_cancel(g_self, &g_timer);
    g_timer = rv_timer_start(g_self, period_ms, 1, on_tick, NULL);
    g_timer_period_ms = g_timer ? period_ms : 0u;
}

/* The two canvas callbacks are not ordered. Both must see the same frame,
 * even if only one of the regions was invalidated on the last pass. */
static void redraw(void)
{
    g_frame_ready = 0;
    rv_ui_invalidate(g_self, NULL);
}

static void notice(const char *text)
{
    g_shell.notice = text;
    g_notice_at = Clock_GetMicroseconds();
    redraw();
}

static void redraw_progress(void)
{
    if (!g_frame_ready || !g_shell.progress_bg || g_shell.playback.track_index < 0) {
        redraw();
        return;
    }
    ui_fb_t fb = {g_fb_pixels, UI_FB_W, UI_FB_H};
    memcpy(g_fb_pixels + UI_FB_W * UI_PROGRESS_TOP, g_shell.progress_bg, PROGRESS_BYTES);
    ui_draw_progress(&g_shell, &fb);
    /* rv_ui_invalidate's subrect is relative to the lower canvas view. */
    const struct rv_rect area = {0, UI_PROGRESS_TOP - 20, UI_FB_W, UI_FB_H - UI_PROGRESS_TOP};
    rv_ui_invalidate(g_self, &area);
}

static void invalidate_band(int y, int height)
{
    const struct rv_rect area = {0, y - 20, UI_FB_W, height};
    rv_ui_invalidate(g_self, &area);
}

/* A full invalidate also wakes the native title strip and the parent
 * layout. Scrolling cannot change anything above the first row. */
static void redraw_body(void)
{
    g_frame_ready = 0;
    invalidate_band(UI_LIST_TOP, UI_FB_H - UI_LIST_TOP);
}

/* No pointers into the OSOS list survive the mutex. Keep a compact copy
 * only for display and identify duplicates by position, not by track. */
static int update_queue(int focus, int force)
{
    unsigned current;
    int count = player_queue_read(NULL, 0, &current);
    if (count < 0) return -1;
    if (!force && (unsigned)count == g_shell.queue.count && current == g_shell.current)
        return 0;
    if ((unsigned)count > g_queue_capacity) {
        uint16_t *rows = rv_alloc(g_self, count * sizeof(*rows));
        if (!rows) return -1;
        if (g_queue) rv_free(g_self, g_queue);
        g_queue = rows;
        g_queue_capacity = count;
    }
    if (count) {
        count = player_queue_read(g_queue, g_queue_capacity, &current);
        if (count < 0 || (unsigned)count > g_queue_capacity) {
            ui_shell_set_queue(&g_shell, NULL, 0, UINT32_MAX, 0);
            return -1;
        }
    }
    ui_shell_set_queue(&g_shell, g_queue, count, current, focus);
    return 1;
}

static void refresh_player(uint32_t now)
{
    ui_playback_t before = g_shell.playback;
    ui_status_t status = g_shell.status;
    sync_live_status(now);
    int changed = before.track_index != g_shell.playback.track_index;
    if (changed || (g_shell.playback.overlay && now - g_overlay_at >= 2500000u))
        g_shell.playback.overlay = UI_OVERLAY_NONE;
    int expired = g_shell.notice && now - g_notice_at >= 2500000u;
    if (expired)
        g_shell.notice = NULL;
    int np = ui_shell_screen(&g_shell) == UI_SCREEN_NOW_PLAYING;
    if (changed && np) {
        if (g_art_worker)
            art_worker_bump_np_gen(g_art_worker);
        sync_visible_art(1);
    }
    int queue_change = ui_shell_screen(&g_shell) == UI_SCREEN_QUEUE && update_queue(0, 0) > 0;
    if (expired || queue_change || memcmp(&status, &g_shell.status, sizeof status) || (changed && np))
        redraw();
    else if (np && (before.elapsed_sec != g_shell.playback.elapsed_sec ||
                    before.overlay != g_shell.playback.overlay ||
                    before.volume_pct != g_shell.playback.volume_pct))
        redraw_progress();
}

static void on_tick(void *arg)
{
    (void)arg;
    if (!g_open)
        return;
    uint32_t now = Clock_GetMicroseconds();
    int animating = ui_shell_tick(&g_shell);
    /* Decoding and file I/O run on the event task. Do not let a thumbnail
     * stall the next wheel event or an animation frame. */
    int moving = g_moved_at && now - g_moved_at < RENEW_ART_SETTLE_US;
    if (!moving) g_moved_at = 0;
    int pending = g_art_worker && g_art_worker->queue_count;
    int art = 0;
    if (!animating && !moving && pending) {
        uint32_t before = g_art_worker->stats.decoded_ok;
        int visible = 1;
        art_worker_step(g_art_worker, decode_album_art, &visible);
        art = visible && before != g_art_worker->stats.decoded_ok;
    }
    /* A pending draw already includes the latest animation time. */
    if ((animating || art) && g_frame_ready) {
        if (!g_shell.notice && ui_shell_screen(&g_shell) == UI_SCREEN_COVER_FLOW) {
            sync_visible_art(0);
            ui_fb_t fb = {g_fb_pixels, UI_FB_W, UI_FB_H};
            ui_shell_redraw_deck(&g_shell, &fb);
            invalidate_band(UI_STATUS_H, UI_CF_TITLE_Y - UI_STATUS_H);
        } else if (ui_shell_screen(&g_shell) == UI_SCREEN_ALBUMS) {
            redraw_body();
        } else {
            redraw();
        }
    } else if (!animating && !pending && !moving) {
        set_timer_period(RENEW_TICK_IDLE_MS);
    }
    if ((!animating && !moving && !pending) || now - g_status_at >= 1000000u)
        refresh_player(now);
}

static const uint32_t backlights[] = {
    0x6032, 0x6033, 0x6034, 0x6035, 0x603a, 0x6036, 0x6037, 0x6038
};
_Static_assert(UI_BACKLIGHT_COUNT == RV_COUNT(backlights), "native backlight options");
_Static_assert(UI_EQ_COUNT == EQ_PresetCount, "native EQ options");

/* OSOS 2.0.5: SettingsModel's backlight getter at 081e21b8 reads
 * service 6000, property 6031. PowerController maps those values at 0819b44c. */
enum { PREF_BACKLIGHT = 0x6031 };

static RV_ARM uint32_t preference(void *prefs, uint32_t key)
{
    typedef uint32_t (*get_fn)(void *, uint32_t, uint32_t);
    uint32_t value = RV_METHOD(prefs, Preferences_get_method, get_fn)(prefs, key, Service_Preferences);
    __asm__ volatile("" ::: "memory");
    return value;
}

static RV_ARM void set_preference(void *prefs, uint32_t key, uint32_t value)
{
    typedef void (*set_fn)(void *, uint32_t, uint32_t, uint32_t);
    RV_METHOD(prefs, Preferences_set_method, set_fn)(prefs, key, Service_Preferences, value);
    __asm__ volatile("" ::: "memory");
}

/* Match the native Settings model at 0x081674d0. EQ is a typed Ui32,
 * unlike the scalar Clicker and Backlight preferences. */
static RV_ARM uint32_t eq_index(void *prefs)
{
    typedef uint32_t (*get_fn)(void *, uint32_t, uint32_t, uint32_t);
    uint32_t value = RV_METHOD(prefs, Preferences_get_typed_method, get_fn)(
        prefs, Preference_EQMenuIndex, Service_Preferences, PreferenceType_Uint32);
    __asm__ volatile("" ::: "memory");
    return value;
}

static void sync_scrobbling(int change)
{
    const struct rv_playback_log *log = rv_extension_service("playback-log");
    int want = g_shell.settings.scrobbling;
    if (change && log && want >= 0)
        log->set_scrobbling(want);
    g_shell.settings.scrobbling = log ? log->scrobbling() : -1;
    if (change && (!log || g_shell.settings.scrobbling != want))
        notice(log ? "Could not change playback log" : "Playback Log unavailable");
}

static void load_settings(void)
{
    ui_settings_t *s = &g_shell.settings;
    uint8_t modes[2];
    if (rv_setting_read(g_self, KEY_MODES, modes, sizeof modes) == sizeof modes &&
        modes[0] <= 2 && modes[1] <= 2) {
        s->shuffle = modes[0];
        s->repeat = modes[1];
    }
    void *prefs = PreferencesService_Get();
    if (prefs) {
        s->clicker = preference(prefs, Preference_Clicker) != Clicker_Off;
        uint32_t eq = eq_index(prefs);
        s->eq_preset = eq < EQ_PresetCount ? eq : 0;
        uint32_t light = preference(prefs, PREF_BACKLIGHT);
        for (unsigned i = 0; i < RV_COUNT(backlights); ++i)
            if (light == backlights[i])
                s->backlight_idx = i;
    }
    player_modes(s->shuffle, s->repeat);
}

static void save_modes(void)
{
    const uint8_t modes[] = {g_shell.settings.shuffle, g_shell.settings.repeat};
    rv_setting_write(g_self, KEY_MODES, RV_SETTING_TYPE_BLOB, modes, sizeof modes);
}

static void apply_setting(unsigned row)
{
    const ui_settings_t *s = &g_shell.settings;
    switch (row) {
    case 0:
    case 1:
        player_modes(s->shuffle, s->repeat);
        save_modes();
        break;
    case 2:
        SettingsModel_SelectEQMenuIndex(SettingsModel_GetInstance(), s->eq_preset);
        break;
    case 3:
        set_preference(PreferencesService_Get(), PREF_BACKLIGHT, backlights[s->backlight_idx]);
        break;
    case 4:
        set_preference(PreferencesService_Get(), Preference_Clicker,
                       s->clicker ? Clicker_Both : Clicker_Off);
        break;
    case 6:
        sync_scrobbling(1);
        break;
    }
}

static void on_open(const struct rv_context *ctx)
{
    g_self = ctx->self;
    release_resources();

    renew_boot_ring_init(&g_boot_ring, ++g_boot_seq);
    renew_boot_ring_push(&g_boot_ring, BOOT_STAGE_INIT,
                         Clock_GetMicroseconds(), rv_heap_free_bytes());

    /* Allocate 320x240 RGB565 BMap on demand via rv_alloc. */
    uint32_t bmap_bytes = RV_CANVAS_BMAP_BYTES(UI_FB_W, UI_FB_H);
    g_bmap = rv_alloc(g_self, bmap_bytes);
    if (g_bmap)
        g_fb_pixels = rv_canvas_bmap(g_bmap, UI_FB_W, UI_FB_H);
    renew_boot_ring_push(&g_boot_ring, BOOT_STAGE_FB,
                         Clock_GetMicroseconds(), g_bmap ? bmap_bytes : 0u);

    /* Allocate non-blocking artwork worker on demand via rv_alloc. */
    g_art_worker = rv_alloc(g_self, (uint32_t)sizeof(*g_art_worker));
    if (g_art_worker)
        art_worker_init(g_art_worker, NULL, NULL);

    if (!g_fb_pixels) {
        rv_ui_pop(g_self);
        return;
    }
    load_library_db();
    renew_boot_ring_push(&g_boot_ring, BOOT_STAGE_LIBRARY,
                         Clock_GetMicroseconds(), g_lib.track_count);

    ui_shell_init(&g_shell, &g_lib);
    g_shell.progress_bg = rv_alloc(g_self, PROGRESS_BYTES);
    load_settings();
    uint32_t now = Clock_GetMicroseconds();
    g_shell.random_state = now;
    g_status_at = now - 1000000u;
    sync_live_status(now);
    /* Manually re-entering from Classic selects RenewOS for subsequent boots. */
    if (rv_setting_get_int(g_self, KEY_CLASSIC)) {
        rv_setting_set_int(g_self, KEY_CLASSIC, 0);
        rv_setting_flush();
    }
    renew_boot_ring_push(&g_boot_ring, BOOT_STAGE_UI,
                         Clock_GetMicroseconds(), g_art_worker ? 1u : 0u);

    g_open = 1u;
    g_frame_ready = 0u;
    g_timer_period_ms = 0u;
    set_timer_period(RENEW_TICK_IDLE_MS);
    redraw();
    renew_boot_ring_push(&g_boot_ring, BOOT_STAGE_READY,
                         Clock_GetMicroseconds(), g_timer ? 1u : 0u);

    flush_boot_ring();
}
static void on_close(const struct rv_context *ctx)
{
    (void)ctx;
    release_resources();
}

static void on_unload(void)
{
    rv_timer_cancel(g_self, &g_launch);
    release_resources();
}

static void render_frame(void)
{
    sync_visible_art(0);

    ui_fb_t fb = {
        .pixels = g_fb_pixels,
        .w = UI_FB_W,
        .h = UI_FB_H,
    };
    ui_shell_render(&g_shell, &fb);
}

static void on_draw(const struct rv_context *ctx, int width, int height)
{
    if (width <= 0 || height <= 0)
        return;

    if (!g_bmap || !g_fb_pixels) {
        struct rv_rect r = {0, 0, (int16_t)width, (int16_t)height};
        rv_gfx_fill(&r, RV_RGB(0, 0, 0));
        rv_gfx_text(16, 16, RV_FONT_TEXT, RV_RGB(255, 255, 255),
                    rv_text(ctx->self, RV_TEXT(low_memory)));
        return;
    }

    /* Full-screen title-less canvas split: top strip (20px) + bottom canvas (220px). */
    if (!g_frame_ready) {
        render_frame();
        g_frame_ready = 1u;
    }
    if (height == 20) {
        rv_gfx_bmap_rows(0, 0, g_bmap, 20, 0);
        return;
    }

    rv_gfx_bmap(0, height >= UI_FB_H ? 0 : height - UI_FB_H, g_bmap);
}

static void update_art(void)
{
    if (g_art_worker) {
        art_worker_bump_thumb_gen(g_art_worker);
        art_worker_bump_np_gen(g_art_worker);
        sync_visible_art(1);
    }
    if (ui_shell_screen(&g_shell) == UI_SCREEN_COVER_FLOW ||
        (g_art_worker && g_art_worker->queue_count))
        set_timer_period(RENEW_TICK_ANIM_MS);
}

static int insert_selection(unsigned action, int once)
{
    static const enum player_insert where[] = {
        PLAYER_INSERT, PLAYER_NEXT, PLAYER_LAST, PLAYER_SHUFFLED, PLAYER_REPLACE
    };
    ui_index_t t = g_shell.target;
    if (!g_shell.target_albums)
        return player_insert(t.order, t.first, t.count, where[action], once);

    unsigned count = 0;
    for (unsigned i = 0; i < t.count; i++)
        count += g_albums[t.order[t.first + i]].track_count;
    if (!count || count > UINT16_MAX) return 0;
    uint16_t *ids = rv_alloc(g_self, count * sizeof(*ids));
    if (!ids) return 0;
    unsigned used = 0;
    for (unsigned i = 0; i < t.count; i++) {
        const ui_album_t *a = &g_albums[t.order[t.first + i]];
        for (unsigned j = 0; j < a->track_count; j++)
            ids[used++] = a->first_track + j;
    }
    int ok = player_insert(ids, 0, count, where[action], once);
    rv_free(g_self, ids);
    return ok;
}

static void view_queue(int focus)
{
    if (update_queue(focus, 1) < 0) {
        ui_shell_handle_key(&g_shell, UI_KEY_MENU);
        notice("Queue unavailable");
    }
}

static void select_row(void)
{
    ui_screen_t screen = ui_shell_screen(&g_shell);
    unsigned row = ui_shell_selected(&g_shell);
    int context = g_shell.stack[g_shell.depth - 1].context_idx;
    if (screen == UI_SCREEN_SETTINGS && row == 5) {
        rv_setting_set_int(g_self, KEY_CLASSIC, 1);
        rv_setting_flush();
        rv_ui_pop(g_self);
        return;
    }
    if (screen == UI_SCREEN_INSERT) {
        int ok = insert_selection(row, context);
        if (ok) {
            ui_shell_handle_key(&g_shell, UI_KEY_MENU);
            ui_shell_handle_key(&g_shell, UI_KEY_MENU);
            sync_live_status(Clock_GetMicroseconds());
            update_art();
        }
        notice(ok ? (context ? "Queued" : "Added to playlist") : "Cannot add selection");
        return;
    }
    if (screen == UI_SCREEN_QUEUE || (screen == UI_SCREEN_ACTIONS && context == UI_SCREEN_QUEUE)) {
        int remove = screen == UI_SCREEN_ACTIONS && row == 1;
        if (screen == UI_SCREEN_ACTIONS)
            ui_shell_handle_key(&g_shell, UI_KEY_MENU);
        row = ui_shell_selected(&g_shell);
        if (update_queue(0, 0) != 0 || row >= g_shell.queue.count) {
            notice("Queue changed");
            return;
        }
        if (remove) {
            if (row == g_shell.current) notice("Cannot remove current song");
            else if (!player_queue_remove(row)) notice("Cannot remove song");
            else {
                view_queue(0);
                redraw();
            }
            return;
        }
        if (!player_queue_play(row)) {
            notice("Could not play this song");
            return;
        }
    }
    if (screen == UI_SCREEN_NOW_PLAYING) {
        if (g_shell.playback.track_index >= 0) {
            g_shell.playback.overlay = g_shell.playback.overlay == UI_OVERLAY_SEEK
                                           ? UI_OVERLAY_NONE : UI_OVERLAY_SEEK;
            g_overlay_at = Clock_GetMicroseconds();
            redraw_progress();
        }
        return;
    }

    const uint16_t *order;
    unsigned first, count, selected;
    int start = ui_shell_queue(&g_shell, &order, &first, &count, &selected);
    if (start) {
        if (screen == UI_SCREEN_HOME) {
            player_modes(1, g_shell.settings.repeat);
            selected = Clock_GetMicroseconds() % count;
        }
        if (!player_start(order, first, count, selected)) {
            if (screen == UI_SCREEN_HOME)
                player_modes(g_shell.settings.shuffle, g_shell.settings.repeat);
            notice("Could not play this selection");
            return;
        }
    }
    ui_shell_handle_key(&g_shell, UI_KEY_SELECT);
    if (ui_shell_screen(&g_shell) == UI_SCREEN_QUEUE)
        view_queue(1);
    if (start && screen == UI_SCREEN_HOME)
        save_modes();
    if (screen == UI_SCREEN_SETTINGS)
        apply_setting(row);
    else if (ui_shell_screen(&g_shell) == UI_SCREEN_SETTINGS)
        sync_scrobbling(0);
    if (ui_shell_screen(&g_shell) == UI_SCREEN_NOW_PLAYING) {
        g_shell.playback.overlay = UI_OVERLAY_NONE;
        sync_live_status(Clock_GetMicroseconds());
    }
    update_art();
    redraw();
}

static int on_input(const struct rv_context *ctx, const struct rv_input *input)
{
    if (!input)
        return 0;
    (void)ctx;
    ui_screen_t screen = ui_shell_screen(&g_shell);
    if (input->button == RV_BUTTON_CENTER && (input->kind == RV_INPUT_PRESS ||
        input->kind == RV_INPUT_RELEASE || input->kind == RV_INPUT_LONG_PRESS)) {
        if (input->kind == RV_INPUT_PRESS) {
            g_center_down = 1;
        } else if (g_center_down) {
            /* Long press consumes the gesture; OSOS sends no corresponding
             * release. A short press commits only on release. */
            g_center_down = 0;
            g_shell.notice = NULL;
            if (input->kind == RV_INPUT_RELEASE) {
                select_row();
            } else if (ui_shell_context(&g_shell)) {
                if (ui_shell_screen(&g_shell) == UI_SCREEN_QUEUE)
                    view_queue(1);
                update_art();
                redraw();
            }
        }
        return 1;
    }
    if (input->kind == RV_INPUT_WHEEL) {
        int steps = input->delta;
        if (!steps)
            return 1;
        if (steps < -RENEW_WHEEL_CLAMP) steps = -RENEW_WHEEL_CLAMP;
        if (steps > RENEW_WHEEL_CLAMP) steps = RENEW_WHEEL_CLAMP;
        if (screen == UI_SCREEN_NOW_PLAYING) {
            if (g_shell.playback.overlay == UI_OVERLAY_SEEK) {
                if (!player_seek(steps * 5)) {
                    notice("Seek unavailable");
                    return 1;
                }
            } else {
                player_volume(steps);
                g_shell.playback.overlay = UI_OVERLAY_VOLUME;
            }
            g_overlay_at = Clock_GetMicroseconds();
            sync_live_status(g_overlay_at);
            redraw_progress();
            return 1;
        }
        int old = ui_shell_selected(&g_shell);
        int scroll = ui_shell_scroll(&g_shell);
        if (!ui_shell_adjust(&g_shell, steps)) return 1;
        g_center_down = 0;
        if (screen == UI_SCREEN_COVER_FLOW) {
            g_moved_at = Clock_GetMicroseconds();
            ui_shell_tick(&g_shell);
            update_art();
        } else if (screen == UI_SCREEN_ALBUMS && scroll != ui_shell_scroll(&g_shell)) {
            g_moved_at = Clock_GetMicroseconds();
            update_art();
        }
        if (g_frame_ready) {
            ui_fb_t fb = {g_fb_pixels, UI_FB_W, UI_FB_H};
            int y, h;
            if (ui_shell_redraw_selection(&g_shell, &fb, old, scroll, &y, &h))
                invalidate_band(y, h);
            else
                redraw_body();
        }
        return 1;
    } else if (input->kind == RV_INPUT_HOLD) {
        g_shell.status.is_hold = input->delta != 0;
        g_center_down = 0;
    } else if (input->kind == RV_INPUT_PRESS) {
        switch (input->button) {
        case RV_BUTTON_MENU:
            g_center_down = 0;
            g_shell.notice = NULL;
            if (screen == UI_SCREEN_HOME)
                return 1;
            ui_shell_handle_key(&g_shell, UI_KEY_MENU);
            if (ui_shell_screen(&g_shell) == UI_SCREEN_QUEUE)
                view_queue(0);
            update_art();
            break;
        case RV_BUTTON_PLAY:
            player_toggle();
            sync_live_status(Clock_GetMicroseconds());
            break;
        case RV_BUTTON_NEXT:
        case RV_BUTTON_PREVIOUS: {
            int dir = input->button == RV_BUTTON_NEXT ? 1 : -1;
            if (screen == UI_SCREEN_COVER_FLOW)
                ui_shell_handle_key(&g_shell, dir > 0 ? UI_KEY_DOWN : UI_KEY_UP);
            else {
                player_step(dir);
                sync_live_status(Clock_GetMicroseconds());
                g_shell.playback.overlay = UI_OVERLAY_NONE;
            }
            update_art();
            break;
        }
        default:
            return 0;
        }
    } else {
        return 0;
    }
    redraw();
    return 1;
}

/* Never construct UI services during module entry. The native main menu has
 * to finish its own layout before the navigation stack can accept a push. */
static void launch(void *arg)
{
    (void)arg;
    g_launch = NULL;
    void *manager = UI_LayoutManager_Instance;
    /* The selected row may use a generated pane layout. The parent screen
     * identity stays the same for all of its layouts. */
    if (!g_open && manager && !rv_setting_get_int(g_self, KEY_CLASSIC) &&
        RV_FIELD(manager, LayoutManager_screen, uint32_t) == RES_MainMenus_Main_Screen)
        rv_ui_push(g_self, "shell", NULL);
}

static uint32_t layout_shown(void *manager, void *layout, const void *next)
{
    uint32_t result = rv_hook_next(next, (uintptr_t)manager, (uintptr_t)layout, 0, 0, 0, 0);
    if (!g_open && !g_launch && manager && manager == UI_LayoutManager_Instance &&
        !rv_setting_get_int(g_self, KEY_CLASSIC))
        g_launch = rv_timer_start(g_self, 1, 0, launch, NULL);
    return result;
}

static const struct rv_hook hooks[] = {
    RV_HOOK_FILTER(RV_SITE_UI_DisplayPreparedLayout_call, layout_shown),
};

static const struct rv_setting settings[] = {
    RV_SETTING_BOOL(KEY_CLASSIC, RV_TEXT(menu_entry), 0),
};

static const struct rv_screen screens[] = {
    RV_SCREEN_CANVAS("shell", 0, on_draw, on_input,
                     .opened = on_open, .closed = on_close),
};
static const struct rv_menu_entry entries[] = {
    RV_MENU_ENTRY(RV_MENU_MAIN, RV_MAIN_MUSIC,
                  RV_ROW_PUSH(RV_TEXT(menu_entry), "shell"),
                  .pane = RV_PANE(.caption = RV_TEXT(menu_caption))),
};

static const struct rv_descriptor extension = {
    .size = sizeof(extension),
    .unload = on_unload,
    RV_HOOKS(hooks),
    RV_SETTINGS(settings),
    RV_SCREENS(screens),
    RV_ENTRIES(entries),
};

const struct rv_descriptor *rv_module_entry(rv_extension_handle handle)
{
    g_self = handle;
    return &extension;
}
