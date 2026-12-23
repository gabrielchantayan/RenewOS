/* SPDX-License-Identifier: GPL-3.0-only */
/* End-to-end integration test combining all four RenewOS subsystems:
 *   1. boot_diag (A/B safe-boot slot selection, breadcrumb ring, 2px boot bar)
 *   2. renew_db  (Rockbox Album Artist precedence, non-fragmented albums, zero-copy mount)
 *   3. art_worker + ui_shell (non-blocking LRU cover decode -> 320x240 RGB565 renders)
 *   4. usb_msc + usb_debug_proto (pure single-config MSC trial watchdog + CRC32 file upload) */

#ifdef __APPLE__
#define _DARWIN_C_SOURCE
#else
#define _POSIX_C_SOURCE 200809L
#endif
#include <assert.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <fcntl.h>
#include <sys/stat.h>
#include <unistd.h>

#include "art_worker.h"
#include "boot_diag.h"
#include "browse.h"
#include "display.h"
#include "renew_db.h"
#include "ui_locale.h"
#include "ui_shell.h"
#include "usb_debug_proto.h"
#include "usb_msc.h"
#include "volume.h"

static void *host_alloc(void *ctx, size_t bytes)
{
    (void)ctx;
    return malloc(bytes);
}

static void host_free(void *ctx, void *ptr)
{
    (void)ctx;
    free(ptr);
}

static uint16_t fb_pixels[UI_FB_W * UI_FB_H];
static struct art_worker g_worker;

static enum art_decode_result synth_decode(void *ctx, uint32_t album_id,
                                           enum art_slot_kind kind,
                                           uint16_t *out_pixels,
                                           uint16_t w, uint16_t h)
{
    const struct rdb *db = (const struct rdb *)ctx;
    const struct rdb_album *al = rdb_get_album(db, album_id);
    if (!al || al->art_kind == RDB_ART_NONE)
        return ART_DECODE_NO_ART;
    (void)kind;
    for (uint16_t y = 0; y < h; y++) {
        for (uint16_t x = 0; x < w; x++) {
            uint8_t r = (uint8_t)((x * 255u) / w);
            uint8_t g = (uint8_t)((y * 255u) / h);
            uint8_t b = (uint8_t)((album_id * 73u) & 0xffu);
            out_pixels[(size_t)y * w + x] = UI_RGB565(r, g, b);
        }
    }
    return ART_DECODE_OK;
}

static uint32_t ready_callbacks = 0;
static void on_art_ready(void *ctx, uint32_t album_id, enum art_slot_kind kind,
                         const uint16_t *pixels, bool has_art)
{
    (void)ctx;
    (void)album_id;
    (void)kind;
    (void)pixels;
    if (has_art)
        ready_callbacks++;
}

static void down(ui_shell_t *sh, unsigned rows)
{
    while (rows--) ui_shell_handle_key(sh, UI_KEY_DOWN);
}

static void highlight_setting(ui_shell_t *sh, int group, int setting)
{
    assert(ui_shell_screen(sh) == UI_SCREEN_SETTINGS);
    ui_shell_adjust(sh, group - ui_shell_selected(sh));
    ui_shell_handle_key(sh, UI_KEY_SELECT);
    assert(ui_shell_screen(sh) == UI_SCREEN_SETTING_GROUP);
    while (ui_setting_at(sh, ui_shell_selected(sh)) != setting)
        assert(ui_shell_adjust(sh, 1));
}

static int provider_index(int group, int row)
{
    /* Providers interleaved in registry order, not display order. */
    static const int system[] = {0, 2, 4};
    if (group == UI_GROUP_SYSTEM) return row < 0 ? 3 : system[row];
    if (group == UI_GROUP_LIBRARY) return row < 0 ? 2 : 1 + row * 2;
    return row < 0 ? 0 : -1;
}

static const char *provider_label(uint32_t index)
{
    static const char *const labels[] = {"USB Mode", "Sorting", "USB Debug", "Playback Log", "RenewOS Info"};
    return labels[index];
}

static void test_settings_groups(ui_fb_t *fb)
{
    ui_shell_t sh;
    ui_shell_init(&sh, NULL);
    sh.settings.provider_index = provider_index;
    sh.settings.system_label = provider_label;
    sh.settings.hide_volume_limit = sh.settings.hide_radio = 1;
    ui_shell_goto(&sh, UI_SCREEN_SETTINGS, -1);
    ui_shell_adjust(&sh, INT32_MAX);
    assert(ui_shell_selected(&sh) == UI_GROUP_SYSTEM && !ui_shell_scroll(&sh));
    assert(UI_GROUP_COUNT <= ui_visible_rows(&sh, UI_SCREEN_SETTINGS));
    ui_shell_handle_key(&sh, UI_KEY_SELECT);
    ui_shell_render(&sh, fb);
    /* With radio hidden, USB goes immediately below Date & Time. */
    assert(ui_setting_at(&sh, 3) == UI_SETTING_COUNT);
    assert(ui_setting_at(&sh, 4) == UI_SETTING_COUNT + 2);
    assert(ui_setting_at(&sh, 5) == UI_SETTING_COUNT + 4);
    ui_shell_adjust(&sh, INT32_MAX);
    assert(ui_setting_at(&sh, ui_shell_selected(&sh)) == UI_SETTING_RESET);
    assert(ui_shell_scroll(&sh) > 0);
    ui_shell_render(&sh, fb);
    ui_shell_adjust(&sh, -2);
    ui_shell_handle_key(&sh, UI_KEY_SELECT);
    assert(ui_shell_is_classic(&sh));
    ui_shell_handle_key(&sh, UI_KEY_MENU);
    assert(ui_shell_selected(&sh) == UI_GROUP_SYSTEM && !ui_shell_scroll(&sh));
    highlight_setting(&sh, UI_GROUP_SOUND, UI_SETTING_VOLUME_CURVE);
    assert(ui_shell_selected(&sh) == 2);
    ui_shell_handle_key(&sh, UI_KEY_MENU);
    highlight_setting(&sh, UI_GROUP_LIBRARY, UI_SETTING_COUNT + 1);
    assert(ui_shell_adjust(&sh, 1));
    assert(ui_setting_at(&sh, ui_shell_selected(&sh)) == UI_SETTING_COUNT + 3);
    ui_shell_handle_key(&sh, UI_KEY_MENU);
    highlight_setting(&sh, UI_GROUP_DISPLAY, UI_SETTING_BACKLIGHT);
    ui_shell_handle_key(&sh, UI_KEY_SELECT);
    ui_shell_adjust(&sh, INT32_MAX);
    ui_shell_handle_key(&sh, UI_KEY_SELECT);
    assert(sh.settings.backlight_idx == UI_BACKLIGHT_COUNT - 1);
    assert(ui_shell_adjust(&sh, 1));
    assert(ui_setting_at(&sh, ui_shell_selected(&sh)) == UI_SETTING_SCREEN_OFF_ON_LOCK);
}

static int wheel_burst(const ui_wheel_prefs_t *prefs, unsigned interval)
{
    ui_wheel_state_t wheel = {0};
    uint32_t now = UINT32_MAX - 9000u;
    int steps = 0;
    for (unsigned i = 0; i < 48; ++i) {
        steps = ui_wheel_steps(&wheel, prefs, 4, now);
        assert(steps >= 1 && steps <= 32);
        now += interval;
    }
    assert(ui_wheel_steps(&wheel, prefs, -4, now) == -1 && !wheel.repeating);
    return steps;
}

static void test_click_wheel(ui_fb_t *fb)
{
    ui_wheel_prefs_t prefs = UI_WHEEL_DEFAULTS;
    ui_wheel_state_t wheel = {0};
    assert(!ui_wheel_steps(&wheel, &prefs, 3, 100));
    assert(!ui_wheel_steps(&wheel, &prefs, -1, 200));
    assert(ui_wheel_steps(&wheel, &prefs, -3, 300) == -1);
    assert(!ui_wheel_steps(&wheel, &prefs, 2, 400));
    assert(!ui_wheel_steps(&wheel, &prefs, 2, 250400));
    assert(ui_wheel_steps(&wheel, &prefs, 2, 250401) == 1);
    assert(wheel_burst(&prefs, 100000) == 1);
    assert(wheel_burst(&prefs, 1000) == 32);
    int rockbox = wheel_burst(&prefs, 35000);
    ui_wheel_cycle(&prefs, UI_WHEEL_ACCELERATION);
    int gentle = wheel_burst(&prefs, 35000);
    assert(rockbox > gentle && gentle > 1);
    ui_wheel_cycle(&prefs, UI_WHEEL_ACCELERATION);
    assert(wheel_burst(&prefs, 1000) == 1);
    wheel = (ui_wheel_state_t){0};
    assert(ui_wheel_steps(&wheel, &prefs, 8, UINT32_MAX - 50) == 2);
    assert(ui_wheel_steps(&wheel, &prefs, 5, 10) == 1);
    assert(ui_wheel_steps(&wheel, &prefs, 3, 20) == 1);
    assert(ui_wheel_steps(&wheel, &prefs, 4, 30) == 1);
    assert(ui_wheel_steps(&wheel, &prefs, 4, 40) == 1);
    assert(!ui_wheel_steps(&wheel, &prefs, 3, 50));
    assert(!ui_wheel_steps(&wheel, &prefs, -2, 60));
    assert(ui_wheel_steps(&wheel, &prefs, -6, 70) == -2);
    assert(!ui_wheel_steps(&wheel, &prefs, -3, 80));
    assert(!ui_wheel_steps(&wheel, &prefs, -1, 250080));
    ui_wheel_cycle(&prefs, UI_WHEEL_ACCELERATION);
    ui_wheel_cycle(&prefs, UI_WHEEL_START);
    assert(wheel_burst(&prefs, 35000) < rockbox);
    ui_wheel_cycle(&prefs, UI_WHEEL_START);
    assert(wheel_burst(&prefs, 35000) > rockbox);
    prefs.version++;
    assert(!ui_wheel_valid(&prefs));
    prefs = UI_WHEEL_DEFAULTS;
    prefs.value[UI_WHEEL_START] = 3;
    assert(!ui_wheel_valid(&prefs));

    ui_library_t library = {.artist_count = 17, .album_count = 10};
    ui_shell_t sh;
    ui_shell_init(&sh, &library);
    ui_shell_goto(&sh, UI_SCREEN_SETTINGS, -1);
    highlight_setting(&sh, UI_GROUP_CONTROLS, UI_SETTING_CLICK_WHEEL);
    ui_shell_handle_key(&sh, UI_KEY_SELECT);
    assert(ui_shell_screen(&sh) == UI_SCREEN_CLICK_WHEEL);
    ui_shell_render(&sh, fb);
    ui_shell_handle_key(&sh, UI_KEY_SELECT);
    assert(ui_shell_wheel(&sh, 2, 0) && ui_shell_selected(&sh) == 1);
    ui_shell_adjust(&sh, -1);
    ui_shell_handle_key(&sh, UI_KEY_SELECT);
    assert(!ui_shell_wheel(&sh, 5, 500000));
    assert(ui_shell_wheel(&sh, 1, 505000));
    down(&sh, UI_WHEEL_WRAP - 1);
    ui_shell_handle_key(&sh, UI_KEY_SELECT);
    down(&sh, 1);
    ui_shell_handle_key(&sh, UI_KEY_SELECT);
    ui_shell_goto(&sh, UI_SCREEN_ARTISTS, -1);
    assert(ui_shell_wheel(&sh, -6, 1000000) && ui_shell_selected(&sh) == 17);
    assert(ui_shell_scroll(&sh) == 11);
    assert(ui_shell_adjust(&sh, -4) && ui_shell_scroll(&sh) == 7);
    assert(ui_shell_adjust(&sh, -7) && ui_shell_scroll(&sh) == 0);
    assert(ui_shell_adjust(&sh, -5));
    assert(ui_shell_wheel(&sh, -6, 1300000) && ui_shell_selected(&sh) == 0);
    assert(!ui_shell_wheel(&sh, -6, 1340000)); /* no wrap in mid-gesture */
    ui_shell_goto(&sh, UI_SCREEN_ALBUMS, -1);
    assert(ui_shell_adjust(&sh, 4) && ui_shell_scroll(&sh) == 4);
    ui_shell_goto(&sh, UI_SCREEN_COVER_FLOW, -1);
    assert(!ui_shell_wheel(&sh, -6, 1900000));
    assert(ui_shell_wheel(&sh, 30, 2000000) && sh.cf_anim_q8 == 3 * 256);
    assert(!ui_shell_wheel(&sh, 6, 2100000)); /* sixth detent completes the pair */
    assert(ui_shell_wheel(&sh, -6, 2110000) && ui_shell_selected(&sh) == 2);
    assert(ui_shell_wheel(&sh, -24, 2510000) && sh.cf_anim_q8 == 0);
    library.album_count = 2000;
    ui_wheel_state_t full = {0};
    int total = 0;
    for (unsigned i = 0; i < 12; ++i) {
        uint32_t now = 3000000 + i * 45000;
        total += ui_wheel_steps(&full, &sh.settings.wheel, 8, now);
        ui_shell_wheel(&sh, 8, now);
        assert(ui_shell_selected(&sh) == (total + 1) / 2);
    }
    assert(total > 16);
    ui_shell_goto(&sh, UI_SCREEN_CLICK_WHEEL, -1);
    down(&sh, UI_WHEEL_RESET);
    ui_shell_handle_key(&sh, UI_KEY_SELECT);
    assert(ui_wheel_valid(&sh.settings.wheel));
    assert(!memcmp(&sh.settings.wheel, &UI_WHEEL_DEFAULTS, sizeof(ui_wheel_prefs_t)));
    assert(!ui_shell_wheel(&sh, 4, 2200000));
}

static void test_playback_speed(void)
{
    static const char *const labels[] = {"0.5×", "0.75×", "1×", "1.25×", "1.5×", "1.75×", "2×"};
    uint8_t rate = 4;
    struct rv_panel p;
    for (int i = 0; i < 7; ++i) {
        assert(ui_speed_panel(&p, RV_PANEL_OPEN, 0, &rate) == RV_PANEL_OK);
        assert(p.count == 7 && p.selected == rate - 2);
        assert(ui_speed_panel(&p, RV_PANEL_ROW, i, &rate) == RV_PANEL_OK);
        assert(!strcmp(p.label, labels[i]));
        assert(ui_speed_panel(&p, RV_PANEL_SELECT, i, &rate) == RV_PANEL_CLOSE && rate == i + 2);
        assert(ui_speed_panel(&p, RV_PANEL_ROW, i, &rate) == RV_PANEL_OK && p.value);
    }
    assert(ui_speed_panel(&p, RV_PANEL_BACK, 0, &rate) == RV_PANEL_CLOSE && rate == 8);
    assert(!ui_rate_label(1) && !ui_rate_label(9));
}

static void test_book_settings(void)
{
    ui_shell_t sh;
    ui_shell_init(&sh, NULL);
    struct rv_panel panel;
    ui_book_prefs_t *prefs = &sh.settings.books;
    assert(ui_book_panel(&panel, RV_PANEL_OPEN, 0, prefs) == RV_PANEL_OK);
    for (int i = 0; i < panel.count; ++i) {
        assert(ui_book_panel(&panel, RV_PANEL_ROW, i, prefs) == RV_PANEL_OK);
        const char *before = panel.value;
        assert(ui_book_panel(&panel, RV_PANEL_SELECT, i, prefs) == RV_PANEL_OK);
        assert(ui_book_panel(&panel, RV_PANEL_ROW, i, prefs) == RV_PANEL_OK);
        assert(strcmp(before, panel.value));
    }
    assert(ui_book_panel(&panel, RV_PANEL_BACK, 0, prefs) == RV_PANEL_CLOSE);
    uint8_t saved[sizeof *prefs];
    memcpy(saved, prefs, sizeof saved);
    ui_shell_init(&sh, NULL);
    ui_shell_load_books(&sh, saved, sizeof saved);
    assert(prefs->flat && !prefs->completion && !prefs->chapter_info && !prefs->chapter_progress);
    assert(!prefs->hide_placeholder && !prefs->hold_chapters);
    saved[sizeof saved - 1] = 2;
    ui_shell_load_books(&sh, saved, sizeof saved);
    assert(!prefs->flat && prefs->chapter_info && prefs->hold_chapters);
}

static void test_button_shortcuts(ui_library_t *lib)
{
    ui_shell_t sh;
    ui_shell_init(&sh, lib);
    const ui_shortcuts_t defaults = sh.settings.shortcuts;
    assert(defaults.action[UI_BUTTON_MENU] == UI_SHORTCUT_HOME);
    assert(defaults.action[UI_BUTTON_PLAY] == UI_SHORTCUT_NOW_PLAYING);
    assert(defaults.action[UI_BUTTON_CENTER] == UI_SHORTCUT_CONTEXT);
    assert(defaults.action[UI_BUTTON_PREVIOUS] == UI_SHORTCUT_OFF);
    assert(defaults.action[UI_BUTTON_NEXT] == UI_SHORTCUT_OFF);

    down(&sh, 8);
    ui_shell_handle_key(&sh, UI_KEY_SELECT);
    highlight_setting(&sh, UI_GROUP_CONTROLS, UI_SETTING_BUTTON_SHORTCUTS);
    ui_shell_handle_key(&sh, UI_KEY_SELECT);
    assert(ui_shell_screen(&sh) == UI_SCREEN_BUTTON_SHORTCUTS);
    const uint8_t custom[] = {UI_SHORTCUT_SETTINGS, UI_SHORTCUT_MUSIC, UI_SHORTCUT_QUEUE,
                              UI_SHORTCUT_NOW_PLAYING, UI_SHORTCUT_COVER_FLOW};
    for (int i = 0; i < UI_BUTTON_COUNT; ++i) {
        unsigned seen = 0;
        int options = i == UI_BUTTON_CENTER ? UI_SHORTCUT_COUNT : UI_SHORTCUT_CONTEXT;
        for (int j = 0; j < options; ++j) {
            unsigned action = sh.settings.shortcuts.action[i];
            assert(action < (unsigned)options && !(seen & (1u << action)));
            seen |= 1u << action;
            ui_shell_handle_key(&sh, UI_KEY_SELECT);
        }
        assert(sh.settings.shortcuts.action[i] == defaults.action[i]);
        for (int j = 0; j < options && sh.settings.shortcuts.action[i] != custom[i]; ++j)
            ui_shell_handle_key(&sh, UI_KEY_SELECT);
        down(&sh, 1);
    }
    assert(!memcmp(sh.settings.shortcuts.action, custom, sizeof custom));
    assert(ui_shell_shortcut(&sh, sh.settings.shortcuts.action[UI_BUTTON_MENU]));
    assert(sh.depth == 2 && ui_shell_screen(&sh) == UI_SCREEN_SETTINGS);
    assert(ui_shell_selected(&sh) == UI_GROUP_CONTROLS && !ui_shell_scroll(&sh));
    ui_shell_handle_key(&sh, UI_KEY_MENU);
    assert(ui_shell_screen(&sh) == UI_SCREEN_HOME && !ui_shell_is_classic(&sh));

    ui_shortcuts_t saved = sh.settings.shortcuts;
    ui_shell_init(&sh, lib);
    uint8_t bytes[sizeof saved + 1] = {0};
    memcpy(bytes, &saved, sizeof saved);
    ui_shell_load_shortcuts(&sh, bytes, sizeof saved);
    assert(!memcmp(sh.settings.shortcuts.action, custom, sizeof custom));
    assert(ui_shell_shortcut(&sh, sh.settings.shortcuts.action[UI_BUTTON_NEXT]));
    assert(ui_shell_screen(&sh) == UI_SCREEN_COVER_FLOW);

    /* Reject the entire record, including a Context binding on any other key. */
    for (unsigned i = 0; i < sizeof saved; ++i) {
        memcpy(bytes, &saved, sizeof saved);
        bytes[i] = !i ? saved.version + 1 :
                   i == UI_BUTTON_CENTER + 1 ? UI_SHORTCUT_COUNT : UI_SHORTCUT_CONTEXT;
        sh.settings.shortcuts = saved;
        ui_shell_load_shortcuts(&sh, bytes, sizeof saved);
        assert(!memcmp(&sh.settings.shortcuts, &defaults, sizeof defaults));
    }
    memcpy(bytes, &saved, sizeof saved);
    const unsigned sizes[] = {0, sizeof saved - 1, sizeof bytes};
    for (unsigned i = 0; i < sizeof sizes / sizeof *sizes; ++i) {
        sh.settings.shortcuts = saved;
        ui_shell_load_shortcuts(&sh, sizes[i] ? bytes : NULL, sizes[i]);
        assert(!memcmp(&sh.settings.shortcuts, &defaults, sizeof defaults));
    }
}

static int shortcut_panel(struct rv_panel *panel, int event, int arg)
{
    if (event == RV_PANEL_OPEN) panel->meter = arg;
    if (event == RV_PANEL_DISPOSE) panel->meter = -1;
    return RV_PANEL_OK;
}

static void test_shortcut_navigation(ui_library_t *lib)
{
    ui_shell_t sh;
    ui_shell_init(&sh, lib);
    const uint8_t *action = sh.settings.shortcuts.action;
    ui_shell_handle_key(&sh, UI_KEY_SELECT); /* Music */
    down(&sh, 1);
    ui_shell_handle_key(&sh, UI_KEY_SELECT); /* Artists */
    down(&sh, 2);
    for (int i = 0; i < UI_NAV_MAX_DEPTH; ++i) {
        assert(ui_shell_shortcut(&sh, action[UI_BUTTON_PLAY]));
        assert(ui_shell_shortcut(&sh, action[UI_BUTTON_PLAY]));
        assert(ui_shell_screen(&sh) == UI_SCREEN_NOW_PLAYING);
        ui_shell_handle_key(&sh, UI_KEY_MENU);
        assert(ui_shell_screen(&sh) == UI_SCREEN_ARTISTS && ui_shell_selected(&sh) == 2);
    }
    assert(ui_shell_shortcut(&sh, action[UI_BUTTON_CENTER]) && sh.target_albums);
    ui_shell_handle_key(&sh, UI_KEY_SELECT);
    assert(ui_shell_screen(&sh) == UI_SCREEN_INSERT);
    assert(ui_shell_shortcut(&sh, UI_SHORTCUT_QUEUE));
    assert(!sh.target.count && !sh.target.order);
    const uint16_t rows[] = {2, 0, 1};
    ui_shell_set_queue(&sh, rows, 3, 1, 1);
    assert(ui_shell_shortcut(&sh, action[UI_BUTTON_CENTER]) && sh.target.order == rows);
    assert(ui_shell_shortcut(&sh, action[UI_BUTTON_PLAY]));
    assert(!sh.target.order && sh.queue.order == rows);
    assert(ui_shell_shortcut(&sh, action[UI_BUTTON_CENTER]));
    assert(ui_shell_screen(&sh) == UI_SCREEN_QUEUE && ui_shell_selected(&sh) == 1);
    ui_shell_handle_key(&sh, UI_KEY_MENU);
    assert(ui_shell_screen(&sh) == UI_SCREEN_ARTISTS && ui_shell_selected(&sh) == 2);

    ui_shell_handle_key(&sh, UI_KEY_SELECT); /* Albums */
    down(&sh, 2);
    ui_shell_handle_key(&sh, UI_KEY_SELECT); /* Album tracks */
    assert(ui_shell_shortcut(&sh, UI_SHORTCUT_NOW_PLAYING));
    assert(ui_shell_shortcut(&sh, UI_SHORTCUT_QUEUE));
    assert(ui_shell_shortcut(&sh, UI_SHORTCUT_SETTINGS));
    assert(sh.depth == UI_NAV_MAX_DEPTH);
    assert(ui_shell_shortcut(&sh, UI_SHORTCUT_COVER_FLOW));
    assert(ui_shell_screen(&sh) == UI_SCREEN_COVER_FLOW && sh.depth == UI_NAV_MAX_DEPTH);
    down(&sh, 1);
    ui_shell_handle_key(&sh, UI_KEY_SELECT);
    assert(ui_shell_shortcut(&sh, UI_SHORTCUT_COVER_FLOW));
    assert(ui_shell_selected(&sh) == 1 && sh.cf_anim_q8 == 256);
    ui_shell_handle_key(&sh, UI_KEY_MENU);
    assert(ui_shell_screen(&sh) == UI_SCREEN_SETTINGS);
    assert(ui_panel_open(&sh, shortcut_panel, 70) == RV_PANEL_OK);
    assert(!ui_shell_shortcut(&sh, UI_SHORTCUT_OFF) && sh.panel.meter == 70);
    assert(ui_shell_shortcut(&sh, UI_SHORTCUT_QUEUE));
    assert(!sh.panel_fn && sh.panel.meter == -1 && sh.queue.order == rows);
    for (int i = 0; i < UI_NAV_MAX_DEPTH; ++i) ui_shell_handle_key(&sh, UI_KEY_MENU);
    assert(ui_shell_screen(&sh) == UI_SCREEN_HOME && sh.depth == 1);

    assert(ui_shell_shortcut(&sh, UI_SHORTCUT_SETTINGS));
    highlight_setting(&sh, UI_GROUP_PLAYBACK, UI_SETTING_PLAY_MODE);
    ui_shell_handle_key(&sh, UI_KEY_SELECT);
    down(&sh, 1);
    assert(ui_shell_shortcut(&sh, action[UI_BUTTON_MENU]));
    assert(ui_shell_screen(&sh) == UI_SCREEN_HOME && sh.depth == 1 && !sh.settings.continuous);
}

static void test_menu_visibility(void)
{
    /* Exercise playlist navigation without consuming the mounted volume's
     * one-shot discovery before the M3U fixtures exist. */
    const ui_track_t tracks[] = {{.title = "First"}, {.title = "Second"}};
    const ui_album_t album = {.title = "Album", .track_count = 2};
    ui_library_t lib = {.tracks = tracks, .track_count = 2, .albums = &album, .album_count = 1};
    ui_shell_t sh;
    ui_shell_init(&sh, &lib);
    down(&sh, 1);
    assert(ui_home_spoken(&sh) == UI_BOOKS);
    down(&sh, 1);
    assert(ui_home_spoken(&sh) == UI_PODCASTS);
    down(&sh, 6);
    assert(ui_home_spoken(&sh) == UI_SPOKEN_NONE);
    ui_shell_handle_key(&sh, UI_KEY_SELECT);
    highlight_setting(&sh, UI_GROUP_APPEARANCE, UI_SETTING_MAIN_MENU);
    ui_shell_handle_key(&sh, UI_KEY_SELECT);
    assert(ui_shell_screen(&sh) == UI_SCREEN_MENU_EDITOR);
    down(&sh, 3);
    ui_shell_handle_key(&sh, UI_KEY_SELECT); /* hide Playlists */
    down(&sh, 5);
    ui_shell_handle_key(&sh, UI_KEY_SELECT); /* cannot hide Settings */
    ui_shell_handle_key(&sh, UI_KEY_MENU);
    ui_shell_handle_key(&sh, UI_KEY_MENU);
    ui_shell_handle_key(&sh, UI_KEY_MENU);
    assert(ui_shell_screen(&sh) == UI_SCREEN_HOME && ui_shell_selected(&sh) == 7);
    const uint16_t *order;
    unsigned first, count, selected;
    assert(!ui_shell_queue(&sh, &order, &first, &count, &selected));
    assert(ui_shell_adjust(&sh, -2));
    assert(ui_shell_queue(&sh, &order, &first, &count, &selected));
    assert(count == lib.track_count && !order);
    down(&sh, 1);
    assert(!ui_shell_queue(&sh, &order, &first, &count, &selected));
    ui_shell_handle_key(&sh, UI_KEY_SELECT);
    assert(ui_shell_screen(&sh) == UI_SCREEN_QUEUE);

    ui_shell_shortcut(&sh, UI_SHORTCUT_MUSIC);
    down(&sh, 6); /* Playlists, independent of Home */
    ui_shell_shortcut(&sh, UI_SHORTCUT_SETTINGS);
    highlight_setting(&sh, UI_GROUP_APPEARANCE, UI_SETTING_MUSIC_MENU);
    ui_shell_handle_key(&sh, UI_KEY_SELECT);
    for (int i = 0; i < 8; ++i) {
        if (i != 6) ui_shell_handle_key(&sh, UI_KEY_SELECT);
        down(&sh, 1);
    }
    ui_shell_handle_key(&sh, UI_KEY_SELECT); /* reset, then cancel */
    ui_shell_handle_key(&sh, UI_KEY_SELECT);
    ui_shell_handle_key(&sh, UI_KEY_MENU);
    ui_shell_handle_key(&sh, UI_KEY_MENU);
    ui_shell_handle_key(&sh, UI_KEY_MENU);
    assert(ui_shell_screen(&sh) == UI_SCREEN_MUSIC && ui_shell_selected(&sh) == 0);
    assert(!ui_shell_adjust(&sh, 1));
    ui_shell_handle_key(&sh, UI_KEY_SELECT);
    assert(ui_shell_screen(&sh) == UI_SCREEN_PLAYLISTS);

    ui_menus_t saved = sh.settings.menus;
    ui_shell_init(&sh, &lib);
    ui_shell_load_menus(&sh, (const uint8_t *)&saved, sizeof saved);
    down(&sh, 7);
    ui_shell_handle_key(&sh, UI_KEY_SELECT);
    assert(ui_shell_screen(&sh) == UI_SCREEN_SETTINGS);
    highlight_setting(&sh, UI_GROUP_APPEARANCE, UI_SETTING_MUSIC_MENU);
    ui_shell_handle_key(&sh, UI_KEY_SELECT);
    down(&sh, 8);
    ui_shell_handle_key(&sh, UI_KEY_SELECT);
    down(&sh, 1);
    ui_shell_handle_key(&sh, UI_KEY_SELECT);
    assert(sh.settings.menus.hidden[0] == 8 && sh.settings.menus.hidden[1] == 0);
    ui_shell_shortcut(&sh, UI_SHORTCUT_MUSIC);
    ui_shell_handle_key(&sh, UI_KEY_SELECT);
    assert(ui_shell_screen(&sh) == UI_SCREEN_COVER_FLOW);

    uint8_t legacy[] = {2, 0x6f, 128};
    ui_shell_load_menus(&sh, legacy, sizeof legacy);
    ui_shell_goto(&sh, UI_SCREEN_HOME, -1);
    assert(ui_home_spoken(&sh) == UI_BOOKS);
    down(&sh, 1);
    assert(ui_home_spoken(&sh) == UI_PODCASTS);
    down(&sh, 1);
    ui_shell_handle_key(&sh, UI_KEY_SELECT);
    assert(ui_shell_screen(&sh) == UI_SCREEN_SETTINGS);
    legacy[0] = 1;
    legacy[2] = 63;
    ui_shell_load_menus(&sh, legacy, sizeof legacy);
    ui_shell_goto(&sh, UI_SCREEN_MUSIC, -1);
    down(&sh, 1);
    ui_shell_handle_key(&sh, UI_KEY_SELECT);
    assert(ui_shell_screen(&sh) == UI_SCREEN_EXPLORE);
    legacy[2] = 127; /* invalid: no Music entries left in v1 */
    ui_shell_load_menus(&sh, legacy, sizeof legacy);
    assert(!sh.settings.menus.hidden[0] && !sh.settings.menus.hidden[1]);
}

static void test_wheel_and_queue(ui_library_t *lib, ui_fb_t *fb)
{
    static uint16_t full[UI_FB_W * UI_FB_H];
    ui_fb_t expected = {full, UI_FB_W, UI_FB_H};
    ui_shell_t sh;
    ui_shell_init(&sh, lib);
    const ui_screen_t lists[] = {UI_SCREEN_HOME, UI_SCREEN_SETTINGS, UI_SCREEN_ALBUMS,
                                 UI_SCREEN_SONGS, UI_SCREEN_ARTISTS};
    for (unsigned i = 0; i < sizeof lists / sizeof *lists; ++i) {
        ui_shell_goto(&sh, lists[i], -1);
        ui_shell_render(&sh, fb);
        assert(ui_shell_adjust(&sh, lists[i] == UI_SCREEN_SETTINGS ? UI_GROUP_LIBRARY :
                                    lists[i] == UI_SCREEN_HOME ? 6 : INT32_MAX));
        int y, h;
        assert(ui_shell_redraw_selection(&sh, fb, 0, 0, &y, &h));
        assert(y == UI_LIST_TOP && y + h <= UI_FB_H);
        ui_shell_render(&sh, &expected);
        assert(!memcmp(full, fb->pixels, sizeof full));
        if (lists[i] == UI_SCREEN_SETTINGS) {
            highlight_setting(&sh, UI_GROUP_LIBRARY, UI_SETTING_SCROBBLING);
            ui_shell_handle_key(&sh, UI_KEY_SELECT);
            assert(sh.settings.scrobbling == 1);
            ui_shell_handle_key(&sh, UI_KEY_SELECT);
            assert(sh.settings.scrobbling == 0);
            ui_shell_handle_key(&sh, UI_KEY_MENU);
            highlight_setting(&sh, UI_GROUP_APPEARANCE, UI_SETTING_THEMES);
            ui_shell_handle_key(&sh, UI_KEY_SELECT);
            assert(ui_shell_screen(&sh) == UI_SCREEN_APPEARANCE);
            ui_shell_handle_key(&sh, UI_KEY_MENU);
            assert(ui_setting_at(&sh, ui_shell_selected(&sh)) == UI_SETTING_THEMES);
            ui_shell_handle_key(&sh, UI_KEY_MENU);
            highlight_setting(&sh, UI_GROUP_SYSTEM, UI_SETTING_ABOUT);
            ui_shell_handle_key(&sh, UI_KEY_SELECT);
            assert(ui_shell_screen(&sh) == UI_SCREEN_ABOUT);
            ui_shell_handle_key(&sh, UI_KEY_MENU);
            ui_shell_handle_key(&sh, UI_KEY_MENU);
        } else {
            int mid = UI_LIST_TOP + ui_shell_selected(&sh) * UI_TEXT_ROW_PITCH + UI_TEXT_ROW_H / 2;
            if (lists[i] == UI_SCREEN_ALBUMS)
                mid = UI_LIST_TOP + UI_TEXT_ROW_PITCH + (ui_shell_selected(&sh) - 1) * UI_ALBUM_ROW_PITCH
                      + UI_ALBUM_ROW_H / 2;
            int edge = lists[i] == UI_SCREEN_HOME ? UI_PILL_X + UI_PILL_W : UI_FB_W - UI_PILL_X;
            assert(fb->pixels[mid * UI_FB_W + edge - 1] == UI_COL_PILL_BG);
            assert(fb->pixels[mid * UI_FB_W + edge] == UI_COL_BLACK);
        }
        if (lists[i] == UI_SCREEN_HOME)
            assert(ui_shell_adjust(&sh, 2) && ui_shell_scroll(&sh) == 2);
        assert(!ui_shell_adjust(&sh, 1));
        assert(ui_shell_adjust(&sh, INT32_MIN) && !ui_shell_selected(&sh));
    }

    const char *names[] = {"a", "bb", "ccc", "dddd", "eeeee", "ffff", "ggg", "hh", "i"};
    ui_library_t many = {.artist_count = 8, .artists = names};
    ui_shell_init(&sh, &many);
    ui_shell_goto(&sh, UI_SCREEN_ARTISTS, -1);
    down(&sh, 6);
    ui_shell_render(&sh, fb);
    int rail_top = (UI_SCROLL_Y + 5) * UI_FB_W + UI_SCROLL_X + 1;
    int rail_bottom = (UI_SCROLL_Y + UI_SCROLL_H - 6) * UI_FB_W + UI_SCROLL_X + 1;
    assert(fb->pixels[rail_top] == UI_COL_SCROLL_THUMB);
    assert(fb->pixels[rail_bottom] == UI_COL_SCROLL_RAIL);
    int mid = (UI_LIST_TOP + 6 * UI_TEXT_ROW_PITCH + UI_TEXT_ROW_H / 2) * UI_FB_W;
    assert(fb->pixels[mid + UI_PILL_X + UI_PILL_W - 1] == UI_COL_PILL_BG);
    assert(fb->pixels[mid + UI_PILL_X + UI_PILL_W] == UI_COL_BLACK);
    for (int i = 0; i < 10; ++i) {
        int y, h, old = ui_shell_selected(&sh), start = ui_shell_scroll(&sh);
        assert(ui_shell_adjust(&sh, i < 2 ? 1 : -1));
        assert(ui_shell_redraw_selection(&sh, fb, old, start, &y, &h));
        if (i == 1) {
            assert(fb->pixels[rail_top] == UI_COL_SCROLL_RAIL);
            assert(fb->pixels[rail_bottom] == UI_COL_SCROLL_THUMB);
        }
        ui_shell_render(&sh, &expected);
        assert(!memcmp(full, fb->pixels, sizeof full));
    }
    /* Moving off and back onto the thin action must not damage adjacent covers. */
    ui_album_t albums[6];
    for (int i = 0; i < 6; ++i) albums[i] = lib->albums[i % 2];
    ui_library_t deck = {.albums = albums, .album_count = 6};
    ui_shell_init(&sh, &deck);
    ui_shell_goto(&sh, UI_SCREEN_ALBUMS, -1);
    ui_shell_render(&sh, fb);
    assert(fb->pixels[(UI_LIST_TOP + UI_TEXT_ROW_H + 1) * UI_FB_W + 100] == UI_COL_BLACK);
    for (int i = 0; i < 12; ++i) {
        int old = ui_shell_selected(&sh), start = ui_shell_scroll(&sh), y, h;
        assert(ui_shell_adjust(&sh, i < 6 ? 1 : -1));
        if (!ui_shell_redraw_selection(&sh, fb, old, start, &y, &h))
            ui_shell_render(&sh, fb);
        ui_shell_render(&sh, &expected);
        assert(!memcmp(full, fb->pixels, sizeof full));
    }
    ui_shell_init(&sh, lib);
    ui_shell_goto(&sh, UI_SCREEN_COVER_FLOW, -1);
    assert(ui_shell_adjust(&sh, 1));
    ui_shell_render(&sh, fb);
    while (ui_shell_tick(&sh, 33000u)) {
        ui_shell_redraw_deck(&sh, fb);
        ui_shell_render(&sh, &expected);
        assert(!memcmp(full, fb->pixels, sizeof full));
    }
    assert(ui_shell_context(&sh) && sh.target.first == 2 && sh.target.count == 2);
    assert(!sh.target.order && !sh.target_albums);
    down(&sh, 1);
    ui_shell_handle_key(&sh, UI_KEY_SELECT);
    assert(ui_shell_screen(&sh) == UI_SCREEN_INSERT && sh.stack[sh.depth - 1].context_idx == 1);
    down(&sh, 7);
    assert(ui_shell_selected(&sh) == 4);
    ui_shell_handle_key(&sh, UI_KEY_MENU);
    ui_shell_handle_key(&sh, UI_KEY_MENU);
    assert(ui_shell_screen(&sh) == UI_SCREEN_COVER_FLOW && ui_shell_selected(&sh) == 1);

    ui_shell_goto(&sh, UI_SCREEN_ARTISTS, -1);
    down(&sh, 2);
    assert(ui_shell_context(&sh) && sh.target_albums && sh.target.count == 2);
    assert(sh.target.order[sh.target.first] == 0 && sh.target.order[sh.target.first + 1] == 1);
    ui_shell_goto(&sh, UI_SCREEN_SONGS, -1);
    down(&sh, 1);
    assert(ui_shell_context(&sh) && !sh.target_albums && sh.target.count == 1);
    assert(!strcmp(lib->tracks[sh.target.first].title, "A New Start"));
    down(&sh, 2);
    ui_shell_handle_key(&sh, UI_KEY_SELECT);
    assert(ui_shell_screen(&sh) == UI_SCREEN_QUEUE && !ui_shell_context(&sh));
    uint16_t rows[] = {2, 3, 2, 1, 0, 2, 1, 3, 1, 2};
    ui_shell_set_queue(&sh, rows, 10, 8, 1);
    assert(ui_shell_selected(&sh) == 8 && ui_shell_scroll(&sh) == 3);
    ui_shell_handle_key(&sh, UI_KEY_SELECT);
    assert(ui_shell_screen(&sh) == UI_SCREEN_NOW_PLAYING);
    assert(ui_shell_context(&sh) && ui_shell_screen(&sh) == UI_SCREEN_QUEUE);
    ui_shell_set_queue(&sh, rows, 3, 0, 0);
    assert(ui_shell_selected(&sh) == 2 && ui_shell_scroll(&sh) == 0);
    assert(ui_shell_context(&sh));
    down(&sh, 3);
    assert(ui_shell_selected(&sh) == 3);
    ui_shell_handle_key(&sh, UI_KEY_MENU);
    assert(ui_shell_screen(&sh) == UI_SCREEN_QUEUE && ui_shell_selected(&sh) == 2);
    ui_shell_handle_key(&sh, UI_KEY_MENU);
    assert(ui_shell_screen(&sh) == UI_SCREEN_SONGS);
}

static void test_motion(ui_library_t *lib, ui_fb_t *fb, struct rdb *db)
{
    static uint16_t full[UI_FB_W * UI_FB_H];
    ui_fb_t expected = {full, UI_FB_W, UI_FB_H};
    const char *names[] = {"One", "Two", "Three", "Four", "Five", "Six", "Seven", "Eight"};
    ui_album_t albums[16];
    for (int i = 0; i < 16; ++i)
        albums[i] = lib->albums[0]; /* stale slot until rebound */
    ui_library_t many = {.artist_count = 8, .artists = names, .albums = albums,
                         .album_count = 16, .tracks = lib->tracks, .track_count = lib->track_count};
    ui_shell_t sh;
    ui_shell_init(&sh, &many);
    ui_shell_goto(&sh, UI_SCREEN_ARTISTS, -1);
    struct display_motion m = {0};
    ui_shell_render(&sh, fb);
    display_painted(&m, &sh);

    /* Lead immediately, then coalesce across wrap. The reversal leaves
     * scroll advanced even though the selection has returned to row six. */
    uint32_t t = UINT32_MAX - 9999u;
    int y, h;
    assert(ui_shell_adjust(&sh, 6) && display_moved(&m, t));
    assert(display_advance(&m, &sh, t) == DISPLAY_SELECTION);
    assert(display_selection(&m, &sh, fb, &y, &h));
    assert(ui_shell_adjust(&sh, 1) && !display_moved(&m, t + 5000u));
    assert(ui_shell_adjust(&sh, -1) && !display_moved(&m, t + 10000u));
    assert(ui_shell_selected(&sh) == 6 && ui_shell_scroll(&sh) == 1);
    assert(display_advance(&m, &sh, t + 15000u) == DISPLAY_NONE && m.active);
    assert(display_advance(&m, &sh, t + 33000u) == DISPLAY_SELECTION);
    if (!display_selection(&m, &sh, fb, &y, &h)) {
        ui_shell_render(&sh, fb);
        display_painted(&m, &sh);
    }
    ui_shell_render(&sh, &expected);
    assert(!memcmp(full, fb->pixels, sizeof full));
    for (int i = 1; i <= 5; i++) {
        assert(ui_shell_adjust(&sh, -1));
        assert(!display_moved(&m, t + 33000u + i * 1000u));
        assert(ui_shell_selected(&sh) == 6 - i && m.row == 6);
    }
    assert(display_advance(&m, &sh, t + 66000u) == DISPLAY_SELECTION);
    assert(display_selection(&m, &sh, fb, &y, &h));
    ui_shell_render(&sh, &expected);
    assert(!memcmp(full, fb->pixels, sizeof full));
    assert(display_advance(&m, &sh, t + 132000u) == DISPLAY_NONE && !m.active);

    /* A large jump costs one frame. A reversal follows the final target,
     * not each intermediate album, and an arbitrarily late tick settles. */
    ui_shell_goto(&sh, UI_SCREEN_COVER_FLOW, -1);
    display_painted(&m, &sh);
    assert(ui_shell_adjust(&sh, INT32_MAX));
    assert(display_moved(&m, 0) && display_advance(&m, &sh, 0) == DISPLAY_BODY);
    assert(sh.cf_anim_q8 >= 15 * 256 - 128 && sh.cf_anim_q8 < 15 * 256);
    display_painted(&m, &sh);
    assert(ui_shell_adjust(&sh, -12) && !display_moved(&m, 2000));
    assert(ui_shell_adjust(&sh, 5) && !display_moved(&m, 4000));
    assert(ui_shell_selected(&sh) == 8);
    assert(display_advance(&m, &sh, 33000) == DISPLAY_BODY);
    assert(sh.cf_anim_q8 > 8 * 256 && sh.cf_anim_q8 <= 8 * 256 + 128);
    display_art(&sh, &g_worker, albums, false);
    assert(!albums[8].art_pixels && !art_worker_pending_count(&g_worker));
    ui_shell_render(&sh, fb);
    display_painted(&m, &sh);
    assert(display_advance(&m, &sh, 1000000) == DISPLAY_DECK && !m.active);
    assert(sh.cf_anim_q8 == 8 * 256);
    ui_shell_redraw_deck(&sh, fb);
    ui_shell_render(&sh, &expected);
    assert(!memcmp(full, fb->pixels, sizeof full));
    display_art(&sh, &g_worker, albums, true);
    assert(art_worker_visible_count(&g_worker) == 11);
    assert(art_worker_pending_count(&g_worker) > art_worker_visible_count(&g_worker));
    assert(art_worker_step(&g_worker, synth_decode, db));
    assert(art_worker_is_negative(&g_worker, 8)); /* center first */
    art_worker_bump_generation(&g_worker);

    /* Equal elapsed times give the same glide even after a missed frame. */
    assert(ui_shell_adjust(&sh, 1));
    assert(!ui_shell_tick(&sh, 0) && sh.cf_anim_q8 == 8 * 256);
    assert(ui_shell_tick(&sh, 65536));
    int32_t late = sh.cf_anim_q8;
    sh.cf_anim_q8 = 8 * 256;
    assert(ui_shell_tick(&sh, 32768) && ui_shell_tick(&sh, 32768));
    assert(sh.cf_anim_q8 == late && late < 9 * 256);
    assert(ui_shell_tick(&sh, UINT32_MAX) && sh.cf_anim_q8 == 9 * 256);

    ui_shell_goto(&sh, UI_SCREEN_ALBUMS, -1);
    assert(ui_shell_adjust(&sh, 6));
    display_art(&sh, &g_worker, albums, true);
    assert(art_worker_visible_count(&g_worker) == 4);
    assert(art_worker_pending_count(&g_worker) > art_worker_visible_count(&g_worker));
    assert(art_worker_step(&g_worker, synth_decode, db));
    assert(art_worker_is_negative(&g_worker, 5)); /* highlighted album, not first row */
    art_worker_bump_generation(&g_worker);

    /* A seek/volume snapshot may land on another track, even one with no
     * art. It must supersede a strip redraw, stale borrowed slot and overlay. */
    ui_shell_goto(&sh, UI_SCREEN_NOW_PLAYING, -1);
    sh.playback.track_index = 0;
    ui_playback_t next = {.track_index = 0, .overlay = UI_OVERLAY_VOLUME, .volume_pct = 80};
    assert(display_player(&sh, next, sh.status) == DISPLAY_PROGRESS);
    next.track_index = 2;
    next.volume_pct++;
    ui_status_t status = sh.status;
    status.is_playing = 1;
    assert(display_player(&sh, next, status) == DISPLAY_TRACK);
    assert(sh.playback.overlay == UI_OVERLAY_NONE && sh.playback.track_index == 2);
    assert(albums[1].art_pixels);
    display_art(&sh, &g_worker, albums, true);
    assert(!albums[1].art_pixels && !albums[1].art_w && !albums[1].art_h);
    ui_shell_render(&sh, fb);
    assert(fb->pixels[60 * UI_FB_W + 30] == UI_COL_PLACEHOLDER);
    next.track_index = 0;
    assert(display_player(&sh, next, status) == DISPLAY_TRACK);
    display_art(&sh, &g_worker, albums, true);
    assert(albums[0].art_pixels == art_worker_lookup_np(&g_worker, 0));
    next.track_index = 1; /* same album, different title */
    assert(display_player(&sh, next, status) == DISPLAY_TRACK);
    next.track_index = -1;
    assert(display_player(&sh, next, status) == DISPLAY_TRACK);
    assert(display_player(&sh, sh.playback, status) == DISPLAY_NONE);
}

static void test_art_startup(ui_fb_t *fb)
{
    /* Non-overlapping first pages: the UI must not assume title or RDB order. */
    static struct art_worker worker;
    static struct art_preview previews[16];
    const uint16_t flow[] = {15,14,13,12,11,10,9,8,7,6,5,4,3,2,1,0};
    ui_album_t albums[16] = {0};
    ui_library_t lib = {.albums = albums, .album_count = 16, .flow_order = flow};
    ui_shell_t sh;
    ui_shell_init(&sh, &lib);
    ui_draw_art_progress(&sh, fb, 4, 8);
    assert(fb->pixels[149 * UI_FB_W + 120] != fb->pixels[149 * UI_FB_W + 200]);
    art_worker_init(&worker, NULL, NULL);
    art_worker_set_previews(&worker, previews, 16);
    for (unsigned i = 0; i < 16; i++) {
        art_worker_thumb_buffer(&worker, i)[0] = 100 + i;
        art_worker_thumb_ready(&worker, i);
    }
    display_prime(&sh, &worker);
    ui_shell_goto(&sh, UI_SCREEN_ALBUMS, -1);
    display_art(&sh, &worker, albums, true);
    for (unsigned i = 0; i < 3; ++i)
        assert(albums[i].art_pixels && albums[i].art_pixels[0] == 100 + i);
    assert(!art_worker_visible_count(&worker));
    art_worker_bump_generation(&worker);
    ui_shell_goto(&sh, UI_SCREEN_COVER_FLOW, -1);
    display_art(&sh, &worker, albums, true);
    for (unsigned i = 10; i < 16; ++i)
        assert(albums[i].art_pixels && albums[i].art_pixels[0] == 100 + i);
    assert(ui_shell_adjust(&sh, 8) && ui_shell_tick(&sh, UINT32_MAX));
    display_art(&sh, &worker, albums, false);
    for (unsigned i = 2; i <= 12; ++i)
        assert(albums[i].art_pixels && albums[i].art_pixels[0] == 100 + i);
}

static void test_browse(ui_library_t *lib, ui_fb_t *fb)
{
    ui_shell_t sh;
    ui_shell_init(&sh, lib);
    const uint16_t *order;
    unsigned first, count, selected;
    assert(!ui_shell_queue(&sh, &order, &first, &count, &selected));
    down(&sh, 4);
    ui_shell_handle_key(&sh, UI_KEY_SELECT);
    assert(ui_shell_screen(&sh) == UI_SCREEN_NOW_PLAYING);
    ui_shell_handle_key(&sh, UI_KEY_PLAY);
    ui_shell_handle_key(&sh, UI_KEY_DOWN);
    ui_shell_handle_key(&sh, UI_KEY_SELECT);
    assert(sh.playback.track_index == -1 && !sh.status.is_playing && !sh.playback.elapsed_sec);
    ui_shell_render(&sh, fb);
    assert(fb->pixels[UI_NP_PROG_Y * UI_FB_W + 100] == UI_COL_BLACK);

    ui_shell_goto(&sh, UI_SCREEN_MUSIC, -1);
    down(&sh, 4);
    ui_shell_handle_key(&sh, UI_KEY_SELECT);
    down(&sh, 2);
    assert(ui_shell_screen(&sh) == UI_SCREEN_SONGS);
    assert(ui_shell_queue(&sh, &order, &first, &count, &selected));
    assert(order && count == 4 && selected == 1);
    assert(!strcmp(lib->tracks[order[first]].title, "A New Start"));
    assert(!strcmp(lib->tracks[order[first + selected]].title, "Kill Kill"));
    assert(!strcmp(lib->tracks[order[first + 3]].title, "Группа крови"));
    /* Only a native player update should change the metadata. */
    sh.playback.track_index = order[first + selected];
    sh.playback.elapsed_sec = 32;
    ui_shell_handle_key(&sh, UI_KEY_SELECT);
    assert(ui_shell_screen(&sh) == UI_SCREEN_NOW_PLAYING);
    ui_shell_handle_key(&sh, UI_KEY_UP);
    ui_shell_handle_key(&sh, UI_KEY_PLAY);
    assert(sh.playback.track_index == 1 && sh.playback.elapsed_sec == 32 && !sh.status.is_playing);
    ui_shell_handle_key(&sh, UI_KEY_MENU);
    assert(ui_shell_selected(&sh) == 2);
    ui_shell_handle_key(&sh, UI_KEY_MENU);
    down(&sh, 1);
    ui_shell_handle_key(&sh, UI_KEY_SELECT);
    assert(ui_shell_screen(&sh) == UI_SCREEN_GENRES);
    down(&sh, 2);
    ui_shell_handle_key(&sh, UI_KEY_SELECT);
    assert(ui_shell_queue(&sh, &order, &first, &count, &selected));
    assert(order && count == 2 && order[first] == 2 && order[first + 1] == 3);

    /* A guest on the second album is the first album's Album Artist. */
    ui_shell_goto(&sh, UI_SCREEN_ARTISTS, -1);
    down(&sh, 2);
    ui_shell_handle_key(&sh, UI_KEY_SELECT);
    assert(ui_visible_album(&sh, 0) == -1 && ui_visible_album(&sh, 1) == 0);
    assert(ui_visible_album(&sh, 2) == 1 && ui_visible_album(&sh, 3) == -1);
    down(&sh, 2);
    ui_shell_handle_key(&sh, UI_KEY_SELECT);
    down(&sh, 2);
    assert(ui_shell_queue(&sh, &order, &first, &count, &selected));
    assert(!order && first == 2 && count == 2 && selected == 1);
    assert(!ui_album_scope(&sh).count);
    sh.settings.continuous = 1;
    ui_index_t scope = ui_album_scope(&sh);
    uint16_t ids[4];
    unsigned at = UINT32_MAX;
    assert(scope.count == 2 && scope.order);
    assert(ui_album_tracks(lib, scope, NULL, first + selected, &at) == 4 && at == 3);
    assert(ui_album_tracks(lib, scope, ids, 0, NULL) == 4);
    assert(ids[0] == 0 && ids[1] == 1 && ids[2] == 2 && ids[at] == 3);
    sh.settings.continuous = 0;
    const ui_screen_t sources[] = {UI_SCREEN_ALBUMS, UI_SCREEN_COVER_FLOW};
    for (unsigned i = 0; i < 2; ++i) {
        ui_shell_goto(&sh, sources[i], -1);
        down(&sh, i ? 1 : 2);
        ui_shell_handle_key(&sh, UI_KEY_SELECT);
        assert(ui_shell_screen(&sh) == UI_SCREEN_ALBUM_TRACKS);
        for (int row = 0; row <= 2; ++row) {
            if (row) down(&sh, 1);
            for (int shuffle = 0; shuffle < 3; ++shuffle)
                for (int repeat = 0; repeat < 3; ++repeat) {
                    sh.settings.shuffle = shuffle;
                    sh.settings.repeat = repeat;
                    assert(ui_shell_queue(&sh, &order, &first, &count, &selected));
                    assert(!order && first == 2 && count == 2 && selected < 2);
                    if (row) assert(selected == (unsigned)row - 1);
                    assert(!ui_album_scope(&sh).count);
                }
        }
        sh.settings.continuous = 1;
        scope = ui_album_scope(&sh);
        assert(!scope.order && scope.count == lib->album_count);
        sh.settings.continuous = sh.settings.shuffle = sh.settings.repeat = 0;
        ui_shell_handle_key(&sh, UI_KEY_MENU);
        ui_shell_handle_key(&sh, UI_KEY_PLAY);
        assert(ui_shell_queue(&sh, &order, &first, &count, &selected));
        assert(!order && first == 2 && count == 2 && selected == 0);
    }
    ui_shell_goto(&sh, UI_SCREEN_SETTINGS, -1);
    highlight_setting(&sh, UI_GROUP_PLAYBACK, UI_SETTING_PLAY_MODE);
    ui_shell_handle_key(&sh, UI_KEY_SELECT);
    assert(ui_shell_screen(&sh) == UI_SCREEN_CHOICE && !ui_shell_selected(&sh));
    down(&sh, 1);
    ui_shell_handle_key(&sh, UI_KEY_MENU);
    assert(!sh.settings.continuous && ui_setting_at(&sh, ui_shell_selected(&sh)) == UI_SETTING_PLAY_MODE);
    ui_shell_handle_key(&sh, UI_KEY_SELECT);
    down(&sh, 1);
    ui_shell_handle_key(&sh, UI_KEY_SELECT);
    assert(sh.settings.continuous && ui_shell_screen(&sh) == UI_SCREEN_SETTING_GROUP);
    ui_shell_goto(&sh, UI_SCREEN_ALBUM_ARTISTS, -1);
    down(&sh, 1);
    ui_shell_handle_key(&sh, UI_KEY_SELECT);
    assert(ui_visible_album(&sh, 1) == 0 && ui_visible_album(&sh, 2) == -1);
    ui_shell_handle_key(&sh, UI_KEY_SELECT);
    assert(ui_album_scope(&sh).count == 1);
    sh.settings.continuous = 0;

    ui_shell_goto(&sh, UI_SCREEN_HOME, -1);
    down(&sh, 6);
    assert(ui_shell_queue(&sh, &order, &first, &count, &selected));
    assert(!order && first == 0 && count == 4 && selected == 0);
    ui_shell_handle_key(&sh, UI_KEY_SELECT);
    assert(sh.settings.shuffle == 1 && ui_shell_screen(&sh) == UI_SCREEN_NOW_PLAYING);
    assert(sh.playback.track_index == 1 && sh.playback.elapsed_sec == 32 && !sh.status.is_playing);

    /* Empty library cannot initiate a shuffle or fabricate an active track. */
    ui_shell_init(&sh, NULL);
    down(&sh, 6);
    assert(!ui_shell_queue(&sh, &order, &first, &count, &selected));
    ui_shell_handle_key(&sh, UI_KEY_SELECT);
    assert(ui_shell_screen(&sh) == UI_SCREEN_HOME && sh.playback.track_index == -1);
}

static void test_random_browse(ui_library_t *lib, ui_fb_t *fb)
{
    ui_shell_t sh;
    const uint16_t *order;
    unsigned first, count, selected;
    ui_shell_init(&sh, lib);
    for (int artist = 0; artist < 2; ++artist) {
        ui_screen_t screen = artist ? UI_SCREEN_ALBUM_ARTISTS : UI_SCREEN_ARTISTS;
        ui_shell_goto(&sh, screen, -1);
        unsigned reached = 0;
        for (int i = 0; i < 40; ++i) {
            ui_shell_handle_key(&sh, UI_KEY_SELECT);
            assert(ui_shell_screen(&sh) == UI_SCREEN_ALBUMS);
            int parent = sh.stack[sh.depth - 1].context_idx;
            assert(parent >= 0 && parent < (artist ? lib->album_artist_count : lib->artist_count));
            reached |= 1u << parent;
            ui_index_t subset = (artist ? lib->album_artist_albums : lib->artist_albums)[parent];
            ui_shell_handle_key(&sh, UI_KEY_SELECT);
            assert(ui_shell_screen(&sh) == UI_SCREEN_ALBUM_TRACKS);
            int album = sh.stack[sh.depth - 1].context_idx;
            int found = 0;
            for (int j = 0; j < subset.count; j++)
                found |= album == subset.order[subset.first + j];
            assert(found);
            assert(ui_shell_queue(&sh, &order, &first, &count, &selected));
            assert(!order && first == lib->albums[album].first_track && selected < count);
            assert(count == lib->albums[album].track_count && !sh.settings.shuffle);
            ui_shell_handle_key(&sh, UI_KEY_SELECT);
            assert(ui_shell_screen(&sh) == UI_SCREEN_NOW_PLAYING);
            for (int j = 0; j < 3; ++j) {
                ui_shell_handle_key(&sh, UI_KEY_MENU);
                assert(ui_shell_selected(&sh) == 0 && ui_shell_scroll(&sh) == 0);
            }
            assert(ui_shell_screen(&sh) == screen);
        }
        assert(reached == (1u << (artist ? lib->album_artist_count : lib->artist_count)) - 1);
    }
    ui_shell_goto(&sh, UI_SCREEN_SONGS, -1);
    unsigned songs = 0;
    for (int i = 0; i < 40; ++i) {
        assert(ui_shell_queue(&sh, &order, &first, &count, &selected));
        assert(order == lib->title_order && count == lib->track_count && selected < count);
        songs |= 1u << order[first + selected];
    }
    assert(songs == (1u << lib->track_count) - 1);
    ui_shell_goto(&sh, UI_SCREEN_GENRES, -1);
    ui_shell_handle_key(&sh, UI_KEY_SELECT);
    assert(ui_shell_screen(&sh) == UI_SCREEN_GENRE_TRACKS);
    ui_index_t genre = lib->genres[sh.stack[sh.depth - 1].context_idx].tracks;
    assert(ui_shell_queue(&sh, &order, &first, &count, &selected));
    assert(order == genre.order && first == genre.first && count == genre.count && selected < count);

    ui_shell_init(&sh, NULL);
    const ui_screen_t empty[] = {UI_SCREEN_ARTISTS, UI_SCREEN_ALBUM_ARTISTS, UI_SCREEN_ALBUMS,
        UI_SCREEN_GENRES, UI_SCREEN_PLAYLISTS, UI_SCREEN_SONGS, UI_SCREEN_ALBUM_TRACKS};
    for (unsigned i = 0; i < sizeof empty / sizeof *empty; ++i) {
        ui_shell_goto(&sh, empty[i], -1);
        ui_shell_render(&sh, fb);
        assert(!ui_shell_adjust(&sh, 1) && !ui_shell_context(&sh));
        assert(!ui_shell_queue(&sh, &order, &first, &count, &selected));
        ui_shell_handle_key(&sh, UI_KEY_SELECT);
        assert(ui_shell_screen(&sh) == empty[i]);
    }
}

static const char *playlist_error;

static void playlist_notice(const char *message)
{
    playlist_error = message;
}

static void test_playlists(ui_library_t *lib, const struct rdb *db)
{
    char volume[] = "/tmp/renew-playlists-XXXXXX";
    int cwd = open(".", O_RDONLY);
    assert(cwd >= 0 && mkdtemp(volume) && chdir(volume) == 0);
    assert(mkdir("Playlists", 0700) == 0 && mkdir(".rockbox", 0700) == 0);
    assert(mkdir("Road Trip", 0700) == 0);
    FILE *fp = fopen(".rockbox/config.cfg", "wb");
    assert(fp && fputs("playlist directory: /Road Trip/\r\n", fp) >= 0 && !fclose(fp));
    fp = fopen("Road Trip/Evening.M3U8", "wb");
    assert(fp);
    fputs("\xef\xbb\xbf#EXTM3U\r\n#EXTINF:285,Кино\r\n../Music/Kino/01.mp3\r\n", fp);
    for (unsigned i = 0; i < 4070; i++) fputc('x', fp); /* long line spans read blocks */
    fputs("\n/Music/missing.flac\nC:\\Music\\Lana\\02.FLAC\r\n"
          "/Music/Lana/01.flac\n../Music/./Kino/01.mp3\n/<0>/Music/Lana/01.flac", fp);
    assert(!fclose(fp));
    fp = fopen("Playlists/Local.m3u", "wb");
    assert(fp && fputs("../Music/Lana/01.flac\n/<HDD1>/Music/Lana/02.flac\n"
                       "/<HDD0>/Music/Kino/02-Cafe\xcc\x81.mp3", fp) >= 0 && !fclose(fp));
    /* The custom directory is enumerated before the defaults, which are
     * enumerated before root. Equal folded titles must keep that order. */
    const char *extra[] = {"Road Trip/Zulu.m3u", "Playlists/zulu.m3u8", "Tea.m3u"};
    for (unsigned i = 0; i < 3; ++i) {
        fp = fopen(extra[i], "wb");
        assert(fp && fputs("/Music/Lana/01.flac\n", fp) >= 0 && !fclose(fp));
    }
    browse_providers(&g_worker, playlist_notice);
    /* Stored identities do not accept the aliases allowed in an M3U. */
    assert(browse_track_path("/Music/Lana/01.flac") == 1);
    assert(browse_track_path("/Music/Lana/01.FLAC") == -1);
    assert(browse_track_path("/Music/Kino/02-Cafe\xcc\x81.mp3") == -1);
    ui_shell_t sh;
    ui_shell_init(&sh, lib);
    down(&sh, 3);
    ui_shell_handle_key(&sh, UI_KEY_SELECT);
    assert(ui_shell_screen(&sh) == UI_SCREEN_PLAYLISTS);
    assert(lib->playlist_count == 11 && !strcmp(lib->playlists[0].name, "Evening"));
    assert(!strcmp(lib->playlists[1].name, "Local"));
    assert(!strcmp(lib->playlists[2].path, "/Tea.m3u"));
    assert(!strcmp(lib->playlists[3].path, "/Road Trip/Zulu.m3u"));
    assert(!strcmp(lib->playlists[4].path, "/Playlists/zulu.m3u8"));
    ui_shell_handle_key(&sh, UI_KEY_SELECT);
    assert(ui_shell_screen(&sh) == UI_SCREEN_PLAYLIST_TRACKS);
    const uint16_t *order;
    unsigned first, count, selected;
    ui_index_t playlist = lib->playlists[sh.stack[sh.depth - 1].context_idx].tracks;
    assert(ui_shell_queue(&sh, &order, &first, &count, &selected));
    assert(order == playlist.order && first == playlist.first && count == playlist.count && selected < count);
    ui_shell_handle_key(&sh, UI_KEY_MENU);
    down(&sh, 1);
    ui_shell_handle_key(&sh, UI_KEY_SELECT);
    down(&sh, 4);
    assert(ui_shell_queue(&sh, &order, &first, &count, &selected));
    const uint16_t expected[] = {2, 0, 1, 2, 1};
    assert(order && selected == 3 && count == 5 && !memcmp(order + first, expected, sizeof expected));
    /* Re-sorting Songs must not reorder or coalesce the borrowed M3U queue. */
    assert(browse_sort((struct rv_sort_choices){.list = {[RV_SORT_SONGS] = RV_SONG_ALBUM}}, NULL));
    assert(ui_shell_queue(&sh, &order, &first, &count, &selected));
    assert(selected == 3 && count == 5 && !memcmp(order + first, expected, sizeof expected));
    assert(browse_sort((struct rv_sort_choices){.list = {[RV_SORT_FLOW] = RV_FLOW_NAME}}, NULL));
    /* A second playlist reuses the provider's single track buffer. */
    assert(ui_shell_shortcut(&sh, UI_SHORTCUT_MUSIC));
    down(&sh, 6);
    ui_shell_handle_key(&sh, UI_KEY_SELECT);
    down(&sh, 2);
    ui_shell_handle_key(&sh, UI_KEY_SELECT);
    assert(ui_shell_queue(&sh, &order, &first, &count, &selected) && count == 2);
    for (int i = 0; i < 3; ++i) ui_shell_handle_key(&sh, UI_KEY_MENU);
    assert(ui_shell_queue(&sh, &order, &first, &count, &selected));
    assert(selected == 3 && count == 5 && !memcmp(order + first, expected, sizeof expected));
    ui_shell_handle_key(&sh, UI_KEY_MENU);
    down(&sh, 1);
    ui_shell_handle_key(&sh, UI_KEY_SELECT);
    assert(ui_shell_queue(&sh, &order, &first, &count, &selected));
    assert(order && count == 2 && order[first] == 1 && order[first + 1] == 3);
    ui_shell_goto(&sh, UI_SCREEN_MUSIC, -1);
    down(&sh, 6);
    ui_shell_handle_key(&sh, UI_KEY_SELECT);
    down(&sh, 6);
    ui_shell_handle_key(&sh, UI_KEY_SELECT);
    assert(ui_shell_queue(&sh, &order, &first, &count, &selected));
    assert(order && count == 2 && order[first] == 1 && order[first + 1] == 0);
    const struct {
        const char *name;
        unsigned count;
        uint16_t songs[2];
    } smart[] = {
        {"High-Resolution Audio", 1, {1}},
        {"Long-Form Tracks", 1, {3}},
        {"1980s", 2, {3, 2}},
        {"2010s", 2, {1, 0}},
        {"Missing Artwork", 2, {3, 2}},
    };
    for (unsigned i = 0; i < 5; ++i) {
        lib->load_playlist(6 + i);
        const ui_playlist_t *list = &lib->playlists[6 + i];
        assert(!list->path && !strcmp(list->name, smart[i].name));
        assert(list->tracks.count == smart[i].count);
        assert(!memcmp(list->tracks.order, smart[i].songs, smart[i].count * sizeof(uint16_t)));
    }
    art_worker_invalidate_album(&g_worker, 1);
    lib->discover_playlists();
    assert(lib->playlist_count == 10 && !playlist_error);
    const uint16_t *pixels;
    assert(art_worker_request_thumb(&g_worker, 1, &pixels) == ART_REQ_QUEUED);
    assert(art_worker_step(&g_worker, synth_decode, (void *)db));
    lib->discover_playlists();
    assert(lib->playlist_count == 11 && !strcmp(lib->playlists[10].name, "Missing Artwork"));
    /* Failure is reported, not cached as a successful empty playlist. */
    assert(!unlink("Tea.m3u"));
    lib->load_playlist(2);
    assert(playlist_error && !lib->playlists[2].tracks.count);
    fp = fopen("Tea.m3u", "wb");
    assert(fp && fputs("/Music/Kino/01.mp3\n", fp) >= 0 && !fclose(fp));
    lib->load_playlist(2);
    assert(lib->playlists[2].tracks.count == 1 && lib->playlists[2].tracks.order[0] == 2);
    for (unsigned i = 0; i < 3; ++i) assert(!unlink(extra[i]));
    assert(!unlink(".rockbox/config.cfg") && !unlink("Road Trip/Evening.M3U8"));
    assert(!unlink("Playlists/Local.m3u") && !rmdir("Playlists") && !rmdir("Road Trip"));
    assert(!rmdir(".rockbox") && !fchdir(cwd) && !close(cwd) && !rmdir(volume));
}

static void test_progress(ui_shell_t *sh, ui_fb_t *fb, uint16_t accent)
{
    static uint16_t clean[UI_FB_W * (UI_FB_H - UI_PROGRESS_TOP)];
    static uint16_t incremental[UI_FB_W * UI_FB_H];
    sh->progress_bg = clean;
    ui_shell_render(sh, fb);
    sh->playback.overlay = UI_OVERLAY_VOLUME;
    sh->playback.volume_pct = 75;
    uint16_t *strip = fb->pixels + UI_PROGRESS_TOP * UI_FB_W;
    memcpy(strip, clean, sizeof clean);
    ui_draw_progress(sh, fb);
    assert(fb->pixels[(UI_NP_PROG_Y + 1) * UI_FB_W + 160] == accent);
    memcpy(incremental, fb->pixels, sizeof incremental);
    ui_shell_render(sh, fb);
    assert(!memcmp(incremental, fb->pixels, sizeof incremental));
    sh->playback.overlay = UI_OVERLAY_SEEK;
    if (sh->playback.book.active) sh->playback.book.elapsed_sec = 0;
    else sh->playback.elapsed_sec = 0;
    memcpy(strip, clean, sizeof clean);
    ui_draw_progress(sh, fb);
    assert(fb->pixels[(UI_NP_PROG_Y - 1) * UI_FB_W + UI_NP_PROG_X] == accent);
    memcpy(incremental, fb->pixels, sizeof incremental);
    ui_shell_render(sh, fb);
    assert(!memcmp(incremental, fb->pixels, sizeof incremental));
    sh->notice = "Queued";
    memcpy(strip, clean, sizeof clean);
    ui_draw_progress(sh, fb);
    memcpy(incremental, fb->pixels, sizeof incremental);
    ui_shell_render(sh, fb);
    assert(!memcmp(incremental, fb->pixels, sizeof incremental));
    sh->notice = NULL;
}

static void choose_appearance(ui_shell_t *sh, int row)
{
    if (!sh->themes.custom) ui_shell_handle_key(sh, UI_KEY_PLAY);
    ui_shell_adjust(sh, row - ui_shell_selected(sh));
    ui_shell_handle_key(sh, UI_KEY_SELECT);
}

static void check_accent_cycle(ui_shell_t *sh)
{
    const ui_theme_t *theme = ui_theme_get(&sh->themes, sh->themes.candidate);
    const ui_theme_options_t *o = ui_current_options(sh);
    ui_theme_options_t before = *o;
    for (int light = 0; light <= 1; ++light) {
        int row = light ? UI_THEME_DAY : UI_THEME_NIGHT;
        choose_appearance(sh, row);
        assert(ui_theme_accent(theme, o, light) != theme->accent[light]);
        for (int i = 0; i < UI_THEME_SWATCHES && ui_theme_accent(theme, o, light) != theme->accent[light]; ++i)
            choose_appearance(sh, row);
        assert(!strcmp(ui_theme_accent_name(theme, o, light), theme->accent_name[light]));
        assert(ui_theme_accent(theme, o, light) == theme->accent[light]);
        assert(!memcmp(&before, o, sizeof before));
    }
    ui_shell_handle_key(sh, UI_KEY_MENU);
}

static void test_appearance_preferences(ui_library_t *lib, ui_fb_t *fb)
{
    ui_shell_t sh;
    ui_shell_init(&sh, lib);
    ui_appearance_t original = sh.settings.appearance;
    ui_shell_goto(&sh, UI_SCREEN_SETTINGS, -1);
    highlight_setting(&sh, UI_GROUP_SYSTEM, UI_SETTING_UI_MODE);
    ui_shell_handle_key(&sh, UI_KEY_SELECT);
    assert(ui_shell_is_classic(&sh));
    ui_shell_handle_key(&sh, UI_KEY_MENU);
    highlight_setting(&sh, UI_GROUP_APPEARANCE, UI_SETTING_THEMES);
    ui_shell_handle_key(&sh, UI_KEY_SELECT);
    ui_shell_render(&sh, fb);
    assert(fb->pixels[0] == UI_COL_BLACK);
    for (unsigned i = 0; i < UI_THEME_COUNT; ++i) {
        ui_shell_adjust(&sh, (int)i - ui_shell_selected(&sh));
        unsigned id = sh.themes.candidate;
        assert(ui_theme_index(id) == i && sh.themes.active == UI_PRESET_ORIGINAL);
        const ui_theme_t *p = ui_theme_get(&sh.themes, id);
        const ui_theme_options_t *o = ui_current_options(&sh);
        for (int light = 0; light <= 1; ++light) {
            ui_shell_handle_key(&sh, light ? UI_KEY_PREVIOUS : UI_KEY_NEXT);
            ui_shell_render(&sh, fb);
            assert(fb->pixels[0] == p->background[light]);
            assert(o->menu_light == light && o->player_light == (p->image < 0 && light));
            assert(*ui_theme_accent_name(p, o, light) != '#');
        }
        check_accent_cycle(&sh);
    }
    ui_shell_adjust(&sh, 4 - ui_shell_selected(&sh)); /* Two Lights */
    /* Wheel browsing must not reuse the previous theme's player frame. */
    static uint16_t thumbs[UI_THEME_THUMB * UI_THEME_IMAGES], previous[UI_THEME_PIXELS];
    for (int i = 0; i < UI_THEME_THUMB; ++i) thumbs[4 * UI_THEME_THUMB + i] = 0x1234;
    sh.themes.thumbs = thumbs;
    sh.themes.scenery = previous;
    ui_shell_render(&sh, fb);
    assert(fb->pixels[120 * UI_FB_W + 160] == 0x1234);
    sh.themes.scenery = NULL;
    choose_appearance(&sh, UI_THEME_NIGHT);
    choose_appearance(&sh, UI_THEME_COMPACT);
    ui_shell_handle_key(&sh, UI_KEY_PLAY);
    assert(ui_theme_preview_menu(&sh));
    ui_shell_render(&sh, fb);
    ui_shell_handle_key(&sh, UI_KEY_MENU);
    choose_appearance(&sh, UI_THEME_PICKER);
    ui_shell_handle_key(&sh, UI_KEY_MENU);
    assert(sh.themes.layout == 1 && !sh.themes.custom);
    ui_shell_render(&sh, fb);
    ui_shell_handle_key(&sh, UI_KEY_SELECT);
    assert(ui_shell_screen(&sh) == UI_SCREEN_SETTING_GROUP && !strcmp(ui_theme_get(&sh.themes, sh.themes.active)->name, "Two Lights"));
    ui_theme_record_t record;
    ui_theme_store(&sh, &record);
    ui_theme_defaults(&sh);
    assert(ui_theme_restore(&sh, &record));
    const ui_theme_options_t *o = ui_current_options(&sh);
    assert(o->menu_light && !o->player_light && o->compact && o->night && !o->day);
    assert(!sh.themes.options[UI_PRESET_ORIGINAL].compact && ui_shell_is_classic(&sh));
    ui_shell_render(&sh, fb);
    assert(fb->pixels[0] == UI_RGB565(255,248,230));
    ui_shell_goto(&sh, UI_SCREEN_NOW_PLAYING, -1);
    ui_shell_render(&sh, fb);
    assert(fb->pixels[0] == UI_RGB565(25,34,48));
    record.options[sh.themes.active].night = 255;
    assert(!ui_theme_restore(&sh, &record));
    ui_theme_install_t file = {.token=1, .base=UI_PRESET_ORIGINAL, .flags=64|4|2,
        .name="Sunset", .night_name="Honey", .day_name="Ink", .night=0xfff0, .light=0xffff};
    ui_theme_t custom_theme;
    assert(ui_theme_install(&sh, &file, &custom_theme));
    assert(ui_theme_count(&sh.themes) == 28 && sh.themes.active == UI_THEME_CUSTOM);
    assert(custom_theme.image == UI_THEME_IMAGES && !strcmp(custom_theme.accent_name[0], "Honey"));
    ui_shell_goto(&sh, UI_SCREEN_APPEARANCE, -1);
    assert(sh.themes.candidate == UI_THEME_CUSTOM);
    check_accent_cycle(&sh);
    choose_appearance(&sh, UI_THEME_LAYOUT);
    choose_appearance(&sh, UI_THEME_DAY);
    choose_appearance(&sh, UI_THEME_RESET);
    assert(!memcmp(ui_current_options(&sh), &sh.themes.installed_defaults, sizeof(ui_theme_options_t)));
    ui_shell_handle_key(&sh, UI_KEY_MENU);
    ui_shell_goto(&sh, UI_SCREEN_NOW_PLAYING, -1);
    file.flags |= 8; /* Uploaded images cannot double as Blur. */
    assert(!ui_theme_install(&sh, &file, &custom_theme));

    ui_appearance_t custom = {1, UI_PRESET_ORIGINAL, 1, UI_ACCENT_BLUE, 1, 1};
    uint8_t bytes[sizeof custom + 1] = {0};
    memcpy(bytes, &custom, sizeof custom);
    ui_shell_load_appearance(&sh, bytes, sizeof custom);
    assert(!memcmp(&custom, &sh.settings.appearance, sizeof custom));
    ui_shell_render(&sh, fb);
    assert(fb->pixels[0] == UI_COL_WHITE && ui_shell_is_classic(&sh));

    /* Reject each invalid field, not just bad versions. Don't keep a
     * previously loaded customization if a replacement is malformed. */
    const uint8_t invalid[] = {2, UI_PRESET_COUNT, 2, UI_ACCENT_COUNT, 2, 2};
    for (unsigned i = 0; i < sizeof invalid; ++i) {
        memcpy(bytes, &custom, sizeof custom);
        bytes[i] = invalid[i];
        sh.settings.appearance = custom;
        ui_shell_load_appearance(&sh, bytes, sizeof custom);
        assert(!memcmp(&original, &sh.settings.appearance, sizeof original));
    }
    memcpy(bytes, &custom, sizeof custom);
    for (unsigned n = 0; n <= sizeof bytes; ++n) {
        if (n == sizeof custom) continue;
        sh.settings.appearance = custom;
        ui_shell_load_appearance(&sh, bytes, n);
        assert(!memcmp(&original, &sh.settings.appearance, sizeof original));
    }
}

static void test_redraw_art(ui_fb_t *fb)
{
    static uint16_t full[UI_FB_W * UI_FB_H];
    ui_fb_t expected = {full, UI_FB_W, UI_FB_H};
    uint16_t art[17 * 23];
    for (unsigned i = 0; i < sizeof art / sizeof *art; ++i)
        art[i] = (uint16_t)(i * 7879u);

    /* The old full backdrop and an occluded expansion must agree even
     * through the fractional coverage at all four corners. */
    ui_fb_clear(fb, 0xf81f);
    ui_draw_blurred_backdrop(fb, art, 17, 23, 0x1903, UI_NP_ART_WEIGHT, 1);
    ui_draw_blurred_backdrop(&expected, art, 17, 23, 0x1903, UI_NP_ART_WEIGHT, 0);
    assert(fb->pixels[(UI_NP_ART_Y + UI_NP_ART_R) * UI_FB_W + UI_NP_ART_X] == 0xf81f);
    ui_blit_rrect_rgb565(fb, UI_NP_ART_X, UI_NP_ART_Y, UI_NP_ART_SIZE, UI_NP_ART_SIZE,
                         UI_NP_ART_R, art, 17, 23);
    ui_blit_rrect_rgb565(&expected, UI_NP_ART_X, UI_NP_ART_Y, UI_NP_ART_SIZE, UI_NP_ART_SIZE,
                         UI_NP_ART_R, art, 17, 23);
    assert(!memcmp(full, fb->pixels, sizeof full));

    /* Resolve arrivals by album ID, not the row in the sorted deck.
     * Exercise both wings with and without an opaque center texture. */
    const uint16_t order[] = {6, 10, 5, 3, 7, 2, 0, 11, 1, 4, 9, 8};
    ui_album_t albums[12];
    for (int i = 0; i < 12; ++i)
        albums[i] = (ui_album_t){.title = "Album", .album_artist = "Artist",
                                .art_w = 17, .art_h = 23};
    ui_library_t lib = {.albums = albums, .album_count = 12, .flow_order = order};
    ui_shell_t sh;
    ui_shell_init(&sh, &lib);
    assert(!ui_shell_redraw_art(&sh, fb, 0));
    ui_shell_goto(&sh, UI_SCREEN_COVER_FLOW, -1);
    assert(ui_shell_adjust(&sh, 5));
    assert(!ui_shell_redraw_art(&sh, fb, order[5]));
    assert(!memcmp(full, fb->pixels, sizeof full));
    assert(ui_shell_tick(&sh, 1000000));
    ui_shell_render(&sh, fb);
    assert(!ui_shell_redraw_art(&sh, fb, order[11]));
    for (int pass = 0; pass < 2; ++pass) {
        for (int row = 0; row <= 10; ++row) {
            int id = order[row];
            albums[id].art_pixels = pass ? NULL : art;
            /* A whole-deck repaint would erase this unrelated card. */
            int other = 100 * UI_FB_W + (row < 5 ? 300 : 20);
            uint16_t saved = fb->pixels[other];
            uint16_t marker = saved ^ 0xffff;
            fb->pixels[other] = marker;
            assert(ui_shell_redraw_art(&sh, fb, id));
            assert(fb->pixels[other] == marker);
            fb->pixels[other] = saved;
            ui_shell_render(&sh, &expected);
            assert(!memcmp(full, fb->pixels, sizeof full));
        }
    }
}

/* The worst covers for text are pure white in Dark and pure black in Light.
 * Check actual RGB565 extrema, not just how different presets compare. */
static void test_blur_contrast(ui_fb_t *fb)
{
    uint16_t art;
    ui_album_t album = {.art_pixels = &art, .art_w = 1, .art_h = 1};
    ui_track_t track = {.title = "Now Playing", .artist = "Artist", .duration_sec = 200};
    ui_library_t lib = {.albums = &album, .album_count = 1, .tracks = &track, .track_count = 1};
    for (int light = 0; light <= 1; ++light) {
        art = light ? UI_COL_BLACK : UI_COL_WHITE;
        ui_shell_t sh;
        ui_shell_init(&sh, &lib);
        sh.playback.track_index = 0;
        ui_shell_goto(&sh, UI_SCREEN_APPEARANCE, -1);
        if (light) choose_appearance(&sh, UI_THEME_MODE);
        int previous = 0;
        for (int contrast = 0; contrast <= 1; ++contrast) {
            if (contrast) choose_appearance(&sh, UI_THEME_CONTRAST);
            ui_shell_goto(&sh, UI_SCREEN_NOW_PLAYING, -1);
            ui_shell_render(&sh, fb);
            /* Invert Light so that larger values always indicate more ink. */
            int bg = (fb->pixels[0] >> 5) & 63;
            if (light) bg = 63 - bg;
            assert(bg > 0 && bg < 26);
            if (contrast) assert(bg < previous);
            previous = bg;
            int darkest = 0;
            for (int y = 50; y < 150; ++y)
                for (int x = UI_NP_TEXT_X; x < UI_NP_TEXT_X + UI_NP_TEXT_W; ++x) {
                    int ink = (fb->pixels[y * UI_FB_W + x] >> 5) & 63;
                    if (light) ink = 63 - ink;
                    if (ink > darkest) darkest = ink;
                }
            assert(darkest - bg >= 38);
            ui_shell_goto(&sh, UI_SCREEN_APPEARANCE, -1);
        }
    }
}

static int contains_color(ui_fb_t *fb, int x, int y, int w, int h, uint16_t color)
{
    for (int j = y; j < y + h; ++j)
        for (int i = x; i < x + w; ++i)
            if (fb->pixels[j * fb->w + i] == color) return 1;
    return 0;
}

static void test_book_now_playing(ui_fb_t *fb)
{
    static uint16_t full[UI_FB_W * UI_FB_H];
    ui_fb_t expected = {full, UI_FB_W, UI_FB_H};
    ui_track_t track = {.title = "A Long Voyage", .artist = "Author", .duration_sec = 600};
    ui_album_t album = {.title = track.title, .track_count = 1, .art_w = 1, .art_h = 1};
    ui_library_t lib = {.tracks = &track, .total_tracks = 1, .albums = &album, .total_albums = 1};
    ui_shell_t sh;
    ui_shell_init(&sh, &lib);
    ui_shell_goto(&sh, UI_SCREEN_NOW_PLAYING, -1);
    sh.playback = (ui_playback_t){.track_index = 0, .elapsed_sec = 150};
    ui_shell_render(&sh, &expected); /* Podcast with no artwork. */
    assert(full[60 * UI_FB_W + 30] == UI_COL_PLACEHOLDER);

    /* With chapter info off, the complete strip (including both clocks)
     * should match a track with the same duration and elapsed time. */
    sh.settings.books.chapter_info = 0;
    sh.settings.books.hide_placeholder = 0;
    sh.playback.book = (ui_book_status_t){.active = 1, .number = 2, .count = 7,
        .title = "First Light", .elapsed_sec = 150, .duration_sec = 600};
    track.duration_sec = 10800;
    sh.playback.elapsed_sec = 8100;
    ui_shell_render(&sh, fb);
    assert(!memcmp(full, fb->pixels, sizeof full));
    sh.settings.books.chapter_info = 1;
    sh.playback.book.number = 0;
    ui_shell_render(&sh, fb);
    assert(!memcmp(full, fb->pixels, sizeof full));

    sh.settings.books.hide_placeholder = 1;
    sh.playback.book.number = 2;
    sh.playback.book.title = NULL;
    ui_shell_render(&sh, &expected);
    assert(full[60 * UI_FB_W + 30] == UI_COL_BLACK);
    assert(contains_color(&expected, UI_NP_ART_X, UI_NP_ART_Y, UI_NP_ART_SIZE,
                          UI_NP_ART_SIZE, UI_COL_TEXT_PRIMARY));
    sh.playback.book.number = 3;
    ui_shell_render(&sh, fb);
    assert(memcmp(full, fb->pixels, sizeof full));
    sh.playback.book.number = 2;
    sh.playback.book.count = 8;
    ui_shell_render(&sh, fb);
    assert(memcmp(full, fb->pixels, sizeof full));
    sh.playback.book.title = "First Light";
    ui_shell_render(&sh, &expected);
    sh.playback.book.title = "Second Wind";
    ui_shell_render(&sh, fb);
    assert(memcmp(full, fb->pixels, sizeof full));

    int mid = (UI_NP_PROG_Y + 1) * UI_FB_W + UI_FB_W / 2;
    assert(fb->pixels[mid] == UI_COL_PROG_BG_DARK);
    sh.playback.book.duration_sec = 0;
    ui_shell_render(&sh, fb);
    assert(fb->pixels[mid] == UI_COL_PROG_FILL); /* Fall back to the track. */
    sh.playback.book.duration_sec = 24000000;
    sh.playback.book.elapsed_sec = 18000000;
    ui_shell_render(&sh, fb);
    assert(fb->pixels[mid] == UI_COL_PROG_FILL); /* Multi-file product exceeds 32 bits. */

    /* An arriving cover reclaims the artwork column. The longest credits
     * and badge must stay clear of the independently restored strip. */
    const uint16_t cover = 0x07e0;
    album.art_pixels = &cover;
    track.lossless = 1;
    track.title = "An Unexpected Journey Across the Northern Passage";
    track.artist = "An Author with an Exceptionally Long Name";
    sh.playback.book.title = "The Sudden Disappearance of the Aurora Borealis";
    sh.playback.book.elapsed_sec = 150;
    sh.playback.book.duration_sec = 600;
    ui_shell_render(&sh, fb);
    assert(fb->pixels[60 * UI_FB_W + 30] == cover);
    test_progress(&sh, fb, UI_COL_PROG_FILL);
    for (int i = 0; i < UI_FB_W * (UI_FB_H - UI_PROGRESS_TOP); ++i)
        assert(sh.progress_bg[i] == sh.progress_bg[0]);
}

static void test_neutral_light(ui_fb_t *fb)
{
    ui_track_t track = {.title = "Title", .artist = "Artist", .duration_sec = 200};
    ui_library_t lib = {.tracks = &track, .track_count = 1};
    ui_shell_t sh;
    ui_shell_init(&sh, &lib);
    sh.themes.options[0].menu_light = sh.themes.options[0].player_light = 1;
    sh.playback.track_index = 0;
    const ui_screen_t screens[] = {UI_SCREEN_SETTINGS, UI_SCREEN_NOW_PLAYING};
    uint16_t normal = 0;
    for (int contrast = 0; contrast <= 1; ++contrast) {
        sh.settings.appearance.high_contrast = contrast;
        for (unsigned i = 0; i < sizeof screens / sizeof *screens; ++i) {
            ui_shell_goto(&sh, screens[i], -1);
            ui_shell_render(&sh, fb);
            assert(fb->pixels[0] == UI_COL_WHITE);
            /* Red and blue have equal bit depth, even on antialiased edges. */
            for (int j = 0; j < fb->w * fb->h; ++j) {
                uint16_t pixel = fb->pixels[j];
                assert((pixel >> 11) == (pixel & 31));
            }
            if (screens[i] == UI_SCREEN_SETTINGS) {
                uint16_t pill = fb->pixels[(UI_LIST_TOP + 2) * fb->w + fb->w / 2];
                assert(pill != UI_COL_WHITE && pill != UI_COL_BLACK);
                if (contrast) assert(pill < normal);
                else normal = pill;
            }
        }
    }
}

static void test_accent_surfaces(ui_library_t *lib, ui_fb_t *fb)
{
    ui_shell_t sh;
    ui_shell_init(&sh, lib);
    sh.status.battery_pct = 100;
    for (int light = 0; light < 2; ++light) {
        sh.themes.options[0].menu_light = sh.themes.options[0].player_light = light;
        uint16_t rail[UI_ACCENT_COUNT], thumb[UI_ACCENT_COUNT], unfilled[UI_ACCENT_COUNT];
        uint16_t numbers[UI_ACCENT_COUNT][UI_TEXT_ROW_H * 24];
        for (int i = 0; i < UI_ACCENT_COUNT; ++i) {
            sh.themes.options[0].night = sh.themes.options[0].day = UI_THEME_SWATCHES + 1 + i;
            sh.themes.options[0].blur = 0;
            ui_shell_goto(&sh, UI_SCREEN_NOW_PLAYING, -1);
            sh.playback = (ui_playback_t){.track_index = 0, .elapsed_sec = 5, .volume_pct = 33};
            ui_shell_render(&sh, fb);
            int bar = (UI_NP_PROG_Y + 1) * fb->w + UI_NP_PROG_X;
            uint16_t accent = fb->pixels[bar + 2];
            assert(contains_color(fb, UI_STATUS_PAUSE_X, UI_STATUS_PAUSE_Y, 14, 15, accent));
            assert(contains_color(fb, UI_STATUS_BATT_X, UI_STATUS_BATT_Y, 29, 16, accent));
            unfilled[i] = fb->pixels[bar + UI_NP_PROG_W - 6];
            assert(unfilled[i] != accent && unfilled[i] != fb->pixels[0]);
            for (int volume = 0; volume < 2; ++volume) {
                sh.playback.overlay = volume ? UI_OVERLAY_VOLUME : UI_OVERLAY_SEEK;
                ui_shell_render(&sh, fb);
                assert(fb->pixels[bar + UI_NP_PROG_W - 6] == unfilled[i]);
            }
            ui_shell_goto(&sh, UI_SCREEN_CHOICE, UI_SETTING_EQ);
            ui_shell_render(&sh, fb);
            rail[i] = fb->pixels[(UI_SCROLL_Y + UI_SCROLL_H - 6) * fb->w + UI_SCROLL_X + 1];
            thumb[i] = fb->pixels[(UI_SCROLL_Y + 5) * fb->w + UI_SCROLL_X + 1];
            assert(rail[i] != thumb[i] && rail[i] != fb->pixels[0]);
            ui_shell_goto(&sh, UI_SCREEN_ALBUM_TRACKS, 0);
            ui_shell_render(&sh, fb);
            for (int j = 0; j < UI_TEXT_ROW_H; ++j)
                memcpy(&numbers[i][j * 24], fb->pixels +
                       (UI_LIST_TOP + UI_TEXT_ROW_PITCH + j) * fb->w + UI_TRACK_NUM_X,
                       24 * sizeof(uint16_t));
            for (int j = 0; j < i; ++j) {
                assert(rail[i] != rail[j] && thumb[i] != thumb[j] && unfilled[i] != unfilled[j]);
                assert(memcmp(numbers[i], numbers[j], sizeof numbers[i]));
            }
        }
    }
}

static void test_appearance_pixels(ui_library_t *lib, ui_fb_t *fb)
{
    static uint16_t full[UI_FB_W * UI_FB_H];
    ui_fb_t expected = {full, UI_FB_W, UI_FB_H};
    ui_shell_t sh;
    for (int light = 0; light <= 1; ++light) {
        ui_shell_init(&sh, lib);
        ui_shell_goto(&sh, UI_SCREEN_APPEARANCE, -1);
        choose_appearance(&sh, UI_THEME_RESET);
        if (light) choose_appearance(&sh, UI_THEME_MODE);
        uint16_t accents[UI_ACCENT_COUNT];
        for (int i = 0; i < UI_ACCENT_COUNT; ++i) {
            sh.themes.options[0].night = sh.themes.options[0].day = UI_THEME_SWATCHES + 1 + i;
            ui_shell_goto(&sh, UI_SCREEN_NOW_PLAYING, -1);
            sh.playback = (ui_playback_t){.track_index = 0, .elapsed_sec = 60};
            ui_shell_render(&sh, fb);
            accents[i] = fb->pixels[(UI_NP_PROG_Y + 1) * UI_FB_W + UI_NP_PROG_X + 8];
            for (int j = 0; j < i; ++j) assert(accents[i] != accents[j]);
        }
        assert(accents[UI_ACCENT_NEUTRAL] == (light ? UI_COL_BLACK : UI_COL_WHITE));

        ui_shell_goto(&sh, UI_SCREEN_APPEARANCE, -1);
        ui_shell_adjust(&sh, ui_theme_index(UI_PRESET_OCEAN) - ui_shell_selected(&sh));
        ui_shell_handle_key(&sh, UI_KEY_SELECT);
        ui_shell_goto(&sh, UI_SCREEN_APPEARANCE, -1);
        choose_appearance(&sh, UI_THEME_RESET);
        choose_appearance(&sh, UI_THEME_BACKDROP);
        if (light) choose_appearance(&sh, UI_THEME_MODE);
        for (int contrast = 0; contrast <= 1; ++contrast) {
            ui_shell_goto(&sh, UI_SCREEN_APPEARANCE, -1);
            if (contrast) choose_appearance(&sh, UI_THEME_CONTRAST);
            sh.themes.options[UI_PRESET_OCEAN].compact = contrast;
            sh.themes.options[UI_PRESET_OCEAN].fill = contrast;
            const ui_screen_t lists[] = {UI_SCREEN_SETTINGS, UI_SCREEN_HOME,
                                         UI_SCREEN_BUTTON_SHORTCUTS, UI_SCREEN_ALBUMS};
            for (unsigned i = 0; i < sizeof lists / sizeof *lists; ++i) {
                ui_shell_goto(&sh, lists[i], -1);
                ui_shell_render(&sh, fb);
                while (1) {
                    int old = ui_shell_selected(&sh), start = ui_shell_scroll(&sh), y, h;
                    if (!ui_shell_adjust(&sh, 1)) break;
                    assert(ui_shell_redraw_selection(&sh, fb, old, start, &y, &h));
                    ui_shell_render(&sh, &expected);
                    assert(!memcmp(full, fb->pixels, sizeof full));
                }
            }
            ui_shell_goto(&sh, UI_SCREEN_COVER_FLOW, -1);
            ui_shell_adjust(&sh, 1);
            ui_shell_render(&sh, fb);
            uint16_t background = fb->pixels[0];
            while (ui_shell_tick(&sh, 16667)) {
                ui_shell_redraw_deck(&sh, fb);
                ui_shell_render(&sh, &expected);
                assert(!memcmp(full, fb->pixels, sizeof full));
            }
            for (int solid = 0; solid <= 1; ++solid) {
                ui_shell_goto(&sh, UI_SCREEN_NOW_PLAYING, -1);
                sh.playback = (ui_playback_t){.track_index = 0};
                ui_shell_render(&sh, fb);
                assert((fb->pixels[0] == background) == solid);
                assert(fb->pixels[(UI_NP_ART_Y + 50) * UI_FB_W + UI_NP_ART_X + 50] != background);
                test_progress(&sh, fb, accents[UI_ACCENT_TEAL]);
                ui_shell_goto(&sh, UI_SCREEN_APPEARANCE, -1);
                choose_appearance(&sh, UI_THEME_BACKDROP);
            }
        }
    }
}

static void test_equalizer_choices(void)
{
    ui_shell_t sh;
    ui_shell_init(&sh, NULL);
    ui_shell_goto(&sh, UI_SCREEN_SETTINGS, -1);
    highlight_setting(&sh, UI_GROUP_SOUND, UI_SETTING_EQ);
    ui_shell_handle_key(&sh, UI_KEY_SELECT);
    ui_shell_adjust(&sh, 100);
    /* Custom is part of the system, including before any optional packages load. */
    assert(ui_shell_selected(&sh) == UI_EQ_CUSTOM);
    ui_shell_handle_key(&sh, UI_KEY_SELECT);
    assert(sh.settings.eq_preset == UI_EQ_CUSTOM);
    ui_shell_handle_key(&sh, UI_KEY_SELECT);
    assert(ui_shell_selected(&sh) == UI_EQ_CUSTOM);
    ui_shell_adjust(&sh, -100);
    ui_shell_handle_key(&sh, UI_KEY_MENU);
    assert(sh.settings.eq_preset == UI_EQ_CUSTOM);
    ui_shell_handle_key(&sh, UI_KEY_SELECT);
    ui_shell_adjust(&sh, -100);
    ui_shell_handle_key(&sh, UI_KEY_SELECT);
    assert(!sh.settings.eq_preset && ui_shell_screen(&sh) == UI_SCREEN_SETTING_GROUP);
}

static void test_playback_volume(void)
{
    int16_t pcm[] = {-32768, 32767, 120, -201, 4242};
    volume_output_pcm(pcm, 2, 1, 25);
    assert(pcm[0] == -32768 && pcm[1] == 32767 && pcm[2] == 120 && pcm[3] == -201);
    volume_output_pcm(pcm, 1, 0, 25);
    assert(!pcm[0] && !pcm[1] && pcm[2] == 120);
    volume_output_pcm(pcm + 2, 1, 25, 0);
    assert(!pcm[2] && !pcm[3] && pcm[4] == 4242);

    /* A saved mute survives attempts to turn up. A nonzero level must
     * never round down to a displayed zero, even at the very first step. */
    assert(volume_percent(0, 0) == 0);
    assert(volume_percent(1, 256) == 1);
    assert(volume_percent(255, 256) == 99);
    const int ceilings[] = {168, 222, 256};
    for (unsigned i = 0; i < sizeof ceilings / sizeof *ceilings; ++i) {
        int ceiling = ceilings[i];
        int floor = ceiling / 10;
        assert(volume_limit_step(0, 1, ceiling) == floor);
        assert(volume_limit_step(floor, -1, ceiling) == 0);
        assert(volume_limit_step(ceiling, -64, ceiling) == 0);
        assert(volume_limit_step(floor + 1, -1, ceiling) == floor);
        for (int curve = 0; curve <= 1; curve++) {
            assert(volume_step(0, 8, 0, curve) == 0);
            assert(volume_step(ceiling, -64, ceiling, curve) == 0);
            for (int level = 0; level <= ceiling; level++) {
                int up = volume_step(level, 1, ceiling, curve);
                int down = volume_step(level, -1, ceiling, curve);
                assert(up <= ceiling && (level == ceiling || up > level));
                assert(down >= 0 && (!level || down < level));
                assert(volume_step(level, 8, floor, curve) <= floor);
            }
        }
    }
    assert(volume_step(0, 8, 256, 1) < volume_step(0, 8, 256, 0));
    assert(volume_step(0, 64, 256, 1) == 256);
}

static uint32_t sort_added(unsigned track)
{
    static const uint32_t dates[] = {50, 0, 50, 100};
    return dates[track];
}

static void test_library_sorting(ui_library_t *lib, ui_fb_t *fb)
{
    ui_shell_t sh;
    ui_shell_init(&sh, lib);
    sh.settings.continuous = 1;
    sh.playback.track_index = 1;
    struct rv_sort_choices prefs = {.list = {
        RV_ALBUM_OLDEST, RV_ALBUM_NEWEST, RV_ARTIST_OLDEST, RV_SONG_YEAR
    }};
    assert(browse_sort(prefs, NULL));
    ui_shell_goto(&sh, UI_SCREEN_ALBUMS, -1);
    assert(ui_visible_album(&sh, 1) == 0 && ui_visible_album(&sh, 2) == 1);
    ui_shell_goto(&sh, UI_SCREEN_COVER_FLOW, -1);
    assert(ui_visible_album(&sh, 0) == 1 && ui_visible_album(&sh, 1) == 0);
    ui_shell_render(&sh, fb);
    assert(ui_shell_context(&sh) && sh.target.first == 2 && sh.target.count == 2);
    ui_shell_handle_key(&sh, UI_KEY_MENU);
    ui_shell_handle_key(&sh, UI_KEY_PLAY);
    const uint16_t *order;
    unsigned first, count, selected;
    assert(ui_shell_queue(&sh, &order, &first, &count, &selected));
    assert(!order && first == 2 && count == 2 && selected == 0);
    uint16_t songs[4];
    unsigned at = UINT32_MAX;
    assert(ui_album_tracks(lib, ui_album_scope(&sh), songs, 1, &at) == 4);
    assert(at == 3 && !memcmp(songs, (uint16_t[]){2, 3, 0, 1}, sizeof songs));

    /* Under this artist, include both her album and her guest appearance. */
    ui_shell_goto(&sh, UI_SCREEN_ARTISTS, -1);
    down(&sh, 2);
    ui_shell_handle_key(&sh, UI_KEY_SELECT);
    assert(ui_visible_album(&sh, 1) == 1 && ui_visible_album(&sh, 2) == 0);
    ui_shell_goto(&sh, UI_SCREEN_SONGS, -1);
    down(&sh, 2);
    assert(ui_shell_queue(&sh, &order, &first, &count, &selected));
    assert(count == 4 && selected == 1 && order[first] == 3 && order[first + selected] == 2);
    prefs.list[RV_SORT_SONGS] = RV_SONG_ARTIST;
    assert(browse_sort(prefs, NULL));
    assert(ui_shell_queue(&sh, &order, &first, &count, &selected));
    assert(!memcmp(order + first, (uint16_t[]){1, 3, 0, 2}, sizeof songs));
    prefs.list[RV_SORT_SONGS] = RV_SONG_ALBUM;
    assert(browse_sort(prefs, NULL));
    assert(ui_shell_queue(&sh, &order, &first, &count, &selected));
    assert(!memcmp(order + first, (uint16_t[]){0, 1, 2, 3}, sizeof songs));

    prefs.list[RV_SORT_SONGS] = RV_SONG_ADDED;
    prefs.list[RV_SORT_ALBUMS] = RV_ALBUM_ADDED;
    prefs.list[RV_SORT_FLOW] = RV_FLOW_NAME;
    assert(!browse_sort(prefs, NULL));
    assert(lib->flow_order && lib->flow_order[0] == 1 && lib->title_order[0] == 0);
    assert(browse_sort(prefs, sort_added));
    assert(ui_shell_queue(&sh, &order, &first, &count, &selected));
    assert(!memcmp(order + first, (uint16_t[]){3, 2, 0, 1}, sizeof songs));
    assert(sh.playback.track_index == 1 && !strcmp(lib->tracks[1].title, "Kill Kill"));
    ui_shell_goto(&sh, UI_SCREEN_ALBUMS, -1);
    assert(ui_visible_album(&sh, 1) == 1 && ui_visible_album(&sh, 2) == 0);
    assert(browse_sort((struct rv_sort_choices){.list = {[RV_SORT_FLOW] = RV_FLOW_NAME}}, NULL));
    assert(ui_visible_album(&sh, 1) == 0 && ui_visible_album(&sh, 2) == 1);
    assert(!memcmp(lib->title_order, (uint16_t[]){3, 1, 0, 2}, sizeof songs));

    /* Letter jumps must use the displayed order, never the underlying id. */
    ui_shell_goto(&sh, UI_SCREEN_SONGS, -1);
    assert(!ui_browse_label(&sh, 0) && !ui_browse_label(&sh, 5));
    assert(!strcmp(ui_browse_label(&sh, 2), "Kill Kill"));
    ui_show_album(&sh, 1);
    assert(ui_shell_screen(&sh) == UI_SCREEN_ALBUM_TRACKS);
    assert(ui_browse_label(&sh, 1) == lib->tracks[lib->albums[1].first_track].title);
    ui_shell_handle_key(&sh, UI_KEY_MENU);
    assert(ui_shell_screen(&sh) == UI_SCREEN_SONGS);
    ui_show_artist(&sh, 1);
    assert(ui_shell_screen(&sh) == UI_SCREEN_ALBUMS);
    assert(ui_browse_label(&sh, 1) == lib->albums[ui_visible_album(&sh, 1)].title);
    ui_shell_goto(&sh, UI_SCREEN_COVER_FLOW, -1);
    assert(ui_browse_label(&sh, 0) == lib->albums[ui_visible_album(&sh, 0)].title);
    assert(!ui_browse_label(&sh, 2));
    sh.settings.reduce_motion = 1;
    down(&sh, 1);
    ui_shell_tick(&sh, 1);
    assert(sh.cf_anim_q8 == 256 && !ui_shell_tick(&sh, 1));

    ui_shell_goto(&sh, UI_SCREEN_MUSIC, -1);
    down(&sh, 7);
    ui_shell_handle_key(&sh, UI_KEY_SELECT);
    assert(ui_shell_screen(&sh) == UI_SCREEN_EXPLORE);
    ui_shell_handle_key(&sh, UI_KEY_MENU);
    assert(ui_shell_screen(&sh) == UI_SCREEN_MUSIC && ui_shell_selected(&sh) == 7);
}

static void test_locale_switch(ui_fb_t *fb)
{
    /* A saved playlist can have exactly the same name as a built-in one.
     * Change languages without reopening the screen or reloading the lists. */
    const ui_playlist_t lists[] = {
        {.name = "Lossless", .path = "/Playlists/Lossless.m3u"},
        {.name = "Lossless"}
    };
    ui_library_t lib = {.playlists = lists, .playlist_count = 2};
    ui_shell_t sh;
    ui_shell_init(&sh, &lib);
    ui_shell_goto(&sh, UI_SCREEN_PLAYLISTS, -1);
    ui_locale_set("en_US");
    ui_shell_render(&sh, fb);
    const uint16_t *random = fb->pixels + UI_LIST_TOP * UI_FB_W;
    const uint16_t *saved = random + UI_TEXT_ROW_PITCH * UI_FB_W;
    const uint16_t *built_in = saved + UI_TEXT_ROW_PITCH * UI_FB_W;
    uint16_t original[UI_TEXT_ROW_H * UI_FB_W];
    memcpy(original, saved, sizeof original);
    assert(!memcmp(original, built_in, sizeof original));

    ui_locale_set("hy_AM");
    assert(!strcmp(ui_tr("Language"), "Լեզու"));
    assert(!strcmp(ui_tr("Lossless"), "Անկորուստ"));
    ui_shell_render(&sh, fb);
    assert(!memcmp(original, saved, sizeof original));
    assert(memcmp(original, built_in, sizeof original));

    ui_locale_set("en_US");
    ui_shell_render(&sh, fb);
    assert(!memcmp(original, built_in, sizeof original));
}

int main(void)
{
    test_playback_volume();
    ui_fb_t startup = {fb_pixels, UI_FB_W, UI_FB_H};
    test_art_startup(&startup);
    /* 1. A/B safe-boot + boot-stage breadcrumb ring + 2px RGB565 progress bar */
    struct renew_ab_state ab;
    renew_ab_init(&ab, 2);
    assert(renew_ab_stage_candidate(&ab, 2));
    assert(renew_ab_select_slot(&ab) == SLOT_CANDIDATE);

    struct renew_boot_ring ring;
    renew_boot_ring_init(&ring, 1);
    renew_boot_ring_push(&ring, BOOT_STAGE_INIT, 100, 0);
    renew_boot_ring_push(&ring, BOOT_STAGE_LIBRARY, 850, 0);

    /* Paint boot strip onto framebuffer */
    memset(fb_pixels, 0, sizeof fb_pixels);
    renew_boot_paint_progress(fb_pixels, BOOT_STAGE_LIBRARY);
    assert(fb_pixels[0] == RENEW_BOOT_COLOR_FILL);

    /* 2. Build & zero-copy mount flat binary RDB1 database with Rockbox Album Artist grouping */
    static const struct rdb_track_input inputs[] = {
        {
            .path = "/Music/Lana/01.flac", .title = "Kill Kill",
            .artist = "Lana Del Ray", .album_artist = "Lana Del Rey",
            .album = "A.K.A. Lizzy Grant", .genre = "Pop",
            .duration_ms = 237000, .sample_rate = 96000,
            .disc_number = 1, .track_number = 2, .year = 2010,
            .codec = RDB_CODEC_FLAC, .flags = RDB_TRACK_FLAG_LOSSLESS,
            .art_kind = RDB_ART_EMBEDDED, .art_offset = 64, .art_length = 4096,
        },
        {
            .path = "/Music/Lana/02.flac", .title = "Queen of the Gas Station",
            .artist = "Lana Del Rey feat. Someone", .album_artist = "Lana Del Rey",
            .album = "A.K.A. Lizzy Grant", .genre = "Pop",
            .duration_ms = 186000, .sample_rate = 44100,
            .disc_number = 1, .track_number = 1, .year = 2010,
            .codec = RDB_CODEC_FLAC, .flags = RDB_TRACK_FLAG_LOSSLESS,
            .art_kind = RDB_ART_EMBEDDED, .art_offset = 64, .art_length = 4096,
        },
        {
            .path = "/Music/Kino/01.mp3", .title = "Группа крови",
            .artist = "Кино", .album_artist = NULL, /* fallback to artist */
            .album = "Группа крови", .genre = "Rock",
            .duration_ms = 285000, .sample_rate = 44100,
            .disc_number = 1, .track_number = 1, .year = 1988,
            .codec = RDB_CODEC_MP3, .flags = 0,
            .art_kind = RDB_ART_NONE,
        },
        {
            .path = "/Music/Kino/02-Café.mp3", .title = "A New Start",
            .artist = "Lana Del Rey", .album_artist = "Кино",
            .album = "Группа крови", .genre = "Rock",
            .duration_ms = 600000, .sample_rate = 44100,
            .disc_number = 1, .track_number = 2, .year = 1988,
            .codec = RDB_CODEC_MP3, .art_kind = RDB_ART_NONE,
        },
    };
    struct rdb_allocator alloc = { .alloc = host_alloc, .free = host_free, .ctx = NULL };
    uint8_t *blob = NULL;
    size_t blob_size = 0;
    assert(renew_db_build(inputs, 4, &alloc, &blob, &blob_size) == RDB_OK);

    struct rdb db;
    assert(renew_db_mount(&db, blob, blob_size) == RDB_OK);
    /* Two tracks with different Track Artist ("Lana Del Ray" vs "Lana Del Rey feat. Someone")
     * MUST collapse into ONE Album Artist ("Lana Del Rey") and ONE Album! */
    assert(db.album_artist_count == 2);
    assert(db.album_count == 2);
    assert(db.track_count == 4);

    /* 3. Non-blocking art_worker + ui_shell rendering from mounted RDB1 */
    art_worker_init(&g_worker, on_art_ready, NULL);
    const uint16_t *thumb0 = NULL, *np0 = NULL;
    assert(art_worker_request_thumb(&g_worker, 0, &thumb0) == ART_REQ_QUEUED);
    assert(art_worker_request_np(&g_worker, 0, &np0) == ART_REQ_QUEUED);
    assert(art_worker_request_thumb(&g_worker, 1, &thumb0) == ART_REQ_QUEUED);
    /* Step worker: NP decodes first by priority, then thumbs */
    while (art_worker_step(&g_worker, synth_decode, &db)) {}
    assert(ready_callbacks >= 2);
    assert(art_worker_request_np(&g_worker, 0, &np0) == ART_REQ_HIT && np0 != NULL);
    assert(art_worker_request_thumb(&g_worker, 1, &thumb0) == ART_REQ_NEGATIVE && thumb0 == NULL);

    /* Bridge RDB1 -> ui_library_t and render Albums + Now Playing + Cover Flow */
    const char *aa_names[2];
    const char *ar_names[4];
    ui_album_t ui_albums[2];
    ui_track_t ui_tracks[4];
    for (uint32_t i = 0; i < db.album_artist_count; i++)
        aa_names[i] = rdb_str(&db, db.album_artists[i].name_off);
    for (uint32_t i = 0; i < db.artist_count; i++)
        ar_names[i] = rdb_str(&db, db.artists[i].name_off);
    for (uint32_t i = 0; i < db.album_count; i++) {
        const struct rdb_album *al = &db.albums[i];
        const uint16_t *px = art_worker_lookup_np(&g_worker, i);
        ui_albums[i] = (ui_album_t){
            .title = rdb_str(&db, al->name_off),
            .album_artist = rdb_str(&db, db.album_artists[al->album_artist_id].name_off),
            .year = al->year,
            .art_pixels = px,
            .art_w = px ? ART_NP_W : 0,
            .art_h = px ? ART_NP_H : 0,
            .first_track = (uint16_t)al->first_track_idx,
            .track_count = (uint16_t)al->track_count,
        };
    }
    for (uint32_t i = 0; i < db.track_count; i++) {
        uint32_t tid = db.album_tracks[i];
        const struct rdb_track *tr = &db.tracks[tid];
        ui_tracks[i] = (ui_track_t){
            .title = rdb_str(&db, tr->title_off),
            .artist = rdb_str(&db, tr->artist_off),
            .album_index = (uint16_t)tr->album_id,
            .track_num = tr->track_number,
            .duration_sec = tr->duration_ms / 1000u,
            .lossless = (tr->flags & RDB_TRACK_FLAG_LOSSLESS) != 0,
        };
    }

    ui_library_t lib = {
        .artists = ar_names, .artist_count = (uint16_t)db.artist_count,
        .album_artists = aa_names, .album_artist_count = (uint16_t)db.album_artist_count,
        .albums = ui_albums, .album_count = (uint16_t)db.album_count,
        .tracks = ui_tracks, .track_count = (uint16_t)db.track_count,
    };
    assert(browse_open(NULL, &db, &lib));
    ui_shell_t shell;
    ui_shell_init(&shell, &lib);
    shell.playback.track_index = 0;
    shell.playback.elapsed_sec = 42;
    ui_fb_t fb = { .pixels = fb_pixels, .w = UI_FB_W, .h = UI_FB_H };

    ui_shell_goto(&shell, UI_SCREEN_ALBUMS, -1);
    ui_shell_render(&shell, &fb);
    ui_shell_goto(&shell, UI_SCREEN_NOW_PLAYING, 0);
    ui_shell_render(&shell, &fb);
    /* Verify blurred backdrop painted non-black background pixels */
    uint32_t non_black = 0;
    for (size_t i = 0; i < UI_FB_W * UI_FB_H; i++)
        if (fb_pixels[i] != 0)
            non_black++;
    assert(non_black > 40000);
    test_progress(&shell, &fb, UI_COL_PROG_FILL);
    test_book_now_playing(&fb);
    test_appearance_preferences(&lib, &fb);
    test_appearance_pixels(&lib, &fb);
    test_neutral_light(&fb);
    test_accent_surfaces(&lib, &fb);
    test_redraw_art(&fb);
    test_blur_contrast(&fb);
    test_browse(&lib, &fb);
    test_random_browse(&lib, &fb);
    test_click_wheel(&fb);
    test_equalizer_choices();
    test_button_shortcuts(&lib);
    test_shortcut_navigation(&lib);
    test_menu_visibility();
    test_settings_groups(&fb);
    test_wheel_and_queue(&lib, &fb);
    test_playlists(&lib, &db);
    test_locale_switch(&fb);
    test_motion(&lib, &fb, &db);
    test_playback_speed();
    test_book_settings();
    test_library_sorting(&lib, &fb);
    browse_close();

    /* 4. Pure single-config USB MSC + trial watchdog + commit A/B boot */
    struct renew_usb_msc_desc_cfg ucfg = { .high_speed = true, .has_serial = true };
    uint8_t dev_desc[RENEW_USB_DEVICE_DESC_LEN];
    assert(renew_usb_build_device_desc(dev_desc, sizeof dev_desc, &ucfg) == 18);
    assert(dev_desc[17] == 1); /* bNumConfigurations == 1 (pure MSC) */
    uint8_t inq[RENEW_SCSI_INQUIRY_LEN];
    renew_scsi_build_inquiry(inq, NULL, NULL, NULL);
    assert(memcmp(inq + 8, "RenewOS Internal Storage", 24) == 0);

    struct renew_usb_trial trial;
    renew_usb_trial_init(&trial);
    uint32_t tok = renew_usb_trial_begin(&trial, 1000, 10000);
    assert(renew_usb_trial_is_pure_msc(&trial));
    assert(renew_usb_trial_ack(&trial, tok, 2500));
    assert(trial.state == RENEW_USB_TRIAL_COMMITTED);

    /* Commit A/B candidate boot after UI first frame + USB ready */
    renew_boot_ring_push(&ring, BOOT_STAGE_UI, 1900, non_black);
    renew_boot_ring_push(&ring, BOOT_STAGE_READY, 2000, 0);
    assert(renew_ab_commit_ok(&ab));
    assert(ab.active_slot == SLOT_CANDIDATE && ab.pending_trial == 0 && ab.boot_attempts == 0);
    assert(renew_ab_select_slot(&ab) == SLOT_CANDIDATE);

    uint8_t sector[RENEW_BOOT_SECTOR_SIZE];
    assert(renew_boot_ring_serialize(&ring, sector));
    struct renew_boot_ring ring2;
    assert(renew_boot_ring_deserialize(sector, &ring2) && ring2.count == 4);

    host_free(NULL, blob);
    printf("PASS: test_integration (boot_diag + renew_db + art_worker + ui_shell + usb_msc)\n");
    return 0;
}
