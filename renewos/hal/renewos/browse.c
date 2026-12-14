/* SPDX-License-Identifier: GPL-3.0-only */
#include "browse.h"
#include "art_worker.h"

#ifdef __arm__
#include "../../../payload/rvx/directory.h"
#include "rv_libc.h"
#else
#include <dirent.h>
#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#endif

struct decade {
    uint16_t start;
    char title[6]; /* "1980s" */
};

/* One mounted library. Filesystem discovery and the shared path index are
 * lazy; neither is needed to browse the ordinary library views. */
static struct {
    rv_extension_handle self;
    const struct rdb *db;
    ui_library_t *lib;
    void *indices;
    uint16_t *albums, *flow, *songs;
    struct rv_sort_choices choices; /* All three album views use RV_ALBUM_* here. */
    uint32_t *years, *album_dates, *song_dates;
    ui_playlist_t *lists;
    unsigned list_capacity;
    unsigned first_decade, fixed_count;
    struct decade *decades;
    const struct art_worker *worker;
    void (*notice)(const char *);
    uint16_t *path_table;
    unsigned path_mask;
    ui_playlist_t *loaded;
    uint16_t *queue;
    unsigned queue_capacity;
} browse;

static void *allocate(size_t bytes)
{
#ifdef __arm__
    return rv_alloc(browse.self, bytes);
#else
    return calloc(1, bytes);
#endif
}

static void release(void *p)
{
#ifdef __arm__
    if (p) rv_free(browse.self, p);
#else
    free(p);
#endif
}

/* RDB artist_tracks is grouped by album ID. Merge that ordered stream with
 * the matching Album Artist's albums to retain both guest and primary credits.
 * Duplicate tracks and overlapping credits produce only one album row. */
static int artist_lists(const struct rdb *db, ui_index_t *out, uint16_t *ids)
{
    unsigned aa = 0, used = 0;
    for (unsigned i = 0; i < db->artist_count; i++) {
        const struct rdb_artist *artist = &db->artists[i];
        const char *name = rdb_str(db, artist->name_off);
        unsigned a = 0, end = 0;
        while (aa < db->album_artist_count) {
            const struct rdb_album_artist *credit = &db->album_artists[aa];
            int cmp = rdb_strcasecmp_utf8(rdb_str(db, credit->name_off), name);
            if (cmp > 0) break;
            aa++;
            if (!cmp) {
                a = credit->first_album;
                end = a + credit->album_count;
                break;
            }
        }
        unsigned start = used, t = artist->first_track_idx;
        unsigned last = t + artist->track_count;
        while (t < last || a < end) {
            unsigned track_album = t < last ? db->tracks[db->artist_tracks[t]].album_id : UINT32_MAX;
            unsigned credit_album = a < end ? db->album_artist_albums[a] : UINT32_MAX;
            if (track_album <= credit_album) t++;
            if (credit_album <= track_album) a++;
            unsigned album = track_album < credit_album ? track_album : credit_album;
            if (used != start && ids[used - 1] == album) continue;
            if (used >= db->track_count + db->album_count || used - start >= db->album_count)
                return 0;
            ids[used++] = (uint16_t)album;
        }
        out[i] = (ui_index_t){ids + start, 0, (uint16_t)(used - start)};
    }
    return 1;
}

static int build_indices(const struct rdb *db, ui_library_t *lib)
{
    if (db->track_count != lib->track_count || db->album_count != lib->album_count ||
        db->artist_count != lib->artist_count || db->album_artist_count != lib->album_artist_count ||
        db->genre_count > UINT16_MAX) return 0;
    unsigned n = db->track_count, albums = db->album_count;
    if (!n) return 1;
    /* One allocation: naturally aligned views first, then compact 16-bit IDs.
     * Temporarily use the final artist list storage as the RDB -> UI inverse. */
    size_t bytes = (db->artist_count + db->album_artist_count) * sizeof(ui_index_t) +
                   db->genre_count * sizeof(ui_genre_t) + (3 * n + 2 * albums) * sizeof(uint16_t);
    browse.indices = allocate(bytes);
    if (!browse.indices) return 0;
    ui_index_t *artists = browse.indices, *credits = artists + db->artist_count;
    ui_genre_t *genres = (ui_genre_t *)(credits + db->album_artist_count);
    uint16_t *titles = (uint16_t *)(genres + db->genre_count);
    uint16_t *tracks = titles + n, *aa = tracks + n, *inverse = aa + albums;
    for (unsigned i = 0; i < n; i++) {
        uint32_t id = db->album_tracks[i];
        if (inverse[id]) return 0; /* album_tracks must be a permutation */
        inverse[id] = (uint16_t)(i + 1);
    }
    for (unsigned i = 0; i < n; i++) {
        titles[i] = inverse[db->title_order[i]] - 1;
        tracks[i] = inverse[db->genre_tracks[i]] - 1;
    }
    for (unsigned i = 0; i < db->genre_count; i++) {
        const struct rdb_genre *g = &db->genres[i];
        genres[i].name = rdb_str(db, g->name_off);
        genres[i].tracks = (ui_index_t){tracks, (uint16_t)g->first_track_idx, (uint16_t)g->track_count};
    }
    for (unsigned i = 0; i < albums; i++) aa[i] = (uint16_t)db->album_artist_albums[i];
    for (unsigned i = 0; i < db->album_artist_count; i++) {
        const struct rdb_album_artist *a = &db->album_artists[i];
        credits[i] = (ui_index_t){aa, (uint16_t)a->first_album, (uint16_t)a->album_count};
    }
    if (!artist_lists(db, artists, inverse)) return 0;
    browse.songs = titles;
    lib->title_order = titles;
    lib->genres = genres;
    lib->genre_count = (uint16_t)db->genre_count;
    lib->artist_albums = artists;
    lib->album_artist_albums = credits;
    return 1;
}

/* OSOS legacy volume-0 paths have 258 bytes including the terminator. A line
 * may be longer before removing a BOM, drive prefix or dot components. */
enum { PATH_BYTES = 258, LINE_BYTES = 512, BLOCK_BYTES = 4096 };
struct line_reader {
    char block[BLOCK_BYTES];
    char line[LINE_BYTES];
};

typedef int (*line_fn)(char *line, void *arg);

/* An unopened optional Rockbox config is normal. A failure after opening
 * it (including allocating the reader) should not hide a custom directory. */
enum { NOT_OPENED = -2 };
static int read_lines(const char *path, line_fn consume, void *arg)
{
#ifdef __arm__
    struct { uint16_t volume; char text[PATH_BYTES]; } legacy = {0};
    memcpy(legacy.text, path, strlen(path) + 1);
    void *file;
    if (File_OpenLegacyPath(&legacy, 0x64617461u, 1, &file)) return NOT_OPENED;
    uint32_t left;
    int status = File_GetLegacyHandleSize(file, &left) ? -1 : 0;
#else
    /* The host integration test uses its own directory as the volume root. */
    FILE *file = fopen(path + 1, "rb");
    if (!file) return errno == ENOENT ? NOT_OPENED : -1;
    int status = 0;
#endif
    struct line_reader *reader = allocate(sizeof(*reader));
    if (!reader) status = -1;
    unsigned used = 0;
    while (!status) {
#ifdef __arm__
        if (!left) break;
        uint32_t got, want = left < BLOCK_BYTES ? left : BLOCK_BYTES;
        if (File_ReadLegacyHandle(file, reader->block, want, 0, &got) || !got) {
            status = -1;
            break;
        }
        left -= got;
#else
        size_t got = fread(reader->block, 1, BLOCK_BYTES, file);
        if (!got) {
            if (ferror(file)) status = -1;
            break;
        }
#endif
        for (unsigned i = 0; i < got; i++) {
            char c = reader->block[i];
            if (c == '\n' || c == '\r') {
                if (used && used < LINE_BYTES) {
                    reader->line[used] = 0;
                    status = consume(reader->line, arg);
                    if (status) break;
                }
                used = 0;
            } else if (!c) {
                used = LINE_BYTES; /* binary data: skip the entire line */
            } else if (used < LINE_BYTES) {
                reader->line[used++] = c;
            }
        }
    }
    if (!status && used && used < LINE_BYTES) {
        reader->line[used] = 0;
        status = consume(reader->line, arg);
    }
    release(reader);
#ifdef __arm__
    File_CloseLegacyHandle(file);
#else
    fclose(file);
#endif
    return status;
}

static int slash(char c) { return c == '/' || c == '\\'; }

/* Resolve relative entries against the playlist's directory, not the root.
 * Paths from M3U content are lookup keys only: never open an entry on disk. */
static int resolve(char *out, const char *base, const char *p)
{
    if (p[0] && p[1] == ':' && slash(p[2])) p += 2;
    if (slash(*p) && p[1] == '<') {
        if (p[2] == '0' && p[3] == '>' && slash(p[4])) p += 4;
        else if (p[2] == 'H' && p[3] == 'D' && p[4] == 'D' &&
                 p[5] == '0' && p[6] == '>' && slash(p[7])) p += 7;
        else return 0; /* another Rockbox volume, not a local alias */
    }
    unsigned pos = 0;
    if (!slash(*p)) {
        for (unsigned i = 0; base[i]; i++) if (base[i] == '/') pos = i;
        memcpy(out, base, pos);
    }
    while (*p) {
        while (slash(*p)) p++;
        const char *part = p;
        while (*p && !slash(*p)) p++;
        unsigned len = (unsigned)(p - part);
        if (!len || (len == 1 && *part == '.')) continue;
        if (len == 2 && part[0] == '.' && part[1] == '.') {
            while (pos && out[--pos] != '/') {}
            continue;
        }
        if (pos + 1 + len >= PATH_BYTES) return 0;
        out[pos++] = '/';
        memcpy(out + pos, part, len);
        pos += len;
    }
    out[pos] = 0;
    return pos != 0;
}

static char *trim(char *line)
{
    if ((unsigned char)line[0] == 0xef && (unsigned char)line[1] == 0xbb &&
        (unsigned char)line[2] == 0xbf) line += 3;
    while (*line == ' ' || *line == '\t') line++;
    size_t n = strlen(line);
    while (n && (line[n - 1] == ' ' || line[n - 1] == '\t')) line[--n] = 0;
    return line;
}

static int config_line(char *line, void *out)
{
    static const char key[] = "playlist directory:";
    if (memcmp(line, key, sizeof(key) - 1)) return 0;
    char *value = trim(line + sizeof(key) - 1);
    return slash(*value) && resolve(out, "", value);
}

static int reserve_lists(unsigned extra)
{
    unsigned count = browse.lib->playlist_count;
    if (count + extra <= browse.list_capacity) return 1;
    if (count + extra > UINT16_MAX) return 0;
    unsigned capacity = count ? 2 * count : 8;
    if (capacity < count + extra) capacity = count + extra;
    if (capacity > UINT16_MAX) capacity = UINT16_MAX;
    ui_playlist_t *lists = allocate(capacity * sizeof(*lists));
    if (!lists) return 0;
    if (count) memcpy(lists, browse.lists, count * sizeof(*lists));
    release(browse.lists);
    browse.lists = lists;
    browse.list_capacity = capacity;
    return 1;
}

static int add_file(const char *folder, const char *name)
{
    if (!name || !*name || *name == '.') return 1;
    unsigned len = 0, dot = 0;
    while (name[len]) {
        if (slash(name[len]) || name[len] == ':') return 1;
        if (name[len] == '.') dot = len;
        len++;
    }
    if (!dot || (rdb_strcasecmp_utf8(name + dot, ".m3u") &&
                 rdb_strcasecmp_utf8(name + dot, ".m3u8"))) return 1;
    unsigned prefix = folder[1] ? (unsigned)strlen(folder) : 0;
    unsigned path_size = prefix + 1 + len + 1;
    if (path_size > PATH_BYTES) return 1;
    if (!reserve_lists(1)) return 0;
    char *path = allocate(path_size + dot + 1);
    if (!path) return 0;
    memcpy(path, folder, prefix);
    path[prefix] = '/';
    memcpy(path + prefix + 1, name, len + 1);
    char *title = path + path_size;
    memcpy(title, name, dot);
    title[dot] = 0;
    browse.lists[browse.lib->playlist_count++] = (ui_playlist_t){.name = title, .path = path};
    return 1;
}

static int scan_folder(const char *folder)
{
    int ok = 1;
#ifdef __arm__
    struct osos_directory_iterator dir;
    struct osos_native_path_string name;
    uint8_t is_dir;
    osos_path_string_init(&name);
    osos_directory_init(&dir, folder, 0);
    while (ok && osos_directory_next(&dir, &name, &is_dir)) {
        if (!is_dir) ok = add_file(folder, osos_path_string_text(&name));
    }
    osos_directory_destroy(&dir);
    osos_path_string_destroy(&name);
#else
    DIR *dir = opendir(folder[1] ? folder + 1 : ".");
    if (!dir) return errno == ENOENT || errno == ENOTDIR;
    while (ok) {
        errno = 0;
        struct dirent *entry = readdir(dir);
        if (!entry) {
            ok = !errno;
            break;
        }
        ok = add_file(folder, entry->d_name);
    }
    closedir(dir);
#endif
    return ok;
}

static const struct rdb_track *track_at(unsigned ui_index)
{
    return &browse.db->tracks[browse.db->album_tracks[ui_index]];
}

/* UI IDs already break ties by album name, disc, track and title. Sort
 * compact views only; never move the records the player and artwork use. */
struct ordering {
    unsigned mode;
    const uint32_t *keys;
};

static int before(unsigned a, unsigned b, const void *context)
{
    const struct ordering *order = context;
    if (order->mode >= RV_ALBUM_OLDEST) {
        uint32_t x = order->keys[a], y = order->keys[b];
        if (x != y) {
            if (!x || !y) return x != 0;
            return order->mode == RV_ALBUM_OLDEST ? x < y : x > y;
        }
    } else if (order->mode == RV_ALBUM_ARTIST) {
        unsigned x = browse.db->albums[a].album_artist_id;
        unsigned y = browse.db->albums[b].album_artist_id;
        if (x != y) return x < y;
    }
    return a < b;
}

static int song_before(unsigned a, unsigned b, const void *context)
{
    const struct ordering *order = context;
    if (order->mode == RV_SONG_ALBUM) return a < b;
    const struct rdb_track *x = track_at(a), *y = track_at(b);
    if (order->mode == RV_SONG_YEAR || order->mode == RV_SONG_ARTIST) {
        if (order->mode == RV_SONG_YEAR && x->year != y->year)
            return x->year && (!y->year || x->year < y->year);
        if (x->artist_id != y->artist_id) return x->artist_id < y->artist_id;
    } else {
        if (order->mode == RV_SONG_ADDED) {
            uint32_t dx = order->keys[a], dy = order->keys[b];
            if (dx != dy) return dx > dy;
        }
        int cmp = rdb_strcasecmp_utf8(rdb_str(browse.db, x->title_off),
                                      rdb_str(browse.db, y->title_off));
        if (cmp) return order->mode == RV_SONG_ADDED ? cmp > 0 : cmp < 0;
    }
    return a < b;
}

void browse_sort_ids(uint16_t *ids, unsigned n, browse_less_fn less, const void *context)
{
    if (n < 2) return;
    unsigned start = n / 2;
    while (n > 1) {
        unsigned root;
        uint16_t value;
        if (start) {
            root = --start;
            value = ids[root];
        } else {
            root = 0;
            value = ids[--n];
            ids[n] = ids[0];
        }
        while (2 * root + 1 < n) {
            unsigned child = 2 * root + 1;
            if (child + 1 < n && less(ids[child], ids[child + 1], context)) ++child;
            if (!less(value, ids[child], context)) break;
            ids[root] = ids[child];
            root = child;
        }
        ids[root] = value;
    }
}

static int playlist_before(unsigned a, unsigned b, const void *context)
{
    (void)context;
    int cmp = rdb_strcasecmp_utf8(browse.lists[a].name, browse.lists[b].name);
    return cmp ? cmp < 0 : a < b;
}

/* Sort discovery ordinals, then apply each permutation cycle once. Equal
 * titles retain folder/iterator order; no descriptor moves during comparison. */
static int sort_playlists(void)
{
    unsigned n = browse.lib->playlist_count;
    unsigned i = 1;
    while (i < n && playlist_before(i - 1, i, NULL)) ++i;
    if (i >= n) return 1;
    uint16_t *ids = allocate(n * sizeof(*ids));
    if (!ids) return 0;
    for (i = 0; i < n; ++i) ids[i] = i;
    browse_sort_ids(ids, n, playlist_before, NULL);
    for (i = 0; i < n; ++i) {
        if (ids[i] == i) continue;
        ui_playlist_t saved = browse.lists[i];
        unsigned dest = i;
        while (ids[dest] != i) {
            unsigned from = ids[dest];
            browse.lists[dest] = browse.lists[from];
            ids[dest] = dest;
            dest = from;
        }
        browse.lists[dest] = saved;
        ids[dest] = dest;
    }
    release(ids);
    return 1;
}

static const char lossless[] = "Lossless", compilations[] = "Compilations";
static const char high_res[] = "High-Resolution Audio", long_form[] = "Long-Form Tracks";
static const char missing_art[] = "Missing Artwork";

static int high_resolution(const struct rdb_track *track)
{
    /* Do not infer resolution from a filename, bitrate or codec alone. */
    return (track->flags & RDB_TRACK_FLAG_LOSSLESS) &&
           (track->sample_rate > 48000 || track->bit_depth > 16);
}

static int long_track(const struct rdb_track *track)
{
    return track->duration_ms >= 10 * 60 * 1000;
}

static void add_smart(const char *name)
{
    browse.lists[browse.lib->playlist_count++] = (ui_playlist_t){.name = name};
}

static int smart_playlists(void)
{
    /* Only four-digit tag years are reliable. Store a bit per decade and
     * allocate labels only for the ones actually present in this library. */
    uint8_t decades[125] = {0};
    unsigned flags = 0, count = 0;
    int hires = 0, long_tracks = 0;
    for (unsigned i = 0; i < browse.db->track_count; ++i) {
        const struct rdb_track *t = &browse.db->tracks[i];
        flags |= t->flags;
        hires |= high_resolution(t);
        long_tracks |= long_track(t);
        unsigned d = t->year / 10;
        if (d < 100 || d >= 1000 || (decades[d / 8] & (1u << (d % 8)))) continue;
        decades[d / 8] |= 1u << (d % 8);
        ++count;
    }
    int has_lossless = !!(flags & RDB_TRACK_FLAG_LOSSLESS);
    int has_compilations = !!(flags & RDB_TRACK_FLAG_COMPILATION);
    if (!reserve_lists(count + has_lossless + has_compilations + hires + long_tracks +
                       (browse.worker != NULL))) return 0;
    if (has_lossless) add_smart(lossless);
    if (has_compilations) add_smart(compilations);
    if (hires) add_smart(high_res);
    if (long_tracks) add_smart(long_form);
    browse.first_decade = browse.lib->playlist_count;
    if (!count) return 1;
    browse.decades = allocate(count * sizeof(*browse.decades));
    if (!browse.decades) return 0;
    struct decade *row = browse.decades;
    for (unsigned d = 100; d < 1000; ++d) {
        if (!(decades[d / 8] & (1u << (d % 8)))) continue;
        row->start = d * 10;
        row->title[0] = '0' + d / 100;
        row->title[1] = '0' + d / 10 % 10;
        row->title[2] = '0' + d % 10;
        memcpy(row->title + 3, "0s", 3);
        add_smart(row->title);
        ++row;
    }
    return 1;
}

/* Recheck only the bounded negative cache on re-entry. The dynamic row is
 * always last, so suspended saved/automatic playlist indices never shift. */
static void refresh_missing(void)
{
    browse.lib->playlist_count = browse.fixed_count;
    for (unsigned i = 0; i < ART_NEG_SLOTS; ++i) {
        const struct art_neg_slot *slot = &browse.worker->neg[i];
        if (slot->valid && slot->album_id < browse.db->album_count) {
            add_smart(missing_art);
            break;
        }
    }
}

static void clear_playlists(void)
{
    for (unsigned i = 0; i < browse.lib->playlist_count; ++i)
        release((void *)browse.lists[i].path);
    release(browse.lists);
    release(browse.decades);
    browse.lists = NULL;
    browse.decades = NULL;
    browse.list_capacity = browse.lib->playlist_count = 0;
}

static void discover_playlists(void)
{
    char custom[PATH_BYTES];
    int config = read_lines("/.rockbox/config.cfg", config_line, custom);
    int custom_folder = config == 1 && rdb_strcasecmp_utf8(custom, "/Playlists") &&
                        rdb_strcasecmp_utf8(custom, "/.rockbox/playlists");
    if (config == -1 || (custom_folder && !scan_folder(custom)) ||
        !scan_folder("/Playlists") || !scan_folder("/.rockbox/playlists") ||
        !scan_folder("/") || !sort_playlists() || !smart_playlists()) {
        clear_playlists();
        if (browse.notice) browse.notice("Could not load playlists");
        return; /* No partial publication. Retry on the next visit. */
    }
    browse.lib->playlists = browse.lists;
    browse.fixed_count = browse.lib->playlist_count;
    browse.lib->discover_playlists = browse.worker ? refresh_missing : NULL;
    if (browse.worker) refresh_missing();
}

static void sort_subsets(const ui_index_t *lists, unsigned count, const struct ordering *order)
{
    for (unsigned i = 0; i < count; ++i) {
        /* These views point into the writable storage built by build_indices. */
        browse_sort_ids((uint16_t *)lists[i].order + lists[i].first, lists[i].count, before, order);
    }
}

int browse_sort(struct rv_sort_choices choices, uint32_t (*added)(unsigned))
{
    ui_library_t *lib = browse.lib;
    if (!lib) return 0;
    static const uint8_t flow[] = {
        RV_ALBUM_ARTIST, RV_ALBUM_NAME, RV_ALBUM_OLDEST, RV_ALBUM_NEWEST, RV_ALBUM_ADDED
    };
    static const uint8_t artist[] = {
        RV_ALBUM_NAME, RV_ALBUM_OLDEST, RV_ALBUM_NEWEST, RV_ALBUM_ADDED
    };
    uint8_t *modes = choices.list;
    modes[RV_SORT_FLOW] = flow[modes[RV_SORT_FLOW]];
    modes[RV_SORT_BY_ARTIST] = artist[modes[RV_SORT_BY_ARTIST]];
    if (!lib->track_count || !memcmp(&choices, &browse.choices, sizeof choices)) return 1;
    unsigned albums = lib->album_count;
    uint16_t *maps[] = {browse.flow, browse.albums};
    int years = 0, dates = 0;
    for (unsigned i = 0; i < RV_SORT_SONGS; ++i) {
        if (modes[i] == RV_ALBUM_ADDED) dates = 1;
        if (modes[i] == RV_ALBUM_OLDEST || modes[i] == RV_ALBUM_NEWEST) years = 1;
    }
    unsigned songs = modes[RV_SORT_SONGS];
    int change_songs = songs != browse.choices.list[RV_SORT_SONGS];
    /* Keep only active numeric keys. Group jumps must see the exact snapshot
     * used for sorting, never a later (or unmounted) native record. */
    uint32_t *year = years ? browse.years : NULL;
    uint32_t *date = dates ? browse.album_dates : NULL;
    uint32_t *song_date = songs == RV_SONG_ADDED ? browse.song_dates : NULL;
    if (((dates && !date) || (change_songs && songs == RV_SONG_ADDED)) && !added) return 0;
    /* Obtain all storage before changing a published view. */
    for (unsigned i = 0; i < RV_SORT_BY_ARTIST; ++i) {
        if (!modes[i] || maps[i]) continue;
        maps[i] = allocate(albums * sizeof(uint16_t));
        if (!maps[i]) goto fail;
    }
    if (songs == RV_SONG_ADDED && !song_date) {
        song_date = allocate(lib->track_count * sizeof(*song_date));
        if (!song_date) goto fail;
        for (unsigned i = 0; i < lib->track_count; ++i) song_date[i] = added(i);
    }
    int need_year = years && !year, need_date = dates && !date;
    if (need_year || need_date) {
        if (need_year && !(year = allocate(albums * sizeof(*year)))) goto fail;
        if (need_date && !(date = allocate(albums * sizeof(*date)))) goto fail;
        for (unsigned i = 0; i < albums; ++i) {
            const struct rdb_album *album = &browse.db->albums[i];
            unsigned oldest = 0, latest = 0;
            for (unsigned j = 0; j < album->track_count; ++j) {
                unsigned song = album->first_track_idx + j;
                if (need_year) {
                    unsigned y = track_at(song)->year;
                    if (y && (!oldest || y < oldest)) oldest = y;
                }
                if (need_date) {
                    unsigned d = song_date ? song_date[song] : added(song);
                    if (d > latest) latest = d;
                }
            }
            if (need_year) year[i] = oldest;
            if (need_date) date[i] = latest;
        }
    }
    for (unsigned i = 0; i < RV_SORT_SONGS; ++i) {
        if (choices.list[i] == browse.choices.list[i]) continue;
        struct ordering order = {modes[i], modes[i] == RV_ALBUM_ADDED ? date : year};
        if (i == RV_SORT_BY_ARTIST) {
            sort_subsets(lib->artist_albums, lib->artist_count, &order);
            sort_subsets(lib->album_artist_albums, lib->album_artist_count, &order);
        } else if (!modes[i]) {
            release(maps[i]);
            maps[i] = NULL;
        } else {
            uint16_t *ids = maps[i];
            for (unsigned j = 0; j < albums; ++j) ids[j] = j;
            browse_sort_ids(ids, albums, before, &order);
        }
    }
    if (!years) release(browse.years);
    if (!dates) release(browse.album_dates);
    if (songs != RV_SONG_ADDED) release(browse.song_dates);
    browse.years = year;
    browse.album_dates = date;
    browse.song_dates = song_date;
    lib->flow_order = browse.flow = maps[RV_SORT_FLOW];
    lib->album_order = browse.albums = maps[RV_SORT_ALBUMS];
    if (change_songs) {
        struct ordering order = {songs, song_date};
        if (songs == RV_SONG_ALBUM) {
            for (unsigned i = 0; i < lib->track_count; ++i) browse.songs[i] = i;
        } else {
            browse_sort_ids(browse.songs, lib->track_count, song_before, &order);
        }
        if (browse.loaded && !browse.loaded->path)
            browse_sort_ids(browse.queue, browse.loaded->tracks.count, song_before, &order);
    }
    browse.choices = choices;
    return 1;

fail:
    if (!browse.flow) release(maps[RV_SORT_FLOW]);
    if (!browse.albums) release(maps[RV_SORT_ALBUMS]);
    if (!browse.years) release(year);
    if (!browse.album_dates) release(date);
    if (!browse.song_dates) release(song_date);
    return 0;
}

uint32_t browse_initial(const char *name)
{
    while (*name == ' ') ++name;
    uint32_t key = rdb_fold_next(&name);
    return (key < 128 && (key < 'a' || key > 'z')) || key > 0x10ffff ? '#' : key;
}

enum group_by {
    ARTIST, ALBUM_ARTIST, GENRE, PLAYLIST, ALBUM, CREDIT, ALBUM_YEAR, ALBUM_ADDED,
    SONG, SONG_ARTIST, SONG_ALBUM, SONG_YEAR, SONG_ADDED
};

static enum group_by group_order(const ui_library_t *lib, const ui_nav_frame_t *f)
{
    switch (f->screen) {
    case UI_SCREEN_ARTISTS: return ARTIST;
    case UI_SCREEN_ALBUM_ARTISTS: return ALBUM_ARTIST;
    case UI_SCREEN_GENRES: return GENRE;
    case UI_SCREEN_PLAYLISTS: return PLAYLIST;
    case UI_SCREEN_ALBUMS:
    case UI_SCREEN_COVER_FLOW: {
        unsigned list = f->screen == UI_SCREEN_COVER_FLOW ? RV_SORT_FLOW :
                        f->filter_kind && f->context_idx >= 0 ? RV_SORT_BY_ARTIST : RV_SORT_ALBUMS;
        switch (browse.choices.list[list]) {
        case RV_ALBUM_ARTIST: return CREDIT;
        case RV_ALBUM_OLDEST:
        case RV_ALBUM_NEWEST: return ALBUM_YEAR;
        case RV_ALBUM_ADDED: return ALBUM_ADDED;
        default: return ALBUM;
        }
    }
    case UI_SCREEN_PLAYLIST_TRACKS:
        /* File playlists retain their saved order. Only smart lists use Songs. */
        if (lib->playlists[f->context_idx].path) return SONG;
        /* fall through */
    case UI_SCREEN_SONGS:
        switch (browse.choices.list[RV_SORT_SONGS]) {
        case RV_SONG_ARTIST: return SONG_ARTIST;
        case RV_SONG_ALBUM: return SONG_ALBUM;
        case RV_SONG_YEAR: return SONG_YEAR;
        case RV_SONG_ADDED: return SONG_ADDED;
        default: return SONG;
        }
    default: return SONG;
    }
}

static uint32_t group_key(const ui_library_t *lib, ui_index_t list, int row, enum group_by by)
{
    unsigned id = list.first + row;
    if (list.order) id = list.order[id];
    switch (by) {
    case ARTIST: return browse_initial(lib->artists[id]);
    case ALBUM_ARTIST: return browse_initial(lib->album_artists[id]);
    case GENRE: return browse_initial(lib->genres[id].name);
    case PLAYLIST: return browse_initial(lib->playlists[id].name);
    case ALBUM: return browse_initial(lib->albums[id].title);
    case CREDIT: return browse_initial(lib->albums[id].album_artist);
    case ALBUM_YEAR: return browse.years[id];
    case SONG_YEAR: return track_at(id)->year;
    case SONG_ARTIST: return browse_initial(lib->tracks[id].artist);
    case SONG_ALBUM: return browse_initial(lib->albums[lib->tracks[id].album_index].title);
    case SONG: return browse_initial(lib->tracks[id].title);
    case ALBUM_ADDED:
    case SONG_ADDED: {
        /* Native timestamps are seconds. Zero is unknown, not day one. */
        uint32_t stamp = by == ALBUM_ADDED ? browse.album_dates[id] : browse.song_dates[id];
        return stamp ? 1 + stamp / 86400u : 0;
    }
    }
    return 0;
}

int browse_group_delta(const ui_shell_t *sh, ui_index_t list, int dir)
{
    const ui_nav_frame_t *f = &sh->stack[sh->depth - 1];
    int at = f->selected - (f->screen != UI_SCREEN_COVER_FLOW);
    if (at < 0) return -at; /* Random is not a group. */
    int end = list.count - 1;
    if (at > end) return end - at;
    if (dir > 0 ? at == end : at == 0) return 0;
    enum group_by by = group_order(sh->lib, f);
    /* Left starts at the preceding row: within a group this finds its own
     * start, at a boundary it finds the start of the previous group. */
    int row = dir > 0 ? at : at - 1;
    uint32_t key = group_key(sh->lib, list, row, by);
    if (by == ALBUM_YEAR || by == ALBUM_ADDED || by == SONG_YEAR || by == SONG_ADDED) {
        /* Numeric groups are contiguous, even when all 65k dates are unknown. */
        int low = dir > 0 ? at + 1 : 0, high = dir > 0 ? end : row;
        while (low < high) {
            int mid = low + (high - low) / 2;
            int same = group_key(sh->lib, list, mid, by) == key;
            if (same == (dir > 0)) low = mid + 1;
            else high = mid;
        }
        return low - at;
    }
    /* Initials can recur in non-adjacent runs (saved playlists, #, spaces). */
    if (dir > 0) {
        while (++row < end && group_key(sh->lib, list, row, by) == key) {}
    } else {
        while (row && group_key(sh->lib, list, row - 1, by) == key) --row;
    }
    return row - at;
}

static const char *track_path(unsigned ui_index)
{
    const struct rdb *db = browse.db;
    if (ui_index >= db->track_count) {
        ui_index -= db->track_count;
        db = browse.lib->spoken;
    }
    return rdb_str(db, db->tracks[db->album_tracks[ui_index]].path_off);
}

static unsigned bucket(const char *path)
{
    return rdb_path_hash(path) & browse.path_mask;
}

static int index_paths(void)
{
    if (browse.path_table) return 1;
    unsigned count = browse.lib->spoken ? browse.lib->total_tracks : browse.db->track_count;
    unsigned size = 1;
    while (size < 2 * count) size *= 2;
    browse.path_table = allocate(size * sizeof(uint16_t));
    if (!browse.path_table) return 0;
    browse.path_mask = size - 1;
    for (unsigned i = 0; i < count; i++) {
        unsigned slot = bucket(track_path(i));
        while (browse.path_table[slot]) slot = (slot + 1) & browse.path_mask;
        browse.path_table[slot] = (uint16_t)(i + 1);
    }
    return 1;
}

int browse_track_path(const char *absolute)
{
    if (!browse.db || !index_paths()) return -2;
    unsigned slot = bucket(absolute);
    while (browse.path_table[slot]) {
        unsigned song = browse.path_table[slot] - 1;
        if (!strcmp(absolute, track_path(song))) return (int)song;
        slot = (slot + 1) & browse.path_mask;
    }
    return -1;
}

static int append_song(ui_playlist_t *list, uint16_t song)
{
    unsigned n = list->tracks.count;
    if (n == UINT16_MAX) return -1;
    if (n == browse.queue_capacity) {
        unsigned capacity = n ? 2 * n : 64;
        if (capacity > UINT16_MAX) capacity = UINT16_MAX;
        uint16_t *queue = allocate(capacity * sizeof(*queue));
        if (!queue) return -1;
        if (n) memcpy(queue, browse.queue, n * sizeof(*queue));
        release(browse.queue);
        browse.queue = queue;
        browse.queue_capacity = capacity;
    }
    browse.queue[n] = song;
    list->tracks.count++;
    return 0;
}

static int playlist_line(char *line, void *arg)
{
    ui_playlist_t *list = arg;
    char path[PATH_BYTES];
    line = trim(line);
    if (!*line || *line == '#' || !resolve(path, list->path, line)) return 0;
    unsigned slot = bucket(path);
    int alias = -1;
    while (browse.path_table[slot]) {
        uint16_t song = browse.path_table[slot] - 1;
        if (song < browse.db->track_count) {
            const char *candidate = track_path(song);
            if (!rdb_strcasecmp_utf8(path, candidate)) return append_song(list, song);
            if (rdb_path_equal(path, candidate)) alias = alias == -1 ? song : -2;
        }
        slot = (slot + 1) & browse.path_mask;
    }
    /* FAT can store both spellings. Never guess between ambiguous aliases. */
    return alias >= 0 ? append_song(list, (uint16_t)alias) : 0;
}

static int load_smart(ui_playlist_t *list, unsigned index)
{
    uint8_t *missing = NULL;
    unsigned start = 0;
    if (list->name == missing_art) {
        /* Querying the full negative LRU per song is prohibitively expensive. */
        missing = allocate((browse.db->album_count + 7) / 8);
        if (!missing) return -1;
        for (unsigned i = 0; i < ART_NEG_SLOTS; ++i) {
            const struct art_neg_slot *slot = &browse.worker->neg[i];
            unsigned a = slot->album_id;
            if (slot->valid && a < browse.db->album_count) missing[a / 8] |= 1u << (a % 8);
        }
    } else if (index >= browse.first_decade) {
        start = browse.decades[index - browse.first_decade].start;
    }
    int status = 0;
    for (unsigned i = 0; i < browse.lib->track_count && !status; ++i) {
        uint16_t song = browse.lib->title_order[i];
        const struct rdb_track *track = track_at(song);
        int include;
        if (missing) include = missing[track->album_id / 8] & (1u << (track->album_id % 8));
        else if (start) include = track->year >= start && track->year < start + 10;
        else if (list->name == lossless) include = track->flags & RDB_TRACK_FLAG_LOSSLESS;
        else if (list->name == compilations) include = track->flags & RDB_TRACK_FLAG_COMPILATION;
        else if (list->name == high_res) include = high_resolution(track);
        else include = long_track(track);
        if (include) status = append_song(list, song);
    }
    release(missing);
    return status;
}

static void load_playlist(unsigned index)
{
    ui_playlist_t *list = &browse.lists[index];
    if (browse.loaded == list && list->name != missing_art) return;
    if (browse.loaded) browse.loaded->tracks = (ui_index_t){0};
    browse.loaded = NULL;
    int status = list->path ? (index_paths() ? read_lines(list->path, playlist_line, list) : -1)
                            : load_smart(list, index);
    if (status) {
        list->tracks.count = 0;
        if (browse.notice) browse.notice("Could not load playlist");
        return;
    }
    list->tracks.order = browse.queue;
    browse.loaded = list;
}

int browse_open(rv_extension_handle self, const struct rdb *db, ui_library_t *lib)
{
    browse.self = self;
    browse.db = db;
    browse.lib = lib;
    if (!build_indices(db, lib)) {
        browse_close();
        return 0;
    }
    lib->discover_playlists = discover_playlists;
    lib->load_playlist = load_playlist;
    return 1;
}

void browse_providers(const struct art_worker *worker, void (*notice)(const char *))
{
    browse.worker = worker;
    browse.notice = notice;
}

void browse_close(void)
{
    ui_library_t *lib = browse.lib;
    if (!lib) return;
    clear_playlists();
    release(browse.queue);
    release(browse.path_table);
    release(browse.indices);
    release(browse.albums);
    release(browse.flow);
    release(browse.years);
    release(browse.album_dates);
    release(browse.song_dates);
    lib->album_order = NULL;
    lib->flow_order = NULL;
    lib->playlists = NULL;
    lib->playlist_count = 0;
    lib->discover_playlists = NULL;
    lib->load_playlist = NULL;
    lib->title_order = NULL;
    lib->genres = NULL;
    lib->genre_count = 0;
    lib->artist_albums = NULL;
    lib->album_artist_albums = NULL;
    memset(&browse, 0, sizeof(browse));
}
