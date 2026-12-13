/* SPDX-License-Identifier: GPL-3.0-only */
#pragma once
#include <stdint.h>

/* Choice indices in library-sorting's persisted settings, in screen order. */
enum rv_sort_list {
    RV_SORT_FLOW, RV_SORT_ALBUMS, RV_SORT_BY_ARTIST, RV_SORT_SONGS, RV_SORT_COUNT
};
enum { RV_ALBUM_NAME, RV_ALBUM_ARTIST, RV_ALBUM_OLDEST, RV_ALBUM_NEWEST, RV_ALBUM_ADDED };
/* Flow exchanges Name and Artist. An artist's albums omit Artist. */
enum { RV_FLOW_ARTIST, RV_FLOW_NAME };
enum { RV_ARTIST_NAME, RV_ARTIST_OLDEST, RV_ARTIST_NEWEST, RV_ARTIST_ADDED };
enum { RV_SONG_NAME, RV_SONG_ARTIST, RV_SONG_ALBUM, RV_SONG_YEAR, RV_SONG_ADDED };

struct rv_sort_choices {
    uint8_t list[RV_SORT_COUNT];
};

struct rv_library_sorting {
    void (*read)(struct rv_sort_choices *choices);
    int (*set)(unsigned list, unsigned choice);
};
