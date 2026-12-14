/* SPDX-License-Identifier: GPL-3.0-only */
#include "music_tools.h"
#include "browse.h"
#include "player.h"
#include "rv_libc.h"
#include "ui_locale.h"
#include "../../../payload/usb_mode.h"

/* RPL1, little endian. The only mutable files are two alternating directories
 * in /RenewOS/Data. Each names immutable, CRC-checked streams of
 * absolute NUL-terminated UTF-8 paths, one per occurrence. A stream stays
 * alive through the next commit so the older directory remains usable.
 * Keep in sync with tools/renew_playlists.py. */
#define MAGIC 0x314c5052u
#define ORDINARY UINT16_MAX
struct playlist {
    char name[64];
    uint32_t token, bytes, crc;
    uint16_t count, selected; /* ORDINARY or a zero-based saved queue position */
};
struct directory {
    uint32_t magic, generation, count, retired, crc;
    struct playlist items[];
};
_Static_assert(sizeof(struct directory) == 20 && sizeof(struct playlist) == 80, "RPL1 layout");
static const char *const slots[] = {"playlists.a", "playlists.b"};
static struct directory *library;
static char *paths;
static uint16_t *order;

static void release_tracks(void)
{
    if (paths) rv_free(renew_shell->owner, paths);
    if (order) rv_free(renew_shell->owner, order);
    paths = NULL;
    order = NULL;
}

static void dispose(void)
{
    release_tracks();
    if (library) rv_free(renew_shell->owner, library);
    library = NULL;
}

static void filename(char out[24], uint32_t token)
{
    rv_format(out, 24, "playlist-%08x.paths", (unsigned)token);
}

/* Distinguish a short (torn) file from an I/O error. Never roll back and
 * overwrite a generation just because its read or allocation failed. */
static int read_bytes(struct rv_file *f, void *data, unsigned n)
{
    uint8_t *p = data;
    while (n) {
        uint32_t got;
        if (rv_file_read(renew_shell->owner, f, p, n, &got) != RV_OK) return -1;
        if (!got) return 0;
        n -= got;
        p += got;
    }
    return 1;
}

static int eof(struct rv_file *f)
{
    char extra;
    return !read_bytes(f, &extra, 1);
}

static int valid(const struct directory *d)
{
    if (d->retired >= d->generation) return 0;
    for (unsigned i = 0; i < d->count; ++i) {
        const struct playlist *s = &d->items[i];
        if (!s->name[0] || s->name[sizeof s->name - 1] ||
            s->token > d->generation || (s->token && s->token == d->retired) ||
            !!s->token != !!s->count || s->bytes < s->count * 3u ||
            s->bytes > s->count * 258u || (s->selected != ORDINARY && s->selected >= s->count))
            return 0;
    }
    return 1;
}

static void found(const char *entry, int folder, void *arg)
{
    (void)folder;
    for (unsigned i = 0; i < 2; ++i)
        if (!rdb_strcasecmp_utf8(entry, slots[i])) *(unsigned *)arg |= 1u << i;
}

static int read_slot(struct rv_file *f, unsigned slot, struct directory **out)
{
    struct directory h;
    int status = read_bytes(f, &h, sizeof h);
    if (status != 1) return status;
    if (h.magic != MAGIC || !h.generation || (h.generation & 1u) != slot || h.count > UINT16_MAX)
        return 0;
    unsigned n = h.count * sizeof(struct playlist);
    struct directory *d = rv_alloc(renew_shell->owner, sizeof h + n);
    if (!d) return -1;
    *d = h;
    d->crc = 0;
    status = read_bytes(f, d->items, n);
    if (status == 1) {
        char extra;
        int tail = read_bytes(f, &extra, 1);
        if (tail || rdb_crc32(d, sizeof h + n) != h.crc || !valid(d)) status = tail < 0 ? -1 : 0;
    }
    if (status == 1 && (!*out || d->generation > (*out)->generation)) {
        if (*out) rv_free(renew_shell->owner, *out);
        d->crc = h.crc;
        *out = d;
    } else rv_free(renew_shell->owner, d);
    return status;
}

static struct directory *load(void)
{
    struct directory *d = NULL;
    unsigned present = 0;
    if (!cfw_disk_idle() || rv_folder_list(renew_shell->owner, "", found, &present) != RV_OK) return NULL;
    for (unsigned i = 0; i < 2; ++i) {
        struct rv_file *f;
        int status = rv_file_open(renew_shell->owner, slots[i], RV_FILE_READ, &f);
        if (status == RV_NOT_FOUND && !(present & (1u << i))) continue;
        if (status != RV_OK) goto error;
        present |= 1u << i;
        status = read_slot(f, i, &d);
        rv_file_close(renew_shell->owner, f);
        if (status < 0) goto error;
    }
    if (!present) d = rv_alloc(renew_shell->owner, sizeof *d); /* zeroed, generation 0 */
    return d;
error:
    if (d) rv_free(renew_shell->owner, d);
    return NULL;
}

/* The file close call has no result. Reopen and check all bytes, not just the
 * header, before referencing a new stream or releasing a retired one. */
static int publish(const char *file, const void *data, unsigned n)
{
    struct rv_file *f;
    if (!cfw_disk_idle()) return 0;
    /* RV_FILE_WRITE doesn't truncate. Only a new token or the *inactive*
     * directory is passed here, never a file needed by the active one. */
    rv_file_delete(renew_shell->owner, file);
    if (rv_file_open(renew_shell->owner, file, RV_FILE_WRITE, &f) != RV_OK) return 0;
    int ok = rv_file_write(renew_shell->owner, f, data, n) == RV_OK;
    rv_file_close(renew_shell->owner, f);
    if (!ok || rv_file_open(renew_shell->owner, file, RV_FILE_READ, &f) != RV_OK) return 0;
    const uint8_t *src = data;
    uint8_t buf[512];
    while (n) {
        unsigned part = n < sizeof buf ? n : sizeof buf;
        if (read_bytes(f, buf, part) != 1 || memcmp(buf, src, part)) break;
        src += part;
        n -= part;
    }
    ok = !n && eof(f);
    rv_file_close(renew_shell->owner, f);
    return ok;
}

/* Replace, append, move or delete one row. Renames and reordering playlists
 * never rewrite the streams. Reopen after any ambiguous publication failure. */
static int commit(unsigned at, unsigned dest, struct playlist *change, int rewrite)
{
    unsigned old = library->count, count = old + (at == old) - !change;
    if (count > UINT16_MAX || library->generation == UINT32_MAX) return 0;
    struct directory *disk = load();
    if (!disk) return 0;
    int current = disk->generation == library->generation && disk->crc == library->crc;
    rv_free(renew_shell->owner, disk);
    if (!current) return 0;
    unsigned n = sizeof *library + count * sizeof *change;
    struct directory *next = rv_alloc(renew_shell->owner, n);
    if (!next) return 0;
    next->magic = MAGIC;
    next->generation = library->generation + 1;
    next->count = count;
    char file[24];
    if (at < old && (rewrite || !change)) next->retired = library->items[at].token;
    if (change && rewrite) {
        change->token = change->count ? next->generation : 0;
        change->crc = rdb_crc32(paths, change->bytes);
        if (change->count) {
            filename(file, change->token);
            if (!publish(file, paths, change->bytes)) {
                if (cfw_disk_idle()) rv_file_delete(renew_shell->owner, file);
                goto fail;
            }
        }
    }
    memcpy(next->items, library->items, at * sizeof *change);
    if (change) next->items[at] = *change;
    if (at + 1 < old)
        memcpy(next->items + at + !!change, library->items + at + 1, (old - at - 1) * sizeof *change);
    if (dest < at) {
        memmove(next->items + dest + 1, next->items + dest, (at - dest) * sizeof *change);
        next->items[dest] = *change;
    } else if (dest > at) {
        memmove(next->items + at, next->items + at + 1, (dest - at) * sizeof *change);
        next->items[dest] = *change;
    }
    next->crc = rdb_crc32(next, n);
    const char *slot = slots[next->generation & 1];
    if (!publish(slot, next, n)) {
        /* No backup exists on first use. Don't strand a torn first write
         * that would make the next open look like two corrupt directories. */
        if (!library->generation && cfw_disk_idle()) rv_file_delete(renew_shell->owner, slot);
        goto fail;
    }
    if (library->retired && cfw_disk_idle()) {
        filename(file, library->retired);
        rv_file_delete(renew_shell->owner, file);
    }
    rv_free(renew_shell->owner, library);
    library = next;
    return 1;
fail:
    rv_free(renew_shell->owner, next);
    return 0;
}

static int open_tracks(const struct playlist *s, int resolve)
{
    release_tracks();
    if (!s->count) return 1;
    char name[24];
    filename(name, s->token);
    struct rv_file *f;
    paths = rv_alloc(renew_shell->owner, s->bytes);
    if (!paths || !cfw_disk_idle() || rv_file_open(renew_shell->owner, name, RV_FILE_READ, &f) != RV_OK) goto fail;
    int ok = read_bytes(f, paths, s->bytes) == 1 && eof(f);
    rv_file_close(renew_shell->owner, f);
    if (!ok || rdb_crc32(paths, s->bytes) != s->crc) goto fail;
    if (resolve) {
        order = rv_alloc(renew_shell->owner, s->count * sizeof *order);
        if (!order) goto fail;
    }
    const char *p = paths, *end = p + s->bytes;
    for (unsigned i = 0; i < s->count; ++i) {
        const char *start = p;
        while (p < end && *p) ++p;
        if (p == end || p - start < 2 || p - start > 257 || *start != '/') goto fail;
        if (resolve) {
            int id = browse_track_path(start);
            if (id == -2) goto fail;
            order[i] = id < 0 ? UINT16_MAX : (uint16_t)id;
        }
        ++p;
    }
    if (p == end) return 1;
fail:
    release_tracks();
    return 0;
}

/* Copy the player's freshly validated playback order, not the shell's last
 * drawn queue. No borrowed native row survives this synchronous call. */
static int append(struct playlist *s, int id, int keep_order)
{
    const uint16_t *rows;
    uint16_t single = (uint16_t)id;
    unsigned count = 1, current;
    if (id == -2) {
        if (player_queue_capture(&rows, &count, &current) < 0 || !count ||
            (current != UINT32_MAX && current >= count)) return 0;
        s->selected = current == UINT32_MAX ? 0 : current;
    } else rows = &single;
    if (count > UINT16_MAX - (unsigned)s->count) return 0;
    unsigned bytes = s->bytes;
    for (unsigned i = 0; i < count; ++i) {
        const char *path = music_path(rows[i]);
        if (!path || *path != '/') return 0;
        size_t len = strlen(path);
        if (len < 2 || len > 257) return 0;
        bytes += len + 1;
    }
    char *data = rv_alloc(renew_shell->owner, bytes);
    if (!data) return 0;
    uint16_t *ids = NULL;
    if (keep_order) {
        ids = rv_alloc(renew_shell->owner, (s->count + count) * sizeof *ids);
        if (!ids) {
            rv_free(renew_shell->owner, data);
            return 0;
        }
        if (s->count) memcpy(ids, order, s->count * sizeof *ids);
        memcpy(ids + s->count, rows, count * sizeof *ids);
    }
    if (s->bytes) memcpy(data, paths, s->bytes);
    char *p = data + s->bytes;
    for (unsigned i = 0; i < count; ++i) {
        const char *path = music_path(rows[i]);
        while ((*p++ = *path++)) {}
    }
    release_tracks();
    paths = data;
    order = ids;
    s->bytes = bytes;
    s->count += count;
    return 1;
}

static char *occurrence(unsigned row)
{
    char *p = paths;
    while (row--) p += strlen(p) + 1;
    return p;
}

/* 'to == count' deletes. Move the saved cursor with the occurrence, not
 * with its track ID; identical songs on either side may be different rows. */
static void move(struct playlist *s, unsigned from, unsigned to)
{
    char *src = occurrence(from);
    size_t len = strlen(src) + 1;
    unsigned sel = s->selected;
    if (to == s->count) {
        memmove(src, src + len, (paths + s->bytes) - (src + len));
        s->bytes -= len;
        --s->count;
        memmove(order + from, order + from + 1, (s->count - from) * sizeof *order);
        if (!s->count) s->selected = ORDINARY;
        else if (sel != ORDINARY && (sel > from || sel == s->count)) --s->selected;
    } else {
        char tmp[258];
        memcpy(tmp, src, len);
        char *dst = occurrence(to + (from < to));
        uint16_t id = order[from];
        if (from < to) {
            memmove(src, src + len, dst - (src + len));
            dst -= len;
            memmove(order + from, order + from + 1, (to - from) * sizeof *order);
        } else {
            memmove(dst + len, dst, src - dst);
            memmove(order + to + 1, order + to, (from - to) * sizeof *order);
        }
        memcpy(dst, tmp, len);
        order[to] = id;
        if (sel == from) s->selected = to;
        else if (from < sel && sel <= to) --s->selected;
        else if (to <= sel && sel < from) ++s->selected;
    }
}

enum page { LISTS, DETAIL, NAME, LETTER, SONGS, EDIT, MOVE, MOVE_LIST, DELETE_LIST, ERROR_PAGE };
enum { PLAY, ADD, RENAME, POSITION, DELETE_ROW, FIRST_SONG };
enum { SAVE, TYPE, ERASE, SPACE, CLEAR, CANCEL, NAME_ROWS };
static enum page page;
static int source;
static unsigned index_at, song, letter;
static char draft[64], value[32];
static const char alphabet[] = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789-_.!&'";

static int show(struct rv_panel *p, enum page next, unsigned count, unsigned row)
{
    page = next;
    p->count = count;
    p->selected = row;
    p->flags = next == LETTER ? RV_PANEL_ADJUST : 0;
    return RV_PANEL_OK;
}

static int close_panel(void)
{
    dispose();
    return RV_PANEL_CLOSE;
}

static int failed(struct rv_panel *p)
{
    dispose();
    return show(p, ERROR_PAGE, 1, 0);
}

static int lists(struct rv_panel *p, unsigned row)
{
    release_tracks();
    return show(p, LISTS, library->count + 1, row);
}

static int detail(struct rv_panel *p, unsigned row)
{
    return show(p, DETAIL, FIRST_SONG + library->items[index_at].count, row);
}

static int edit_name(struct rv_panel *p)
{
    letter = 0;
    if (index_at < library->count) memcpy(draft, library->items[index_at].name, sizeof draft);
    else rv_format(draft, sizeof draft, "%s %u", ui_tr(source == -2 ? "Queue" : "Playlist"),
                   (unsigned)library->generation + 1);
    return show(p, NAME, NAME_ROWS, SAVE);
}

static int save_name(struct rv_panel *p)
{
    unsigned len = strlen(draft);
    while (len && draft[len - 1] == ' ') draft[--len] = 0;
    if (!len) return RV_PANEL_UNAVAILABLE;
    for (unsigned i = 0; i < library->count; ++i)
        if (i != index_at && !rdb_strcasecmp_utf8(draft, library->items[i].name))
            return RV_PANEL_UNAVAILABLE;
    int create = index_at == library->count;
    struct playlist s = {.selected = ORDINARY};
    if (!create) s = library->items[index_at];
    memset(s.name, 0, sizeof s.name);
    memcpy(s.name, draft, len);
    if (create && source != -1 && !append(&s, source, 0)) return RV_PANEL_UNAVAILABLE;
    if (!commit(index_at, index_at, &s, create)) return failed(p);
    if (source != -1) return close_panel();
    return detail(p, create ? ADD : RENAME);
}

static int play(unsigned selected)
{
    const struct playlist *s = &library->items[index_at];
    if (selected >= s->count) return RV_PANEL_UNAVAILABLE;
    for (unsigned i = 0; i < s->count; ++i)
        if (order[i] == UINT16_MAX) return RV_PANEL_UNAVAILABLE;
    int started = s->selected == ORDINARY ? player_start(order, 0, s->count, selected) :
                                          player_restore(order, s->count, selected);
    if (!started) return RV_PANEL_UNAVAILABLE;
    music_show_player();
    return close_panel();
}

static unsigned song_id(unsigned row)
{
    const ui_library_t *lib = music_shell()->lib;
    return lib->title_order ? lib->title_order[row] : row;
}

static void draw(struct rv_panel *p, unsigned row)
{
    static const char *const names[] = {"Save", "Add Character", "Backspace", "Space", "Clear", "Cancel"};
    static const char *const actions[] = {"Play", "Add Song", "Rename", "Move Playlist", "Delete Playlist"};
    static const char *const edits[] = {"Play from Here", "Move to Position", "Remove Song"};
    const struct playlist *s;
    switch (page) {
    case ERROR_PAGE: p->label = ui_tr("Could not save playlist"); return;
    case LISTS:
        if (!row) p->label = ui_tr("New Playlist");
        else {
            s = &library->items[row - 1];
            p->label = s->name;
            if (s->selected == ORDINARY)
                rv_format(value, sizeof value, "%u", (unsigned)s->count);
            else rv_format(value, sizeof value, "%u / %u", s->selected + 1u, (unsigned)s->count);
            p->value = value;
        }
        return;
    case NAME:
    case LETTER:
        p->label = ui_tr(names[row]);
        if (row == SAVE) p->value = draft;
        if (row == TYPE) {
            value[0] = alphabet[letter];
            value[1] = 0;
            p->value = value;
            if (page == LETTER) p->label = ui_tr("Choose Character");
        }
        return;
    case MOVE_LIST:
        p->label = library->items[row].name;
        rv_format(value, sizeof value, "%u", row + 1);
        p->value = value;
        return;
    case DELETE_LIST:
        p->label = ui_tr(row ? "Delete Playlist" : "Cancel");
        if (row) p->value = library->items[index_at].name;
        return;
    case SONGS: {
        const ui_track_t *track = &music_shell()->lib->tracks[song_id(row)];
        p->label = track->title;
        p->value = track->artist;
        return;
    }
    case EDIT: p->label = ui_tr(edits[row]); return;
    case DETAIL:
    case MOVE: break;
    }
    s = &library->items[index_at];
    if (page == DETAIL) {
        if (row < FIRST_SONG) {
            p->label = ui_tr(row == PLAY && s->selected != ORDINARY ? "Restore Queue" : actions[row]);
            if (row == PLAY) p->value = s->name;
            return;
        }
        row -= FIRST_SONG;
    }
    p->label = order[row] == UINT16_MAX ? ui_tr("Missing Song") : music_shell()->lib->tracks[order[row]].title;
    if (page == DETAIL && row == s->selected) p->value = "\xe2\x9c\x93";
    else {
        rv_format(value, sizeof value, "%u", row + 1);
        p->value = value;
    }
}

static int back(struct rv_panel *p)
{
    switch (page) {
    case LISTS:
    case ERROR_PAGE: return close_panel();
    case NAME:
        if (source == -2) return close_panel();
        return index_at == library->count ? lists(p, 0) : detail(p, RENAME);
    case LETTER: return show(p, NAME, NAME_ROWS, TYPE);
    case DETAIL: return lists(p, index_at + 1);
    case MOVE_LIST: return detail(p, POSITION);
    case DELETE_LIST: return detail(p, DELETE_ROW);
    case SONGS: return detail(p, ADD);
    case MOVE: return show(p, EDIT, 3, 1);
    case EDIT: return detail(p, FIRST_SONG + song);
    }
    return RV_PANEL_UNAVAILABLE;
}

static int select_row(struct rv_panel *p, unsigned row, int quick_play)
{
    if (page == ERROR_PAGE) return close_panel();
    if (page == NAME || page == LETTER) {
        unsigned len = strlen(draft);
        if (row == SAVE || quick_play) return save_name(p);
        if (row == CANCEL) return back(p);
        if (row == TYPE && page == NAME) return show(p, LETTER, NAME_ROWS, TYPE);
        if (row == CLEAR) draft[0] = 0;
        if (row == ERASE && len) {
            do { --len; } while (len && ((unsigned char)draft[len] & 0xc0) == 0x80);
            draft[len] = 0;
        }
        if (row == TYPE || row == SPACE) {
            if (len == sizeof draft - 1 || (!len && row == SPACE)) return RV_PANEL_UNAVAILABLE;
            draft[len] = row == SPACE ? ' ' : alphabet[letter];
            draft[len + 1] = 0;
        }
        return show(p, NAME, NAME_ROWS, row == CLEAR ? TYPE : row);
    }
    if (page == LISTS) {
        index_at = row ? row - 1 : library->count;
        if (!row) return edit_name(p);
        if (!open_tracks(&library->items[index_at], source == -1)) return RV_PANEL_UNAVAILABLE;
        if (source >= 0) {
            struct playlist s = library->items[index_at];
            if (!append(&s, source, 0)) { release_tracks(); return RV_PANEL_UNAVAILABLE; }
            return commit(index_at, index_at, &s, 1) ? close_panel() : failed(p);
        }
        if (!quick_play) return detail(p, PLAY);
        unsigned start = library->items[index_at].selected;
        int result = play(start == ORDINARY ? 0 : start);
        if (result != RV_PANEL_CLOSE) release_tracks();
        return result;
    }
    struct playlist s = library->items[index_at];
    if (page == DETAIL) {
        if (row == PLAY) return play(s.selected == ORDINARY ? 0 : s.selected);
        if (row == RENAME) return edit_name(p);
        if (row == POSITION) return show(p, MOVE_LIST, library->count, index_at);
        if (row == DELETE_ROW) return show(p, DELETE_LIST, 2, 0);
        if (row == ADD) {
            unsigned count = music_shell()->lib->track_count;
            return count ? show(p, SONGS, count, 0) : RV_PANEL_UNAVAILABLE;
        }
        song = row - FIRST_SONG;
        return quick_play ? play(song) : show(p, EDIT, 3, 0);
    }
    if (page == MOVE_LIST) {
        if (row != index_at && !commit(index_at, row, &s, 0)) return failed(p);
        return lists(p, row + 1);
    }
    if (page == DELETE_LIST) {
        if (!row) return back(p);
        if (!commit(index_at, index_at, NULL, 0)) return failed(p);
        return lists(p, index_at < library->count ? index_at + 1 : library->count);
    }
    if (page == SONGS) {
        if (!append(&s, song_id(row), 1)) return RV_PANEL_UNAVAILABLE;
        song = s.count - 1;
    } else {
        if (page == EDIT) {
            if (!row) return play(song);
            if (row == 1) return show(p, MOVE, s.count, song);
            row = s.count;
        }
        if (row != song) move(&s, song, row);
        else return detail(p, FIRST_SONG + song);
        if (row < s.count) song = row;
        else if (song == s.count && song) --song;
    }
    if (!commit(index_at, index_at, &s, 1)) return failed(p);
    if (!s.count) release_tracks();
    return detail(p, s.count ? FIRST_SONG + song : ADD);
}

int panel_sets(struct rv_panel *p, int event, int arg)
{
    switch (event) {
    case RV_PANEL_OPEN:
        library = load();
        if (!library) return RV_PANEL_UNAVAILABLE;
        source = arg;
        index_at = library->count;
        return source == -2 ? edit_name(p) : lists(p, 0);
    case RV_PANEL_DISPOSE: dispose(); break;
    case RV_PANEL_BACK: return back(p);
    case RV_PANEL_ROW: draw(p, arg); break;
    case RV_PANEL_WHEEL: {
        int n = sizeof alphabet - 1;
        letter = ((int)letter + arg % n + n) % n;
        break;
    }
    case RV_PANEL_SELECT: return select_row(p, arg, 0);
    case RV_PANEL_PLAY:
        if (page == NAME || page == LETTER || (source == -1 &&
            ((page == LISTS && arg) || (page == DETAIL && (!arg || arg >= FIRST_SONG)))))
            return select_row(p, arg, 1);
        break;
    }
    return RV_PANEL_OK;
}
