#include <assert.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "../ui/ui_draw.h"
#include "../ui/ui_figma_spec.h"
#include "../ui/ui_font.h"
#include "../ui/ui_locale.h"
#include "../ui/ui_shell.h"

/* --- Minimal dependency-free PNG writer (RGB888, stored zlib blocks) --- */

static uint32_t crc32_update(uint32_t crc, const uint8_t *buf, size_t len) {
    static uint32_t table[256];
    static int init = 0;
    if (!init) {
        for (uint32_t n = 0; n < 256u; ++n) {
            uint32_t c = n;
            for (int k = 0; k < 8; ++k) {
                c = (c & 1u) ? (0xEDB88320u ^ (c >> 1)) : (c >> 1);
            }
            table[n] = c;
        }
        init = 1;
    }
    uint32_t c = crc ^ 0xFFFFFFFFu;
    for (size_t i = 0; i < len; ++i) {
        c = table[(c ^ buf[i]) & 0xFFu] ^ (c >> 8);
    }
    return c ^ 0xFFFFFFFFu;
}

static uint32_t adler32_calc(const uint8_t *buf, size_t len) {
    uint32_t s1 = 1u, s2 = 0u;
    for (size_t i = 0; i < len; ++i) {
        s1 = (s1 + buf[i]) % 65521u;
        s2 = (s2 + s1) % 65521u;
    }
    return (s2 << 16) | s1;
}

static void put_be32(uint8_t *p, uint32_t v) {
    p[0] = (uint8_t)(v >> 24);
    p[1] = (uint8_t)(v >> 16);
    p[2] = (uint8_t)(v >> 8);
    p[3] = (uint8_t)(v);
}

static void write_png_chunk(FILE *fp, const char type[4], const uint8_t *data, uint32_t len) {
    uint8_t hdr[8];
    put_be32(hdr, len);
    memcpy(hdr + 4, type, 4);
    fwrite(hdr, 1, 8, fp);
    if (len > 0) fwrite(data, 1, len, fp);
    uint32_t crc = crc32_update(0u, hdr + 4, 4);
    if (len > 0) crc = crc32_update(crc, data, len);
    uint8_t cbuf[4];
    put_be32(cbuf, crc);
    fwrite(cbuf, 1, 4, fp);
}

static int save_fb_png(const char *path, const ui_fb_t *fb) {
    FILE *fp = fopen(path, "wb");
    if (!fp) {
        fprintf(stderr, "ERROR: cannot open %s for writing\n", path);
        return 0;
    }

    static const uint8_t sig[8] = { 137, 80, 78, 71, 13, 10, 26, 10 };
    fwrite(sig, 1, 8, fp);

    uint8_t ihdr[13];
    put_be32(ihdr + 0, (uint32_t)fb->w);
    put_be32(ihdr + 4, (uint32_t)fb->h);
    ihdr[8] = 8;  /* bit depth */
    ihdr[9] = 2;  /* RGB */
    ihdr[10] = 0; /* deflate */
    ihdr[11] = 0; /* filter */
    ihdr[12] = 0; /* no interlace */
    write_png_chunk(fp, "IHDR", ihdr, 13);

    size_t row_bytes = (size_t)fb->w * 3u + 1u;
    size_t raw_size = row_bytes * (size_t)fb->h;
    uint8_t *raw = (uint8_t *)malloc(raw_size);
    assert(raw != NULL);

    for (int y = 0; y < fb->h; ++y) {
        uint8_t *dst = raw + (size_t)y * row_bytes;
        dst[0] = 0; /* filter type None */
        for (int x = 0; x < fb->w; ++x) {
            uint16_t c = fb->pixels[y * fb->w + x];
            uint8_t r5 = (uint8_t)((c >> 11) & 0x1Fu);
            uint8_t g6 = (uint8_t)((c >> 5)  & 0x3Fu);
            uint8_t b5 = (uint8_t)(c         & 0x1Fu);
            dst[1 + x * 3 + 0] = (uint8_t)((r5 << 3) | (r5 >> 2));
            dst[1 + x * 3 + 1] = (uint8_t)((g6 << 2) | (g6 >> 4));
            dst[1 + x * 3 + 2] = (uint8_t)((b5 << 3) | (b5 >> 2));
        }
    }

    /* Wrap raw scanlines in uncompressed zlib stream (blocks up to 65535 bytes) */
    size_t nblocks = (raw_size + 65534u) / 65535u;
    size_t zsize = 2u + raw_size + nblocks * 5u + 4u;
    uint8_t *zbuf = (uint8_t *)malloc(zsize);
    assert(zbuf != NULL);

    size_t zp = 0;
    zbuf[zp++] = 0x78; /* CMF: deflate, 32K window */
    zbuf[zp++] = 0x01; /* FLG: no dict, check bits */

    size_t rem = raw_size;
    size_t off = 0;
    while (rem > 0) {
        uint16_t blen = (uint16_t)(rem > 65535u ? 65535u : rem);
        uint8_t bfinal = (rem <= 65535u) ? 1u : 0u;
        zbuf[zp++] = bfinal;
        zbuf[zp++] = (uint8_t)(blen & 0xFFu);
        zbuf[zp++] = (uint8_t)(blen >> 8);
        uint16_t nlen = (uint16_t)(~blen);
        zbuf[zp++] = (uint8_t)(nlen & 0xFFu);
        zbuf[zp++] = (uint8_t)(nlen >> 8);
        memcpy(zbuf + zp, raw + off, blen);
        zp += blen;
        off += blen;
        rem -= blen;
    }

    uint32_t adler = adler32_calc(raw, raw_size);
    put_be32(zbuf + zp, adler);
    zp += 4;

    write_png_chunk(fp, "IDAT", zbuf, (uint32_t)zp);
    write_png_chunk(fp, "IEND", NULL, 0);

    free(zbuf);
    free(raw);
    fclose(fp);
    return 1;
}

/* --- Procedural RGB565 album artworks (129x129) --- */

#define ART_SIZE 129
static uint16_t g_art_sunset[ART_SIZE * ART_SIZE];
static uint16_t g_art_ocean[ART_SIZE * ART_SIZE];
static uint16_t g_art_synth[ART_SIZE * ART_SIZE];
static uint16_t g_art_crimson[ART_SIZE * ART_SIZE];
static uint16_t g_art_emerald[ART_SIZE * ART_SIZE];

static void gen_art_sunset(uint16_t *dst) {
    for (int y = 0; y < ART_SIZE; ++y) {
        for (int x = 0; x < ART_SIZE; ++x) {
            int dx = x - 64;
            int dy = y - 56;
            int d2 = dx * dx + dy * dy;
            int r = 230 - (y * 140) / ART_SIZE;
            int g = 85 + ((ART_SIZE - y) * 90) / ART_SIZE;
            int b = 45 + (y * 120) / ART_SIZE;
            if (d2 < 34 * 34) {
                r = 255; g = 210 - (dy + 34); b = 90;
            } else if (d2 < 40 * 40) {
                r = 255; g = 140; b = 60;
            }
            if (y > 92) {
                int wave = ((x * 3 + y * 5) & 15) * 3;
                r = r / 3 + wave;
                g = g / 4;
                b = b / 2 + 25;
            }
            if (r < 0) r = 0;
            if (r > 255) r = 255;
            if (g < 0) g = 0;
            if (g > 255) g = 255;
            if (b < 0) b = 0;
            if (b > 255) b = 255;
            dst[y * ART_SIZE + x] = UI_RGB565(r, g, b);
        }
    }
}

static void gen_art_ocean(uint16_t *dst) {
    for (int y = 0; y < ART_SIZE; ++y) {
        for (int x = 0; x < ART_SIZE; ++x) {
            int r = 12 + (x * 45) / ART_SIZE;
            int g = 70 + (y * 115) / ART_SIZE;
            int b = 135 + ((ART_SIZE - y) * 95) / ART_SIZE;
            int diag = (x + y) % 28;
            if (diag < 6) {
                r += 30; g += 55; b += 40;
            }
            if (r > 255) r = 255;
            if (g > 255) g = 255;
            if (b > 255) b = 255;
            dst[y * ART_SIZE + x] = UI_RGB565(r, g, b);
        }
    }
}

static void gen_art_synth(uint16_t *dst) {
    for (int y = 0; y < ART_SIZE; ++y) {
        for (int x = 0; x < ART_SIZE; ++x) {
            int r = 55 + (y * 165) / ART_SIZE;
            int g = 18 + (x * 55) / ART_SIZE;
            int b = 120 + ((ART_SIZE - y) * 115) / ART_SIZE;
            int dx = x - 64;
            int dy = y - 64;
            int dist = dx * dx + dy * dy;
            if (dist > 28 * 28 && dist < 35 * 35) {
                r = 255; g = 90; b = 210;
            }
            if (r > 255) r = 255;
            if (g > 255) g = 255;
            if (b > 255) b = 255;
            dst[y * ART_SIZE + x] = UI_RGB565(r, g, b);
        }
    }
}

static void gen_art_crimson(uint16_t *dst) {
    for (int y = 0; y < ART_SIZE; ++y) {
        for (int x = 0; x < ART_SIZE; ++x) {
            int dx = x - 48;
            int dy = y - 48;
            int d = dx * dx + dy * dy;
            int glow = 220 - (d / 48);
            if (glow < 25) glow = 25;
            int r = glow;
            int g = glow / 5;
            int b = glow / 4 + 15;
            if (x > 84 && x < 92) {
                r = 240; g = 200; b = 120;
            }
            dst[y * ART_SIZE + x] = UI_RGB565(r, g, b);
        }
    }
}

/* Original print for the gallery's demo album: dusk over a mountain lake. */
static void gen_art_emerald(uint16_t *dst) {
    static const int ridge[][10] = {
        {48, 56, 44, 50, 62, 57, 64, 48, 39, 52},
        {42, 54, 58, 69, 71, 63, 57, 61, 53, 58},
        {73, 61, 65, 72, 77, 73, 69, 52, 48, 44},
        {50, 64, 70, 75, 80, 87, 85, 70, 68, 57}
    };
    static const uint16_t ink[] = {
        UI_RGB565(218, 127, 116), UI_RGB565(132, 105, 106),
        UI_RGB565(37, 104, 105), UI_RGB565(12, 62, 68)
    };
    uint32_t seed = 1;
    for (int y = 0; y < ART_SIZE; ++y) {
        for (int x = 0; x < ART_SIZE; ++x) {
            seed = seed * 1664525u + 1013904223u;
            int grain = (int)(seed >> 28) - 8;
            int dx = x - 72, dy = y - 44;
            uint16_t color = UI_RGB565(245 + grain, 128 + y + grain, 140 + y / 2 + grain);
            if (dx * dx + dy * dy < 25 * 25) color = UI_RGB565(255, 243, 196);
            for (unsigned i = 0; i < sizeof ink / sizeof *ink; ++i) {
                const int *p = ridge[i] + x / 16;
                int h = p[0] + ((p[1] - p[0]) * (x % 16) + grain * 2) / 16;
                if (y >= h) color = ink[i];
            }
            if (y >= 82) {
                int d = y - 82;
                int ripple = ((y * 13 + x / 11) % 9) * 3 + grain;
                color = UI_RGB565(85 - d + ripple, 167 - d + ripple, 154 - d + ripple);
                if (abs(dx) < 6 + d / 4 + grain && ripple > 10)
                    color = UI_RGB565(255, 219 - d, 150);
                if (x + d * 2 < 58 || x - d < 5 || x > 98 + d * 3 || x + d > 150)
                    color = UI_RGB565(9, 48 + grain, 52 + grain);
            }
            dst[y * ART_SIZE + x] = color;
        }
    }
}

/* --- Demo Library (Rockbox Album Artist + multi-script UTF-8) --- */

static const char *const k_artists[] = {
    "Daft Punk",
    "Đorđe Balašević",
    "Frank Ocean",
    "Кино",
    "Nujabes",
    "Radiohead",
    "Sade",
    "Tame Impala"
};

static const char *const k_album_artists[] = {
    "Daft Punk",
    "Đorđe Balašević",
    "Frank Ocean",
    "Кино",
    "Radiohead",
    "Various Artists"
};

static ui_album_t g_albums[6] = {
    { "Random Access Memories", "Daft Punk",         2013, NULL, ART_SIZE, ART_SIZE, 0,  4 },
    { "Blonde",                 "Frank Ocean",       2016, NULL, ART_SIZE, ART_SIZE, 4,  3 },
    { "In Rainbows",            "Radiohead",         2007, NULL, ART_SIZE, ART_SIZE, 7,  3 },
    { "Группа крови",           "Кино",              1988, NULL, ART_SIZE, ART_SIZE, 10, 2 },
    { "Dnevnik starog momka",   "Đorđe Balašević",   2001, NULL, ART_SIZE, ART_SIZE, 12, 2 },
    { "Untitled Demos",         "Various Artists",   2024, NULL, 0,        0,        14, 3 }
};

static const ui_track_t k_tracks[] = {
    { "Give Life Back to Music", "Daft Punk", 0, 1, 274, 1 },
    { "The Game of Love", "Daft Punk", 0, 2, 322, 1 },
    { "Giorgio by Moroder", "Daft Punk", 0, 3, 544, 1 },
    { "Instant Crush (feat. Julian Casablancas)", "Daft Punk", 0, 4, 337, 1 },
    { "Nikes", "Frank Ocean", 1, 1, 314, 1 },
    { "Ivy", "Frank Ocean", 1, 2, 249, 1 },
    { "Pink + White", "Frank Ocean", 1, 3, 184, 1 },
    { "15 Step", "Radiohead", 2, 1, 237, 1 },
    { "Bodysnatchers", "Radiohead", 2, 2, 242, 1 },
    { "Weird Fishes / Arpeggi", "Radiohead", 2, 3, 318, 1 },
    { "Группа крови", "Кино", 3, 1, 285, 1 },
    { "Закрой за мной дверь", "Кино", 3, 2, 256, 1 },
    { "Otilija", "Đorđe Balašević", 4, 1, 275, 0 },
    { "Ljerka", "Đorđe Balašević", 4, 2, 261, 0 },
    { "Late Night Tape Sketch", "Nujabes", 5, 1, 198, 0 },
    { "Summer", "Sade", 5, 2, 215, 0 },
    { "Waves", "Tame Impala", 5, 3, 184, 0 }
};

static const uint16_t k_title_order[] = {
    7, 8, 2, 0, 3, 5, 14, 13, 4, 12, 6, 15, 1, 16, 9, 10, 11
};
static const ui_index_t k_artist_albums[] = {
    {NULL, 0, 1}, {NULL, 4, 1}, {NULL, 1, 1}, {NULL, 3, 1},
    {NULL, 5, 1}, {NULL, 2, 1}, {NULL, 5, 1}, {NULL, 5, 1}
};
static const ui_index_t k_album_artist_albums[] = {
    {NULL, 0, 1}, {NULL, 4, 1}, {NULL, 1, 1}, {NULL, 3, 1}, {NULL, 2, 1}, {NULL, 5, 1}
};
static const ui_genre_t k_genres[] = {
    {"Alternative", {NULL, 7, 3}}, {"Electronic", {NULL, 0, 4}},
    {"Folk", {NULL, 12, 2}}, {"R&B", {NULL, 4, 3}}, {"Rock", {NULL, 10, 2}},
    {"Unknown Genre", {NULL, 14, 3}}
};
static const uint16_t k_evening[] = {5, 2, 15, 4, 9, 1, 16, 7, 14};
static const ui_playlist_t k_playlists[] = {
    {"Evening Drive", NULL, {k_evening, 0, 9}}, {"Lossless", NULL, {NULL, 0, 12}}
};

static uint32_t fb_hash(const ui_fb_t *fb) {
    return crc32_update(0u, (const uint8_t *)fb->pixels,
                        (size_t)(fb->w * fb->h) * sizeof(uint16_t));
}

/* Render comparable gallery views using the same preset action as the device. */
static int render_themes(const char *dir, ui_shell_t *sh, ui_fb_t *fb) {
    static const char *const names[] = {
        "original", "ocean", "paper", "dusk", "blossom", "grove", "glacier", "ember", "lagoon"
    };
    _Static_assert(sizeof names / sizeof *names == UI_PRESET_COUNT, "missing gallery preset");
    static uint16_t thumbs[UI_THEME_IMAGES * UI_THEME_THUMB], scenery[UI_THEME_PIXELS];
    FILE *art = fopen("hal/renewos/build/scenery.bin", "rb");
    if (!art || fread(thumbs, sizeof thumbs, 1, art) != 1) {
        fprintf(stderr, "Run the RenewOS RVX build before rendering the gallery.\n");
        return 1;
    }
    sh->themes.thumbs = thumbs;
    static const struct {
        ui_screen_t screen;
        int row;
        const char *name;
    } views[] = {
        {UI_SCREEN_HOME, 0, "home"},
        {UI_SCREEN_MUSIC, 1, "music"},
        {UI_SCREEN_SETTINGS, UI_SETTING_APPEARANCE, "settings"},
        {UI_SCREEN_APPEARANCE, 0, "appearance"},
        {UI_SCREEN_NOW_PLAYING, 0, "now-playing"},
        {UI_SCREEN_COVER_FLOW, 1, "cover-flow"}
    };
    sh->playback.track_index = 6; /* Pink + White, Blonde */
    sh->playback.elapsed_sec = 74;
    sh->status.is_playing = 1;
    for (int preset = 0; preset < UI_THEME_COUNT; ++preset) {
        ui_shell_goto(sh, UI_SCREEN_APPEARANCE, -1);
        ui_shell_adjust(sh, (int)ui_theme_index(preset) - ui_shell_selected(sh));
        ui_shell_handle_key(sh, UI_KEY_SELECT);
        assert(sh->themes.active == preset);
        char landscape[32];
        const char *name;
        if (preset < UI_PRESET_COUNT) name = names[preset];
        else {
            if (fread(scenery, sizeof scenery, 1, art) != 1) return 1;
            sh->themes.scenery = scenery;
            snprintf(landscape, sizeof landscape, "landscape-%02d", preset - UI_PRESET_COUNT + 1);
            name = landscape;
        }
        for (unsigned i = 0; i < sizeof views / sizeof *views; ++i) {
            ui_shell_goto(sh, views[i].screen, -1);
            if (views[i].row) ui_shell_adjust(sh, views[i].row);
            if (views[i].screen == UI_SCREEN_COVER_FLOW) ui_shell_tick(sh, UINT32_MAX);
            ui_shell_render(sh, fb);
            char path[512];
            int n = snprintf(path, sizeof path, "%s/%s-%s.png", dir, name, views[i].name);
            if (n < 0 || (size_t)n >= sizeof path || !save_fb_png(path, fb)) return 1;
        }
    }
    fclose(art);
    ui_shell_goto(sh, UI_SCREEN_APPEARANCE, -1);
    ui_shell_adjust(sh, 4 - ui_shell_selected(sh));
    ui_shell_handle_key(sh, UI_KEY_PREVIOUS);
    for (int i = 0; i < 3; i++) {
        sh->themes.layout = i;
        ui_shell_render(sh, fb);
        char path[512];
        snprintf(path, sizeof path, "%s/picker-%d.png", dir, i);
        assert(save_fb_png(path, fb));
    }
    ui_shell_handle_key(sh, UI_KEY_PLAY);
    ui_shell_adjust(sh, UI_THEME_DAY);
    ui_shell_render(sh, fb);
    char path[512];
    snprintf(path, sizeof path, "%s/customize.png", dir);
    assert(save_fb_png(path, fb));
    return 0;
}

static uint8_t selected_speed;

static int speed_panel(struct rv_panel *p, int event, int arg) {
    return ui_speed_panel(p, event, arg, &selected_speed);
}

static ui_book_prefs_t book_prefs;

static int book_panel(struct rv_panel *p, int event, int arg) {
    return ui_book_panel(p, event, arg, &book_prefs);
}

int main(int argc, char **argv) {
    gen_art_sunset(g_art_sunset);
    gen_art_ocean(g_art_ocean);
    gen_art_synth(g_art_synth);
    gen_art_crimson(g_art_crimson);
    gen_art_emerald(g_art_emerald);

    g_albums[0].art_pixels = g_art_sunset;
    g_albums[1].art_pixels = g_art_emerald;
    g_albums[2].art_pixels = g_art_synth;
    g_albums[3].art_pixels = g_art_crimson;
    g_albums[4].art_pixels = g_art_ocean;
    g_albums[5].art_pixels = NULL; /* untagged placeholder test */

    ui_library_t lib = {
        .artists = k_artists,
        .artist_count = (uint16_t)(sizeof(k_artists) / sizeof(k_artists[0])),
        .album_artists = k_album_artists,
        .album_artist_count = (uint16_t)(sizeof(k_album_artists) / sizeof(k_album_artists[0])),
        .albums = g_albums,
        .album_count = (uint16_t)(sizeof(g_albums) / sizeof(g_albums[0])),
        .tracks = k_tracks,
        .track_count = (uint16_t)(sizeof(k_tracks) / sizeof(k_tracks[0])),
        .title_order = k_title_order,
        .artist_albums = k_artist_albums,
        .album_artist_albums = k_album_artist_albums,
        .genres = k_genres,
        .genre_count = sizeof(k_genres) / sizeof(k_genres[0]),
        .playlists = k_playlists,
        .playlist_count = sizeof(k_playlists) / sizeof(k_playlists[0]),
    };

    static uint16_t pixels[UI_FB_W * UI_FB_H];
    ui_fb_t fb = { pixels, UI_FB_W, UI_FB_H };

    ui_shell_t sh;
    ui_shell_init(&sh, &lib);
    if (argc == 3 && !strcmp(argv[2], "--themes")) return render_themes(argv[1], &sh, &fb);

    static const struct {
        ui_screen_t screen;
        int context;
        const char *name;
    } extra[] = {
        {UI_SCREEN_SONGS, -1, "songs"},
        {UI_SCREEN_GENRES, -1, "genres"},
        {UI_SCREEN_GENRE_TRACKS, 1, "genre_tracks"},
        {UI_SCREEN_PLAYLISTS, -1, "playlists"},
        {UI_SCREEN_PLAYLIST_TRACKS, 0, "playlist_tracks"},
        {UI_SCREEN_ABOUT, -1, "about"},
        {UI_SCREEN_CLICK_WHEEL, -1, "click_wheel"},
        {UI_SCREEN_CHOICE, UI_SETTING_PLAY_MODE, "play_mode"},
        {UI_SCREEN_MENU_EDITOR, 0, "main_menu"},
        {UI_SCREEN_MENU_EDITOR, 1, "music_menu"},
        {UI_SCREEN_NOW_PLAYING, -1, "not_playing"},
        {UI_SCREEN_EXPLORE, -1, "explore"}
    };
    static const struct {
        int preset;
        ui_screen_t screen;
        int row;
        int high_contrast;
        const char *name;
    } looks[] = {
        {UI_PRESET_ORIGINAL, UI_SCREEN_SETTINGS, UI_SETTING_APPEARANCE, 0, "settings_appearance"},
        {UI_PRESET_ORIGINAL, UI_SCREEN_SETTINGS, UI_SETTING_LANGUAGE, 0, "settings_language"},
        {UI_PRESET_ORIGINAL, UI_SCREEN_APPEARANCE, 0, 0, "appearance_original"},
        {UI_PRESET_OCEAN, UI_SCREEN_APPEARANCE, UI_THEME_NIGHT, 0, "appearance_ocean"},
        {UI_PRESET_OCEAN, UI_SCREEN_NOW_PLAYING, 0, 0, "ocean_blur"},
        {UI_PRESET_PAPER, UI_SCREEN_APPEARANCE, UI_THEME_MODE, 0, "appearance_paper"},
        {UI_PRESET_PAPER, UI_SCREEN_NOW_PLAYING, 0, 0, "paper_solid"},
        {UI_PRESET_PAPER, UI_SCREEN_ALBUMS, 6, 0, "paper_albums"},
        {UI_PRESET_PAPER, UI_SCREEN_COVER_FLOW, 3, 0, "paper_cover_flow"},
        {UI_PRESET_PAPER, UI_SCREEN_APPEARANCE, UI_THEME_CONTRAST, 1, "high_contrast"},
        {UI_PRESET_OCEAN, UI_SCREEN_SONGS, 3, 1, "high_contrast_songs"},
        {UI_PRESET_DUSK, UI_SCREEN_HOME, 2, 0, "dusk_home"},
        {UI_PRESET_BLOSSOM, UI_SCREEN_MUSIC, 1, 0, "blossom_music"},
        {UI_PRESET_GROVE, UI_SCREEN_SETTINGS, UI_SETTING_PLAY_MODE, 0, "grove_settings"},
        {UI_PRESET_GLACIER, UI_SCREEN_NOW_PLAYING, 0, 0, "glacier_now_playing"},
        {UI_PRESET_ORIGINAL, UI_SCREEN_SETTINGS, UI_SETTING_DISPLAY, 0, "settings_display"},
        {UI_PRESET_PAPER, UI_SCREEN_EXPLORE, UI_EXPLORE_TRACK, 0, "paper_explore"}
    };
    enum { STANDARD_SCENES = 10 + sizeof(extra) / sizeof(extra[0]),
           SCENES = STANDARD_SCENES + sizeof(looks) / sizeof(looks[0]) };
    uint32_t hashes[SCENES];
    const char *out_dir = argc > 1 ? argv[1] : "sim/renders";
    char path[512];

    /* 01: Home (selected = 0 "Music") */
    assert(ui_shell_screen(&sh) == UI_SCREEN_HOME);
    assert(ui_shell_selected(&sh) == 0);
    assert(ui_shell_is_classic(&sh) == 0);
    ui_shell_render(&sh, &fb);
    const int pill_mid = (UI_LIST_TOP + UI_TEXT_ROW_H / 2) * UI_FB_W;
    assert(pixels[pill_mid + 280] == UI_COL_PILL_BG);
    assert(pixels[pill_mid + 5] == UI_COL_BLACK);
    assert(pixels[pill_mid + UI_PILL_X + UI_PILL_W - 1] == UI_COL_PILL_BG);
    assert(pixels[pill_mid + UI_SCROLL_X + 1] != UI_COL_BLACK);
    hashes[0] = fb_hash(&fb);
    snprintf(path, sizeof(path), "%s/01_home.png", out_dir);
    assert(save_fb_png(path, &fb));

    /* 02: Music (press SELECT on Home -> Music, scroll down to "Albums") */
    ui_shell_handle_key(&sh, UI_KEY_SELECT);
    assert(ui_shell_screen(&sh) == UI_SCREEN_MUSIC);
    ui_shell_handle_key(&sh, UI_KEY_DOWN); /* Artists */
    ui_shell_handle_key(&sh, UI_KEY_DOWN); /* Album Artists */
    ui_shell_handle_key(&sh, UI_KEY_DOWN); /* Albums */
    assert(ui_shell_selected(&sh) == 3);
    ui_shell_render(&sh, &fb);
    hashes[1] = fb_hash(&fb);
    snprintf(path, sizeof(path), "%s/02_music.png", out_dir);
    assert(save_fb_png(path, &fb));

    /* 03: Settings (MENU -> Home, navigate to Settings, toggle Classic mode & back) */
    ui_shell_handle_key(&sh, UI_KEY_MENU);
    assert(ui_shell_screen(&sh) == UI_SCREEN_HOME);
    ui_shell_adjust(&sh, 8); /* Settings */
    ui_shell_handle_key(&sh, UI_KEY_SELECT);
    assert(ui_shell_screen(&sh) == UI_SCREEN_SETTINGS);
    /* Navigate to UI Mode (row 5) and test Classic toggle */
    for (int i = 0; i < UI_SETTING_UI_MODE; ++i) ui_shell_handle_key(&sh, UI_KEY_DOWN);
    assert(ui_shell_selected(&sh) == UI_SETTING_UI_MODE);
    assert(ui_shell_is_classic(&sh) == 0);
    ui_shell_handle_key(&sh, UI_KEY_SELECT);
    assert(ui_shell_is_classic(&sh) == 1);
    ui_shell_handle_key(&sh, UI_KEY_SELECT);
    assert(ui_shell_is_classic(&sh) == 0);
    /* Move up to EQ (row 2) for nice screenshot */
    ui_shell_handle_key(&sh, UI_KEY_UP);
    ui_shell_handle_key(&sh, UI_KEY_UP);
    ui_shell_handle_key(&sh, UI_KEY_UP);
    ui_shell_render(&sh, &fb);
    hashes[2] = fb_hash(&fb);
    snprintf(path, sizeof(path), "%s/03_settings.png", out_dir);
    assert(save_fb_png(path, &fb));

    /* 04: Artists (with scrolling past row 7 to verify scrollbar movement) */
    ui_shell_goto(&sh, UI_SCREEN_ARTISTS, -1);
    ui_shell_handle_key(&sh, UI_KEY_DOWN);
    ui_shell_handle_key(&sh, UI_KEY_DOWN); /* Đorđe Balašević */
    ui_shell_handle_key(&sh, UI_KEY_DOWN); /* Frank Ocean */
    ui_shell_handle_key(&sh, UI_KEY_DOWN); /* Кино */
    assert(ui_shell_selected(&sh) == 4);
    ui_shell_render(&sh, &fb);
    hashes[3] = fb_hash(&fb);
    snprintf(path, sizeof(path), "%s/04_artists.png", out_dir);
    assert(save_fb_png(path, &fb));

    /* Eight artists plus the random action. */
    for (int i = 0; i < 4; ++i) ui_shell_handle_key(&sh, UI_KEY_DOWN);
    assert(ui_shell_selected(&sh) == 8);
    assert(ui_shell_scroll(&sh) == 2);

    /* 05: Album Artists */
    ui_shell_goto(&sh, UI_SCREEN_ALBUM_ARTISTS, -1);
    ui_shell_handle_key(&sh, UI_KEY_DOWN);
    ui_shell_handle_key(&sh, UI_KEY_DOWN); /* Đorđe Balašević */
    ui_shell_render(&sh, &fb);
    hashes[4] = fb_hash(&fb);
    snprintf(path, sizeof(path), "%s/05_album_artists.png", out_dir);
    assert(save_fb_png(path, &fb));

    /* 06: Albums (40x40 r=10 covers + Album Artist subtitle) */
    ui_shell_goto(&sh, UI_SCREEN_ALBUMS, -1);
    ui_shell_handle_key(&sh, UI_KEY_DOWN); /* first album */
    ui_shell_render(&sh, &fb);
    /* One compact action, then three full covers. */
    assert(pixels[80 * UI_FB_W + 280] == UI_COL_PILL_BG);
    assert(pixels[190 * UI_FB_W + 30] != UI_COL_BLACK);
    hashes[5] = fb_hash(&fb);
    snprintf(path, sizeof(path), "%s/06_albums.png", out_dir);
    assert(save_fb_png(path, &fb));

    /* 07: Album Tracks (Random Access Memories: 01, 02, 03, 04) */
    ui_shell_goto(&sh, UI_SCREEN_ALBUM_TRACKS, 0);
    ui_shell_handle_key(&sh, UI_KEY_DOWN);
    ui_shell_handle_key(&sh, UI_KEY_DOWN); /* 02 The Game of Love */
    ui_shell_render(&sh, &fb);
    hashes[6] = fb_hash(&fb);
    snprintf(path, sizeof(path), "%s/07_album_tracks.png", out_dir);
    assert(save_fb_png(path, &fb));

    /* 08: Now Playing — Short 1-line title ("Pink + White", Frank Ocean, Emerald blurred backdrop) */
    ui_shell_goto(&sh, UI_SCREEN_NOW_PLAYING, -1);
    sh.playback.track_index = 6; /* Pink + White */
    sh.playback.elapsed_sec = 74;
    sh.status.is_playing = 1;
    ui_shell_render(&sh, &fb);
    /* Verify blurred backdrop is non-black at bottom-left corner */
    assert(pixels[235 * UI_FB_W + 5] != UI_COL_BLACK);
    hashes[7] = fb_hash(&fb);
    snprintf(path, sizeof(path), "%s/08_now_playing_short.png", out_dir);
    assert(save_fb_png(path, &fb));

    /* 09: Now Playing — long title and artist share the column with Lossless. */
    sh.playback.elapsed_sec = 142;
    sh.status.is_hold = 1;
    ui_track_t long_credit = k_tracks[3];
    long_credit.artist = "Daft Punk featuring Julian Casablancas and The Strokes";
    lib.tracks = &long_credit;
    sh.playback.track_index = 0;
    ui_shell_render(&sh, &fb);
    lib.tracks = k_tracks;
    assert(pixels[235 * UI_FB_W + 5] != UI_COL_BLACK);
    hashes[8] = fb_hash(&fb);
    snprintf(path, sizeof(path), "%s/09_now_playing_long.png", out_dir);
    assert(save_fb_png(path, &fb));
    sh.status.is_hold = 0;

    ui_library_t spoken = lib;
    ui_track_t episode = k_tracks[3];
    episode.title = "Episode 18: Crossing the Ice";
    episode.artist = "Field Notes";
    episode.lossless = 0;
    spoken.tracks = &episode;
    spoken.track_count = 0;
    spoken.total_tracks = 1;
    spoken.total_albums = lib.album_count;
    sh.lib = &spoken;
    selected_speed = sh.settings.spoken_quarters = 5;
    ui_shell_render(&sh, &fb);
    snprintf(path, sizeof path, "%s/spoken.png", out_dir);
    assert(save_fb_png(path, &fb));
    assert(ui_panel_open(&sh, speed_panel, 0) == RV_PANEL_OK);
    ui_shell_render(&sh, &fb);
    snprintf(path, sizeof path, "%s/playback_speed.png", out_dir);
    assert(save_fb_png(path, &fb));
    assert(ui_panel_event(&sh, RV_PANEL_BACK, 0) == RV_PANEL_CLOSE);

    ui_track_t book = {.title = "The Glass Coast", .artist = "Nora Vale", .duration_sec = 10800};
    ui_album_t volume = {.title = book.title, .track_count = 1, .art_w = ART_SIZE, .art_h = ART_SIZE};
    spoken.tracks = &book;
    spoken.albums = &volume;
    spoken.album_count = 0;
    spoken.total_albums = 1;
    sh.playback.elapsed_sec = 4967;
    sh.playback.book = (ui_book_status_t){
        .active = 1, .number = 6, .count = 14, .title = "Across the Narrows",
        .elapsed_sec = 287, .duration_sec = 756
    };
    ui_shell_render(&sh, &fb);
    snprintf(path, sizeof path, "%s/audiobook_no_cover.png", out_dir);
    assert(save_fb_png(path, &fb));
    volume.art_pixels = g_art_emerald;
    ui_shell_render(&sh, &fb);
    snprintf(path, sizeof path, "%s/audiobook_cover.png", out_dir);
    assert(save_fb_png(path, &fb));

    book_prefs = sh.settings.books;
    assert(ui_panel_open(&sh, book_panel, 0) == RV_PANEL_OK);
    ui_shell_adjust(&sh, 2); /* Progress Bar */
    ui_shell_render(&sh, &fb);
    snprintf(path, sizeof path, "%s/audiobook_settings.png", out_dir);
    assert(save_fb_png(path, &fb));
    assert(ui_panel_event(&sh, RV_PANEL_BACK, 0) == RV_PANEL_CLOSE);
    sh.lib = &lib;

    /* Also verify untagged Now Playing uses #000000 backdrop + #1C1C1C placeholder */
    sh.playback = (ui_playback_t){.track_index = 14, .elapsed_sec = 142};
    ui_shell_render(&sh, &fb);
    assert(pixels[235 * UI_FB_W + 5] == UI_COL_BLACK);
    assert(pixels[60 * UI_FB_W + 30] == UI_COL_PLACEHOLDER);

    /* 10: Cover Flow (centered album index 2 "In Rainbows", floating inward decks + mirror floor reflection) */
    ui_shell_goto(&sh, UI_SCREEN_COVER_FLOW, -1);
    ui_shell_handle_key(&sh, UI_KEY_DOWN);
    ui_shell_handle_key(&sh, UI_KEY_DOWN); /* target index 2 */
    assert(ui_shell_selected(&sh) == 2);
    /* Exercise smooth floating glide animation until settled */
    int anim_ticks = 0;
    while (ui_shell_tick(&sh, 33000u)) {
        anim_ticks++;
        assert(anim_ticks < 64);
    }
    assert(anim_ticks >= 4);
    assert(sh.cf_anim_q8 == 2 * 256);
    ui_shell_render(&sh, &fb);
    /* Verify soft mirror floor reflection below center cover (y=168..190) and pure #000000 above/below captions */
    assert(pixels[174 * UI_FB_W + 160] != UI_COL_BLACK);
    assert(pixels[191 * UI_FB_W + 160] == UI_COL_BLACK);
    assert(pixels[236 * UI_FB_W + 160] == UI_COL_BLACK);
    hashes[9] = fb_hash(&fb);
    snprintf(path, sizeof(path), "%s/10_cover_flow.png", out_dir);
    assert(save_fb_png(path, &fb));
    ui_shell_init(&sh, &lib);
    for (int i = 10; i < STANDARD_SCENES; ++i) {
        ui_shell_goto(&sh, extra[i - 10].screen, extra[i - 10].context);
        ui_shell_render(&sh, &fb);
        hashes[i] = fb_hash(&fb);
        snprintf(path, sizeof(path), "%s/%02d_%s.png", out_dir, i + 1, extra[i - 10].name);
        assert(save_fb_png(path, &fb));
    }

    for (int i = STANDARD_SCENES; i < SCENES; ++i) {
        int n = i - STANDARD_SCENES;
        ui_shell_init(&sh, &lib);
        ui_shell_goto(&sh, UI_SCREEN_APPEARANCE, -1);
        ui_shell_adjust(&sh, looks[n].preset);
        ui_shell_handle_key(&sh, UI_KEY_SELECT);
        if (looks[n].preset == UI_PRESET_PAPER) ui_shell_handle_key(&sh, UI_KEY_PREVIOUS);
        if (looks[n].preset == UI_PRESET_OCEAN) sh.themes.options[UI_PRESET_OCEAN].blur = 1;
        sh.settings.appearance.high_contrast = looks[n].high_contrast;
        ui_shell_goto(&sh, looks[n].screen, -1);
        if (looks[n].screen == UI_SCREEN_APPEARANCE && looks[n].row)
            ui_shell_handle_key(&sh, UI_KEY_PLAY);
        ui_shell_adjust(&sh, looks[n].row);
        if (looks[n].screen == UI_SCREEN_COVER_FLOW) {
            ui_shell_tick(&sh, UINT32_MAX);
        }
        sh.playback.track_index = 6;
        sh.playback.elapsed_sec = 74;
        sh.status.is_playing = 1;
        ui_shell_render(&sh, &fb);
        hashes[i] = fb_hash(&fb);
        snprintf(path, sizeof(path), "%s/%02d_%s.png", out_dir, i + 1, looks[n].name);
        assert(save_fb_png(path, &fb));
    }

    for (int i = 0; i < SCENES; ++i) {
        for (int j = i + 1; j < SCENES; ++j) {
            assert(hashes[i] != hashes[j]);
        }
    }

    ui_shell_init(&sh, &lib);
    ui_locale_set("hy_AM");
    ui_shell_render(&sh, &fb);
    assert(fb_hash(&fb) != hashes[0]);
    snprintf(path, sizeof(path), "%s/armenian_home.png", out_dir);
    assert(save_fb_png(path, &fb));
    ui_locale_set("en_US");
    ui_shell_render(&sh, &fb);
    assert(fb_hash(&fb) == hashes[0]);

    ui_shell_goto(&sh, UI_SCREEN_APPEARANCE, -1);
    ui_shell_handle_key(&sh, UI_KEY_PREVIOUS);
    ui_shell_handle_key(&sh, UI_KEY_PLAY);
    ui_shell_adjust(&sh, UI_THEME_CONTRAST);
    for (int contrast = 0; contrast <= 1; ++contrast) {
        if (contrast) ui_shell_handle_key(&sh, UI_KEY_SELECT);
        ui_shell_render(&sh, &fb);
        snprintf(path, sizeof(path), "%s/original_light%s.png", out_dir,
                 contrast ? "_contrast" : "");
        assert(save_fb_png(path, &fb));
    }

    printf("sim_main: ALL assertions passed; %d 320x240 PNGs written to %s\n", SCENES + 8, out_dir);
    return 0;
}
