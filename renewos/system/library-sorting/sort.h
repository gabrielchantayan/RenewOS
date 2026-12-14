/* SPDX-License-Identifier: GPL-3.0-only */

/* The album rows of a browser, put into the chosen order right after Apple's
 * builder has filled them. */

#ifndef LIBRARY_SORTING_SORT_H
#define LIBRARY_SORTING_SORT_H
#include <stdint.h>

/* ORDER_STOCK keeps Apple's order: by name for the album lists, by artist for
 * Cover Flow. ORDER_ALBUM sorts by album name, then artist. */
enum order {
    ORDER_STOCK,
    ORDER_ARTIST,
    ORDER_YEAR,
    ORDER_YEAR_NEWEST,
    ORDER_ADDED,
    ORDER_ALBUM
};

/* Reorders the rows of `browser`, all of them built; ORDER_STOCK keeps
 * Apple's. Without memory the rows stay as they are. */
void sort_albums(void *browser, enum order order);

/* The browser's rows went or the module unloads: its order is forgotten. */
void sort_forget(void *browser);

/* The jump label of row `index` as a counted UTF-16 string, for a browser
 * this file sorted; 0 when Apple's label stands. */
int sort_jump_label(void *browser, int index, uint16_t *counted);

/* The year of a MediaRecord_date_added value, 0 for none. */
uint16_t sort_added_year(uint32_t added);

/* A jump label as a counted UTF-16 string: the character `key`, or with
 * `by_year` the year `key` in four digits, '#' for 0. */
void sort_label(uint16_t key, int by_year, uint16_t *counted);

#endif
