/* SPDX-License-Identifier: GPL-3.0-only */

/* The handlers main.c binds for the quick scroll overlay: the album and song
 * jump label readers, the classifier calls of the overlay update and of the
 * group step, the overlay model's glyph preload and the 123 bitmap call. */

#ifndef LIBRARY_SORTING_OVERLAY_H
#define LIBRARY_SORTING_OVERLAY_H
#include <stdint.h>

uint32_t read_jump_label(uint32_t browser, uint32_t index, uint32_t out,
                         const void *next);
uint32_t read_song_jump_label(uint32_t browser, uint32_t index, uint32_t out,
                              const void *next);
uint32_t classify_label(uint32_t label, const void *next);
uint32_t classify_step(uint32_t label, const void *next);
uint32_t add_glyphs(uint32_t model, uint32_t property, uint32_t set, const void *next);
uint32_t show_digits_image(uint32_t model, uint32_t visible, uint32_t argument,
                           uint32_t method, const void *next);

/* On unload: the overlay gets Apple's box back. */
void overlay_unload(void);

#endif
