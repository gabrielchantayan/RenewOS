/* SPDX-License-Identifier: GPL-3.0-only */
#include <assert.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>
#include "osos-2.0.5.h"
#include "rv_api.h"

/* Hook words carry 32-bit pointers; on the host a word is a browser's index
 * in browsers[] plus one. */
#include "../shared.h"
static _Alignas(16) uint8_t browsers[2][MediaBrowser_song_count + 8];

static void *host_ptr(uint32_t word)
{
    assert(word >= 1 && word <= 2);
    return browsers[word - 1];
}

#define ptr(word) host_ptr(word)
static void *registry[REGISTRY_SLOTS];
#define BrowserRegistry registry
#include "../songs.c"

#define BROWSER 1u
#define OTHER 2u

/* The order main.c would answer for the browser's current list. */
static const struct track_order *current;

const struct track_order *track_order_of(void *browser)
{
    return registry_slot(browser) == REGISTRY_SLOTS ? NULL : current;
}

static uint32_t chosen_mode; /* the mode some row asks for */

int track_mode_chosen(uint32_t mode)
{
    return mode == chosen_mode;
}

/* Apple's side: the mode it answers, and the order flag each call saw. */
static uint32_t apple_mode = MediaOrderMode_Title;
static int flag_seen = -1, build_flag_seen = -1, built_songs;

uint32_t rv_hook_next(const void *next, uint32_t a, uint32_t b, uint32_t c, uint32_t d,
                      uint32_t e, uint32_t f)
{
    (void)next, (void)b, (void)c, (void)d, (void)e, (void)f;
    flag_seen = RV_FIELD(host_ptr(a), MediaBrowser_order_flag, uint8_t);
    return apple_mode;
}

int MediaBrowser_BuildSongs(void *browser)
{
    build_flag_seen = RV_FIELD(browser, MediaBrowser_order_flag, uint8_t);
    built_songs++;
    return 0;
}

rv_extension_handle self;

static unsigned cleared, invalidated_year, invalidated_added;

void MediaBrowser_ClearSongs(void *browser)
{
    (void)browser;
    cleared++;
}

struct MediaList *MediaBrowser_GetCurrentList(void *browser)
{
    return (struct MediaList *)browser;
}

void MediaList_InvalidateOrderCache(struct MediaList *list, uint32_t mode)
{
    (void)list;
    invalidated_year += mode == MediaOrderMode_Year;
    invalidated_added += mode == MediaOrderMode_DateAdded;
}

/* One song row of year 1995. */
static _Alignas(16) uint8_t record[MediaRecord_year + 8];
static _Alignas(16) uint8_t entry[MediaEntry_song_record + 8];
static struct MediaEntry *songs[1];

static int text_view(void *r, void **data, uint32_t *units)
{
    (void)r;
    *data = (void *)u"Alpha";
    *units = 5;
    return 0;
}

int SongRecord_GetAlbumView(void *r, void **data, uint32_t *units)
{
    return text_view(r, data, units);
}

int SongRecord_GetDisplayArtistView(void *r, void **data, uint32_t *units)
{
    return text_view(r, data, units);
}

int SongRecord_GetTitleView(void *r, void **data, uint32_t *units)
{
    return text_view(r, data, units);
}

void TrackData_AcquireStringCaches(void *t)
{
    (void)t;
}

void TrackData_ReleaseStringCaches(void *t)
{
    (void)t;
}

void sort_label(uint16_t key, int by_year, uint16_t *counted)
{
    counted[0] = (uint16_t)by_year;
    counted[1] = key;
}

uint16_t sort_added_year(uint32_t added)
{
    return (uint16_t)added;
}

int main(void)
{
    static const struct track_order by_year = {MediaOrderMode_Year, 0};
    static const struct track_order last_added = {MediaOrderMode_DateAdded, 1};
    void *b = host_ptr(BROWSER);
    RV_FIELD(b, MediaBrowser_registry_slot, uint8_t) = 0;
    RV_FIELD(host_ptr(OTHER), MediaBrowser_registry_slot, uint8_t) = 1;
    registry[0] = b;
    registry[1] = host_ptr(OTHER);
    RV_FIELD(record, MediaRecord_year, uint16_t) = 1995;
    RV_FIELD(entry, MediaEntry_song_record, void *) = record;
    songs[0] = (struct MediaEntry *)entry;
    RV_FIELD(b, MediaBrowser_songs, struct MediaEntry **) = songs;
    RV_FIELD(b, MediaBrowser_song_count, uint32_t) = 1;
    uint16_t counted[2];

    /* A browser outside the registry, and a list without a Sorting row, keep
     * Apple's mode and labels. */
    current = &by_year;
    RV_FIELD(b, MediaBrowser_registry_slot, uint8_t) = REGISTRY_SLOTS;
    assert(songs_build_mode(BROWSER, NULL) == MediaOrderMode_Title);
    RV_FIELD(b, MediaBrowser_registry_slot, uint8_t) = 0;
    current = NULL;
    assert(songs_build_mode(BROWSER, NULL) == MediaOrderMode_Title);
    assert(!songs_jump_label(b, 0, counted));

    /* Songs in Year: the row asks for the mode and labels itself by year. */
    current = &by_year;
    assert(songs_build_mode(BROWSER, NULL) == MediaOrderMode_Year);
    assert(songs_jump_label(b, 0, counted) && counted[0] == 1 && counted[1] == 1995);
    assert(!songs_jump_label(b, 1, counted) &&
           !songs_jump_label(host_ptr(OTHER), 0, counted));

    /* Another list built on the shared browser goes back to Apple's labels. */
    current = NULL;
    assert(songs_build_mode(BROWSER, NULL) == MediaOrderMode_Title);
    assert(!songs_jump_label(b, 0, counted));

    /* A forward order walks forward, as the playback copy does, and Apple's
     * flag comes back after the call. */
    current = &by_year;
    RV_FIELD(b, MediaBrowser_order_flag, uint8_t) = 1;
    songs_build(BROWSER, NULL);
    assert(flag_seen == 0 && RV_FIELD(b, MediaBrowser_order_flag, uint8_t) == 1);
    assert(songs_play_flag(BROWSER, NULL) == 0);
    RV_FIELD(b, MediaBrowser_order_flag, uint8_t) = 0;

    /* Last Added walks back only while the call runs, and the playback copy
     * takes the same mode and direction. */
    current = &last_added;
    songs_build(BROWSER, NULL);
    assert(flag_seen == 1 && RV_FIELD(b, MediaBrowser_order_flag, uint8_t) == 0);
    assert(songs_play_mode(BROWSER, NULL) == MediaOrderMode_DateAdded);
    assert(songs_play_flag(BROWSER, NULL) == 1);
    songs_add_to_on_the_go(BROWSER, 0, NULL);
    assert(flag_seen == 1 && RV_FIELD(b, MediaBrowser_order_flag, uint8_t) == 0);

    /* Adding a whole list builds its missing rows walking back first, then
     * hands the add to Apple with its own flag. */
    RV_FIELD(b, MediaBrowser_songs, struct MediaEntry **) = NULL;
    songs_add_to_on_the_go(BROWSER, UINT32_MAX, NULL);
    assert(built_songs == 1 && build_flag_seen == 1 && flag_seen == 0);
    RV_FIELD(b, MediaBrowser_songs, struct MediaEntry **) = songs;
    songs_add_to_on_the_go(BROWSER, UINT32_MAX, NULL);
    assert(built_songs == 1);
    current = &by_year;
    RV_FIELD(b, MediaBrowser_songs, struct MediaEntry **) = NULL;
    songs_add_to_on_the_go(BROWSER, UINT32_MAX, NULL);
    assert(built_songs == 1);
    RV_FIELD(b, MediaBrowser_songs, struct MediaEntry **) = songs;

    /* A reset clears the rows built here and frees a mode no row asks for. */
    current = &by_year;
    songs_build_mode(BROWSER, NULL);
    current = &last_added;
    songs_build_mode(BROWSER, NULL);
    chosen_mode = MediaOrderMode_Year;
    songs_reset(0);
    assert(cleared == 1 && !invalidated_year && invalidated_added == 2);
    assert(!songs_jump_label(b, 0, counted));
    songs_reset(1); /* Year was asked for and stays asked until unloading */
    assert(invalidated_year == 2);
    return 0;
}
