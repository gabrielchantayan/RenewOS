/* SPDX-License-Identifier: GPL-3.0-only */
#include "music_tools.h"
#include "browse.h"
#include "player.h"
#include "prefs.h"
#include "progress.h"
#include "rv_libc.h"
#include "spoken.h"
#include "ui_locale.h"
#include "../../../payload/usb_mode.h"

/* Manual marks, opt-in music history and automatic spoken positions have
 * independent lifetimes. Keys are whole paths, never RDB offsets or ranks.
 * Keep absent files on disk so restoring a folder restores its marks. */
enum { MARKS, HISTORY, PROGRESS, STORES, PAGE = 32, READ_BYTES = 4096 };
static const char *const names[] = {"marks.bin", "history.bin", "progress.bin"};
struct detail {
    /* Marks: favorite bit and bookmark + 1. Progress: played bit and position. */
    uint32_t serial, count, seconds;
};
struct slot {
    struct detail data;
    uint32_t crc;
};
struct record {
    uint16_t bytes, tag;
    struct slot slots[2];
    char path[260]; /* native paths incl. terminator, padded to four bytes */
};
struct entry {
    struct detail data;
    uint32_t offset; /* first slot offset, low bit selects the last good copy */
};
static struct store {
    struct entry **pages;
    unsigned capacity, serial, end, tail;
    int loaded;
} stores[STORES];

static int is_spoken(int id)
{
    return id >= 0 && (unsigned)id >= music_count();
}

static struct entry *entry(unsigned file, unsigned id, int create)
{
    struct store *s = &stores[file];
    if (file == PROGRESS) id -= music_count();
    if (!s->pages) {
        if (!create) return NULL;
        unsigned n = file == HISTORY ? music_count() : media_count();
        if (file == PROGRESS) n -= music_count();
        s->capacity = (n + PAGE - 1) / PAGE;
        s->pages = rv_alloc(renew_shell->owner, s->capacity * sizeof(*s->pages));
        if (!s->pages) return NULL;
    }
    struct entry **block = &s->pages[id / PAGE];
    if (!*block && create) *block = rv_alloc(renew_shell->owner, PAGE * sizeof(**block));
    return *block ? *block + id % PAGE : NULL;
}

static void discard(unsigned file)
{
    struct store *s = &stores[file];
    if (s->pages) {
        for (unsigned i = 0; i < s->capacity; ++i)
            if (s->pages[i]) rv_free(renew_shell->owner, s->pages[i]);
        rv_free(renew_shell->owner, s->pages);
    }
    *s = (struct store){0};
}

static uint32_t checksum(const struct detail *data, uint32_t path_crc)
{
    return rdb_crc32(data, sizeof(*data)) ^ path_crc;
}

static int restore(unsigned file, const struct record *r)
{
    struct store *s = &stores[file];
    if (!r->path[0] || r->path[r->bytes - offsetof(struct record, path) - 1]) return 0;
    uint32_t path_crc = rdb_crc32(r->path, strlen(r->path));
    int good = -1;
    for (int i = 0; i < 2; ++i) {
        const struct slot *v = &r->slots[i];
        if (v->data.serial && v->crc == checksum(&v->data, path_crc) &&
            (good < 0 || v->data.serial > r->slots[good].data.serial)) good = i;
    }
    if (good < 0) return 1; /* neither copy committed; never guess a path */
    const struct detail *d = &r->slots[good].data;
    if (d->serial > s->serial) s->serial = d->serial;
    int id = browse_track_path(r->path);
    if (id < 0) return id == -1;
    /* A rebuild may reclassify a path. Only manual marks cross libraries. */
    if (file != MARKS && is_spoken(id) != (file == PROGRESS)) return 1;
    struct entry *e = entry(file, id, 1);
    if (!e) return 0;
    if (d->serial > e->data.serial) {
        e->data = *d;
        e->offset = s->end + offsetof(struct record, slots) + good;
    }
    return 1;
}

/* Stream the index once, on demand. An interrupted append is replaced in
 * place, padding the next append over the entire short tail. */
static int read_store(unsigned file, struct rv_file *f, uint8_t *buf)
{
    struct store *s = &stores[file];
    unsigned left = 0;
    for (;;) {
        uint32_t got;
        if (rv_file_read(renew_shell->owner, f, buf + left, READ_BYTES - left, &got) != RV_OK) return 0;
        if (!got) {
            s->tail = left;
            return 1;
        }
        left += got;
        uint8_t *p = buf;
        while (left >= offsetof(struct record, slots)) {
            const struct record *r = (const struct record *)p;
            if (r->tag != 0x4c10 + file || (r->bytes & 3) || r->bytes > sizeof(*r) ||
                r->bytes <= offsetof(struct record, path) || s->end > UINT32_MAX - r->bytes)
                return 0;
            if (left < r->bytes) break;
            if (!restore(file, r)) return 0;
            s->end += r->bytes;
            left -= r->bytes;
            p += r->bytes;
        }
        if (left && p != buf) memmove(buf, p, left);
    }
}

static int load(unsigned file)
{
    if (stores[file].loaded) return 1;
    if (!cfw_disk_idle()) return 0;
    struct rv_file *f;
    int status = rv_file_open(renew_shell->owner, names[file], RV_FILE_READ, &f);
    if (status == RV_OK) {
        uint8_t *buf = rv_alloc(renew_shell->owner, READ_BYTES);
        int ok = buf && read_store(file, f, buf);
        rv_file_close(renew_shell->owner, f);
        if (buf) rv_free(renew_shell->owner, buf);
        if (!ok) {
            discard(file);
            return 0;
        }
    } else if (status != RV_NOT_FOUND) return 0;
    stores[file].loaded = 1;
    return 1;
}

/* Only the first write for a path appends. Subsequent checkpoints replace
 * the older of two checksummed copies, leaving a valid one across power loss. */
static int save(unsigned file, unsigned id, struct entry *e, unsigned count, unsigned seconds)
{
    struct store *s = &stores[file];
    const char *path = music_path(id);
    if (!path || !*path || !cfw_disk_idle()) return 0;
    unsigned n = strlen(path) + 1;
    struct slot v = {{s->serial + 1, count, seconds}, 0};
    v.crc = checksum(&v.data, rdb_crc32(path, n - 1));
    struct record r;
    unsigned offset = e->offset ^ 1u;
    unsigned at = (offset & ~1u) + (offset & 1u) * sizeof(v);
    const void *data = &v;
    unsigned bytes = sizeof(v);
    if (!e->offset) {
        if (n > sizeof(r.path)) return 0;
        bytes = offsetof(struct record, path) + n;
        if (bytes < s->tail) bytes = s->tail;
        bytes = (bytes + 3) & ~3u;
        if (s->end > UINT32_MAX - bytes) return 0;
        at = s->end;
        offset = at + offsetof(struct record, slots);
        r.bytes = bytes;
        r.tag = 0x4c10 + file;
        r.slots[0] = v;
        r.slots[1] = (struct slot){0};
        memcpy(r.path, path, n);
        memset(r.path + n, 0, bytes - offsetof(struct record, path) - n);
        data = &r;
    }
    struct rv_file *f;
    if (rv_file_open(renew_shell->owner, names[file], RV_FILE_WRITE, &f) != RV_OK) return 0;
    int ok = (!at || rv_file_seek(renew_shell->owner, f, at) == RV_OK) &&
             rv_file_write(renew_shell->owner, f, data, bytes) == RV_OK;
    rv_file_close(renew_shell->owner, f);
    if (!ok) {
        if (!e->offset) s->tail = bytes;
        return 0;
    }
    if (!e->offset) {
        s->end += bytes;
        s->tail = 0;
    }
    s->serial = v.data.serial;
    *e = (struct entry){v.data, offset};
    return 1;
}

static struct entry *mark(unsigned id)
{
    if (id >= media_count() || !load(MARKS)) return NULL;
    return entry(MARKS, id, 1);
}

int listening_is_favorite(unsigned id)
{
    if (id >= music_count() || !load(MARKS)) return -1;
    const struct entry *e = entry(MARKS, id, 0);
    return e && e->data.count;
}

int listening_favorite(unsigned id)
{
    if (id >= music_count()) return 0;
    struct entry *e = mark(id);
    return e && save(MARKS, id, e, !e->data.count, e->data.seconds);
}

int listening_bookmark(unsigned id, unsigned seconds)
{
    if (seconds > UINT32_MAX / 1000u) return 0;
    struct entry *e = mark(id);
    return e && save(MARKS, id, e, e->data.count, seconds + 1);
}

static int enabled, unsaved;
static struct progress {
    int id, playing, counted, dirty, seeking;
    unsigned elapsed, checkpoint;
} current;
static struct {
    enum { NO_SEEK, WAIT_READY, WAIT_POSITION } state;
    unsigned id, ms, started, serial;
} resume;

static int finished(unsigned id, unsigned elapsed)
{
    unsigned length = music_shell()->lib->tracks[id].duration_sec;
    return length && elapsed >= length - (length > 2 ? 2 : 0);
}

struct spoken_progress progress_get(unsigned id)
{
    if (id < music_count() || id >= media_count() || !load(PROGRESS))
        return (struct spoken_progress){0};
    /* The browser can open between timer checkpoints. Do not write on scroll. */
    if (current.id == (int)id && current.dirty) {
        int done = finished(id, current.elapsed);
        return (struct spoken_progress){stores[PROGRESS].serial + 1,
                                        done ? 0 : current.elapsed, done};
    }
    const struct entry *e = entry(PROGRESS, id, 0);
    if (!e) return (struct spoken_progress){0};
    unsigned seconds = e->data.seconds;
    int done = e->data.count || finished(id, seconds);
    return (struct spoken_progress){e->data.serial, done ? 0 : seconds, done};
}

static void checkpoint(void)
{
    if (!current.dirty) return;
    unsigned id = current.id;
    int spoken = is_spoken(id);
    unsigned file = spoken ? PROGRESS : HISTORY;
    struct entry *e = load(file) ? entry(file, id, 1) : NULL;
    current.checkpoint = Clock_GetMicroseconds();
    unsigned count = e ? e->data.count : 0;
    if (spoken) count = finished(id, current.elapsed);
    else if (!current.counted && count < UINT32_MAX) ++count;
    current.dirty = !e || !save(file, id, e, count, current.elapsed);
    if (!spoken) unsaved = current.dirty;
    if (!current.dirty) current.counted = 1;
}

static void end_play(void)
{
    checkpoint();
    current = (struct progress){.id = -1};
}

static void request_seek(unsigned id, uint32_t ms, uint32_t now)
{
    resume.state = WAIT_READY;
    resume.id = id;
    resume.ms = ms;
    resume.started = now;
}

void progress_start(unsigned id, uint32_t ms)
{
    end_play();
    request_seek(id, ms, Clock_GetMicroseconds());
    resume.serial = player_seek_serial();
}

/* Track selection, decoder readiness and the first post-seek position can
 * arrive on separate ticks. Never replace a saved position with startup audio.
 * A later user seek takes precedence, even before the first decoder tick. */
static int seek_pending(unsigned elapsed, uint32_t now)
{
    if (resume.state == WAIT_READY) {
        if (resume.ms == UINT32_MAX) {
            unsigned seconds = progress_get(resume.id).seconds;
            if (!seconds || seconds > UINT32_MAX / 1000u) {
                resume.state = NO_SEEK;
                return 0;
            }
            resume.ms = seconds * 1000u;
        }
        if (player_seek_to(resume.id, resume.ms)) {
            resume.serial = player_seek_serial();
            resume.state = WAIT_POSITION;
            resume.started = now;
        }
        return 1;
    }
    if (resume.state == WAIT_POSITION) {
        /* Up to 2x playback speed, with one second of clock rounding. */
        unsigned position = resume.ms / 1000u;
        if (elapsed + 1 < position || elapsed > position + 1 + (now - resume.started) / 500000u)
            return 1;
        resume.state = NO_SEEK;
    }
    return 0;
}

void listening_update(void)
{
    const ui_shell_t *sh = music_shell();
    int id = sh->playback.track_index;
    int spoken = is_spoken(id);
    if (!cfw_disk_idle()) return;
    unsigned serial = player_seek_serial();
    int manual = resume.serial != serial;
    resume.serial = serial;
    if (!enabled && !spoken && current.id < 0 && !resume.state) return;
    unsigned elapsed = sh->playback.elapsed_sec;
    uint32_t now = Clock_GetMicroseconds();
    if (manual || (id >= 0 && (unsigned)id != resume.id) || now - resume.started >= 10000000u)
        resume.state = NO_SEEK;
    int playing = sh->status.is_playing;
    if (current.id != id || (id >= 0 && !manual && !current.seeking &&
                             elapsed < current.elapsed && elapsed <= 1 &&
                             finished(id, current.elapsed))) {
        end_play();
        if (id < 0 || (!spoken && !enabled && !resume.state)) return;
        /* Queue advances have no panel callback. Adopt native playback already
         * in progress rather than jumping back when reopening the shell. */
        if (spoken && !resume.state && !manual && elapsed <= 1)
            request_seek(id, UINT32_MAX, now);
        current.id = id;
        current.checkpoint = now;
    }
    int landed = resume.state == WAIT_POSITION;
    if (id < 0 || seek_pending(elapsed, now)) return;
    if (!enabled && !spoken) {
        current.id = -1;
        return;
    }
    int changed = elapsed != current.elapsed;
    if (spoken) {
        /* A paused seek, including a return to chapter one, is intentional.
         * It can take another tick to appear on the native clock. A stop
         * that clears that same clock isn't a seek. */
        if (manual) current.seeking = 1;
        if (changed && current.seeking) {
            current.seeking = 0;
            landed = 1;
        }
        if (landed || (changed && elapsed && (playing || current.playing)))
            current.dirty = 1;
    } else if (current.playing && elapsed && changed) {
        /* Credit music once the clock advances, never for a paused selection. */
        current.dirty = 1;
    }
    if (elapsed || landed || (!spoken && playing)) current.elapsed = elapsed;
    if ((!playing && (current.playing || landed)) ||
        (current.dirty && now - current.checkpoint >= 60000000u))
        checkpoint();
    current.playing = playing;
}

static uint16_t *rows;
static void release_rows(void)
{
    if (rows) rv_free(renew_shell->owner, rows);
    rows = NULL;
}

void listening_open(void)
{
    enabled = rv_setting_get_int(renew_shell->owner, KEY_HISTORY) == 1;
    current.id = -1;
    resume.serial = player_seek_serial();
}

void listening_close(void)
{
    /* Live settings reset can revoke consent before the shell closes. */
    if (current.dirty && !is_spoken(current.id) && rv_setting_get_int(renew_shell->owner, KEY_HISTORY) != 1)
        current.dirty = 0;
    end_play();
    resume.state = NO_SEEK;
    enabled = unsaved = 0;
    release_rows();
    discard(PROGRESS);
    discard(HISTORY);
    discard(MARKS);
}

enum page {
    FAVORITES, BOOKMARKS, OPTIONS, CONTINUE, ALBUMS, RECENT, MOST, NEVER, RANDOM,
    ROOT, CLEAR, REMOVE
};
static const char *const labels[] = {
    "Favorites", "Audiobook Bookmarks", "Listening History", "Continue Listening",
    "Resume Recent Albums", "Recently Played", "Most Played", "Never Played",
    "Random Unplayed Album"
};
static enum page page, parent;
static int selection, count;

static void root(struct rv_panel *p, int selected)
{
    release_rows();
    page = ROOT;
    *p = (struct rv_panel){.meter = -1, .count = enabled ? ROOT : OPTIONS + 1, .selected = selected};
}

static void options(struct rv_panel *p)
{
    page = OPTIONS;
    *p = (struct rv_panel){.meter = -1, .count = 3, .selected = enabled};
}

static int earlier(unsigned a, unsigned b, const void *context)
{
    (void)context;
    unsigned file = page == BOOKMARKS ? MARKS : HISTORY;
    const struct detail *x = &entry(file, a, 0)->data, *y = &entry(file, b, 0)->data;
    if (page == MOST && x->count != y->count) return x->count > y->count;
    return x->serial != y->serial ? x->serial > y->serial : a < b;
}

static int last_song(const ui_album_t *a)
{
    int latest = -1;
    unsigned serial = 0;
    for (unsigned i = a->first_track; i < a->first_track + a->track_count; ++i) {
        const struct entry *e = entry(HISTORY, i, 0);
        if (e && e->data.serial > serial) {
            latest = i;
            serial = e->data.serial;
        }
    }
    return latest;
}

static unsigned collect(enum page list, uint16_t *out)
{
    const ui_library_t *lib = music_shell()->lib;
    unsigned n = 0;
    if (list == ALBUMS) {
        for (unsigned i = 0; i < lib->album_count; ++i) {
            int song = last_song(&lib->albums[i]);
            if (song < 0) continue;
            if (out) out[n] = song;
            ++n;
        }
        return n;
    }
    unsigned file = list <= BOOKMARKS ? MARKS : HISTORY;
    unsigned limit = list == BOOKMARKS ? media_count() : music_count();
    for (unsigned i = 0; i < limit; ++i) {
        unsigned id = (list == FAVORITES || list == NEVER) && lib->title_order ? lib->title_order[i] : i;
        const struct entry *e = entry(file, id, 0);
        if (list == BOOKMARKS) {
            if (!e || !e->data.seconds) continue;
        } else if (list == NEVER) {
            if (e && e->data.count) continue;
        } else {
            if (!e || !e->data.count) continue;
            if (list == CONTINUE && (!e->data.seconds || finished(id, e->data.seconds))) continue;
        }
        if (out) out[n] = id;
        ++n;
    }
    return n;
}

static int play(unsigned id, unsigned seconds, int selected)
{
    int ok;
    if (is_spoken(id)) {
        ok = spoken_play_from(id);
    } else if (selected < 0) {
        const ui_library_t *lib = music_shell()->lib;
        const ui_album_t *a = &lib->albums[lib->tracks[id].album_index];
        if (page == ALBUMS && finished(id, seconds)) {
            if (++id == a->first_track + a->track_count) id = a->first_track;
            seconds = 0;
        }
        ok = player_start(NULL, a->first_track, a->track_count, id - a->first_track);
    } else {
        ok = player_start(rows, 0, count, selected);
    }
    if (!ok) return RV_PANEL_UNAVAILABLE;
    if ((seconds || is_spoken(id)) && seconds <= UINT32_MAX / 1000u)
        progress_start(id, seconds * 1000u);
    else {
        end_play();
        resume.state = NO_SEEK;
    }
    release_rows();
    music_show_player();
    return RV_PANEL_CLOSE;
}

static void show_list(struct rv_panel *p, int at)
{
    *p = (struct rv_panel){.meter = -1, .count = count ? count : 1,
                           .flags = count ? 0 : RV_PANEL_READONLY,
                           .selected = count ? rv_clamp(at, 0, count - 1) : 0};
}

static int open_list(struct rv_panel *p, enum page list)
{
    if (list == OPTIONS) {
        options(p);
        return RV_PANEL_OK;
    }
    if (list > OPTIONS) checkpoint();
    if (!load(list <= BOOKMARKS ? MARKS : HISTORY)) return RV_PANEL_UNAVAILABLE;
    if (list == RANDOM) {
        /* Reservoir sampling: equal chance per whole album, no temporary list. */
        const ui_library_t *lib = music_shell()->lib;
        uint32_t random = Clock_GetMicroseconds(), seen = 0;
        unsigned chosen = 0;
        for (unsigned i = 0; i < lib->album_count; ++i) {
            const ui_album_t *a = &lib->albums[i];
            if (!a->track_count || last_song(a) >= 0) continue;
            random = 1664525u * random + 1013904223u;
            if (((uint64_t)random * ++seen) < (1ull << 32)) chosen = a->first_track;
        }
        if (seen) return play(chosen, 0, -1);
        count = 0;
    } else {
        count = collect(list, NULL);
        if (count) {
            rows = rv_alloc(renew_shell->owner, count * sizeof(*rows));
            if (!rows) return RV_PANEL_UNAVAILABLE;
            collect(list, rows);
        }
    }
    page = list;
    if (count > 1 && list != NEVER && list != FAVORITES) browse_sort_ids(rows, count, earlier, NULL);
    show_list(p, 0);
    return RV_PANEL_OK;
}

static void row(struct rv_panel *p, int at)
{
    static char value[16];
    if (page == ROOT) {
        p->label = ui_tr(labels[at]);
        if (at == OPTIONS) p->value = ui_tr(!enabled ? "Off" : unsaved ? "Not Saved" : "On");
    } else if (page == OPTIONS) {
        p->label = ui_tr(!at ? "Off" : at == 1 ? "On" : "Clear History");
        if (at == enabled) p->value = "\xe2\x9c\x93";
    } else if (page == CLEAR || page == REMOVE) {
        p->label = ui_tr(!at ? "Cancel" : page == CLEAR ? "Clear History" :
                         parent == FAVORITES ? "Remove Favorite" : "Delete Bookmark");
    } else if (!count) {
        p->label = ui_tr(page == RANDOM ? "No Unplayed Albums" : "No Songs");
    } else {
        unsigned id = rows[at];
        const ui_track_t *t = &music_shell()->lib->tracks[id];
        p->label = t->title;
        p->value = t->artist;
        if (page == ALBUMS) {
            const ui_album_t *a = &music_shell()->lib->albums[t->album_index];
            p->label = a->title;
            p->value = a->album_artist;
        } else if (page == MOST) {
            rv_format_number(value, sizeof(value), entry(HISTORY, id, 0)->data.count);
            p->value = value;
        } else if (page == BOOKMARKS || page == CONTINUE) {
            unsigned sec = page == BOOKMARKS ? entry(MARKS, id, 0)->data.seconds - 1 :
                                               entry(HISTORY, id, 0)->data.seconds;
            rv_format_duration(value, sizeof(value), sec);
            p->value = value;
        }
    }
}

static int confirm(struct rv_panel *p, int yes)
{
    if (page == CLEAR) {
        if (yes) {
            if (!cfw_disk_idle()) return RV_PANEL_UNAVAILABLE;
            struct rv_file *f;
            int status = rv_file_open(renew_shell->owner, names[HISTORY], RV_FILE_READ, &f);
            if (status == RV_OK) {
                rv_file_close(renew_shell->owner, f);
                if (rv_file_delete(renew_shell->owner, names[HISTORY]) != RV_OK) return RV_PANEL_UNAVAILABLE;
            } else if (status != RV_NOT_FOUND) return RV_PANEL_UNAVAILABLE;
            discard(HISTORY);
            if (!is_spoken(current.id)) current = (struct progress){.id = -1};
            unsaved = 0;
        }
        options(p);
    } else {
        if (yes) {
            unsigned id = rows[selection];
            struct entry *e = entry(MARKS, id, 0);
            if (!save(MARKS, id, e, parent == FAVORITES ? 0 : e->data.count,
                      parent == BOOKMARKS ? 0 : e->data.seconds)) return RV_PANEL_UNAVAILABLE;
            --count;
            memmove(rows + selection, rows + selection + 1, (count - selection) * sizeof(*rows));
        }
        page = parent;
        show_list(p, selection);
    }
    return RV_PANEL_OK;
}

int panel_listening(struct rv_panel *p, int event, int arg)
{
    if (event == RV_PANEL_OPEN) root(p, 0);
    else if (event == RV_PANEL_DISPOSE) release_rows();
    else if (event == RV_PANEL_ROW) row(p, arg);
    else if (event == RV_PANEL_BACK) {
        if (page == ROOT) return RV_PANEL_CLOSE;
        if (page == CLEAR || page == REMOVE) return confirm(p, 0);
        root(p, page);
    } else if (event == RV_PANEL_HOLD && (page == FAVORITES || page == BOOKMARKS) && count) {
        selection = arg;
        parent = page;
        page = REMOVE;
        *p = (struct rv_panel){.meter = -1, .count = 2};
    } else if (event == RV_PANEL_SELECT || event == RV_PANEL_PLAY) {
        if (page == ROOT) return open_list(p, arg);
        if (page == CLEAR || page == REMOVE) return event == RV_PANEL_SELECT ? confirm(p, arg) : RV_PANEL_OK;
        if (page == OPTIONS) {
            if (event != RV_PANEL_SELECT) return RV_PANEL_OK;
            if (arg == 2) {
                page = CLEAR;
                *p = (struct rv_panel){.meter = -1, .count = 2};
                return RV_PANEL_OK;
            }
            if (enabled != arg) {
                if (!cfw_disk_idle()) return RV_PANEL_UNAVAILABLE;
                if (!is_spoken(current.id)) checkpoint();
                if (rv_setting_set_int(renew_shell->owner, KEY_HISTORY, arg) != RV_OK) return RV_PANEL_UNAVAILABLE;
                if (!is_spoken(current.id)) current = (struct progress){.id = -1};
                enabled = arg;
                unsaved = 0;
                rv_setting_flush();
                if (!enabled) discard(HISTORY);
            }
            root(p, OPTIONS);
        } else if (count) {
            unsigned id = rows[arg];
            if (page == BOOKMARKS) return play(id, entry(MARKS, id, 0)->data.seconds - 1, -1);
            if (page == CONTINUE || page == ALBUMS) return play(id, entry(HISTORY, id, 0)->data.seconds, -1);
            return play(id, 0, arg);
        }
    }
    return RV_PANEL_OK;
}
