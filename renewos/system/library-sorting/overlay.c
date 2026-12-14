/* SPDX-License-Identifier: GPL-3.0-only */

/* The quick scroll overlay of a sorted album or track list: a year shows
 * as text on a wider box, and each year is a stop. Apple classifies a label
 * by its first character, draws letters as text and anything starting with
 * a digit as its 123 bitmap, and steps between runs of rows that classify
 * alike. */

#include "overlay.h"
#include "shared.h"
#include "sort.h"
#include "songs.h"
#include "osos-2.0.5.h"
#include "rv_api.h"
#include <stdint.h>

/* The overlay box is as wide as its background bitmap, Apple's 74 x 70
 * rounded box, and four digits need more: a year shows on a copy widened by
 * repeating its middle column, the background view taking it back for any
 * other label and when the overlay hides. The copy is made from the box as
 * a theme left it, again after each redraw, under the same id.
 * Without it a year shows as "'95". */
#define WIDE_BOX_WIDTH 124

static uint32_t wide_box;    /* the copy's resource id, 0 before one is stored */
static uint32_t wide_redraw; /* ui_redraw_count when the copy was last made or failed */
static int wide_tried;       /* the copy was made or failed for wide_redraw */
static int wide_ok;          /* the copy matches the box of that redraw */
static int box_widened;      /* the background view shows the copy */

static void *background(void)
{
    void *owner = RV_FIELD(UI_GetLayoutManager(), LayoutManager_template_owner, void *);
    void *box = owner ? UI_FindTemplateView(owner, RES_QuickScroll_Template) : NULL;
    return box ? View_FindViewById(box, RES_QuickScroll_Background) : NULL;
}

/* The background view on `bitmap`: it reloads, sizes to it, centres and
 * redraws. */
static void set_box(uint32_t bitmap)
{
    void *view = background();
    if (!view || RV_FIELD(view, View_property, uint32_t) == bitmap)
        return;
    RV_FIELD(view, View_property, uint32_t) = bitmap;
    typedef void (*refresh_fn)(void *view);
    RV_METHOD(view, View_refresh_method, refresh_fn)(view);
}

static void restore_box(void)
{
    if (box_widened) {
        set_box(RES_System_QuickScroll_Image);
        box_widened = 0;
    }
}

/* Apple's box, an Indexed8 BMap, widened: the left half, its middle column
 * repeated, the right half; stored under wide_box, a new id the first time.
 * The background view goes back to Apple's box first, as a theme may have
 * given the box another height. 1 when stored. */
static int make_wide_box(void)
{
    uint32_t bytes = 0;
    const uint8_t *stock = ResourceBank_GetResource(
        UI_GetResourceBank(), Resource_BMap, RES_System_QuickScroll_Image, &bytes);
    if (!stock || bytes < BMap_payload + 4 ||
        RV_FIELD(stock, BMap_format, uint16_t) != BMapFormat_Indexed8)
        return 0;
    int32_t left = RV_FIELD(stock, BMap_bounds + Rect_left, int32_t);
    uint32_t height = (uint32_t)(RV_FIELD(stock, BMap_bounds + Rect_bottom, int32_t) -
                                 RV_FIELD(stock, BMap_bounds + Rect_top, int32_t));
    uint32_t width =
        (uint32_t)(RV_FIELD(stock, BMap_bounds + Rect_right, int32_t) - left);
    uint32_t stride = RV_FIELD(stock, BMap_stride, uint16_t);
    uint32_t palette = 4 + 4 * RV_FIELD(stock, BMap_payload, uint32_t);
    uint32_t payload = RV_FIELD(stock, BMap_payload_bytes, uint32_t);
    if (!width || width >= WIDE_BOX_WIDTH || stride < width || palette > payload ||
        height * stride > payload - palette || BMap_payload + payload > bytes)
        return 0;
    uint32_t wide_payload = palette + height * WIDE_BOX_WIDTH;
    uint8_t *wide = rv_alloc(self, BMap_payload + wide_payload);
    if (!wide)
        return 0;
    for (uint32_t i = 0; i < BMap_payload + palette; i++)
        wide[i] = stock[i];
    RV_FIELD(wide, BMap_stride, uint16_t) = WIDE_BOX_WIDTH;
    RV_FIELD(wide, BMap_bounds + Rect_right, int32_t) = left + WIDE_BOX_WIDTH;
    RV_FIELD(wide, BMap_payload_bytes, uint32_t) = wide_payload;
    uint32_t half = width / 2, extra = WIDE_BOX_WIDTH - width;
    for (uint32_t y = 0; y < height; y++) {
        const uint8_t *from = stock + BMap_payload + palette + y * stride;
        uint8_t *to = wide + BMap_payload + palette + y * WIDE_BOX_WIDTH;
        for (uint32_t x = 0; x < WIDE_BOX_WIDTH; x++)
            to[x] = from[x < half ? x : x < half + extra ? half : x - extra];
    }
    restore_box();
    int stored = wide_box ? rv_resource_bmap_update(self, wide_box, wide)
                          : (wide_box = rv_resource_bmap(self, wide)) != 0;
    rv_free(self, wide);
    return stored;
}

static void show_year(void *model, const char *year)
{
    uint32_t redraw = rv_ui_redraw_count();
    if (!wide_tried || wide_redraw != redraw) {
        wide_ok = make_wide_box();
        wide_tried = 1;
        wide_redraw = redraw;
    }
    int wide = wide_ok;
    const char text[] = {wide ? year[0] : '\'', wide ? year[1] : year[2],
                         wide ? year[2] : year[3], wide ? year[3] : 0, 0};
    _Alignas(uint32_t) uint8_t storage[NativeString_bytes];
    struct NativeString *string = (struct NativeString *)storage;
    NativeString_InitUtf8(string, text);
    QuickScrollModel_SetText(model, 1, string);
    NativeString_Destroy(string);
    if (wide) {
        set_box(wide_box);
        box_widened = 1;
    } else {
        restore_box();
    }
}

/* The year label of the jump label read last, album or song, as UTF-8,
 * empty for any other label; the overlay's label that matched it, until the
 * overlay shows it. */
static char year_label[5];
static void *year_text;

/* A label this module serves in place of Apple's: a year label is kept for
 * the classifier to recognise. */
static uint32_t serve(int served, uint32_t browser, uint32_t index, uint32_t out,
                      const void *next)
{
    uint16_t *counted = ptr(out);
    year_label[0] = 0;
    if (!served)
        return rv_hook_next(next, browser, index, out, 0, 0, 0);
    if (counted[0] == 4) {
        for (unsigned i = 0; i < 4; i++)
            year_label[i] = (char)counted[1 + i];
        year_label[4] = 0;
    }
    return 0;
}

uint32_t read_jump_label(uint32_t browser, uint32_t index, uint32_t out,
                         const void *next)
{
    return serve(sort_jump_label(ptr(browser), (int)index, ptr(out)), browser, index,
                 out, next);
}

uint32_t read_song_jump_label(uint32_t browser, uint32_t index, uint32_t out,
                              const void *next)
{
    return serve(songs_jump_label(ptr(browser), (int)index, ptr(out)), browser, index,
                 out, next);
}

/* The year of an upper-cased quick scroll label when it is the year label
 * read last, else 0. */
static uint32_t served_year(uint32_t label)
{
    if (!year_label[0])
        return 0;
    const char *text = NativeString_GetUtf8(ptr(label));
    uint32_t year = 0;
    for (unsigned i = 0; i < 4; i++) {
        if (!text || text[i] != year_label[i])
            return 0;
        year = year * 10 + (uint32_t)(text[i] - '0');
    }
    return text[4] ? 0 : year;
}

/* Apple's overlay shows one letter, or the 123 bitmap for a label that
 * starts with a digit. A year label this module served shows as text (see
 * show_year); any other label gets Apple's box back. */
uint32_t classify_label(uint32_t label, const void *next)
{
    uint32_t result = rv_hook_next(next, label, 0, 0, 0, 0, 0);
    year_text = served_year(label) ? ptr(label) : NULL;
    if (!year_text)
        restore_box();
    return result;
}

/* Quick scroll steps between runs of rows whose labels classify alike;
 * every year classifies as '#'. A year label this module served classifies
 * as a character of its own in Unicode's private use area, so each year is
 * a stop. */
#define PRIVATE_USE_FIRST 0xe000
#define PRIVATE_USE_COUNT 0x1900

uint32_t classify_step(uint32_t label, const void *next)
{
    uint32_t year = served_year(label);
    if (year)
        return PRIVATE_USE_FIRST + year % PRIVATE_USE_COUNT;
    return rv_hook_next(next, label, 0, 0, 0, 0, 0);
}

/* The overlay's font draws only the characters its model preloads, A to Z:
 * the year labels need the digits and the apostrophe, added to the set as
 * Apple's preload adds its letters. */
uint32_t add_glyphs(uint32_t model, uint32_t property, uint32_t set, const void *next)
{
    uint32_t result = rv_hook_next(next, model, property, set, 0, 0, 0);
    uint32_t *bits = RV_FIELD(ptr(set), BitSet_bits, uint32_t *);
    uint32_t capacity = RV_FIELD(ptr(set), BitSet_capacity, uint32_t);
    for (const char *glyph = "'0123456789"; *glyph; glyph++) {
        uint32_t c = (uint8_t)*glyph;
        if (c < capacity && !BitSet_Contains(ptr(set), c >> 5, c & 31)) {
            RV_FIELD(ptr(set), BitSet_count, uint32_t)++;
            bits[c >> 5] |= 1u << (c & 31);
        }
    }
    return result;
}

uint32_t show_digits_image(uint32_t model, uint32_t visible, uint32_t argument,
                           uint32_t method, const void *next)
{
    (void)next;
    void *text = year_text;
    year_text = NULL;
    if (text && visible) {
        show_year(ptr(model), NativeString_GetUtf8(text));
        return 0;
    }
    ((void (*)(uint32_t, uint32_t, uint32_t))ptr(method))(model, visible, argument);
    /* Apple's hide path calls through here: the box goes back as it hides. */
    if (!visible)
        restore_box();
    return 0;
}

void overlay_unload(void)
{
    restore_box();
}
