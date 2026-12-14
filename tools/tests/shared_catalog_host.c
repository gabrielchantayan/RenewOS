/* SPDX-License-Identifier: GPL-3.0-only */
/* Exercise the actual packed RNWC reader/writer in an isolated temp folder.
 * Only the volume-0 cache is writable; an audio or Apple DB write fails. */
#define _Static_assert(condition, message) _Static_assert(sizeof(void *) != 4 || (condition), message)
#include "payload/osos.h"
#include "payload/rvx/internal.h"
#include "rvx-sdk/osos-2.0.5.h"
#include "rvx-sdk/rv_libc.h"
#undef _Static_assert
#include <assert.h>
#include <errno.h>
#include <time.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static const char *local(const struct osos_path *p)
{
    assert(!p->volume);
    if (!strcmp(p->text, "/RenewOS/shared_catalog.idx"))
        return "shared_catalog.idx";
    assert(!strcmp(p->text, "/RenewOS/shared_catalog.bak"));
    return "shared_catalog.bak";
}
static unsigned writes, short_write;

static int file_delete(const struct osos_path *p)
{
    return !remove(local(p)) ? 0 : errno == ENOENT ? -43 : -1;
}
static int file_open(const struct osos_path *p, unsigned mode, void **file)
{
    *file = fopen(local(p), mode == 1 ? "rb" : "wb");
    return *file ? 0 : errno == ENOENT ? -43 : -1;
}
static int file_size(FILE *f, uint32_t *bytes)
{
    if (fseek(f, 0, SEEK_END)) return -1;
    *bytes = ftell(f);
    return fseek(f, 0, SEEK_SET);
}
static int file_read(FILE *f, void *out, unsigned n, uint32_t *got)
{
    *got = fread(out, 1, n, f);
    return ferror(f);
}
static int file_write(FILE *f, const void *data, unsigned n, uint32_t *wrote)
{
    if (++writes == short_write)
        n /= 2;
    *wrote = fwrite(data, 1, n, f);
    return ferror(f);
}
#define osos_file_open file_open
#define osos_file_size file_size
#define osos_file_read file_read
#define osos_file_write file_write
#define osos_file_delete file_delete
#define osos_file_close fclose
#define osos_import_alloc malloc
#define osos_import_free free
#undef NATIVE_CALL
#define NATIVE_CALL(name) name
static uint32_t buttons;
#undef ADDR_WheelState
#define ADDR_WheelState ((uintptr_t)&buttons - WheelState_buttons)
#include "payload/rvx/shared_catalog.c"

/* Host pointers are wider: the 32-bit master + handle offsets end in
 * 0xc, so place their synthetic owner four bytes into the allocation. */
static _Alignas(8) uint8_t storage[0x928], master_space[32], record[0x120];
static uint8_t *const owner = storage + 4;
static unsigned clock_reads, audio_opens, imported;
static uint32_t ticks = UINT32_MAX - 3;
static uint32_t counts[5][4], *handles[5];
static const unsigned caches[] = {
    TrackData_artist_cache, TrackData_display_artist_cache, TrackData_album_cache,
    TrackData_genre_cache, TrackData_kind_cache,
};

static void reset_native(void)
{
    memset(storage, 0, sizeof storage);
    memset(counts, 0, sizeof counts);
    for (unsigned i = 0; i < 5; i++) {
        handles[i] = counts[i];
        RV_FIELD(owner + caches[i], StringCache_flags, uint32_t) = StringCacheFlags_Counted;
        RV_FIELD(owner + caches[i], StringCache_ref_counts, uint32_t **) = &handles[i];
    }
    RV_FIELD(owner, TrackData_master_list, void *) = master_space + 4;
    RV_FIELD(master_space + 4, MediaList_track_data, void *) = owner;
    RV_FIELD(owner, TrackData_flags_20, uint8_t) = 4;
    imported = audio_opens = writes = 0;
}

struct song {
    const char *name;
    uint32_t date;
    unsigned revision;
    int compilation;
    int result;
    unsigned kind;
};
static const struct song *songs, *current;
static unsigned song_count;
static int expected_codecs;
static enum rvx_music_tree_result tree_result;
Pkg *rvx_packages;

uint32_t Clock_GetMicroseconds(void) { return ticks++; }
uint32_t cfw_rvx_lock(void) { return 0; }
void cfw_rvx_unlock(uint32_t irq) { assert(!irq); }
void rvx_boot_log(const char *text) { (void)text; }
void rvx_boot_log_u32(const char *prefix, uint32_t count) { (void)prefix; (void)count; }
void rvx_boot_log_pair(const char *prefix, uint32_t a, uint32_t b)
{
    (void)prefix; (void)a; (void)b;
}
uint32_t TrackData_SetChanged(void *data, uint32_t changed)
{
    assert(data == owner && changed == 1);
    return 0;
}
void rvx_shared_paths_clear(void *data) { assert(data == owner); }

void *SongRecord_Allocate(void *data, uint32_t kind, uint32_t flags, uint32_t date)
{
    assert(data == owner && kind == 0x46494c45 && !flags);
    memset(record, 0, sizeof record);
    if (!date)
        date = 42 + clock_reads++;
    RV_FIELD(record, MediaRecord_date_added, uint32_t) = date;
    RV_FIELD(record, MediaRecord_flags_15, uint8_t) = 0xff;
    return record;
}
void SongRecord_Destroy(void *r) { (void)r; assert(0); }
int StringCache_Insert(void *cache, const void *text, uint32_t n, uint32_t *token)
{
    if (cache == owner + TrackData_title_cache) {
        const uint16_t expected[] = {'W', 'a', 'r', 'm'};
        assert(n == sizeof expected && !memcmp(text, expected, n));
        *token = imported + 1;
        return 0;
    }
    for (unsigned i = 0; i < 5; i++) {
        if (cache != owner + caches[i])
            continue;
        *token = 1;
        if (i < 2) {
            const uint16_t a[] = {'A', 0xd834, 0xdd1e};
            const uint16_t b[] = {'B', 0xd834, 0xdd1e};
            if (n == sizeof b && !memcmp(text, b, n))
                *token = 2;
            else
                assert(n == sizeof a && !memcmp(text, a, n));
        }
        handles[i][*token - 1]++;
        return 0;
    }
    assert(0);
    return -1;
}
int rvx_shared_path_set(void *r, const char *name, unsigned length, int lossless)
{
    assert(r == record && !lossless);
    if (current && current->name[0] == '/')
        assert(!strcmp(name, current->name));
    else
        assert(!strncmp(name, "/Music/", 7));
    assert(length == strlen(name));
    return 1;
}
struct MediaEntry *MediaList_AddRecordEntry(struct MediaList *list, void *r, void *cursor)
{
    (void)list;
    assert(!cursor && r == record);
    assert(RV_FIELD(r, MediaRecord_date_added, uint32_t) == (current ? current->date : 42));
    assert(RV_FIELD(r, MediaRecord_length_ms, uint32_t) == 120000);
    assert(RV_FIELD(r, MediaRecord_sample_rate, float) == 44100);
    assert(RV_FIELD(r, MediaRecord_flags_15, uint8_t) ==
           (current && current->compilation ? 7 : 5));
    if (current) {
        unsigned artist = current->name[0] == 'b' ? 2 : 1;
        assert(RV_FIELD(r, MediaRecord_artist, uint32_t) == artist);
        assert(RV_FIELD(r, MediaRecord_display_artist, uint32_t) == artist);
        unsigned kind = current->kind ? current->kind : MediaKind_Music;
        assert(RV_FIELD(r, MediaRecord_media_kind, uint32_t) == kind);
        assert(RV_FIELD(r, MediaRecord_date_modified, uint32_t) ==
               (kind == MediaKind_Music ? 0 : 3792009600u));
        int aac = !strstr(current->name, ".mp3");
        assert(RV_FIELD(r, 0xf8, uint32_t) == (aac ? 2112 : 576));
        assert(RV_FIELD(r, 0xfc, uint32_t) == (aac ? 0 : 100));
        assert(RV_FIELD(r, 0x100, uint64_t) == 5292000 && !RV_FIELD(r, 0x108, uint32_t));
    }
    imported++;
    return r;
}
int rvx_shared_track_read(const struct osos_path *path, unsigned extension, int codecs,
                          struct shared_track *t)
{
    int aac = shared_audio_type(path->text + extension, 3, codecs) == SHARED_AAC;
    assert((aac || !strcmp(path->text + extension, "mp3")) && !codecs);
    audio_opens++;
    if (!current)
        return -1; /* Simulated unreadable replacement. */
    *t = (struct shared_track){
        .title = "Warm", .artist = "A\xf0\x9d\x84\x9e", .album = "Shared", .genre = "Jazz",
        .size = 1032014, .duration_ms = 120000, .sample_rate = 44100,
        .compilation = current->compilation, .format = aac ? SHARED_AAC : SHARED_MP3,
        .year = 2024, .month = 2, .day = 29,
        .pregap = aac ? 2112 : 576, .postgap = aac ? 0 : 100, .sample_count = 5292000,
    };
    if (current->name[0] == 'b')
        t->artist[0] = 'B';
    return current->result;
}

enum rvx_music_tree_result rvx_music_tree_walk(rvx_music_tree_visit_fn visit,
                                              rvx_music_tree_cancel_fn cancelled,
                                              void *context, rvx_music_tree_filter_fn filter)
{
    (void)cancelled;
    assert(filter(context, "audio.flac", 10, 6) == !!(expected_codecs & SHARED_ALLOW_FLAC));
    assert(filter(context, "audio.ogg", 9, 6) == !!(expected_codecs & SHARED_ALLOW_OGG));
    assert(filter(context, "audio.opus", 10, 6) == !!(expected_codecs & SHARED_ALLOW_OGG));
    const char *excluded[] = {"cover.jpg", "._song.mp3", "._book.m4b", "protected.m4p", "movie.m4v"};
    for (unsigned i = 0; i < sizeof excluded / sizeof *excluded; i++) {
        const char *s = excluded[i];
        assert(!filter(context, s, strlen(s), strrchr(s, '.') + 1 - s));
    }
    for (unsigned i = 0; i < song_count; i++) {
        current = &songs[i];
        struct osos_path path = {0};
        snprintf(path.text, sizeof path.text, "%s%s",
                 current->name[0] == '/' ? "" : "/Music/", current->name);
        unsigned n = strlen(path.text), name = strrchr(path.text, '/') + 1 - path.text;
        uint32_t meta[] = {1032014, current->revision, 10};
        if (filter(context, path.text + name, n - name, n - name - 3) &&
            visit(context, &path, n, name, n - 3, meta))
            return RVX_MUSIC_TREE_CANCELLED;
    }
    current = NULL;
    return tree_result;
}

static void append(struct cache *c, const char *name, const char *title, const uint32_t meta[3])
{
    struct row row = {
        .entry = {
            .size = meta[0], .path_len = strlen(name), .lengths = {strlen(title)},
            .format = SHARED_MP3, .duration_ms = 120000, .sample_rate = 44100,
            .date_added = 42, .stamp = digest(2166136261u, meta, 12),
        },
        .text = {title, "", "", "", ""},
    };
    cache_store(c, name, &row);
    c->count++;
}

static int lookup(struct cache *c, const char *name, const uint32_t meta[3], const char *title)
{
    struct row row;
    if (!cache_find(c, name, strlen(name), &row.entry) ||
        row.entry.stamp != digest(2166136261u, meta, 12))
        return 0;
    unsigned len = row.entry.lengths[TITLE];
    assert(len == strlen(title) && !memcmp(c->data + c->next - len, title, len));
    assert(row.entry.duration_ms == 120000);
    return 1;
}

static void warm_cache(const uint32_t meta[3])
{
    struct cache out = {0};
    struct import scan = {.track_data = owner};
    struct osos_path live = {0};
    char *path = live.text;
    for (unsigned i = 0; i < 8165; i++) {
        snprintf(path, sizeof live.text, "/Music/Artist %u/Album %u/%u.mp3", i / 30, i / 10, i);
        append(&out, path, "Warm", meta);
    }
    cache_save(&out, 0);
    cache_free(&out);
    reset_native();
    unsigned rtc_before = clock_reads;
    clock_t start = clock();
    cache_load(&scan.cache);
    for (unsigned i = 0; i < 8165; i++) {
        snprintf(path, sizeof live.text, "/Music/Artist %u/Album %u/%u.mp3", i / 30, i / 10, i);
        assert(!add_track(&scan, &live, strlen(path), strrchr(path, '/') + 1 - path,
                          strlen(path) - 3, meta));
    }
    cache_save(&scan.cache, 0);
    assert(!writes && !audio_opens && !scan.cache.index && scan.stats.hits == 8165 &&
           imported == 8165 && clock_reads == rtc_before);
    assert(!scan.cache.pages && !scan.cache.first && counts[4][0] == 8165);
    printf("8165 RNWC hits, 0 RTC/audio reads/writes, %.2f ms host CPU (native adapters)\n",
           1000.0 * (clock() - start) / CLOCKS_PER_SEC);
    uint32_t edited[] = {meta[0], meta[1] + 1, meta[2]};
    assert(!add_track(&scan, &live, strlen(path), strrchr(path, '/') + 1 - path,
                      strlen(path) - 3, edited));
    assert(audio_opens == 1 && scan.stats.partial == RV_SHARED_PARTIAL_READ);
    free_import(&scan);

    /* A change near the beginning must not copy the long unchanged tail. */
    struct cache changed = {0};
    cache_load(&changed);
    struct cache_entry first;
    const char *one = "/Music/Artist 0/Album 0/0.mp3";
    assert(cache_find(&changed, one, strlen(one), &first));
    unsigned tail = changed.next;
    append(&changed, one, "Edited", edited);
    for (unsigned i = 1; i < changed.records; i++) {
        struct cache_entry e;
        snprintf(path, sizeof live.text, "/Music/Artist %u/Album %u/%u.mp3", i / 30, i / 10, i);
        const uint8_t *hit = cache_find(&changed, path, strlen(path), &e);
        assert(hit);
        cache_append(&changed, hit, changed.data + changed.next - hit);
        changed.count++;
    }
    assert(changed.pages && !changed.pages->next && changed.first == changed.last);
    assert(changed.first->used == 2 && changed.first->spans[1].data == changed.data + tail);
    cache_save(&changed, 0);
    cache_free(&changed);
    struct cache saved = {0};
    cache_load(&saved);
    assert(lookup(&saved, one, edited, "Edited"));
    assert(lookup(&saved, path, meta, "Warm"));
    cache_free(&saved);
}

static struct rv_shared_stats run_import(const struct song *files, unsigned n)
{
    songs = files;
    song_count = n;
    reset_native();
    assert(rvx_shared_catalog_import(owner));
    struct rv_shared_stats s;
    assert(rv_shared_catalog_stats(&s) && s.added == imported && s.parsed == audio_opens);
    assert(s.total_us >= s.load_us + s.walk_us + s.native_us + s.lookup_us + s.parse_us + s.save_us);
    assert(s.lookup_us >= s.utf8_us && s.strings_us >= s.utf16_us);
    assert(s.native_us >= s.strings_us + s.alloc_us + s.list_us + s.paths_us);
    return s;
}

static void import_history(void)
{
    struct rv_shared_stats s;
    assert(!rv_shared_catalog_stats(&s));
    struct song files[] = {
        {"a.mp3", 42, 1, 1, 1}, {"b.mp3", 42, 1, 0, 1}, {"c.mp3", 42, 1, 1, 1},
        {"new.m4a", 43, 2, 0, 1}, {"bad.mp3", 0, 2, 0, -1},
    };
    s = run_import(files, 3);
    assert(writes && clock_reads == 1 && s.added == 3 && !s.hits && !s.partial);
    assert(counts[0][0] == 2 && counts[0][1] == 1 && counts[1][0] == 2);
    assert(s.strings_reused == 8 && s.strings_inserted == 10);
    s = run_import(files, 3);
    assert(!writes && !audio_opens && clock_reads == 1 && s.hits == 3 && s.utf8_us);

    /* A matching optional id cannot add codec support. At the same time,
     * a first-party decoder works with no optional extensions installed. */
    Pkg ogg = {.id = "ogg", .state = 2};
    Pkg flac = {.id = "flac", .state = 2, .system = 1, .next = &ogg};
    rvx_packages = &flac;
    expected_codecs = SHARED_ALLOW_FLAC;
    run_import(files, 3);
    ogg.system = 1;
    expected_codecs |= SHARED_ALLOW_OGG;
    run_import(files, 3);
    flac.state = 3;
    expected_codecs = SHARED_ALLOW_OGG;
    run_import(files, 3);
    rvx_packages = NULL;
    expected_codecs = 0;
    files[0].revision++;
    files[0].compilation = 0;
    s = run_import(files, 4);
    assert(writes && clock_reads == 2 && s.hits == 2 && audio_opens == 2);
    s = run_import(files, 4);
    assert(!writes && !audio_opens && s.hits == 4);
    buttons = WheelButton_Previous;
    s = run_import(files, 4);
    assert(writes && audio_opens == 4 && clock_reads == 2 && !s.hits);
    buttons = 0;
    s = run_import(files, 5);
    assert(!writes && s.hits == 4 && s.skipped == 1 && s.partial == RV_SHARED_PARTIAL_READ);
    tree_result = RVX_MUSIC_TREE_UNAVAILABLE;
    s = run_import(files, 2);
    assert(!writes && s.partial == RV_SHARED_PARTIAL_TREE);
    tree_result = RVX_MUSIC_TREE_COMPLETE;
    files[4] = files[2];
    s = run_import(files, 5);
    assert(!writes && s.duplicates == 1 && s.added == 4 && s.hits == 4 && !s.partial);
    files[0].revision++;
    short_write = 2;
    s = run_import(files, 4);
    assert(s.partial == RV_SHARED_PARTIAL_CACHE && s.added == 4);
    short_write = 0;
    files[0].revision--;
    s = run_import(files, 4);
    assert(!writes && !audio_opens && s.hits == 4 && !s.partial);
}

static void expect_tag(const struct row *r, enum tag tag, const char *value)
{
    assert(r->entry.lengths[tag] == strlen(value));
    assert(!memcmp(r->text[tag], value, strlen(value)));
}

static struct row parse_path(const char *path, const struct shared_track *track)
{
    struct row row;
    unsigned n = strlen(path), ext = strrchr(path, '.') + 1 - path;
    parsed_row(&row, track, path, n, strrchr(path, '/') + 1 - path, ext,
               0, 42, media_kind(path, n, ext));
    return row;
}

static void spoken_import(void)
{
    struct shared_track track = {0};
    struct row r = parse_path("/Audiobook/Zoë/Book/01. Arrival.mp3", &track);
    expect_tag(&r, ALBUM, "Book");
    expect_tag(&r, ARTIST, "Zoë");
    expect_tag(&r, TITLE, "01. Arrival");
    r = parse_path("/Audiobooks/Part One.m4b", &track);
    expect_tag(&r, ALBUM, "Part One");
    expect_tag(&r, ARTIST, "");
    r = parse_path("/Loose.m4b", &track);
    expect_tag(&r, ALBUM, "Loose");
    r = parse_path("/Podcasts/Show/Season 1/Intro.mp3", &track);
    expect_tag(&r, ALBUM, "Show");
    expect_tag(&r, TITLE, "Intro");
    strcpy(track.artist, "Host");
    r = parse_path("/Podcasts/Intro.mp3", &track);
    expect_tag(&r, ALBUM, "Host");
    strcpy(track.album, "Tagged");
    r = parse_path("/Audiobooks/Author/Book/Chapter.mp3", &track);
    expect_tag(&r, ARTIST, "Host");
    expect_tag(&r, ALBUM, "Tagged");

    struct song files[] = {
        {"/Podcasts/News/today.mp3", 42, 1, 0, 1, MediaKind_Podcast},
        {"/pODcaSt/mixed.M4b", 0, 1, 1, 1, MediaKind_Podcast},
        {"/AudioBOOK/a.mp3", 0, 1, 0, 1, MediaKind_Audiobook},
        {"/audiobooks/author/book/01.MP4", 0, 1, 0, 1, MediaKind_Audiobook},
        {"/Music/Elsewhere.M4B", 0, 1, 0, 1, MediaKind_Audiobook},
        {"/file.m4b", 0, 1, 0, 1, MediaKind_Audiobook},
        {"/Audiobookshelf/a.mp3", 0, 1, 0, 1, MediaKind_Music},
        {"/Podcasting/news.mp3", 0, 1, 0, 1, MediaKind_Music},
        {"/Music/Podcasts/song.mp3", 0, 1, 0, 1, MediaKind_Music},
        {"/Music/Audiobook/song.mp4", 0, 1, 0, 1, MediaKind_Music},
    };
    unsigned n = sizeof files / sizeof *files;
    for (unsigned i = 1; i < n; i++)
        files[i].date = 42 + clock_reads;
    /* Upgrade: retain v4 first-seen history but refresh spoken metadata. */
    assert(!remove("shared_catalog.idx") && !remove("shared_catalog.bak"));
    struct cache old = {0};
    append(&old, files[0].name, "Old title", (uint32_t[]){1032014, 1, 10});
    struct cache_header h = {CACHE_MAGIC, 4, 0, 0, 1};
    h.digest = digest(cache_seed(&h), old.pages->buf, old.pages->used);
    FILE *f = fopen("shared_catalog.idx", "wb");
    assert(f && fwrite(&h, sizeof h, 1, f) == 1);
    assert(fwrite(old.pages->buf, old.pages->used, 1, f) == 1 && !fclose(f));
    cache_free(&old);
    struct rv_shared_stats s = run_import(files, n);
    assert(!s.partial && s.added == n && s.parsed == n && writes);
    s = run_import(files, n);
    assert(!s.partial && s.hits == n && !audio_opens && !writes);
}

int main(void)
{
    const uint32_t old[] = {1032014, 45, 10}, newer[] = {1032014, 55, 10};
    struct cache out = {0}, input = {0}, updated = {0}, bad = {0};
    append(&out, "/first.mp3", "First", old);
    append(&out, "/last.mp3", "Last", old);
    cache_save(&out, 0);
    cache_free(&out);
    cache_load(&input);
    assert(lookup(&input, "/last.mp3", old, "Last"));
    assert(!lookup(&input, "/last.mp3", newer, "Last"));
    assert(!lookup(&input, "/moved.mp3", old, "Last"));
    assert(lookup(&input, "/first.mp3", old, "First"));
    writes = 0;
    input.prefix = input.size;
    input.count = 2;
    cache_save(&input, 0);
    assert(!writes);
    /* Drop the removed tail and append a renamed song. */
    input.prefix = sizeof(struct cache_entry) + strlen("/first.mp3First");
    input.count = 1;
    append(&input, "/moved.mp3", "New", newer);
    cache_save(&input, 0);
    cache_free(&input);
    cache_load(&updated);
    assert(lookup(&updated, "/first.mp3", old, "First"));
    assert(lookup(&updated, "/moved.mp3", newer, "New"));
    assert(!lookup(&updated, "/last.mp3", old, "Last"));
    /* The new slot must survive a short write to the former primary. */
    updated.prefix = updated.size;
    updated.count = 2;
    append(&updated, "/incomplete.mp3", "Never", old);
    writes = 0;
    short_write = 3;
    cache_save(&updated, 0);
    assert(writes == short_write);
    short_write = 0;
    cache_free(&updated);
    struct cache retained = {0};
    cache_load(&retained);
    assert(lookup(&retained, "/moved.mp3", newer, "New"));
    assert(!lookup(&retained, "/incomplete.mp3", old, "Never"));
    retained.prefix = retained.size;
    retained.count = 2;
    append(&retained, "/third.mp3", "Third", old);
    cache_save(&retained, 0);
    cache_free(&retained);
    FILE *f = fopen("shared_catalog.idx", "r+b");
    assert(f && !fseek(f, -1, SEEK_END));
    int last = fgetc(f);
    assert(last >= 0 && !fseek(f, -1, SEEK_END));
    fputc(last ^ 1, f);
    fclose(f);
    cache_load(&bad);
    assert(lookup(&bad, "/moved.mp3", newer, "New"));
    assert(!lookup(&bad, "/third.mp3", old, "Third"));
    cache_free(&bad);
    assert(!remove("shared_catalog.bak"));
    struct cache corrupt = {0};
    cache_load(&corrupt);
    assert(!lookup(&corrupt, "/first.mp3", old, "First"));
    cache_free(&corrupt);

    /* Older eligibility rules must not admit an unsupported FLAC, even for
     * a matching file stamp and an otherwise valid payload. */
    struct cache legacy = {0};
    append(&legacy, "/old.mp3", "Old", old);
    for (unsigned version = 1; version <= 3; version++) {
        unsigned bytes = legacy.pages->used;
        struct cache_header hdr = {CACHE_MAGIC, version, 0, 0, 1};
        hdr.digest = digest(version < 3 ? 2166136261u : cache_seed(&hdr), legacy.pages->buf, bytes);
        f = fopen("shared_catalog.idx", "wb");
        assert(f && fwrite(&hdr, sizeof hdr, 1, f) == 1);
        assert(fwrite(legacy.pages->buf, bytes, 1, f) == 1 && !fclose(f));
        struct cache migrated = {0};
        cache_load(&migrated);
        assert(!lookup(&migrated, "/old.mp3", old, "Old"));
        cache_free(&migrated);
    }
    /* Correct digest but invalid native trim arithmetic: never feed an
     * overflowing sample count from a malformed snapshot to the player. */
    struct cache_entry invalid;
    memcpy(&invalid, legacy.pages->buf, sizeof invalid);
    invalid.sample_count = UINT32_MAX;
    invalid.postgap = 1;
    memcpy(legacy.pages->buf, &invalid, sizeof invalid);
    cache_save(&legacy, 0);
    cache_free(&legacy);
    struct cache rejected = {0};
    cache_load(&rejected);
    assert(!rejected.data);
    cache_free(&rejected);
    assert(!remove("shared_catalog.idx"));
    import_history();
    assert(!remove("shared_catalog.idx"));
    warm_cache(old);
    spoken_import();
    return 0;
}
