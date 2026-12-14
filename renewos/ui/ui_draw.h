#ifndef RENEWOS_UI_DRAW_H
#define RENEWOS_UI_DRAW_H

#include <stdint.h>

typedef struct {
    uint16_t *pixels;
    int       w;
    int       h;
} ui_fb_t;

/* Inline fast 5-bit alpha blend for RGB565 (a32 in 0..32). */
static inline uint16_t ui_blend565_32(uint16_t dst, uint16_t src, uint32_t a32) {
    if (a32 == 0u) return dst;
    if (a32 >= 32u) return src;
    uint32_t d = ((uint32_t)dst | ((uint32_t)dst << 16)) & 0x07E0F81Fu;
    uint32_t s = ((uint32_t)src | ((uint32_t)src << 16)) & 0x07E0F81Fu;
    uint32_t r = ((d * (32u - a32) + s * a32) >> 5) & 0x07E0F81Fu;
    return (uint16_t)(r | (r >> 16));
}

/* Inline 8-bit alpha blend for RGB565 (alpha in 0..255). */
static inline uint16_t ui_blend565(uint16_t dst, uint16_t src, uint8_t alpha) {
    if (alpha == 0u) return dst;
    if (alpha >= 252u) return src;
    uint32_t a32 = ((uint32_t)alpha + 4u) >> 3;
    if (a32 > 32u) a32 = 32u;
    return ui_blend565_32(dst, src, a32);
}

/* Clear framebuffer to solid color. */
void ui_fb_clear(ui_fb_t *fb, uint16_t color);

/* Clipped solid rectangle fill. */
void ui_fill_rect(ui_fb_t *fb, int x, int y, int w, int h, uint16_t color);

/* Clipped alpha-blended pixel. */
void ui_blend_pixel(ui_fb_t *fb, int x, int y, uint16_t color, uint8_t alpha);

/* Crisp anti-aliased rounded rectangle fill (r = 0, 2, 3, 9, 10, ...). */
void ui_fill_rrect(ui_fb_t *fb, int x, int y, int w, int h, int r, uint16_t color);

/* Crisp anti-aliased rounded RGB565 cover blitter (scales src_w x src_h to dst_w x dst_h). */
void ui_blit_rrect_rgb565(ui_fb_t *fb, int dst_x, int dst_y, int dst_w, int dst_h, int r,
                          const uint16_t *src, int src_w, int src_h);

/* Same source mapping, limited to framebuffer columns [left, right). */
void ui_blit_rrect_rgb565_clip(ui_fb_t *fb, int dst_x, int dst_y, int dst_w, int dst_h, int r,
                               const uint16_t *src, int src_w, int src_h, int left, int right);

/* Blur the cover under a palette-colored scrim. art_weight is in 32nds.
 * If covered, the caller must paint the Now Playing cover immediately after. */
void ui_draw_blurred_backdrop(ui_fb_t *fb, const uint16_t *src, int src_w, int src_h,
                              uint16_t background, unsigned art_weight, int covered);

/* Mirror a flat rounded cover already drawn in the framebuffer. */
void ui_blit_cover_reflection_flat(ui_fb_t *fb, int dst_x, int dst_y,
                                   int dst_w, int dst_h, int refl_h, int max_y);

/* Perspective trapezoid blitter for Cover Flow side covers (vertical foreshortening + depth shade). */
void ui_blit_cover_perspective(ui_fb_t *fb, int x0, int x1, int cy,
                               int h_left, int h_right, uint8_t shade,
                               const uint16_t *src, int src_w, int src_h);

/* Project the full card but sample only visible columns [clip_left, clip_right). */
void ui_blit_cover_perspective_refl(ui_fb_t *fb, int x0, int x1, int cy,
                                    int h_left, int h_right, uint8_t shade,
                                    int refl_h, int max_y, int clip_left, int clip_right,
                                    const uint16_t *src, int src_w, int src_h, uint16_t placeholder);

#endif /* RENEWOS_UI_DRAW_H */
