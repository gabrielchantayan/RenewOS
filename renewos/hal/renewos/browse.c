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
