/* SPDX-License-Identifier: GPL-3.0-only */
#include "browse.h"

#ifdef __arm__
#include "../../../payload/rvx/directory.h"
#include "rv_libc.h"
#else
#include <dirent.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#endif

/* One mounted library. Opening a screen never allocates per row, and no file
 * system access or path indexing happens until Playlists is actually used. */
static struct {
    rv_extension_handle self;
    const struct rdb *db;
    ui_library_t *lib;
    void *indices;
    uint16_t *albums, *flow, *songs;
    struct rv_sort_choices choices;
    ui_playlist_t *lists;
    unsigned list_capacity;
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
    /* Unsorted UI album IDs are in Name order, including the initial deck. */
    browse.choices.list[RV_SORT_FLOW] = RV_FLOW_NAME;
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

/* Return -1 on I/O failure, 0 on end of file, or a callback's stop code. */
static int read_lines(const char *path, line_fn consume, void *arg)
{
#ifdef __arm__
    struct { uint16_t volume; char text[PATH_BYTES]; } legacy = {0};
    memcpy(legacy.text, path, strlen(path) + 1);
    void *file;
    if (File_OpenLegacyPath(&legacy, 0x64617461u, 1, &file)) return -1;
    uint32_t left;
    int status = File_GetLegacyHandleSize(file, &left) ? -1 : 0;
#else
    /* The host integration test uses its own directory as the volume root. */
    FILE *file = fopen(path + 1, "rb");
    if (!file) return -1;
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

static int reserve_list(void)
{
    unsigned count = browse.lib->playlist_count;
    if (count < browse.list_capacity) return 1;
    if (count == UINT16_MAX) return 0;
    unsigned capacity = count ? 2 * count : 8;
    if (capacity > UINT16_MAX) capacity = UINT16_MAX;
    ui_playlist_t *lists = allocate(capacity * sizeof(*lists));
    if (!lists) return 0;
    if (count) memcpy(lists, browse.lists, count * sizeof(*lists));
    release(browse.lists);
    browse.lists = lists;
    browse.list_capacity = capacity;
    return 1;
}

static void add_file(const char *folder, const char *name)
{
    if (!name || !*name || *name == '.') return;
    unsigned len = 0, dot = 0;
    while (name[len]) {
        if (slash(name[len]) || name[len] == ':') return;
        if (name[len] == '.') dot = len;
        len++;
    }
    if (!dot || (rdb_strcasecmp_utf8(name + dot, ".m3u") &&
                 rdb_strcasecmp_utf8(name + dot, ".m3u8"))) return;
    unsigned prefix = folder[1] ? (unsigned)strlen(folder) : 0;
    unsigned path_size = prefix + 1 + len + 1;
    if (path_size > PATH_BYTES || !reserve_list()) return;
    char *path = allocate(path_size + dot + 1);
    if (!path) return;
    memcpy(path, folder, prefix);
    path[prefix] = '/';
    memcpy(path + prefix + 1, name, len + 1);
    char *title = path + path_size;
    memcpy(title, name, dot);
    title[dot] = 0;
    unsigned at = browse.lib->playlist_count++;
    while (at && rdb_strcasecmp_utf8(browse.lists[at - 1].name, title) > 0) {
        browse.lists[at] = browse.lists[at - 1];
        at--;
    }
    browse.lists[at] = (ui_playlist_t){.name = title, .path = path};
}

static void scan_folder(const char *folder)
{
#ifdef __arm__
    struct osos_directory_iterator dir;
    struct osos_native_path_string name;
    uint8_t is_dir;
    osos_path_string_init(&name);
    osos_directory_init(&dir, folder, 0);
    while (osos_directory_next(&dir, &name, &is_dir)) {
        if (!is_dir) add_file(folder, osos_path_string_text(&name));
    }
    osos_directory_destroy(&dir);
    osos_path_string_destroy(&name);
#else
    DIR *dir = opendir(folder[1] ? folder + 1 : ".");
    if (!dir) return;
    struct dirent *entry;
    while ((entry = readdir(dir)) != NULL) add_file(folder, entry->d_name);
    closedir(dir);
#endif
}

static void discover_playlists(void)
{
    browse.lib->discover_playlists = NULL;
    char custom[PATH_BYTES];
    if (read_lines("/.rockbox/config.cfg", config_line, custom) == 1 &&
        rdb_strcasecmp_utf8(custom, "/Playlists") && rdb_strcasecmp_utf8(custom, "/.rockbox/playlists"))
        scan_folder(custom);
    scan_folder("/Playlists");
    scan_folder("/.rockbox/playlists");
    scan_folder("/");
    /* Library-derived lists are useful even without any saved Rockbox lists. */
    unsigned flags = 0;
    for (unsigned i = 0; i < browse.db->track_count; i++) {
        flags |= browse.db->tracks[i].flags;
        if ((flags & (RDB_TRACK_FLAG_LOSSLESS | RDB_TRACK_FLAG_COMPILATION)) ==
            (RDB_TRACK_FLAG_LOSSLESS | RDB_TRACK_FLAG_COMPILATION)) break;
    }
    if ((flags & RDB_TRACK_FLAG_LOSSLESS) && reserve_list())
        browse.lists[browse.lib->playlist_count++] = (ui_playlist_t){.name = "Lossless"};
    if ((flags & RDB_TRACK_FLAG_COMPILATION) && reserve_list())
        browse.lists[browse.lib->playlist_count++] = (ui_playlist_t){.name = "Compilations"};
    browse.lib->playlists = browse.lists;
}

static const struct rdb_track *track_at(unsigned ui_index)
{
    return &browse.db->tracks[browse.db->album_tracks[ui_index]];
}

/* UI IDs already break ties by album name, disc, track and title. Sort
 * compact views only; never move the records the player and artwork use. */
struct ordering {
    unsigned mode;
    const uint32_t *album_keys;
    uint32_t (*added)(unsigned);
};

static int before(unsigned a, unsigned b, const struct ordering *order)
{
    if (order->mode >= RV_ALBUM_OLDEST) {
        uint32_t x = order->album_keys[a], y = order->album_keys[b];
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

static int song_before(unsigned a, unsigned b, const struct ordering *order)
{
    if (order->mode == RV_SONG_ALBUM) return a < b;
    const struct rdb_track *x = track_at(a), *y = track_at(b);
    if (order->mode == RV_SONG_YEAR || order->mode == RV_SONG_ARTIST) {
        if (order->mode == RV_SONG_YEAR && x->year != y->year)
            return x->year && (!y->year || x->year < y->year);
        if (x->artist_id != y->artist_id) return x->artist_id < y->artist_id;
    } else {
        if (order->mode == RV_SONG_ADDED) {
            uint32_t dx = order->added(a), dy = order->added(b);
            if (dx != dy) return dx > dy;
        }
        int cmp = rdb_strcasecmp_utf8(rdb_str(browse.db, x->title_off),
                                      rdb_str(browse.db, y->title_off));
        if (cmp) return order->mode == RV_SONG_ADDED ? cmp > 0 : cmp < 0;
    }
    return a < b;
}

typedef int (*before_fn)(unsigned, unsigned, const struct ordering *);

/* In-place heapsort, including on the small task stack of the device. */
static void sort_ids(uint16_t *ids, unsigned n, before_fn less, const struct ordering *order)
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
            if (child + 1 < n && less(ids[child], ids[child + 1], order)) ++child;
            if (!less(value, ids[child], order)) break;
            ids[root] = ids[child];
            root = child;
        }
        ids[root] = value;
    }
}

static void sort_subsets(const ui_index_t *lists, unsigned count, const struct ordering *order)
{
    for (unsigned i = 0; i < count; ++i) {
        /* These views point into the writable storage built by build_indices. */
        sort_ids((uint16_t *)lists[i].order + lists[i].first, lists[i].count, before, order);
    }
}

int browse_sort(struct rv_sort_choices choices, uint32_t (*added)(unsigned))
{
    ui_library_t *lib = browse.lib;
    if (!lib || !lib->track_count || !memcmp(&choices, &browse.choices, sizeof choices)) return 1;
    static const uint8_t flow[] = {
        RV_ALBUM_ARTIST, RV_ALBUM_NAME, RV_ALBUM_OLDEST, RV_ALBUM_NEWEST, RV_ALBUM_ADDED
    };
    static const uint8_t artist[] = {
        RV_ALBUM_NAME, RV_ALBUM_OLDEST, RV_ALBUM_NEWEST, RV_ALBUM_ADDED
    };
    unsigned modes[] = {
        flow[choices.list[RV_SORT_FLOW]], choices.list[RV_SORT_ALBUMS],
        artist[choices.list[RV_SORT_BY_ARTIST]]
    };
    unsigned albums = lib->album_count;
    uint16_t *maps[] = {browse.flow, browse.albums};
    int years = 0, dates = 0;
    for (unsigned i = 0; i < RV_SORT_SONGS; ++i) {
        if (choices.list[i] == browse.choices.list[i]) continue;
        if (modes[i] == RV_ALBUM_ADDED) dates = 1;
        if (modes[i] == RV_ALBUM_OLDEST || modes[i] == RV_ALBUM_NEWEST) years = 1;
    }
    unsigned songs = choices.list[RV_SORT_SONGS];
    int change_songs = songs != browse.choices.list[RV_SORT_SONGS];
    if ((dates || (change_songs && songs == RV_SONG_ADDED)) && !added) return 0;
    /* Obtain all storage before changing a published view. */
    uint32_t *keys = NULL;
    for (unsigned i = 0; i < RV_SORT_BY_ARTIST; ++i) {
        if (!modes[i] || maps[i]) continue;
        maps[i] = allocate(albums * sizeof(uint16_t));
        if (!maps[i]) goto fail;
    }
    if (years || dates) {
        keys = allocate(albums * (years + dates) * sizeof(*keys));
        if (!keys) goto fail;
        for (unsigned i = 0; i < albums; ++i) {
            const struct rdb_album *album = &browse.db->albums[i];
            unsigned oldest = 0, latest = 0;
            for (unsigned j = 0; j < album->track_count; ++j) {
                unsigned song = album->first_track_idx + j;
                if (years) {
                    unsigned year = track_at(song)->year;
                    if (year && (!oldest || year < oldest)) oldest = year;
                }
                if (dates) {
                    unsigned date = added(song);
                    if (date > latest) latest = date;
                }
            }
            if (years) keys[i] = oldest;
            if (dates) keys[years * albums + i] = latest;
        }
    }
    for (unsigned i = 0; i < RV_SORT_SONGS; ++i) {
        if (choices.list[i] == browse.choices.list[i]) continue;
        struct ordering order = {.mode = modes[i], .album_keys = keys};
        if (modes[i] == RV_ALBUM_ADDED) order.album_keys += years * albums;
        if (i == RV_SORT_BY_ARTIST) {
            sort_subsets(lib->artist_albums, lib->artist_count, &order);
            sort_subsets(lib->album_artist_albums, lib->album_artist_count, &order);
        } else if (!modes[i]) {
            release(maps[i]);
            maps[i] = NULL;
        } else {
            uint16_t *ids = maps[i];
            for (unsigned j = 0; j < albums; ++j) ids[j] = j;
            sort_ids(ids, albums, before, &order);
        }
    }
    release(keys);
    lib->flow_order = browse.flow = maps[RV_SORT_FLOW];
    lib->album_order = browse.albums = maps[RV_SORT_ALBUMS];
    if (change_songs) {
        struct ordering order = {.mode = songs, .added = added};
        if (songs == RV_SONG_ALBUM) {
            for (unsigned i = 0; i < lib->track_count; ++i) browse.songs[i] = i;
        } else {
            sort_ids(browse.songs, lib->track_count, song_before, &order);
        }
        if (browse.loaded && !browse.loaded->path)
            sort_ids(browse.queue, browse.loaded->tracks.count, song_before, &order);
    }
    browse.choices = choices;
    return 1;

fail:
    if (!browse.flow) release(maps[RV_SORT_FLOW]);
    if (!browse.albums) release(maps[RV_SORT_ALBUMS]);
    return 0;
}

static const char *track_path(unsigned ui_index)
{
    return rdb_str(browse.db, track_at(ui_index)->path_off);
}

static unsigned bucket(const char *path)
{
    return rdb_path_hash(path) & browse.path_mask;
}

static int index_paths(void)
{
    if (browse.path_table) return 1;
    unsigned size = 1;
    while (size < 2 * browse.db->track_count) size *= 2;
    browse.path_table = allocate(size * sizeof(uint16_t));
    if (!browse.path_table) return 0;
    browse.path_mask = size - 1;
    for (unsigned i = 0; i < browse.db->track_count; i++) {
        unsigned slot = bucket(track_path(i));
        while (browse.path_table[slot]) slot = (slot + 1) & browse.path_mask;
        browse.path_table[slot] = (uint16_t)(i + 1);
    }
    return 1;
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
        const char *candidate = track_path(song);
        if (!rdb_strcasecmp_utf8(path, candidate)) return append_song(list, song);
        if (rdb_path_equal(path, candidate)) alias = alias == -1 ? song : -2;
        slot = (slot + 1) & browse.path_mask;
    }
    /* FAT can store both spellings. Never guess between ambiguous aliases. */
    return alias >= 0 ? append_song(list, (uint16_t)alias) : 0;
}

static void load_playlist(unsigned index)
{
    ui_playlist_t *list = &browse.lists[index];
    if (browse.loaded == list) return;
    if (browse.loaded) browse.loaded->tracks = (ui_index_t){0};
    browse.loaded = NULL;
    int status = 0;
    if (list->path) {
        if (!index_paths()) return;
        status = read_lines(list->path, playlist_line, list);
    } else {
        unsigned flag = !strcmp(list->name, "Lossless") ? RDB_TRACK_FLAG_LOSSLESS
                                                        : RDB_TRACK_FLAG_COMPILATION;
        for (unsigned i = 0; i < browse.lib->track_count && !status; i++) {
            uint16_t song = browse.lib->title_order[i];
            if (track_at(song)->flags & flag) status = append_song(list, song);
        }
    }
    if (status) {
        list->tracks.count = 0;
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

void browse_close(void)
{
    ui_library_t *lib = browse.lib;
    if (!lib) return;
    for (unsigned i = 0; i < lib->playlist_count; i++) release((void *)browse.lists[i].path);
    release(browse.lists);
    release(browse.queue);
    release(browse.path_table);
    release(browse.indices);
    release(browse.albums);
    release(browse.flow);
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
