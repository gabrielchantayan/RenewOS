/* SPDX-License-Identifier: GPL-3.0-only */
/*
 * RenewOS 4-bit SF Rounded atlas and a shared 16x16 monochrome CJK atlas.
 * Use macOS system fonts explicitly: CoreText's automatic cascade can pick
 * locally installed fonts or silently render LastResort boxes.
 *
 * Build & run:
 *   /usr/bin/clang -O2 -Wall -Wextra -framework CoreText -framework CoreGraphics \
 *       -framework Foundation sim/gen_font_coretext.m -o build/gen_font_coretext
 *   ./build/gen_font_coretext
 */

#import <CoreGraphics/CoreGraphics.h>
#import <CoreText/CoreText.h>
#import <Foundation/Foundation.h>

#include <math.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define OUT_PATH "ui/ui_font_data.h"
#define CJK_PATH "ui/ui_cjk_data.h"
#define COUNT(a) (sizeof(a) / sizeof((a)[0]))

#define CANVAS_W 160  /* Includes the full phrase ligature U+FDFD at 20px. */
#define CANVAS_H 64
#define ORIGIN_X 16
#define ORIGIN_Y 20

typedef struct {
    uint16_t codepoint;
    uint16_t x_adv_16;
    uint8_t  w;
    uint8_t  h;
    int8_t   x_off;
    int8_t   y_off;
    uint32_t data_off;
} gen_glyph_t;

typedef struct {
    uint16_t pair_key;
    int8_t   kern_16;
} gen_kern_t;

typedef struct {
    int          px_size;
    int          ascent;
    int          descent;
    int          line_height;
    gen_glyph_t *glyphs;
    size_t       glyph_count;
    uint8_t     *bitmap;
    size_t       bitmap_len;
    size_t       bitmap_cap;
    gen_kern_t  *kerns;
    size_t       kern_count;
    size_t       kern_cap;
} gen_face_t;

/* Sorted, disjoint; ASCII must come first for direct firmware indexing. */
static const struct { uint16_t first, last; } ranges[] = {
    {0x0020, 0x007e}, {0x00a0, 0x00ac}, {0x00ae, 0x017f},
    {0x0300, 0x0301}, {0x0308, 0x0308}, {0x0313, 0x0314}, {0x0342, 0x0342},
    {0x0345, 0x0345},
    /* Greek, Cyrillic and Armenian */
    {0x0370, 0x0377}, {0x037a, 0x037f}, {0x0384, 0x038a}, {0x038c, 0x038c},
    {0x038e, 0x03a1}, {0x03a3, 0x045f}, {0x0490, 0x0491},
    {0x0531, 0x0556}, {0x0559, 0x058a}, {0x058d, 0x058f},
    {0x0600, 0x06ff},
    /* Polytonic Greek */
    {0x1f00, 0x1f15}, {0x1f18, 0x1f1d}, {0x1f20, 0x1f45}, {0x1f48, 0x1f4d},
    {0x1f50, 0x1f57}, {0x1f59, 0x1f59}, {0x1f5b, 0x1f5b}, {0x1f5d, 0x1f5d},
    {0x1f5f, 0x1f7d}, {0x1f80, 0x1fb4}, {0x1fb6, 0x1fc4}, {0x1fc6, 0x1fd3},
    {0x1fd6, 0x1fdb}, {0x1fdd, 0x1fef}, {0x1ff2, 0x1ff4}, {0x1ff6, 0x1ffe},
    {0x2010, 0x2015}, {0x2018, 0x201f}, {0x2022, 0x2022}, {0x2026, 0x2026},
    {0x2030, 0x2030}, {0x2039, 0x203a}, {0x20ac, 0x20ac}, {0x20bd, 0x20bd},
    /* Armenian ligatures, Arabic presentation forms A and B */
    {0xfb13, 0xfb17}, {0xfb50, 0xfbc1}, {0xfbd3, 0xfd3f}, {0xfd50, 0xfd8f},
    {0xfd92, 0xfdc7}, {0xfdf0, 0xfdfd}, {0xfe70, 0xfe74}, {0xfe76, 0xfefc}
};

static CTFontRef rounded_font(NSString *name, CGFloat px_size, double wght_axis) {
    NSString *path = [@"/System/Library/Fonts" stringByAppendingPathComponent:name];
    NSURL *url = [NSURL fileURLWithPath:path];
    CFArrayRef descs = CTFontManagerCreateFontDescriptorsFromURL((__bridge CFURLRef)url);
    if (descs && CFArrayGetCount(descs) > 0) {
        CTFontDescriptorRef d0 = (CTFontDescriptorRef)CFArrayGetValueAtIndex(descs, 0);
        uint32_t wght_tag = ((uint32_t)'w' << 24) | ((uint32_t)'g' << 16) |
                            ((uint32_t)'h' << 8) | (uint32_t)'t';
        NSDictionary *var_dict = @{ @(wght_tag) : @(wght_axis) };
        NSDictionary *attrs = @{
            (__bridge id)kCTFontVariationAttribute : var_dict
        };
        CTFontDescriptorRef vd =
            CTFontDescriptorCreateCopyWithAttributes(d0, (__bridge CFDictionaryRef)attrs);
        CFRelease(descs);
        if (vd) {
            CTFontRef font = CTFontCreateWithFontDescriptor(vd, px_size, NULL);
            CFRelease(vd);
            if (font) return font;
        }
    } else if (descs) {
        CFRelease(descs);
    }

    fprintf(stderr, "FATAL: failed to load %s\n", path.UTF8String);
    exit(1);
}

static CTFontRef named_font(CFStringRef name, CGFloat size) {
    CTFontRef f = CTFontCreateWithName(name, size, NULL);
    CFStringRef actual = CTFontCopyPostScriptName(f);
    if (!CFEqual(name, actual)) {
        fprintf(stderr, "FATAL: missing font %s\n", ((__bridge NSString *)name).UTF8String);
        exit(1);
    }
    CFRelease(actual);
    return f;
}

static CGContextRef gray_canvas(uint8_t *canvas, size_t width, size_t height) {
    CGColorSpaceRef gray = CGColorSpaceCreateDeviceGray();
    CGContextRef ctx = CGBitmapContextCreate(canvas, width, height, 8, width,
                                             gray, (CGBitmapInfo)kCGImageAlphaNone);
    CGColorSpaceRelease(gray);
    if (!ctx) {
        fprintf(stderr, "FATAL: CGBitmapContextCreate failed\n");
        exit(1);
    }
    CGContextSetShouldSmoothFonts(ctx, false);
    CGContextSetShouldSubpixelPositionFonts(ctx, true);
    CGContextSetGrayFillColor(ctx, 1.0, 1.0);
    return ctx;
}

static _Noreturn void missing_glyph(uint16_t cp) {
    fprintf(stderr, "FATAL: no ink for U+%04X\n", cp);
    exit(1);
}

static bool is_mark(uint16_t cp) {
    return (cp >= 0x0300 && cp <= 0x036f) || (cp >= 0x0610 && cp <= 0x061a) ||
           (cp >= 0x064b && cp <= 0x065f) || cp == 0x0670 ||
           (cp >= 0x06d6 && cp <= 0x06dc) || (cp >= 0x06df && cp <= 0x06e4) ||
           (cp >= 0x06e7 && cp <= 0x06e8) || (cp >= 0x06ea && cp <= 0x06ed);
}

/* Draw the requested cmap glyph, not a shaped single-character line: the
 * latter can undo joining forms and add dotted circles to vowel marks. */
static double draw_character(CGContextRef ctx, uint16_t cp, const CTFontRef *fonts,
                             size_t count) {
    if (cp == 0x061c) return 0; /* Arabic Letter Mark, a bidi control. */
    unichar ch = cp;
    /* SF encodes these isolated presentation forms only at their base. */
    if (cp == 0xfee9) ch = 0x0647;
    if (cp == 0xfbae) ch = 0x06d2;
    if (cp == 0xfbb0) ch = 0x06d3;
    /* Two historical Armenian letters absent from Apple's Armenian fonts:
     * turned ayb and yi with stroke, constructed from the matching outlines. */
    if (cp == 0x0560) ch = 0x0561;
    if (cp == 0x0588) ch = 0x0575;

    for (size_t i = 0; i < count; ++i) {
        CTFontRef f = fonts[i];
        CGGlyph g;
        if (!CTFontGetGlyphsForCharacters(f, &ch, &g, 1)) continue;
        double adv = CTFontGetAdvancesForGlyphs(f, kCTFontOrientationHorizontal, &g, NULL, 1);
        CGPoint p = CGPointMake(ORIGIN_X, ORIGIN_Y);
        if (cp == 0x0560 || cp == 0x0588) {
            CGRect box = CTFontGetBoundingRectsForGlyphs(f, kCTFontOrientationHorizontal, &g, NULL, 1);
            CGContextSaveGState(ctx);
            CGContextTranslateCTM(ctx, p.x, p.y);
            p = CGPointZero;
            if (cp == 0x0560) {
                CGContextTranslateCTM(ctx, adv, 2 * CGRectGetMidY(box));
                CGContextScaleCTM(ctx, -1, -1);
            } else {
                CGFloat stroke = CTFontGetSize(f) / 9;
                CGContextFillRect(ctx, CGRectMake(box.origin.x, CGRectGetMidY(box) - stroke / 2,
                                                  box.size.width, stroke));
            }
            CTFontDrawGlyphs(f, &g, &p, 1, ctx);
            CGContextRestoreGState(ctx);
        } else {
            CTFontDrawGlyphs(f, &g, &p, 1, ctx);
        }
        /* A fractional pen can otherwise leave a one-pixel seam between
         * individually rasterized joining strokes. */
        if (cp == 0x0640 || cp >= 0xfb50) adv = round(adv);
        return is_mark(cp) ? 0 : adv;
    }
    missing_glyph(cp);
}

static void bmp_push(gen_face_t *f, uint8_t byte) {
    if (f->bitmap_len == f->bitmap_cap) {
        f->bitmap_cap = f->bitmap_cap ? f->bitmap_cap * 2 : 4096;
        f->bitmap = realloc(f->bitmap, f->bitmap_cap);
        if (!f->bitmap) {
            fprintf(stderr, "OOM\n");
            exit(1);
        }
    }
    f->bitmap[f->bitmap_len++] = byte;
}

static void kern_push(gen_face_t *f, uint16_t pair_key, int8_t kern_16) {
    if (f->kern_count == f->kern_cap) {
        f->kern_cap = f->kern_cap ? f->kern_cap * 2 : 256;
        f->kerns = realloc(f->kerns, f->kern_cap * sizeof(gen_kern_t));
        if (!f->kerns) {
            fprintf(stderr, "OOM\n");
            exit(1);
        }
    }
    f->kerns[f->kern_count].pair_key = pair_key;
    f->kerns[f->kern_count].kern_16 = kern_16;
    f->kern_count++;
}

static CTLineRef make_line(CTFontRef font, const unichar *chars, NSUInteger len) {
    NSString *str = [[NSString alloc] initWithCharacters:chars length:len];
    NSDictionary *attrs = @{
        (__bridge id)kCTFontAttributeName : (__bridge id)font,
        (__bridge id)kCTForegroundColorFromContextAttributeName : @YES,
        (__bridge id)kCTLigatureAttributeName : @0
    };
    NSAttributedString *astr = [[NSAttributedString alloc] initWithString:str attributes:attrs];
    CTLineRef line = CTLineCreateWithAttributedString((__bridge CFAttributedStringRef)astr);
    [astr release];
    [str release];
    return line;
}

static void bake_face(gen_face_t *out, int px_size, double wght_axis,
                      const uint16_t *codepoints, size_t cp_count) {
    memset(out, 0, sizeof(*out));
    out->px_size = px_size;

    /* U+061D is supplied by the system Urdu cascade, not SF Arabic. */
    CTFontRef ui = CTFontCreateUIFontForLanguage(kCTFontUIFontSystem, px_size, NULL);
    CTFontRef urdu = CTFontCreateForString(ui, CFSTR("\u061d"), CFRangeMake(0, 1));
    CFRelease(ui);
    CFStringRef urdu_name = CTFontCopyPostScriptName(urdu);
    if (CFEqual(urdu_name, CFSTR("LastResort"))) missing_glyph(0x061d);
    CFRelease(urdu_name);

    CTFontRef fonts[] = {
        rounded_font(@"SFNSRounded.ttf", px_size, wght_axis),
        rounded_font(@"SFArabicRounded.ttf", px_size, wght_axis),
        rounded_font(@"SFArmenianRounded.ttf", px_size, wght_axis),
        /* Geeza's stacked ligatures extend well past SF's descender. */
        named_font(CFSTR("GeezaPro-Bold"), px_size * 0.88),
        named_font(CFSTR("HelveticaNeue-Medium"), px_size),
        named_font(CFSTR("ArialMT"), px_size),
        named_font(CFSTR("ArialUnicodeMS"), px_size),
        named_font(CFSTR("DINCondensed-Bold"), px_size),
        urdu
    };
    CTFontRef font = fonts[0];

    CFStringRef ps_name = CTFontCopyPostScriptName(font);
    char ps_buf[128] = {0};
    if (ps_name) {
        CFStringGetCString(ps_name, ps_buf, sizeof(ps_buf), kCFStringEncodingUTF8);
        CFRelease(ps_name);
    }

    double f_asc = CTFontGetAscent(font);
    double f_desc = CTFontGetDescent(font);
    out->ascent = (int)ceil(f_asc);
    out->descent = (int)ceil(f_desc);
    out->line_height = out->ascent + out->descent;

    out->glyphs = calloc(cp_count, sizeof(gen_glyph_t));
    out->glyph_count = cp_count;

    uint8_t canvas[CANVAS_W * CANVAS_H];
    CGContextRef ctx = gray_canvas(canvas, CANVAS_W, CANVAS_H);

    double ascii_adv[128];
    memset(ascii_adv, 0, sizeof(ascii_adv));

    int baseline_row = CANVAS_H - ORIGIN_Y;

    for (size_t i = 0; i < cp_count; ++i) {
        uint16_t cp = codepoints[i];
        memset(canvas, 0, sizeof(canvas));
        double adv;
        if (cp < 128) {
            CTLineRef line = make_line(font, &cp, 1);
            ascii_adv[cp] = adv = CTLineGetTypographicBounds(line, NULL, NULL, NULL);
            CGContextSetTextPosition(ctx, ORIGIN_X, ORIGIN_Y);
            CTLineDraw(line, ctx);
            CFRelease(line);
            /* CTLineDraw leaves its pen in the text matrix. Direct glyphs
             * supply absolute positions and must not inherit that offset. */
            CGContextSetTextMatrix(ctx, CGAffineTransformIdentity);
        } else {
            adv = draw_character(ctx, cp, fonts, COUNT(fonts));
        }

        int min_x = CANVAS_W, min_y = CANVAS_H, max_x = -1, max_y = -1;
        for (int y = 0; y < CANVAS_H; ++y) {
            const uint8_t *row = canvas + y * CANVAS_W;
            for (int x = 0; x < CANVAS_W; ++x) {
                uint8_t a4 = (uint8_t)((row[x] * 15u + 127u) / 255u);
                if (a4 > 0u) {
                    if (x < min_x) min_x = x;
                    if (x > max_x) max_x = x;
                    if (y < min_y) min_y = y;
                    if (y > max_y) max_y = y;
                }
            }
        }

        gen_glyph_t *g = &out->glyphs[i];
        g->codepoint = cp;
        g->x_adv_16 = (uint16_t)llround(adv * 16);

        if (max_x < min_x || max_y < min_y) {
            if (cp != ' ' && cp != 0x00a0 && cp != 0x061c) missing_glyph(cp);
        } else {
            int w = max_x - min_x + 1;
            int h = max_y - min_y + 1;
            int x_off = is_mark(cp) ? -(w / 2) : min_x - ORIGIN_X;
            int y_off = (min_y - baseline_row) + out->ascent;
            if ((cp >= 0x0600 && cp <= 0x06ff) || cp >= 0xfb50) {
                /* Keep one common joining baseline, reserving an extra row
                 * for Arabic descenders. Fit tall accent/ligature outliers. */
                y_off = MAX(0, MIN(y_off - 1, out->line_height - h));
            }
            if (min_x == 0 || max_x == CANVAS_W - 1 || min_y == 0 || max_y == CANVAS_H - 1) {
                fprintf(stderr, "FATAL: clipped U+%04X\n", cp);
                exit(1);
            }

            g->w = (uint8_t)w;
            g->h = (uint8_t)h;
            g->x_off = (int8_t)x_off;
            g->y_off = (int8_t)y_off;
            g->data_off = (uint32_t)out->bitmap_len;

            for (int row = 0; row < h; ++row) {
                const uint8_t *srow = canvas + (min_y + row) * CANVAS_W + min_x;
                for (int col = 0; col < w; col += 2) {
                    uint8_t hi = (uint8_t)((srow[col] * 15u + 127u) / 255u);
                    uint8_t lo = (col + 1 < w)
                                     ? (uint8_t)((srow[col + 1] * 15u + 127u) / 255u)
                                     : 0u;
                    bmp_push(out, (uint8_t)((hi << 4) | lo));
                }
            }
        }
    }

    /* Extract real CoreText kerning pairs for printable ASCII 0x21..0x7E */
    for (uint16_t a = 0x21u; a <= 0x7Eu; ++a) {
        for (uint16_t b = 0x21u; b <= 0x7Eu; ++b) {
            unichar pair[2] = { (unichar)a, (unichar)b };
            CTLineRef line = make_line(font, pair, 2);
            double w_ab = CTLineGetTypographicBounds(line, NULL, NULL, NULL);
            CFRelease(line);

            double kern = w_ab - (ascii_adv[a] + ascii_adv[b]);
            if (fabs(kern) >= 0.25) {
                long k16 = llround(kern * 16.0);
                if (k16 < -127) k16 = -127;
                if (k16 > 127) k16 = 127;
                if (k16 != 0) {
                    kern_push(out, (uint16_t)((a << 8) | b), (int8_t)k16);
                }
            }
        }
    }

    CGContextRelease(ctx);
    for (size_t i = 0; i < COUNT(fonts); ++i) CFRelease(fonts[i]);

    printf("  %2dpx [%s]: asc=%d (%.2f) desc=%d (%.2f) lh=%d glyphs=%zu bmp=%zuB kerns=%zu\n",
           px_size, ps_buf, out->ascent, f_asc, out->descent, f_desc,
           out->line_height, out->glyph_count, out->bitmap_len, out->kern_count);
}

static void emit_header(const gen_face_t *faces, size_t face_count) {
    FILE *fp = fopen(OUT_PATH, "w");
    if (!fp) {
        fprintf(stderr, "FATAL: cannot open %s for writing\n", OUT_PATH);
        exit(1);
    }

    fprintf(fp, "/* AUTO-GENERATED by renewos-v2/sim/gen_font_coretext.m — DO NOT EDIT. */\n");
    fprintf(fp, "#ifndef RENEWOS_V2_UI_FONT_DATA_H\n");
    fprintf(fp, "#define RENEWOS_V2_UI_FONT_DATA_H\n\n");
    fprintf(fp, "#include <stdint.h>\n\n");

    fprintf(fp, "typedef struct {\n");
    fprintf(fp, "    uint16_t codepoint;\n");
    fprintf(fp, "    uint16_t x_adv_16;\n");
    fprintf(fp, "    uint8_t  w;\n");
    fprintf(fp, "    uint8_t  h;\n");
    fprintf(fp, "    int8_t   x_off;\n");
    fprintf(fp, "    int8_t   y_off;\n");
    fprintf(fp, "    uint32_t data_off;\n");
    fprintf(fp, "} ui_glyph_t;\n\n");

    fprintf(fp, "typedef struct {\n");
    fprintf(fp, "    uint16_t pair_key;\n");
    fprintf(fp, "    int8_t   kern_16;\n");
    fprintf(fp, "    uint8_t  _pad;\n");
    fprintf(fp, "} ui_kern_pair_t;\n\n");

    fprintf(fp, "typedef struct {\n");
    fprintf(fp, "    uint8_t               px_size;\n");
    fprintf(fp, "    uint8_t               ascent;\n");
    fprintf(fp, "    uint8_t               descent;\n");
    fprintf(fp, "    uint8_t               line_height;\n");
    fprintf(fp, "    uint16_t              glyph_count;\n");
    fprintf(fp, "    uint16_t              kern_count;\n");
    fprintf(fp, "    const ui_glyph_t     *glyphs;\n");
    fprintf(fp, "    const uint8_t        *bitmap;\n");
    fprintf(fp, "    const ui_kern_pair_t *kerns;\n");
    fprintf(fp, "} ui_font_face_t;\n\n");

    for (size_t fi = 0; fi < face_count; ++fi) {
        const gen_face_t *f = &faces[fi];
        int sz = f->px_size;

        fprintf(fp, "static const uint8_t ui_font_%d_bitmap[%zu] = {\n", sz, f->bitmap_len);
        for (size_t i = 0; i < f->bitmap_len; i += 16) {
            fprintf(fp, "    ");
            for (size_t j = i; j < i + 16 && j < f->bitmap_len; ++j) {
                fprintf(fp, "0x%02X%s", f->bitmap[j], (j + 1 < f->bitmap_len) ? ", " : "");
            }
            fprintf(fp, "\n");
        }
        fprintf(fp, "};\n\n");

        fprintf(fp, "static const ui_glyph_t ui_font_%d_glyphs[%zu] = {\n", sz, f->glyph_count);
        for (size_t i = 0; i < f->glyph_count; ++i) {
            const gen_glyph_t *g = &f->glyphs[i];
            fprintf(fp, "    { 0x%04Xu, %3uu, %2uu, %2uu, %3d, %3d, %5uu }%s\n",
                    g->codepoint, g->x_adv_16, g->w, g->h, (int)g->x_off, (int)g->y_off,
                    g->data_off, (i + 1 < f->glyph_count) ? "," : "");
        }
        fprintf(fp, "};\n\n");

        if (f->kern_count > 0) {
            fprintf(fp, "static const ui_kern_pair_t ui_font_%d_kerns[%zu] = {\n", sz, f->kern_count);
            for (size_t i = 0; i < f->kern_count; i += 4) {
                fprintf(fp, "    ");
                for (size_t j = i; j < i + 4 && j < f->kern_count; ++j) {
                    const gen_kern_t *k = &f->kerns[j];
                    fprintf(fp, "{ 0x%04Xu, %4d, 0u }%s",
                            k->pair_key, (int)k->kern_16, (j + 1 < f->kern_count) ? ", " : "");
                }
                fprintf(fp, "\n");
            }
            fprintf(fp, "};\n\n");
        } else {
            fprintf(fp, "static const ui_kern_pair_t ui_font_%d_kerns[1] = { { 0u, 0, 0u } };\n\n", sz);
        }
    }

    fprintf(fp, "static const ui_font_face_t ui_font_faces[%zu] = {\n", face_count);
    for (size_t fi = 0; fi < face_count; ++fi) {
        const gen_face_t *f = &faces[fi];
        int sz = f->px_size;
        fprintf(fp, "    { %du, %du, %du, %du, %zuu, %zuu, ui_font_%d_glyphs, ui_font_%d_bitmap, ui_font_%d_kerns }%s\n",
                sz, f->ascent, f->descent, f->line_height, f->glyph_count, f->kern_count,
                sz, sz, sz, (fi + 1 < face_count) ? "," : "");
    }
    fprintf(fp, "};\n\n");
    fprintf(fp, "#endif /* RENEWOS_V2_UI_FONT_DATA_H */\n");
    if (ferror(fp) || fclose(fp)) {
        perror(OUT_PATH);
        exit(1);
    }
}

/* Preferred typeface is listed per range; subsequent choices cover the
 * punctuation, jamo and compatibility glyphs absent from that face. */
enum { HAN, KANA, HANGUL, HAN_GB, UNICODE };
static const struct { uint16_t first, last; int font; } cjk_ranges[] = {
    {0x4e00, 0x9fff, HAN}, {0xac00, 0xd7a3, HANGUL},
    {0x3041, 0x3096, KANA}, {0x3099, 0x30ff, KANA},
    {0x3000, 0x303f, KANA}, {0x3400, 0x4dbf, HAN},
    {0xff01, 0xff60, HAN}, {0xff61, 0xff9f, KANA}, {0xffe0, 0xffe6, HAN},
    {0x3105, 0x312f, HAN}, {0x31a0, 0x31bf, HAN}, {0x31f0, 0x31ff, KANA},
    {0x3131, 0x318e, HANGUL}, {0x1100, 0x1112, HANGUL},
    {0x1161, 0x1175, HANGUL}, {0x11a8, 0x11c2, HANGUL},
    {0xf900, 0xfa2d, HAN}, {0xfa30, 0xfa6d, HAN}
};

static void emit_cjk(void) {
    CTFontRef fonts[] = {
        [HAN] = named_font(CFSTR("PingFangSC-Regular"), 16),
        [KANA] = named_font(CFSTR("HiraginoSans-W4"), 16),
        [HANGUL] = named_font(CFSTR("AppleSDGothicNeo-Medium"), 16),
        [HAN_GB] = named_font(CFSTR("HiraginoSansGB-W3"), 16),
        [UNICODE] = named_font(CFSTR("ArialUnicodeMS"), 16)
    };
    uint8_t canvas[16 * 16];
    CGContextRef ctx = gray_canvas(canvas, 16, 16);
    FILE *fp = fopen(CJK_PATH, "w");
    if (!fp) {
        perror(CJK_PATH);
        exit(1);
    }
    fprintf(fp, "/* AUTO-GENERATED by renewos-v2/sim/gen_font_coretext.m — DO NOT EDIT. */\n"
                "#ifndef RENEWOS_V2_UI_CJK_DATA_H\n#define RENEWOS_V2_UI_CJK_DATA_H\n\n"
                "#include <stddef.h>\n#include <stdint.h>\n\n"
                "/* 16x16, row-major, MSB first. */\n"
                "static const uint8_t ui_cjk_data[][32] = {\n");
    for (size_t i = 0; i < COUNT(cjk_ranges); ++i) {
        fprintf(fp, "    /* U+%04X..U+%04X */\n", cjk_ranges[i].first, cjk_ranges[i].last);
        for (uint16_t cp = cjk_ranges[i].first; cp <= cjk_ranges[i].last; ++cp) {
            CTFontRef font = fonts[cjk_ranges[i].font];
            CGGlyph g;
            if (!CTFontGetGlyphsForCharacters(font, &cp, &g, 1)) {
                size_t j = 0;
                while (j < COUNT(fonts) && !CTFontGetGlyphsForCharacters(fonts[j], &cp, &g, 1)) ++j;
                if (j == COUNT(fonts)) missing_glyph(cp);
                font = fonts[j];
            }
            double adv = CTFontGetAdvancesForGlyphs(font, kCTFontOrientationHorizontal, &g, NULL, 1);
            CGPoint origin = CGPointMake((16 - adv) / 2, 2);
            memset(canvas, 0, sizeof(canvas));
            CTFontDrawGlyphs(font, &g, &origin, 1, ctx);

            /* A fixed-width C string initializer stores exactly 32 bytes,
             * without a terminator or per-glyph pointer/index. */
            fprintf(fp, "    \"");
            unsigned ink = 0;
            for (size_t j = 0; j < sizeof(canvas); j += 8) {
                unsigned byte = 0;
                for (size_t k = 0; k < 8; ++k)
                    byte = (byte << 1) | (canvas[j + k] >= 116);
                ink |= byte;
                fprintf(fp, "\\x%02X", byte);
            }
            if (!ink && cp != 0x3000 && cp != 0x3164) missing_glyph(cp);
            fprintf(fp, "\",\n");
        }
    }
    fprintf(fp, "};\n\nstatic const uint8_t *ui_cjk_bitmap(uint32_t cp) {\n");
    unsigned offset = 0;
    for (size_t i = 0; i < COUNT(cjk_ranges); ++i) {
        unsigned first = cjk_ranges[i].first, last = cjk_ranges[i].last;
        fprintf(fp, "    if (cp >= 0x%04Xu && cp <= 0x%04Xu) return ui_cjk_data[%uu + cp - 0x%04Xu];\n",
                first, last, offset, first);
        offset += last - first + 1;
    }
    fprintf(fp, "    return NULL;\n}\n\n#endif /* RENEWOS_V2_UI_CJK_DATA_H */\n");
    if (ferror(fp) || fclose(fp)) {
        perror(CJK_PATH);
        exit(1);
    }
    CGContextRelease(ctx);
    for (size_t i = 0; i < COUNT(fonts); ++i) CFRelease(fonts[i]);
    printf("Wrote %s: %u glyphs, %u B\n", CJK_PATH, offset, offset * 32);
}

int main(void) {
    @autoreleasepool {
        size_t cp_count = 0;
        for (size_t i = 0; i < COUNT(ranges); ++i)
            cp_count += ranges[i].last - ranges[i].first + 1;
        uint16_t codepoints[cp_count];
        size_t n = 0;
        for (size_t i = 0; i < COUNT(ranges); ++i)
            for (uint16_t cp = ranges[i].first; cp <= ranges[i].last; ++cp)
                codepoints[n++] = cp;

        struct {
            int    px_size;
            double wght_axis;
        } specs[4] = {
            { 12, 500.0 }, /* SF Pro Rounded Medium */
            { 14, 600.0 }, /* SF Pro Rounded Semibold */
            { 16, 600.0 }, /* SF Pro Rounded Semibold */
            { 20, 600.0 }  /* SF Pro Rounded Semibold */
        };

        gen_face_t faces[4];
        size_t total_bmp = 0, total_glyphs = 0, total_kerns = 0;

        printf("Generating Apple SF Pro Rounded atlas (%zu glyphs/face):\n", cp_count);
        for (size_t i = 0; i < 4; ++i) {
            bake_face(&faces[i], specs[i].px_size, specs[i].wght_axis,
                      codepoints, cp_count);
            total_bmp += faces[i].bitmap_len;
            total_glyphs += faces[i].glyph_count * 12u;
            total_kerns += faces[i].kern_count * 4u;
        }

        emit_header(faces, 4);

        size_t total_rom = total_bmp + total_glyphs + total_kerns + 4 * 20; /* ARM faces */
        printf("Wrote %s\n", OUT_PATH);
        printf("ROM summary: bitmaps=%zu B, glyphs=%zu B, kerns=%zu B, est_total=%zu B (%.1f KiB)\n",
               total_bmp, total_glyphs, total_kerns, total_rom, (double)total_rom / 1024.0);

        for (size_t i = 0; i < 4; ++i) {
            free(faces[i].glyphs);
            free(faces[i].bitmap);
            free(faces[i].kerns);
        }
        emit_cjk();
    }
    return 0;
}
