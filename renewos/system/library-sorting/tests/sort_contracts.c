/* SPDX-License-Identifier: GPL-3.0-only */
#include <assert.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>
#include "osos-2.0.5.h"
#include "rv_api.h"
#include "rv_media.h"

/* Apple's row layout holds no pointers, but the host compiler checks it
 * against the widened header. */
#define _Static_assert(...)
#include "../sort.c"

/* The host doubles as the core: counted blocks, and Album Artists' service
 * when the test offers it. */
static unsigned live_blocks, artist_reads;
static int deny_artist_cache;

void *rv_alloc(rv_extension_handle s, uint32_t bytes)
{
    (void)s;
    if (deny_artist_cache && bytes == 6 * sizeof(struct name_view))
        return NULL;
    void *block = calloc(1, bytes);
    assert(block);
    live_blocks++;
    return block;
}

void rv_free(rv_extension_handle s, void *block)
{
    (void)s;
    assert(live_blocks);
    live_blocks--;
    free(block);
}
static const struct album_artists_service *offered;

const void *rv_extension_service(const char *id)
{
    assert(!strcmp(id, ALBUM_ARTISTS_ID));
    return offered;
}

rv_extension_handle self;

/* A browser of six rows over a list of eight songs. */
#define SONGS 8
static _Alignas(16) uint8_t browser[MediaBrowser_track_data + 8];
static _Alignas(16) uint8_t track_data[TrackData_album_cache + 8];
static _Alignas(16)
    uint8_t list[MediaList_order_index + (MediaOrderMode_Album + 1) * sizeof(void *)];
static _Alignas(16) uint8_t root[MediaEntry_groups + 8];
static _Alignas(16) uint8_t entries[SONGS][(MediaEntry_song_record + 8 + 15) & ~15];
static _Alignas(16)
    uint8_t records[SONGS][(MediaRecord_year + 8 + 15) & ~15]; /* rows stay aligned */
static struct album rows[6];
static unsigned pins;

/* Artist tokens name these; album tokens name albums[]. */
static const uint16_t *artists[] = {u"", u"Zulu", u"Alpha", u"Various Artists",
                                    u"Mike"};
static const uint16_t *albums[] = {u"",     u"Night", u"Day",          u"Hits",
                                   u"Dawn", u"",      u"Unknown Album"};
/* The Sort As text the service answers per song. */
static const uint16_t *sort_as[SONGS];

void *MediaBrowser_GetOwner(void *b)
{
    assert(b == browser);
    return browser;
}

struct MediaList *MediaBrowser_GetCurrentList(void *b)
{
    assert(b == browser);
    return (struct MediaList *)list;
}

struct MediaEntry *MediaList_GetEntryByOrderIndex(struct MediaList *l, int mode,
                                                  uint32_t reverse, uint32_t index)
{
    assert((void *)l == list && mode == MediaOrderMode_Album && !reverse &&
           index < SONGS);
    return (struct MediaEntry *)entries[index];
}

/* Songs the browser's filters reject, by bit. */
static unsigned rejected;

int MediaBrowser_EvaluateEntryFilters(void *b, struct MediaEntry *entry,
                                      struct MediaList *override)
{
    assert(b == browser && !override);
    return !(rejected >> (((uint8_t *)entry - entries[0]) / sizeof entries[0]) & 1);
}

int StringCache_GetTokenView(void *cache, uint32_t token, void **data, uint32_t *bytes)
{
    assert(pins);
    const uint16_t *name;
    if (cache == track_data + TrackData_album_cache) {
        if (token >= sizeof albums / sizeof *albums)
            return -1;
        name = albums[token];
    } else {
        assert(cache == track_data + TrackData_artist_cache);
        if (token >= sizeof artists / sizeof *artists)
            return -1;
        name = artists[token];
    }
    *data = (void *)name;
    *bytes = 0;
    while (name[*bytes / 2])
        *bytes += 2;
    return 0;
}

void TrackData_AcquireStringCaches(void *t)
{
    assert(t == track_data);
    pins++;
}

void TrackData_ReleaseStringCaches(void *t)
{
    assert(t == track_data && pins);
    pins--;
}

int SongText_CompareUtf16(void *collation, const uint16_t *a, uint32_t na,
                          const uint16_t *b, uint32_t nb)
{
    assert(!collation);
    for (uint32_t i = 0; i < na && i < nb; i++) {
        uint16_t x = a[i] | 32, y = b[i] | 32;
        if (x != y)
            return x < y ? -1 : 1;
    }
    return (na > nb) - (na < nb);
}

static unsigned song(const void *record)
{
    return (unsigned)(((const uint8_t *)record - records[0]) / sizeof records[0]);
}

static uint32_t service_key(const void *record)
{
    return RV_FIELD(record, MediaRecord_flags_15, uint8_t)
               ? 0
               : RV_FIELD(record, MediaRecord_artist, uint32_t);
}

static uint32_t service_sort(const void *record, const uint16_t **text)
{
    assert(pins);
    artist_reads++;
    *text = sort_as[song(record)];
    uint32_t units = 0;
    while ((*text)[units])
        units++;
    return units;
}
static const struct album_artists_service service = {NULL, service_key, service_sort};

/* Rows as the builders leave them: token, artist, flags. */
static void set_rows(void)
{
    const struct album start[6] = {
        {1, 1, 0, 0, 2, 0},                           /* Night, Zulu */
        {2, 2, 0, 0, 1, 0},                           /* Day, Alpha */
        {3, 3, 0, 0, 2, AlbumGroupFlags_Compilation}, /* Hits, a compilation */
        {4, 4, 0, 0, 1, 0},                           /* Dawn, Mike */
        {1, 2, 0, 0, 1, 0}, /* Night, Alpha: another row of the album token */
        {6, 0, 0, 0, 0, 0}, /* Cover Flow's unknown albums: no artist, no songs here */
    };
    memcpy(rows, start, sizeof rows);
    RV_FIELD(browser, MediaBrowser_albums, struct album *) = rows;
    RV_FIELD(browser, MediaBrowser_albums_end, struct album *) = rows + 6;
}

/* Rows named by token * 16 + artist; labels separated by spaces. */
static void expect(enum order order, const uint32_t *names, const char *labels)
{
    set_rows();
    sort_albums(browser, order);
    assert(!pins);
    for (unsigned i = 0; i < 6; i++) {
        assert(rows[i].token * 16 + rows[i].artist == names[i]);
        uint16_t label[5];
        assert(sort_jump_label(browser, (int)i, label));
        unsigned units = 0;
        while (labels[units] && labels[units] != ' ')
            units++;
        assert(label[0] == units);
        for (unsigned k = 0; k < units; k++)
            assert(label[1 + k] == (uint16_t)labels[k]);
        labels += units + (labels[units] == ' ');
    }
    uint16_t none[5];
    assert(!sort_jump_label(browser, 6, none));
}

/* Seconds since 1904 at the start of a day of a year, as
 * MediaRecord_date_added counts them. */
static uint32_t seconds(unsigned year, unsigned day)
{
    uint32_t days = day;
    for (unsigned y = 1904; y < year; y++)
        days += y % 4 ? 365 : 366;
    return days * 86400;
}

int main(void)
{
    RV_FIELD(browser, MediaBrowser_track_data, void *) = track_data;
    RV_FIELD(list, MediaList_root, void *) = root;
    RV_FIELD(root, MediaEntry_groups, uint32_t) = SONGS;

    /* Songs: album token, artist, year, compilation. */
    const struct {
        uint32_t album, artist;
        uint16_t year;
        uint8_t compilation;
    } songs[SONGS] = {
        {1, 1, 2001, 0}, {1, 1, 1999, 0}, {2, 2, 2010, 0}, {3, 4, 1990, 1},
        {3, 1, 1985, 1}, {4, 4, 0, 0},    {1, 2, 2001, 0}, {7, 1, 1970, 0},
    };

    for (unsigned i = 0; i < SONGS; i++) {
        RV_FIELD(entries[i], MediaEntry_song_record, void *) = records[i];
        RV_FIELD(records[i], MediaRecord_album, uint32_t) = songs[i].album;
        RV_FIELD(records[i], MediaRecord_artist, uint32_t) = songs[i].artist;
        RV_FIELD(records[i], MediaRecord_year, uint16_t) = songs[i].year;
        RV_FIELD(records[i], MediaRecord_flags_15, uint8_t) =
            songs[i].compilation ? MediaRecordFlags15_Compilation : 0;
        sort_as[i] = artists[songs[i].artist];
    }

    static _Alignas(16) uint8_t order[MediaOrder_entries + SONGS * sizeof(void *)];
    RV_FIELD(list, MediaList_order_index + MediaOrderMode_Album * sizeof(void *),
             void *) = order;
    RV_FIELD(order, MediaOrder_capacity, uint32_t) = SONGS;
    RV_FIELD(order, MediaOrder_count, uint32_t) = SONGS;
    for (unsigned i = 0; i < SONGS; i++)
        RV_FIELD(order, MediaOrder_entries + i * sizeof(void *), void *) = entries[i];
    /* Name keeps Apple's order and labels. */
    set_rows();
    sort_albums(browser, ORDER_STOCK);
    assert(rows[0].token == 1 && rows[4].artist == 2);
    uint16_t label[2];
    assert(!sort_jump_label(browser, 0, label));

    /* Years: earliest song, missing years last, then the name, then the
     * artist; the compilation takes its earliest song's year. */
    expect(ORDER_YEAR, (const uint32_t[]){51, 17, 18, 34, 68, 96},
           "1985 1999 2001 2010 # #");
    expect(ORDER_YEAR_NEWEST, (const uint32_t[]){34, 18, 17, 51, 68, 96},
           "2010 2001 1999 1985 # #");

    /* Last Added: a row's newest song, newest first, equal dates by name,
     * rows without one last; the label is the year of the date added. */
    const uint32_t added[SONGS] = {
        seconds(2005, 0),  seconds(2010, 40),  seconds(2001, 0), 0, 0,
        seconds(2010, 40), seconds(1999, 364), seconds(2020, 0)};
    for (unsigned i = 0; i < SONGS; i++)
        RV_FIELD(records[i], MediaRecord_date_added, uint32_t) = added[i];
    expect(ORDER_ADDED, (const uint32_t[]){68, 17, 34, 18, 51, 96},
           "2010 2010 2001 1999 # #");
    assert(sort_added_year(seconds(1904, 365) + 86399) == 1904);
    assert(sort_added_year(seconds(2008, 365) + 86399) == 2008);
    assert(sort_added_year(seconds(2009, 0)) == 2009);
    assert(sort_added_year(0xffffffffu) == 2040);

    /* Album names: equal names by artist, labels from the name. */
    expect(ORDER_ALBUM, (const uint32_t[]){68, 34, 51, 18, 17, 96}, "D D H N N U");

    /* Under a genre, artist, composer or album filter only the songs the
     * filters let through count. */
    rejected = 1u << 6;
    expect(ORDER_YEAR, (const uint32_t[]){51, 17, 18, 34, 68, 96},
           "1985 1999 2001 2010 # #");
    const uint32_t filters[] = {MediaBrowser_genre_filter, MediaBrowser_artist_filter,
                                MediaBrowser_composer_filter,
                                MediaBrowser_album_filter};
    for (unsigned f = 0; f < sizeof filters / sizeof *filters; f++) {
        RV_FIELD(browser, filters[f], uint16_t) = 1;
        expect(ORDER_YEAR, (const uint32_t[]){51, 17, 34, 68, 18, 96},
               "1985 1999 2010 # # #");
        RV_FIELD(browser, filters[f], uint16_t) = 0;
    }
    rejected = 0;

    /* Artists by name without Album Artists, the compilation under its row
     * artist, the row without an artist last. */
    expect(ORDER_ARTIST, (const uint32_t[]){34, 18, 68, 51, 17, 96}, "A A M V Z #");

    /* With Album Artists, the Sort As text of a song of the row; the
     * compilation keeps its row artist. */
    offered = &service;
    sort_as[0] = sort_as[1] = u"Aardvark";
    expect(ORDER_ARTIST, (const uint32_t[]){17, 34, 18, 68, 51, 96}, "A A A M V #");
    assert(artist_reads == 4);
    deny_artist_cache = 1;
    expect(ORDER_ARTIST, (const uint32_t[]){17, 34, 18, 68, 51, 96}, "A A A M V #");
    deny_artist_cache = 0;

    /* A song without an artist takes the row without an artist of its album
     * name, with Album Artists and without. */
    for (unsigned with = 0; with < 2; with++) {
        offered = with ? &service : NULL;
        rows[0] = (struct album){1, 1, 0, 0, 1, 0}; /* Night, Zulu */
        rows[1] = (struct album){1, 0, 0, 0, 1, 0}; /* Night, no artist */
        RV_FIELD(browser, MediaBrowser_albums_end, struct album *) = rows + 2;
        RV_FIELD(root, MediaEntry_groups, uint32_t) = 2;
        RV_FIELD(records[0], MediaRecord_artist, uint32_t) = 0;
        RV_FIELD(records[0], MediaRecord_year, uint16_t) = 1980;
        RV_FIELD(records[1], MediaRecord_artist, uint32_t) = 1;
        RV_FIELD(records[1], MediaRecord_year, uint16_t) = 2000;
        sort_albums(browser, ORDER_YEAR);
        assert(rows[0].artist == 0 && rows[1].artist == 1);
        uint16_t year[5];
        assert(sort_jump_label(browser, 0, year) && year[0] == 4 && year[4] == '0');
    }

    /* A compilation row takes no song of a non-compilation album of its name,
     * as in the Compilations list. */
    offered = &service;
    rows[0] = (struct album){1, 3, 0, 0, 1, AlbumGroupFlags_Compilation}; /* Night */
    rows[1] = (struct album){2, 2, 0, 0, 1, 0}; /* Day, Alpha */
    RV_FIELD(root, MediaEntry_groups, uint32_t) = 3;

    const struct {
        uint32_t album, artist;
        uint16_t year;
        uint8_t flags;
    } mixed[3] = {
        {1, 1, 1981, 0}, {1, 2, 2005, MediaRecordFlags15_Compilation}, {2, 2, 1990, 0}};

    for (unsigned i = 0; i < 3; i++) {
        RV_FIELD(records[i], MediaRecord_album, uint32_t) = mixed[i].album;
        RV_FIELD(records[i], MediaRecord_artist, uint32_t) = mixed[i].artist;
        RV_FIELD(records[i], MediaRecord_year, uint16_t) = mixed[i].year;
        RV_FIELD(records[i], MediaRecord_flags_15, uint8_t) = mixed[i].flags;
    }
    sort_albums(browser, ORDER_YEAR);
    assert(rows[0].token == 2 && rows[1].token == 1);

    sort_forget(NULL);
    assert(!live_blocks);
    return 0;
}
