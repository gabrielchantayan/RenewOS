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

const struct renew_system_context *renew_shell = &(const struct renew_system_context){0};
static _Alignas(8) uint8_t app[128], browser[8192], data[128], player[6144], track[96];
void *App = app;
enum { LONG_QUEUE = 520 };
struct MediaEntry { _Alignas(8) uint8_t bytes[96]; } root, entries[LONG_QUEUE], staged, extra[32];
struct MediaList { _Alignas(8) uint8_t bytes[2048]; } list, replacement;
struct test_order {
    uint8_t header[MediaOrder_entries];
    struct MediaEntry *entries[LONG_QUEUE];
};
static struct test_order order;
static struct { uint8_t bytes[512]; } records[3];
static unsigned locked, played, removed, stops, accepted, resets, destroys, allocated;
static unsigned fail_mode, hole_mode;
static int fail_create, add_budget = -1;
static void (*tick)(void *);
static int fail_timer;
static int ready, warned, ceiling = 222;
static uint32_t sought;
static _Alignas(8) uint8_t volume[256], volume_methods[256], item_methods[384];

static uint32_t duration(const void *item)
{
    assert(locked && item == track + MediaTrack_item);
    return 60000;
}
int MediaTrack_IsReady(struct MediaTrack *t) { assert(locked && (void *)t == track); return ready; }
int MediaPlayer_IsPlaying(void *p) { assert(locked && p == player); return 1; }
uint32_t MediaPlayer_GetPosition(void *p) { assert(locked && p == player); return 12345; }
int MediaPlayer_Seek(void *p, uint32_t ms)
{
    assert(locked && p == player);
    sought = ms;
    return 0;
}
static uint32_t get_ceiling(void *v) { assert(v == volume); return ceiling; }
void *Volume_Get(void) { return volume; }
int VolumePolicy_IsWarningAcknowledged(void *v) { assert(v == volume); return warned; }
void Volume_Apply(void *v, uint32_t level, int notify)
{
    assert(v == volume && notify);
    RV_FIELD(v, Volume_current, uint32_t) = !warned && level > 168 ? 168 : level;
}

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
int MediaList_IsValid(const struct MediaList *l) { return l == &list || l == &replacement; }
int MediaListView_IsValid(void *view)
{
    return MediaList_IsValid(RV_FIELD(view, MediaListView_list, struct MediaList *)) &&
           RV_FIELD(view, MediaListView_browser, void *) == browser &&
           RV_FIELD(view, MediaListView_generation, uint32_t) ==
                RV_FIELD(data, TRACK_DATA_GENERATION, uint32_t);
}
uint16_t MediaListView_GetCount(void *view)
{
    struct MediaList *l = RV_FIELD(view, MediaListView_list, struct MediaList *);
    struct MediaEntry *r = RV_FIELD(l, MediaList_root, struct MediaEntry *);
    return RV_FIELD(r, MediaEntry_groups, uint32_t);
}
int MediaPlayer_IsStopped(void *p) { return !RV_FIELD(p, MediaPlayer_current_track, void *); }
int MediaItem_IsValid(struct MediaItem *item) { return (void *)item == track + MediaTrack_item; }
int LegacyMediaPath_Expand(const void *path, void *out)
{
    static const char *const paths[] = {"Music\\Song.mp3", "Audiobooks:Book.m4b", "/Podcasts/Show.mp3"};
    for (unsigned i = 0; i < 3; ++i) {
        if (path != records[i].bytes + MediaRecord_path) continue;
        *(uint16_t *)out = 0;
        __builtin_strcpy((char *)out + 2, paths[i]);
        return 0;
    }
    abort();
}
void MediaOrder_Free(void *o)
{
    if (o != &order) free(o);
}

void MediaList_InvalidateOrderCache(struct MediaList *l, uint32_t mode)
{
    void **slot = order_slot(l, mode);
    MediaOrder_Free(*slot);
    *slot = NULL;
}

static void invalidate(struct MediaList *l)
{
    MediaList_InvalidateOrderCache(l, MediaOrderMode_Database);
    MediaList_InvalidateOrderCache(l, MediaOrderMode_Shuffle);
}

int MediaList_BuildOrderIndex(struct MediaList *l, uint32_t mode)
{
    assert(locked && MediaList_IsValid(l));
    assert(mode == MediaOrderMode_Database || mode == MediaOrderMode_Shuffle);
    void **slot = order_slot(l, mode);
    if (*slot) return 0;
    if (mode == fail_mode) return -108;
    struct test_order *o = calloc(1, sizeof *o);
    *slot = o;
    struct MediaEntry *r = RV_FIELD(l, MediaList_root, struct MediaEntry *);
    unsigned count = RV_FIELD(r, MediaEntry_groups, uint32_t);
    RV_FIELD(o, MediaOrder_capacity, uint32_t) = count;
    unsigned n = 0;
    for (struct MediaEntry *e = RV_FIELD(r, MediaEntry_group_first, struct MediaEntry *); e;
         e = RV_FIELD(e, MediaEntry_next, struct MediaEntry *)) {
        unsigned index = mode == MediaOrderMode_Shuffle ?
            RV_FIELD(e, MediaEntry_song_shuffle_rank, uint32_t) : n;
        assert(index < count && !o->entries[index]);
        o->entries[index] = e;
        ++n;
    }
    assert(n == count);
    RV_FIELD(o, MediaOrder_count, uint32_t) = n;
    if (mode == hole_mode) o->entries[n - 1] = NULL;
    return 0;
}

struct MediaEntry *PlaybackList_GetEntryByIndex(void *view, uint32_t index)
{
    struct MediaList *l = RV_FIELD(view, MediaListView_list, struct MediaList *);
    unsigned mode = shuffle_mode(l) ? MediaOrderMode_Shuffle : MediaOrderMode_Database;
    struct test_order *o = *order_slot(l, mode);
    if (RV_FIELD(l, MediaList_order_flags, uint8_t) & MediaListOrderFlags_Reversed)
        index = MediaListView_GetCount(view) - 1 - index;
    return o->entries[index];
}

void MediaBrowser_AcceptAllListEntries(void *b, struct MediaList *l, uint32_t mode, uint32_t reverse)
{
    assert(locked && b == browser && mode == MediaOrderMode_Database && !reverse);
    struct test_order *o = *order_slot(l, mode);
    struct MediaEntry *r = RV_FIELD(l, MediaList_root, struct MediaEntry *);
    unsigned n = RV_FIELD(r, MediaEntry_groups, uint32_t);
    assert(o && RV_FIELD(o, MediaOrder_count, uint32_t) == n);
    struct MediaEntry *e = RV_FIELD(r, MediaEntry_group_first, struct MediaEntry *);
    for (unsigned i = 0; i < n; ++i) {
        assert(e && o->entries[i] == e);
        e = RV_FIELD(e, MediaEntry_next, struct MediaEntry *);
    }
    assert(!e);
    ++accepted;
}

int MediaPlayer_CreatePlaybackList(void *p, void *b, void **out)
{
    assert(locked && p == player && b == browser);
    memset(&replacement, 0, sizeof replacement);
    memset(&staged, 0, sizeof staged);
    RV_FIELD(&replacement, MediaList_track_data, void *) = data;
    RV_FIELD(&replacement, MediaList_root, struct MediaEntry *) = &staged;
    RV_FIELD(&replacement, MediaList_flags, uint8_t) = MediaListFlags_Unlisted;
    RV_FIELD(&staged, MediaEntry_id, uint32_t) = 800;
    *out = &replacement;
    return fail_create;
}

void MediaList_Destroy(struct MediaList *l, uint32_t flags)
{
    assert(locked && l == &replacement && !flags);
    invalidate(l);
    ++destroys;
}

void MediaPlayer_ResetPlaybackList(void *p)
{
    assert(locked && p == player && playback_list(p) == &list);
    invalidate(&list);
    RV_FIELD(p, MediaPlayer_current_track, void *) = NULL;
    ++resets;
}

void MediaList_SetRepeatMode(struct MediaList *l, uint32_t mode)
{
    assert(l == &replacement);
    RV_FIELD(l, MediaList_repeat_mode, uint16_t) = mode;
}
int MediaPlayer_IsRepeatOne(void *p)
{
    return RV_FIELD(playback_list(p), MediaList_repeat_mode, uint16_t) == 2;
}
int MediaPlayer_IsRepeatAll(void *p)
{
    return RV_FIELD(playback_list(p), MediaList_repeat_mode, uint16_t) == 1;
}
uint32_t Clock_GetMicroseconds(void) { return 73; }
void ArtworkSession_Stop(void *a) { assert(locked && a == player + MediaPlayer_artwork_session); }
int MediaPlayer_ClearPreparedTrack(void *p) { assert(locked && p == player); return 1; }
int MediaPlayer_RebuildArtwork(void *p) { assert(locked && p == player); return 1; }
void MediaList_NotifyChanged(struct MediaList *l) { assert(locked && MediaList_IsValid(l)); }
void Audio_SetPlaybackSource(void *source) { assert(locked && !source); }

static void current(unsigned at)
{
    void *item = track + MediaTrack_item;
    RV_FIELD(player, MediaPlayer_current_track, void *) = track;
    RV_FIELD(player, MediaPlayer_current_index, uint32_t) = at;
    RV_FIELD(track, TRACK_PLAYBACK_INDEX, uint32_t) = at;
    RV_FIELD(item, MediaItem_generation, uint32_t) = RV_FIELD(data, TRACK_DATA_GENERATION, uint32_t);
    void *view = player + MediaPlayer_playback_view;
    RV_FIELD(view, MediaListView_browser, void *) = browser;
    RV_FIELD(view, MediaListView_generation, uint32_t) = RV_FIELD(data, TRACK_DATA_GENERATION, uint32_t);
    struct MediaEntry *e = PlaybackList_GetEntryByIndex(view, at);
    RV_FIELD(item, MediaItem_entry, struct MediaEntry *) = e;
    RV_FIELD(item, MediaItem_record, void *) = RV_FIELD(e, MediaEntry_song_record, void *);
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

void MediaEntry_Unlink(struct MediaEntry *entry, uint32_t all)
{
    assert(locked && all && entry != RV_FIELD(track + MediaTrack_item, MediaItem_entry, struct MediaEntry *));
    struct MediaEntry *r = RV_FIELD(entry, MediaEntry_parent, struct MediaEntry *);
    struct MediaEntry *prev = RV_FIELD(entry, MediaEntry_previous, struct MediaEntry *);
    struct MediaEntry *next = RV_FIELD(entry, MediaEntry_next, struct MediaEntry *);
    RV_FIELD(prev ? prev : r, prev ? MediaEntry_next : MediaEntry_group_first, struct MediaEntry *) = next;
    RV_FIELD(next ? next : r, next ? MediaEntry_previous : MediaEntry_group_last, struct MediaEntry *) = prev;
    RV_FIELD(entry, MediaEntry_parent, struct MediaEntry *) = NULL;
    --RV_FIELD(r, MediaEntry_groups, uint32_t);
    invalidate(RV_FIELD(entry, MediaEntry_list, struct MediaList *));
}

void MediaList_LinkEntryAfterCursor(struct MediaEntry *entry, void *cursor, uint32_t all)
{
    assert(all);
    struct MediaList *l = RV_FIELD(entry, MediaEntry_list, struct MediaList *);
    struct MediaEntry **where = cursor;
    struct MediaEntry *r = RV_FIELD(l, MediaList_root, struct MediaEntry *);
    struct MediaEntry *prev = where ? where[1] : RV_FIELD(r, MediaEntry_group_last, struct MediaEntry *);
    struct MediaEntry **link = &RV_FIELD(prev ? prev : r, prev ? MediaEntry_next : MediaEntry_group_first,
                                         struct MediaEntry *);
    struct MediaEntry *next = *link;
    RV_FIELD(entry, MediaEntry_parent, struct MediaEntry *) = r;
    RV_FIELD(entry, MediaEntry_previous, struct MediaEntry *) = prev;
    RV_FIELD(entry, MediaEntry_next, struct MediaEntry *) = next;
    RV_FIELD(next ? next : r, next ? MediaEntry_previous : MediaEntry_group_last, struct MediaEntry *) = entry;
    *link = entry;
    ++RV_FIELD(r, MediaEntry_groups, uint32_t);
    invalidate(l);
}

struct MediaEntry *MediaList_AddRecordEntry(struct MediaList *l, void *record, void *cursor)
{
    assert(locked);
    if (!add_budget) return NULL;
    if (add_budget > 0) --add_budget;
    assert(allocated < sizeof extra / sizeof *extra);
    struct MediaEntry *entry = &extra[allocated++];
    RV_FIELD(entry, MediaEntry_list, struct MediaList *) = l;
    RV_FIELD(entry, MediaEntry_id, uint32_t) = 900 + allocated;
    RV_FIELD(entry, MediaEntry_song_record, void *) = record;
    MediaList_LinkEntryAfterCursor(entry, cursor, 1);
    return entry;
}

int MediaEntry_Remove(struct MediaEntry *entry)
{
    assert(locked && entry != RV_FIELD(track + MediaTrack_item, MediaItem_entry, struct MediaEntry *));
    if (RV_FIELD(entry, MediaEntry_parent, struct MediaEntry *))
        MediaEntry_Unlink(entry, 1);
    RV_FIELD(entry, MediaEntry_id, uint32_t) = 0;
    ++removed;
    return 0;
}

static void mount(void)
{
    player_open(NULL, NULL);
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

static void setup_queue(unsigned count)
{
    invalidate(&list);
    memset(&list, 0, sizeof list);
    memset(&root, 0, sizeof root);
    RV_FIELD(data, TrackData_record_count, uint32_t) = 3;
    RV_FIELD(player + MediaPlayer_playback_view, MediaListView_list, struct MediaList *) = &list;
    RV_FIELD(&list, MediaList_track_data, void *) = data;
    RV_FIELD(&list, MediaList_root, struct MediaEntry *) = &root;
    RV_FIELD(&list, MediaList_flags, uint8_t) = MediaListFlags_Unlisted;
    RV_FIELD(&root, MediaEntry_id, uint32_t) = 100;
    for (unsigned i = 0; i < count; ++i) {
        struct MediaEntry *entry = order.entries[i] = &entries[i];
        RV_FIELD(entry, MediaEntry_list, struct MediaList *) = &list;
        RV_FIELD(entry, MediaEntry_id, uint32_t) = 101 + i;
        RV_FIELD(entry, MediaEntry_song_record, void *) = &records[(i / 2) % 3];
        MediaList_LinkEntryAfterCursor(entry, NULL, 1);
    }
    *order_slot(&list, MediaOrderMode_Database) = &order;
    RV_FIELD(&order, MediaOrder_count, uint32_t) = count;
    RV_FIELD(&order, MediaOrder_capacity, uint32_t) = count;
    current(0);
    mount();
}

static struct MediaEntry *entry_at(unsigned at)
{
    void *p = rv_player_lock();
    assert(!MediaList_BuildOrderIndex(&list, MediaOrderMode_Database));
    struct MediaEntry *entry = PlaybackList_GetEntryByIndex(player + MediaPlayer_playback_view, at);
    rv_player_unlock(p);
    return entry;
}

static void test_transport(void)
{
    typedef uint32_t (*value_fn)(const void *);
    typedef uint32_t (*level_fn)(void *);
    RV_FIELD(track + MediaTrack_item, 0, void *) = item_methods;
    RV_FIELD(item_methods, MediaItem_duration_method, value_fn) = duration;
    RV_FIELD(volume, 0, void *) = volume_methods;
    RV_FIELD(volume_methods, Volume_ceiling_method, level_fn) = get_ceiling;
    RV_FIELD(volume, Volume_limit, uint32_t) = 222;
    RV_FIELD(volume, Volume_current, uint32_t) = 168;
    assert(player_volume(1) && RV_FIELD(volume, Volume_current, uint32_t) == 168);
    ceiling = 168; /* recommended EU limit */
    assert(!player_volume(1) && RV_FIELD(volume, Volume_current, uint32_t) == 168);
    ceiling = 222;
    RV_FIELD(volume, Volume_limit, uint32_t) = 120;
    assert(!player_volume(2) && RV_FIELD(volume, Volume_current, uint32_t) == 120);
    volume_flags = ZERO_LIMIT;
    assert(!player_volume(64) && !RV_FIELD(volume, Volume_current, uint32_t));
    volume_flags = 0;
    warned = 1;
    RV_FIELD(volume, Volume_limit, uint32_t) = 222;
    assert(!player_volume(64) && RV_FIELD(volume, Volume_current, uint32_t) == 222);

    setup_queue(6);
    ui_playback_t playback = {0};
    ui_status_t status = {0};
    assert(player_sync(&playback, &status) && playback.elapsed_sec == 12);
    assert(player_elapsed_ms() == 12345 && playback.track_index == 0);
    assert(!player_track_shared(0));
    RV_FIELD(&records[0], MediaRecord_path_mode, uint8_t) = RenewSharedLosslessPathMode;
    assert(player_track_shared(0) && !player_track_shared(1));
    assert(!player_seek_to(0, 12500) && !sought);
    ready = 1;
    assert(!player_seek_to(1, 12500) && !sought);
    assert(!player_seek_serial());
    assert(player_seek_to(0, 12500) && sought == 12500);
    assert(player_seek_to(0, 60000) && sought == 59999);
    assert(player_seek(-5) && sought == 7345);
    current(2);
    assert(!player_seek_to(0, 777) && sought == 7345);
    assert(player_seek_serial() == 3);
    player_close();
}

static void test_polling(void)
{
    setup_queue(LONG_QUEUE);
    const uint16_t *rows;
    unsigned n, at;
    assert(player_queue_read(&rows, &n, &at) == 1 && n == LONG_QUEUE);
    struct MediaEntry *last = order.entries[n - 1];
    RV_FIELD(last, MediaEntry_song_record, void *) = &records[2];
    assert(!player_queue_read(&rows, &n, &at));
    /* A row outside this poll's window changed. Even an action on another
     * row must not operate on a mixed old/new snapshot. */
    assert(!player_queue_remove(1));
    assert(player_queue_read(&rows, &n, &at) == 1 && rows[n - 1] == 2);
    RV_FIELD(last, MediaEntry_song_record, void *) = &records[1];
    assert(player_queue_capture(&rows, &n, &at) == 1 && rows[n - 1] == 1);
    RV_FIELD(last, MediaEntry_song_record, void *) = &records[0];
    assert(!player_queue_read(&rows, &n, &at));
    assert(player_queue_read(&rows, &n, &at) == 1 && rows[n - 1] == 0);
    player_close();
}

static void test_replacement(void)
{
    setup_queue(6);
    const uint16_t *rows;
    unsigned n, at, shuffle, repeat;
    const uint16_t pair[] = {2, 0};
    /* Reverse shuffled playback: 3,0,5,2,1,4. The retained prefix and
     * removed tail are both non-contiguous in physical order. */
    const unsigned ranks[] = {4, 1, 2, 5, 0, 3};
    for (unsigned i = 0; i < 6; ++i)
        RV_FIELD(&entries[i], MediaEntry_song_shuffle_rank, uint32_t) = ranks[i];
    RV_FIELD(&list, MediaList_flags, uint8_t) |= MediaListFlags_Shuffled | MediaListFlags_ShuffleAlbums;
    RV_FIELD(&list, MediaList_order_flags, uint8_t) = MediaListOrderFlags_Reversed;
    RV_FIELD(&list, MediaList_repeat_mode, uint16_t) = 1;
    void *p = rv_player_lock();
    assert(!MediaList_BuildOrderIndex(&list, MediaOrderMode_Shuffle));
    current(1);
    rv_player_unlock(p);
    assert(player_active_modes(&shuffle, &repeat) && shuffle == 2 && repeat == 2);
    assert(player_queue_read(&rows, &n, &at) == 1 && n == 6 && at == 1);
    assert(reserve_once(1));
    mark_once(&entries[2]);

    fail_create = 1;
    assert(!player_start_shuffled(pair, 0, 2, 1, 1));
    fail_create = 0;
    add_budget = 1;
    assert(!player_start_shuffled(pair, 0, 2, 1, 1));
    add_budget = -1;
    fail_mode = MediaOrderMode_Database;
    assert(!player_start_shuffled(pair, 0, 2, 1, 1));
    fail_mode = 0;
    assert(!player_restore((uint16_t[]){2, 99}, 2, 0));
    hole_mode = MediaOrderMode_Database;
    assert(!player_restore(pair, 2, 1));
    hole_mode = 0;
    assert(destroys == 5 && !resets && !accepted);
    assert(state.shuffle == 2 && state.repeat == 2 && playback_list(player) == &list);
    assert(tick && !player_queue_capture(&rows, &n, &at) && n == 6 && at == 1);

    /* All failures must restore both native orders and the exact old tail. */
    add_budget = 1;
    assert(!player_insert(pair, 0, 2, PLAYER_REPLACE, 1));
    add_budget = -1;
    fail_mode = MediaOrderMode_Database;
    assert(!player_insert(pair, 0, 2, PLAYER_REPLACE, 1));
    fail_mode = MediaOrderMode_Shuffle;
    assert(!player_insert(pair, 0, 2, PLAYER_REPLACE, 1));
    fail_mode = 0;
    hole_mode = MediaOrderMode_Database;
    assert(!player_insert(pair, 0, 2, PLAYER_REPLACE, 1));
    hole_mode = 0;
    assert(!accepted && !player_queue_capture(&rows, &n, &at));
    assert(player_queue_keep(3) && !tick && !player_queue_keep(3));
    assert(player_insert(pair, 0, 2, PLAYER_REPLACE, 1));
    assert(accepted == 1 && player_queue_capture(&rows, &n, &at) == 1 && n == 4 && at == 1);
    assert(rows[0] == 1 && rows[1] == 0 && rows[2] == 2 && rows[3] == 0);
    assert(!player_queue_keep(1) && player_queue_keep(3) && tick);
    assert(player_queue_keep(2) && !tick);

    assert(player_restore((uint16_t[]){1, 2, 1}, 3, 2));
    assert(resets == 1 && accepted == 2 && playback_list(player) == &replacement);
    assert(player_active_modes(&shuffle, &repeat) && shuffle == 0 && repeat == 2);
    assert(player_queue_read(&rows, &n, &at) == 1 && n == 3 && at == 2);
    assert(rows[0] == 1 && rows[1] == 2 && rows[2] == 1);
    invalidate(&replacement);
    player_close();
}

int main(void)
{
    RV_FIELD(app, App_browser, void *) = browser;
    RV_FIELD(browser, MediaBrowser_track_data, void *) = data;
    RV_FIELD(data, TRACK_DATA_GENERATION, uint32_t) = 17;
    setup_queue(6);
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
    assert(removed == 3 && !tick && entry_at(0) == &entries[0]);
    assert(entry_at(1) == &entries[4] && RV_FIELD(track, TRACK_PLAYBACK_INDEX, uint32_t) == 1);
    mount();
    assert(player_queue_read(&rows, &count, &at) == 1 && count == 3 && at == 1);
    assert(reserve_once(1));
    mark_once(entry_at(1));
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
    mark_once(entry_at(1));
    transition(0);
    RV_FIELD(entry_at(1), MediaEntry_song_record, void *) = &records[1];
    tick(NULL); /* recycled ID with a different record cannot be removed */
    assert(!tick && removed == 4);
    assert(reserve_once(1));
    mark_once(entry_at(1));
    player_close();
    player_unload();
    assert(!tick && !locked);
    test_transport();
    test_polling();
    test_replacement();
    setup_queue(6);
    /* Remap native order (podcast, song, book) and opposite raw RDB order
     * to the UI's music prefix, then book, then podcast. */
    const char books[] = "/Podcasts/Show.mp3\0/Audiobooks/Book.m4b";
    const struct rdb music = {
        .track_count = 1, .tracks = (struct rdb_track[]){{0}}, .album_tracks = (uint32_t[]){0},
        .string_pool = "/Music/Song.mp3", .string_pool_size = sizeof "/Music/Song.mp3"
    }, speech = {
        .track_count = 2, .tracks = (struct rdb_track[]){{0}, {.path_off = sizeof "/Podcasts/Show.mp3"}},
        .album_tracks = (uint32_t[]){1, 0}, .string_pool = books, .string_pool_size = sizeof books
    };
    RV_FIELD(data, TrackData_records, void *) = &records[2];
    RV_FIELD(&records[2], MediaRecord_next, void *) = &records[0];
    RV_FIELD(&records[0], MediaRecord_next, void *) = &records[1];
    RV_FIELD(&records[1], MediaRecord_media_kind, uint32_t) = MediaKind_Audiobook;
    RV_FIELD(&records[2], MediaRecord_media_kind, uint32_t) = MediaKind_Podcast;
    player_open(&music, &speech);
    state.shuffle = 2;
    state.repeat = 1;
    assert(player_start_spoken((uint16_t[]){1, 2}, 2, 0));
    assert(!shuffle_mode(&replacement) && !repeat_mode(player));
    assert(state.shuffle == 2 && state.repeat == 1);
    assert(player_queue_read(&rows, &count, &at) == 1 && count == 2 && !at);
    assert(rows[0] == 1 && rows[1] == 2);
    unsigned shuffle, repeat;
    assert(!player_active_modes(&shuffle, &repeat));
    assert(RV_FIELD(track + MediaTrack_item, MediaItem_record, void *) == &records[1]);
    assert(player_queue_play(1));
    assert(RV_FIELD(track + MediaTrack_item, MediaItem_record, void *) == &records[2]);
    assert(!player_active_modes(&shuffle, &repeat));
    invalidate(&replacement);
    player_close();
    assert(!tick && !locked);
    return 0;
}
