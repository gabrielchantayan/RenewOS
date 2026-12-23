/* SPDX-License-Identifier: GPL-3.0-only */

/*
 * RenewOS system shell
 *
 * Launches the owned 320x240 RGB565 UI shell after the main layout is published with
 * zero hooks into Apple's View/MenuList/RowBank/Scroller classes. Large runtime
 * buffers (320x240 RGB565 BMap, art_worker LRU caches, RDB1 library blob and
 * lightweight bridge tables) belong to the screen. System services and playback
 * stay registered while Classic is active.
 */

#include "osos-2.0.5.h"
#include "rv_api.h"
#include "rv_audio.h"
#include "rv_canvas.h"
#include "rv_equalizer.h"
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
#include "renew_system.h"
#include "ui_draw.h"
#include "ui_locale.h"
#include "ui_shell.h"
#include "browse.h"
#include "catalog.h"
#include "catalog_status.h"
#include "music_tools.h"
#include "style.h"
#include "theme_storage.h"
#include "ui_font.h"
#include "volume.h"
#include "display.h"
#include "jump.h"
#include "spoken.h"
#include "rate.h"
#include "player.h"
#include "prefs.h"
#include "../../../payload/usb_mode.h"

_Static_assert(RV_CANVAS_BMAP_PITCH(UI_FB_W) == UI_FB_W,
               "BMap pixel pitch must match UI_FB_W for direct 1:1 rendering");

#define PROGRESS_BYTES (UI_FB_W * (UI_FB_H - UI_PROGRESS_TOP) * sizeof(uint16_t))
#define RENEW_TICK_IDLE_MS        200u
#define RENEW_TICK_PREPARE_MS     25u
#define RENEW_PRIME_US            2500000u
#define PREVIEW_HEAP_RESERVE      (6u * 1024u * 1024u)
#define RENEW_BATTERY_STEPS       22
#define RENEW_WHEEL_CLAMP         8

const struct renew_system_context *renew_shell;

void renew_language_open(void);
void renew_language_close(void);

/* Lightweight static control state (all large buffers live on rv_alloc heap). */
static void              *g_bmap;
static uint16_t          *g_fb_pixels;
static struct art_worker *g_art_worker;

static uint8_t           *g_db_blob;
static uint64_t           g_shared_bytes;
static struct rdb         g_db;
static struct rdb         g_spoken;
static uint8_t           *g_spoken_blob;
static unsigned           g_books;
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
static uint8_t            g_open, g_frame_ready, g_button_down, g_launch_blocked;
static uint32_t           g_player_at;
static struct display_motion g_motion;
static struct jump_hold g_jump;
static struct catalog_art_cache g_art_cache;
static uint32_t           g_last_input;
static unsigned           g_prime_total;
static uint32_t           g_prime_start;
static uint32_t           g_progress_at;
static uint8_t            g_external_power;
static bool               g_art_suspended;
static uint8_t            g_idle_suspended;
static struct rv_timer   *g_launch;
static const char *g_library_issue;
static unsigned g_manual_light;
static uint8_t g_return_delay, g_schedule, g_screen_off_on_lock;
static const unsigned return_seconds[] = {0, 15, 30, 60, 120};
static const struct { uint8_t light, dark; } schedules[] = {{0, 0}, {7, 19}, {8, 20}, {9, 21}};
static const char *const on_off[] = {"Off", "On"};
static const char *const delays[] = {"Off", "15s", "30s", "1 min", "2 min"};
static const char *const hours[] = {"Off", "07:00 – 19:00", "08:00 – 20:00", "09:00 – 21:00"};
_Static_assert(RV_COUNT(delays) == RV_COUNT(return_seconds), "return delay labels");
_Static_assert(RV_COUNT(hours) == RV_COUNT(schedules), "automatic mode labels");
static const struct display_option {
    int setting;
    const char *const *choices;
    uint8_t *value;
    uint16_t key;
    uint8_t count;
} display_options[] = {
    {UI_SETTING_REDUCE_MOTION, on_off, &g_shell.settings.reduce_motion, KEY_REDUCE_MOTION, RV_COUNT(on_off)},
    {UI_SETTING_RETURN_DELAY, delays, &g_return_delay, KEY_RETURN_DELAY, RV_COUNT(delays)},
    {UI_SETTING_SCHEDULE, hours, &g_schedule, KEY_SCHEDULE, RV_COUNT(hours)},
    {UI_SETTING_SCREEN_OFF_ON_LOCK, on_off, &g_screen_off_on_lock, KEY_SCREEN_OFF_ON_LOCK, RV_COUNT(on_off)}
};

const char *device_value(int setting);
void toggle_sound_check(void);

static const struct display_option *display_option(int setting)
{
    for (unsigned i = 0; i < RV_COUNT(display_options); ++i)
        if (display_options[i].setting == setting) return &display_options[i];
    return NULL;
}

static const char *native_value(int setting)
{
    const struct display_option *option = display_option(setting);
    return option ? option->choices[*option->value] : device_value(setting);
}
static enum { STAY, SHOW_PLAYER, SHOW_ALBUM, SHOW_ARTIST } destination;
static unsigned destination_id;
static void notice(const char *text);

const struct rdb *music_db(void) { return g_db_mounted ? &g_db : NULL; }
const struct rdb *spoken_db(void) { return g_db_mounted ? &g_spoken : NULL; }
unsigned music_count(void) { return g_lib.track_count; }
unsigned media_count(void) { return g_lib.total_tracks; }
const ui_shell_t *music_shell(void) { return &g_shell; }
const struct catalog_art_cache *music_art(void) { return &g_art_cache; }
const char *music_state(void) { return g_library_issue ? g_library_issue : "OK"; }

const struct rdb_track *music_track(unsigned id)
{
    if (id < music_count()) return &g_db.tracks[g_db.album_tracks[id]];
    return id < media_count() ? &g_spoken.tracks[g_spoken.album_tracks[id - music_count()]] : NULL;
}

const char *music_path(unsigned id)
{
    const struct rdb_track *track = music_track(id);
    return track ? rdb_str(id < music_count() ? &g_db : &g_spoken, track->path_off) : NULL;
}

void music_show_album(unsigned album) { destination = SHOW_ALBUM; destination_id = album; }
void music_show_artist(unsigned artist) { destination = SHOW_ARTIST; destination_id = artist; }
void music_show_player(void) { destination = SHOW_PLAYER; }

static int scheduled_light(unsigned hour)
{
    return g_schedule ? hour >= schedules[g_schedule].light && hour < schedules[g_schedule].dark
                      : g_manual_light;
}

static void free_library_state(void)
{
    player_close();
    browse_close();
    if (g_tracks) {
        rv_free(renew_shell->owner, g_tracks);
        g_tracks = NULL;
    }
    if (g_albums) {
        rv_free(renew_shell->owner, g_albums);
        g_albums = NULL;
    }
    if (g_album_artists) {
        rv_free(renew_shell->owner, g_album_artists);
        g_album_artists = NULL;
    }
    if (g_artists) {
        rv_free(renew_shell->owner, g_artists);
        g_artists = NULL;
    }
    if (g_db_blob) {
        rv_free(renew_shell->owner, g_db_blob);
        g_db_blob = NULL;
    }
    if (g_spoken_blob) rv_free(renew_shell->owner, g_spoken_blob);
    g_spoken_blob = NULL;
    g_spoken = (struct rdb){0};
    g_books = 0;
    g_shared_bytes = 0;
    g_db_mounted = 0u;
    memset(&g_db, 0, sizeof(g_db));
    memset(&g_lib, 0, sizeof(g_lib));
}

static void release_resources(void)
{
    int was_open = g_open;
    g_open = 0;
    if (g_shell.panel_fn)
        ui_panel_event(&g_shell, RV_PANEL_DISPOSE, 0);
    book_close();
    if (was_open && g_db_mounted) {
        audio_close();
        listening_close();
    }
    if (was_open) style_close();
    theme_close(&g_shell);
    destination = STAY;
    renew_language_close();
    if (g_idle_suspended && NowPlayingModel_Instance &&
        RV_FIELD(NowPlayingModel_Instance, NowPlayingModel_idle_timer, void *))
        NowPlayingModel_RestartIdleTimer(NowPlayingModel_Instance);
    g_idle_suspended = 0;
    g_button_down = 0;
    jump_cancel(&g_jump);
    g_motion = (struct display_motion){0};
    renew_catalog_art_reset(&g_art_cache);
    g_frame_ready = 0u;
    g_timer_period_ms = 0u;

    rv_timer_cancel(renew_shell->owner, &g_timer);
    ui_font_close(renew_shell->owner);
    if (g_shell.progress_bg) {
        rv_free(renew_shell->owner, g_shell.progress_bg);
        g_shell.progress_bg = NULL;
    }
    free_library_state();
    if (g_art_worker) {
        if (g_art_worker->previews)
            rv_free(renew_shell->owner, g_art_worker->previews);
        rv_free(renew_shell->owner, g_art_worker);
        g_art_worker = NULL;
    }
    if (g_bmap) {
        rv_free(renew_shell->owner, g_bmap);
        g_bmap = NULL;
        g_fb_pixels = NULL;
    }
}

/* Keep one player namespace while browsing each catalog independently. */
static void map_media(const struct rdb *db, unsigned albums, unsigned tracks)
{
    for (unsigned i = 0; i < db->album_count; ++i) {
        const struct rdb_album *a = &db->albums[i];
        g_albums[albums + i] = (ui_album_t){
            .title = rdb_str(db, a->name_off),
            .album_artist = rdb_str(db, db->album_artists[a->album_artist_id].name_off),
            .year = a->year, .first_track = tracks + a->first_track_idx, .track_count = a->track_count
        };
    }
    for (unsigned i = 0; i < db->track_count; ++i) {
        const struct rdb_track *t = &db->tracks[db->album_tracks[i]];
        g_tracks[tracks + i] = (ui_track_t){
            .title = rdb_str(db, t->title_off), .artist = rdb_str(db, t->artist_off),
            .album_index = albums + t->album_id, .track_num = t->track_number,
            .duration_sec = t->duration_ms / 1000u, .lossless = !!(t->flags & RDB_TRACK_FLAG_LOSSLESS)
        };
        if (t->flags & RDB_TRACK_FLAG_AUDIOBOOK) ++g_books;
    }
}

/* UI indices are in album order, not native record or on-disk track order. */
static void load_library_db(void)
{
    int loaded = renew_catalog_load(renew_shell->owner, &g_db, &g_db_blob, &g_shared_bytes);
    const struct catalog_status *catalog = renew_catalog_status();
    if (!loaded) {
        g_library_issue = catalog->failure == CATALOG_NO_MEMORY ? "Out of memory" :
                          catalog->failure == CATALOG_TRACK_LIMIT ||
                          catalog->failure == CATALOG_SIZE_LIMIT ? "Library too large" :
                          "Library unavailable";
        return;
    }
    int spoken_ok = renew_spoken_load(renew_shell->owner, &g_spoken, &g_spoken_blob);
    if (g_spoken.track_count > UINT16_MAX - g_db.track_count) {
        g_library_issue = "Library too large";
        free_library_state();
        return;
    }
    g_library_issue = "Out of memory";
    unsigned ar_cnt = g_db.artist_count, aa_cnt = g_db.album_artist_count;
    unsigned al_cnt = g_db.album_count + g_spoken.album_count;
    unsigned tr_cnt = g_db.track_count + g_spoken.track_count;

    if (ar_cnt > 0u) {
        g_artists = rv_alloc(renew_shell->owner, ar_cnt * (uint32_t)sizeof(*g_artists));
        if (!g_artists) {
            free_library_state();
            return;
        }
        for (uint32_t i = 0; i < ar_cnt; i++)
            g_artists[i] = rdb_str(&g_db, g_db.artists[i].name_off);
    }

    if (aa_cnt > 0u) {
        g_album_artists = rv_alloc(renew_shell->owner, aa_cnt * (uint32_t)sizeof(*g_album_artists));
        if (!g_album_artists) {
            free_library_state();
            return;
        }
        for (uint32_t i = 0; i < aa_cnt; i++)
            g_album_artists[i] = rdb_str(&g_db, g_db.album_artists[i].name_off);
    }

    if (al_cnt) g_albums = rv_alloc(renew_shell->owner, al_cnt * sizeof *g_albums);
    if (tr_cnt) g_tracks = rv_alloc(renew_shell->owner, tr_cnt * sizeof *g_tracks);
    if ((al_cnt && !g_albums) || (tr_cnt && !g_tracks)) {
        free_library_state();
        return;
    }
    map_media(&g_db, 0, 0);
    map_media(&g_spoken, g_db.album_count, g_db.track_count);
    g_lib.artists = g_artists;
    g_lib.artist_count = ar_cnt;
    g_lib.album_artists = g_album_artists;
    g_lib.album_artist_count = aa_cnt;
    g_lib.albums = g_albums;
    g_lib.album_count = g_db.album_count;
    g_lib.tracks = g_tracks;
    g_lib.track_count = g_db.track_count;
    g_lib.total_tracks = tr_cnt;
    g_lib.total_albums = al_cnt;
    g_lib.spoken = &g_spoken;
    if (!browse_open(renew_shell->owner, &g_db, &g_lib)) {
        g_library_issue = "Browse unavailable";
        free_library_state();
        return;
    }
    g_db_mounted = 1u;
    player_open(&g_db, &g_spoken);
    struct rv_shared_stats stats;
    g_library_issue = catalog->seed_fallback ? "Saved library" :
                      !spoken_ok || (rv_shared_catalog_stats(&stats) &&
                      (stats.partial & ~RV_SHARED_PARTIAL_CACHE)) ? "Partial library" : NULL;
}

static enum display_change sync_live_status(uint32_t now, ui_overlay_t overlay, int allow_read)
{
    ui_playback_t next = g_shell.playback;
    ui_status_t status = g_shell.status;
    player_sync(&next, &status);
    g_player_at = now;
    next.overlay = now - g_overlay_at >= 2500000u ? UI_OVERLAY_NONE : overlay;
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
        g_external_power = GameSystem_IsExternalPowerConnected() != 0;
        int gauge = GameSystem_GetBatteryLevel();
        if (gauge >= 0 && gauge <= RENEW_BATTERY_STEPS)
            status.battery_pct = (uint8_t)((gauge * 100) / RENEW_BATTERY_STEPS);

        uint8_t dt[16] __attribute__((aligned(4)));
        memset(dt, 0xFF, sizeof(dt));
        (void)RTC_ReadDateTime((struct DateTime *)dt);
        uint8_t hr24 = dt[DateTime_hour];
        uint8_t min = dt[DateTime_minute];
        if (hr24 < 24u && min < 60u) {
            status.hour = hr24;
            status.minute = min;
        }
    }
    unsigned old_mode = g_shell.settings.appearance.light;
    g_shell.settings.appearance.light = scheduled_light(status.hour);
    enum display_change change = display_player(&g_shell, next, status);
    if (old_mode != g_shell.settings.appearance.light && change < DISPLAY_FRAME) change = DISPLAY_FRAME;
    if (ui_shell_screen(&g_shell) == UI_SCREEN_NOW_PLAYING) {
        /* Publish the track ID first: native chapter lookup verifies the live item. */
        book_update(&g_shell.playback, allow_read && cfw_disk_idle());
        const ui_book_status_t *book = &g_shell.playback.book;
        if (change < DISPLAY_FRAME && book->number != next.book.number)
            change = DISPLAY_FRAME;
        else if (change == DISPLAY_NONE && (book->elapsed_sec != next.book.elapsed_sec ||
                                            book->duration_sec != next.book.duration_sec))
            change = DISPLAY_PROGRESS;
    }
    return change;
}

static void flush_boot_ring(void)
{
    uint8_t sector[RENEW_BOOT_SECTOR_SIZE];
    if (!renew_boot_ring_serialize(&g_boot_ring, sector))
        return;

    (void)rv_file_delete(renew_shell->owner, "boot_ring.bin");
    struct rv_file *f = NULL;
    if (rv_file_open(renew_shell->owner, "boot_ring.bin", RV_FILE_WRITE, &f) == RV_OK && f) {
        (void)rv_file_write(renew_shell->owner, f, sector, sizeof(sector));
        rv_file_close(renew_shell->owner, f);
    }
}

static void on_tick(void *arg);

static void set_timer_period(uint32_t period_ms)
{
    if (!g_open || g_timer_period_ms == period_ms)
        return;
    /* Keep the previous timer live if allocation fails. In particular,
     * cancelling the callback currently firing may defer its retirement. */
    struct rv_timer *timer = rv_timer_start(renew_shell->owner, period_ms, 1, on_tick, NULL);
    if (!timer) return;
    rv_timer_cancel(renew_shell->owner, &g_timer);
    g_timer = timer;
    g_timer_period_ms = period_ms;
}

/* The two canvas callbacks are not ordered. Both must see the same frame,
 * even if only one of the regions was invalidated on the last pass. */
static void redraw(void)
{
    g_frame_ready = 0;
    rv_ui_invalidate(renew_shell->owner, NULL);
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
    rv_ui_invalidate(renew_shell->owner, &area);
}

static void invalidate_band(int y, int height)
{
    const struct rv_rect area = {0, y - 20, UI_FB_W, height};
    rv_ui_invalidate(renew_shell->owner, &area);
}

/* A full invalidate also wakes the native title strip and the parent
 * layout. Scrolling cannot change anything above the first row. */
static void redraw_body(void)
{
    g_frame_ready = 0;
    invalidate_band(UI_LIST_TOP, UI_FB_H - UI_LIST_TOP);
}

static int update_queue(int focus, int force)
{
    const uint16_t *rows;
    unsigned count, current;
    int changed = player_queue_read(&rows, &count, &current);
    if (changed < 0) {
        ui_shell_set_queue(&g_shell, NULL, 0, UINT32_MAX, 0);
        return -1;
    }
    if (force || changed)
        ui_shell_set_queue(&g_shell, rows, count, current, focus);
    return changed;
}

static int art_pending(void)
{
    return g_art_worker && (g_art_worker->queue_count || renew_catalog_art_pending(&g_art_cache));
}

static void update_art(void)
{
    g_motion.active = g_motion.pending = false;
    if (g_art_worker) {
        art_worker_bump_generation(g_art_worker);
        display_art(&g_shell, g_art_worker, g_albums, true);
    }
    if (art_pending())
        set_timer_period(RENEW_TICK_ANIM_MS);
}

static void paint_motion(enum display_change change)
{
    /* An outstanding body/full invalidation renders the latest state. */
    if (!g_frame_ready || change == DISPLAY_NONE)
        return;
    ui_fb_t fb = {g_fb_pixels, UI_FB_W, UI_FB_H};
    if (change == DISPLAY_PROGRESS) {
        redraw_progress();
    } else if (change == DISPLAY_DECK) {
        display_art(&g_shell, g_art_worker, g_albums, false);
        ui_shell_redraw_deck(&g_shell, &fb);
        invalidate_band(UI_STATUS_H, UI_CF_TITLE_Y - UI_STATUS_H);
    } else if (change == DISPLAY_SELECTION) {
        int y, h;
        if (ui_shell_screen(&g_shell) == UI_SCREEN_ALBUMS)
            display_art(&g_shell, g_art_worker, g_albums, false);
        if (display_selection(&g_motion, &g_shell, &fb, &y, &h))
            invalidate_band(y, h);
        else
            redraw_body();
    } else {
        redraw_body();
    }
}

/* OSOS 2.0.5 MenuView (0827dd80) calls this ARM thunk once per accepted
 * move. OSOS owns the power gate, click sound and speaker/headphone routing. */
static RV_ARM void wheel_click(void)
{
    ((void (*)(uint32_t))(uintptr_t)0x081b0d48u)(1u);
    __asm__ volatile("" ::: "memory");
}

/* OSOS 2.0.5 Backlight_SetState(1) disables the light without changing
 * brightness or timers. SystemUI_HandleHoldChange restores the native
 * backlight policy on unlock before the canvas receives the event. */
static RV_ARM void backlight_off(void)
{
    ((void (*)(uint32_t))0x0814ed14u)(1u);
}

static void wheel_changed(uint32_t now)
{
    if (display_moved(&g_motion, now)) {
        set_timer_period(RENEW_TICK_ANIM_MS);
        if (!g_timer) {
            /* No future frame can drain a burst. Show the final target now. */
            g_motion.active = g_motion.pending = false;
            ui_shell_tick(&g_shell, UINT32_MAX);
            redraw();
            return;
        }
        paint_motion(display_advance(&g_motion, &g_shell, now));
    }
}

static void refresh_player(uint32_t now, ui_overlay_t overlay, int wheel)
{
    enum display_change change = sync_live_status(now, overlay, !wheel);
    if (change == DISPLAY_TRACK)
        update_art();
    int expired = g_shell.notice && now - g_notice_at >= 2500000u;
    if (expired)
        g_shell.notice = NULL;
    int queue_change = 0;
    if (!g_button_down && ui_shell_screen(&g_shell) == UI_SCREEN_QUEUE) {
        int had_rows = g_shell.queue.count != 0;
        int result = update_queue(0, 0);
        queue_change = result > 0 || (result < 0 && had_rows);
    }
    if (expired || queue_change || change == DISPLAY_TRACK || change == DISPLAY_FRAME) {
        redraw();
    } else if (change == DISPLAY_PROGRESS) {
        if (wheel)
            wheel_changed(now);
        else if (!g_motion.pending)
            redraw_progress();
    }
}

static void step_art(uint32_t quiet_us)
{
    /* Saves outlive navigation. Drain them before speculative reads, never
     * ahead of a visible miss. Rebind borrowed slots before every repaint. */
    if (!art_worker_visible_count(g_art_worker)) {
        if (quiet_us < 300000u)
            return;
        if (renew_catalog_art_pending(&g_art_cache)) {
            renew_catalog_art_flush(renew_shell->owner, g_art_worker, &g_art_cache);
            return;
        }
    }
    g_art_cache.spoken = &g_spoken;
    if (!renew_catalog_art_step(renew_shell->owner, &g_db, g_art_worker, &g_art_cache))
        return;
    switch (ui_shell_screen(&g_shell)) {
    case UI_SCREEN_COVER_FLOW: {
        ui_fb_t fb = {g_fb_pixels, UI_FB_W, UI_FB_H};
        display_art(&g_shell, g_art_worker, g_albums, false);
        if (!ui_shell_redraw_art(&g_shell, &fb, g_art_cache.published_album))
            ui_shell_redraw_deck(&g_shell, &fb);
        invalidate_band(UI_STATUS_H, UI_CF_TITLE_Y - UI_STATUS_H);
        break;
    }
    case UI_SCREEN_ALBUMS:
        redraw_body();
        break;
    default:
        redraw();
        break;
    }
}

static void finish_preparation(void)
{
    g_art_cache.preparing = false;
    g_art_cache.reserved_writes = 0;
    g_last_input = Clock_GetMicroseconds();
    set_timer_period(RENEW_TICK_IDLE_MS);
    if (g_library_issue) notice(g_library_issue);
    else redraw();
}

/* Only the opening viewports can delay Home. Leave any unfinished requests
 * in the prefetch tier; visible rows outrank them and navigation cancels them. */
static void prepare_art(uint32_t now)
{
    if (g_shell.status.is_playing || !cfw_disk_idle() ||
        now - g_prime_start >= RENEW_PRIME_US) {
        finish_preparation();
        return;
    }
    if (!g_frame_ready && now - g_progress_at < 50000u)
        return;
    uint32_t end = now;
    for (unsigned turns = 0; g_art_worker->queue_count && turns < 32; ++turns) {
        renew_catalog_art_step(renew_shell->owner, &g_db, g_art_worker, &g_art_cache);
        end = Clock_GetMicroseconds();
        if (end - now >= 18000u || !cfw_disk_idle())
            break;
    }
    if (!g_art_worker->queue_count || end - g_prime_start >= RENEW_PRIME_US) {
        finish_preparation();
        /* Stage the next wheel sweep in both orders behind Home. A jump
         * cancels these requests in favor of the newly visible cards. */
        if (g_art_cache.stats.page_hits) {
            for (unsigned i = 4; i < g_lib.album_count && i < 16; ++i) {
                if (i >= 6)
                    art_worker_prefetch(g_art_worker, g_lib.flow_order ? g_lib.flow_order[i] : i,
                                        ART_KIND_THUMB);
                art_worker_prefetch(g_art_worker, g_lib.album_order ? g_lib.album_order[i] : i,
                                    ART_KIND_THUMB);
            }
        }
    } else if (end - g_progress_at >= 250000u) {
        g_progress_at = end;
        redraw();
    }
}

static int spoken_list(void)
{
    return (g_shell.panel_fn == panel_books || g_shell.panel_fn == panel_podcasts) &&
           !(g_shell.panel.flags & RV_PANEL_TEXT);
}

static void on_tick(void *arg)
{
    (void)arg;
    if (!g_open)
        return;
    uint32_t now = Clock_GetMicroseconds();
    if (g_jump.dir) {
        uint32_t buttons = *(volatile const uint32_t *)(ADDR_WheelState + WheelState_buttons);
        int dir = jump_tick(&g_jump, buttons, now);
        if (dir) {
            /* A long press consumes the tap even at the end of the list. */
            g_button_down = 0;
            g_last_input = now;
            int moved = spoken_list() ?
                ui_shell_adjust(&g_shell, spoken_jump_delta(&g_shell.panel, dir)) :
                browse_jump(&g_shell, dir);
            if (moved) {
                g_shell.notice = NULL;
                wheel_click();
                wheel_changed(now);
            }
        }
    }
    if (g_timer_period_ms == RENEW_TICK_IDLE_MS ||
        now - g_player_at >= RENEW_TICK_IDLE_MS * 1000u) {
        refresh_player(now, g_shell.playback.overlay, 0);
        /* Never checkpoint history or open tags on a wheel callback. */
        if (g_db_mounted) {
            listening_update();
            audio_update();
        }
    }

    if (g_art_cache.preparing) {
        prepare_art(now);
        return;
    }

    if (g_shell.panel_fn == panel_song && song_tick(&g_shell.panel)) {
        ui_panel_position(&g_shell);
        redraw_body();
    }
    uint32_t quiet_us = now - g_last_input;
    ui_screen_t active = ui_shell_screen(&g_shell);
    if (g_return_delay && g_shell.status.is_playing && !g_button_down &&
        quiet_us >= return_seconds[g_return_delay] * 1000000u &&
        (active == UI_SCREEN_HOME || active == UI_SCREEN_MUSIC || active == UI_SCREEN_EXPLORE ||
         active == UI_SCREEN_ARTISTS || active == UI_SCREEN_ALBUM_ARTISTS ||
         active == UI_SCREEN_ALBUMS || active == UI_SCREEN_ALBUM_TRACKS ||
         active == UI_SCREEN_SONGS || active == UI_SCREEN_GENRES ||
         active == UI_SCREEN_GENRE_TRACKS || active == UI_SCREEN_PLAYLISTS ||
         active == UI_SCREEN_PLAYLIST_TRACKS || active == UI_SCREEN_COVER_FLOW)) {
        ui_shell_shortcut(&g_shell, UI_SHORTCUT_NOW_PLAYING);
        sync_live_status(now, UI_OVERLAY_NONE, 1);
        update_art();
        redraw();
    }

    /* One paint or one cooperative art turn. Even the final animation frame
     * gets to reach the canvas before probing the newly settled selection. */
    bool disk_idle = cfw_disk_idle();
    if (!disk_idle && g_jump.dir) {
        jump_cancel(&g_jump);
        g_button_down = 0;
    }
    if (g_art_worker && !disk_idle && !g_art_suspended) {
        /* A host may replace the source, a slide or an earlier candidate.
         * Drop both pixel and verification state once per volume handoff. */
        art_worker_clear_caches(g_art_worker);
        renew_catalog_art_reset(&g_art_cache);
        g_art_suspended = true;
    } else if (disk_idle && g_art_suspended) {
        g_art_suspended = false;
        g_art_cache.scanning = g_lib.album_count != 0;
        update_art();
        redraw();
    }
    bool background = g_art_cache.scanning && disk_idle && !g_button_down && !g_jump.dir &&
                      !g_shell.status.is_playing && quiet_us >= 500000u &&
                      (g_external_power || g_shell.status.battery_pct > 10);
    if (g_motion.active) {
        paint_motion(display_advance(&g_motion, &g_shell, now));
        ui_screen_t screen = ui_shell_screen(&g_shell);
        if (!g_motion.active && (screen == UI_SCREEN_COVER_FLOW || screen == UI_SCREEN_ALBUMS))
            update_art();
    } else if (g_art_worker && !g_button_down && !g_jump.dir && disk_idle) {
        /* A native charging overlay may defer the canvas draw indefinitely.
         * Only non-visible work may run behind it. Never start a library scan
         * or a deferred volume-space check while audio is streaming. */
        bool visible = art_worker_visible_count(g_art_worker) != 0;
        if (visible ? g_frame_ready : art_pending() && !g_shell.status.is_playing)
            step_art(quiet_us);
        else if (background && !art_pending())
            renew_catalog_art_scan(renew_shell->owner, &g_db, g_art_worker, &g_art_cache);
    }
    bool ready = art_pending() && !g_button_down && disk_idle &&
                 (art_worker_visible_count(g_art_worker) ? g_frame_ready :
                  quiet_us >= 300000u && !g_shell.status.is_playing);
    set_timer_period(g_jump.dir || g_motion.active || ready ? RENEW_TICK_ANIM_MS :
                     background ? RENEW_TICK_PREPARE_MS : RENEW_TICK_IDLE_MS);
}

static const uint32_t clickers[] = {
    Clicker_Off, Clicker_Speaker, Clicker_Headphones, Clicker_Both
};

static const uint32_t backlights[] = {
    0x6032, 0x6033, 0x6034, 0x6035, 0x603a, 0x6036, 0x6037, 0x6038
};
_Static_assert(UI_BACKLIGHT_COUNT == RV_COUNT(backlights), "native backlight options");
_Static_assert(UI_EQ_CUSTOM == EQ_PresetCount, "Custom follows the native EQ options");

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

static void sync_eq(void *prefs)
{
    ui_settings_t *s = &g_shell.settings;
    uint32_t row = prefs ? eq_index(prefs) : 0;
    s->eq_preset = row < UI_EQ_COUNT ? row : 0;
}

static int equalizer_panel(struct rv_panel *p, int event, int arg)
{
    int result = renew_shell->equalizer->panel(p, event, arg);
    if (event == RV_PANEL_ROW) {
        p->label = ui_tr(p->label);
        if (p->value) p->value = ui_tr(p->value);
    }
    return result;
}

/* Classic and the shell edit one sorting policy, owned by the library. */
static struct rv_sort_choices sorting;

static void sync_sorting(void)
{
    renew_shell->sorting->read(&sorting);
    if (!g_lib.track_count) return;
    int dates = sorting.list[RV_SORT_FLOW] == RV_ALBUM_ADDED ||
                sorting.list[RV_SORT_ALBUMS] == RV_ALBUM_ADDED ||
                sorting.list[RV_SORT_BY_ARTIST] == RV_ARTIST_ADDED ||
                sorting.list[RV_SORT_SONGS] == RV_SONG_ADDED;
    if (!browse_sort(sorting, dates ? player_dates() : NULL))
        notice("Setting unavailable");
}

static void sync_scrobbling(int change)
{
    const struct rv_playback_log *log = renew_shell->playback_log;
    int want = g_shell.settings.scrobbling;
    if (change)
        log->set_scrobbling(want);
    g_shell.settings.scrobbling = log->scrobbling();
    if (change && g_shell.settings.scrobbling != want)
        notice("Could not change playback log");
}

static void clock_format(void)
{
    void *prefs = PreferencesService_Get();
    g_shell.status.clock_24 = preference(prefs, 0x60a8) == Preference_TimeFormat24;
    g_shell.status.hide_time = preference(prefs, 0x60ac) == 0x602f;
}

static int adopt_modes(void)
{
    unsigned shuffle, repeat;
    if (!player_active_modes(&shuffle, &repeat)) return 0;
    g_shell.settings.shuffle = shuffle;
    g_shell.settings.repeat = repeat;
    return 1;
}

int panel_speed(struct rv_panel *p, int event, int arg)
{
    uint8_t choice = g_shell.settings.spoken_quarters;
    int result = ui_speed_panel(p, event, arg, &choice);
    if (choice != g_shell.settings.spoken_quarters) {
        if (rv_setting_write(renew_shell->owner, KEY_SPOKEN_RATE, RV_SETTING_TYPE_BLOB,
                             &choice, sizeof choice) != RV_OK)
            return RV_PANEL_UNAVAILABLE;
        g_shell.settings.spoken_quarters = choice;
        spoken_rate(choice);
    }
    return result;
}

static int panel_book_settings(struct rv_panel *p, int event, int arg)
{
    ui_book_prefs_t prefs = g_shell.settings.books;
    int result = ui_book_panel(p, event, arg, &prefs);
    if (event == RV_PANEL_SELECT && result == RV_PANEL_OK) {
        if (rv_setting_write(renew_shell->owner, KEY_BOOKS, RV_SETTING_TYPE_BLOB, &prefs, sizeof prefs) != RV_OK)
            return RV_PANEL_UNAVAILABLE;
        g_shell.settings.books = prefs;
    }
    return result;
}

static void load_settings(void)
{
    ui_settings_t *s = &g_shell.settings;
    /* Reads truncate to capacity. Request one extra byte to reject longer records. */
    unsigned bytes;
    int installed = theme_open(&g_shell);
    g_manual_light = g_shell.themes.options[g_shell.themes.active].menu_light;
    for (unsigned i = 0; i < RV_COUNT(display_options); ++i) {
        const struct display_option *option = &display_options[i];
        unsigned value = rv_setting_get_int(renew_shell->owner, option->key);
        *option->value = value < option->count ? value : 0;
    }
    if (installed) {
        if (g_schedule && rv_setting_set_int(renew_shell->owner, KEY_SCHEDULE, 0) == RV_OK) g_schedule = 0;
        style_reset();
        if (theme_save(&g_shell)) rv_setting_flush();
    }
    g_shell.themes.automatic = g_schedule != 0;
    theme_prepare(&g_shell);
    uint8_t rate[2];
    s->spoken_quarters = rv_setting_read(renew_shell->owner, KEY_SPOKEN_RATE, rate, sizeof rate) == 1 &&
                         ui_rate_label(rate[0]) ? rate[0] : 4;
    spoken_rate(s->spoken_quarters);
    uint8_t books[sizeof(s->books) + 1];
    bytes = rv_setting_read(renew_shell->owner, KEY_BOOKS, books, sizeof books);
    ui_shell_load_books(&g_shell, books, bytes);
    uint8_t shortcuts[sizeof(s->shortcuts) + 1];
    bytes = rv_setting_read(renew_shell->owner, KEY_SHORTCUTS, shortcuts, sizeof shortcuts);
    ui_shell_load_shortcuts(&g_shell, shortcuts, bytes);
    uint8_t menus[sizeof(s->menus) + 1];
    bytes = rv_setting_read(renew_shell->owner, KEY_MENUS, menus, sizeof menus);
    ui_shell_load_menus(&g_shell, menus, bytes);
    s->continuous = rv_setting_get_int(renew_shell->owner, KEY_PLAY_MODE) == 1;
    s->provider_index = renew_shell->settings_provider;
    s->system_label = rv_ui_settings_label;
    s->native_value = native_value;
    clock_format();
    uint8_t modes[2];
    if (rv_setting_read(renew_shell->owner, KEY_MODES, modes, sizeof modes) == sizeof modes &&
        modes[0] <= 2 && modes[1] <= 2) {
        s->shuffle = modes[0];
        s->repeat = modes[1];
    }
    void *prefs = PreferencesService_Get();
    if (prefs) {
        uint32_t clicker = preference(prefs, Preference_Clicker);
        for (unsigned i = 0; i < RV_COUNT(clickers); i++)
            if (clicker == clickers[i]) s->clicker = i;
        sync_eq(prefs);
        uint32_t light = preference(prefs, PREF_BACKLIGHT);
        for (unsigned i = 0; i < RV_COUNT(backlights); ++i)
            if (light == backlights[i])
                s->backlight_idx = i;
    }
    if (!adopt_modes()) player_modes(s->shuffle, s->repeat);
}

static void save_modes(void)
{
    const uint8_t modes[] = {g_shell.settings.shuffle, g_shell.settings.repeat};
    rv_setting_write(renew_shell->owner, KEY_MODES, RV_SETTING_TYPE_BLOB, modes, sizeof modes);
}

static void apply_setting(unsigned row)
{
    const ui_settings_t *s = &g_shell.settings;
    switch (row) {
    case UI_SETTING_SHUFFLE:
    case UI_SETTING_REPEAT:
        player_modes(s->shuffle, s->repeat);
        save_modes();
        break;
    case UI_SETTING_EQ:
        /* The equalizer owns the extra row. Never send it to the stock
         * model if the custom editor fails to open. */
        if (s->eq_preset == UI_EQ_CUSTOM &&
            ui_panel_open(&g_shell, equalizer_panel, UI_SETTING_EQ) != RV_PANEL_OK) {
            sync_eq(PreferencesService_Get());
            notice("Setting unavailable");
            break;
        }
        SettingsModel_SelectEQMenuIndex(SettingsModel_GetInstance(), s->eq_preset);
        break;
    case UI_SETTING_BACKLIGHT:
        set_preference(PreferencesService_Get(), PREF_BACKLIGHT, backlights[s->backlight_idx]);
        break;
    case UI_SETTING_CLICKER:
        set_preference(PreferencesService_Get(), Preference_Clicker, clickers[s->clicker]);
        SettingsModel_NotifyClicker(SettingsModel_GetInstance());
        break;
    case UI_SETTING_PLAY_MODE:
        if (rv_setting_set_int(renew_shell->owner, KEY_PLAY_MODE, s->continuous) != RV_OK)
            notice("Could not save play mode");
        else
            rv_setting_flush();
        break;
    case UI_SETTING_SCROBBLING:
        sync_scrobbling(1);
        break;
    }
}

/* A failed write must not pop straight back into the shell, or later save
 * an interface change that we already told the listener failed. */
static int select_interface(int classic)
{
    renew_owner owner = renew_shell->owner;
    int before = rv_setting_get_int(owner, KEY_CLASSIC);
    if (before == classic) return 1;
    if (rv_setting_set_int(owner, KEY_CLASSIC, classic) != RV_OK) return 0;
    if (rv_setting_commit(owner) == RV_OK) return 1;
    rv_setting_set_int(owner, KEY_CLASSIC, before);
    rv_setting_flush();
    return 0;
}

static void on_open(const struct rv_context *ctx)
{
    (void)ctx;
    /* A failed open pops back to the native main menu. Don't immediately
     * auto-push it again. A manual open may retry, without changing prefs. */
    g_launch_blocked = 1;
    rv_timer_cancel(renew_shell->owner, &g_launch);
    release_resources();
    renew_language_open();

    renew_boot_ring_init(&g_boot_ring, ++g_boot_seq);
    renew_boot_ring_push(&g_boot_ring, BOOT_STAGE_INIT,
                         Clock_GetMicroseconds(), rv_heap_free_bytes());

    /* Allocate 320x240 RGB565 BMap on demand via rv_alloc. */
    uint32_t bmap_bytes = RV_CANVAS_BMAP_BYTES(UI_FB_W, UI_FB_H);
    g_bmap = rv_alloc(renew_shell->owner, bmap_bytes);
    if (g_bmap)
        g_fb_pixels = rv_canvas_bmap(g_bmap, UI_FB_W, UI_FB_H);
    renew_boot_ring_push(&g_boot_ring, BOOT_STAGE_FB,
                         Clock_GetMicroseconds(), g_bmap ? bmap_bytes : 0u);

    if (!g_fb_pixels || !ui_font_open(renew_shell->owner)) {
        release_resources();
        rv_ui_pop(renew_shell->owner);
        return;
    }
    load_library_db();
    renew_boot_ring_push(&g_boot_ring, BOOT_STAGE_LIBRARY,
                         Clock_GetMicroseconds(), g_lib.track_count);

    ui_shell_init(&g_shell, &g_lib);
    style_open();
    load_settings();
    sync_sorting();
    if (g_db_mounted) {
        listening_open();
        audio_open();
    }
    /* Music and transport take precedence. A missing art worker uses the
     * ordinary themed placeholders, never a failed or empty catalog. */
    if (g_lib.total_albums) {
        g_art_worker = rv_alloc(renew_shell->owner, sizeof(*g_art_worker));
        if (g_art_worker) art_worker_init(g_art_worker, NULL, NULL);
    }
    if (g_db_mounted) browse_providers(g_art_worker, notice);
    g_shell.progress_bg = rv_alloc(renew_shell->owner, PROGRESS_BYTES);
    if (g_art_worker) {
        /* Preserve native read-ahead, player and UI headroom. The fixed LRU
         * still works when the heap is small or fragmented. */
        uint32_t bytes = sizeof(struct art_preview) * g_lib.album_count;
        if (bytes && rv_heap_free_bytes() >= PREVIEW_HEAP_RESERVE + bytes)
            art_worker_set_previews(g_art_worker, rv_alloc(renew_shell->owner, bytes), g_lib.album_count);
    }
    /* Reads truncate at capacity: reject both short and oversized records. */
    struct { ui_wheel_prefs_t prefs; uint8_t extra; } saved;
    if (rv_setting_read(renew_shell->owner, KEY_WHEEL, &saved, sizeof saved) == sizeof saved.prefs &&
        ui_wheel_valid(&saved.prefs))
        g_shell.settings.wheel = saved.prefs;
    uint32_t now = Clock_GetMicroseconds();
    g_shell.random_state = now;
    g_last_input = now;
    g_status_at = now - 1000000u;
    sync_live_status(now, UI_OVERLAY_NONE, 1);
    renew_boot_ring_push(&g_boot_ring, BOOT_STAGE_UI,
                         Clock_GetMicroseconds(), g_art_worker ? 1u : 0u);

    g_open = 1u;
    g_frame_ready = 0u;
    g_timer_period_ms = 0u;
    g_art_suspended = false;
    g_art_cache.scanning = g_art_worker && g_lib.album_count;
    if (g_art_worker && !g_shell.status.is_playing)
        display_prime(&g_shell, g_art_worker);
    g_prime_total = g_art_worker ? g_art_worker->queue_count : 0;
    g_art_cache.preparing = g_prime_total != 0;
    g_prime_start = g_progress_at = Clock_GetMicroseconds();
    set_timer_period(g_art_cache.preparing ? RENEW_TICK_PREPARE_MS : RENEW_TICK_IDLE_MS);
    if (!g_timer) {
        release_resources();
        rv_ui_pop(renew_shell->owner);
        return;
    }
    g_launch_blocked = 0;
    /* Only a successful manual entry selects RenewOS for subsequent boots. */
    if (!select_interface(0)) notice("Setting unavailable");
    else if (!g_art_cache.preparing && g_library_issue) notice(g_library_issue);
    else redraw();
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
    rv_timer_cancel(renew_shell->owner, &g_launch);
    release_resources();
    player_unload();
    renew_shell = NULL;
}

static void render_frame(void)
{
    ui_fb_t fb = {g_fb_pixels, UI_FB_W, UI_FB_H};
    if (g_art_cache.preparing) {
        ui_draw_art_progress(&g_shell, &fb, g_prime_total - g_art_worker->queue_count, g_prime_total);
        return;
    }
    display_art(&g_shell, g_art_worker, g_albums, false);
    ui_shell_render(&g_shell, &fb);
    display_painted(&g_motion, &g_shell);
}

static void on_draw(const struct rv_context *ctx, int width, int height)
{
    if (width <= 0 || height <= 0)
        return;

    /* A popped canvas gets a final draw before closed. A framebuffer alone
     * does not mean the font service, catalog and shell are ready. */
    if (!g_open) {
        if (!ctx->controller)
            return;
        struct rv_rect r = {0, 0, (int16_t)width, (int16_t)height};
        rv_gfx_fill(&r, RV_RGB(0, 0, 0));
        rv_gfx_text(16, 16, RV_FONT_TEXT, RV_RGB(255, 255, 255),
                    rv_text(renew_shell->owner, RV_TEXT(low_memory)));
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

static void screen_changed(void)
{
    jump_cancel(&g_jump);
    if (!theme_prepare(&g_shell)) notice("Theme artwork unavailable");
    if (ui_shell_screen(&g_shell) == UI_SCREEN_NOW_PLAYING)
        sync_live_status(Clock_GetMicroseconds(), UI_OVERLAY_NONE, 1);
    else if (g_shell.panel_fn != panel_book_chapters) {
        book_close();
        g_shell.playback.book = (ui_book_status_t){0};
    }
    update_art();
    redraw();
}

int panel_basics(struct rv_panel *, int, int);
int panel_clock(struct rv_panel *, int, int);
int panel_device(struct rv_panel *, int, int);

uint64_t panel_shared_bytes(void)
{
    return g_shared_bytes;
}

unsigned panel_media_count(unsigned index)
{
    switch (index) {
    case 0: return g_lib.track_count;
    case 1: return g_lib.artist_count;
    case 2: return g_lib.album_count;
    case 3: return g_lib.genre_count;
    case 4: return g_books;
    case 5: return g_spoken.track_count - g_books;
    default: return 0;
    }
}

/* System settings providers use shared text pools, but some ship English
 * only. Fill gaps in their UI labels, never third-party dynamic content. */
static int system_panel(struct rv_panel *p, int event, int arg)
{
    static int bundled;
    if (event == RV_PANEL_OPEN) {
        const char *name = rv_ui_settings_label(arg);
        bundled = name && (!strcmp(name, "USB Mode") || !strcmp(name, "USB Debug") ||
                           !strcmp(name, "RenewOS Info") || !strcmp(name, "Sorting") ||
                           !strcmp(name, "Playback Log"));
    }
    int result = rv_ui_settings_panel(renew_shell->owner, p, event, arg);
    if (bundled && event == RV_PANEL_ROW && result == RV_PANEL_OK) {
        p->label = ui_tr(p->label);
        if (p->value) {
            const char *suffix = p->value;
            unsigned columns = 0;
            while (*suffix >= '0' && *suffix <= '9')
                columns = 10 * columns + (*suffix++ - '0');
            if (suffix != p->value && !strcmp(suffix, " Columns")) {
                static char count[64];
                rv_format(count, sizeof count, rv_text(renew_shell->owner, RV_TEXT(column_count)), columns);
                p->value = count;
            } else {
                p->value = ui_tr(p->value);
            }
        }
    }
    return result;
}

static void enter_panel(rv_panel_fn provider, int arg)
{
    destination = STAY;
    if (ui_panel_open(&g_shell, provider, arg) == RV_PANEL_UNAVAILABLE)
        notice("Setting unavailable");
    screen_changed();
}

static void panel_key(int event)
{
    rv_panel_fn provider = g_shell.panel_fn;
    int result = ui_panel_event(&g_shell, event, g_shell.panel.selected);
    if (event == RV_PANEL_SELECT && provider == system_panel)
        sync_sorting();
    if (provider == panel_clock) {
        clock_format();
        uint32_t now = Clock_GetMicroseconds();
        g_status_at = now - 1000000u;
        sync_live_status(now, UI_OVERLAY_NONE, 1);
    }
    if (result == RV_PANEL_CLOSE) {
        rv_setting_flush();
        if (provider == system_panel) sync_scrobbling(0);
        if (provider == equalizer_panel) sync_eq(PreferencesService_Get());
        if (provider == panel_letters && letter_selection() >= 0) {
            ui_shell_adjust(&g_shell, letter_selection() - ui_shell_selected(&g_shell));
            ui_shell_tick(&g_shell, UINT32_MAX);
        }
        if (destination == SHOW_ALBUM) ui_show_album(&g_shell, destination_id);
        if (destination == SHOW_ARTIST) ui_show_artist(&g_shell, destination_id);
        if (destination == SHOW_PLAYER) {
            adopt_modes();
            ui_shell_shortcut(&g_shell, UI_SHORTCUT_NOW_PLAYING);
        }
        destination = STAY;
        if (ui_shell_screen(&g_shell) == UI_SCREEN_QUEUE) update_queue(0, 1);
    } else if (result == RV_PANEL_UNAVAILABLE) {
        notice("Setting unavailable");
    }
    screen_changed();
}

static int start_selection(const uint16_t *order, unsigned first, unsigned count, unsigned selected)
{
    ui_index_t albums = ui_album_scope(&g_shell);
    if (albums.count < 2)
        return player_start(order, first, count, selected);
    unsigned track = first + selected; /* album tracks are consecutive */
    if (!albums.order)
        return player_start(NULL, 0, g_lib.track_count, track);
    unsigned at = UINT32_MAX;
    count = ui_album_tracks(&g_lib, albums, NULL, track, &at);
    if (at >= count || count > UINT16_MAX) return 0;
    uint16_t *ids = rv_alloc(renew_shell->owner, count * sizeof(*ids));
    if (!ids) return 0;
    ui_album_tracks(&g_lib, albums, ids, 0, NULL);
    int ok = player_start(ids, 0, count, at);
    rv_free(renew_shell->owner, ids);
    return ok;
}

static int insert_selection(unsigned action, int once)
{
    static const enum player_insert where[] = {
        PLAYER_INSERT, PLAYER_NEXT, PLAYER_LAST, PLAYER_SHUFFLED, PLAYER_REPLACE
    };
    ui_index_t t = g_shell.target;
    if (!g_shell.target_albums)
        return player_insert(t.order, t.first, t.count, where[action], once);

    unsigned count = ui_album_tracks(&g_lib, t, NULL, 0, NULL);
    if (!count || count > UINT16_MAX) return 0;
    uint16_t *ids = rv_alloc(renew_shell->owner, count * sizeof(*ids));
    if (!ids) return 0;
    ui_album_tracks(&g_lib, t, ids, 0, NULL);
    int ok = player_insert(ids, 0, count, where[action], once);
    rv_free(renew_shell->owner, ids);
    return ok;
}

static void view_queue(int focus)
{
    if (update_queue(focus, 1) < 0) {
        ui_shell_handle_key(&g_shell, UI_KEY_MENU);
        notice("Queue unavailable");
    }
}

static void change_display(const struct display_option *option)
{
    unsigned next = (*option->value + 1) % option->count;
    if (rv_setting_set_int(renew_shell->owner, option->key, next) != RV_OK) {
        notice("Setting unavailable");
        return;
    }
    *option->value = next;
    if (option->key == KEY_SCHEDULE) {
        g_shell.themes.automatic = next != 0;
        g_shell.settings.appearance.light = scheduled_light(g_shell.status.hour);
    }
    redraw();
}

static void select_row(void)
{
    ui_screen_t screen = ui_shell_screen(&g_shell);
    unsigned row = ui_shell_selected(&g_shell);
    int context = g_shell.stack[g_shell.depth - 1].context_idx;
    enum ui_spoken_menu spoken = ui_home_spoken(&g_shell);
    if (spoken != UI_SPOKEN_NONE) {
        if (!g_db_mounted) notice(music_state());
        else enter_panel(spoken == UI_BOOKS ? panel_books : panel_podcasts, 0);
        return;
    }
    if (screen == UI_SCREEN_EXPLORE) {
        static const rv_panel_fn screens[UI_EXPLORE_COUNT] = {
            [UI_EXPLORE_SEARCH] = panel_search, [UI_EXPLORE_FOLDERS] = panel_folders,
            [UI_EXPLORE_LISTENING] = panel_listening, [UI_EXPLORE_PLAYLISTS] = panel_sets,
            [UI_EXPLORE_TRACK] = panel_song, [UI_EXPLORE_HEALTH] = panel_health
        };
        if (row != UI_EXPLORE_HEALTH && !g_db_mounted) notice(music_state());
        else if (row == UI_EXPLORE_TRACK && g_shell.playback.track_index < 0) notice("Not Playing");
        else enter_panel(screens[row], row == UI_EXPLORE_PLAYLISTS ? -1 : g_shell.playback.track_index);
        return;
    }
    if (screen == UI_SCREEN_SETTINGS) {
        if (row == UI_GROUP_SOUND) {
            g_shell.settings.hide_volume_limit = !rv_ui_settings_visible(RV_SETTINGS_VOLUME_LIMIT);
            sync_eq(PreferencesService_Get());
        } else if (row == UI_GROUP_SYSTEM) {
            g_shell.settings.hide_radio = !rv_ui_settings_visible(RV_SETTINGS_RADIO_REGIONS);
        } else if (row == UI_GROUP_LIBRARY) {
            sync_scrobbling(0);
        }
    }
    if (screen == UI_SCREEN_SETTING_GROUP) {
        int setting = ui_setting_at(&g_shell, row);
        if (setting < 0) {
            notice("Setting unavailable");
            return;
        }
        if (setting >= UI_SETTING_COUNT) {
            enter_panel(system_panel, setting - UI_SETTING_COUNT);
            return;
        }
        row = setting;
        const struct display_option *option = display_option(setting);
        if (option) {
            change_display(option);
            return;
        }
        static const rv_panel_fn screens[UI_SETTING_COUNT] = {
            [UI_SETTING_SLEEP] = panel_sleep,
            [UI_SETTING_STYLE] = panel_style, [UI_SETTING_AUDIO] = panel_audio,
            [UI_SETTING_HEALTH] = panel_health, [UI_SETTING_SPEED] = panel_speed,
            [UI_SETTING_AUDIOBOOKS] = panel_book_settings
        };
        if (screens[row]) {
            if (row == UI_SETTING_AUDIO && !g_db_mounted) notice(music_state());
            else enter_panel(screens[row], g_shell.playback.track_index);
            return;
        }
        switch (row) {
        case UI_SETTING_BRIGHTNESS:
        case UI_SETTING_LANGUAGE:
            enter_panel(panel_basics, row);
            return;
        case UI_SETTING_DATE_TIME:
            enter_panel(panel_clock, row);
            return;
        case UI_SETTING_ABOUT:
        case UI_SETTING_RADIO:
        case UI_SETTING_LEGAL:
        case UI_SETTING_RESET:
            enter_panel(panel_device, row);
            return;
        case UI_SETTING_VOLUME:
        case UI_SETTING_VOLUME_LIMIT:
            enter_panel(panel_volume, row == UI_SETTING_VOLUME);
            return;
        case UI_SETTING_VOLUME_CURVE:
            if (!player_volume_toggle_curve()) notice("Setting unavailable");
            else redraw();
            return;
        case UI_SETTING_SOUND_CHECK:
            toggle_sound_check();
            redraw();
            return;
        case UI_SETTING_UI_MODE:
            if (select_interface(1)) rv_ui_pop(renew_shell->owner);
            else notice("Setting unavailable");
            return;
        }
    }
    if (screen == UI_SCREEN_INSERT) {
        int ok = insert_selection(row, context);
        if (ok) {
            ui_shell_handle_key(&g_shell, UI_KEY_MENU);
            ui_shell_handle_key(&g_shell, UI_KEY_MENU);
            sync_live_status(Clock_GetMicroseconds(), UI_OVERLAY_NONE, 1);
            update_art();
        }
        notice(ok ? (context ? "Queued" : "Added to playlist") : "Cannot add selection");
        return;
    }
    if (screen == UI_SCREEN_QUEUE || (screen == UI_SCREEN_ACTIONS && context == UI_SCREEN_QUEUE)) {
        unsigned action = screen == UI_SCREEN_ACTIONS ? row : 0;
        if (screen == UI_SCREEN_ACTIONS)
            ui_shell_handle_key(&g_shell, UI_KEY_MENU);
        row = ui_shell_selected(&g_shell);
        if (update_queue(0, 0) != 0 || row >= g_shell.queue.count) {
            notice("Queue changed");
            return;
        }
        if (action == 4) {
            enter_panel(panel_song, g_shell.queue.order[row]);
            return;
        }
        if (action == 3) {
            enter_panel(panel_sets, -2);
            return;
        }
        if (action == 2) {
            notice(player_queue_keep(row) ? "Saved" : "Queue unavailable");
            return;
        }
        if (action == 1) {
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
            if (g_shell.playback.track_index >= g_lib.track_count &&
                g_shell.playback.overlay == UI_OVERLAY_SEEK) {
                g_shell.playback.overlay = UI_OVERLAY_NONE;
                enter_panel(panel_speed, 0);
                return;
            }
            g_overlay_at = Clock_GetMicroseconds();
            refresh_player(g_overlay_at, g_shell.playback.overlay == UI_OVERLAY_SEEK
                                             ? UI_OVERLAY_NONE : UI_OVERLAY_SEEK, 0);
        }
        return;
    }

    if (screen == UI_SCREEN_ACTIONS && row >= 3) {
        ui_index_t target = g_shell.target;
        int id = target.order ? target.order[target.first] : target.first;
        ui_shell_handle_key(&g_shell, UI_KEY_MENU);
        enter_panel(row == 3 ? panel_letters : panel_song, id);
        return;
    }
    const uint16_t *order;
    unsigned first, count, selected;
    int start = ui_shell_queue(&g_shell, &order, &first, &count, &selected);
    if (start) {
        int ok = screen == UI_SCREEN_HOME ?
            player_start_shuffled(order, first, count, Clock_GetMicroseconds() % count,
                                  g_shell.settings.repeat) :
            start_selection(order, first, count, selected);
        if (!ok) {
            notice("Could not play this selection");
            return;
        }
    }
    ui_menus_t previous = g_shell.settings.menus;
    ui_shell_handle_key(&g_shell, UI_KEY_SELECT);
    if (ui_shell_screen(&g_shell) == UI_SCREEN_QUEUE)
        view_queue(1);
    if (start && screen == UI_SCREEN_HOME)
        save_modes();
    if (screen == UI_SCREEN_MENU_EDITOR || screen == UI_SCREEN_MENU_RESET) {
        const ui_menus_t *menus = &g_shell.settings.menus;
        if (memcmp(&previous, menus, sizeof previous) &&
            rv_setting_write(renew_shell->owner, KEY_MENUS, RV_SETTING_TYPE_BLOB, menus, sizeof *menus) != RV_OK)
            notice("Could not save menu");
    } else if (screen == UI_SCREEN_CLICK_WHEEL) {
        const ui_wheel_prefs_t *w = &g_shell.settings.wheel;
        if (rv_setting_write(renew_shell->owner, KEY_WHEEL, RV_SETTING_TYPE_BLOB, w, sizeof *w) != RV_OK)
            notice("Could not save click wheel");
    } else if (screen == UI_SCREEN_BUTTON_SHORTCUTS) {
        const ui_shortcuts_t *keys = &g_shell.settings.shortcuts;
        if (rv_setting_write(renew_shell->owner, KEY_SHORTCUTS, RV_SETTING_TYPE_BLOB, keys, sizeof *keys) != RV_OK)
            notice("Could not save shortcuts");
    } else if (screen == UI_SCREEN_CHOICE)
        apply_setting(context);
    else if (screen == UI_SCREEN_SETTING_GROUP && ui_shell_screen(&g_shell) == UI_SCREEN_SETTING_GROUP)
        apply_setting(row);
    screen_changed();
}

static void leave_settings(ui_screen_t screen)
{
    if (screen == UI_SCREEN_APPEARANCE || screen == UI_SCREEN_CLICK_WHEEL ||
        screen == UI_SCREEN_BUTTON_SHORTCUTS || screen == UI_SCREEN_MENU_EDITOR ||
        screen == UI_SCREEN_MENU_RESET || screen == UI_SCREEN_PANEL || screen == UI_SCREEN_SETTING_GROUP)
        rv_setting_flush();
    if (screen == UI_SCREEN_PANEL)
        sync_scrobbling(0);
}

static void hold_button(ui_screen_t screen, unsigned button)
{
    static const ui_button_t buttons[] = {
        [RV_BUTTON_MENU] = UI_BUTTON_MENU, [RV_BUTTON_PLAY] = UI_BUTTON_PLAY,
        [RV_BUTTON_CENTER] = UI_BUTTON_CENTER, [RV_BUTTON_PREVIOUS] = UI_BUTTON_PREVIOUS,
        [RV_BUTTON_NEXT] = UI_BUTTON_NEXT
    };
    ui_shortcut_t action = g_shell.settings.shortcuts.action[buttons[button]];
    if (action == UI_SHORTCUT_CONTEXT && screen == UI_SCREEN_PANEL) {
        panel_key(RV_PANEL_HOLD);
        return;
    }
    if (action == UI_SHORTCUT_CONTEXT && screen == UI_SCREEN_NOW_PLAYING &&
        g_shell.playback.overlay == UI_OVERLAY_SEEK && g_shell.playback.track_index >= 0) {
        enter_panel(panel_song, g_shell.playback.track_index);
        return;
    }
    if (action == UI_SHORTCUT_CONTEXT && screen == UI_SCREEN_NOW_PLAYING &&
        g_shell.settings.books.hold_chapters && g_shell.playback.book.active) {
        sync_live_status(Clock_GetMicroseconds(), UI_OVERLAY_NONE, 1);
        if (g_shell.playback.book.active)
            enter_panel(panel_book_chapters, g_shell.playback.track_index);
        else
            screen_changed();
        return;
    }
    if (!ui_shell_shortcut(&g_shell, action))
        return;
    leave_settings(screen);
    if (ui_shell_screen(&g_shell) == UI_SCREEN_QUEUE)
        view_queue(1);
    else if (ui_shell_screen(&g_shell) == UI_SCREEN_SETTINGS)
        sync_scrobbling(0);
    screen_changed();
}

/* Picker controls must never start playback, skip a track or enter seek. */
static void theme_button(unsigned button)
{
    ui_key_t key;
    switch (button) {
    case RV_BUTTON_MENU: key = UI_KEY_MENU; break;
    case RV_BUTTON_CENTER: key = UI_KEY_SELECT; break;
    case RV_BUTTON_PLAY: key = UI_KEY_PLAY; break;
    case RV_BUTTON_PREVIOUS: key = UI_KEY_PREVIOUS; break;
    case RV_BUTTON_NEXT: key = UI_KEY_NEXT; break;
    default: return;
    }
    ui_themes_t *t = &g_shell.themes;
    int apply = key == UI_KEY_SELECT && !t->custom;
    int edit = !t->preview && (key == UI_KEY_SELECT || key == UI_KEY_PREVIOUS || key == UI_KEY_NEXT);
    ui_shell_handle_key(&g_shell, key);
    if (edit) {
        if (apply || t->candidate == t->active) {
            if (apply || (key == UI_KEY_SELECT && t->row == UI_THEME_RESET)) style_reset();
            else if (key == UI_KEY_SELECT && (t->row == UI_THEME_DAY || t->row == UI_THEME_NIGHT))
                style_reset_palette();
            if (apply || key != UI_KEY_SELECT || t->row == UI_THEME_MODE || t->row == UI_THEME_RESET ||
                (t->row == UI_THEME_BACKDROP && ui_theme_get(t, t->active)->image >= 0)) {
                if (g_schedule && rv_setting_set_int(renew_shell->owner, KEY_SCHEDULE, 0) == RV_OK) g_schedule = 0;
                t->automatic = g_schedule != 0;
                g_manual_light = t->options[t->active].menu_light;
            }
        }
        if (!theme_save(&g_shell)) notice("Could not save appearance");
    }
    if (ui_shell_screen(&g_shell) != UI_SCREEN_APPEARANCE) leave_settings(UI_SCREEN_APPEARANCE);
    screen_changed();
}

static int on_input(const struct rv_context *ctx, const struct rv_input *input)
{
    if (!g_open || !input)
        return 0;
    (void)ctx;
    ui_screen_t screen = ui_shell_screen(&g_shell);
    g_last_input = Clock_GetMicroseconds();
    if (g_art_cache.preparing && input->kind != RV_INPUT_HOLD) {
        if (input->kind != RV_INPUT_PRESS)
            return 1;
        /* Menu/Select skips the wait, not the user's next Home action.
         * Transport presses pass through normally, including long presses. */
        art_worker_bump_generation(g_art_worker);
        finish_preparation();
        if (input->button == RV_BUTTON_MENU || input->button == RV_BUTTON_CENTER)
            return 1;
    }
    /* OSOS sends a single long press instead of a release. Once repeating,
     * keep checking the physical switch until it actually comes up. */
    if (input->kind != RV_INPUT_LONG_PRESS && input->kind != RV_INPUT_WHEEL &&
        input->kind != RV_INPUT_MOTION)
        jump_cancel(&g_jump);
    if (input->kind == RV_INPUT_MOTION && screen == UI_SCREEN_NOW_PLAYING)
        return 0; /* Keep the native accumulator for volume and seeking. */
    if (input->kind != RV_INPUT_WHEEL && input->kind != RV_INPUT_MOTION)
        g_shell.gesture = (ui_wheel_state_t){0};
    if (input->kind == RV_INPUT_WHEEL || input->kind == RV_INPUT_MOTION) {
        int steps = input->delta;
        if (!steps)
            return 1;
        if (steps < -RENEW_WHEEL_CLAMP) steps = -RENEW_WHEEL_CLAMP;
        if (steps > RENEW_WHEEL_CLAMP) steps = RENEW_WHEEL_CLAMP;
        if (screen == UI_SCREEN_NOW_PLAYING) {
            int seek = g_shell.playback.overlay == UI_OVERLAY_SEEK;
            int ok = !seek || player_seek(steps * 5);
            if (!seek && player_volume(steps)) {
                enter_panel(panel_volume, 2);
                return 1;
            }
            g_overlay_at = Clock_GetMicroseconds();
            refresh_player(g_overlay_at, seek ? UI_OVERLAY_SEEK : UI_OVERLAY_VOLUME, 1);
            if (!ok)
                notice("Seek unavailable");
            return 1;
        }
        uint32_t now = g_last_input;
        int moved = input->kind == RV_INPUT_MOTION
                    ? ui_shell_wheel(&g_shell, input->delta, now)
                    : ui_shell_adjust(&g_shell, steps);
        if (!moved) return 1;
        jump_cancel(&g_jump);
        g_button_down = 0;
        /* Field editors handle their own feedback (e.g. native brightness). */
        if (screen != UI_SCREEN_PANEL || !(g_shell.panel.flags & RV_PANEL_ADJUST))
            wheel_click();
        wheel_changed(now);
        return 1;
    } else if (input->kind == RV_INPUT_HOLD) {
        g_shell.status.is_hold = input->delta != 0;
        g_button_down = 0;
        if (g_shell.status.is_hold && g_screen_off_on_lock)
            backlight_off();
    } else if (input->kind == RV_INPUT_PRESS) {
        /* OSOS ends a gesture with either release or long press. Deferring
         * taps prevents a held Play from starting a track or toggling it. */
        g_button_down = input->button + 1;
        if ((input->button == RV_BUTTON_NEXT || input->button == RV_BUTTON_PREVIOUS) &&
            (browse_can_jump(&g_shell) || spoken_list())) {
            int right = input->button == RV_BUTTON_NEXT;
            int key = right ? UI_BUTTON_NEXT : UI_BUTTON_PREVIOUS;
            if (g_shell.settings.shortcuts.action[key] == UI_SHORTCUT_OFF) {
                jump_start(&g_jump, right ? 1 : -1,
                           right ? WheelButton_Next : WheelButton_Previous, g_last_input);
                set_timer_period(RENEW_TICK_ANIM_MS);
            }
        }
        return 1;
    } else if (input->kind == RV_INPUT_RELEASE || input->kind == RV_INPUT_LONG_PRESS) {
        if (g_button_down != input->button + 1)
            return 1;
        g_button_down = 0;
        g_shell.notice = NULL;
        if (input->kind == RV_INPUT_LONG_PRESS) {
            if (g_jump.dir) return 1;
            hold_button(screen, input->button);
            return 1;
        }
        if (screen == UI_SCREEN_APPEARANCE) {
            theme_button(input->button);
            return 1;
        }
        switch (input->button) {
        case RV_BUTTON_CENTER:
            if (screen == UI_SCREEN_PANEL)
                panel_key(RV_PANEL_SELECT);
            else
                select_row();
            return 1;
        case RV_BUTTON_MENU:
            if (screen == UI_SCREEN_HOME)
                return 1;
            if (screen == UI_SCREEN_PANEL) {
                panel_key(RV_PANEL_BACK);
                return 1;
            }
            leave_settings(screen);
            ui_shell_handle_key(&g_shell, UI_KEY_MENU);
            if (ui_shell_screen(&g_shell) == UI_SCREEN_QUEUE)
                view_queue(0);
            screen_changed();
            return 1;
        case RV_BUTTON_PLAY:
            if (screen == UI_SCREEN_PANEL) {
                panel_key(RV_PANEL_PLAY);
                return 1;
            }
            if (screen == UI_SCREEN_ALBUMS || screen == UI_SCREEN_COVER_FLOW) {
                ui_shell_handle_key(&g_shell, UI_KEY_PLAY);
                if (ui_shell_screen(&g_shell) == UI_SCREEN_ALBUM_TRACKS)
                    select_row();
                return 1;
            }
            player_toggle();
            refresh_player(Clock_GetMicroseconds(), g_shell.playback.overlay, 0);
            return 1;
        case RV_BUTTON_NEXT:
        case RV_BUTTON_PREVIOUS: {
            int dir = input->button == RV_BUTTON_NEXT ? 1 : -1;
            if (screen == UI_SCREEN_COVER_FLOW) {
                if (ui_shell_adjust(&g_shell, dir))
                    wheel_changed(Clock_GetMicroseconds());
            } else if (cfw_disk_idle()) {
                /* Refresh before choosing a marker: the native clock or file
                 * may already have crossed a boundary since the last tick. */
                refresh_player(Clock_GetMicroseconds(), UI_OVERLAY_NONE, 0);
                int step = book_step(dir);
                if (step < 0) notice("Seek unavailable");
                else if (!step) {
                    player_step(dir);
                    refresh_player(Clock_GetMicroseconds(), UI_OVERLAY_NONE, 0);
                }
            }
            return 1;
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

/* Never construct UI services during system startup. The native main menu has
 * to finish its own layout before the navigation stack can accept a push. */
static void launch(void *arg)
{
    (void)arg;
    g_launch = NULL;
    void *manager = UI_LayoutManager_Instance;
    /* The selected row may use a generated pane layout. The parent screen
     * identity stays the same for all of its layouts. */
    if (!g_open && !g_launch_blocked && manager && !rv_setting_get_int(renew_shell->owner, KEY_CLASSIC) &&
        RV_FIELD(manager, LayoutManager_screen, uint32_t) == RES_MainMenus_Main_Screen)
        rv_ui_push(renew_shell->owner, "shell", NULL);
}

static uint32_t layout_shown(void *manager, void *layout, const void *next)
{
    uint32_t result = rv_hook_next(next, (uintptr_t)manager, (uintptr_t)layout, 0, 0, 0, 0);
    if (!g_open && !g_launch_blocked && !g_launch && manager && manager == UI_LayoutManager_Instance &&
        !rv_setting_get_int(renew_shell->owner, KEY_CLASSIC))
        g_launch = rv_timer_start(renew_shell->owner, 1, 0, launch, NULL);
    return result;
}

static const struct rv_hook hooks[] = {
    SPOKEN_RATE_HOOKS,
    RV_HOOK_FILTER(RV_SITE_UI_DisplayPreparedLayout_call, layout_shown),
    RV_HOOK_FILTER(RV_SITE_MediaPlayer_AdvanceFinish_call, player_track_finished),
    RV_HOOK_FILTER(RV_SITE_MediaPlayer_ReleaseFinish_call, player_track_finished),
    RV_HOOK_FILTER(RV_SITE_TrackLoader_OpenUpcoming_OpenStream_call, audio_upcoming),
    RV_HOOK_FILTER_AT(RV_SITE_AudioOutputQueue_Get_call, audio_output, RV_AUDIO_STAGE_DITHER - 1),
    RV_HOOK_FILTER_AT(RV_SITE_AudioOutputQueue_Get_call, player_volume_output,
                      RV_AUDIO_STAGE_DITHER + 1),
};

static const struct rv_setting settings[] = {
    RV_SETTING_BOOL(KEY_CLASSIC, RV_TEXT(menu_entry), 0),
    RV_SETTING_BOOL(KEY_PLAY_MODE, RV_TEXT(continue_albums), 0),
};

static const struct rv_screen screens[] = {
    RV_SCREEN_CANVAS("shell", 0, on_draw, on_input,
                     .wheel_motion = 1, .menu_hold = 1,
                     .opened = on_open, .closed = on_close),
};
static const struct rv_menu_entry entries[] = {
    RV_MENU_ENTRY(RV_MENU_MAIN, RV_MAIN_MUSIC,
                  RV_ROW_PUSH(RV_TEXT(menu_entry), "shell"),
                  .pane = RV_PANE(.caption = RV_TEXT(menu_caption))),
};

static void settings_changed(uint16_t key)
{
    player_volume_settings(key);
    if (key != RV_SETTING_KEY_ALL || !g_open) return;
    /* Reset is dispatched while the native confirmation panel is on stack.
     * Preserve its navigation state; drop all preference-derived state. */
    if (g_db_mounted) {
        listening_close();
        audio_close();
        listening_open();
        audio_open();
    }
    style_close();
    style_open();
    theme_close(&g_shell);
    g_shell.settings.shuffle = 0;
    g_shell.settings.repeat = 2;
    g_shell.settings.wheel = UI_WHEEL_DEFAULTS;
    load_settings();
    sync_sorting();
    sync_scrobbling(0);
    redraw();
}

static const struct rv_descriptor shell = {
    .size = sizeof shell,
    .unload = on_unload,
    .setting_changed = settings_changed,
    RV_HOOKS(hooks),
    RV_SETTINGS(settings),
    RV_SCREENS(screens),
    RV_ENTRIES(entries),
};

const struct rv_descriptor *renew_system_entry(struct renew_system_context *context)
{
    /* A partial system must stay in the native UI, never expose a partially
     * functional Home or save independent copies of system preferences. */
    if (!context || !context->owner || !context->settings_provider ||
        !context->equalizer || !context->equalizer->panel ||
        !context->sorting || !context->sorting->read || !context->sorting->set ||
        !context->playback_log || !context->playback_log->scrobbling ||
        !context->playback_log->set_scrobbling)
        return NULL;
    renew_shell = context;
    return &shell;
}
