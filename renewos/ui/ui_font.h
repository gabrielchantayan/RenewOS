#ifndef RENEWOS_UI_FONT_H
#define RENEWOS_UI_FONT_H

#include <stdint.h>
#include "ui_draw.h"

#ifdef RENEW_DEVICE_SHELL
#include "rv_api.h"
#include "renew_system.h"
/* Acquire the atlas before drawing the canvas, release it on close. */
int ui_font_open(renew_owner self);
void ui_font_close(renew_owner self);
#endif

typedef enum {
    UI_FONT_12 = 0,
    UI_FONT_14 = 1,
    UI_FONT_16 = 2,
    UI_FONT_20 = 3
} ui_font_id_t;

/* Borrow a validated four-face theme atlas until replacement or reset
 * (NULL). Returns zero on rejection and leaves the current font intact. */
int ui_font_set_custom(const void *data, unsigned bytes);

/* Select Japanese forms of unified Han for the active UI language. */
void ui_font_set_japanese(int enabled);

/* Line height in pixels for a given font face. */
int ui_font_line_height(ui_font_id_t id);

/* Logical UTF-8 input throughout. Arabic joins and reads right-to-left;
 * Latin text and numbers within it retain their left-to-right order.
 * Measure the same advance, in pixels, as ui_font_draw. */
int ui_font_measure(ui_font_id_t id, const char *utf8);

/* Draw UTF-8 string at (x, y) where y is the top of the line box. Returns x advance. */
int ui_font_draw(ui_fb_t *fb, ui_font_id_t id, int x, int y, uint16_t color, const char *utf8);

/* Keep the logical prefix, placing the ellipsis at its reading end
 * (on the left for Arabic). Nothing is drawn if even the ellipsis won't fit. */
int ui_font_draw_ellipsis(ui_fb_t *fb, ui_font_id_t id, int x, int y, int max_w,
                          uint16_t color, const char *utf8);

/* Draw UTF-8 string right-aligned so its right edge is at rx (with optional max_w clip). */
int ui_font_draw_right(ui_fb_t *fb, ui_font_id_t id, int rx, int y, int max_w,
                       uint16_t color, const char *utf8);

/* Reserve min(advance, max_w) to the left of rx. Fitting names are right
 * aligned; overflow starts at rx - max_w and ellipsizes at the reading end.
 * Return the reserved width, measuring only if fb is NULL. */
int ui_font_draw_name(ui_fb_t *fb, ui_font_id_t id, int rx, int y, int max_w,
                      uint16_t color, const char *utf8);

/* Draw UTF-8 string centered horizontally around cx (truncated to max_w). */
int ui_font_draw_center(ui_fb_t *fb, ui_font_id_t id, int cx, int y, int max_w,
                        uint16_t color, const char *utf8);

/* One untruncated line of a scrollable paragraph. NULL framebuffer measures
 * without painting. Returns the next UTF-8 line, NULL at end. */
const char *ui_font_flow_line(ui_fb_t *fb, ui_font_id_t id, int x, int y, int max_w,
                              uint16_t color, const char *text);

/* Wrap at most three lines. Only the final line may have an ellipsis. */
int ui_font_wrap_lines(ui_font_id_t id, int max_w, const char *utf8);
int ui_font_draw_wrapped(ui_fb_t *fb, ui_font_id_t id, int x, int y, int max_w, int line_gap,
                         uint16_t color, const char *utf8);

#endif /* RENEWOS_UI_FONT_H */
