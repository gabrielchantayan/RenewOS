#include "ui_draw.h"
#include "ui_figma_spec.h"

#define BLUR_W 80
#define BLUR_H 60
#define BLUR_STRIDE (BLUR_W * 3)

/* An odd x or stride puts the start of a scanline off word alignment.
 * Peel one halfword before paired stores: ARM926 cannot store unaligned words. */
static void fill_span(uint16_t *p, int count, uint16_t color) {
    typedef uint32_t pixel_pair_t __attribute__((__may_alias__));
    if (count <= 0) return;
    if ((uintptr_t)p & 2u) {
        *p++ = color;
        --count;
    }
    pixel_pair_t *pairs = (pixel_pair_t *)p;
    uint32_t pair = color | ((uint32_t)color << 16);
    while (count >= 8) {
        pairs[0] = pair;
        pairs[1] = pair;
        pairs[2] = pair;
        pairs[3] = pair;
        pairs += 4;
        count -= 8;
    }
    while (count >= 2) {
        *pairs++ = pair;
        count -= 2;
    }
    if (count) *(uint16_t *)pairs = color;
}

void ui_fb_clear(ui_fb_t *fb, uint16_t color) {
    fill_span(fb->pixels, fb->w * fb->h, color);
}

void ui_fill_rect(ui_fb_t *fb, int x, int y, int w, int h, uint16_t color) {
    if (w <= 0 || h <= 0) return;
    int x0 = x < 0 ? 0 : x;
    int y0 = y < 0 ? 0 : y;
    int x1 = (x + w) > fb->w ? fb->w : (x + w);
    int y1 = (y + h) > fb->h ? fb->h : (y + h);
    if (x0 >= x1 || y0 >= y1) return;

    if (x0 == 0 && x1 == fb->w) {
        fill_span(fb->pixels + y0 * fb->w, (y1 - y0) * fb->w, color);
    } else {
        for (int py = y0; py < y1; ++py)
            fill_span(fb->pixels + py * fb->w + x0, x1 - x0, color);
    }
}

void ui_blend_pixel(ui_fb_t *fb, int x, int y, uint16_t color, uint8_t alpha) {
    if (x < 0 || y < 0 || x >= fb->w || y >= fb->h || alpha == 0u) return;
    uint16_t *p = &fb->pixels[y * fb->w + x];
    *p = ui_blend565(*p, color, alpha);
}

/*
 * 4x4 supersampled coverage (returns 0..255) for a pixel at offset (dx, dy)
 * inside an r x r corner box, where (0, 0) is the outer corner pixel and
 * the circle center is at (r, r) in pixel coordinates.
 */
static uint8_t corner_coverage(int dx, int dy, int r) {
    /* Circle center in 8x subpixel coordinates is (8*r, 8*r), radius = 8*r. */
    int cr = r * 8;
    int r2 = cr * cr;
    /* Only the boundary pixels need supersampling. */
    int x = cr - dx * 8, y = cr - dy * 8;
    if ((x - 1) * (x - 1) + (y - 1) * (y - 1) <= r2) return 255u;
    if ((x - 7) * (x - 7) + (y - 7) * (y - 7) > r2) return 0u;
    int inside = 0;
    for (int sy = 1; sy <= 7; sy += 2) {
        int cy = y - sy;
        int cy2 = cy * cy;
        for (int sx = 1; sx <= 7; sx += 2) {
            int cx = x - sx;
            if (cx * cx + cy2 <= r2) {
                inside++;
            }
        }
    }
    /* Map 0..16 -> 0..255 */
    return (uint8_t)((inside * 255 + 8) / 16);
}

void ui_fill_rrect(ui_fb_t *fb, int x, int y, int w, int h, int r, uint16_t color) {
    if (w <= 0 || h <= 0) return;
    if (r <= 0) {
        ui_fill_rect(fb, x, y, w, h, color);
        return;
    }
    if (r * 2 > w) r = w / 2;
    if (r * 2 > h) r = h / 2;

    /* Center band (full width) */
    ui_fill_rect(fb, x, y + r, w, h - 2 * r, color);
    /* Top and bottom horizontal spans between corners */
    ui_fill_rect(fb, x + r, y, w - 2 * r, r, color);
    ui_fill_rect(fb, x + r, y + h - r, w - 2 * r, r, color);

    /* Four anti-aliased r x r corners */
    for (int dy = 0; dy < r; ++dy) {
        for (int dx = 0; dx < r; ++dx) {
            uint8_t cov = corner_coverage(dx, dy, r);
            if (cov == 0u) continue;
            ui_blend_pixel(fb, x + dx,         y + dy,         color, cov);
            ui_blend_pixel(fb, x + w - 1 - dx, y + dy,         color, cov);
            ui_blend_pixel(fb, x + dx,         y + h - 1 - dy, color, cov);
            ui_blend_pixel(fb, x + w - 1 - dx, y + h - 1 - dy, color, cov);
        }
    }
}

/* Spread RGB565 into G:R:B lanes separated by five guard bits. This
 * lets a single multiply interpolate all channels, rounded independently. */
static inline uint32_t spread565(uint32_t c) {
    return (c | (c << 16)) & 0x07E0F81Fu;
}

static inline uint16_t compact565(uint32_t c) {
    return (uint16_t)(c | (c >> 16));
}

static inline uint32_t lerp565(uint32_t a, uint32_t b, uint32_t weight) {
    return (((a << 5) + (b - a) * weight + 0x02008010u) >> 5) & 0x07E0F81Fu;
}

static inline uint32_t frac32(uint32_t pos) {
    return ((pos & 65535u) + 1024u) >> 11;
}

static inline uint32_t sample_pair(const uint16_t *p, int next, uint32_t weight) {
    return lerp565(spread565(p[0]), spread565(p[next]), weight);
}

static inline uint16_t sample_row_pair(const uint16_t *top, const uint16_t *bottom,
                                       int sw, uint32_t fx, uint32_t wy) {
    int x = (int)(fx >> 16);
    int next = x + 1 < sw;
    uint32_t wx = frac32(fx);
    return compact565(lerp565(sample_pair(top + x, next, wx),
                              sample_pair(bottom + x, next, wx), wy));
}

/* The front cover spans many rows of the same thumbnail, or adjacent
 * rows of full-size art. Filter each source span horizontally only once.
 * Short strips bound stack use and keep the two lines in cache. */
static void scale_band(ui_fb_t *fb, int x, int y, int left, int right, int top, int bottom,
                       const uint16_t *src, int sw, int sh, uint32_t step_x, uint32_t step_y) {
    enum { STRIP = 32 };
    uint32_t lines[2][STRIP];
    for (int first = left; first < right; first += STRIP) {
        int width = right - first < STRIP ? right - first : STRIP;
        int next = 0;
        uint32_t fy = top * step_y;
        for (int dy = top; dy < bottom; ++dy, fy += step_y) {
            int sy = (int)(fy >> 16);
            int last = sy + (sy + 1 < sh);
            if (next < sy) next = sy;
            for (; next <= last; ++next) {
                const uint16_t *row = src + next * sw;
                uint32_t *line = lines[next & 1];
                uint32_t fx = first * step_x;
                for (int i = 0; i < width; ++i, fx += step_x) {
                    int sx = (int)(fx >> 16);
                    line[i] = sample_pair(row + sx, sx + 1 < sw, frac32(fx));
                }
            }
            const uint32_t *a = lines[sy & 1], *b = lines[last & 1];
            uint32_t wy = frac32(fy);
            uint16_t *out = fb->pixels + (y + dy) * fb->w + (x + first);
            for (int i = 0; i < width; ++i)
                out[i] = compact565(lerp565(a[i], b[i], wy));
        }
    }
}

void ui_blit_rrect_rgb565(ui_fb_t *fb, int dst_x, int dst_y, int dst_w, int dst_h, int r,
                          const uint16_t *src, int src_w, int src_h) {
    ui_blit_rrect_rgb565_clip(fb, dst_x, dst_y, dst_w, dst_h, r, src, src_w, src_h, 0, fb->w);
}

void ui_blit_rrect_rgb565_clip(ui_fb_t *fb, int dst_x, int dst_y, int dst_w, int dst_h, int r,
                               const uint16_t *src, int src_w, int src_h, int left, int right) {
    if (!src || src_w <= 0 || src_h <= 0 || dst_w <= 0 || dst_h <= 0) return;
    if (left < 0) left = 0;
    if (right > fb->w) right = fb->w;
    left = left > dst_x ? left - dst_x : 0;
    right = right < dst_x + dst_w ? right - dst_x : dst_w;
    int top = dst_y < 0 ? -dst_y : 0;
    int bottom = dst_y + dst_h > fb->h ? fb->h - dst_y : dst_h;
    if (left >= right || top >= bottom) return;
    if (r < 0) r = 0;
    if (r * 2 > dst_w) r = dst_w / 2;
    if (r * 2 > dst_h) r = dst_h / 2;

    int same_size = src_w == dst_w && src_h == dst_h;
    uint32_t step_x = same_size ? 65536u : ((uint32_t)src_w << 16) / (uint32_t)dst_w;
    uint32_t step_y = same_size ? 65536u : ((uint32_t)src_h << 16) / (uint32_t)dst_h;

    for (int dy = top; dy < bottom; ++dy) {
        int cy = dy < dst_h / 2 ? dy : dst_h - 1 - dy;
        int inset = cy < r ? r : 0;
        if (!inset && !same_size) {
            int end = bottom < dst_h - r ? bottom : dst_h - r;
            scale_band(fb, dst_x, dst_y, left, right, dy, end, src, src_w, src_h, step_x, step_y);
            dy = end - 1;
            continue;
        }
        int first = left > inset ? left : inset;
        int last = right < dst_w - inset ? right : dst_w - inset;
        uint16_t *row = fb->pixels + (dst_y + dy) * fb->w;
        uint32_t fy = (uint32_t)dy * step_y;
        int sy = (int)(fy >> 16);
        const uint16_t *a = src + sy * src_w;
        const uint16_t *b = sy + 1 < src_h ? a + src_w : a;
        uint32_t wy = frac32(fy);

        if (first < last) {
            uint16_t *out = row + (dst_x + first);
            if (same_size) {
                __builtin_memcpy(out, a + first, (last - first) * sizeof(*out));
            } else {
                uint32_t fx = (uint32_t)first * step_x;
                for (int dx = first; dx < last; ++dx, fx += step_x)
                    *out++ = sample_row_pair(a, b, src_w, fx, wy);
            }
        }

        /* The straight span above is opaque. Blend just the corner boxes. */
        if (!inset) continue;
        for (int dx = left; dx < right; ++dx) {
            if (dx == first && first < last) dx = last;
            if (dx >= right) break;
            int cx = dx < r ? dx : dst_w - 1 - dx;
            uint8_t cov = corner_coverage(cx, cy, r);
            if (!cov) continue;
            uint16_t c = same_size ? a[dx] : sample_row_pair(a, b, src_w, dx * step_x, wy);
            row[dst_x + dx] = ui_blend565(row[dst_x + dx], c, cov);
        }
    }
}

static void box_blur_h(uint8_t *buf, int w, int h, int radius) {
    uint8_t line[BLUR_W * 3];
    int win = radius * 2 + 1;
    for (int y = 0; y < h; ++y) {
        uint8_t *row = buf + y * w * 3;
        int sr = 0, sg = 0, sb = 0;
        for (int i = -radius; i <= radius; ++i) {
            int xi = i < 0 ? 0 : (i >= w ? w - 1 : i);
            sr += row[xi * 3 + 0];
            sg += row[xi * 3 + 1];
            sb += row[xi * 3 + 2];
        }
        for (int x = 0; x < w; ++x) {
            line[x * 3 + 0] = (uint8_t)(sr / win);
            line[x * 3 + 1] = (uint8_t)(sg / win);
            line[x * 3 + 2] = (uint8_t)(sb / win);

            int xl = x - radius;
            int xr = x + radius + 1;
            if (xl < 0) xl = 0;
            if (xr >= w) xr = w - 1;
            sr += row[xr * 3 + 0] - row[xl * 3 + 0];
            sg += row[xr * 3 + 1] - row[xl * 3 + 1];
            sb += row[xr * 3 + 2] - row[xl * 3 + 2];
        }
        for (int i = 0; i < w * 3; ++i) {
            row[i] = line[i];
        }
    }
}

static void box_blur_v(uint8_t *buf, int w, int h, int radius) {
    uint8_t col[BLUR_H * 3];
    int win = radius * 2 + 1;
    for (int x = 0; x < w; ++x) {
        int sr = 0, sg = 0, sb = 0;
        for (int i = -radius; i <= radius; ++i) {
            int yi = i < 0 ? 0 : (i >= h ? h - 1 : i);
            uint8_t *p = buf + (yi * w + x) * 3;
            sr += p[0];
            sg += p[1];
            sb += p[2];
        }
        for (int y = 0; y < h; ++y) {
            col[y * 3 + 0] = (uint8_t)(sr / win);
            col[y * 3 + 1] = (uint8_t)(sg / win);
            col[y * 3 + 2] = (uint8_t)(sb / win);

            int yt = y - radius;
            int yb = y + radius + 1;
            if (yt < 0) yt = 0;
            if (yb >= h) yb = h - 1;
            uint8_t *pt = buf + (yt * w + x) * 3;
            uint8_t *pb = buf + (yb * w + x) * 3;
            sr += pb[0] - pt[0];
            sg += pb[1] - pt[1];
            sb += pb[2] - pt[2];
        }
        for (int y = 0; y < h; ++y) {
            uint8_t *p = buf + (y * w + x) * 3;
            p[0] = col[y * 3 + 0];
            p[1] = col[y * 3 + 1];
            p[2] = col[y * 3 + 2];
        }
    }
}

void ui_draw_blurred_backdrop(ui_fb_t *fb, const uint16_t *src, int src_w, int src_h,
                              uint16_t background, unsigned art_weight, int covered) {
    if (!src || src_w <= 0 || src_h <= 0 || fb->w < BLUR_STRIDE || fb->h < BLUR_H) {
        ui_fb_clear(fb, background);
        return;
    }

    /* Expand in place from the end of the canvas. Each destination row
     * spans at least two RGB888 source rows and y0 advances at most one.
     * Both samples are in `line` before the final row overwrites them. */
    uint8_t *blur = (uint8_t *)(fb->pixels + fb->w * fb->h) - BLUR_STRIDE * BLUR_H;

    /* Aspect-fill square/rectangular cover into 80x60 RGB888 */
    int crop_y0 = 0;
    int crop_h = src_h;
    int target_h = (src_w * BLUR_H) / BLUR_W;
    if (target_h > 0 && target_h < src_h) {
        crop_h = target_h;
        crop_y0 = (src_h - crop_h) / 2;
    }

    for (int y = 0; y < BLUR_H; ++y) {
        int sy = crop_y0 + (y * crop_h) / BLUR_H;
        if (sy >= src_h) sy = src_h - 1;
        for (int x = 0; x < BLUR_W; ++x) {
            int sx = (x * src_w) / BLUR_W;
            if (sx >= src_w) sx = src_w - 1;
            uint16_t c = src[sy * src_w + sx];
            uint8_t r = (uint8_t)(((c >> 11) & 0x1Fu) * 255u / 31u);
            uint8_t g = (uint8_t)(((c >> 5)  & 0x3Fu) * 255u / 63u);
            uint8_t b = (uint8_t)((c         & 0x1Fu) * 255u / 31u);
            uint8_t *dst = blur + (y * BLUR_W + x) * 3;
            dst[0] = r;
            dst[1] = g;
            dst[2] = b;
        }
    }

    /* 3-pass separable box blur radius 5 on 80x60 => smooth ~20px Gaussian blur on 320x240 */
    for (int pass = 0; pass < 3; ++pass) {
        box_blur_h(blur, BLUR_W, BLUR_H, 5);
        box_blur_v(blur, BLUR_W, BLUR_H, 5);
    }

    /* Tint at 80x60, before upsampling. Keep a full white scrim white. */
    unsigned w = 32u - art_weight;
    unsigned r = (background >> 11) * 255u / 31u * w;
    unsigned g = ((background >> 5) & 63u) * 255u / 63u * w;
    unsigned b = (background & 31u) * 255u / 31u * w;
    for (int i = 0; i < BLUR_W * BLUR_H * 3; i += 3) {
        uint8_t *rgb = blur + i;
        rgb[0] = (rgb[0] * art_weight + r) >> 5;
        rgb[1] = (rgb[1] * art_weight + g) >> 5;
        rgb[2] = (rgb[2] * art_weight + b) >> 5;
    }

    /* Keep all eight fractional bits between passes. Interpolate vertically
     * at source width, not once per destination pixel. ARM926 has no divide. */
    uint16_t xmap[UI_FB_W];
    uint16_t line[BLUR_W * 3];
    uint32_t xmax = fb->w > 1 ? (uint32_t)fb->w - 1 : 1;
    uint32_t ymax = fb->h > 1 ? (uint32_t)fb->h - 1 : 1;
    for (int x = 0; x < fb->w && x < UI_FB_W; ++x)
        xmap[x] = (uint32_t)x * ((BLUR_W - 1) * 256u) / xmax;
    for (int y = 0; y < fb->h; ++y) {
        uint32_t fy = (uint32_t)y * ((BLUR_H - 1) * 256u) / ymax;
        int y0 = (int)(fy >> 8);
        int y1 = y0 + (y0 < BLUR_H - 1);
        unsigned wy = fy & 255;
        const uint8_t *a = blur + y0 * BLUR_STRIDE;
        const uint8_t *b = blur + y1 * BLUR_STRIDE;
        for (int i = 0; i < BLUR_W * 3; ++i)
            line[i] = a[i] * (256 - wy) + b[i] * wy;

        uint16_t *row = fb->pixels + y * fb->w;
        /* Skip only the straight opaque span of the rounded blit. Its
         * antialiased corners still need the original backdrop samples. */
        int end = fb->w, resume = fb->w;
        int dy = y - UI_NP_ART_Y;
        if (covered && dy >= 0 && dy < UI_NP_ART_SIZE) {
            int inset = dy < UI_NP_ART_R || dy >= UI_NP_ART_SIZE - UI_NP_ART_R ? UI_NP_ART_R : 0;
            end = UI_NP_ART_X + inset;
            resume = UI_NP_ART_X + UI_NP_ART_SIZE - inset;
        }
        int x = 0;
        for (;;) {
            for (; x < end; ++x) {
                unsigned fx = x < UI_FB_W ? xmap[x] : (uint32_t)x * ((BLUR_W - 1) * 256u) / xmax;
                unsigned wx = fx & 255;
                unsigned x0 = fx >> 8;
                const uint16_t *left = line + x0 * 3;
                const uint16_t *right = x0 < BLUR_W - 1 ? left + 3 : left;
                unsigned red = (left[0] * (256 - wx) + right[0] * wx) >> 16;
                unsigned green = (left[1] * (256 - wx) + right[1] * wx) >> 16;
                unsigned blue = (left[2] * (256 - wx) + right[2] * wx) >> 16;
                row[x] = UI_RGB565(red, green, blue);
            }
            if (end == fb->w) break;
            x = resume;
            end = fb->w;
        }
    }
}

/* 34% reflection at the seam, fading into the background. Use the same 5-bit
 * opacity as ui_blend565, with a single division per distinct height. */
static uint32_t fade_step(int height) {
    return ((87u << 16) + (uint32_t)height - 1) / (uint32_t)height;
}

static inline uint32_t fade_alpha(uint32_t step, int remaining) {
    return (step * (uint32_t)remaining + (4u << 16)) >> 19;
}

void ui_blit_cover_reflection_flat(ui_fb_t *fb, int dst_x, int dst_y,
                                   int dst_w, int dst_h, int refl_h, int max_y) {
    int seam = dst_y + dst_h;
    int left = dst_x < 0 ? 0 : dst_x;
    int right = dst_x + dst_w > fb->w ? fb->w : dst_x + dst_w;
    if (max_y > 0 && seam + refl_h > max_y) refl_h = max_y - seam;
    if (refl_h > dst_h) refl_h = dst_h;
    if (left >= right || seam <= 0 || seam >= fb->h || refl_h <= 0) return;

    uint32_t step = fade_step(refl_h);
    for (int y = 0; y < refl_h && y < seam && seam + y < fb->h; ++y) {
        uint32_t alpha = fade_alpha(step, refl_h - y);
        if (!alpha) break;
        const uint16_t *src = fb->pixels + (seam - 1 - y) * fb->w;
        uint16_t *dst = fb->pixels + (seam + y) * fb->w;
        for (int x = left; x < right; ++x)
            dst[x] = ui_blend565_32(dst[x], src[x], alpha);
    }
}

static inline uint16_t shade565(uint32_t c, uint32_t shade) {
    /* Make enough room for an 8-bit weight between red and blue. */
    uint32_t rb = (((c & 0xF800u) << 2) | (c & 31u)) * shade;
    uint32_t g = ((c >> 16) * shade) >> 8;
    return (uint16_t)(((rb >> 10) & 0xF800u) | (g & 0x07E0u) | ((rb >> 8) & 31u));
}

/* A thumbnail usually supplies two or three consecutive output rows.
 * Filter each new source row horizontally just once, then interpolate
 * vertically in packed RGB565. Keep the full 8-bit depth gradient. */
static void draw_column(uint16_t *out, int pitch, int height,
                        const uint16_t *src, int sw, int sh,
                        uint32_t fx, uint32_t fy, uint32_t step_y, uint32_t shade) {
    int sx = (int)(fx >> 16);
    int next = sx + 1 < sw;
    uint32_t wx = frac32(fx);
    int prev = -2;
    uint32_t a = 0, b = 0;
    for (int i = 0; i < height; ++i, fy += step_y) {
        int sy = (int)(fy >> 16);
        if (sy != prev) {
            const uint16_t *p = src + sy * sw + sx;
            a = sy == prev + 1 ? b : sample_pair(p, next, wx);
            b = sy + 1 < sh ? sample_pair(p + sw, next, wx) : a;
            prev = sy;
        }
        out[i * pitch] = shade565(lerp565(a, b, frac32(fy)), shade);
    }
}

void ui_blit_cover_perspective_refl(ui_fb_t *fb, int x0, int x1, int cy,
                                    int h_left, int h_right, uint8_t shade,
                                    int refl_h, int max_y, int clip_left, int clip_right,
                                    const uint16_t *src, int src_w, int src_h, uint16_t placeholder) {
    if (clip_left < x0) clip_left = x0;
    if (clip_left < 0) clip_left = 0;
    if (clip_right > x1) clip_right = x1;
    if (clip_right > fb->w) clip_right = fb->w;
    if (clip_left >= clip_right) return;

    unsigned span = (unsigned)(x1 - x0);
    int textured = src && src_w > 0 && src_h > 0;
    unsigned delta = (unsigned)(h_left < h_right ? h_right - h_left : h_left - h_right);
    uint32_t step_h = ((delta << 16) + span - 1) / span;
    uint32_t step_g = ((70u << 16) + span - 1) / span;
    uint32_t step_x = textured ? ((uint32_t)src_w << 16) / span : 0;
    uint32_t step_y = 0, fade = 0;
    int last_h = 0, mirror_h = 0;

    for (int x = clip_left; x < clip_right; ++x) {
        unsigned dx = (unsigned)(x - x0);
        int dh = (int)((step_h * dx) >> 16);
        int h = h_left < h_right ? h_left + dh : h_left - dh;
        if (h <= 2) continue;
        int top = cy - h / 2;
        int seam = top + h;
        int first = top < 0 ? 0 : top;
        int end = seam > fb->h ? fb->h : seam;
        if (first >= end) continue;

        if (h != last_h) {
            if (textured) step_y = ((uint32_t)src_h << 16) / (unsigned)h;
            int m = refl_h < h ? refl_h : h;
            if (max_y > 0 && seam + m > max_y) m = max_y - seam;
            if (m != mirror_h && m > 0) fade = fade_step(m);
            mirror_h = m;
            last_h = h;
        }

        unsigned ramp = (step_g * dx) >> 16;
        unsigned depth = h_left < h_right ? 185 + ramp : h_left > h_right ? 255 - ramp : 255;
        /* Exact divide by 255 for an 8-bit product, even in Thumb-1. */
        unsigned product = shade * depth;
        unsigned brightness = ((product + 1 + (product >> 8)) >> 8) + 1;
        uint16_t *out = fb->pixels + first * fb->w + x;
        int last = (end - first - 1) * fb->w;
        uint16_t bg_top = out[0], bg_bottom = out[last];
        if (textured) {
            draw_column(out, fb->w, end - first, src, src_w, src_h,
                        step_x * dx, step_y * (unsigned)(first - top), step_y, brightness);
        } else {
            uint16_t c = shade565(spread565(placeholder), brightness);
            for (int i = 0; i < end - first; ++i) out[i * fb->w] = c;
        }

        /* Reuse the scaled, shaded column before antialiasing its ends. */
        int rows = mirror_h < seam ? mirror_h : seam;
        if (rows > fb->h - seam) rows = fb->h - seam;
        uint32_t opacity = fade * (unsigned)mirror_h + (4u << 16);
        for (int ry = 0; ry < rows; ++ry, opacity -= fade) {
            uint32_t alpha = opacity >> 19;
            if (!alpha) break;
            uint16_t *dst = fb->pixels + (seam + ry) * fb->w + x;
            uint16_t c = fb->pixels[(seam - 1 - ry) * fb->w + x];
            *dst = ui_blend565_32(*dst, c, alpha);
        }
        if (first == top) out[0] = ui_blend565(bg_top, out[0], 170u);
        if (end == seam) out[last] = ui_blend565(bg_bottom, out[last], 170u);
    }
}

void ui_blit_cover_perspective(ui_fb_t *fb, int x0, int x1, int cy,
                               int h_left, int h_right, uint8_t shade,
                               const uint16_t *src, int src_w, int src_h) {
    ui_blit_cover_perspective_refl(fb, x0, x1, cy, h_left, h_right, shade,
                                   0, 0, x0, x1, src, src_w, src_h, UI_COL_PLACEHOLDER);
}
