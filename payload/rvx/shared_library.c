/* SPDX-License-Identifier: GPL-3.0-only */
#include "internal.h"
#include "../osos.h"
#include "shared_path.h"
#include "../../rvx-sdk/rv_api.h"
#include "../../rvx-sdk/osos-2.0.5.h"
#include "../../rvx-sdk/rv_sites.h"

enum {
    NATIVE_NOT_FOUND = -43,
    TRACK_DATA_TAIL = 0x2c,
};

/* Tracks the active TrackData holding appended Rockbox shared records.
 * On a mixed Apple + Rockbox library, apple_count > 0 and apple_tail points to
 * the last Apple SongRecord; Play Counts and OTG restore temporarily hide the
 * appended shared tail so Apple's positional accounting stays exact. */
static u32 shared_track_data;
static uint32_t apple_record_count;
static void *apple_tail_record;

static int is_shared(u32 track_data)
{
    return track_data && track_data == shared_track_data;
}

static int shared_browser(u32 browser)
{
    return shared_track_data && browser &&
           is_shared(RV_FIELD((void *)browser, MediaBrowser_track_data, u32));
}

struct hidden_tail {
    void *owner;
    uint32_t saved_count;
    void *saved_tail;
    void *saved_next;
};

static void hide_shared_tail(void *owner, struct hidden_tail *h)
{
    h->owner = owner;
    h->saved_count = RV_FIELD(owner, TrackData_record_count, uint32_t);
    h->saved_tail = RV_FIELD(owner, TRACK_DATA_TAIL, void *);
    h->saved_next = apple_tail_record ? RV_FIELD(apple_tail_record, MediaRecord_next, void *) : NULL;
    if (apple_tail_record)
        RV_FIELD(apple_tail_record, MediaRecord_next, void *) = NULL;
    RV_FIELD(owner, TrackData_record_count, uint32_t) = apple_record_count;
    RV_FIELD(owner, TRACK_DATA_TAIL, void *) = apple_tail_record;
}

static void restore_shared_tail(const struct hidden_tail *h)
{
    if (apple_tail_record)
        RV_FIELD(apple_tail_record, MediaRecord_next, void *) = h->saved_next;
    RV_FIELD(h->owner, TrackData_record_count, uint32_t) = h->saved_count;
    RV_FIELD(h->owner, TRACK_DATA_TAIL, void *) = h->saved_tail;
}

static u32 load_shared(u32 browser, const void *next)
{
    rvx_boot_log("10 LIB: LOAD_SHARED ENTER");
    if (browser && !shared_track_data) {
        void *owner = RV_FIELD((void *)browser, MediaBrowser_track_data, void *);
        if (owner) {
            apple_record_count = RV_FIELD(owner, TrackData_record_count, uint32_t);
            apple_tail_record = RV_FIELD(owner, TRACK_DATA_TAIL, void *);
            shared_track_data = (u32)owner;
            rvx_boot_log_u32("11 LIB: APPLE TRACKS", apple_record_count);
            if (!rvx_shared_catalog_import(owner)) {
                shared_track_data = 0;
                apple_record_count = 0;
                apple_tail_record = NULL;
            }
        }
    }
    rvx_boot_log("18 LIB: CALL BUILD_PLAYLISTS");
    rvx_boot_log_flush();
    uint32_t started = NATIVE_CALL(Clock_GetMicroseconds)();
    u32 r = rvx_next(next, browser, 0, 0, 0, 0, 0);
    rvx_boot_log_u32("LIB: PLAYLISTS US", NATIVE_CALL(Clock_GetMicroseconds)() - started);
    rvx_boot_log("19 LIB: BUILD_PLAYLISTS DONE");
    rvx_boot_log_flush();
    return r;
}

static u32 release_library(u32 track_data, const void *next)
{
    u32 result = rvx_next(next, track_data, 0, 0, 0, 0, 0);
    if (is_shared(track_data)) {
        shared_track_data = 0;
        apple_record_count = 0;
        apple_tail_record = NULL;
    }
    return result;
}

/* Play Counts stores positional accounting matching Apple's iTunesDB order.
 * On Rockbox-only units (apple_record_count == 0), skip Play Counts entirely;
 * on mixed units, temporarily hide the appended Rockbox tail so Apple's exact
 * record count and order are preserved on both read and write. */
static u32 play_counts(u32 browser, const void *next)
{
    if (!shared_browser(browser))
        return rvx_next(next, browser, 0, 0, 0, 0, 0);
    if (!apple_record_count)
        return (u32)NATIVE_NOT_FOUND;
    void *owner = RV_FIELD((void *)browser, MediaBrowser_track_data, void *);
    struct hidden_tail h;
    hide_shared_tail(owner, &h);
    u32 result = rvx_next(next, browser, 0, 0, 0, 0, 0);
    restore_shared_tail(&h);
    return result;
}

static u32 restore_otg(u32 track_data, u32 list, u32 unused, u32 stamp, const void *next,
                       u32 path)
{
    if (!is_shared(track_data))
        return rvx_next(next, track_data, list, unused, stamp, path, 0);
    if (!apple_record_count)
        return (u32)NATIVE_NOT_FOUND;
    struct hidden_tail h;
    hide_shared_tail((void *)track_data, &h);
    u32 result = rvx_next(next, track_data, list, unused, stamp, path, 0);
    restore_shared_tail(&h);
    return result;
}

static u32 write_otg(u32 browser, u32 arg, const void *next)
{
    if (!shared_browser(browser))
        return rvx_next(next, browser, arg, 0, 0, 0, 0);
    if (!apple_record_count)
        return (u32)NATIVE_NOT_FOUND;
    void *owner = RV_FIELD((void *)browser, MediaBrowser_track_data, void *);
    struct hidden_tail h;
    hide_shared_tail(owner, &h);
    u32 result = rvx_next(next, browser, arg, 0, 0, 0, 0);
    restore_shared_tail(&h);
    return result;
}

static u32 write_saved_otg_plist(u32 browser, u32 list, u32 title, u32 index, const void *next)
{
    if (!shared_browser(browser))
        return rvx_next(next, browser, list, title, index, 0, 0);
    if (!apple_record_count)
        return 0;
    void *owner = RV_FIELD((void *)browser, MediaBrowser_track_data, void *);
    struct hidden_tail h;
    hide_shared_tail(owner, &h);
    u32 result = rvx_next(next, browser, list, title, index, 0, 0);
    restore_shared_tail(&h);
    return result;
}

static u32 scan_otg(u32 playlists, u32 arg, const void *next)
{
    if (shared_track_data && !apple_record_count && playlists &&
        shared_browser(RV_FIELD((void *)playlists, 0x30, u32)))
        return 0;
    return rvx_next(next, playlists, arg, 0, 0, 0, 0);
}

void rvx_shared_library_bind(void)
{
    static const struct rvx_hook hooks[] = {
        {RV_SITE_TrackData_DestroyStorage_call, (u32)release_library, 0, RV_HOOK_MODE_FILTER, 0},
        {RV_SITE_PlayCounts_Read_entry, (u32)play_counts, 0, RV_HOOK_MODE_FILTER, 0},
        {RV_SITE_PlayCounts_Write_entry, (u32)play_counts, 0, RV_HOOK_MODE_FILTER, 0},
        {RV_SITE_OnTheGo_RestoreFromFile_entry, (u32)restore_otg, 0, RV_HOOK_MODE_FILTER, 0},
        {RV_SITE_OnTheGo_WritePlaylistInfo_entry, (u32)write_otg, 0, RV_HOOK_MODE_FILTER, 0},
        {RV_SITE_OnTheGo_WriteSavedPlaylistInfo_entry, (u32)write_otg, 0, RV_HOOK_MODE_FILTER, 0},
        {RV_SITE_OnTheGo_WriteSavedPlist_entry, (u32)write_saved_otg_plist, 0, RV_HOOK_MODE_FILTER, 0},
        {RV_SITE_OnTheGo_LoadSavedSidecars_entry, (u32)scan_otg, 0, RV_HOOK_MODE_FILTER, 0},
        {RV_SITE_OnTheGo_RemoveSavedSidecars_entry, (u32)scan_otg, 0, RV_HOOK_MODE_FILTER, 0},
        {RV_SITE_Library_LoadDatabases_BuildFilteredPlaylists_call, (u32)load_shared, 0, RV_HOOK_MODE_FILTER, 0},
    };
    for (unsigned i = 0; i < sizeof hooks / sizeof *hooks; i++)
        if (rvx_bind_core(&hooks[i]) != OK)
            return;
}
