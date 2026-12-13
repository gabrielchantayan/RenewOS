/* SPDX-License-Identifier: GPL-3.0-only */
#include "player.h"
#include "prefs.h"
#include "volume.h"
#include "rv_audio.h"
#include "renew_db.h"
#include "rv_libc.h"
#include "rv_media.h"
#include "../../../payload/usb_mode.h"

extern rv_extension_handle g_self;

/* OSOS 2.0.5: MediaItem_IsValid compares this TrackData word with the
 * item's generation. The remaining offsets are MediaPlayer_vtable slots. */
enum {
    TRACK_DATA_GENERATION = 0x18,
    TRACK_PLAYBACK_INDEX = 0x1c, /* MediaTrack ctor 0x08173c10, setter 0x0816eb60 */
    ROOT_GROUP_COUNT = 0x1e,     /* payload/trackcount.c */
    UNIQUE_RECORDS = 0x10,       /* MediaList_AddRecordEntry, 0x0803118c */
    SET_REPEAT = 0x68,   /* 0x08173008 */
    SET_SHUFFLE = 0x78,  /* 0x0816ea74 */
    NEXT = 0x108,        /* 0x08171dd8 */
    PREVIOUS = 0x10c,    /* 0x081720a4 */
    STEP_TRACK = 3,
};

struct playback_session {
    uintptr_t owner, list; /* identity tokens only, never dereferenced */
    uint32_t generation, root;
};

static int same_session(struct playback_session a, struct playback_session b)
{
    return a.owner == b.owner && a.list == b.list &&
           a.generation == b.generation && a.root == b.root;
}

static struct {
    const struct rdb *db;
    unsigned count, shuffle, repeat;
    void *owner;
    uint32_t generation, native_count;
    void **records; /* non-owning, indexed like the UI's tracks */
    uint16_t *reverse;
    unsigned mask;
    struct playback_session snapshot;
    uint32_t *ids; /* followed by capacity uint16_t UI indices */
    unsigned capacity, rows, current;
} state;

/* Native entry IDs, not record identities: duplicates are distinct and the
 * entry pool can immediately recycle an address. No list or entry pointers
 * survive unlocking the player. */
struct occurrence {
    uint32_t id;
    uintptr_t record;
    unsigned departed; /* row hint + 1, or zero until native stop */
};

static struct {
    struct playback_session session;
    uint32_t last_insert, playing;
    unsigned playing_row;
    struct occurrence *once;
    unsigned used, mask, pending;
    struct rv_timer *timer;
} queue;

static void queue_tick(void *arg);

static void release_once(void)
{
    rv_timer_cancel(g_self, &queue.timer);
    if (queue.once)
        rv_free(g_self, queue.once);
    queue.once = NULL;
    queue.used = queue.mask = queue.pending = queue.playing = 0;
}

static void forget_queue(void)
{
    release_once();
    queue.session = (struct playback_session){0};
    queue.last_insert = 0;
}

void player_unload(void)
{
    if (queue.once) {
        void *player = rv_player_lock();
        forget_queue();
        rv_player_unlock(player);
    }
}

static void *music_browser(void)
{
    return App ? RV_FIELD(App, App_browser, void *) : NULL;
}

void *player_track_data(void)
{
    void *browser = music_browser();
    void *data = browser ? RV_FIELD(browser, MediaBrowser_track_data, void *) : NULL;
    return TrackData_IsValid(data) ? data : NULL;
}

int player_path(const void *record, char out[258])
{
    struct {
        uint16_t volume;
        char text[258];
    } path;
    /* The payload expands RenewShared[Lossless]PathMode's compact key here.
     * Apple's compact paths instead expand to iPod_Control\Music\... . */
    if (!record || LegacyMediaPath_Expand((const uint8_t *)record + MediaRecord_path, &path) ||
        path.volume || !path.text[0])
        return 0;
    unsigned n = 0;
    if (path.text[0] != '/' && path.text[0] != '\\' && path.text[0] != ':')
        out[n++] = '/';
    for (const char *p = path.text; *p; ++p) {
        if (n == sizeof path.text - 1)
            return 0;
        out[n++] = *p == '\\' || *p == ':' ? '/' : *p;
    }
    out[n] = 0;
    return 1;
}

void player_close(void)
{
    if (state.ids)
        rv_free(g_self, state.ids);
    if (state.reverse)
        rv_free(g_self, state.reverse);
    if (state.records)
        rv_free(g_self, state.records);
    memset(&state, 0, sizeof state);
}

void player_open(const struct rdb *db)
{
    player_close();
    state.db = db;
    if (db)
        state.count = db->track_count < UINT16_MAX ? db->track_count : UINT16_MAX;
}

static const char *track_path(unsigned index)
{
    const struct rdb *db = state.db;
    return rdb_str(db, db->tracks[db->album_tracks[index]].path_off);
}

static unsigned path_hash(const char *path)
{
    uint32_t hash = 2166136261u;
    while (*path)
        hash = (hash ^ (uint8_t)*path++) * 16777619u;
    return hash;
}

static unsigned hash_word(uint32_t word)
{
    word *= 2654435761u;
    return word ^ (word >> 16);
}

static unsigned record_slot(const void *record)
{
    unsigned slot = hash_word((uintptr_t)record) & state.mask;
    while (state.reverse[slot] && state.records[state.reverse[slot] - 1] != record)
        slot = (slot + 1) & state.mask;
    return slot;
}

static int track_index(const void *record)
{
    return (int)state.reverse[record_slot(record)] - 1;
}

/* Join once per library, lazily and outside the player mutex. The hash
 * table stores UI index + 1 (zero = empty). Compare complete paths, never
 * titles or track numbers; neither import order nor Apple DBIDs are RDB IDs. */
static int index_records(void)
{
    void *owner = player_track_data();
    if (!owner || !state.count)
        return 0;
    uint32_t generation = RV_FIELD(owner, TRACK_DATA_GENERATION, uint32_t);
    uint32_t count = RV_FIELD(owner, TrackData_record_count, uint32_t);
    if (state.records && owner == state.owner && generation == state.generation &&
        count == state.native_count)
        return 1;

    unsigned capacity = 1;
    while (capacity < state.count * 2u)
        capacity *= 2u;
    if (!state.reverse)
        state.reverse = rv_alloc(g_self, capacity * sizeof *state.reverse);
    else
        memset(state.reverse, 0, capacity * sizeof *state.reverse);
    if (!state.reverse)
        return 0;
    uint16_t *slots = state.reverse;
    if (state.records)
        memset(state.records, 0, state.count * sizeof *state.records);
    else
        state.records = rv_alloc(g_self, state.count * sizeof *state.records);
    if (!state.records) {
        rv_free(g_self, slots);
        state.reverse = NULL;
        return 0;
    }

    unsigned mask = capacity - 1;
    for (unsigned i = 0; i < state.count; ++i) {
        unsigned slot = path_hash(track_path(i)) & mask;
        while (slots[slot])
            slot = (slot + 1) & mask;
        slots[slot] = (uint16_t)(i + 1);
    }
    for (void *record = RV_FIELD(owner, TrackData_records, void *); record;
         record = RV_FIELD(record, MediaRecord_next, void *)) {
        char path[258];
        if (!player_path(record, path))
            continue;
        unsigned slot = path_hash(path) & mask;
        while (slots[slot]) {
            unsigned i = slots[slot] - 1;
            if (!strcmp(path, track_path(i))) {
                state.records[i] = record;
                break;
            }
            slot = (slot + 1) & mask;
        }
    }
    /* Re-key the same space by native record. Queue snapshots are linear,
     * and a track change no longer scans the library under UI load. */
    memset(slots, 0, capacity * sizeof *slots);
    state.mask = mask;
    for (unsigned i = 0; i < state.count; ++i)
        if (state.records[i])
            slots[record_slot(state.records[i])] = (uint16_t)(i + 1);
    state.owner = owner;
    state.generation = generation;
    state.native_count = count;
    return 1;
}

static uint32_t date_added(unsigned track)
{
    void *record = state.records[track];
    return record ? RV_FIELD(record, MediaRecord_date_added, uint32_t) : 0;
}

player_date_fn player_dates(void)
{
    return index_records() ? date_added : NULL;
}

static struct MediaList *playback_list(void *player)
{
    void *view = (uint8_t *)player + MediaPlayer_playback_view;
    return MediaListView_IsValid(view) ? RV_FIELD(view, MediaListView_list, struct MediaList *) : NULL;
}

/* Use the player's setters for a running queue. They remap the current
 * MediaTrack index and notify the audio source as well as changing the list. */
static RV_ARM void set_mode(void *player, unsigned slot, unsigned mode)
{
    typedef void (*setter)(void *, uint32_t);
    RV_METHOD(player, slot, setter)(player, mode);
}

void player_modes(unsigned shuffle, unsigned repeat)
{
    state.shuffle = shuffle;
    state.repeat = repeat;
    if (!cfw_disk_idle())
        return;
    void *player = rv_player_lock();
    struct MediaList *list = playback_list(player);
    if (list && RV_FIELD(player, MediaPlayer_current_track, void *)) {
        unsigned flags = RV_FIELD(list, MediaList_flags, uint8_t);
        unsigned old_shuffle = !(flags & MediaListFlags_Shuffled) ? 0 :
                               (flags & MediaListFlags_ShuffleAlbums) ? 2 : 1;
        unsigned old_repeat = MediaPlayer_IsRepeatOne(player) ? 1 :
                              MediaPlayer_IsRepeatAll(player) ? 2 : 0;
        if (old_shuffle != shuffle || old_repeat != repeat)
            MediaPlayer_ClearPreparedTrack(player);
        if (old_repeat != repeat)
            set_mode(player, SET_REPEAT, repeat);
        if (old_shuffle != shuffle) {
            queue.last_insert = 0;
            ArtworkSession_Stop((uint8_t *)player + MediaPlayer_artwork_session);
            /* OSOS rebuilds ranks only when the shuffle-enabled bit changes. */
            if (old_shuffle)
                set_mode(player, SET_SHUFFLE, 0);
            if (shuffle)
                set_mode(player, SET_SHUFFLE, shuffle);
            MediaPlayer_RebuildArtwork(player);
        }
    }
    rv_player_unlock(player);
}

static uint32_t entry_id(struct MediaEntry *entry)
{
    return RV_FIELD(entry, MediaEntry_id, uint32_t);
}

/* A sparse set only for one-shot entries. Reserve the whole batch before
 * touching the list. Zero is invalid (MediaEntry_Remove, 0x080567a8). */
static unsigned once_slot(uint32_t id)
{
    unsigned slot = hash_word(id) & queue.mask;
    while (queue.once[slot].id && queue.once[slot].id != id)
        slot = (slot + 1) & queue.mask;
    return slot;
}

static int reserve_once(unsigned extra)
{
    unsigned needed = (queue.used + extra) * 2;
    if (needed <= queue.mask + 1)
        return 1;
    unsigned capacity = 16;
    while (capacity < needed)
        capacity *= 2;
    struct occurrence *slots = rv_alloc(g_self, capacity * sizeof *slots);
    if (!slots)
        return 0;
    if (!queue.timer) {
        queue.timer = rv_timer_start(g_self, 200, 1, queue_tick, NULL);
        if (!queue.timer) {
            rv_free(g_self, slots);
            return 0;
        }
    }
    struct occurrence *old = queue.once;
    unsigned mask = queue.mask;
    queue.once = slots;
    queue.mask = capacity - 1;
    if (old) {
        for (unsigned i = 0; i <= mask; ++i)
            if (old[i].id)
                slots[once_slot(old[i].id)] = old[i];
        rv_free(g_self, old);
    }
    return 1;
}

static void mark_once(struct MediaEntry *entry)
{
    uint32_t id = entry_id(entry);
    queue.once[once_slot(id)] = (struct occurrence){
        id, (uintptr_t)RV_FIELD(entry, MediaEntry_song_record, void *), 0
    };
    ++queue.used;
}

static void forget_entry(uint32_t id)
{
    if (queue.last_insert == id)
        queue.last_insert = 0;
    if (!queue.used)
        return;
    unsigned slot = once_slot(id);
    if (!queue.once[slot].id)
        return;
    if (!--queue.used) {
        release_once();
        return;
    }
    if (queue.once[slot].departed)
        --queue.pending;
    queue.once[slot].id = 0;
    /* Close the probe chain left by the deletion. */
    for (slot = (slot + 1) & queue.mask; queue.once[slot].id; slot = (slot + 1) & queue.mask) {
        struct occurrence moved = queue.once[slot];
        queue.once[slot].id = 0;
        queue.once[once_slot(moved.id)] = moved;
    }
}

static int mapped_library(void)
{
    void *owner = player_track_data();
    return state.records && owner && owner == state.owner &&
           RV_FIELD(owner, TRACK_DATA_GENERATION, uint32_t) == state.generation &&
           RV_FIELD(owner, TrackData_record_count, uint32_t) == state.native_count;
}

/* The session is native, independent of a mounted RDB. A recreated TrackData
 * may reuse both addresses and entry IDs, but not its generation. */
static int editable(struct MediaList *list)
{
    void *owner = player_track_data();
    if (!list || !owner || RV_FIELD(list, MediaList_track_data, void *) != owner ||
        !(RV_FIELD(list, MediaList_flags, uint8_t) & MediaListFlags_Unlisted) ||
        (RV_FIELD(list, MediaList_order_flags, uint8_t) &
         (MediaListOrderFlags_Restricted | UNIQUE_RECORDS)))
        return 0;
    struct MediaEntry *root = RV_FIELD(list, MediaList_root, struct MediaEntry *);
    return root && entry_id(root) && !RV_FIELD(root, ROOT_GROUP_COUNT, uint16_t);
}

static struct playback_session session_of(struct MediaList *list)
{
    void *owner = RV_FIELD(list, MediaList_track_data, void *);
    return (struct playback_session){
        (uintptr_t)owner, (uintptr_t)list, RV_FIELD(owner, TRACK_DATA_GENERATION, uint32_t),
        entry_id(RV_FIELD(list, MediaList_root, struct MediaEntry *))
    };
}

static void note_departure(uint32_t id, unsigned hint)
{
    struct occurrence *once = &queue.once[once_slot(id)];
    if (once->id && !once->departed) {
        once->departed = hint < UINT16_MAX ? hint + 1 : 1;
        ++queue.pending;
    }
}

/* Both SDK sites call MediaTrack_RecordStop(track, position_ms) under
 * the player lock. Only record the occurrence here: OSOS still holds the
 * old item. Consecutive transitions cannot overwrite each other's marks. */
uint32_t player_track_finished(void *track, uint32_t position, const void *next)
{
    if (queue.used && track) {
        const void *item = (uint8_t *)track + MediaTrack_item;
        struct MediaEntry *entry = RV_FIELD(item, MediaItem_entry, struct MediaEntry *);
        if (entry && RV_FIELD(item, MediaItem_generation, uint32_t) == queue.session.generation &&
            (uintptr_t)RV_FIELD(entry, MediaEntry_list, void *) == queue.session.list &&
            RV_FIELD(item, MediaItem_record, void *) == RV_FIELD(entry, MediaEntry_song_record, void *))
            note_departure(entry_id(entry), RV_FIELD(track, TRACK_PLAYBACK_INDEX, uint32_t));
    }
    return rv_hook_next(next, (uintptr_t)track, position, 0, 0, 0, 0);
}

/* A NULL insertion cursor appends to the native root. Each entry is owned
 * by the player's unlisted MediaList and references a TrackData record, not
 * extension storage. Omit missing neighbors from a stale RDB, never replace
 * the selected song with a different song. */
static int fill_queue(void *player, struct MediaList *list, const uint16_t *order,
                      unsigned first, unsigned count, unsigned selected, int queue_only)
{
    struct MediaEntry *chosen = NULL;
    int position = 0, start = -1;
    for (unsigned i = 0; i < count; ++i) {
        unsigned index = order ? order[first + i] : first + i;
        if (index >= state.count || !state.records[index])
            continue;
        struct MediaEntry *entry = MediaList_AddRecordEntry(list, state.records[index], NULL);
        if (!entry)
            return 0;
        if (queue_only)
            mark_once(entry);
        if (i == selected) {
            chosen = entry;
            start = position;
        }
        ++position;
    }
    MediaList_NotifyChanged(list);
    MediaBrowser_AcceptAllListEntries(music_browser(), list, MediaOrderMode_Database, 0);

    /* Like MediaPlayer_PlayBrowserSelection, identify the current entry in
     * insertion order first so native shuffle starts with this song/album. */
    RV_FIELD(player, MediaPlayer_current_index, int32_t) = start;
    if (state.shuffle) {
        MediaList_SetShuffle(list, 1, state.shuffle == 2);
        start = MediaList_GetEntryOrderIndex(chosen, MediaOrderMode_Shuffle, 0);
    }
    void *view = (uint8_t *)player + MediaPlayer_playback_view;
    if (start < 0 || PlaybackList_GetEntryByIndex(view, start) != chosen)
        return 0;
    RV_FIELD(player, MediaPlayer_current_index, int32_t) = start;
    Audio_SetPlaybackSource(RV_FIELD(player, MediaPlayer_playback_source, void *));
    queue.session = session_of(list);
    queue.playing = entry_id(chosen);
    queue.playing_row = start;
    return MediaPlayer_PlayIndex(player, start, 0, 0, 0);
}

static int start_locked(void *player, const uint16_t *order, unsigned first, unsigned count,
                        unsigned selected, int queue_only)
{
    if (!mapped_library())
        return 0;
    forget_queue();
    if (queue_only && !reserve_once(count))
        return 0;
    /* This stops the old track before disposing its list and creates the
     * new playback source. Shuffle must wait until the entries exist. */
    MediaPlayer_InitializePlaybackList(player, 0, state.repeat);
    struct MediaList *list = playback_list(player);
    if (editable(list) && fill_queue(player, list, order, first, count, selected, queue_only))
        return 1;
    if (list)
        MediaPlayer_ResetPlaybackList(player);
    forget_queue();
    return 0;
}

int player_start(const uint16_t *order, unsigned first, unsigned count, unsigned selected)
{
    if (!cfw_disk_idle() || selected >= count || count > UINT16_MAX || first > UINT32_MAX - count ||
        (!order && first + count > state.count))
        return 0;
    unsigned index = order ? order[first + selected] : first + selected;
    if (index >= state.count || !index_records() || !state.records[index])
        return 0;

    void *player = rv_player_lock();
    int started = start_locked(player, order, first, count, selected, 0);
    rv_player_unlock(player);
    return started;
}

/* Valid for one locked operation. The first native link/unlink invalidates
 * every order cache, including rows: don't index it during an edit. */
struct live_queue {
    struct MediaList *list;
    struct MediaEntry *root;
    struct MediaEntry **rows;
    unsigned count, current;
    int shuffled, reverse;
};

static struct MediaEntry *row(const struct live_queue *q, unsigned index)
{
    return q->rows[q->reverse ? q->count - 1 - index : index];
}

static int valid_row(const struct live_queue *q, unsigned index)
{
    if (index >= q->count)
        return 0;
    struct MediaEntry *entry = row(q, index);
    return entry && entry_id(entry) &&
           RV_FIELD(entry, MediaEntry_list, struct MediaList *) == q->list &&
           RV_FIELD(entry, MediaEntry_parent, struct MediaEntry *) == q->root &&
           RV_FIELD(entry, MediaEntry_song_record, void *);
}

static int load_queue(void *player, struct live_queue *q)
{
    void *track = RV_FIELD(player, MediaPlayer_current_track, void *);
    struct MediaList *list = playback_list(player);
    q->list = list;
    q->current = UINT32_MAX;
    q->count = 0;
    if (!list || !editable(list)) {
        forget_queue();
        return !track && !list;
    }
    q->root = RV_FIELD(list, MediaList_root, struct MediaEntry *);
    struct playback_session live = session_of(list);
    if (!same_session(queue.session, live)) {
        forget_queue();
        queue.session = live;
    }
    /* The payload widens the track count at +0x2c. UI rows are 16-bit. */
    q->count = RV_FIELD(q->root, MediaEntry_groups, uint32_t);
    if (!q->count) {
        forget_queue();
        return !track;
    }
    if (q->count > UINT16_MAX)
        return 0;
    q->shuffled = RV_FIELD(list, MediaList_flags, uint8_t) & MediaListFlags_Shuffled;
    q->reverse = RV_FIELD(list, MediaList_order_flags, uint8_t) & MediaListOrderFlags_Reversed;
    unsigned mode = q->shuffled ? MediaOrderMode_Shuffle : MediaOrderMode_Database;
    if (MediaList_BuildOrderIndex(list, mode))
        return 0;
    void *order = RV_FIELD(list, MediaList_order_index + 4 * mode, void *);
    if (!order || RV_FIELD(order, MediaOrder_count, uint32_t) != q->count)
        return 0;
    q->rows = (struct MediaEntry **)((uint8_t *)order + MediaOrder_entries);
    if (track) {
        q->current = RV_FIELD(player, MediaPlayer_current_index, uint32_t);
        const void *item = (uint8_t *)track + MediaTrack_item;
        if (!valid_row(q, q->current) || !rv_item_valid(item) ||
            RV_FIELD(item, MediaItem_generation, uint32_t) != live.generation ||
            row(q, q->current) != RV_FIELD(item, MediaItem_entry, struct MediaEntry *) ||
            RV_FIELD(row(q, q->current), MediaEntry_song_record, void *) !=
                RV_FIELD(item, MediaItem_record, void *))
            return 0;
    } else if (!MediaPlayer_IsStopped(player)) {
        return 0;
    }
    return 1;
}

static void begin_edit(void *player)
{
    ArtworkSession_Stop((uint8_t *)player + MediaPlayer_artwork_session);
    /* Prepared MediaItems point directly into the list we may free. */
    MediaPlayer_ClearPreparedTrack(player);
}

static void end_edit(void *player, struct MediaList *list)
{
    MediaList_NotifyChanged(list);
    Audio_SetPlaybackSource(RV_FIELD(player, MediaPlayer_playback_source, void *));
    if (RV_FIELD(player, MediaPlayer_current_track, void *))
        MediaPlayer_RebuildArtwork(player);
}

static int unlink_song(struct MediaEntry *entry)
{
    uint32_t id = entry_id(entry);
    if (MediaEntry_Remove(entry))
        return 0;
    forget_entry(id);
    return 1;
}

static int remove_row(void *player, const struct live_queue *q, unsigned index)
{
    if (index == q->current || !valid_row(q, index))
        return 0;
    struct MediaEntry *entry = row(q, index);
    begin_edit(player);
    int removed = unlink_song(entry);
    if (removed && q->current != UINT32_MAX && index < q->current) {
        void *track = RV_FIELD(player, MediaPlayer_current_track, void *);
        RV_FIELD(player, MediaPlayer_current_index, int32_t) = q->current - 1;
        RV_FIELD(track, TRACK_PLAYBACK_INDEX, int32_t) = q->current - 1;
    }
    end_edit(player, q->list);
    return removed;
}

/* The UI task drains native stop marks, even while Classic owns the screen.
 * Reload the order after each unlink: OSOS invalidates every cached row. */
static int sync_queue(void *player)
{
    struct live_queue q;
    if (!queue.used || !load_queue(player, &q))
        return 0;
    if (!queue.used) /* load_queue observed a different native session */
        return 0;
    uint32_t id = q.current == UINT32_MAX ? 0 : entry_id(row(&q, q.current));
    if (queue.playing && queue.playing != id)
        note_departure(queue.playing, queue.playing_row);

    int changed = 0;
    while (queue.pending) {
        unsigned slot = 0;
        while (!queue.once[slot].id || !queue.once[slot].departed)
            ++slot;
        struct occurrence old = queue.once[slot];
        if (old.id == id) {
            /* Repeat-one or restarting the same occurrence is not leaving it. */
            queue.once[slot].departed = 0;
            --queue.pending;
            continue;
        }
        unsigned at = old.departed - 1;
        if (!valid_row(&q, at) || entry_id(row(&q, at)) != old.id) {
            for (at = 0; at < q.count; ++at)
                if (valid_row(&q, at) && entry_id(row(&q, at)) == old.id)
                    break;
        }
        if (at == q.count ||
            (uintptr_t)RV_FIELD(row(&q, at), MediaEntry_song_record, void *) != old.record) {
            forget_entry(old.id);
            continue;
        }
        if (!remove_row(player, &q, at))
            break;
        changed = 1;
        if (!queue.used || !load_queue(player, &q))
            return changed;
    }
    queue.playing = id;
    queue.playing_row = q.current;
    return changed;
}

static void queue_tick(void *arg)
{
    (void)arg;
    if (!cfw_disk_idle())
        return;
    void *player = rv_player_lock();
    sync_queue(player);
    rv_player_unlock(player);
}

static unsigned insertion_row(const struct live_queue *q, enum player_insert where)
{
    unsigned first = q->current == UINT32_MAX ? 0 : q->current + 1;
    if (where == PLAYER_LAST)
        return q->count;
    if (where == PLAYER_SHUFFLED)
        return first + hash_word(Clock_GetMicroseconds()) % (q->count - first + 1);
    if (where == PLAYER_INSERT && queue.last_insert)
        for (unsigned i = first; i < q->count; ++i)
            if (entry_id(row(q, i)) == queue.last_insert)
                return i + 1;
    return first;
}

/* Once the whole replacement is linked, discard the original tail. Walk
 * physical links, not the now-invalid order. Shuffled ranks have a gap
 * for the new block; reverse playback visits larger ranks first. */
static void trim_tail(const struct live_queue *q, struct MediaEntry *last,
                      unsigned rank, unsigned added)
{
    unsigned step = q->reverse && !q->shuffled ? MediaEntry_previous : MediaEntry_next;
    struct MediaEntry *entry = q->shuffled ?
        RV_FIELD(q->root, MediaEntry_group_first, struct MediaEntry *) :
        RV_FIELD(last, step, struct MediaEntry *);
    while (entry) {
        struct MediaEntry *next = RV_FIELD(entry, step, struct MediaEntry *);
        unsigned r = RV_FIELD(entry, MediaEntry_song_shuffle_rank, uint32_t);
        if (!q->shuffled || (q->reverse ? r < rank : r >= rank + added))
            unlink_song(entry);
        entry = next;
    }
}

static int insert_locked(void *player, struct live_queue *q, const uint16_t *order,
                         unsigned first, unsigned count, unsigned added,
                         enum player_insert where, int queue_only)
{
    for (unsigned i = 0; i < q->count; ++i)
        if (!valid_row(q, i))
            return 0;
    unsigned at = insertion_row(q, where);
    unsigned kept = where == PLAYER_REPLACE ? at : q->count;
    if (kept + added > UINT16_MAX || (queue_only && !reserve_once(added)))
        return 0;
    unsigned rank = q->reverse ? q->count - at : at;
    struct MediaEntry *after = at ? row(q, at - 1) : NULL;
    if (q->reverse)
        after = after ? RV_FIELD(after, MediaEntry_previous, struct MediaEntry *) :
                        RV_FIELD(q->root, MediaEntry_group_last, struct MediaEntry *);
    struct MediaEntry *cursor[] = { q->root, after };
    struct MediaEntry *last = NULL;
    unsigned linked = 0;
    begin_edit(player);
    if (q->shuffled)
        for (unsigned i = 0; i < q->count; ++i)
            RV_FIELD(q->rows[i], MediaEntry_song_shuffle_rank, uint32_t) =
                i < rank ? i : i + added;

    for (unsigned i = 0; i < count; ++i) {
        unsigned index = order ? order[first + i] : first + i;
        if (index >= state.count || !state.records[index])
            continue;
        struct MediaEntry *entry = MediaList_AddRecordEntry(q->list, state.records[index], cursor);
        if (!entry)
            break;
        if (q->shuffled)
            RV_FIELD(entry, MediaEntry_song_shuffle_rank, uint32_t) =
                rank + (q->reverse ? added - 1 - linked : linked);
        if (!q->reverse)
            cursor[1] = entry;
        if (queue_only)
            mark_once(entry);
        last = entry;
        ++linked;
    }
    /* Add notifications can rebuild shuffle before we set the new rank.
     * Ensure OSOS can address the new list before committing the edit. */
    if (q->shuffled)
        MediaList_InvalidateOrderCache(q->list, MediaOrderMode_Shuffle);
    unsigned mode = q->shuffled ? MediaOrderMode_Shuffle : MediaOrderMode_Database;
    if (linked != added || MediaList_BuildOrderIndex(q->list, mode)) {
        /* Allocation failed: the old tail is still intact. No entry outside
         * the newly linked physical block belongs to this transaction. */
        unsigned undo = q->reverse ? MediaEntry_next : MediaEntry_previous;
        while (linked) {
            struct MediaEntry *prev = RV_FIELD(last, undo, struct MediaEntry *);
            unlink_song(last);
            last = prev;
            --linked;
        }
    } else {
        if (where == PLAYER_REPLACE)
            trim_tail(q, last, rank, added);
        if (where != PLAYER_SHUFFLED)
            queue.last_insert = entry_id(last);
        MediaBrowser_AcceptAllListEntries(music_browser(), q->list, MediaOrderMode_Database, 0);
    }
    end_edit(player, q->list);
    return linked == added;
}

int player_insert(const uint16_t *order, unsigned first, unsigned count,
                  enum player_insert where, int queue_only)
{
    if (!cfw_disk_idle() || !count || count > UINT16_MAX || first > UINT32_MAX - count ||
        (!order && first + count > state.count) || (unsigned)where > PLAYER_REPLACE ||
        !index_records())
        return 0;
    unsigned added = 0, selected = 0;
    for (unsigned i = 0; i < count; ++i) {
        unsigned index = order ? order[first + i] : first + i;
        if (index < state.count && state.records[index]) {
            if (!added)
                selected = i;
            ++added;
        }
    }
    if (!added)
        return 0;
    void *player = rv_player_lock();
    sync_queue(player);
    struct live_queue q;
    int ok = mapped_library() && load_queue(player, &q);
    if (ok && !q.count) {
        ok = start_locked(player, order, first, count, selected, queue_only);
        if (ok && where != PLAYER_SHUFFLED && load_queue(player, &q) && q.count)
            queue.last_insert = entry_id(row(&q, q.count - 1));
    } else if (ok) {
        ok = insert_locked(player, &q, order, first, count, added, where, queue_only);
        if (ok && queue_only)
            sync_queue(player);
        if (!queue.used && queue.once)
            release_once();
    }
    rv_player_unlock(player);
    return ok;
}

static uint16_t *snapshot_rows(void)
{
    return state.ids ? (uint16_t *)(state.ids + state.capacity) : NULL;
}

static int snapshot_matches(const struct live_queue *q)
{
    return q->count == state.rows && q->current == state.current &&
           same_session(queue.session, state.snapshot);
}

int player_queue_read(const uint16_t **rows, unsigned *count, unsigned *current)
{
    if (!cfw_disk_idle() || (state.count && !index_records())) {
        state.rows = 0;
        return -1;
    }
    void *player = rv_player_lock();
    sync_queue(player);
    struct live_queue q;
    int changed = -1;
    if (!load_queue(player, &q) || (q.count && !mapped_library()))
        goto done;
    if (q.count > state.capacity) {
        unsigned capacity = q.count;
        rv_player_unlock(player);
        uint32_t *ids = rv_alloc(g_self, capacity * (sizeof *ids + sizeof(uint16_t)));
        if (!ids) {
            state.rows = 0;
            return -1;
        }
        if (state.ids)
            rv_free(g_self, state.ids);
        state.ids = ids;
        state.capacity = capacity;
        state.rows = 0;
        player = rv_player_lock();
        if (!load_queue(player, &q) || q.count > capacity || !mapped_library())
            goto done;
    }
    uint16_t *tracks = snapshot_rows();
    changed = !snapshot_matches(&q);
    for (unsigned i = 0; i < q.count; ++i) {
        if (!valid_row(&q, i)) {
            changed = -1;
            goto done;
        }
        struct MediaEntry *entry = row(&q, i);
        void *record = RV_FIELD(entry, MediaEntry_song_record, void *);
        if (i < state.rows && state.ids[i] == entry_id(entry) && state.records[tracks[i]] == record)
            continue;
        int index = track_index(record);
        if (index < 0) {
            changed = -1;
            goto done;
        }
        changed = 1;
        state.ids[i] = entry_id(entry);
        tracks[i] = (uint16_t)index;
    }
    state.snapshot = queue.session;
    *rows = tracks;
    *count = state.rows = q.count;
    *current = state.current = q.current;
done:
    if (changed < 0)
        state.rows = 0;
    rv_player_unlock(player);
    return changed;
}

/* Recheck under the mutation lock; even an equal-sized list with identical
 * track indices may have moved, replaced or recycled this occurrence. */
static int selected_row(void *player, struct live_queue *q, unsigned index)
{
    if (!cfw_disk_idle() || sync_queue(player) || !mapped_library() || !load_queue(player, q) ||
        !snapshot_matches(q) || !valid_row(q, index))
        return 0;
    struct MediaEntry *entry = row(q, index);
    return entry_id(entry) == state.ids[index] &&
           RV_FIELD(entry, MediaEntry_song_record, void *) == state.records[snapshot_rows()[index]];
}

int player_queue_play(unsigned index)
{
    void *player = rv_player_lock();
    struct live_queue q;
    int ok = selected_row(player, &q, index) &&
             MediaPlayer_PlayIndex(player, index, 0, 0, 0);
    if (ok)
        sync_queue(player);
    rv_player_unlock(player);
    return ok;
}

int player_queue_remove(unsigned index)
{
    void *player = rv_player_lock();
    struct live_queue q;
    int ok = selected_row(player, &q, index) && remove_row(player, &q, index);
    rv_player_unlock(player);
    return ok;
}

RV_ARM void player_step(int delta)
{
    /* Native track steps handle pause, repeat, skip accounting, and the
     * Classic three-second previous/restart rule. They take the mutex. */
    typedef int (*step)(void *, uint32_t);
    if (delta && cfw_disk_idle()) {
        void *player = MediaPlayer_GetInstance();
        if (queue.used) {
            player = rv_player_lock();
            sync_queue(player);
            rv_player_unlock(player);
        }
        RV_METHOD(player, delta > 0 ? NEXT : PREVIOUS, step)(player, STEP_TRACK);
        if (queue.used) {
            player = rv_player_lock();
            sync_queue(player);
            rv_player_unlock(player);
        }
    }
}

void player_toggle(void)
{
    if (cfw_disk_idle())
        MediaPlayer_TogglePlayback(MediaPlayer_GetInstance());
}

int player_seek(int seconds_delta)
{
    if (!cfw_disk_idle())
        return 0;
    void *player = rv_player_lock();
    struct MediaTrack *track = RV_FIELD(player, MediaPlayer_current_track, struct MediaTrack *);
    int ready = track && MediaTrack_IsReady(track) && playback_list(player);
    if (ready) {
        const void *item = (uint8_t *)track + MediaTrack_item;
        uint32_t duration = rv_item_value(item, MediaItem_duration_method);
        int64_t target = MediaPlayer_GetPosition(player) + (int64_t)seconds_delta * 1000;
        if (target < 0)
            target = 0;
        if (duration && target >= duration)
            target = duration - 1;
        /* OSOS exits through Mutex_Unlock; its r0 is not a seek result. */
        MediaPlayer_Seek(player, (uint32_t)target);
    }
    rv_player_unlock(player);
    return ready;
}

static RV_ARM uint32_t volume_ceiling(void *volume)
{
    typedef uint32_t (*getter)(void *);
    return RV_METHOD(volume, Volume_ceiling_method, getter)(volume);
}

/* OSOS stores the listening level and all positive limits. The extension
 * only owns the curve and the zero cap that its native setter cannot store. */
enum { PERCEPTUAL = 1, ZERO_LIMIT = 2 };
static volatile uint8_t volume_flags;
static void *volatile volume_service;

void player_volume_settings(uint16_t key)
{
    if (key != RV_SETTING_KEY_ALL && key != KEY_VOLUME) return;
    uint8_t flags = 0;
    rv_setting_read(g_self, KEY_VOLUME, &flags, sizeof flags);
    volume_flags = flags;
}

static int save_volume_flags(uint8_t flags)
{
    return rv_setting_write(g_self, KEY_VOLUME, RV_SETTING_TYPE_BLOB,
                            &flags, sizeof flags) == RV_OK;
}

int player_volume_perceptual(void)
{
    return volume_flags & PERCEPTUAL;
}

int player_volume_toggle_curve(void)
{
    return save_volume_flags(volume_flags ^ PERCEPTUAL);
}

int player_volume_set_zero_limit(int enabled)
{
    if (!!(volume_flags & ZERO_LIMIT) == enabled) return 1;
    /* Releasing a cap must not restore a level set by an accessory while
     * muted. On a failed write keep the old cap and stay at silence. */
    Volume_Apply(Volume_Get(), 0, 1);
    if (!save_volume_flags(volume_flags ^ ZERO_LIMIT)) return 0;
    rv_setting_flush();
    return 1;
}

int player_volume_limit(void *volume)
{
    return volume_flags & ZERO_LIMIT ? 0 : (int)RV_FIELD(volume, Volume_limit, uint32_t);
}

/* After all other effects, including tails and dither. The pump reads only
 * the process-lifetime OSOS singleton's words and one published flag byte;
 * no service calls, disk access or player lock on the audio task. */
uint32_t player_volume_output(uint32_t samples, uint32_t frames, uint32_t context,
                               const void *next)
{
    void *volume = volume_service;
    uint32_t rate;
    /* A saved zero is effective even before the first UI snapshot. */
    int muted = volume_flags & ZERO_LIMIT;
    if ((muted || volume) &&
        rv_audio_stereo16((const void *)context, frames, 0, UINT32_MAX, &rate)) {
        int level = muted ? 0 : RV_FIELD(volume, Volume_current, volatile uint32_t);
        int limit = muted ? 0 : RV_FIELD(volume, Volume_limit, volatile uint32_t);
        volume_output_pcm((int16_t *)samples, frames, level, limit);
    }
    return rv_hook_next(next, samples, frames, context, 0, 0, 0);
}

void player_volume(int steps)
{
    if (!cfw_disk_idle()) return;
    void *volume = Volume_Get();
    int limit = rv_clamp(player_volume_limit(volume), 0, (int)volume_ceiling(volume));
    int level = (int)RV_FIELD(volume, Volume_current, uint32_t);
    int next = volume_step(level, steps, limit, player_volume_perceptual());
    /* Leave the native warning, persistence and exposure policy in charge. */
    if (next != level)
        Volume_Apply(volume, (uint32_t)next, 1);
}

int player_volume_percent(void)
{
    void *volume = Volume_Get();
    if (!volume_service) volume_service = volume;
    int level = rv_clamp(RV_FIELD(volume, Volume_current, uint32_t), 0,
                         player_volume_limit(volume));
    return volume_percent(level, (int)volume_ceiling(volume));
}

int player_sync(ui_playback_t *playback, ui_status_t *status)
{
    if (!cfw_disk_idle())
        return 0;
    void *player = rv_player_lock();
    int removed = sync_queue(player);
    void *track = RV_FIELD(player, MediaPlayer_current_track, void *);
    const void *record = NULL;
    uint32_t elapsed = 0;
    if (track) {
        const void *item = (uint8_t *)track + MediaTrack_item;
        if (rv_item_valid(item)) {
            record = RV_FIELD(item, MediaItem_record, const void *);
            elapsed = MediaPlayer_GetPosition(player) / 1000u;
        }
    }
    int playing = MediaPlayer_IsPlaying(player);
    rv_player_unlock(player);

    int index = record && index_records() ? track_index(record) : -1;
    unsigned pct = player_volume_percent();
    int changed = playback->track_index != index || playback->elapsed_sec != elapsed ||
                  playback->volume_pct != pct || status->is_playing != playing;
    playback->track_index = index;
    playback->elapsed_sec = elapsed;
    playback->volume_pct = (uint8_t)pct;
    status->is_playing = (uint8_t)playing;
    return changed || removed;
}
