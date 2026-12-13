/* SPDX-License-Identifier: GPL-3.0-only */
#include <assert.h>
#include <stdlib.h>
#include "rv_api.h"
#include "osos-2.0.5.h"
#include "usb_mode.h"

/* Native offsets describe 32-bit objects. Double field spacing on the host
 * so neighboring pointers don't overlap. Order entries are a pointer array. */
#undef RV_FIELD
#define RV_FIELD(base, offset, type) (*(type *)((uint8_t *)(base) + 2 * (offset)))
#undef MediaOrder_entries
#define MediaOrder_entries 32
#undef MediaTrack_item
#define MediaTrack_item 8
#undef RV_ARM
#define RV_ARM
static int idle = 1;
#define cfw_disk_idle() idle
#include "../../../renewos/hal/renewos/player.c"

rv_extension_handle g_self;
static _Alignas(8) uint8_t app[128], browser[8192], data[128], player[6144], track[96];
void *App = app;
struct MediaEntry { _Alignas(8) uint8_t bytes[96]; } root, entries[6];
struct MediaList { _Alignas(8) uint8_t bytes[2048]; } list;
static struct {
    uint8_t header[MediaOrder_entries];
    struct MediaEntry *entries[6];
} order;
static unsigned records[3], locked, played, removed, stops;
static void (*tick)(void *);
static int fail_timer;

void *rv_alloc(rv_extension_handle self, uint32_t bytes) { (void)self; return calloc(1, bytes); }
void rv_free(rv_extension_handle self, void *p) { (void)self; free(p); }
struct rv_timer *rv_timer_start(rv_extension_handle self, uint32_t ms, int repeat,
                                void (*fn)(void *), void *arg)
{
    (void)self;
    assert(!tick && ms && repeat && !arg);
    if (fail_timer) return NULL;
    tick = fn;
    return (struct rv_timer *)&tick;
}
void rv_timer_stop(rv_extension_handle self, struct rv_timer *timer)
{
    (void)self;
    assert(tick && timer == (struct rv_timer *)&tick);
    tick = NULL;
}
uint32_t rv_hook_next(const void *next, uint32_t a, uint32_t b, uint32_t c, uint32_t d,
                      uint32_t e, uint32_t f)
{
    assert(locked && next == &stops && a == (uint32_t)(uintptr_t)track && b == 42);
    assert(!(c | d | e | f));
    return ++stops;
}
void *MediaPlayer_GetInstance(void) { return player; }
int Mutex_Lock(void *mutex) { assert(mutex == player + MediaPlayer_mutex && !locked); locked = 1; return 0; }
int Mutex_Unlock(void *mutex) { assert(mutex == player + MediaPlayer_mutex && locked); locked = 0; return 0; }
int TrackData_IsValid(const void *p) { return p == data; }
int MediaListView_IsValid(void *view) { return view == player + MediaPlayer_playback_view; }
int MediaPlayer_IsStopped(void *p) { return !RV_FIELD(p, MediaPlayer_current_track, void *); }
int MediaItem_IsValid(struct MediaItem *item) { return (void *)item == track + MediaTrack_item; }
int LegacyMediaPath_Expand(const void *path, void *out) { (void)path; (void)out; abort(); }
int MediaList_BuildOrderIndex(struct MediaList *l, uint32_t mode)
{
    assert(locked && l == &list && mode == MediaOrderMode_Database);
    return 0;
}
void ArtworkSession_Stop(void *a) { assert(locked && a == player + MediaPlayer_artwork_session); }
int MediaPlayer_ClearPreparedTrack(void *p) { assert(locked && p == player); return 1; }
int MediaPlayer_RebuildArtwork(void *p) { assert(locked && p == player); return 1; }
void MediaList_NotifyChanged(struct MediaList *l) { assert(locked && l == &list); }
void Audio_SetPlaybackSource(void *source) { assert(locked && !source); }

static void current(unsigned at)
{
    void *item = track + MediaTrack_item;
    RV_FIELD(player, MediaPlayer_current_track, void *) = track;
    RV_FIELD(player, MediaPlayer_current_index, uint32_t) = at;
    RV_FIELD(track, TRACK_PLAYBACK_INDEX, uint32_t) = at;
    RV_FIELD(item, MediaItem_generation, uint32_t) = RV_FIELD(data, TRACK_DATA_GENERATION, uint32_t);
    RV_FIELD(item, MediaItem_entry, struct MediaEntry *) = order.entries[at];
    RV_FIELD(item, MediaItem_record, void *) = RV_FIELD(order.entries[at], MediaEntry_song_record, void *);
}

static void transition(unsigned at)
{
    void *p = rv_player_lock();
    unsigned before = stops;
    assert(player_track_finished(track, 42, &stops) == before + 1);
    current(at);
    rv_player_unlock(p);
}

int MediaPlayer_PlayIndex(void *p, int at, uint8_t flags, uint32_t ms, uint32_t param)
{
    assert(locked && p == player && !flags && !ms && !param);
    current((unsigned)at);
    ++played;
    return 1;
}

int MediaEntry_Remove(struct MediaEntry *entry)
{
    assert(locked && entry != RV_FIELD(track + MediaTrack_item, MediaItem_entry, struct MediaEntry *));
    unsigned n = RV_FIELD(&root, MediaEntry_groups, uint32_t), at = 0;
    while (at < n && order.entries[at] != entry) ++at;
    assert(at < n);
    memmove(order.entries + at, order.entries + at + 1, (n - at - 1) * sizeof entry);
    RV_FIELD(&root, MediaEntry_groups, uint32_t) = RV_FIELD(&order, MediaOrder_count, uint32_t) = n - 1;
    ++removed;
    return 0;
}

static void mount(void)
{
    player_open(NULL);
    state.count = state.native_count = 3;
    state.owner = data;
    state.generation = RV_FIELD(data, TRACK_DATA_GENERATION, uint32_t);
    state.records = calloc(3, sizeof *state.records);
    state.reverse = calloc(8, sizeof *state.reverse);
    state.mask = 7;
    for (unsigned i = 0; i < 3; ++i) {
        state.records[i] = &records[i];
        state.reverse[record_slot(&records[i])] = i + 1;
    }
}

int main(void)
{
    RV_FIELD(app, App_browser, void *) = browser;
    RV_FIELD(browser, MediaBrowser_track_data, void *) = data;
    RV_FIELD(data, TRACK_DATA_GENERATION, uint32_t) = 17;
    RV_FIELD(data, TrackData_record_count, uint32_t) = 3;
    RV_FIELD(player + MediaPlayer_playback_view, MediaListView_list, struct MediaList *) = &list;
    RV_FIELD(&list, MediaList_track_data, void *) = data;
    RV_FIELD(&list, MediaList_root, struct MediaEntry *) = &root;
    RV_FIELD(&list, MediaList_flags, uint8_t) = MediaListFlags_Unlisted;
    RV_FIELD(&list, MediaList_order_index + 4 * MediaOrderMode_Database, void *) = &order;
    RV_FIELD(&root, MediaEntry_id, uint32_t) = 100;
    RV_FIELD(&root, MediaEntry_groups, uint32_t) = RV_FIELD(&order, MediaOrder_count, uint32_t) = 6;
    for (unsigned i = 0; i < 6; ++i) {
        struct MediaEntry *entry = order.entries[i] = &entries[i];
        RV_FIELD(entry, MediaEntry_list, struct MediaList *) = &list;
        RV_FIELD(entry, MediaEntry_parent, struct MediaEntry *) = &root;
        RV_FIELD(entry, MediaEntry_id, uint32_t) = 101 + i;
        RV_FIELD(entry, MediaEntry_song_record, void *) = &records[i / 2];
    }
    current(0);
    mount();
    const uint16_t *rows;
    unsigned count, at;
    assert(player_queue_read(&rows, &count, &at) == 1 && count == 6 && at == 0);
    assert(rows[2] == rows[3] && !player_queue_read(&rows, &count, &at));
    /* Two copies of one track trade rows without changing size or cursor. */
    order.entries[2] = &entries[3];
    order.entries[3] = &entries[2];
    assert(!player_queue_play(2) && !player_queue_remove(3) && !played && !removed);
    assert(player_queue_read(&rows, &count, &at) == 1);
    assert(!player_queue_remove(0));
    RV_FIELD(order.entries[2], MediaEntry_song_record, void *) = &records[2];
    assert(!player_queue_play(2) && !player_queue_remove(2) && !played && !removed);
    RV_FIELD(order.entries[2], MediaEntry_song_record, void *) = &records[1];
    assert(player_queue_play(1) && played == 1);
    assert(player_queue_read(&rows, &count, &at) == 1 && at == 1);
    RV_FIELD(&root, MediaEntry_id, uint32_t)++;
    assert(!player_queue_remove(2) && !removed);
    assert(player_queue_read(&rows, &count, &at) == 1);
    fail_timer = 1;
    assert(!reserve_once(3) && !tick);
    fail_timer = 0;
    assert(reserve_once(3));
    for (unsigned i = 1; i <= 3; ++i) mark_once(order.entries[i]);
    assert(!player_queue_read(&rows, &count, &at));
    player_close(); /* Classic takes over; no DB or UI snapshot remains */
    transition(1); /* previous/restart preserves this occurrence */
    tick(NULL);
    assert(!removed);
    transition(2);
    transition(3);
    transition(4);
    assert(reserve_once(16)); /* growing the ID table preserves all stop marks */
    idle = 0;
    tick(NULL);
    assert(!removed);
    idle = 1;
    tick(NULL);
    assert(removed == 3 && !tick && order.entries[0] == &entries[0]);
    assert(order.entries[1] == &entries[4] && RV_FIELD(track, TRACK_PLAYBACK_INDEX, uint32_t) == 1);
    mount();
    assert(player_queue_read(&rows, &count, &at) == 1 && count == 3 && at == 1);
    assert(reserve_once(1));
    mark_once(order.entries[1]);
    transition(2);
    /* The new generation recycled every address and entry id. */
    RV_FIELD(data, TRACK_DATA_GENERATION, uint32_t)++;
    current(2);
    tick(NULL);
    assert(!tick && removed == 3 && !player_queue_remove(1));
    mount();
    assert(player_queue_read(&rows, &count, &at) == 1);
    assert(player_queue_remove(1) && removed == 4);
    assert(reserve_once(1));
    mark_once(order.entries[1]);
    transition(0);
    RV_FIELD(order.entries[1], MediaEntry_song_record, void *) = &records[1];
    tick(NULL); /* recycled ID with a different record cannot be removed */
    assert(!tick && removed == 4);
    assert(reserve_once(1));
    mark_once(order.entries[1]);
    player_close();
    player_unload();
    assert(!tick && !locked);
    return 0;
}
