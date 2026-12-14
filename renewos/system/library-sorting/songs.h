/* SPDX-License-Identifier: GPL-3.0-only */

/* The track lists of the Music and Videos menus, in the order of their
 * Sorting row: one of Apple's order modes, walked forwards or back. The
 * rows MediaBrowser_BuildSongs walks and the playback copy of a selection
 * take the same mode and direction, so play follows the list. */

#ifndef LIBRARY_SORTING_SONGS_H
#define LIBRARY_SORTING_SONGS_H
#include <stdint.h>

/* A track list's order: a MediaOrderMode_*, 0 for Apple's, walked from the
 * end when `reverse`. */
struct track_order {
    uint8_t mode, reverse;
};

/* main.c: the order chosen for `browser` when it is a track list with a
 * Sorting row, else NULL. */
const struct track_order *track_order_of(void *browser);
/* main.c: 1 when a track list's row has `mode` chosen. */
int track_mode_chosen(uint32_t mode);

/* Handlers of the calls of MediaBrowser_BuildSongs and
 * MediaBrowser_AddToOnTheGo, of their order mode calls and of the playback
 * copies' order mode and order flag calls. */
uint32_t songs_build(uint32_t browser, const void *next);
uint32_t songs_add_to_on_the_go(uint32_t browser, uint32_t row, const void *next);
uint32_t songs_build_mode(uint32_t browser, const void *next);
uint32_t songs_play_mode(uint32_t browser, const void *next);
uint32_t songs_play_flag(uint32_t browser, const void *next);

/* The jump label of song row `index` as a counted UTF-16 string, for a
 * browser built here in another order; 0 when Apple's label stands. */
int songs_jump_label(void *browser, int index, uint16_t *counted);

/* An order changed, or with `unloading` the module unloads: the rows built
 * in another order go, to be built again on the next open, and the orders
 * built for a mode no row asks for any longer are freed. */
void songs_reset(int unloading);

/* A model Apple destroys takes its browser with it. */
void songs_forget(void *browser);

#endif
