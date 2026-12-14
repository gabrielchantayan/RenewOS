/* Host-only renderer checks. Pass a PPM path to save the multilingual proof. */
#include <assert.h>
#include <stdio.h>
#include <string.h>
#include "ui_font.h"

#ifdef RENEW_DEVICE_SHELL
#include "ui_font_cjk.h"

static int available, loaded;
static const struct ui_cjk_atlas *service;

int rv_module_load(renew_owner self, uint32_t module) {
    (void)self;
    assert(module == 1 && !loaded);
    loaded = available;
    return loaded ? RV_OK : RV_NOT_FOUND;
}

const void *rv_module_service(renew_owner self, uint32_t module) {
    (void)self;
    assert(module == 1 && loaded);
    return service;
}

void rv_module_unload(renew_owner self, uint32_t module) {
    (void)self;
    assert(module == 1 && loaded);
    loaded = 0;
}
#endif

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

static void visible_glyph(ui_font_id_t id, const char *letter) {
    reset();
    int w = ui_font_draw(&a, id, 4, 0, INK, letter);
    assert(w > 0 && memcmp(actual, expected, sizeof(actual)) != 0);
    ui_font_draw(&b, id, 4, 0, INK, "?");
    assert(memcmp(actual, expected, sizeof(actual)) != 0);
}

static void armenian(ui_font_id_t id) {
    /* Every letter and the punctuation in Armenian menus uses two UTF-8 bytes. */
    const char *alphabet = "ԱԲԳԴԵԶԷԸԹԺԻԼԽԾԿՀՁՂՃՄՅՆՇՈՉՊՋՌՍՎՏՐՑՒՓՔՕՖ"
                           "աբգդեզէըթժիլխծկհձղճմյնշոչպջռսվտրցւփքևօֆՙ՚՛՜՝՞՟։֊";
    for (const char *p = alphabet; *p; p += 2) {
        char letter[] = {p[0], p[1], 0};
        visible_glyph(id, letter);
    }
}

/* In 語 the left radical 言 has six distinct levels of ink: a dot, three
 * strokes, then the two bars of 口. Thresholding an outline at 16px merged
 * the top strokes. Count runs rather than pinning a particular bitmap. */
static void han_strokes(void) {
    for (int jp = 0; jp <= 1; ++jp) {
        reset();
        ui_font_set_japanese(jp);
        ui_font_draw(&a, UI_FONT_16, 0, 0, INK, "語");
        int most = 0;
        for (int x = 0; x < 7; ++x) {
            int runs = 0;
            for (int y = 0; y < ui_font_line_height(UI_FONT_16); ++y)
                if (actual[y * W + x] && (!y || !actual[(y - 1) * W + x])) ++runs;
            if (runs > most) most = runs;
        }
        assert(most == 6);
    }
    ui_font_set_japanese(0);
}

static void east_asian(ui_font_id_t id, int em) {
    const char *letters[] = {
        "樂", "乐", "㐀", "鿿", "龎", "ㄅ", "あ", "カ", "ｱ", "㍻", "㈱",
        "𠀋", "𠮟", "𠮷", "𰃷", "가", "한", "힣", "ㄱ", "ﾡ", "♪"
    };
    for (unsigned i = 0; i < sizeof(letters) / sizeof(letters[0]); ++i)
        visible_glyph(id, letters[i]);

    /* The left/right placement of the inner stroke in 骨 is locale-specific. */
    reset();
    ui_font_set_japanese(1);
    assert(ui_font_draw(&a, id, 0, 0, INK, "骨") == em);
    ui_font_set_japanese(0);
    assert(ui_font_draw(&b, id, 0, 0, INK, "骨") == em);
    assert(memcmp(actual, expected, sizeof(actual)) != 0);

    reset();
    assert(ui_font_draw(&a, id, 0, 0, INK, "吉") == em);
    assert(ui_font_draw(&b, id, 0, 0, INK, "𠮷") == em);
    assert(memcmp(actual, expected, sizeof(actual)) != 0);
    assert(ui_font_measure(id, "𠮷野家\U000e0100") == em * 3);
    assert(ui_font_measure(id, "ｶﾀｶﾅﾡﾢ") == em * 3);
    reset();
    assert(ui_font_draw(&a, id, 0, 0, INK, "ｶﾞﾂﾞﾊﾟｳﾞ") == em * 4);
    ui_font_draw(&b, id, 0, 0, INK, "ガヅパヴ");
    same();
    const char *next = ui_font_flow_line(NULL, id, 0, 0, em, INK, "ｱｶﾞｲ");
    assert(next && strcmp(next, "ｶﾞｲ") == 0);

    /* Final consonants must survive the shared upper/lower Hangul tiles. */
    reset();
    assert(ui_font_draw(&a, id, 0, 0, INK, "각") == em);
    ui_font_draw(&b, id, 0, 0, INK, "갂");
    assert(memcmp(actual, expected, sizeof(actual)) != 0);
    reset();
    assert(ui_font_draw(&a, id, 0, 0, INK, "가\u11a8\u1112\u1175\u11c2") == 2 * em);
    ui_font_draw(&b, id, 0, 0, INK, "각힣");
    same();
    reset();
    assert(ui_font_draw(&a, id, 0, 0, INK, "　ㅤﾠ") == em * 5 / 2);
    same();
}

static void international(ui_font_id_t id, int em) {
    visible_glyph(id, "ά");
    visible_glyph(id, "Ё");
    visible_glyph(id, "Ы");
    visible_glyph(id, "ب");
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

static void latin(ui_font_id_t id) {
    const char *pairs[][2] = {
        {"François", "Franc\u0327ois"}, {"Muñoz", "Mun\u0303oz"},
        {"Ångström", "A\u030angstro\u0308m"}, {"Beyoncé", "Beyonce\u0301"},
        {"Český Krumlov", "C\u030cesky\u0301 Krumlov"},
        {"ŐĄĽŮ", "O\u030bA\u0328L\u030cU\u030a"},
        {"é\u0308", "e\u0301\u0308"}
    };
    for (unsigned i = 0; i < sizeof(pairs) / sizeof(*pairs); ++i) {
        const char *nfc = pairs[i][0], *nfd = pairs[i][1];
        int w = ui_font_measure(id, nfc);
        assert(ui_font_measure(id, nfd) == w);
        for (int limit = w; limit > 0; limit -= 5) {
            reset();
            int painted = ui_font_draw_ellipsis(&a, id, 4, 4, limit, INK, nfc);
            assert(ui_font_draw_ellipsis(&b, id, 4, 4, limit, INK, nfd) == painted);
            same();
        }
    }
    const char *tail = ui_font_flow_line(NULL, id, 0, 0, ui_font_measure(id, "Ç"),
                                         INK, "C\u0327X");
    assert(tail && !strcmp(tail, "X"));
}

static void artist_names(ui_font_id_t id) {
    const char *names[] = {
        "Rolling Stones", "The Kinks Live", "Celia Cruz Trio", "AV", "j", "",
        "موسيقى 12:05 (Live) أغاني جديدة", "12345678901234567890 موسيقى",
        "音楽 · 再生中 · 𠮷野 · ｶﾅ", "Beyonce\u0301 & Franc\u0327ois",
        "abcdefghijklmnopqrstuvwxyzabcdefghijklmnopqrstuvwxyz بلال"
    };
    for (unsigned i = 0; i < sizeof(names) / sizeof(*names); ++i) {
        const char *artist = names[i];
        int full = ui_font_measure(id, artist);
        int limits[] = {96, full - 1, full, full + 1, 1};
        for (unsigned j = 0; j < sizeof(limits) / sizeof(*limits); ++j) {
            int limit = limits[j];
            if (limit <= 0) continue;
            int reserved = full < limit ? full : limit;
            reset();
            if (full > limit)
                ui_font_draw_ellipsis(&b, id, W - 9 - limit, 5, limit, INK, artist);
            else
                ui_font_draw(&b, id, W - 9 - full, 5, INK, artist);
            assert(ui_font_draw_name(NULL, id, W - 9, 5, limit, INK, artist) == reserved);
            assert(ui_font_draw_name(&a, id, W - 9, 5, limit, INK, artist) == reserved);
            same();
        }
    }
}

static void clipping(ui_font_id_t id) {
    const char *text = "موسيقى 12:05 (Live) 日本語 ｶﾅ 𠮷 한국어";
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
        "Հայերեն · Երաժշտություն", "Երգեր և կարգավորումներ",
        "Ελληνική μουσική", "Русская музыка · Ёж",
        "简体中文 · 正在播放音乐", "繁體中文 · 音樂播放清單",
        "한국어 · 음악 재생 목록", "가 각 갂 한 글 힣 · 한글",
        "日本語 · ひらがな カタカナ", "音楽 · 再生中 · 𠮷野 · ｶﾅ"
    };
    enum { PW = 4 * W, PH = 32 * (sizeof(samples) / sizeof(samples[0]) + 3) };
    static uint16_t pixels[PW * PH];
    ui_fb_t fb = {pixels, PW, PH};
    for (int id = UI_FONT_12; id <= UI_FONT_20; ++id) {
        int x = id * W + 8, y = 3;
        for (unsigned i = 0; i < sizeof(samples) / sizeof(samples[0]); ++i, y += 32) {
            ui_font_set_japanese(i >= sizeof(samples) / sizeof(samples[0]) - 2);
            ui_font_draw_ellipsis(&fb, id, x, y, W - 16, INK, samples[i]);
        }
        ui_font_set_japanese(0);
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

/* A one-pixel theme glyph whose advance varies by face. Leave Arabic,
 * Armenian, and most CJK to the built-in atlas. */
static void custom_font(void) {
    enum { N = 96, BITMAP = 4 + N * 12, BYTES = BITMAP + 96 };
    _Alignas(4) uint8_t body[4][BYTES] = {{0}}, bad[4][BYTES];
    for (int i = 0; i < 4; ++i) {
        body[i][0] = N;
        for (int j = 0; j < N; ++j) {
            uint8_t *p = &body[i][4 + j * 12];
            unsigned cp = j == N - 1 ? 0x66f2 : j + 0x20;
            p[0] = cp;
            p[1] = cp >> 8;
            p[4] = p[5] = j != 0;
            p[7] = 1;
            uint32_t word = ((4u + i) * 16 << 18) | (j ? j - 1 : 0);
            for (int k = 0; k < 4; ++k) p[8 + k] = word >> (k * 8);
            if (j) body[i][BITMAP + j - 1] = 0xf0;
        }
    }
    reset();
    const char *fallback = "Հայերեն日本語بِلا𠮷";
    ui_font_draw(&b, UI_FONT_14, 2, 2, INK, fallback);
    assert(ui_font_set_custom(body, sizeof body));
    ui_font_draw(&a, UI_FONT_14, 2, 2, INK, fallback);
    same();
    for (int i = 0; i < 4; ++i) {
        reset();
        assert(ui_font_draw(&a, i, 4, 1, INK, "AV曲") == (4 + i) * 3);
        for (int j = 0; j < 3; ++j) expected[2 * W + 4 + j * (4 + i)] = INK;
        same();
    }
    memcpy(bad, body, sizeof bad);
    /* A valid replacement for the first face and a damaged last face
     * must not publish a mixture of old and new borrowed pointers. */
    memcpy(bad[0], body[1], BYTES);
    assert(!ui_font_set_custom(bad, sizeof bad - 1));
    assert(!ui_font_set_custom(&bad[0][1], sizeof bad - 1));
    bad[3][BITMAP - 4] = 0xff; /* Final offset outside the bitmap. */
    assert(!ui_font_set_custom(bad, sizeof bad));
    memcpy(bad[3], body[3], BYTES);
    bad[3][BITMAP] = 0x0f; /* Only row padding has ink. */
    assert(!ui_font_set_custom(bad, sizeof bad));
    assert(ui_font_measure(UI_FONT_12, "曲") == 4);
    assert(ui_font_measure(UI_FONT_20, "曲") == 7);
    assert(ui_font_set_custom(NULL, 0));
    assert(ui_font_measure(UI_FONT_20, "曲") == 20);
}

#ifdef RENEW_DEVICE_SHELL
static void font_lifetime(void) {
    /* The slide-out draw after an unsuccessful reopen must not jump
     * through the unloaded atlas, even for ordinary French punctuation. */
    const char *label = "Artistes de l’album";
    struct renew_system_context context = {0};
    available = 1;
    service = renew_system_entry(&context)->service;
    assert(ui_font_open(NULL));
    reset();
    int width = ui_font_draw(&b, UI_FONT_16, 0, 0, INK, label);
    ui_font_close(NULL);
    available = 0;
    assert(!ui_font_open(NULL));
    assert(ui_font_draw(&a, UI_FONT_16, 0, 0, INK, label) == width);
    same();
    assert(ui_font_measure(UI_FONT_16, "曲") == ui_font_measure(UI_FONT_16, "?"));
    available = 1;
    static const struct ui_cjk_atlas empty;
    service = &empty;
    assert(!ui_font_open(NULL) && !loaded);
    service = renew_system_entry(&context)->service;
    assert(ui_font_open(NULL) && ui_font_measure(UI_FONT_16, "曲") == 16);
}
#endif

int main(int argc, char **argv) {
#ifdef RENEW_DEVICE_SHELL
    font_lifetime();
#endif
    const int em[] = {12, 14, 16, 20};
    for (int id = UI_FONT_12; id <= UI_FONT_20; ++id) {
        armenian(id);
        east_asian(id, em[id]);
        international(id, em[id]);
        arabic(id);
        latin(id);
        artist_names(id);
        clipping(id);
    }
    han_strokes();
    paragraph();
    custom_font();
    if (argc == 2) preview(argv[1]);
    puts("ui_font: multilingual layout and clipping passed");
    return 0;
}
