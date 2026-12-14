/* SPDX-License-Identifier: GPL-3.0-only */

/* Library Sorting: Settings > Sorting chooses the order of Cover Flow, the
 * Albums list, an artist's albums and the track lists. The album builders'
 * calls sort a browser's rows once Apple has built them (sort.c); Cover
 * Flow's rows are final only when its merged build returns, so its call
 * sorts them there. A track list takes one of Apple's order modes (songs.c).
 * The quick scroll overlay shows and steps by the years (overlay.c). */

#include "shared.h"
#include "sort.h"
#include "songs.h"
#include "overlay.h"
#include "../album-artists/service.h"
#include "osos-2.0.5.h"
#include "rv_api.h"
#include "rv_library_sorting.h"
#include "rv_menus.h"
#include "rv_sites.h"
#include "rv_ui.h"
#include <stddef.h>

rv_extension_handle self;

enum {
    KEY_COVER_FLOW = 1,
    KEY_ALBUMS,
    KEY_ARTIST_ALBUMS,
    KEY_SONGS,
    KEY_AUDIOBOOKS,
    KEY_MOVIES,
    KEY_MUSIC_VIDEOS
};

enum { COVER_FLOW_ARTIST = 0 }; /* the Artist label's index in cover_flow_labels */

enum { ALBUMS_ARTIST = 1 }; /* the Artist label's index in albums_labels */

static const rv_text_id cover_flow_labels[] = {
    RV_TEXT_STOCK(artist), RV_TEXT(label, name), RV_TEXT(label, oldest),
    RV_TEXT(label, newest), RV_TEXT(label, last_added)};
static const rv_text_id albums_labels[] = {
    RV_TEXT(label, name), RV_TEXT_STOCK(artist), RV_TEXT(label, oldest),
    RV_TEXT(label, newest), RV_TEXT(label, last_added)};
static const rv_text_id artist_albums_labels[] = {
    RV_TEXT(label, name), RV_TEXT(label, oldest), RV_TEXT(label, newest),
    RV_TEXT(label, last_added)};
static const rv_text_id songs_labels[] = {RV_TEXT(label, name), RV_TEXT_STOCK(artist),
                                          RV_TEXT_STOCK(album), RV_TEXT_STOCK(year),
                                          RV_TEXT(label, last_added)};
static const rv_text_id audiobooks_labels[] = {
    RV_TEXT(label, name), RV_TEXT(label, author), RV_TEXT(label, last_added)};
static const rv_text_id movies_labels[] = {RV_TEXT(label, name), RV_TEXT_STOCK(year),
                                           RV_TEXT(label, last_added)};
static const rv_text_id music_videos_labels[] = {
    RV_TEXT_STOCK(album), RV_TEXT(label, name), RV_TEXT_STOCK(year),
    RV_TEXT(label, last_added)};

/* The panes' description of each order, one per label. */
static const rv_text_id cover_flow_captions[] = {
    RV_TEXT(caption, albums_a_to_z_by_artist), RV_TEXT(caption, albums_a_to_z),
    RV_TEXT(caption, oldest_albums_first), RV_TEXT(caption, newest_albums_first),
    RV_TEXT(caption, last_added_albums_first)};
static const rv_text_id albums_captions[] = {
    RV_TEXT(caption, albums_a_to_z), RV_TEXT(caption, albums_a_to_z_by_artist),
    RV_TEXT(caption, oldest_albums_first), RV_TEXT(caption, newest_albums_first),
    RV_TEXT(caption, last_added_albums_first)};
static const rv_text_id artist_albums_captions[] = {
    RV_TEXT(caption, albums_a_to_z), RV_TEXT(caption, oldest_albums_first),
    RV_TEXT(caption, newest_albums_first), RV_TEXT(caption, last_added_albums_first)};
static const rv_text_id songs_captions[] = {
    RV_TEXT(caption, songs_a_to_z), RV_TEXT(caption, songs_a_to_z_by_artist),
    RV_TEXT(caption, songs_by_album), RV_TEXT(caption, oldest_songs_first),
    RV_TEXT(caption, last_added_songs_first)};
static const rv_text_id audiobooks_captions[] = {
    RV_TEXT(caption, audiobooks_a_to_z), RV_TEXT(caption, audiobooks_a_to_z_by_author),
    RV_TEXT(caption, last_added_audiobooks_first)};
static const rv_text_id movies_captions[] = {RV_TEXT(caption, movies_a_to_z),
                                             RV_TEXT(caption, oldest_movies_first),
                                             RV_TEXT(caption, last_added_movies_first)};
static const rv_text_id music_videos_captions[] = {
    RV_TEXT(caption, music_videos_by_album), RV_TEXT(caption, music_videos_a_to_z),
    RV_TEXT(caption, oldest_music_videos_first),
    RV_TEXT(caption, last_added_music_videos_first)};
_Static_assert(RV_COUNT(cover_flow_captions) == RV_COUNT(cover_flow_labels),
               "captions");
_Static_assert(RV_COUNT(albums_captions) == RV_COUNT(albums_labels), "captions");
_Static_assert(RV_COUNT(artist_albums_captions) == RV_COUNT(artist_albums_labels),
               "captions");
_Static_assert(RV_COUNT(songs_captions) == RV_COUNT(songs_labels), "captions");
_Static_assert(RV_COUNT(audiobooks_captions) == RV_COUNT(audiobooks_labels),
               "captions");
_Static_assert(RV_COUNT(movies_captions) == RV_COUNT(movies_labels), "captions");
_Static_assert(RV_COUNT(music_videos_captions) == RV_COUNT(music_videos_labels),
               "captions");

/* The track lists' orders, one per label. Apple's Date Added mode runs from
 * the oldest song, so Last Added walks it back; its Year mode walked back
 * would play each album from its last track. */
#define TRACKS_ADDED {MediaOrderMode_DateAdded, 1}
static const struct track_order songs_orders[] = {{0, 0},
                                                  {MediaOrderMode_Artist, 0},
                                                  {MediaOrderMode_Album, 0},
                                                  {MediaOrderMode_Year, 0},
                                                  TRACKS_ADDED};
static const struct track_order audiobooks_orders[] = {
    {0, 0}, {MediaOrderMode_Artist, 0}, TRACKS_ADDED};
static const struct track_order movies_orders[] = {
    {0, 0}, {MediaOrderMode_Year, 0}, TRACKS_ADDED};
static const struct track_order music_videos_orders[] = {
    {0, 0}, {MediaOrderMode_Title, 0}, {MediaOrderMode_Year, 0}, TRACKS_ADDED};
_Static_assert(RV_COUNT(songs_orders) == RV_COUNT(songs_labels), "orders");
_Static_assert(RV_COUNT(audiobooks_orders) == RV_COUNT(audiobooks_labels), "orders");
_Static_assert(RV_COUNT(movies_orders) == RV_COUNT(movies_labels), "orders");
_Static_assert(RV_COUNT(music_videos_orders) == RV_COUNT(music_videos_labels),
               "orders");

/* The track lists by the MediaKind mask their menu row includes and the
 * selector they show by: Songs, Audiobooks and Movies by title; Music Videos
 * groups by artist, and its All Albums and one artist's list show by album,
 * as an artist's All Songs does under Music. */
static const struct {
    uint32_t kinds;
    uint8_t selector;
    uint16_t key;
    const struct track_order *orders;
} track_lists[] = {
    {MediaKind_Music | MediaKind_MusicVideo, MediaOrderSelector_Title, KEY_SONGS,
     songs_orders},
    {MediaKind_Audiobook, MediaOrderSelector_Title, KEY_AUDIOBOOKS, audiobooks_orders},
    {MediaKind_Movie, MediaOrderSelector_Title, KEY_MOVIES, movies_orders},
    {MediaKind_MusicVideo, MediaOrderSelector_Album, KEY_MUSIC_VIDEOS,
     music_videos_orders},
};

const struct track_order *track_order_of(void *browser)
{
    if (registry_slot(browser) == REGISTRY_SLOTS)
        return NULL;
    uint8_t selector = RV_FIELD(browser, MediaBrowser_order_selector, uint8_t);
    uint32_t kinds = RV_FIELD(browser, MediaBrowser_include_kinds, uint32_t);
    for (unsigned i = 0; i < RV_COUNT(track_lists); i++)
        if (track_lists[i].kinds == kinds && track_lists[i].selector == selector)
            return &track_lists[i].orders[rv_setting_get_int(self, track_lists[i].key)];
    return NULL;
}

int track_mode_chosen(uint32_t mode)
{
    for (unsigned i = 0; i < RV_COUNT(track_lists); i++)
        if (track_lists[i].orders[rv_setting_get_int(self, track_lists[i].key)].mode ==
            mode)
            return 1;
    return 0;
}

static int album_artists_running(void)
{
    return rv_extension_service(ALBUM_ARTISTS_ID) != NULL;
}

/* The Artist choices of Cover Flow and Albums read Album Artist while Album
 * Artists runs, when the albums sort by it. */
static const char *artist_text(uint32_t value, uint32_t artist_value, int caption)
{
    if (value != artist_value || !album_artists_running())
        return NULL;
    return rv_text(self, caption ? RV_TEXT(caption, albums_a_to_z_by_album_artist)
                                 : RV_TEXT_STOCK(album_artist));
}

static const char *cover_flow_label(const struct rv_context *ctx, uint32_t value)
{
    (void)ctx;
    return artist_text(value, COVER_FLOW_ARTIST, 0);
}

static const char *cover_flow_caption(const struct rv_context *ctx, uint32_t value)
{
    (void)ctx;
    return artist_text(value, COVER_FLOW_ARTIST, 1);
}

static const char *albums_label(const struct rv_context *ctx, uint32_t value)
{
    (void)ctx;
    return artist_text(value, ALBUMS_ARTIST, 0);
}

static const char *albums_caption(const struct rv_context *ctx, uint32_t value)
{
    (void)ctx;
    return artist_text(value, ALBUMS_ARTIST, 1);
}

static const struct rv_setting settings[] = {
    RV_SETTING_CHOICE(KEY_COVER_FLOW, RV_TEXT(cover_flow), 0, cover_flow_labels,
                      .captions = cover_flow_captions, .label_text = cover_flow_label,
                      .caption_text = cover_flow_caption),
    RV_SETTING_CHOICE(KEY_ALBUMS, RV_TEXT(albums), 0, albums_labels,
                      .captions = albums_captions, .label_text = albums_label,
                      .caption_text = albums_caption),
    RV_SETTING_CHOICE(KEY_ARTIST_ALBUMS, RV_TEXT(artists_albums), 0,
                      artist_albums_labels, .captions = artist_albums_captions),
    RV_SETTING_CHOICE(KEY_SONGS, RV_TEXT(songs), 0, songs_labels,
                      .captions = songs_captions),
    RV_SETTING_CHOICE(KEY_AUDIOBOOKS, RV_TEXT_STOCK(audiobooks), 0, audiobooks_labels,
                      .captions = audiobooks_captions),
    RV_SETTING_CHOICE(KEY_MOVIES, RV_TEXT(movies), 0, movies_labels,
                      .captions = movies_captions),
    RV_SETTING_CHOICE(KEY_MUSIC_VIDEOS, RV_TEXT(music_videos), 0, music_videos_labels,
                      .captions = music_videos_captions),
};

static int in_cover_flow;            /* Cover Flow's merged build is running */
static void *built[REGISTRY_SLOTS];  /* by registry slot, the browsers built here */
static void *flow_sorted;            /* the browser whose rows Cover Flow's sort left */
static enum order flow_sorted_order; /* the order it left them in */

static void remember(void *browser)
{
    unsigned slot = registry_slot(browser);
    if (slot < REGISTRY_SLOTS)
        built[slot] = browser;
}

/* A browser of built[] still in its registry slot: one Apple freed without
 * LibraryBrowser_Destroy is gone from it. */
static void *built_browser(unsigned slot)
{
    return built[slot] && ((void **)BrowserRegistry)[slot] == built[slot] ? built[slot]
                                                                          : NULL;
}

/* The rows built here go, to be built again on the next open: the menus
 * reconfigure their lists as they activate. Settings is not under them, so
 * no list of these rows is on screen. */
static void clear_built(void)
{
    for (unsigned i = 0; i < REGISTRY_SLOTS; i++) {
        if (!built[i])
            continue;
        if (built_browser(i))
            MediaBrowser_ClearAlbums(built[i]);
        sort_forget(built[i]);
        built[i] = NULL;
    }
    flow_sorted = NULL;
}

/* A changed order applies from the next build. */
static void setting_changed(uint16_t key)
{
    if (key < KEY_SONGS || key == RV_SETTING_KEY_ALL)
        clear_built();
    if (key >= KEY_SONGS)
        songs_reset(0);
}

/* Cover Flow's order, one per label: Artist keeps Apple's, or sorts by Album
 * Artists' Sort As texts while it runs; Name sorts by album name, and the
 * rest as in Albums. */
static enum order cover_flow_order(void)
{
    static const enum order orders[] = {ORDER_STOCK, ORDER_ALBUM, ORDER_YEAR,
                                        ORDER_YEAR_NEWEST, ORDER_ADDED};

    uint32_t value = (uint32_t)rv_setting_get_int(self, KEY_COVER_FLOW);
    if (value == COVER_FLOW_ARTIST && album_artists_running())
        return ORDER_ARTIST;
    return orders[value];
}

/* The list a build is for: an artist's albums under an artist filter, set by
 * the Artists screens and a genre's artists, checked first because the
 * Artists screens build in Artist order too; Cover Grid in Artist order
 * without one, as Cover Flow; the rest, a genre's or a composer's albums
 * included, are album lists. */
static enum order order_of(void *browser)
{
    if (RV_FIELD(browser, MediaBrowser_artist_filter, uint16_t)) {
        static const enum order artist[] = {ORDER_STOCK, ORDER_YEAR, ORDER_YEAR_NEWEST,
                                            ORDER_ADDED};

        return artist[rv_setting_get_int(self, KEY_ARTIST_ALBUMS)];
    }
    if (RV_FIELD(browser, MediaBrowser_order_selector, uint8_t) ==
        MediaOrderSelector_Artist)
        return cover_flow_order();

    static const enum order albums[] = {ORDER_STOCK, ORDER_ARTIST, ORDER_YEAR,
                                        ORDER_YEAR_NEWEST, ORDER_ADDED};

    return albums[rv_setting_get_int(self, KEY_ALBUMS)];
}

/* MediaBrowser_BuildGroupedValues as MediaBrowser_BuildAlbums and
 * MediaBrowser_BuildCompilationAlbums call it: a real build sets the album
 * tokens, a cached one returns with them set. */
static uint32_t build(uint32_t browser, uint32_t unused, uint32_t field_low,
                      uint32_t field_high, const void *next, uint32_t callback)
{
    void *b = ptr(browser);
    int cached = RV_FIELD(b, MediaBrowser_album_tokens, void *) != NULL;
    uint32_t result =
        rv_hook_next(next, browser, unused, field_low, field_high, callback, 0);
    if (!result && !cached && !in_cover_flow &&
        RV_FIELD(b, MediaBrowser_album_tokens, void *)) {
        remember(b);
        if (b == flow_sorted)
            flow_sorted = NULL;
        sort_albums(b, order_of(b));
    }
    return result;
}

/* Cover Flow's model asks for its rows each time it opens; the merged build
 * keeps rows already in place, such as another list's, so they are sorted
 * unless Cover Flow's sort left them in its order. */
static uint32_t build_cover_flow(uint32_t browser, const void *next)
{
    void *b = ptr(browser);
    int kept = RV_FIELD(b, MediaBrowser_albums, void *) !=
               RV_FIELD(b, MediaBrowser_albums_end, void *);
    in_cover_flow = 1;
    uint32_t result = rv_hook_next(next, browser, 0, 0, 0, 0, 0);
    in_cover_flow = 0;
    enum order order = cover_flow_order();
    if (!kept || b != flow_sorted || order != flow_sorted_order) {
        remember(b);
        sort_albums(b, order);
        flow_sorted = b;
        flow_sorted_order = order;
    }
    return result;
}

/* LibraryBrowser_Destroy destroys the browser only for a child model. */
static uint32_t destroy_model(uint32_t model, const void *next)
{
    void *browser = RV_FIELD(ptr(model), LibraryBrowser_browser, void *);
    if (browser && RV_FIELD(ptr(model), LibraryBrowser_ownership, uint8_t) ==
                       LibraryBrowserOwnership_Child) {
        for (unsigned i = 0; i < REGISTRY_SLOTS; i++)
            if (built[i] == browser)
                built[i] = NULL;
        if (flow_sorted == browser)
            flow_sorted = NULL;
        sort_forget(browser);
        songs_forget(browser);
    }
    return rv_hook_next(next, model, 0, 0, 0, 0, 0);
}

/* The lists go back to Apple's order. */
static void unload(void)
{
    overlay_unload();
    clear_built();
    sort_forget(NULL);
    songs_reset(1);
}

static const struct rv_hook hooks[] = {
    RV_HOOK_FILTER(RV_SITE_MediaBrowser_BuildGroupedValues_Albums_call, build),
    RV_HOOK_FILTER(RV_SITE_MediaBrowser_BuildGroupedValues_Compilations_call, build),
    RV_HOOK_FILTER(RV_SITE_CoverFlowModel_SelectAlbum_BuildMergedAlbums_call,
                   build_cover_flow),
    RV_HOOK_FILTER(RV_SITE_MediaBrowser_ReadAlbumJumpLabel_entry, read_jump_label),
    RV_HOOK_FILTER(RV_SITE_QuickScrollList_Update_ClassifyLabel_call, classify_label),
    RV_HOOK_FILTER(RV_SITE_QuickScrollList_Update_ShowDigitsImage_call,
                   show_digits_image),
    RV_HOOK_FILTER(RV_SITE_QuickScrollList_StepGroup_ClassifyStart_call, classify_step),
    RV_HOOK_FILTER(RV_SITE_QuickScrollList_StepGroup_ClassifyBack_call, classify_step),
    RV_HOOK_FILTER(RV_SITE_QuickScrollList_StepGroup_ClassifyBackKey_call,
                   classify_step),
    RV_HOOK_FILTER(RV_SITE_QuickScrollList_StepGroup_ClassifyProbe_call, classify_step),
    RV_HOOK_FILTER(RV_SITE_QuickScrollList_StepGroup_ClassifyWalk_call, classify_step),
    RV_HOOK_FILTER(RV_SITE_QuickScrollModel_AddGlyphs_slot, add_glyphs),
    RV_HOOK_FILTER(RV_SITE_QuickScrollModel_AddGlyphs_Derived_slot, add_glyphs),
    RV_HOOK_FILTER(RV_SITE_LibraryBrowser_Destroy_entry, destroy_model),
    RV_HOOK_FILTER(RV_SITE_MediaBrowser_CountSongs_BuildSongs_call, songs_build),
    RV_HOOK_FILTER(RV_SITE_MediaBrowser_FindSongRowByDbid_BuildSongs_call, songs_build),
    RV_HOOK_FILTER(RV_SITE_OnTheGo_AddBrowserSelection_AddToOnTheGo_call,
                   songs_add_to_on_the_go),
    RV_HOOK_FILTER(RV_SITE_OnTheGo_AddSelection_GetOrderMode_call, songs_play_mode),
    RV_HOOK_FILTER(RV_SITE_MediaBrowser_BuildSongs_GetOrderMode_call, songs_build_mode),
    RV_HOOK_FILTER(RV_SITE_MediaPlayer_PlayBrowserSelection_GetOrderMode_call,
                   songs_play_mode),
    RV_HOOK_FILTER(RV_SITE_MediaPlayer_PlayBrowserSelection_GetOrderModeSingle_call,
                   songs_play_mode),
    RV_HOOK_FILTER(RV_SITE_MediaPlayer_RebuildPlaybackListFromBrowser_GetOrderMode_call,
                   songs_play_mode),
    RV_HOOK_FILTER(RV_SITE_MediaPlayer_PlayBrowserSelection_GetOrderFlag_call,
                   songs_play_flag),
    RV_HOOK_FILTER(RV_SITE_MediaPlayer_PlayBrowserSelection_GetOrderFlagSingle_call,
                   songs_play_flag),
    RV_HOOK_FILTER(RV_SITE_MediaPlayer_RebuildPlaybackListFromBrowser_GetOrderFlag_call,
                   songs_play_flag),
    RV_HOOK_FILTER(RV_SITE_LibraryBrowser_CopySongJumpLabel_ReadSongJumpLabel_call,
                   read_song_jump_label),
};

/* The Sorting menu: each row's pane describes its order. */
static const struct rv_row rows[] = {
    RV_ROW_SETTING(RV_TEXT(cover_flow), KEY_COVER_FLOW, .id = "cover-flow"),
    RV_ROW_SETTING(RV_TEXT(albums), KEY_ALBUMS, .id = "albums"),
    RV_ROW_SETTING(RV_TEXT(artists_albums), KEY_ARTIST_ALBUMS, .id = "artist-albums"),
    RV_ROW_SETTING(RV_TEXT(songs), KEY_SONGS, .id = "songs"),
    RV_ROW_SETTING(RV_TEXT_STOCK(audiobooks), KEY_AUDIOBOOKS, .id = "audiobooks"),
    RV_ROW_SETTING(RV_TEXT(movies), KEY_MOVIES, .id = "movies"),
    RV_ROW_SETTING(RV_TEXT(music_videos), KEY_MUSIC_VIDEOS, .id = "music-videos"),
};
static const struct rv_pane panes[] = {
    {.caption_setting = KEY_COVER_FLOW, .bitmap = RV_BITMAP("settings-sorting")},
    {.caption_setting = KEY_ALBUMS, .bitmap = RV_BITMAP("settings-sorting")},
    {.caption_setting = KEY_ARTIST_ALBUMS, .bitmap = RV_BITMAP("settings-sorting")},
    {.caption_setting = KEY_SONGS, .bitmap = RV_BITMAP("settings-sorting")},
    {.caption_setting = KEY_AUDIOBOOKS, .bitmap = RV_BITMAP("settings-sorting")},
    {.caption_setting = KEY_MOVIES, .bitmap = RV_BITMAP("settings-sorting")},
    {.caption_setting = KEY_MUSIC_VIDEOS, .bitmap = RV_BITMAP("settings-sorting")},
};

/* The Sorting list; each row opens the screen the core makes from its setting. */
static const struct rv_screen screens[] = {
    RV_SCREEN_LIST_PANES("sorting", RV_TEXT(sorting), rows, panes),
};

static const struct rv_menu_entry entries[] = {
    RV_MENU_ENTRY(RV_MENU_SETTINGS, RV_SETTINGS_MUSIC_MENU,
                  RV_ROW_PUSH(RV_TEXT(sorting), "sorting"),
                  .pane = RV_PANE(.caption = RV_TEXT(set_the_order_of_your_library),
                                  .bitmap = RV_BITMAP("settings-sorting"))),
};

static const uint16_t sort_keys[RV_SORT_COUNT] = {
    KEY_COVER_FLOW, KEY_ALBUMS, KEY_ARTIST_ALBUMS, KEY_SONGS
};

static void read_orders(struct rv_sort_choices *choices)
{
    for (unsigned i = 0; i < RV_SORT_COUNT; ++i)
        choices->list[i] = rv_setting_get_int(self, sort_keys[i]);
}

static int set_order(unsigned list, unsigned choice)
{
    return list < RV_SORT_COUNT && rv_setting_set_int(self, sort_keys[list], choice) == RV_OK;
}

static const struct rv_library_sorting sorting = {read_orders, set_order};

static const struct rv_descriptor extension = {
    .size = sizeof extension,
    .service = &sorting,
    RV_HOOKS(hooks),
    .unload = unload,
    RV_SETTINGS(settings),
    .setting_changed = setting_changed,
    RV_SCREENS(screens),
    RV_ENTRIES(entries),
};

const struct rv_descriptor *rv_module_entry(rv_extension_handle handle)
{
    self = handle;
    return &extension;
}
