/* SPDX-License-Identifier: GPL-3.0-only */
#include "music_tools.h"
#include "browse.h"
#include "player.h"
#include "rv_libc.h"
#include "ui_locale.h"

/* The three streams are in RDB collation order even when the user has sorted
 * the corresponding menus by artist, date, etc. A prefix is just three slices.
 * Keep the previous slices so deleting a character doesn't rescan anything. */
enum field { ALBUM, ARTIST, SONG, LETTER, REMOVE, QUERY };
enum { QUERY_CHARS = 32 };
struct span { uint16_t first, end; };
static struct {
    struct span matches[QUERY_CHARS + 1][3];
    unsigned depth, key;
    uint8_t length[QUERY_CHARS + 1];
    char query[QUERY_CHARS * 4 + 1], letter[5];
    const char *example;
    enum field rows[6], view;
    int selected;
} search;

static const char *name(enum field kind, unsigned index)
{
    const struct rdb *db = music_db();
    return rdb_str(db, kind == SONG ? db->tracks[db->title_order[index]].title_off :
                       kind == ARTIST ? db->artists[index].name_off : db->albums[index].name_off);
}

static const char *suffix(const char *s)
{
    for (unsigned i = 0; i < search.depth; ++i) rdb_fold_next(&s);
    return s;
}

/* Inside one prefix, the next folded scalar is monotonic. Zero (an exact
 * match) remains a valid result but isn't offered on the letter wheel. */
static unsigned boundary(enum field kind, unsigned key)
{
    struct span range = search.matches[search.depth][kind];
    unsigned lo = range.first, hi = range.end;
    while (lo < hi) {
        unsigned mid = (lo + hi) / 2;
        const char *s = suffix(name(kind, mid));
        if (!*s || rdb_fold_next(&s) < key) lo = mid + 1;
        else hi = mid;
    }
    return lo;
}

/* Merge only the next candidate from each stream. This gives the wheel the
 * actual library alphabet, including non-Latin scripts, without a key table. */
static int letter(int direction, unsigned from)
{
    if (search.depth == QUERY_CHARS) return 0;
    unsigned best = direction > 0 ? UINT32_MAX : 0;
    const char *example = NULL;
    for (enum field k = ALBUM; k <= SONG; ++k) {
        struct span range = search.matches[search.depth][k];
        unsigned i = boundary(k, from + (direction > 0));
        if (direction < 0) {
            if (i == range.first) continue;
            --i;
        } else if (i == range.end) continue;
        const char *text = name(k, i), *s = suffix(text);
        unsigned key = *s ? rdb_fold_next(&s) : 0;
        if (direction > 0 ? key < best : key > best) {
            best = key;
            example = text;
        }
    }
    if (!example) return 0;
    search.key = best;
    search.example = example;
    const char *start = suffix(example), *end = start;
    rdb_fold_next(&end);
    memcpy(search.letter, start, end - start);
    search.letter[end - start] = 0;
    return 1;
}

static void editor(struct rv_panel *p)
{
    search.view = QUERY;
    p->flags = RV_PANEL_ADJUST;
    p->count = 0;
    search.rows[p->count++] = QUERY;
    if (search.depth) search.rows[p->count++] = REMOVE;
    for (enum field k = ALBUM; k <= SONG; ++k) {
        struct span range = search.matches[search.depth][k];
        if (range.first < range.end) search.rows[p->count++] = k;
    }
    if (letter(1, 0)) search.rows[p->count++] = LETTER;
    p->selected = p->count - 1;
}

static void step(struct rv_panel *p, int dir)
{
    if (search.rows[p->selected] == LETTER && letter(dir, search.key)) return;
    p->selected += dir;
    if (!p->selected) p->selected = p->count - 1;
    if (p->selected == p->count) p->selected = 1;
    if (search.rows[p->selected] == LETTER) letter(dir, dir > 0 ? 0 : UINT32_MAX);
}

static void edit_row(struct rv_panel *p, enum field kind)
{
    static const char *const labels[] = {"Albums", "Artists", "Songs"};
    static char count[6];
    if (kind == QUERY) {
        p->label = ui_tr("Search");
        /* Keep the insertion end in view even for a long, wide-script name. */
        unsigned first = search.depth > 10 ? search.depth - 10 : 0;
        p->value = search.query + search.length[first];
    } else if (kind == REMOVE) {
        p->label = ui_tr("Remove");
    } else if (kind == LETTER) {
        p->label = search.key == ' ' ? ui_tr("Space") : search.letter;
        p->value = search.example;
    } else {
        struct span range = search.matches[search.depth][kind];
        rv_format(count, sizeof count, "%u", (unsigned)(range.end - range.first));
        p->label = ui_tr(labels[kind]);
        p->value = count;
    }
}

static int result(struct rv_panel *p, int event, unsigned index)
{
    const struct rdb *db = music_db();
    enum field kind = search.view;
    index += search.matches[search.depth][kind].first;
    if (event == RV_PANEL_ROW) {
        p->label = name(kind, index);
        if (kind == SONG) p->value = rdb_str(db, db->tracks[db->title_order[index]].artist_off);
        if (kind == ALBUM) {
            unsigned artist = db->albums[index].album_artist_id;
            p->value = rdb_str(db, db->album_artists[artist].name_off);
        }
    } else if (event == RV_PANEL_SELECT || event == RV_PANEL_PLAY) {
        if (kind == ALBUM) music_show_album(index);
        else if (kind == ARTIST) music_show_artist(index);
        else {
            /* Resolve just the selected record, not an inverse of every song. */
            unsigned id = db->title_order[index];
            const struct rdb_album *album = &db->albums[db->tracks[id].album_id];
            unsigned row = album->first_track_idx, end = row + album->track_count;
            while (row < end && db->album_tracks[row] != id) ++row;
            if (row == end || !player_start(NULL, row, 1, 0)) return RV_PANEL_UNAVAILABLE;
            music_show_player();
        }
        search.example = NULL;
        return RV_PANEL_CLOSE;
    }
    return RV_PANEL_OK;
}

static void empty(struct rv_panel *p)
{
    p->flags = RV_PANEL_READONLY;
    p->count = 1;
    p->selected = 0;
}

int panel_search(struct rv_panel *p, int event, int arg)
{
    if (event == RV_PANEL_OPEN) {
        const struct rdb *db = music_db();
        if (!db || !db->track_count) {
            empty(p);
            return RV_PANEL_OK;
        }
        search.depth = 0;
        search.query[0] = 0;
        search.matches[0][ALBUM].end = db->album_count;
        search.matches[0][ARTIST].end = db->artist_count;
        search.matches[0][SONG].end = db->track_count;
        editor(p);
    } else if (event == RV_PANEL_DISPOSE || event == RV_PANEL_BACK) {
        if (event == RV_PANEL_BACK && !(p->flags & RV_PANEL_READONLY) && search.view != QUERY) {
            editor(p);
            p->selected = search.selected;
        } else {
            search.example = NULL;
            return event == RV_PANEL_BACK ? RV_PANEL_CLOSE : RV_PANEL_OK;
        }
    } else if (p->flags & RV_PANEL_READONLY) {
        if (event == RV_PANEL_ROW) p->label = ui_tr("No Music");
    } else if (search.view != QUERY) {
        return result(p, event, arg);
    } else if (event == RV_PANEL_ROW) {
        edit_row(p, search.rows[arg]);
    } else if (event == RV_PANEL_WHEEL) {
        int dir = arg < 0 ? -1 : 1;
        for (; arg; arg -= dir) step(p, dir);
    } else if (event == RV_PANEL_SELECT || event == RV_PANEL_PLAY) {
        enum field kind = search.rows[arg];
        if (kind == REMOVE) {
            search.query[search.length[--search.depth]] = 0;
            editor(p);
        } else if (kind == LETTER) {
            for (enum field k = ALBUM; k <= SONG; ++k)
                search.matches[search.depth + 1][k] = (struct span){
                    boundary(k, search.key), boundary(k, search.key + 1)
                };
            unsigned pos = search.length[search.depth], bytes = strlen(search.letter);
            memcpy(search.query + pos, search.letter, bytes + 1);
            search.length[++search.depth] = pos + bytes;
            editor(p);
        } else if (kind != QUERY) {
            struct span range = search.matches[search.depth][kind];
            search.view = kind;
            search.selected = arg;
            p->flags = p->selected = 0;
            p->count = range.end - range.first;
        }
    }
    return RV_PANEL_OK;
}

/* Only mounted paths participate. The prefix is a borrowed track path, never
 * a path to open. One 16-bit array holds directory representatives at its
 * front and the playable files in this directory at its back. */
static struct {
    uint16_t *ids;
    unsigned count, dirs, files, depth;
    const char *prefix, *end;
} folder;

static const char *part_end(const char *s)
{
    while (*s && *s != '/') ++s;
    return s;
}

static const char *part(unsigned id)
{
    const char *s = music_path(id) + 1;
    for (unsigned i = 0; i < folder.depth; ++i) s = part_end(s) + 1;
    return s;
}

static int compare_part(const char *a, const char *b)
{
    while (*a && *a != '/' && *b && *b != '/') {
        unsigned x = rdb_fold_next(&a), y = rdb_fold_next(&b);
        if (x != y) return (int)x - (int)y;
    }
    return (*a && *a != '/') - (*b && *b != '/');
}

static int before(unsigned a, unsigned b, const void *context)
{
    (void)context;
    int cmp = compare_part(part(a), part(b));
    return cmp ? cmp < 0 : a < b;
}

static int path_before(unsigned a, unsigned b, const void *context)
{
    (void)context;
    int cmp = rdb_strcasecmp_utf8(part(a), part(b));
    return cmp ? cmp < 0 : a < b;
}

static const char *member(unsigned id)
{
    const char *s = music_path(id);
    if (*s++ != '/') return NULL;
    for (const char *prefix = folder.prefix; prefix != folder.end; )
        if (!*s || rdb_fold_next(&s) != rdb_fold_next(&prefix)) return NULL;
    return *s ? s : NULL;
}

static void list_folder(struct rv_panel *p, const char *restore)
{
    unsigned dirs = 0, files = folder.count;
    uint16_t *ids = folder.ids;
    for (unsigned i = 0; i < folder.count; ++i) {
        const char *s = member(i);
        if (!s) continue;
        if (!*part_end(s)) ids[--files] = i;
        else if (!dirs || compare_part(s, part(ids[dirs - 1]))) ids[dirs++] = i;
    }
    browse_sort_ids(ids, dirs, before, NULL);
    browse_sort_ids(ids + files, folder.count - files, before, NULL);
    p->flags = p->selected = 0;
    folder.dirs = 0;
    folder.files = files;
    for (unsigned i = 0; i < dirs; ++i) {
        const char *s = part(ids[i]);
        if (i && !compare_part(s, part(ids[i - 1]))) continue;
        if (restore && !compare_part(s, restore)) p->selected = folder.dirs;
        ids[folder.dirs++] = ids[i];
    }
    p->count = folder.dirs + folder.count - files;
    if (!p->count) empty(p);
}

static void parent_folder(struct rv_panel *p)
{
    --folder.depth;
    const char *name = folder.end - 1;
    while (name > folder.prefix && name[-1] != '/') --name;
    folder.end = name;
    list_folder(p, name);
}

static void close_folder(void)
{
    if (folder.ids) rv_free(renew_shell->owner, folder.ids);
    memset(&folder, 0, sizeof folder);
}

static int play_folder(unsigned first, unsigned count, unsigned selected)
{
    if (!player_start(folder.ids, first, count, selected)) return RV_PANEL_UNAVAILABLE;
    close_folder();
    music_show_player();
    return RV_PANEL_CLOSE;
}

int panel_folders(struct rv_panel *p, int event, int arg)
{
    if (event == RV_PANEL_OPEN) {
        const struct rdb *db = music_db();
        if (!db || !db->track_count) empty(p);
        else {
            folder.count = db->track_count;
            folder.ids = rv_alloc(renew_shell->owner, folder.count * sizeof(*folder.ids));
            if (!folder.ids) return RV_PANEL_UNAVAILABLE;
            list_folder(p, NULL);
        }
    } else if (event == RV_PANEL_DISPOSE || event == RV_PANEL_BACK) {
        if (event == RV_PANEL_BACK && folder.depth) {
            parent_folder(p);
        } else {
            close_folder();
            return event == RV_PANEL_BACK ? RV_PANEL_CLOSE : RV_PANEL_OK;
        }
    } else if (p->flags & RV_PANEL_READONLY) {
        if (event == RV_PANEL_ROW) p->label = ui_tr("No Music");
    } else if ((unsigned)arg < folder.dirs) {
        unsigned id = folder.ids[arg];
        if (event == RV_PANEL_ROW) {
            static char label[258];
            const char *s = part(id);
            rv_format(label, sizeof label, "%.*s/", (int)(part_end(s) - s), s);
            p->label = label;
        } else if (event == RV_PANEL_SELECT || event == RV_PANEL_PLAY) {
            folder.prefix = music_path(id) + 1;
            folder.end = part_end(part(id)) + 1;
            ++folder.depth;
            if (event == RV_PANEL_PLAY) {
                /* Play a whole subtree without allocating a second queue.
                 * A refused start must leave the original list usable. */
                unsigned n = 0;
                for (unsigned i = 0; i < folder.count; ++i)
                    if (member(i)) folder.ids[n++] = i;
                browse_sort_ids(folder.ids, n, path_before, NULL);
                if (n && play_folder(0, n, 0) == RV_PANEL_CLOSE) return RV_PANEL_CLOSE;
                parent_folder(p);
                return RV_PANEL_UNAVAILABLE;
            }
            list_folder(p, NULL);
        }
    } else if (event == RV_PANEL_ROW) {
        p->label = part(folder.ids[folder.files + arg - folder.dirs]);
    } else if (event == RV_PANEL_SELECT || event == RV_PANEL_PLAY) {
        return play_folder(folder.files, folder.count - folder.files, arg - folder.dirs);
    }
    return RV_PANEL_OK;
}
