/* SPDX-License-Identifier: GPL-3.0-only */
#include "internal.h"
#include "../osos.h"
#include "rockbox_music_tree.h"
#include "shared_path.h"
#include "shared_track.h"
#include "../../rvx-sdk/osos-2.0.5.h"
#include "../../rvx-sdk/rv_api.h"
#include "../../rvx-sdk/rv_libc.h"

enum {
    CACHE_MAGIC = 0x43574e52u, /* "RNWC" */
    CACHE_VERSION = 2u,
    CACHE_BUF_SIZE = 32768,
    STR_CACHE_KINDS = 5, /* artist, display_artist, album, genre, kind */
    STR_HASH_SLOTS = 2048,
};

struct cache_header {
    uint32_t magic;
    uint32_t version;
    uint32_t flags; /* bit 0: allow_flac */
    uint32_t digest;
    uint32_t count;
};

struct cache_entry {
    uint32_t duration_ms;
    uint32_t size;
    uint32_t sample_rate;
    uint16_t track, tracks, disc, discs, year;
    uint16_t path_len;
    uint8_t format;
    uint8_t title_len, artist_len, album_artist_len, album_len, genre_len;
};

_Static_assert(sizeof(struct cache_entry) == 32, "RNWC v1 entry layout");

struct cache_page {
    struct cache_page *next;
    unsigned used;
    uint8_t buf[CACHE_BUF_SIZE];
};

/* The old flat stream doubles as storage for the unmodified output prefix.
 * On a clean boot there are no output allocations or writes. */
struct cache {
    uint8_t *data;
    uint32_t *index;
    unsigned mask, size, prefix, version, count;
    struct cache_page *first, *last;
    int failed;
};
struct str_slot {
    uint64_t hash;
    uint32_t token;
    uint16_t len;
    uint16_t pad;
};

struct str_table {
    struct str_slot slots[STR_HASH_SLOTS];
};

struct import {
    void *track_data;
    struct MediaList *master;
    unsigned added;
    uint64_t *ids;
    unsigned capacity, count;
    int allow_flac;
    struct cache cache;
    struct str_table *str_tables[STR_CACHE_KINDS];
    struct shared_track details;
};
static const char CACHE_PATH[] = "/Reprise/shared_catalog.idx";

static uint32_t digest(uint32_t hash, const void *data, unsigned size)
{
    const uint8_t *p = data;
    while (size--)
        hash = (hash ^ *p++) * 16777619u;
    return hash;
}

static unsigned payload_size(const struct cache_entry *e)
{
    return e->path_len + e->title_len + e->artist_len + e->album_artist_len +
           e->album_len + e->genre_len;
}

static void cache_load(struct cache *c)
{
    struct osos_path path;
    osos_path_init(&path, CACHE_PATH);
    void *file;
    if (osos_file_open(&path, 1, &file))
        return;
    struct cache_header hdr;
    uint32_t bytes, got;
    if (osos_file_size(file, &bytes) || bytes < sizeof hdr ||
        osos_file_read(file, &hdr, sizeof hdr, &got) || got != sizeof hdr ||
        hdr.magic != CACHE_MAGIC || (hdr.version != 1 && hdr.version != CACHE_VERSION) ||
        !hdr.count || hdr.count > UINT16_MAX)
        goto done;
    bytes -= sizeof hdr;
    if (bytes < hdr.count * sizeof(struct cache_entry) ||
        bytes > hdr.count * (sizeof(struct cache_entry) + 4 + SHARED_PATH_MAX + 5 * 255))
        goto done;
    unsigned capacity = 1;
    while (capacity < hdr.count * 2)
        capacity *= 2;
    c->data = osos_import_alloc(bytes);
    c->index = osos_import_alloc(capacity * sizeof *c->index);
    if (!c->data || !c->index)
        goto done;
    for (unsigned at = 0; at < bytes; at += got) {
        unsigned n = bytes - at;
        if (n > CACHE_BUF_SIZE)
            n = CACHE_BUF_SIZE;
        if (osos_file_read(file, c->data + at, n, &got) || got != n)
            goto done;
    }
    if (hdr.version == CACHE_VERSION && digest(2166136261u, c->data, bytes) != hdr.digest)
        goto done;
    memset(c->index, 0, capacity * sizeof *c->index);
    unsigned at = 0, extra = hdr.version == 1 ? 0 : sizeof(uint32_t);
    for (unsigned i = 0; i < hdr.count; i++) {
        struct cache_entry e;
        if (bytes - at < sizeof e + extra)
            goto done;
        memcpy(&e, c->data + at, sizeof e);
        if (!e.path_len || e.path_len > SHARED_PATH_MAX || e.format > SHARED_ALAC ||
            payload_size(&e) > bytes - at - sizeof e - extra)
            goto done;
        const uint8_t *name = c->data + at + sizeof e;
        unsigned slot = digest(2166136261u, name, e.path_len) & (capacity - 1);
        while (c->index[slot])
            slot = (slot + 1) & (capacity - 1);
        c->index[slot] = at + 1;
        at += sizeof e + payload_size(&e) + extra;
    }
    if (at == bytes) {
        c->mask = capacity - 1;
        c->version = hdr.version;
        c->size = bytes;
    }
done:
    osos_file_close(file);
}

static const uint8_t *cache_find(struct cache *c, const char *path, unsigned length,
                                 const uint32_t metadata[3], uint32_t stamp,
                                 struct shared_track *t)
{
    if (!c->mask)
        return NULL;
    unsigned slot = digest(2166136261u, path, length) & c->mask;
    while (c->index[slot]) {
        const uint8_t *record = c->data + c->index[slot] - 1;
        struct cache_entry e;
        memcpy(&e, record, sizeof e);
        slot = (slot + 1) & c->mask;
        const uint8_t *p = record + sizeof e;
        if (length != e.path_len || memcmp(p, path, length))
            continue;
        if (c->version == 1) {
            /* The original cache didn't save the directory time. Migrate
             * only same-size records; all subsequent hits require all fields. */
            if (e.size != metadata[0])
                return NULL;
        } else if (memcmp(p + payload_size(&e), &stamp, sizeof stamp)) {
            return NULL;
        }
        p += length;
        char *fields[] = { t->title, t->artist, t->album_artist, t->album, t->genre };
        const uint8_t sizes[] = { e.title_len, e.artist_len, e.album_artist_len,
                                  e.album_len, e.genre_len };
        for (unsigned i = 0; i < 5; i++) {
            if (!shared_utf8(p, sizes[i]))
                return NULL;
            memcpy(fields[i], p, sizes[i]);
            fields[i][sizes[i]] = 0;
            p += sizes[i];
        }
        t->duration_ms = e.duration_ms;
        t->size = e.size;
        t->sample_rate = e.sample_rate;
        t->track = e.track;
        t->tracks = e.tracks;
        t->disc = e.disc;
        t->discs = e.discs;
        t->year = e.year;
        t->format = e.format;
        return record;
    }
    return NULL;
}

static void cache_write(struct cache *c, const void *data, unsigned len)
{
    const uint8_t *p = data;
    while (len && !c->failed) {
        if (!c->last || c->last->used == CACHE_BUF_SIZE) {
            struct cache_page *page = osos_import_alloc(sizeof *page);
            if (!page) {
                c->failed = 1;
                return;
            }
            page->used = 0;
            page->next = NULL;
            if (!c->last)
                c->first = page;
            else
                c->last->next = page;
            c->last = page;
        }
        unsigned room = CACHE_BUF_SIZE - c->last->used;
        unsigned take = len < room ? len : room;
        memcpy(c->last->buf + c->last->used, p, take);
        c->last->used += take;
        p += take;
        len -= take;
    }
}

static int write_all(void *file, const uint8_t *p, unsigned bytes)
{
    while (bytes) {
        uint32_t n = bytes < CACHE_BUF_SIZE ? bytes : CACHE_BUF_SIZE, wrote;
        if (osos_file_write(file, p, n, &wrote) || wrote != n)
            return 0;
        bytes -= n;
        p += n;
    }
    return 1;
}

static void cache_save(struct cache *c, unsigned allow_flac)
{
    if (c->failed || (!c->first && c->size == c->prefix))
        return;
    struct osos_path path;
    osos_path_init(&path, CACHE_PATH);
    osos_file_delete(&path);
    void *file;
    if (!c->count || osos_file_open(&path, 2, &file))
        return;
    struct cache_header hdr = {
        CACHE_MAGIC, CACHE_VERSION, allow_flac, digest(2166136261u, c->data, c->prefix), c->count,
    };
    for (struct cache_page *p = c->first; p; p = p->next)
        hdr.digest = digest(hdr.digest, p->buf, p->used);
    int ok = write_all(file, (const uint8_t *)&hdr, sizeof hdr) &&
             write_all(file, c->data, c->prefix);
    for (struct cache_page *p = c->first; p && ok; p = p->next)
        ok = write_all(file, p->buf, p->used);
    osos_file_close(file);
    if (!ok)
        osos_file_delete(&path);
}

static void cache_free(struct cache *c)
{
    if (c->data)
        osos_import_free(c->data);
    if (c->index)
        osos_import_free(c->index);
    while (c->first) {
        struct cache_page *p = c->first;
        c->first = p->next;
        osos_import_free(p);
    }
}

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

static uint64_t str_hash64(const char *s, unsigned len)
{
    uint64_t h = UINT64_C(14695981039346656037);
    for (unsigned i = 0; i < len; i++)
        h = (h ^ (uint8_t)s[i]) * UINT64_C(1099511628211);
    return h ? h : 1;
}

static int cache_text_fast(struct import *scan, void *owner, void *record,
                           unsigned cache, unsigned field, int kind_idx,
                           const char *value, unsigned length)
{
    if (!length)
        return 1;
    void *sc = (uint8_t *)owner + cache;
    struct str_table *tbl = kind_idx >= 0 ? scan->str_tables[kind_idx] : NULL;
    uint64_t h = 0;
    unsigned slot = 0;
    if (tbl) {
        h = str_hash64(value, length);
        slot = (unsigned)(((uint32_t)(h >> 32) ^ (uint32_t)h) & (STR_HASH_SLOTS - 1));
        for (unsigned probe = 0; probe < 16; probe++) {
            struct str_slot *e = &tbl->slots[(slot + probe) & (STR_HASH_SLOTS - 1)];
            if (!e->token) {
                slot = (slot + probe) & (STR_HASH_SLOTS - 1);
                break;
            }
            if (e->hash == h && e->len == length) {
                /* Verify exact UTF-16 match via unlocked StringCache_GetTokenView helper (r2=1). */
                typedef int (*sc_view_fn)(void *, uint32_t, int, void **, uint32_t *);
                uint16_t text[SHARED_TAG_BYTES];
                unsigned n = utf16(text, value, length);
                void *existing = NULL;
                uint32_t existing_bytes = 0;
                if (!((sc_view_fn)0x080cbf60)(sc, e->token, 1, &existing, &existing_bytes) &&
                    existing && existing_bytes == n * 2 && !memcmp(existing, text, n * 2)) {
                    if (record)
                        *(uint32_t *)((uint8_t *)record + field) = e->token;
                    /* Preserve OSOS refcount when dedup flag (bit 0) is set. */
                    if (RV_FIELD(sc, 4, uint32_t) & 1u) {
                        uint32_t **rc_handle = RV_FIELD(sc, 0x0c, uint32_t **);
                        if (rc_handle && *rc_handle)
                            (*rc_handle)[e->token - 1]++;
                    }
                    return 1;
                }
            }
        }
    }
    uint16_t text[SHARED_TAG_BYTES];
    unsigned n = utf16(text, value, length);
    uint32_t token = 0;
    if (NATIVE_CALL(StringCache_Insert)(sc, text, n * 2, &token))
        return 0;
    if (record)
        *(uint32_t *)((uint8_t *)record + field) = token;
    if (tbl && token && !tbl->slots[slot].token) {
        tbl->slots[slot].hash = h;
        tbl->slots[slot].token = token;
        tbl->slots[slot].len = (uint16_t)length;
    }
    return 1;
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

static int insert_record(struct import *scan, const char *path_text, unsigned path_len,
                         const char *title, unsigned title_len, const struct shared_track *t)
{
    uint64_t id = path_id(path_text, path_len);
    if (!remember_id(scan, id))
        return 0;
    void *owner = scan->track_data;
    void *record = NATIVE_CALL(SongRecord_Allocate)(owner, 0x46494c45, 0, 0);
    if (!record)
        return 1; /* OOM */
    static const char *const audio_kinds[] = {
        "MPEG audio file", "FLAC audio file", "AAC audio file", "Apple Lossless audio file",
    };
    const char *kind = audio_kinds[t->format < 4 ? t->format : 0];
    const char *display_artist = t->album_artist[0] ? t->album_artist : t->artist;
    if (t->album_artist[0] && strcmp(t->album_artist, t->artist) != 0)
        cache_text_fast(scan, owner, NULL, TrackData_artist_cache, 0, 0,
                        t->album_artist, strlen(t->album_artist));
    if (!cache_text_fast(scan, owner, record, TrackData_title_cache, MediaRecord_title, -1, title, title_len) ||
        !cache_text_fast(scan, owner, record, TrackData_artist_cache, MediaRecord_artist, 0, t->artist, strlen(t->artist)) ||
        !cache_text_fast(scan, owner, record, TrackData_display_artist_cache, MediaRecord_display_artist, 1,
                         display_artist, strlen(display_artist)) ||
        !cache_text_fast(scan, owner, record, TrackData_album_cache, MediaRecord_album, 2, t->album, strlen(t->album)) ||
        !cache_text_fast(scan, owner, record, TrackData_genre_cache, MediaRecord_genre, 3, t->genre, strlen(t->genre)) ||
        !cache_text_fast(scan, owner, record, TrackData_kind_cache, MediaRecord_kind, 4, kind, strlen(kind)) ||
        !rvx_shared_path_set(record, path_text, t->format == SHARED_FLAC || t->format == SHARED_ALAC)) {
        NATIVE_CALL(SongRecord_Destroy)(record);
        return 0;
    }
    NATIVE_CALL(SongRecord_FinalizeTitle)(record);
    /* FinalizeArtist (080394dc) calls 080d1c20, replacing our album
     * artist with a padded copy of ARTIST and allocating another token
     * for every record. Both sort predicates (080394dc, 08039538) pass
     * 0x1d to 0804edb8, which always returns zero for flags & 4. Keep
     * those two flags identical without destroying the imported credit. */
    RV_FIELD(record, MediaRecord_flags_15, uint8_t) &= ~(0x10u | 0x20u);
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
        return 0;
    }
    scan->added++;
    return 0;
}

static int add_track(void *context, const struct osos_path *path, unsigned length,
                     unsigned name, unsigned extension, const uint32_t metadata[3])
{
    struct import *scan = context;
    struct shared_track *t = &scan->details;
    struct cache *c = &scan->cache;
    uint32_t stamp = digest(2166136261u, metadata, 3 * sizeof(uint32_t));
    const uint8_t *hit = cache_find(c, path->text, length, metadata, stamp, t);
    if (hit && t->format == SHARED_FLAC && !scan->allow_flac)
        return 0;
    if (!hit && !rvx_shared_track_read(path, extension, scan->allow_flac, t))
        return 0;
    const char *title = t->title[0] ? t->title : path->text + name;
    unsigned title_len = t->title[0] ? strlen(t->title) : extension - name - 1;
    if (title_len > UINT8_MAX) {
        title_len = UINT8_MAX;
        while (title_len && ((uint8_t)title[title_len] & 0xc0) == 0x80)
            title_len--;
    }
    if (insert_record(scan, path->text, length, title, title_len, t))
        return 1;
    if (scan->added == c->count)
        return 0;
    c->count++;
    if (hit && c->version == CACHE_VERSION) {
        struct cache_entry e;
        memcpy(&e, hit, sizeof e);
        unsigned bytes = sizeof e + payload_size(&e) + sizeof stamp;
        if (!c->first && hit == c->data + c->prefix)
            c->prefix += bytes;
        else
            cache_write(c, hit, bytes);
    } else {
        struct cache_entry e = {
            .duration_ms = t->duration_ms, .size = t->size, .sample_rate = t->sample_rate,
            .track = t->track, .tracks = t->tracks, .disc = t->disc, .discs = t->discs,
            .year = t->year, .path_len = length, .format = t->format,
            .title_len = title_len, .artist_len = strlen(t->artist),
            .album_artist_len = strlen(t->album_artist), .album_len = strlen(t->album),
            .genre_len = strlen(t->genre),
        };
        cache_write(c, &e, sizeof e);
        cache_write(c, path->text, length);
        cache_write(c, title, title_len);
        cache_write(c, t->artist, e.artist_len);
        cache_write(c, t->album_artist, e.album_artist_len);
        cache_write(c, t->album, e.album_len);
        cache_write(c, t->genre, e.genre_len);
        cache_write(c, &stamp, sizeof stamp);
    }
    if (scan->added == 1 || !(scan->added % (hit ? 1000u : 100u)))
        rvx_boot_log_u32("CAT TRACKS:", scan->added);
    return 0;
}

/* This runs on Apple's music loading task, before the browser builds views of
 * the master list. Keep every valid imported track and cache to /Reprise/ for
 * fast subsequent boots without ever touching original audio, .rockbox, or Apple DB. */
int rvx_shared_catalog_import(void *track_data)
{
    struct MediaList *master = RV_FIELD(track_data, TrackData_master_list, struct MediaList *);
    if (!master || RV_FIELD(master, MediaList_track_data, void *) != track_data)
        return 0;
    rvx_boot_log("12 CAT: IMPORT START");
    struct import *scan = osos_import_alloc(sizeof *scan);
    if (!scan) {
        rvx_boot_log("12 CAT: SCAN ALLOC FAIL");
        return 0;
    }
    memset(scan, 0, sizeof *scan);
    scan->track_data = track_data;
    scan->master = master;
    for (unsigned i = 0; i < STR_CACHE_KINDS; i++) {
        scan->str_tables[i] = osos_import_alloc(sizeof(struct str_table));
        if (scan->str_tables[i])
            memset(scan->str_tables[i], 0, sizeof(struct str_table));
    }
    scan->allow_flac = 0;
    for (const Pkg *p = rvx_packages; p; p = p->next)
        if (p->state == 2 && !strcmp(p->id, "flac")) {
            scan->allow_flac = 1;
            break;
        }
    unsigned was_changed = (RV_FIELD(track_data, TrackData_flags_20, uint8_t) & 4) != 0;
    /* Always walk current Rockbox roots and marker policy. The index caches
     * metadata, never membership. Previous explicitly bypasses metadata too. */
    if (!(*(volatile uint32_t *)(ADDR_WheelState + WheelState_buttons) & WheelButton_Previous))
        cache_load(&scan->cache);
    rvx_boot_log_u32("13 CAT: CACHE VERSION", scan->cache.version);
    enum rvx_music_tree_result result = rvx_music_tree_walk(add_track, NULL, scan);
    if (result == RVX_MUSIC_TREE_COMPLETE)
        cache_save(&scan->cache, scan->allow_flac);
    else
        rvx_boot_log("CAT: SCAN INCOMPLETE");
    cache_free(&scan->cache);
    int active = scan->added != 0;
    rvx_boot_log("16 CAT: TRACKDATA_SET_CHANGED");
    NATIVE_CALL(TrackData_SetChanged)(track_data, was_changed);
    for (unsigned i = 0; i < STR_CACHE_KINDS; i++)
        if (scan->str_tables[i])
            osos_import_free(scan->str_tables[i]);
    if (scan->ids)
        osos_import_free(scan->ids);
    uint32_t final_count = scan->added;
    osos_import_free(scan);
    if (!active)
        rvx_shared_paths_clear(track_data);
    rvx_boot_log_u32("17 CAT: IMPORT DONE CNT", final_count);
    rvx_boot_log_flush();
    return active;
}
