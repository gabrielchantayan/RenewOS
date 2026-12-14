/* SPDX-License-Identifier: GPL-3.0-only */
#include "internal.h"
#include "../osos.h"
#include "rockbox_music_tree.h"
#include "shared_path.h"
#include "shared_track.h"
#include "../../rvx-sdk/osos-2.0.5.h"
#include "../../rvx-sdk/rv_api.h"
#include "../../rvx-sdk/rv_shared_catalog.h"
#include "../../rvx-sdk/rv_libc.h"

enum {
    CACHE_MAGIC = 0x43574e52u, /* "RNWC" */
    /* v4 has the same stride and first-seen dates. Reparse only spoken
     * content and containers whose eligibility checks have changed. */
    CACHE_VERSION = 5u,
    CACHE_BUF_SIZE = 32768,
    SPANS_PER_BLOCK = 128,
    GENERATION_STEP = 4,
    CODEC_MASK = GENERATION_STEP - 1,
    /* OSOS 2.0.5 MediaItem getters 08299fc0, 08299fec and 08299b1c. */
    RECORD_PREGAP = 0xf8, RECORD_POSTGAP = 0xfc, RECORD_SAMPLE_COUNT = 0x100,
};
enum tag { TITLE, ARTIST, ALBUM_ARTIST, ALBUM, GENRE, TAG_COUNT };

struct cache_header {
    uint32_t magic;
    uint32_t version;
    uint32_t flags; /* low two bits: available codecs, rest: generation */
    uint32_t digest;
    uint32_t count;
};

struct cache_entry {
    uint32_t duration_ms;
    uint32_t size;
    uint32_t sample_rate;
    uint32_t date_added, stamp;
    uint32_t sample_count; /* decoder requires sample_count + postgap <= UINT32_MAX */
    uint16_t pregap, postgap;
    uint16_t track, tracks, disc, discs, year;
    uint16_t path_len;
    uint8_t format, flags; /* bit 0: compilation (as in v4); upper bits: day */
    uint8_t lengths[TAG_COUNT], month;
};

_Static_assert(sizeof(struct cache_entry) == 48, "RNWC v4/v5 entry layout");
_Static_assert(SHARED_TAG_BYTES == UINT8_MAX + 1, "RNWC text lengths");

/* Only the fixed header needs copying: text in an unaligned, packed
 * snapshot can be consumed directly as bounded UTF-8 slices. */
struct row {
    struct cache_entry entry;
    const char *text[TAG_COUNT];
};

struct cache_page {
    struct cache_page *next;
    unsigned used;
    uint8_t buf[CACHE_BUF_SIZE];
};

struct cache_span {
    const uint8_t *data;
    unsigned bytes;
};

struct span_block {
    struct span_block *next;
    unsigned used;
    struct cache_span spans[SPANS_PER_BLOCK];
};

/* A clean walk needs no output storage. After a divergence the stream is
 * a list of runs borrowing either the old snapshot or new record pages. */
struct cache {
    uint8_t *data;
    uint32_t *index;
    unsigned mask, size, prefix, count;
    unsigned next, records, target;
    uint32_t generation, version;
    struct cache_page *pages;
    struct span_block *first, *last;
    int failed;
};

struct str_slot {
    const char *text;
    unsigned length;
    uint32_t token;
};

struct str_table {
    struct str_slot recent;
    struct str_slot *slots;
    unsigned mask;
};

struct import {
    void *track_data;
    struct MediaList *master;
    struct rv_shared_stats stats;
    uint32_t date_added;
    uint64_t *ids;
    unsigned capacity, count;
    int codecs, force;
    struct cache cache;
    struct str_table strings[TAG_COUNT];
    uint32_t kinds[SHARED_FORMAT_COUNT];
    struct shared_track details;
};

static struct rv_shared_stats latest;
static int available;

int rv_shared_catalog_stats(struct rv_shared_stats *out)
{
    if (!out)
        return 0;
    uint32_t irq = cfw_rvx_lock();
    int ready = available;
    if (ready)
        *out = latest;
    cfw_rvx_unlock(irq);
    return ready;
}

static uint32_t now_us(void)
{
    return NATIVE_CALL(Clock_GetMicroseconds)();
}

static const char *const cache_paths[] = {
    RENEW_ROOT "/shared_catalog.idx", RENEW_ROOT "/shared_catalog.bak",
};

static uint32_t digest(uint32_t hash, const void *data, unsigned size)
{
    const uint8_t *p = data;
    while (size--)
        hash = (hash ^ *p++) * 16777619u;
    return hash;
}

static unsigned payload_size(const struct cache_entry *e)
{
    unsigned n = e->path_len;
    for (unsigned i = 0; i < TAG_COUNT; i++)
        n += e->lengths[i];
    return n;
}

static uint32_t cache_seed(const struct cache_header *hdr)
{
    return digest(digest(2166136261u, hdr, offsetof(struct cache_header, digest)),
                  &hdr->count, sizeof hdr->count);
}

struct snapshot {
    void *file;
    struct cache_header header;
    uint32_t bytes;
};

static void open_snapshot(struct cache *c, unsigned slot, struct snapshot *s)
{
    struct osos_path path;
    osos_path_init(&path, cache_paths[slot]);
    void *file;
    int status = osos_file_open(&path, 1, &file);
    if (status) {
        if (status != -43)
            c->failed = 1;
        return;
    }
    struct cache_header *h = &s->header;
    uint32_t got, bytes;
    if (osos_file_size(file, &bytes) ||
        (bytes >= sizeof *h && (osos_file_read(file, h, sizeof *h, &got) || got != sizeof *h))) {
        c->failed = 1;
    } else if (bytes >= sizeof *h && h->magic == CACHE_MAGIC &&
               (h->version == 4 || h->version == CACHE_VERSION) && h->count && h->count <= UINT16_MAX) {
        bytes -= sizeof *h;
        if (bytes >= h->count * sizeof(struct cache_entry) &&
            bytes <= h->count * (sizeof(struct cache_entry) + SHARED_PATH_MAX + TAG_COUNT * 255)) {
            s->file = file;
            s->bytes = bytes;
            return;
        }
    }
    osos_file_close(file);
}

static int valid_trim(unsigned format, uint64_t sample_count, uint16_t postgap)
{
    return (format == SHARED_MP3 || format == SHARED_AAC) &&
           sample_count && sample_count <= UINT32_MAX - postgap;
}

static int read_snapshot(struct cache *c, const struct snapshot *s)
{
    const struct cache_header *h = &s->header;
    uint32_t bytes = s->bytes;
    uint8_t *data = osos_import_alloc(bytes);
    if (!data) {
        c->failed = 1;
        return 0;
    }
    uint32_t hash = cache_seed(h);
    for (unsigned at = 0; at < bytes;) {
        uint32_t got, n = bytes - at;
        if (n > CACHE_BUF_SIZE)
            n = CACHE_BUF_SIZE;
        if (osos_file_read(s->file, data + at, n, &got) || got != n) {
            c->failed = 1;
            goto bad;
        }
        hash = digest(hash, data + at, n);
        at += n;
    }
    if (hash != h->digest)
        goto bad;
    unsigned at = 0;
    for (unsigned i = 0; i < h->count; i++) {
        struct cache_entry e;
        if (bytes - at < sizeof e)
            goto bad;
        memcpy(&e, data + at, sizeof e);
        unsigned n = payload_size(&e);
        if (!e.path_len || e.path_len > SHARED_PATH_MAX || e.format >= SHARED_FORMAT_COUNT ||
            !e.duration_ms || !e.sample_rate || !e.size ||
            ((e.month || e.flags > 1) && (h->version == 4 ||
             !shared_published(e.year, e.month, e.flags >> 1))) ||
            n > bytes - at - sizeof e)
            goto bad;
        if ((e.sample_count || e.pregap || e.postgap) &&
            !valid_trim(e.format, e.sample_count, e.postgap))
            goto bad;
        at += sizeof e + n;
    }
    if (at != bytes)
        goto bad;
    c->data = data;
    c->records = h->count;
    c->size = bytes;
    c->generation = h->flags & ~CODEC_MASK;
    c->version = h->version;
    return 1;
bad:
    osos_import_free(data);
    return 0;
}

static void cache_load(struct cache *c)
{
    struct snapshot slots[2] = {0};
    for (unsigned i = 0; i < 2; i++)
        open_snapshot(c, i, &slots[i]);
    unsigned first = slots[1].file && (!slots[0].file ||
        (int32_t)((slots[1].header.flags & ~CODEC_MASK) -
                  (slots[0].header.flags & ~CODEC_MASK)) > 0);
    for (unsigned i = 0; i < 2; i++) {
        unsigned slot = first ^ i;
        if (slots[slot].file && read_snapshot(c, &slots[slot])) {
            c->target = slot ^ 1;
            break;
        }
    }
    for (unsigned i = 0; i < 2; i++)
        if (slots[i].file)
            osos_file_close(slots[i].file);
}

/* Normally discovery and the snapshot are in lockstep. Build the random
 * lookup table only if membership or directory order actually diverges. */
static void cache_index(struct cache *c)
{
    unsigned capacity = 1;
    while (capacity < c->records * 2)
        capacity *= 2;
    c->index = osos_import_alloc(capacity * sizeof *c->index);
    if (!c->index) {
        c->failed = 1;
        return;
    }
    memset(c->index, 0, capacity * sizeof *c->index);
    c->mask = capacity - 1;
    for (unsigned at = 0; at < c->size;) {
        struct cache_entry e;
        memcpy(&e, c->data + at, sizeof e);
        const uint8_t *name = c->data + at + sizeof e;
        unsigned slot = digest(2166136261u, name, e.path_len) & c->mask;
        while (c->index[slot])
            slot = (slot + 1) & c->mask;
        c->index[slot] = at + 1;
        at += sizeof e + payload_size(&e);
    }
}

static const uint8_t *cache_find(struct cache *c, const char *path, unsigned length,
                                 struct cache_entry *e)
{
    if (!c->data)
        return NULL;
    const uint8_t *record;
    if (c->next < c->size) {
        record = c->data + c->next;
        memcpy(e, record, sizeof *e);
        if (e->path_len == length && !memcmp(record + sizeof *e, path, length))
            goto found;
    }
    if (!c->index && !c->failed)
        cache_index(c);
    if (!c->index)
        return NULL;
    unsigned slot = digest(2166136261u, path, length) & c->mask;
    while (c->index[slot]) {
        record = c->data + c->index[slot] - 1;
        memcpy(e, record, sizeof *e);
        if (e->path_len == length && !memcmp(record + sizeof *e, path, length))
            goto found;
        slot = (slot + 1) & c->mask;
    }
    return NULL;
found:
    c->next = (unsigned)(record - c->data) + sizeof *e + payload_size(e);
    return record;
}

static int cache_text(struct row *row, const uint8_t *record)
{
    const uint8_t *p = record + sizeof row->entry + row->entry.path_len;
    for (unsigned i = 0; i < TAG_COUNT; i++) {
        unsigned n = row->entry.lengths[i];
        if (!shared_utf8(p, n))
            return 0;
        row->text[i] = (const char *)p;
        p += n;
    }
    return 1;
}

static void cache_append(struct cache *c, const uint8_t *data, unsigned bytes)
{
    if (c->failed)
        return;
    struct span_block *block = c->last;
    if (!block && c->data && data == c->data + c->prefix) {
        c->prefix += bytes;
        return;
    }
    if (block) {
        struct cache_span *last = &block->spans[block->used - 1];
        if (last->data + last->bytes == data) {
            last->bytes += bytes;
            return;
        }
    }
    if (!block || block->used == SPANS_PER_BLOCK) {
        block = osos_import_alloc(sizeof *block);
        if (!block) {
            c->failed = 1;
            return;
        }
        block->used = 0;
        block->next = NULL;
        if (c->last)
            c->last->next = block;
        else
            c->first = block;
        c->last = block;
    }
    block->spans[block->used++] = (struct cache_span){data, bytes};
}

/* Keep a changed row contiguous. Its strings can then be borrowed for
 * deduplication just like a hit, until cache_free at the end of this walk. */
static void cache_store(struct cache *c, const char *path, struct row *row)
{
    if (c->failed)
        return;
    struct cache_entry *e = &row->entry;
    unsigned bytes = sizeof *e + payload_size(e);
    struct cache_page *page = c->pages;
    if (!page || bytes > CACHE_BUF_SIZE - page->used) {
        page = osos_import_alloc(sizeof *page);
        if (!page) {
            c->failed = 1;
            return;
        }
        page->used = 0;
        page->next = c->pages;
        c->pages = page;
    }
    uint8_t *p = page->buf + page->used;
    cache_append(c, p, bytes);
    page->used += bytes;
    memcpy(p, e, sizeof *e);
    p += sizeof *e;
    memcpy(p, path, e->path_len);
    p += e->path_len;
    for (unsigned i = 0; i < TAG_COUNT; i++) {
        unsigned n = e->lengths[i];
        memcpy(p, row->text[i], n);
        row->text[i] = (const char *)p;
        p += n;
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

static void cache_save(struct cache *c, unsigned codecs)
{
    if (c->failed || !c->count || (!c->first && c->size == c->prefix))
        return;
    /* Legacy write-open does not truncate. Replace only the other slot;
     * on a short write, failed close or reset the verified file is intact. */
    struct osos_path path;
    osos_path_init(&path, cache_paths[c->target]);
    int status = osos_file_delete(&path);
    void *file;
    if ((status && status != -43) || osos_file_open(&path, 2, &file)) {
        c->failed = 1;
        return;
    }
    struct cache_header hdr = {
        CACHE_MAGIC, CACHE_VERSION, (c->generation + GENERATION_STEP) | codecs, 0, c->count,
    };
    hdr.digest = digest(cache_seed(&hdr), c->data, c->prefix);
    for (struct span_block *b = c->first; b; b = b->next)
        for (unsigned i = 0; i < b->used; i++)
            hdr.digest = digest(hdr.digest, b->spans[i].data, b->spans[i].bytes);
    int ok = write_all(file, (const uint8_t *)&hdr, sizeof hdr) &&
             write_all(file, c->data, c->prefix);
    for (struct span_block *b = c->first; b && ok; b = b->next)
        for (unsigned i = 0; i < b->used && ok; i++)
            ok = write_all(file, b->spans[i].data, b->spans[i].bytes);
    osos_file_close(file);
    if (!ok) {
        c->failed = 1;
        osos_file_delete(&path);
    }
}

static void cache_free(struct cache *c)
{
    if (c->data)
        osos_import_free(c->data);
    if (c->index)
        osos_import_free(c->index);
    while (c->pages) {
        struct cache_page *p = c->pages;
        c->pages = p->next;
        osos_import_free(p);
    }
    while (c->first) {
        struct span_block *p = c->first;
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

/* StringCache_Insert (080bac60) and SongRecord_ReleaseStrings (080bfb00)
 * count one reference per record. Only the counted caches initialized by
 * 080c77a0 can share tokens. Re-resolve the movable handle for every retain;
 * neither a native token view nor a refcount pointer survives a native call. */
static int retain_token(void *cache, uint32_t token)
{
    if (!(RV_FIELD(cache, StringCache_flags, uint32_t) & StringCacheFlags_Counted))
        return 0;
    uint32_t **counts = RV_FIELD(cache, StringCache_ref_counts, uint32_t **);
    (*counts)[token - 1]++;
    return 1;
}

static uint32_t insert_text(struct import *scan, void *cache, const char *value, unsigned length)
{
    uint16_t text[SHARED_TAG_BYTES];
    uint32_t start = now_us();
    unsigned n = utf16(text, value, length);
    scan->stats.utf16_us += now_us() - start;
    uint32_t token;
    if (NATIVE_CALL(StringCache_Insert)(cache, text, n * 2, &token))
        return 0;
    scan->stats.strings_inserted++;
    return token;
}

static int same_text(const struct str_slot *slot, const char *value, unsigned length)
{
    return slot->length == length && !memcmp(slot->text, value, length);
}

/* Compare original UTF-8 bytes, never just hashes. The most recent value
 * needs no hash at all. Only allocate a secondary table on a second distinct
 * value; on memory pressure the recent entry alone remains useful. */
static uint32_t find_token(struct import *scan, enum tag tag, const char *value,
                           unsigned length, struct str_slot **destination)
{
    struct str_table *table = &scan->strings[tag];
    *destination = &table->recent;
    if (!table->recent.token || same_text(&table->recent, value, length))
        return table->recent.token;
    if (!table->mask) {
        unsigned n = tag == GENRE ? 128 : 1024;
        while (n > 64 && scan->cache.records && n > scan->cache.records * 2)
            n /= 2;
        table->mask = n - 1;
        table->slots = osos_import_alloc(n * sizeof *table->slots);
        if (table->slots) {
            memset(table->slots, 0, n * sizeof *table->slots);
            unsigned old = digest(2166136261u, table->recent.text, table->recent.length);
            table->slots[old & table->mask] = table->recent;
        }
    }
    if (!table->slots)
        return 0;
    struct str_slot *slot = &table->slots[digest(2166136261u, value, length) & table->mask];
    *destination = slot;
    return same_text(slot, value, length) ? slot->token : 0;
}

static int set_text(struct import *scan, void *record, unsigned cache_offset, unsigned field,
                    enum tag tag, const char *value, unsigned length)
{
    if (!length)
        return 1;
    void *cache = (uint8_t *)scan->track_data + cache_offset;
    /* If output storage failed a miss still points into the parser's
     * reusable buffers. Do not retain it beyond this call. */
    struct str_slot *slot = NULL;
    uint32_t token = tag != TITLE && !scan->cache.failed
                   ? find_token(scan, tag, value, length, &slot) : 0;
    if (token && retain_token(cache, token)) {
        scan->stats.strings_reused++;
    } else {
        token = insert_text(scan, cache, value, length);
        if (!token)
            return 0;
        if (slot)
            *slot = (struct str_slot){value, length, token};
    }
    if (slot && slot != &scan->strings[tag].recent)
        scan->strings[tag].recent = *slot;
    if (record)
        RV_FIELD(record, field, uint32_t) = token;
    return 1;
}

static int set_strings(struct import *scan, void *record, const struct row *row)
{
    static const char *const kinds[SHARED_FORMAT_COUNT] = {
        [SHARED_MP3] = "MPEG audio file", [SHARED_FLAC] = "FLAC audio file",
        [SHARED_AAC] = "AAC audio file", [SHARED_ALAC] = "Apple Lossless audio file",
        [SHARED_VORBIS] = "Ogg Vorbis audio file", [SHARED_OPUS] = "Opus audio file",
    };
    const uint8_t *n = row->entry.lengths;
    const char *const *s = row->text;
    enum tag display = n[ALBUM_ARTIST] ? ALBUM_ARTIST : ARTIST;
    /* Album Artists looks up a distinct display artist in the ordinary
     * artist cache too, while holding read-only access. Pre-intern it. */
    if ((display == ALBUM_ARTIST && (n[ARTIST] != n[display] ||
         memcmp(s[ARTIST], s[display], n[display])) &&
         !set_text(scan, NULL, TrackData_artist_cache, 0, ARTIST, s[display], n[display])) ||
        !set_text(scan, record, TrackData_title_cache, MediaRecord_title,
                  TITLE, s[TITLE], n[TITLE]) ||
        !set_text(scan, record, TrackData_artist_cache, MediaRecord_artist,
                  ARTIST, s[ARTIST], n[ARTIST]) ||
        !set_text(scan, record, TrackData_display_artist_cache, MediaRecord_display_artist,
                  ALBUM_ARTIST, s[display], n[display]) ||
        !set_text(scan, record, TrackData_album_cache, MediaRecord_album,
                  ALBUM, s[ALBUM], n[ALBUM]) ||
        !set_text(scan, record, TrackData_genre_cache, MediaRecord_genre,
                  GENRE, s[GENRE], n[GENRE]))
        return 0;
    unsigned format = row->entry.format;
    uint32_t *token = &scan->kinds[format];
    void *cache = (uint8_t *)scan->track_data + TrackData_kind_cache;
    if (*token && retain_token(cache, *token)) {
        scan->stats.strings_reused++;
    } else {
        *token = insert_text(scan, cache, kinds[format], strlen(kinds[format]));
        if (!*token)
            return 0;
    }
    RV_FIELD(record, MediaRecord_kind, uint32_t) = *token;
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
    if (scan->count >= UINT16_MAX) {
        scan->stats.partial |= RV_SHARED_PARTIAL_LIMIT;
        return -1;
    }
    if (scan->count * 2 >= scan->capacity) {
        unsigned n = scan->capacity ? scan->capacity * 2 : 256;
        while (n < scan->cache.records * 2)
            n *= 2;
        uint64_t *table = osos_import_alloc(n * sizeof *table);
        if (!table) {
            scan->stats.partial |= RV_SHARED_PARTIAL_MEMORY;
            return -1;
        }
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

static int insert_record(struct import *scan, const char *path, struct row *row,
                         const uint8_t *hit, unsigned kind)
{
    struct cache_entry *e = &row->entry;
    struct rv_shared_stats *stats = &scan->stats;
    uint64_t id = path_id(path, e->path_len);
    int fresh = remember_id(scan, id);
    if (!fresh) {
        stats->duplicates++;
        return 0;
    }
    if (fresh < 0)
        return 1;

    /* A zero date makes 08053744 read the RTC over I2C. Only the first
     * newly discovered path pays that cost, never an old path or tag edit. */
    uint32_t start = now_us();
    void *record = NATIVE_CALL(SongRecord_Allocate)(scan->track_data, 0x46494c45, 0,
                                                    e->date_added ? e->date_added : scan->date_added);
    stats->alloc_us += now_us() - start;
    if (!record)
        goto failed;
    if (!e->date_added)
        scan->date_added = e->date_added = RV_FIELD(record, MediaRecord_date_added, uint32_t);
    /* The output is committed only after a complete successful walk. */
    struct cache *c = &scan->cache;
    if (hit)
        cache_append(c, hit, (unsigned)(c->data + c->next - hit));
    else
        cache_store(c, path, row);

    start = now_us();
    int ok = set_strings(scan, record, row);
    stats->strings_us += now_us() - start;
    if (!ok)
        goto failed;
    start = now_us();
    ok = rvx_shared_path_set(record, path, e->path_len,
                             e->format == SHARED_FLAC || e->format == SHARED_ALAC);
    stats->paths_us += now_us() - start;
    if (!ok)
        goto failed;

    /* As in the 2.0.5 sort finalizers, clear the five sort bits. Native
     * MediaItem_IsCompilation (08299cf8) tests bit 1 independently. */
    uint8_t flags = RV_FIELD(record, MediaRecord_flags_15, uint8_t);
    RV_FIELD(record, MediaRecord_flags_15, uint8_t) =
        (flags & ~(0xf8u | MediaRecordFlags15_Compilation)) |
        (e->flags & 1 ? MediaRecordFlags15_Compilation : 0);
    RV_FIELD(record, MediaRecord_media_kind, uint32_t) = kind;
    /* Shared records do not have Apple's release-date extension. Carry
     * publication in the otherwise unused file date, never the import date. */
    if (kind != MediaKind_Music)
        RV_FIELD(record, MediaRecord_date_modified, uint32_t) =
            shared_published(e->year, e->month, e->flags >> 1);
    RV_FIELD(record, MediaRecord_length_ms, uint32_t) = e->duration_ms;
    RV_FIELD(record, MediaRecord_file_size, uint32_t) = e->size;
    RV_FIELD(record, MediaRecord_sample_rate, float) = (float)e->sample_rate;
    RV_FIELD(record, MediaRecord_track_number, uint16_t) = e->track;
    RV_FIELD(record, MediaRecord_track_total, uint16_t) = e->tracks;
    RV_FIELD(record, MediaRecord_disc_number, uint16_t) = e->disc;
    RV_FIELD(record, MediaRecord_disc_total, uint16_t) = e->discs;
    RV_FIELD(record, MediaRecord_year, uint16_t) = e->year;
    RV_FIELD(record, MediaRecord_dbid, uint64_t) = id;
    if (e->sample_count) {
        RV_FIELD(record, RECORD_PREGAP, uint32_t) = e->pregap;
        RV_FIELD(record, RECORD_POSTGAP, uint32_t) = e->postgap;
        RV_FIELD(record, RECORD_SAMPLE_COUNT, uint64_t) = e->sample_count;
    }
    start = now_us();
    struct MediaEntry *entry = NATIVE_CALL(MediaList_AddRecordEntry)(scan->master, record, NULL);
    stats->list_us += now_us() - start;
    if (!entry)
        goto failed;
    stats->added++;
    if (hit)
        stats->hits++;
    c->count++;
    return 0;
failed:
    if (record)
        NATIVE_CALL(SongRecord_Destroy)(record);
    stats->partial |= RV_SHARED_PARTIAL_NATIVE;
    return 1;
}

static int audio_name(void *context, const char *name, unsigned length, unsigned extension)
{
    /* AppleDouble companions carry the original suffix. Match the host
     * scanner before buffering them or opening thousands of metadata forks. */
    if (length >= 2 && name[0] == '.' && name[1] == '_')
        return 0;
    struct import *scan = context;
    return shared_audio_type(name + extension, length - extension, scan->codecs) >= 0;
}

static int named_root(const char *path, const char *singular)
{
    const char *p = path + 1;
    while (*singular)
        if (shared_ascii_lower((uint8_t)*p++) != (unsigned)*singular++)
            return 0;
    if (shared_ascii_lower((uint8_t)*p) == 's')
        p++;
    return *p == '/';
}

static unsigned media_kind(const char *path, unsigned length, unsigned extension)
{
    if (named_root(path, "podcast"))
        return MediaKind_Podcast;
    const char *ext = path + extension;
    if (named_root(path, "audiobook") ||
        (length - extension == 3 && shared_ascii_lower(ext[0]) == 'm' &&
         ext[1] == '4' && shared_ascii_lower(ext[2]) == 'b'))
        return MediaKind_Audiobook;
    return MediaKind_Music;
}

/* Borrow slices of the original path until cache_store copies this row.
 * The root itself is never an album or an author. */
static void spoken_fallbacks(struct row *row, unsigned kind, const char *path, unsigned name)
{
    uint8_t *n = row->entry.lengths;
    const char **text = row->text;
    if (n[ALBUM] && (kind == MediaKind_Podcast || n[ARTIST] || n[ALBUM_ARTIST]))
        return;
    unsigned first = 1;
    while (first < name && path[first] != '/')
        first++;
    if (first < name)
        first++;
    if (kind == MediaKind_Podcast) {
        if (!n[ALBUM]) {
            if (first < name) {
                unsigned end = first;
                while (path[end] != '/')
                    end++;
                text[ALBUM] = path + first;
                n[ALBUM] = end - first;
            } else {
                unsigned artist = n[ALBUM_ARTIST] ? ALBUM_ARTIST : ARTIST;
                text[ALBUM] = text[artist];
                n[ALBUM] = n[artist];
            }
        }
        return;
    }
    unsigned parent = name - 1;
    while (parent > first && path[parent - 1] != '/')
        parent--;
    if (!n[ALBUM]) {
        text[ALBUM] = first < name ? path + parent : text[TITLE];
        n[ALBUM] = first < name ? name - parent - 1 : n[TITLE];
    }
    if (!n[ARTIST] && !n[ALBUM_ARTIST] && parent > first) {
        unsigned author = parent - 1;
        while (author > first && path[author - 1] != '/')
            author--;
        text[ARTIST] = path + author;
        n[ARTIST] = parent - author - 1;
    }
}

static void parsed_row(struct row *row, const struct shared_track *t,
                       const char *path, unsigned length, unsigned name, unsigned extension,
                       uint32_t stamp, uint32_t date_added, unsigned kind)
{
    const char *title = t->title[0] ? t->title : path + name;
    unsigned title_len = t->title[0] ? strlen(t->title) : extension - name - 1;
    if (title_len > UINT8_MAX) {
        title_len = UINT8_MAX;
        while (title_len && ((uint8_t)title[title_len] & 0xc0) == 0x80)
            title_len--;
    }
    *row = (struct row){
        .entry = {
            .duration_ms = t->duration_ms, .size = t->size, .sample_rate = t->sample_rate,
            .date_added = date_added, .stamp = stamp,
            .track = t->track, .tracks = t->tracks, .disc = t->disc, .discs = t->discs,
            .year = t->year, .path_len = length, .format = t->format,
            .flags = t->compilation,
            .lengths = {title_len, strlen(t->artist), strlen(t->album_artist),
                        strlen(t->album), strlen(t->genre)},
        },
        .text = {title, t->artist, t->album_artist, t->album, t->genre},
    };
    if (kind != MediaKind_Music) {
        if (shared_published(t->year, t->month, t->day)) {
            row->entry.flags |= t->day << 1;
            row->entry.month = t->month;
        }
        spoken_fallbacks(row, kind, path, name);
    }
    if (valid_trim(t->format, t->sample_count, t->postgap)) {
        row->entry.sample_count = t->sample_count;
        row->entry.pregap = t->pregap;
        row->entry.postgap = t->postgap;
    }
}

static int add_track(void *context, const struct osos_path *path, unsigned length,
                     unsigned name, unsigned extension, const uint32_t metadata[3])
{
    struct import *scan = context;
    struct rv_shared_stats *stats = &scan->stats;
    uint32_t start = now_us();
    struct row row;
    struct cache_entry *e = &row.entry;
    uint32_t stamp = digest(2166136261u, metadata, 3 * sizeof(uint32_t));
    const uint8_t *hit = cache_find(&scan->cache, path->text, length, e);
    /* A forced rescan bypasses cached metadata, not first-seen history. */
    uint32_t date_added = hit ? e->date_added : 0;
    unsigned kind = media_kind(path->text, length, extension);
    if (hit && (scan->force || !date_added || e->size != metadata[0] || e->stamp != stamp ||
        (scan->cache.version == 4 && (kind != MediaKind_Music ||
         e->format == SHARED_AAC || e->format == SHARED_ALAC)) ||
        !shared_audio_matches(shared_audio_type(path->text + extension, length - extension,
                                                scan->codecs), e->format)))
        hit = NULL;
    if (hit) {
        uint32_t validate = now_us();
        if (!cache_text(&row, hit))
            hit = NULL;
        stats->utf8_us += now_us() - validate;
    }
    uint32_t next = now_us();
    stats->lookup_us += next - start;
    if (!hit) {
        struct shared_track *t = &scan->details;
        int ok = rvx_shared_track_read(path, extension, scan->codecs, t);
        stats->parsed++;
        if (ok < 0 || (ok && t->size != metadata[0]))
            stats->partial |= RV_SHARED_PARTIAL_READ;
        if (ok > 0)
            parsed_row(&row, t, path->text, length, name, extension, stamp, date_added, kind);
        uint32_t done = now_us();
        stats->parse_us += done - next;
        next = done;
        if (ok <= 0) {
            stats->skipped++;
            return 0;
        }
    }
    int stop = insert_record(scan, path->text, &row, hit, kind);
    stats->native_us += now_us() - next;
    return stop;
}

static void publish(struct rv_shared_stats *s, uint32_t start)
{
    s->total_us = now_us() - start;
    uint32_t irq = cfw_rvx_lock();
    latest = *s;
    available = 1;
    cfw_rvx_unlock(irq);
    rvx_boot_log_pair("CAT: CACHE HITS", s->hits, s->added);
    rvx_boot_log_pair("CAT: PARSED SKIPPED", s->parsed, s->skipped);
    rvx_boot_log_pair("CAT: DUP PARTIAL", s->duplicates, s->partial);
    rvx_boot_log_pair("CAT: STR NEW REUSE", s->strings_inserted, s->strings_reused);
    rvx_boot_log_pair("CAT: LOAD WALK US", s->load_us, s->walk_us);
    rvx_boot_log_pair("CAT: LOOKUP PARSE US", s->lookup_us, s->parse_us);
    rvx_boot_log_pair("CAT: NATIVE SAVE US", s->native_us, s->save_us);
    rvx_boot_log_pair("CAT: STR PATH US", s->strings_us, s->paths_us);
    rvx_boot_log_pair("CAT: ALLOC LIST US", s->alloc_us, s->list_us);
    rvx_boot_log_pair("CAT: UTF8 UTF16 US", s->utf8_us, s->utf16_us);
    rvx_boot_log_u32("CAT: TOTAL US", s->total_us);
    if (s->partial)
        rvx_boot_log("CAT: SCAN INCOMPLETE");
    rvx_boot_log_u32("17 CAT: IMPORT DONE CNT", s->added);
}

static void free_import(struct import *scan)
{
    for (unsigned i = 0; i < TAG_COUNT; i++)
        if (scan->strings[i].slots)
            osos_import_free(scan->strings[i].slots);
    if (scan->ids)
        osos_import_free(scan->ids);
    cache_free(&scan->cache);
}

/* Runs on Apple's music loading task, before the browser builds views of
 * the master list. The cache never determines membership: reapply the
 * current Rockbox roots and marker policy even on a completely warm boot. */
int rvx_shared_catalog_import(void *track_data)
{
    rvx_boot_log("12 CAT: IMPORT START");
    uint32_t start = now_us();
    struct MediaList *master = RV_FIELD(track_data, TrackData_master_list, struct MediaList *);
    if (!master || RV_FIELD(master, MediaList_track_data, void *) != track_data) {
        publish(&(struct rv_shared_stats){.partial = RV_SHARED_PARTIAL_NATIVE}, start);
        return 0;
    }
    struct import *scan = osos_import_alloc(sizeof *scan);
    if (!scan) {
        publish(&(struct rv_shared_stats){.partial = RV_SHARED_PARTIAL_MEMORY}, start);
        return 0;
    }
    memset(scan, 0, sizeof *scan);
    scan->track_data = track_data;
    scan->master = master;
    /* Only a running built-in decoder can make a format playable. */
    for (const Pkg *p = rvx_packages; p && p->system; p = p->next) {
        if (p->state != 2)
            continue;
        if (!strcmp(p->id, "flac"))
            scan->codecs |= SHARED_ALLOW_FLAC;
        else if (!strcmp(p->id, "ogg"))
            scan->codecs |= SHARED_ALLOW_OGG;
    }
    unsigned was_changed = (RV_FIELD(track_data, TrackData_flags_20, uint8_t) & 4) != 0;
    scan->force = *(volatile uint32_t *)(ADDR_WheelState + WheelState_buttons) & WheelButton_Previous;
    struct rv_shared_stats *s = &scan->stats;
    uint32_t phase = now_us();
    cache_load(&scan->cache);
    s->load_us = now_us() - phase;
    rvx_boot_log_u32("13 CAT: CACHE VERSION", scan->cache.version);
    phase = now_us();
    enum rvx_music_tree_result result = rvx_music_tree_walk(add_track, NULL, scan, audio_name);
    s->walk_us = now_us() - phase - s->lookup_us - s->parse_us - s->native_us;
    if (result != RVX_MUSIC_TREE_COMPLETE &&
        !(result == RVX_MUSIC_TREE_CANCELLED && s->partial))
        s->partial |= RV_SHARED_PARTIAL_TREE;
    if (!s->partial) {
        phase = now_us();
        cache_save(&scan->cache, scan->codecs);
        s->save_us = now_us() - phase;
    }
    if (scan->cache.failed)
        s->partial |= RV_SHARED_PARTIAL_CACHE;
    free_import(scan);
    rvx_boot_log("16 CAT: TRACKDATA_SET_CHANGED");
    NATIVE_CALL(TrackData_SetChanged)(track_data, was_changed);
    int active = s->added != 0;
    if (!active)
        rvx_shared_paths_clear(track_data);
    publish(s, start);
    osos_import_free(scan);
    return active;
}
