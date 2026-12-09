/* SPDX-License-Identifier: GPL-3.0-only */
#include "internal.h"
#include "../osos.h"
#include "rockbox_music_tree.h"
#include "shared_track.h"
#include "../../rvx-sdk/osos-2.0.5.h"
#include "../../rvx-sdk/rv_api.h"
#include "../../rvx-sdk/rv_libc.h"

enum { ENTRIES_PER_PAGE = 192 };
struct added_entries {
    struct added_entries *previous;
    unsigned used;
    struct MediaEntry *entries[ENTRIES_PER_PAGE];
};
struct import {
    void *track_data;
    struct MediaList *master;
    struct added_entries *added;
    uint64_t *ids;
    unsigned capacity, count;
    int allow_flac;
    struct shared_track details;
};

static unsigned utf16(uint16_t *out, const char *utf8, unsigned size)
{
    const uint8_t *p = (const uint8_t *)utf8;
    unsigned units = 0;
    for (unsigned i = 0; i < size;) {
        unsigned c = p[i++];
        if (c >= 0x80) {
            unsigned n = c < 0xe0 ? 1 : c < 0xf0 ? 2 : 3;
            c &= 0x7f >> (n + 1);
            while (n--)
                c = c << 6 | (p[i++] & 0x3f);
        }
        if (c >= 0x10000) {
            c -= 0x10000;
            out[units++] = 0xd800 | (c >> 10);
            c = 0xdc00 | (c & 0x3ff);
        }
        out[units++] = c;
    }
    return units;
}

/* Tag bytes and the directory walker's path have already been validated. */
static int cache_text(void *owner, void *record, unsigned cache, unsigned field,
                      const char *value, unsigned length)
{
    uint16_t text[SHARED_TAG_BYTES];
    if (!length)
        return 1;
    unsigned n = utf16(text, value, length);
    return !NATIVE_CALL(StringCache_Insert)((uint8_t *)owner + cache, text, n * 2,
                                             (uint32_t *)((uint8_t *)record + field));
}

static uint64_t path_id(const char *path, unsigned length)
{
    uint64_t hash = UINT64_C(14695981039346656037);
    while (length--)
        hash = (hash ^ (uint8_t)*path++) * UINT64_C(1099511628211);
    return hash | (UINT64_C(1) << 63);
}

static unsigned id_slot(const uint64_t *table, unsigned capacity, uint64_t id)
{
    unsigned slot = ((uint32_t)(id >> 32) ^ (uint32_t)id) & (capacity - 1);
    while (table[slot] && table[slot] != id)
        slot = (slot + 1) & (capacity - 1);
    return slot;
}

/* No existing Apple records are present in this generation. Never publish two
 * IDs that could select the wrong track in native queues or browser actions. */
static int remember_id(struct import *scan, uint64_t id)
{
    if (scan->count >= UINT16_MAX)
        return 0;
    if (scan->count * 2 >= scan->capacity) {
        unsigned n = scan->capacity ? scan->capacity * 2 : 256;
        uint64_t *table = osos_import_alloc(n * sizeof *table);
        if (!table)
            return 0;
        memset(table, 0, n * sizeof *table);
        for (unsigned i = 0; i < scan->capacity; i++) {
            uint64_t used = scan->ids[i];
            if (used)
                table[id_slot(table, n, used)] = used;
        }
        if (scan->ids)
            osos_import_free(scan->ids);
        scan->ids = table;
        scan->capacity = n;
    }
    unsigned slot = id_slot(scan->ids, scan->capacity, id);
    if (scan->ids[slot])
        return 0;
    scan->ids[slot] = id;
    scan->count++;
    return 1;
}

static int add_track(void *context, const struct osos_path *path, unsigned length,
                     unsigned name, unsigned extension)
{
    struct import *scan = context;
    struct shared_track *t = &scan->details;
    if (!rvx_shared_track_read(path, extension, scan->allow_flac, t))
        return 0;
    uint64_t id = path_id(path->text, length);
    if (!remember_id(scan, id))
        return 1;
    struct added_entries *page = scan->added;
    if (!page || page->used == ENTRIES_PER_PAGE) {
        page = osos_import_alloc(sizeof *page);
        if (!page)
            return 1;
        page->previous = scan->added;
        page->used = 0;
        scan->added = page;
    }
    void *owner = scan->track_data;
    void *record = NATIVE_CALL(SongRecord_Allocate)(owner, 0x46494c45, 0, 0);
    if (!record)
        return 1;
    static const char *const audio_kinds[] = {
        "MPEG audio file", "FLAC audio file", "AAC audio file", "Apple Lossless audio file",
    };
    const char *kind = audio_kinds[t->format];
    const char *title = t->title[0] ? t->title : path->text + name;
    unsigned title_len = t->title[0] ? strlen(t->title) : extension - name - 1;
    if (!cache_text(owner, record, TrackData_title_cache, MediaRecord_title, title, title_len) ||
        !cache_text(owner, record, TrackData_artist_cache, MediaRecord_artist, t->artist, strlen(t->artist)) ||
        !cache_text(owner, record, TrackData_album_cache, MediaRecord_album, t->album, strlen(t->album)) ||
        !cache_text(owner, record, TrackData_genre_cache, MediaRecord_genre, t->genre, strlen(t->genre)) ||
        !cache_text(owner, record, TrackData_kind_cache, MediaRecord_kind, kind, strlen(kind)) ||
        !rvx_shared_path_set(record, path->text, t->format == SHARED_FLAC || t->format == SHARED_ALAC)) {
        NATIVE_CALL(SongRecord_Destroy)(record);
        return 1;
    }
    NATIVE_CALL(SongRecord_FinalizeTitle)(record);
    NATIVE_CALL(SongRecord_FinalizeArtist)(record);
    NATIVE_CALL(SongRecord_FinalizeAlbum)(record);
    NATIVE_CALL(SongRecord_FinalizeGenre)(record);
    RV_FIELD(record, MediaRecord_media_kind, uint32_t) = 1;
    RV_FIELD(record, MediaRecord_length_ms, uint32_t) = t->duration_ms;
    RV_FIELD(record, MediaRecord_file_size, uint32_t) = t->size;
    RV_FIELD(record, MediaRecord_sample_rate, float) = (float)t->sample_rate;
    RV_FIELD(record, MediaRecord_track_number, uint16_t) = t->track;
    RV_FIELD(record, MediaRecord_track_total, uint16_t) = t->tracks;
    RV_FIELD(record, MediaRecord_disc_number, uint16_t) = t->disc;
    RV_FIELD(record, MediaRecord_disc_total, uint16_t) = t->discs;
    RV_FIELD(record, MediaRecord_year, uint16_t) = t->year;
    RV_FIELD(record, MediaRecord_dbid, uint64_t) = id;
    struct MediaEntry *entry = NATIVE_CALL(MediaList_AddRecordEntry)(scan->master, record, NULL);
    if (!entry) {
        NATIVE_CALL(SongRecord_Destroy)(record);
        return 1;
    }
    page->entries[page->used++] = entry;
    return 0;
}

static int stop_requested(void *context)
{
    (void)context;
    return *(volatile uint32_t *)(ADDR_WheelState + WheelState_buttons) & WheelButton_Menu;
}

/* This runs on Apple's music loading task, before the browser builds views of
 * the master list. Entries are not exposed on an interrupted import. */
int rvx_shared_catalog_import(void *track_data)
{
    struct MediaList *master = RV_FIELD(track_data, TrackData_master_list, struct MediaList *);
    if (!master || RV_FIELD(master, MediaList_track_data, void *) != track_data)
        return 0;
    struct import *scan = osos_import_alloc(sizeof *scan);
    if (!scan)
        return 0;
    scan->track_data = track_data;
    scan->master = master;
    scan->added = NULL;
    scan->ids = NULL;
    scan->count = scan->capacity = 0;
    scan->allow_flac = 0;
    for (const Pkg *p = rvx_packages; p; p = p->next)
        if (p->state == 2 && !strcmp(p->id, "flac")) {
            scan->allow_flac = 1;
            break;
        }
    unsigned was_changed = (RV_FIELD(track_data, TrackData_flags_20, uint8_t) & 4) != 0;
    int complete = rvx_music_tree_walk(add_track, stop_requested, scan) == RVX_MUSIC_TREE_COMPLETE;
    int active = complete && scan->added && scan->added->used;
    for (struct added_entries *page = scan->added; page;) {
        if (!complete)
            while (page->used)
                NATIVE_CALL(MediaEntry_Remove)(page->entries[--page->used]);
        struct added_entries *previous = page->previous;
        osos_import_free(page);
        page = previous;
    }
    NATIVE_CALL(TrackData_SetChanged)(track_data, was_changed);
    if (scan->ids)
        osos_import_free(scan->ids);
    osos_import_free(scan);
    if (!active)
        rvx_shared_paths_clear(track_data);
    return active;
}
