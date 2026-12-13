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
#include "renew_db.h"
#include "ui_shell.h"
#include "usb_debug_proto.h"
#include "usb_msc.h"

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
        assert(ui_shell_adjust(&sh, lists[i] == UI_SCREEN_SETTINGS ? 6 : INT32_MAX));
        int y, h;
        assert(ui_shell_redraw_selection(&sh, fb, 0, 0, &y, &h));
        assert(y == UI_LIST_TOP && y + h <= UI_FB_H);
        ui_shell_render(&sh, &expected);
        assert(!memcmp(full, fb->pixels, sizeof full));
        if (lists[i] == UI_SCREEN_SETTINGS) {
            ui_shell_handle_key(&sh, UI_KEY_SELECT);
            assert(sh.settings.scrobbling == 1);
            ui_shell_handle_key(&sh, UI_KEY_SELECT);
            assert(sh.settings.scrobbling == 0);
            sh.settings.scrobbling = -1;
            ui_shell_handle_key(&sh, UI_KEY_SELECT);
            assert(sh.settings.scrobbling == -1);
            assert(ui_shell_adjust(&sh, 1) && ui_shell_scroll(&sh) == 1);
            ui_shell_handle_key(&sh, UI_KEY_SELECT);
            assert(ui_shell_screen(&sh) == UI_SCREEN_ABOUT);
            ui_shell_handle_key(&sh, UI_KEY_MENU);
        } else {
            for (int y = UI_SCROLL_Y; y < UI_SCROLL_Y + UI_SCROLL_H; ++y)
                assert(fb->pixels[y * UI_FB_W + UI_SCROLL_X + 1] == UI_COL_BLACK);
        }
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
    while (ui_shell_tick(&sh)) {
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
    assert(ui_shell_selected(&sh) == 1);
    ui_shell_handle_key(&sh, UI_KEY_MENU);
    ui_shell_handle_key(&sh, UI_KEY_MENU);
    assert(ui_shell_screen(&sh) == UI_SCREEN_SONGS);
}

static void test_browse(ui_library_t *lib, ui_fb_t *fb)
{
    ui_shell_t sh;
    ui_shell_init(&sh, lib);
    const uint16_t *order;
    unsigned first, count, selected;
    assert(!ui_shell_queue(&sh, &order, &first, &count, &selected));
    down(&sh, 2);
    ui_shell_handle_key(&sh, UI_KEY_SELECT);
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
    ui_shell_goto(&sh, UI_SCREEN_ALBUM_ARTISTS, -1);
    down(&sh, 1);
    ui_shell_handle_key(&sh, UI_KEY_SELECT);
    assert(ui_visible_album(&sh, 1) == 0 && ui_visible_album(&sh, 2) == -1);

    ui_shell_goto(&sh, UI_SCREEN_HOME, -1);
    down(&sh, 5);
    assert(ui_shell_queue(&sh, &order, &first, &count, &selected));
    assert(!order && first == 0 && count == 4 && selected == 0);
    ui_shell_handle_key(&sh, UI_KEY_SELECT);
    assert(sh.settings.shuffle == 1 && ui_shell_screen(&sh) == UI_SCREEN_NOW_PLAYING);
    assert(sh.playback.track_index == 1 && sh.playback.elapsed_sec == 32 && !sh.status.is_playing);

    /* Empty library cannot initiate a shuffle or fabricate an active track. */
    ui_shell_init(&sh, NULL);
    down(&sh, 5);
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

static void test_playlists(ui_library_t *lib)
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
    ui_shell_t sh;
    ui_shell_init(&sh, lib);
    down(&sh, 1);
    ui_shell_handle_key(&sh, UI_KEY_SELECT);
    assert(ui_shell_screen(&sh) == UI_SCREEN_PLAYLISTS);
    assert(lib->playlist_count == 3 && !strcmp(lib->playlists[0].name, "Evening"));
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
    ui_shell_handle_key(&sh, UI_KEY_MENU);
    down(&sh, 1);
    ui_shell_handle_key(&sh, UI_KEY_SELECT);
    assert(ui_shell_queue(&sh, &order, &first, &count, &selected));
    assert(order && count == 2 && order[first] == 1 && order[first + 1] == 3);
    ui_shell_goto(&sh, UI_SCREEN_MUSIC, -1);
    down(&sh, 6);
    ui_shell_handle_key(&sh, UI_KEY_SELECT);
    down(&sh, 3);
    ui_shell_handle_key(&sh, UI_KEY_SELECT);
    assert(ui_shell_queue(&sh, &order, &first, &count, &selected));
    assert(order && count == 2 && order[first] == 1 && order[first + 1] == 0);
    assert(!unlink(".rockbox/config.cfg") && !unlink("Road Trip/Evening.M3U8"));
    assert(!unlink("Playlists/Local.m3u") && !rmdir("Playlists") && !rmdir("Road Trip"));
    assert(!rmdir(".rockbox") && !fchdir(cwd) && !close(cwd) && !rmdir(volume));
}

static void test_progress(ui_shell_t *sh, ui_fb_t *fb)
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
    assert(fb->pixels[(UI_NP_PROG_Y + 1) * UI_FB_W + 160] == UI_COL_PROG_FILL);
    memcpy(incremental, fb->pixels, sizeof incremental);
    ui_shell_render(sh, fb);
    assert(!memcmp(incremental, fb->pixels, sizeof incremental));
    sh->playback.overlay = UI_OVERLAY_SEEK;
    sh->playback.elapsed_sec = 0;
    memcpy(strip, clean, sizeof clean);
    ui_draw_progress(sh, fb);
    assert(fb->pixels[(UI_NP_PROG_Y - 1) * UI_FB_W + UI_NP_PROG_X] == UI_COL_WHITE);
    memcpy(incremental, fb->pixels, sizeof incremental);
    ui_shell_render(sh, fb);
    assert(!memcmp(incremental, fb->pixels, sizeof incremental));
}

int main(void)
{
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
            .duration_ms = 237000, .sample_rate = 44100,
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
            .duration_ms = 210000, .sample_rate = 44100,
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
            .album = rdb_str(&db, tr->album_off),
            .album_artist = rdb_str(&db, tr->album_artist_off),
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
    test_progress(&shell, &fb);
    test_browse(&lib, &fb);
    test_random_browse(&lib, &fb);
    test_wheel_and_queue(&lib, &fb);
    test_playlists(&lib);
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
    printf("PASS: test_v2_integration (boot_diag + renew_db + art_worker + ui_shell + usb_msc)\n");
    return 0;
}
