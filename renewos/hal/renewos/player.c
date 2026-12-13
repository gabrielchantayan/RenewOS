/* SPDX-License-Identifier: GPL-3.0-only */
#include "player.h"
#include "renew_db.h"
#include "rv_libc.h"
#include "rv_media.h"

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

static struct {
    const struct rdb *db;
    unsigned count, shuffle, repeat;
    void *owner;
    uint32_t generation, native_count;
    void **records; /* non-owning, indexed like the UI's tracks */
    uint16_t *reverse;
    unsigned mask;
} state;

/* Native entry IDs, not record identities: duplicates are distinct and the
 * entry pool can immediately recycle an address. No list or entry pointers
 * survive unlocking the player. */
static struct {
    uint32_t root, last_insert, playing;
    unsigned playing_row;
    uint32_t *once;
    unsigned used, mask;
} queue;

static void forget_queue(void)
{
    if (queue.once)
        rv_free(g_self, queue.once);
    memset(&queue, 0, sizeof queue);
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
    forget_queue();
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
    while (queue.once[slot] && queue.once[slot] != id)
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
    uint32_t *slots = rv_alloc(g_self, capacity * sizeof *slots);
    if (!slots)
        return 0;
    uint32_t *old = queue.once;
    unsigned mask = queue.mask;
    queue.once = slots;
    queue.mask = capacity - 1;
    if (old) {
        for (unsigned i = 0; i <= mask; ++i)
            if (old[i])
                slots[once_slot(old[i])] = old[i];
        rv_free(g_self, old);
    }
    return 1;
}

static void mark_once(struct MediaEntry *entry)
{
    uint32_t id = entry_id(entry);
    queue.once[once_slot(id)] = id;
    ++queue.used;
}

static void forget_entry(uint32_t id)
{
    if (queue.last_insert == id)
        queue.last_insert = 0;
    if (!queue.used)
        return;
    unsigned slot = once_slot(id);
    if (!queue.once[slot])
        return;
    if (!--queue.used) {
        rv_free(g_self, queue.once);
        queue.once = NULL;
        queue.mask = 0;
        return;
    }
    queue.once[slot] = 0;
    /* Close the probe chain left by the deletion. */
    for (slot = (slot + 1) & queue.mask; queue.once[slot]; slot = (slot + 1) & queue.mask) {
        uint32_t moved = queue.once[slot];
        queue.once[slot] = 0;
        queue.once[once_slot(moved)] = moved;
    }
}

static int editable(struct MediaList *list)
{
    if (!list || RV_FIELD(list, MediaList_track_data, void *) != state.owner ||
        !(RV_FIELD(list, MediaList_flags, uint8_t) & MediaListFlags_Unlisted) ||
        (RV_FIELD(list, MediaList_order_flags, uint8_t) &
         (MediaListOrderFlags_Restricted | UNIQUE_RECORDS)))
        return 0;
    struct MediaEntry *root = RV_FIELD(list, MediaList_root, struct MediaEntry *);
    return root && !RV_FIELD(root, ROOT_GROUP_COUNT, uint16_t);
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
    queue.root = entry_id(RV_FIELD(list, MediaList_root, struct MediaEntry *));
    queue.playing = entry_id(chosen);
    queue.playing_row = start;
    return MediaPlayer_PlayIndex(player, start, 0, 0, 0);
}

static int start_locked(void *player, const uint16_t *order, unsigned first, unsigned count,
                        unsigned selected, int queue_only)
{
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
    if (selected >= count || count > UINT16_MAX || first > UINT32_MAX - count ||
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

static int load_queue(void *player, struct live_queue *q)
{
    void *track = RV_FIELD(player, MediaPlayer_current_track, void *);
    struct MediaList *list = playback_list(player);
    q->list = list;
    q->current = UINT32_MAX;
    q->count = 0;
    if (!list) {
        if (!track)
            forget_queue();
        return !track;
    }
    if (!editable(list))
        return 0;
    q->root = RV_FIELD(list, MediaList_root, struct MediaEntry *);
    uint32_t root = entry_id(q->root);
    if (queue.root != root) {
        forget_queue();
        queue.root = root;
    }
    /* The payload widens the track count at +0x2c. UI rows are 16-bit. */
    q->count = RV_FIELD(q->root, MediaEntry_groups, uint32_t);
    if (!q->count)
        return !track;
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
        if (q->current >= q->count || row(q, q->current) !=
            RV_FIELD(track, MediaTrack_item + MediaItem_entry, struct MediaEntry *))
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
    if (index >= q->count || index == q->current)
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

/* On a transition, remove the old occurrence only after OSOS has saved its
 * position and let go of it. Repeated songs and paused tracks keep their ID.
 * Shuffle (including native reshuffle on wrap) can move the old row. */
static int sync_queue(void *player)
{
    struct live_queue q;
    if (!queue.used || !load_queue(player, &q))
        return 0;
    uint32_t id = q.current == UINT32_MAX ? 0 : entry_id(row(&q, q.current));
    unsigned old = queue.playing_row;
    int removed = 0;
    if (id != queue.playing && queue.playing && queue.once[once_slot(queue.playing)]) {
        if (old >= q.count || entry_id(row(&q, old)) != queue.playing) {
            for (old = 0; old < q.count && entry_id(row(&q, old)) != queue.playing; ++old)
                ;
        }
        if (old < q.count) {
            removed = remove_row(player, &q, old);
            if (!removed)
                return 0;
        } else {
            forget_entry(queue.playing);
        }
    }
    queue.playing = id;
    queue.playing_row = q.current - (removed && old < q.current && id);
    return removed;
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
    if (!count || count > UINT16_MAX || first > UINT32_MAX - count ||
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
    int ok = load_queue(player, &q);
    if (ok && !q.count) {
        ok = start_locked(player, order, first, count, selected, queue_only);
        if (ok && where != PLAYER_SHUFFLED && load_queue(player, &q) && q.count)
            queue.last_insert = entry_id(row(&q, q.count - 1));
    } else if (ok) {
        ok = insert_locked(player, &q, order, first, count, added, where, queue_only);
        if (ok && queue_only)
            sync_queue(player);
    }
    rv_player_unlock(player);
    return ok;
}

int player_queue_read(uint16_t *out, unsigned capacity, unsigned *current)
{
    if (current)
        *current = UINT32_MAX;
    if ((capacity && !out) || (state.count && !index_records()))
        return -1;
    void *player = rv_player_lock();
    sync_queue(player);
    struct live_queue q;
    int count = -1;
    if (load_queue(player, &q)) {
        count = (int)q.count;
        if (current)
            *current = q.current;
        for (unsigned i = 0; i < capacity && i < q.count; ++i) {
            void *record = RV_FIELD(row(&q, i), MediaEntry_song_record, void *);
            int index = track_index(record);
            if (index < 0) {
                count = -1;
                break;
            }
            out[i] = (uint16_t)index;
        }
    }
    rv_player_unlock(player);
    return count;
}

int player_queue_play(unsigned index)
{
    void *player = rv_player_lock();
    struct live_queue q;
    int ok = !sync_queue(player) && load_queue(player, &q) && index < q.count &&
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
    int ok = !sync_queue(player) && load_queue(player, &q) && remove_row(player, &q, index);
    rv_player_unlock(player);
    return ok;
}

RV_ARM void player_step(int delta)
{
    /* Native track steps handle pause, repeat, skip accounting, and the
     * Classic three-second previous/restart rule. They take the mutex. */
    typedef int (*step)(void *, uint32_t);
    if (delta) {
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
    MediaPlayer_TogglePlayback(MediaPlayer_GetInstance());
}

int player_seek(int seconds_delta)
{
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

void player_volume(int steps)
{
    void *volume = Volume_Get();
    int limit = (int)volume_ceiling(volume);
    int level = (int)RV_FIELD(volume, Volume_current, uint32_t);
    /* Four native units per wheel step. Volume_Apply enforces the user's
     * limit and warning policy and persists the adjusted output level. */
    int next = rv_clamp(level + rv_clamp(steps, -limit, limit) * 4, 0, limit);
    if (next != level)
        Volume_Apply(volume, (uint32_t)next, 1);
}

int player_sync(ui_playback_t *playback, ui_status_t *status)
{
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
    void *volume = Volume_Get();
    unsigned limit = volume_ceiling(volume);
    unsigned level = RV_FIELD(volume, Volume_current, uint32_t);
    unsigned pct = level >= limit ? 100u : (level * 100u + limit / 2) / limit;
    int changed = playback->track_index != index || playback->elapsed_sec != elapsed ||
                  playback->volume_pct != pct || status->is_playing != playing;
    playback->track_index = index;
    playback->elapsed_sec = elapsed;
    playback->volume_pct = (uint8_t)pct;
    status->is_playing = (uint8_t)playing;
    return changed || removed;
}
