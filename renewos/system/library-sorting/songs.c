/* SPDX-License-Identifier: GPL-3.0-only */

/* Track lists in a chosen order. MediaBrowser_BuildSongs walks the current
 * list in the order mode MediaBrowser_GetOrderMode gives and in the direction
 * of MediaBrowser_order_flag, which it reads itself right after; the playback
 * copy of a selection and Add to On-The-Go of a row ask both again and take
 * the selected row's index in that walk. Each handler answers from the same
 * Sorting row. A walk sets the flag of the browser, which Apple's lists
 * share, to the chosen direction only while the call that walks runs. Add
 * to On-The-Go of a whole list keeps Apple's mode and flag, as its mode
 * calls have no site, but first builds the current list's rows to count
 * them; those rows are built here beforehand, in the chosen direction.
 *
 * Apple builds a mode's order the first time a list walks it and keeps it
 * with the list: MediaOrderMode_Year and MediaOrderMode_DateAdded, which no
 * stock list walks, are freed again once no row asks for them. Apple's jump
 * letters cover MediaOrderMode_Title only; in another mode a row's label is
 * read from its song. */

#include "songs.h"
#include "shared.h"
#include "sort.h"
#include "osos-2.0.5.h"
#include "rv_api.h"
#include <stddef.h>
#include <stdint.h>

/* Per registry slot, the track list browser built here and the order it was
 * built in. */
static struct built {
    void *browser;
    const struct track_order *order;
} built[REGISTRY_SLOTS];

/* The modes a build here asked Apple for that no stock list walks. */
static uint8_t asked_year, asked_added;

static int alive(unsigned slot)
{
    return built[slot].browser &&
           ((void **)BrowserRegistry)[slot] == built[slot].browser;
}

/* Sets the browser's order flag for a call that walks its list to the
 * chosen order's direction, as the playback copy takes it; returns Apple's
 * flag to put back after the call. */
static uint8_t set_flag(void *browser)
{
    const struct track_order *order = track_order_of(browser);
    uint8_t *flag = &RV_FIELD(browser, MediaBrowser_order_flag, uint8_t);
    uint8_t apple = *flag;
    if (order && order->mode)
        *flag = order->reverse;
    return apple;
}

static uint32_t walk(uint32_t browser, uint32_t row, const void *next)
{
    uint8_t apple = set_flag(ptr(browser));
    uint32_t result = rv_hook_next(next, browser, row, 0, 0, 0, 0);
    RV_FIELD(ptr(browser), MediaBrowser_order_flag, uint8_t) = apple;
    return result;
}

uint32_t songs_build(uint32_t browser, const void *next)
{
    return walk(browser, 0, next);
}

uint32_t songs_add_to_on_the_go(uint32_t browser, uint32_t row, const void *next)
{
    if ((int32_t)row >= 0)
        return walk(browser, row, next);
    void *b = ptr(browser);
    if (!RV_FIELD(b, MediaBrowser_songs, void *)) {
        uint8_t apple = set_flag(b);
        /* Apple's add builds them with its own flag, right when it matches. */
        if (RV_FIELD(b, MediaBrowser_order_flag, uint8_t) != apple)
            MediaBrowser_BuildSongs(b);
        RV_FIELD(b, MediaBrowser_order_flag, uint8_t) = apple;
    }
    return rv_hook_next(next, browser, row, 0, 0, 0, 0);
}

uint32_t songs_build_mode(uint32_t browser, const void *next)
{
    uint32_t mode = rv_hook_next(next, browser, 0, 0, 0, 0, 0);
    void *b = ptr(browser);
    const struct track_order *order = track_order_of(b);
    unsigned slot = registry_slot(b);
    /* A list this file does not order may follow one it did on the browser;
     * a browser outside the registry has no order. */
    if (!order) {
        if (slot < REGISTRY_SLOTS && built[slot].browser == b)
            built[slot] = (struct built){0};
        return mode;
    }
    built[slot] = (struct built){b, order};
    if (order->mode == MediaOrderMode_Year)
        asked_year = 1;
    if (order->mode == MediaOrderMode_DateAdded)
        asked_added = 1;
    return order->mode ? order->mode : mode;
}

uint32_t songs_play_mode(uint32_t browser, const void *next)
{
    uint32_t mode = rv_hook_next(next, browser, 0, 0, 0, 0, 0);
    const struct track_order *order = track_order_of(ptr(browser));
    return order && order->mode ? order->mode : mode;
}

uint32_t songs_play_flag(uint32_t browser, const void *next)
{
    uint32_t flag = rv_hook_next(next, browser, 0, 0, 0, 0, 0);
    const struct track_order *order = track_order_of(ptr(browser));
    return order && order->mode ? order->reverse : flag;
}

/* The first character of a song's text, '#' without one. */
static uint16_t first_character(int (*view)(void *, void **, uint32_t *), void *record)
{
    const uint16_t *text = NULL;
    uint32_t units = 0;
    if (view(record, (void **)&text, &units) || !text)
        units = 0;
    while (units && *text <= ' ') {
        text++;
        units--;
    }
    return units ? *text : '#';
}

int songs_jump_label(void *browser, int index, uint16_t *counted)
{
    for (unsigned i = 0; i < REGISTRY_SLOTS; i++) {
        const struct built *e = &built[i];
        if (e->browser != browser || !e->order || !e->order->mode)
            continue;
        if (index < 0 ||
            (uint32_t)index >= RV_FIELD(browser, MediaBrowser_song_count, uint32_t))
            return 0;
        struct MediaEntry **songs =
            RV_FIELD(browser, MediaBrowser_songs, struct MediaEntry **);
        struct MediaEntry *entry = songs ? songs[index] : NULL;
        void *record = entry ? RV_FIELD(entry, MediaEntry_song_record, void *) : NULL;
        if (!record)
            return 0;
        void *track_data = RV_FIELD(record, MediaRecord_track_data, void *);
        switch (e->order->mode) {
        case MediaOrderMode_Year:
            sort_label(RV_FIELD(record, MediaRecord_year, uint16_t), 1, counted);
            break;
        case MediaOrderMode_DateAdded:
            sort_label(
                sort_added_year(RV_FIELD(record, MediaRecord_date_added, uint32_t)), 1,
                counted);
            break;
        default: {
            int (*view)(void *, void **, uint32_t *) =
                e->order->mode == MediaOrderMode_Album ? SongRecord_GetAlbumView
                : e->order->mode == MediaOrderMode_Title
                    ? SongRecord_GetTitleView
                    : SongRecord_GetDisplayArtistView;
            TrackData_AcquireStringCaches(track_data);
            sort_label(first_character(view, record), 0, counted);
            TrackData_ReleaseStringCaches(track_data);
        }
        }
        return 1;
    }
    return 0;
}

/* Frees Apple's order of `mode` from the current lists of the browsers in
 * the registry: a track list's browser may be gone, its list not. */
static void free_mode(uint32_t mode)
{
    for (unsigned i = 0; i < REGISTRY_SLOTS; i++) {
        void *browser = ((void **)BrowserRegistry)[i];
        struct MediaList *list = browser ? MediaBrowser_GetCurrentList(browser) : NULL;
        if (list)
            MediaList_InvalidateOrderCache(list, mode);
    }
}

void songs_reset(int unloading)
{
    for (unsigned i = 0; i < REGISTRY_SLOTS; i++)
        if (alive(i))
            MediaBrowser_ClearSongs(built[i].browser);
    if (asked_year && (unloading || !track_mode_chosen(MediaOrderMode_Year))) {
        free_mode(MediaOrderMode_Year);
        asked_year = 0;
    }
    if (asked_added && (unloading || !track_mode_chosen(MediaOrderMode_DateAdded))) {
        free_mode(MediaOrderMode_DateAdded);
        asked_added = 0;
    }
    for (unsigned i = 0; i < REGISTRY_SLOTS; i++)
        built[i] = (struct built){0};
}

void songs_forget(void *browser)
{
    for (unsigned i = 0; i < REGISTRY_SLOTS; i++)
        if (built[i].browser == browser)
            built[i] = (struct built){0};
}
