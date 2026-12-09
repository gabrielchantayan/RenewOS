/* SPDX-License-Identifier: GPL-3.0-only */
#include "screen.h"
#include "text.h"
#include "../osos.h"
#include "../store.h"
#include "../../rvx-sdk/rv_api.h"
#include "../../rvx-sdk/osos-2.0.5.h"
#include "../../rvx-sdk/rv_sites.h"
#include "../../rvx-sdk/rv_libc.h"

enum { NATIVE_NOT_FOUND = -43 };

/* The owner is set before inserting any shared rows. Apple's positional
 * Play Counts and saved playlists are not valid for this generation. */
static u32 shared_track_data;
static uint8_t active;

static int is_shared(u32 track_data)
{
    return track_data && track_data == shared_track_data;
}

static int shared_browser(u32 browser)
{
    return shared_track_data && browser &&
           is_shared(RV_FIELD((void *)browser, MediaBrowser_track_data, u32));
}

static int missing(const char *name)
{
    struct osos_path location;
    osos_path_init(&location, name);
    void *file;
    int status = osos_file_open(&location, 1, &file);
    if (!status)
        osos_file_close(file);
    return status == NATIVE_NOT_FOUND;
}

static u32 load_shared(u32 browser, const void *next)
{
    uint8_t enabled = 0;
    if (browser && !shared_track_data &&
        cfw_store_get(CFW_STORE_SHARED_MUSIC, &enabled, sizeof enabled) && enabled) {
        void *owner = RV_FIELD((void *)browser, MediaBrowser_track_data, void *);
        if (owner && !RV_FIELD(owner, TrackData_record_count, uint32_t) &&
            missing("iPod_Control\\iTunes\\iTunesDB") &&
            missing("iPod_Control\\iTunes\\iTunesCDB")) {
            shared_track_data = (u32)owner;
            if (!rvx_shared_catalog_import(owner))
                shared_track_data = 0;
        }
    }
    return rvx_next(next, browser, 0, 0, 0, 0, 0);
}

static u32 release_library(u32 track_data, const void *next)
{
    u32 result = rvx_next(next, track_data, 0, 0, 0, 0, 0);
    if (is_shared(track_data))
        shared_track_data = 0;
    return result;
}

/* Play Counts stores both positional accounting and per-track resume offsets.
 * Its legacy order cannot be applied to (or overwritten by) shared records. */
static u32 play_counts(u32 browser, const void *next)
{
    return shared_browser(browser) ? (u32)NATIVE_NOT_FOUND
                                   : rvx_next(next, browser, 0, 0, 0, 0, 0);
}

static u32 restore_otg(u32 track_data, u32 list, u32 unused, u32 stamp, const void *next,
                       u32 path)
{
    return is_shared(track_data) ? (u32)NATIVE_NOT_FOUND
                                 : rvx_next(next, track_data, list, unused, stamp, path, 0);
}

static u32 write_otg(u32 browser, u32 arg, const void *next)
{
    return shared_browser(browser) ? (u32)NATIVE_NOT_FOUND
                                   : rvx_next(next, browser, arg, 0, 0, 0, 0);
}

static u32 write_saved_otg_plist(u32 browser, u32 list, u32 title, u32 index, const void *next)
{
    /* This alternative writer reports boolean success, unlike write_otg. */
    return shared_browser(browser) ? 0 : rvx_next(next, browser, list, title, index, 0, 0);
}

static u32 scan_otg(u32 playlists, u32 arg, const void *next)
{
    /* The playlist service keeps its browser at +0x30. Both saved-list
     * scans can remove original OTGPlaylistInfo_* files. */
    if (shared_track_data && playlists &&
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
    /* Leave the stock importer alone unless every isolation guard is in place. */
    for (unsigned i = 0; i < sizeof hooks / sizeof *hooks; i++)
        if (rvx_bind_core(&hooks[i]) != OK)
            return;
    active = 1;
}

static int shared_choice(const struct context *ctx, u32 index)
{
    (void)ctx;
    if (index < 2) {
        uint8_t enabled = index == 0;
        cfw_store_set(CFW_STORE_SHARED_MUSIC, &enabled, sizeof enabled);
    }
    return 1;
}

static const uint16_t choices[] = {
    CORE_TEXT(shared_music, enable), CORE_TEXT(shared_music, disable),
    CORE_TEXT(later),
};
static const struct screen shared_settings = {
    .id = "core.shared-music",
    .title = CORE_TEXT(shared_music, title),
    .kind = RV_SCREEN_KIND_DIALOG,
    .dialog = {.message = CORE_TEXT(shared_music, question), .buttons = choices,
               .count = 3, .initial = 2, .chosen = shared_choice},
};

int rvx_shared_music_available(const struct context *ctx)
{
    (void)ctx;
    return active;
}

void rvx_shared_music_settings(const struct context *ctx)
{
    rvx_open_core(&shared_settings, NULL, ctx->controller);
}
