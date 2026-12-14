/* SPDX-License-Identifier: GPL-3.0-only */

/* Album rows in a chosen order. Apple's builder leaves the rows of a browser
 * in its walk order; right after a real build this file sorts a permutation
 * of them and moves the rows into it, before any screen holds a row index.
 *
 * One pass over the list finds each row's year (the earliest of its songs),
 * in the Last Added order its newest date added, and, with Album Artists
 * running, one song to ask for the Album Artist's Sort As. A song finds its
 * row by album token through a temporary index; among the rows of one album
 * name it takes the one with its own artist key. Each sorted browser keeps
 * one jump label per row, since Apple's jump table follows the walk order. */

#include "sort.h"
#include "../album-artists/service.h"
#include "shared.h"
#include "osos-2.0.5.h"
#include "rv_api.h"
#include "rv_media.h"
#include <stddef.h>
#include <stdint.h>

/* An album row, Apple's layout. */
struct album {
    uint32_t token, artist, display_artist, artwork, tracks, flags;
};

_Static_assert(sizeof(struct album) == AlbumGroup_bytes, "AlbumGroup layout");
#define ALBUM_ONLY_FLAGS                                                               \
    (AlbumGroupFlags_Compilation | AlbumGroupFlags_PlaceholderAlbum)

struct name_view {
    const uint16_t *text;
    uint32_t units;
};

struct sorting {
    void *browser, *track_data;
    struct album *rows;
    const void **records; /* per row, a song of it, NULL before the pass finds one */
    struct name_view *artist_names,
        *album_names; /* valid while the string caches are held */
    uint16_t *years;  /* per row, 0 for none */
    uint32_t *added;  /* per row, newest date added in Last Added, 0 for none */
    const struct album_artists_service *albums;
    enum order order;
};

/* The labels of the sorted browsers, one per registry slot: per row the
 * first character of its artist, or of its name in the album name order, or
 * in a year order the year (0 for none), in the Last Added order the
 * year of the date added. */
static struct labels {
    void *browser;
    uint16_t *keys;
    uint32_t count;
    int by_year;
} labels[REGISTRY_SLOTS];

static void *zalloc(uint32_t bytes)
{
    return rv_alloc(self, bytes);
}

static void release(void *block)
{
    if (block)
        rv_free(self, block);
}

void sort_forget(void *browser)
{
    for (unsigned i = 0; i < REGISTRY_SLOTS; i++)
        if (labels[i].browser && (!browser || labels[i].browser == browser)) {
            release(labels[i].keys);
            labels[i] = (struct labels){0};
        }
}

static uint32_t row_count(void *browser, struct album **rows)
{
    *rows = RV_FIELD(browser, MediaBrowser_albums, struct album *);
    return (uint32_t)(RV_FIELD(browser, MediaBrowser_albums_end, struct album *) -
                      *rows);
}

static uint32_t artist_view(void *track_data, uint32_t token, const uint16_t **text)
{
    uint32_t bytes = 0;
    *text = NULL;
    if (!token ||
        StringCache_GetTokenView((uint8_t *)track_data + TrackData_artist_cache, token,
                                 (void **)text, &bytes))
        return 0;
    return bytes / 2;
}

/* The text a row's artist sorts by: the Album Artist's Sort As through Album
 * Artists, else the name of the row's artist, as for compilations, whose
 * songs do not name the row's artist. Cover Flow's row of unknown albums has
 * no artist and no text. */
static uint32_t read_artist_text(const struct sorting *s, uint32_t row,
                                 const uint16_t **text)
{
    const void *record = s->records[row];
    *text = NULL;
    if (!s->rows[row].artist)
        return 0;
    if (s->albums && record && !(s->rows[row].flags & ALBUM_ONLY_FLAGS))
        return s->albums->artist_sort_text(record, text);
    return artist_view(s->track_data, s->rows[row].artist, text);
}

static uint32_t artist_text(const struct sorting *s, uint32_t row,
                            const uint16_t **text)
{
    if (!s->artist_names)
        return read_artist_text(s, row, text);
    *text = s->artist_names[row].text;
    return s->artist_names[row].units;
}

static uint32_t slot_of(uint32_t token, uint32_t slots)
{
    return (token * 0x9e3779b1u) & (slots - 1);
}

/* Whether a song's row is keyed by the album alone: a compilation or the
 * placeholder album. */
static int song_album_only(const void *record)
{
    return (RV_FIELD(record, MediaRecord_flags_15, uint8_t) &
            MediaRecordFlags15_Compilation) ||
           (RV_FIELD(record, MediaRecord_flags_8f, uint8_t) &
            MediaRecordFlags8F_PlaceholderAlbum);
}

/* The row a song belongs to: among the rows of its album token and its kind
 * (album-only for a compilation or placeholder song), an album-only row or
 * the row whose artist is the song's key (0 for a song without an artist),
 * else the first of them, as for rows keyed by the album alone; 0 for a song
 * whose album has no row of its kind. The rows of a token sit in the index's
 * probe run from the token's slot, in row order. */
static uint32_t row_of(const struct sorting *s, const uint32_t *index, uint32_t slots,
                       const void *record)
{
    uint32_t album = RV_FIELD(record, MediaRecord_album, uint32_t);
    int album_only = song_album_only(record);
    uint32_t want = 0;
    int have_artist = 0;
    uint32_t first = 0;
    for (uint32_t slot = slot_of(album, slots); index[slot];
         slot = (slot + 1) & (slots - 1)) {
        const struct album *candidate = &s->rows[index[slot] - 1];
        if (candidate->token != album ||
            ((candidate->flags & ALBUM_ONLY_FLAGS) != 0) != album_only)
            continue;
        if (album_only)
            return index[slot];
        if (!first) {
            first = index[slot];
            continue;
        }
        /* Only duplicate album names need a track's Album Artist lookup. */
        if (!have_artist) {
            want = s->albums ? s->albums->album_key(record)
                             : RV_FIELD(record, MediaRecord_artist, uint32_t);
            if (s->rows[first - 1].artist == want)
                return first;
            have_artist = 1;
        }
        if (candidate->artist == want)
            return index[slot];
    }
    return first;
}

/* One pass over the list's songs: each row's earliest year, newest date
 * added and a song of it, through an index of the rows by album token with a
 * quarter of its slots free. */
static int collect(struct sorting *s, uint32_t count)
{
    /* The artist and album name orders without Album Artists read the rows
     * alone. */
    if ((s->order == ORDER_ARTIST || s->order == ORDER_ALBUM) && !s->albums)
        return 1;
    struct MediaList *list = MediaBrowser_GetCurrentList(s->browser);
    if (!list || !RV_FIELD(list, MediaList_root, void *))
        return 0;
    /* The core widens the root's track count to a word at MediaEntry_groups. */
    uint32_t tracks = RV_FIELD(RV_FIELD(list, MediaList_root, uint8_t *),
                               MediaEntry_groups, uint32_t);
    /* Under a genre, artist, composer or album filter the songs it rejects
     * would count, such as another artist's album of the same name. A filter
     * is a counted string, its count 0 when off. The other lists take every
     * song: right after Cover Flow's merged build
     * MediaBrowser_EvaluateEntryFilters rejects its songs (seen in the
     * emulator). */
    int filtered = RV_FIELD(s->browser, MediaBrowser_genre_filter, uint16_t) ||
                   RV_FIELD(s->browser, MediaBrowser_artist_filter, uint16_t) ||
                   RV_FIELD(s->browser, MediaBrowser_composer_filter, uint16_t) ||
                   RV_FIELD(s->browser, MediaBrowser_album_filter, uint16_t);
    uint32_t slots = 64;
    while (slots < count + count / 3)
        slots *= 2;
    uint32_t *index = zalloc(slots * sizeof *index);
    if (!index)
        return 0;
    for (uint32_t row = 0; row < count; row++) {
        uint32_t slot = slot_of(s->rows[row].token, slots);
        while (index[slot])
            slot = (slot + 1) & (slots - 1);
        index[slot] = row + 1;
    }
    /* The native lookup builds the album order lazily. Its synchronous
     * readers can then walk the same validated vector directly. */
    struct MediaEntry *first =
        tracks ? MediaList_GetEntryByOrderIndex(list, MediaOrderMode_Album, 0, 0)
               : NULL;
    uint8_t *order = RV_FIELD(
        list, MediaList_order_index + MediaOrderMode_Album * sizeof(void *), uint8_t *);
    struct MediaEntry **entries = NULL;
    if (order && first && RV_FIELD(order, MediaOrder_count, uint32_t) == tracks &&
        RV_FIELD(order, MediaOrder_capacity, uint32_t) >= tracks &&
        RV_FIELD(order, MediaOrder_entries, struct MediaEntry *) == first)
        entries = (struct MediaEntry **)(order + MediaOrder_entries);
    for (uint32_t i = 0; i < tracks; i++) {
        struct MediaEntry *entry =
            entries ? entries[i]
                    : MediaList_GetEntryByOrderIndex(list, MediaOrderMode_Album, 0, i);
        const void *record =
            entry ? RV_FIELD(entry, MediaEntry_song_record, const void *) : NULL;
        if (!record ||
            (filtered && !MediaBrowser_EvaluateEntryFilters(s->browser, entry, NULL)))
            continue;
        uint32_t row = row_of(s, index, slots, record);
        if (!row--)
            continue;
        if (!s->records[row])
            s->records[row] = record;
        if (s->years) {
            uint16_t year = RV_FIELD(record, MediaRecord_year, uint16_t);
            if (year && (!s->years[row] || year < s->years[row]))
                s->years[row] = year;
        }
        if (s->added) {
            uint32_t added = RV_FIELD(record, MediaRecord_date_added, uint32_t);
            if (added > s->added[row])
                s->added[row] = added;
        }
    }
    release(index);
    return 1;
}

/* ReadAlbumName copies at most 255 UTF-16 units. The cache stays pinned
 * for this sort, so comparison and jump labels can borrow the same prefix. */
static struct name_view read_album_name(const struct sorting *s, uint32_t row)
{
    static const uint16_t empty;
    void *text = NULL;
    uint32_t bytes = 0;
    uint32_t token = s->rows[row].token;
    if (!token ||
        StringCache_GetTokenView((uint8_t *)s->track_data + TrackData_album_cache,
                                 token, &text, &bytes))
        return (struct name_view){&empty, 0};
    uint32_t units = bytes / 2;
    return (struct name_view){text, units > 255 ? 255 : units};
}

static struct name_view album_name(const struct sorting *s, uint32_t row)
{
    return s->album_names ? s->album_names[row] : read_album_name(s, row);
}

static int compare_names(struct sorting *s, uint32_t a, uint32_t b)
{
    if (s->rows[a].token == s->rows[b].token)
        return 0;
    struct name_view left = album_name(s, a), right = album_name(s, b);
    return SongText_CompareUtf16(NULL, left.text, left.units, right.text, right.units);
}

static int compare_artists(struct sorting *s, uint32_t a, uint32_t b)
{
    const uint16_t *left, *right;
    uint32_t left_units = artist_text(s, a, &left);
    uint32_t right_units = artist_text(s, b, &right);
    if (left == right && left_units == right_units)
        return 0;
    /* A row without an artist goes last. */
    if (!left_units || !right_units)
        return (left_units == 0) - (right_units == 0);
    return SongText_CompareUtf16(NULL, left, left_units, right, right_units);
}

/* Years: a missing year after every year in both directions. */
static int compare_years(const struct sorting *s, uint32_t a, uint32_t b)
{
    uint32_t left = s->years[a], right = s->years[b];
    if (left == right)
        return 0;
    if (!left || !right)
        return left ? -1 : 1;
    int result = left < right ? -1 : 1;
    return s->order == ORDER_YEAR_NEWEST ? -result : result;
}

/* Dates added: newest first, a row without one last. */
static int compare_added(const struct sorting *s, uint32_t a, uint32_t b)
{
    uint32_t left = s->added[a], right = s->added[b];
    return (left < right) - (left > right);
}

/* The order of two rows, ending in their walk order so equal keys keep it. */
static int compare(struct sorting *s, uint32_t a, uint32_t b)
{
    int result = 0;
    if (s->order == ORDER_ARTIST) {
        result = compare_artists(s, a, b);
        if (!result)
            result = compare_names(s, a, b);
    } else if (s->order == ORDER_ALBUM) {
        result = compare_names(s, a, b);
        if (!result)
            result = compare_artists(s, a, b);
    } else {
        result =
            s->order == ORDER_ADDED ? compare_added(s, a, b) : compare_years(s, a, b);
        if (!result)
            result = compare_names(s, a, b);
        if (!result)
            result = compare_artists(s, a, b);
    }
    return result ? result : (a > b) - (a < b);
}

/* Apple supplies rows in library order. Already ordered halves need a
 * single boundary comparison. Only the left half needs scratch space. */
static void merge_sort(struct sorting *s, uint32_t *order, uint32_t count,
                       uint32_t *scratch)
{
    if (count < 2)
        return;
    uint32_t middle = count / 2;
    merge_sort(s, order, middle, scratch);
    merge_sort(s, order + middle, count - middle, scratch);
    if (compare(s, order[middle - 1], order[middle]) <= 0)
        return;
    for (uint32_t i = 0; i < middle; i++)
        scratch[i] = order[i];
    uint32_t left = 0, right = middle, dest = 0;
    while (left < middle && right < count) {
        if (compare(s, scratch[left], order[right]) <= 0)
            order[dest++] = scratch[left++];
        else
            order[dest++] = order[right++];
    }
    while (left < middle)
        order[dest++] = scratch[left++];
}

/* MediaRecord_date_added counts seconds since 1904 in UTC; every fourth
 * year from 1904 is a leap year up to 2100, past the last date a word
 * holds. */
uint16_t sort_added_year(uint32_t added)
{
    if (!added)
        return 0;
    uint32_t days = added / 86400, rest = days % 1461;
    uint32_t year = 1904 + days / 1461 * 4;
    return (uint16_t)(rest < 366 ? year : year + 1 + (rest - 366) / 365);
}

/* A row's jump label key: the first character of its artist's sort text, or
 * of its name in the album name order, which the quick scroll overlay
 * classifies into a letter or '#' as it does Apple's labels, '#' without
 * one; a year order keeps the year, Last Added the year of the date
 * added. */
static uint16_t jump_key(struct sorting *s, uint32_t row)
{
    if (s->order == ORDER_ADDED)
        return sort_added_year(s->added[row]);
    if (s->order != ORDER_ARTIST && s->order != ORDER_ALBUM)
        return s->years[row];
    const uint16_t *text;
    uint32_t units;
    if (s->order == ORDER_ALBUM) {
        struct name_view name = album_name(s, row);
        text = name.text;
        units = name.units;
    } else {
        units = artist_text(s, row, &text);
    }
    while (units && *text <= ' ') {
        text++;
        units--;
    }
    return units ? *text : '#';
}

/* Moves the rows into `order`, which lists the old index of each new place. */
static void permute(struct album *rows, uint32_t *order, uint32_t count)
{
    for (uint32_t i = 0; i < count; i++) {
        if (order[i] == i)
            continue;
        struct album saved = rows[i];
        uint32_t current = i;
        while (order[current] != i) {
            uint32_t next = order[current];
            rows[current] = rows[next];
            order[current] = current;
            current = next;
        }
        rows[current] = saved;
        order[current] = current;
    }
}

void sort_albums(void *browser, enum order order)
{
    sort_forget(browser);
    struct album *rows;
    uint32_t count = row_count(browser, &rows);
    void *track_data =
        RV_FIELD(MediaBrowser_GetOwner(browser), MediaBrowser_track_data, void *);
    if (order == ORDER_STOCK || count < 2 || !track_data)
        return;
    struct sorting *s = zalloc(sizeof *s);
    const void **records = zalloc(count * sizeof *records);
    int by_year = order == ORDER_YEAR || order == ORDER_YEAR_NEWEST;
    uint16_t *years = by_year ? zalloc(count * sizeof *years) : NULL;
    uint32_t *added = order == ORDER_ADDED ? zalloc(count * sizeof *added) : NULL;
    uint32_t *permutation = NULL;
    uint16_t *keys = NULL;
    if (!s || !records || (by_year && !years) || (order == ORDER_ADDED && !added))
        goto done;
    s->browser = browser;
    s->track_data = track_data;
    s->rows = rows;
    s->records = records;
    s->years = years;
    s->added = added;
    s->albums = rv_extension_service(ALBUM_ARTISTS_ID);
    s->order = order;
    TrackData_AcquireStringCaches(track_data);
    /* The index goes before the order's arrays come, keeping the peak down. */
    if (collect(s, count)) {
        permutation = zalloc(count * sizeof *permutation);
        keys = zalloc(count * sizeof *keys);
    }
    if (permutation && keys) {
        for (uint32_t i = 0; i < count; i++)
            permutation[i] = i;
        if (order == ORDER_ARTIST) {
            s->artist_names = zalloc(count * sizeof *s->artist_names);
            if (s->artist_names)
                for (uint32_t i = 0; i < count; i++) {
                    struct name_view *name = &s->artist_names[i];
                    name->units = read_artist_text(s, i, &name->text);
                }
        } else {
            s->album_names = zalloc(count * sizeof *s->album_names);
            if (s->album_names)
                for (uint32_t i = 0; i < count; i++)
                    s->album_names[i] = read_album_name(s, i);
        }
        /* Labels are written after sorting. Their aligned allocation holds
         * count / 2 word-sized indices for merging, including odd counts. */
        merge_sort(s, permutation, count, (uint32_t *)(void *)keys);
        for (uint32_t i = 0; i < count; i++)
            keys[i] = jump_key(s, permutation[i]);
        permute(rows, permutation, count);
        unsigned slot = registry_slot(browser);
        if (slot < REGISTRY_SLOTS) {
            release(labels[slot].keys); /* another browser of the slot */
            int by_year = order != ORDER_ARTIST && order != ORDER_ALBUM;
            labels[slot] = (struct labels){browser, keys, count, by_year};
            keys = NULL;
        }
    }
    release(s->artist_names);
    release(s->album_names);
    TrackData_ReleaseStringCaches(track_data);
done:
    release(keys);
    release(permutation);
    release(added);
    release(years);
    release(records);
    release(s);
}

int sort_jump_label(void *browser, int index, uint16_t *counted)
{
    for (unsigned i = 0; i < REGISTRY_SLOTS; i++) {
        const struct labels *l = &labels[i];
        if (l->browser != browser)
            continue;
        if (index < 0 || (uint32_t)index >= l->count)
            return 0;
        sort_label(l->keys[index], l->by_year, counted);
        return 1;
    }
    return 0;
}

void sort_label(uint16_t key, int by_year, uint16_t *counted)
{
    uint32_t value = key;
    if (!by_year || !value) {
        counted[0] = 1;
        counted[1] = by_year ? '#' : key;
        return;
    }
    counted[0] = 4;
    for (unsigned digit = 4; digit; digit--, value /= 10)
        counted[digit] = (uint16_t)('0' + value % 10);
}
