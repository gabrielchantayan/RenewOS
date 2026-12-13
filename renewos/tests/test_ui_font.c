/* Host-only renderer checks. Pass a PPM path to save the multilingual proof. */
#include <assert.h>
#include <stdio.h>
#include <string.h>
#include "ui_font.h"

enum { W = 320, H = 80, INK = 0xffff };
static uint16_t actual[H * W], expected[H * W];
static ui_fb_t a = {actual, W, H}, b = {expected, W, H};

static void reset(void) {
    memset(actual, 0, sizeof(actual));
    memset(expected, 0, sizeof(expected));
}

static void same(void) {
    assert(memcmp(actual, expected, sizeof(actual)) == 0);
}

static int piece(ui_font_id_t id, int x, const char *text) {
    return x + ui_font_draw(&b, id, x, 0, INK, text);
}

/* Compare against independent glyphs/runs painted in visual order. */
static void order(ui_font_id_t id, const char *text, const char *left,
                  const char *middle, const char *right) {
    reset();
    int width = ui_font_draw(&a, id, 0, 0, INK, text);
    int x1 = ui_font_measure(id, left);
    int x2 = x1 + ui_font_measure(id, middle);
    assert(piece(id, x2, right) == width);
    piece(id, x1, middle);
    piece(id, 0, left);
    same();
}

static void arabic(ui_font_id_t id) {
    order(id, "بتب", "\ufe90", "\ufe98", "\ufe91");
    order(id, "بلا", "\ufefc", "\ufe91", "");
    order(id, "لأ", "\ufef7", "", "");
    order(id, "ب\u200cب", "\ufe8f", "\ufe8f", "");
    order(id, "بABC 12", "ABC 12", "\ufe8f", "");
    order(id, "ب12:34ب", "\ufe8f", "12:34", "\ufe8f");
    order(id, "ب١٢٣ب", "\ufe8f", "١٢٣", "\ufe8f");
    order(id, "曲ب12", "曲", "12", "\ufe8f");
    reset();
    assert(ui_font_draw(&a, id, 8, 0, INK, "بِلَاد") ==
           ui_font_draw(&b, id, 8, 0, INK, "بلاد"));
    assert(memcmp(actual, expected, sizeof(actual)) != 0);

    /* A joining word cut short has a final, not medial, tail. */
    reset();
    int w = ui_font_measure(id, "بب…");
    assert(ui_font_draw_ellipsis(&a, id, 0, 0, w, INK, "بببببببببببببببب") == w);
    ui_font_draw_ellipsis(&b, id, 0, 0, w, INK, "بب…");
    same();
    reset();
    w = ui_font_measure(id, "بلا");
    assert(ui_font_wrap_lines(id, w, "بلا بلا") == 2);
    assert(ui_font_draw_wrapped(&a, id, 0, 0, w, 2, INK, "بلا بلا") == 2);
    ui_font_draw_ellipsis(&b, id, 0, 0, w, INK, "بلا");
    ui_font_draw_ellipsis(&b, id, 0, ui_font_line_height(id) + 2, w, INK, "بلا");
    same();
}

static void international(ui_font_id_t id, int em) {
    const char *letters[] = {"Ա", "ά", "Ё", "Ы", "ب", "樂", "乐", "あ", "カ", "한"};
    for (unsigned i = 0; i < sizeof(letters) / sizeof(letters[0]); ++i) {
        reset();
        int w = ui_font_draw(&a, id, 4, 0, INK, letters[i]);
        assert(w > 0 && memcmp(actual, expected, sizeof(actual)) != 0);
        ui_font_draw(&b, id, 4, 0, INK, "?");
        assert(memcmp(actual, expected, sizeof(actual)) != 0);
    }
    assert(ui_font_measure(id, "音楽한국語かなカナ") == 9 * em);
    reset();
    assert(ui_font_draw(&a, id, 0, 0, INK, "か\u3099ハ\u309a\u1112\u1161\u11ab") == 3 * em);
    ui_font_draw(&b, id, 0, 0, INK, "がパ한");
    same();
    reset();
    int greek_width = ui_font_measure(id, "α");
    assert(ui_font_draw_ellipsis(&a, id, 0, 0, greek_width, INK, "α\u0301") == greek_width);
    ui_font_draw_ellipsis(&b, id, 0, 0, greek_width, INK, "α");
    assert(memcmp(actual, expected, sizeof(actual)) != 0);
    reset();
    assert(ui_font_draw_wrapped(&a, id, 8, 0, em * 3, 0, INK, "音乐家日本語") == 2);
    ui_font_draw(&b, id, 8, 0, INK, "音乐家");
    ui_font_draw(&b, id, 8, ui_font_line_height(id), INK, "日本語");
    same();
    reset();
    int pitch = ui_font_line_height(id);
    const char *text = "音乐家日本語한국어再见";
    assert(ui_font_wrap_lines(id, em * 3, text) == 3);
    assert(ui_font_draw_wrapped(&a, id, 8, 0, em * 3, 0, INK, text) == 3);
    ui_font_draw(&b, id, 8, 0, INK, "音乐家");
    ui_font_draw(&b, id, 8, pitch, INK, "日本語");
    ui_font_draw_ellipsis(&b, id, 8, 2*pitch, em*3, INK, "한국어再见");
    same();
    reset();
    int w = ui_font_draw_right(&a, id, W, 0, em * 4, INK, "音乐家日本語한국어");
    assert(w <= em * 4);
    assert(ui_font_draw_ellipsis(&b, id, W - w, 0, em * 4, INK, "音乐家日本語한국어") == w);
    same();
    reset();
    assert(ui_font_draw_ellipsis(&a, id, 0, 0, 1, INK, "音乐") == 0);
    same();
}

static void clipping(ui_font_id_t id) {
    const char *text = "موسيقى 12:05 (Live) 日本語 한국어";
    enum { CW = 37, CH = 13 };
    uint16_t crop[CW * CH];
    ui_fb_t small = {crop, CW, CH};
    reset();
    int w = ui_font_draw(&a, id, 0, 0, INK, text);
    assert(w == ui_font_measure(id, text));
    for (int x = 0; x + CW <= W; x += 23) {
        memset(crop, 0, sizeof(crop));
        assert(ui_font_draw(&small, id, -x, -4, INK, text) == w);
        for (int y = 0; y < CH; ++y)
            assert(memcmp(crop + y * CW, actual + (y + 4) * W + x, CW * sizeof(uint16_t)) == 0);
    }
    const char *long_text = "abcdefghijklmnopqrstuvwxyzabcdefghijklmnopqrstuvwxyzبلا 123 日本語";
    reset();
    int prefix = ui_font_measure(id, "abcdefghijklmnopqrstuvwxyzabcdefghijklmnopqrstuvwxyz");
    w = ui_font_draw_right(&a, id, W, 0, 0, INK, long_text);
    assert(w > prefix && w == ui_font_measure(id, long_text));
    ui_font_draw(&b, id, W - w, 0, INK, long_text);
    same();
    const char *invalid[] = {"\xc2", "\xe0\x80", "\xf0\x90\x80", "\xc0\x80X", "\xed\xa0\x80"};
    for (unsigned i = 0; i < sizeof(invalid) / sizeof(invalid[0]); ++i) {
        int width = ui_font_draw_center(&a, id, W / 2, -3, W, INK, invalid[i]);
        assert(width > 0 && width == ui_font_measure(id, invalid[i]));
    }
}

static void preview(const char *path) {
    const char *samples[] = {
        "AVATAR · Now Playing", "المُوسِيقَى العربية", "سلام 12:34 (Live) أغاني",
        "Երաժշտություն", "Ελληνική μουσική", "Русская музыка · Ёж",
        "简体中文 · 音乐", "繁體中文 · 音樂", "日本語 · ひらがな カタカナ", "한국어 · 음악 재생"
    };
    enum { PW = 4 * W, PH = 32 * (sizeof(samples) / sizeof(samples[0]) + 3) };
    static uint16_t pixels[PW * PH];
    ui_fb_t fb = {pixels, PW, PH};
    for (int id = UI_FONT_12; id <= UI_FONT_20; ++id) {
        int x = id * W + 8, y = 3;
        for (unsigned i = 0; i < sizeof(samples) / sizeof(samples[0]); ++i, y += 32)
            ui_font_draw_ellipsis(&fb, id, x, y, W - 16, INK, samples[i]);
        ui_font_draw_wrapped(&fb, id, x, y, 176, 2, INK,
                           "الأغاني المفضلة 2026 من ألبوم الموسيقى الكلاسيكية العربية");
    }
    FILE *out = fopen(path, "wb");
    assert(out);
    fprintf(out, "P6\n%d %d\n255\n", PW, PH);
    for (int i = 0; i < PW * PH; ++i) {
        unsigned char gray = ((pixels[i] >> 5) & 63) * 255 / 63;
        fputc(gray, out); fputc(gray, out); fputc(gray, out);
    }
    assert(fclose(out) == 0);
}

static void paragraph(void) {
    const char *text = "Line one\r\nLine two\nLine three\nLine four";
    const char *next = text;
    reset();
    for (int i = 0; i < 4; ++i) {
        const char *measured = ui_font_flow_line(NULL, UI_FONT_14, 0, 0, W, INK, next);
        next = ui_font_flow_line(&a, UI_FONT_14, 0, 18 * i, W, INK, next);
        assert(next == measured);
        assert((next == NULL) == (i == 3));
    }
    ui_font_draw(&b, UI_FONT_14, 0, 0, INK, "Line one");
    ui_font_draw(&b, UI_FONT_14, 0, 18, INK, "Line two");
    ui_font_draw(&b, UI_FONT_14, 0, 36, INK, "Line three");
    ui_font_draw(&b, UI_FONT_14, 0, 54, INK, "Line four");
    same();
}

int main(int argc, char **argv) {
    const int em[] = {12, 14, 16, 20};
    for (int id = UI_FONT_12; id <= UI_FONT_20; ++id) {
        international(id, em[id]);
        arabic(id);
        clipping(id);
    }
    paragraph();
    if (argc == 2) preview(argv[1]);
    puts("ui_font: multilingual layout and clipping passed");
    return 0;
}
