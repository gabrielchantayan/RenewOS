/* SPDX-License-Identifier: GPL-3.0-only */

/* Apple's importer discards the Album Artist (mhod 22), Sort Artist (23) and
 * Sort Album Artist (29) strings. These hooks intern them in the TrackData's
 * artist cache instead and keep one 20-byte row per song that needs one: a
 * song whose Album Artist is its Artist and that carries no Sort As stores
 * nothing, because the browser resolves a missing Album Artist to the Artist.
 * While the import runs the rows collect in fixed chunks; when it ends they
 * move into one exact-size block, each chunk freed as it is copied, and the
 * block uses a direct index for dense persistent ids or sorted rows for sparse ids.
 *
 * The mhods of one mhit are parsed before the next mhit begins, so one
 * pending record collects a song's values and is flushed when another record
 * arrives and when the dataset parse returns; by then the record's own Artist
 * token is final. No token is ever released: a string the cache already holds
 * comes back as the same token without a further reference, so one release by
 * anyone frees it for every record that names it. The strings live as long as
 * the TrackData, whose destruction drops them all.
 *
 * Based on RepriseOS payload/album_artist.c (bfedd72) by lgreitis. */

#include "fields.h"
#include "browser.h"
#include "shared.h"
#include "osos-2.0.5.h"
#include "rv_api.h"
#include <stdint.h>

enum { TOKEN, SORT_ALBUM_ARTIST, SORT_ARTIST, TOKENS };

#define CHUNK_ROWS 256

struct row {
    uint32_t id_low, id_high;
    uint32_t tokens[TOKENS];
};

/* The rows of an import in progress, newest chunk first. */
struct chunk {
    struct chunk *next;
    uint32_t count;
    struct row rows[CHUNK_ROWS];
};

static struct {
    void *owner; /* the TrackData of the import, NULL before the first */
    void *cache; /* its artist string cache */
    struct chunk *chunks;
    struct row *rows;
    uint32_t (*dense_tokens)[TOKENS];
    uint16_t *slots;
    uint32_t id_high, first_id, span;
    uint32_t count;
    uint8_t sealed; /* a later mhod only skips its bytes */

    struct {
        const void *record;
        uint32_t tokens[TOKENS];
    } pending;
} table;

static void drop_chunks(void)
{
    while (table.chunks) {
        struct chunk *next = table.chunks->next;
        rv_free(self, table.chunks);
        table.chunks = next;
    }
}

static void clear(void)
{
    if (table.owner)
        browser_invalidate(table.owner);
    drop_chunks();
    if (table.rows)
        rv_free(self, table.rows);
    table.rows = NULL;
    if (table.dense_tokens)
        rv_free(self, table.dense_tokens);
    table.dense_tokens = NULL;
    table.slots = NULL;
    table.count = 0;
    table.sealed = 0;
    table.pending.record = NULL;
    for (unsigned i = 0; i < TOKENS; i++)
        table.pending.tokens[i] = 0;
}

static const uint32_t *persistent_id(const void *record)
{
    return &RV_FIELD(record, MediaRecord_dbid, const uint32_t);
}

static int before(const struct row *row, const uint32_t *id)
{
    return row->id_high < id[1] || (row->id_high == id[1] && row->id_low < id[0]);
}

static void append(const void *record, const uint32_t *tokens)
{
    struct chunk *chunk = table.chunks;
    if (!chunk || chunk->count == CHUNK_ROWS) {
        chunk = rv_alloc(self, sizeof *chunk);
        if (!chunk)
            return;
        chunk->next = table.chunks;
        table.chunks = chunk;
    }
    struct row *row = &chunk->rows[chunk->count++];
    table.count++;
    const uint32_t *id = persistent_id(record);
    row->id_low = id[0];
    row->id_high = id[1];
    for (unsigned i = 0; i < TOKENS; i++)
        row->tokens[i] = tokens[i];
}

static void flush(void)
{
    const void *record = table.pending.record;
    uint32_t *tokens = table.pending.tokens;
    if (!record)
        return;
    table.pending.record = NULL;
    /* Nothing to keep when the Album Artist is the Artist or empty and no
     * Sort As came with it. */
    uint32_t token = tokens[TOKEN];
    int same = (!token || token == RV_FIELD(record, MediaRecord_artist, uint32_t)) &&
               !tokens[SORT_ALBUM_ARTIST] && !tokens[SORT_ARTIST];
    if (!same)
        append(record, tokens);
    for (unsigned i = 0; i < TOKENS; i++)
        tokens[i] = 0;
}

static void sift(struct row *rows, uint32_t root, uint32_t count)
{
    while (root < count / 2) {
        uint32_t child = root * 2 + 1;
        if (child + 1 < count && before(&rows[child], &rows[child + 1].id_low))
            child++;
        if (!before(&rows[root], &rows[child].id_low))
            break;
        struct row swap = rows[root];
        rows[root] = rows[child];
        rows[child] = swap;
        root = child;
    }
}

/* A dense range of ids can store each token triple once and use a
 * one-based 16-bit index per possible id. Use it only when smaller than
 * the sorted rows. Duplicate ids retain the sorted lookup's tie behavior. */
static int pack_dense(void)
{
    if (!table.count || table.count > UINT16_MAX)
        return 0;
    uint32_t high = table.chunks->rows[0].id_high;
    uint32_t first = UINT32_MAX, last = 0;
    for (struct chunk *chunk = table.chunks; chunk; chunk = chunk->next) {
        for (uint32_t i = 0; i < chunk->count; i++) {
            const struct row *row = &chunk->rows[i];
            if (row->id_high != high)
                return 0;
            if (row->id_low < first)
                first = row->id_low;
            if (row->id_low > last)
                last = row->id_low;
        }
    }
    uint32_t difference = last - first;
    uint32_t token_bytes = table.count * sizeof *table.dense_tokens;
    uint32_t saved_bytes = table.count * sizeof(struct row) - token_bytes;
    if (difference >= saved_bytes / sizeof *table.slots - 1)
        return 0;
    uint32_t span = difference + 1;
    uint32_t (*tokens)[TOKENS] =
        rv_alloc(self, token_bytes + span * sizeof *table.slots);
    if (!tokens)
        return 0;
    uint16_t *slots = (uint16_t *)(tokens + table.count);
    uint32_t used = 0;
    for (struct chunk *chunk = table.chunks; chunk; chunk = chunk->next) {
        for (uint32_t i = 0; i < chunk->count; i++) {
            const struct row *row = &chunk->rows[i];
            uint16_t *slot = &slots[row->id_low - first];
            if (*slot) {
                rv_free(self, tokens);
                return 0;
            }
            for (unsigned j = 0; j < TOKENS; j++)
                tokens[used][j] = row->tokens[j];
            *slot = (uint16_t)++used;
        }
    }
    table.dense_tokens = tokens;
    table.slots = slots;
    table.first_id = first;
    table.id_high = high;
    table.span = span;
    return 1;
}

/* The chunks into one exact-size block, heapsorted by persistent id in place.
 * Without memory for the block the import's rows are dropped. */
static void finish(void)
{
    if (pack_dense()) {
        drop_chunks();
        table.sealed = 1;
        return;
    }
    uint32_t count = table.count;
    struct row *rows = count ? rv_alloc(self, count * sizeof *rows) : NULL;
    uint32_t at = 0;
    while (table.chunks) {
        struct chunk *chunk = table.chunks;
        if (rows)
            for (uint32_t i = 0; i < chunk->count; i++)
                rows[at++] = chunk->rows[i];
        table.chunks = chunk->next;
        rv_free(self, chunk);
    }
    table.rows = rows;
    table.count = rows ? count : 0;
    table.sealed = 1;
    if (!rows)
        return;
    for (uint32_t i = count / 2; i; i--)
        sift(rows, i - 1, count);
    for (uint32_t i = count; i > 1; i--) {
        struct row swap = rows[0];
        rows[0] = rows[i - 1];
        rows[i - 1] = swap;
        sift(rows, 0, i - 1);
    }
}

void fields_import_begin(void *reader)
{
    clear();
    table.owner = RV_FIELD(reader, ITunesReader_owner, void *);
    table.cache = (uint8_t *)table.owner + TrackData_artist_cache;
}

void fields_import_end(int status)
{
    flush();
    if (status)
        clear();
    else
        finish();
}

int fields_import_mhod(void *reader, uint32_t body_bytes, void *record,
                       uint32_t mhod_type)
{
    /* Apple's skip treats a negative length as a seek back. */
    if (body_bytes > INT32_MAX)
        return -0xd0;
    if (!table.owner || table.sealed || body_bytes < 16)
        return ITunesDB_SkipImportBytes(reader, (int32_t)body_bytes);
    void *file = RV_FIELD(reader, ITunesReader_file, void *);
    uint64_t start, end;
    if (BufferedFile_GetPosition(file, &start))
        return ITunesDB_SkipImportBytes(reader, (int32_t)body_bytes);
    /* Apple's own arguments for an artist string: UTF-16 in the file, the
     * artist cache's glyph collection. */
    uint32_t token = 0;
    int status =
        ITunesDB_ImportCachedString(reader, 1, mhod_type, table.cache, &token, 1, 1);
    int cursor = BufferedFile_GetPosition(file, &end);
    if (cursor || end < start || end - start > body_bytes)
        return cursor ? cursor : -0xd0;
    /* The padding the decode left, also after a failed optional field. */
    int trailing = ITunesDB_SkipImportBytes(
        reader, (int32_t)(body_bytes - (uint32_t)(end - start)));
    if (trailing)
        return trailing;
    if (status)
        token = 0;
    if (table.pending.record != record)
        flush();
    table.pending.record = record;
    unsigned which = mhod_type == MHOD_SORT_ALBUM_ARTIST ? SORT_ALBUM_ARTIST
                     : mhod_type == MHOD_SORT_ARTIST     ? SORT_ARTIST
                                                         : TOKEN;
    table.pending.tokens[which] = token;
    return 0;
}

void fields_destroy(void *track_data)
{
    if (track_data == table.owner) {
        clear();
        table.owner = table.cache = NULL;
    }
}

int fields_imported(void)
{
    return table.owner != NULL;
}

static const uint32_t *lookup(const void *record)
{
    if (!record || !table.sealed || !table.count ||
        *(void *const *)record != table.owner)
        return NULL;
    const uint32_t *id = persistent_id(record);
    if (table.slots) {
        uint32_t offset = id[0] - table.first_id;
        if (id[1] != table.id_high || offset >= table.span)
            return NULL;
        uint16_t slot = table.slots[offset];
        return slot ? table.dense_tokens[slot - 1] : NULL;
    }
    uint32_t low = 0, high = table.count;
    while (low < high) {
        uint32_t middle = low + (high - low) / 2;
        if (before(&table.rows[middle], id))
            low = middle + 1;
        else
            high = middle;
    }
    const struct row *row = &table.rows[low];
    return low < table.count && row->id_high == id[1] && row->id_low == id[0]
               ? row->tokens
               : NULL;
}

static int bytes_equal(const void *a, const void *b, uint32_t n)
{
    const uint8_t *pa = a, *pb = b;
    for (uint32_t i = 0; i < n; i++)
        if (pa[i] != pb[i])
            return 0;
    return 1;
}

enum { SHARED_AA_SLOTS = 512 };
static struct {
    void *owner;
    uint32_t display_token;
    uint32_t artist_token;
} shared_aa_cache[SHARED_AA_SLOTS];

static uint32_t shared_album_artist_token(const void *record)
{
    uint32_t display = RV_FIELD(record, MediaRecord_display_artist, uint32_t);
    if (!display)
        return 0;
    void *track_data = RV_FIELD(record, 0, void *);
    if (!track_data)
        return 0;
    unsigned slot = (display * 2654435761u) & (SHARED_AA_SLOTS - 1);
    if (shared_aa_cache[slot].owner == track_data &&
        shared_aa_cache[slot].display_token == display)
        return shared_aa_cache[slot].artist_token;

    void *da_text = NULL;
    uint32_t da_bytes = 0;
    if (StringCache_GetTokenView((uint8_t *)track_data + TrackData_display_artist_cache,
                                 display, &da_text, &da_bytes) ||
        !da_text || !da_bytes)
        return 0;

    /* Fast check: if display_artist matches MediaRecord_artist, return it directly. */
    void *ac = (uint8_t *)track_data + TrackData_artist_cache;
    uint32_t rec_artist = RV_FIELD(record, MediaRecord_artist, uint32_t);
    if (rec_artist) {
        void *a_text = NULL;
        uint32_t a_bytes = 0;
        if (!StringCache_GetTokenView(ac, rec_artist, &a_text, &a_bytes) &&
            a_text && a_bytes == da_bytes && bytes_equal(a_text, da_text, da_bytes)) {
            shared_aa_cache[slot].owner = track_data;
            shared_aa_cache[slot].display_token = display;
            shared_aa_cache[slot].artist_token = rec_artist;
            return rec_artist;
        }
    }

    /* Read-only lookup of the pre-interned Album Artist token in TrackData_artist_cache
     * (safe while TrackData_AcquireStringCaches holds read access!). */
    uint32_t found = 0;
    uint32_t count = RV_FIELD(ac, 0x1c, uint32_t);
    for (uint32_t tok = 1; tok <= count; tok++) {
        void *a_text = NULL;
        uint32_t a_bytes = 0;
        if (!StringCache_GetTokenView(ac, tok, &a_text, &a_bytes) &&
            a_text && a_bytes == da_bytes && bytes_equal(a_text, da_text, da_bytes)) {
            found = tok;
            break;
        }
    }
    shared_aa_cache[slot].owner = track_data;
    shared_aa_cache[slot].display_token = display;
    shared_aa_cache[slot].artist_token = found;
    return found;
}
uint32_t fields_token(const void *record)
{
    if (!record)
        return 0;
    const uint32_t *tokens = lookup(record);
    if (tokens)
        return tokens[TOKEN];
    return shared_album_artist_token(record);
}

uint32_t fields_sort_token(const void *record, int album_artist)
{
    const uint32_t *tokens = lookup(record);
    return tokens ? tokens[album_artist ? SORT_ALBUM_ARTIST : SORT_ARTIST] : 0;
}

uint32_t fields_read(const void *record, uint16_t *text, uint32_t max_units)
{
    uint32_t token = fields_token(record);
    if (!token || token == RV_FIELD(record, MediaRecord_artist, uint32_t) ||
        !max_units || max_units > INT32_MAX / 2)
        return 0;
    void *cache = table.cache;
    if (!cache) {
        void *track_data = RV_FIELD(record, 0, void *);
        if (!track_data)
            return 0;
        cache = (uint8_t *)track_data + TrackData_artist_cache;
    }
    uint32_t bytes = 0;
    if (StringCache_ReadToken(cache, token, text, &bytes, max_units * 2))
        return 0;
    uint32_t units = bytes / 2;
    if (units && text[units - 1] >= 0xd800 && text[units - 1] <= 0xdbff)
        units--;
    return units;
}

uint32_t fields_count(void)
{
    return table.count;
}
