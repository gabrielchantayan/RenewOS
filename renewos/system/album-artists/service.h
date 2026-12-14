/* SPDX-License-Identifier: GPL-3.0-only */

/* What Album Artists offers other extensions through rv_extension_service. */

#ifndef ALBUM_ARTISTS_SERVICE_H
#define ALBUM_ARTISTS_SERVICE_H
#include <stdint.h>

#define ALBUM_ARTISTS_ID "album-artists"

struct album_artists_service {
    /* UTF-16 units of the record's Album Artist into `text`, when it differs
     * from the record's Artist; 0 otherwise, or while no library is imported. */
    uint32_t (*read)(const void *record, uint16_t *text, uint32_t max_units);
    /* The artist of the record's album row: its Album Artist, else its Artist;
     * 0 when the row is keyed by the album alone (compilations, the
     * placeholder album, or no library imported) or its songs name no artist. */
    uint32_t (*album_key)(const void *record);
    /* UTF-16 units of the text the record's Album Artist sorts by, its Sort As
     * else its name, at `*text`; with the TrackData's string caches held. */
    uint32_t (*artist_sort_text)(const void *record, const uint16_t **text);
};

#endif
