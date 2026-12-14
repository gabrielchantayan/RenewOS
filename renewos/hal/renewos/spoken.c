/* SPDX-License-Identifier: GPL-3.0-only */
#include "spoken.h"
#include "browse.h"
#include "music_tools.h"
#include "player.h"
#include "progress.h"
#include "rv_libc.h"
#include "ui_locale.h"

/* RDB albums are ordered by name; album_artist_albums supplies the same
 * albums in author/book order. Filter once on open. Only the selected book
 * or show needs a playback sort. Every entry in files is a global UI ID. */
enum page { AUTHORS, GROUPS, FILES, CHAPTERS };
static struct {
    const struct rdb *db;
    uint16_t *files, *groups, *authors;
    unsigned group_count, author_count, author, group;
    enum page page;
    int podcast;
} shelf;

static void close_shelf(void)
{
    if (shelf.page == CHAPTERS) release_chapters();
    if (shelf.files) rv_free(renew_shell->owner, shelf.files);
    memset(&shelf, 0, sizeof shelf);
}

static const char *group_name(unsigned group)
{
    unsigned album = music_track(shelf.files[shelf.groups[group]])->album_id;
    return rdb_str(shelf.db, shelf.db->albums[album].name_off);
}

static unsigned group_base(void)
{
    return shelf.authors ? shelf.authors[shelf.author] : 0;
}

static void list_groups(struct rv_panel *p)
{
    unsigned base = group_base();
    shelf.page = GROUPS;
    p->count = (shelf.authors ? shelf.authors[shelf.author + 1] : shelf.group_count) - base;
    p->selected = shelf.group - base;
}

static void album_files(uint16_t *ids, const struct rdb_album *album, unsigned base)
{
    unsigned first = base + album->first_track_idx;
    for (unsigned i = 0; i < album->track_count; ++i) ids[i] = first + i;
}

static int open_shelf(struct rv_panel *p, int podcast)
{
    close_shelf();
    *p = (struct rv_panel){.meter = -1};
    shelf.podcast = podcast;
    const struct rdb *db = shelf.db = spoken_db();
    if (db && db->track_count) {
        unsigned base = music_count(), used = 0, author = RDB_INVALID_ID;
        unsigned flag = podcast ? RDB_ALBUM_FLAG_PODCAST : RDB_ALBUM_FLAG_AUDIOBOOK;
        int grouped = !podcast && !music_shell()->settings.books.flat;
        unsigned words = db->track_count + db->album_count + 1;
        if (grouped) words += db->album_artist_count + 1;
        shelf.files = rv_alloc(renew_shell->owner, words * sizeof *shelf.files);
        if (!shelf.files) return RV_PANEL_UNAVAILABLE;
        shelf.groups = shelf.files + db->track_count;
        if (grouped) shelf.authors = shelf.groups + db->album_count + 1;
        for (unsigned i = 0; i < db->album_count; ++i) {
            const struct rdb_album *a = &db->albums[grouped ? db->album_artist_albums[i] : i];
            if (!(a->flags & flag)) continue;
            unsigned start = used;
            album_files(shelf.files + start, a, base);
            used += a->track_count;
            /* Episode credits can change from guest to guest within a show. */
            if (podcast && shelf.group_count &&
                !rdb_strcasecmp_utf8(group_name(shelf.group_count - 1), rdb_str(db, a->name_off)))
                continue;
            if (grouped && author != a->album_artist_id) {
                author = a->album_artist_id;
                shelf.authors[shelf.author_count++] = shelf.group_count;
            }
            shelf.groups[shelf.group_count++] = start;
        }
        shelf.groups[shelf.group_count] = used;
        if (grouped) shelf.authors[shelf.author_count] = shelf.group_count;
    }
    if (!shelf.group_count) {
        close_shelf();
        p->flags = RV_PANEL_READONLY | RV_PANEL_TEXT;
        p->count = 3;
    } else if (shelf.authors) p->count = shelf.author_count;
    else list_groups(p);
    return RV_PANEL_OK;
}

static const char *filename(unsigned id)
{
    const char *name = music_path(id);
    for (const char *s = name; *s; ++s)
        if (*s == '/') name = s + 1;
    return name;
}

static int digit(char c)
{
    return c >= '0' && c <= '9';
}

/* Compare the significant parts of digit runs, not converted integers:
 * numbers in filenames (including timestamps) need not fit in a word. */
static int natural(const char *a, const char *b)
{
    while (*a && *b) {
        if (digit(*a) && digit(*b)) {
            while (*a == '0') ++a;
            while (*b == '0') ++b;
            const char *x = a, *y = b;
            while (digit(*a)) ++a;
            while (digit(*b)) ++b;
            if (a - x != b - y) return a - x < b - y ? -1 : 1;
            int d = memcmp(x, y, a - x);
            if (d) return d;
        } else {
            unsigned x = rdb_fold_next(&a), y = rdb_fold_next(&b);
            if (x != y) return x < y ? -1 : 1;
        }
    }
    return !!*a - !!*b;
}

static int before(unsigned a, unsigned b, const void *ctx)
{
    int podcast = *(const int *)ctx;
    const struct rdb_track *x = music_track(a), *y = music_track(b);
    if (podcast) {
        unsigned dx = rdb_published(x), dy = rdb_published(y);
        if (dx != dy) return dx > dy;
    }
    unsigned dx = x->disc_number ? x->disc_number : 1;
    unsigned dy = y->disc_number ? y->disc_number : 1;
    if (dx != dy) return podcast ? dx > dy : dx < dy;
    if (x->track_number != y->track_number) {
        if (!x->track_number || !y->track_number) return x->track_number != 0;
        return podcast ? x->track_number > y->track_number : x->track_number < y->track_number;
    }
    int d = natural(filename(a), filename(b));
    return d ? (podcast ? d > 0 : d < 0) : a < b;
}

static unsigned sort_from(uint16_t *ids, unsigned n, unsigned id, int podcast)
{
    browse_sort_ids(ids, n, before, &podcast);
    for (unsigned i = 0; i < n; ++i)
        if (ids[i] == id) return i;
    return n;
}

uint16_t *book_files(unsigned id, unsigned *count, unsigned *selected)
{
    const struct rdb *db = spoken_db();
    unsigned base = music_count();
    if (!db || id - base >= db->track_count) return NULL;
    const struct rdb_track *t = music_track(id);
    if (!(t->flags & RDB_TRACK_FLAG_AUDIOBOOK)) return NULL;
    const struct rdb_album *a = &db->albums[t->album_id];
    uint16_t *ids = rv_alloc(renew_shell->owner, a->track_count * sizeof *ids);
    if (!ids) return NULL;
    album_files(ids, a, base);
    unsigned at = sort_from(ids, a->track_count, id, 0);
    if (at == a->track_count) {
        rv_free(renew_shell->owner, ids);
        return NULL;
    }
    *count = a->track_count;
    *selected = at;
    return ids;
}

static int play(uint16_t *ids, unsigned count, unsigned selected, uint32_t ms)
{
    if (!player_start_spoken(ids, count, selected)) return RV_PANEL_UNAVAILABLE;
    progress_start(ids[selected], ms);
    close_shelf();
    music_show_player();
    return RV_PANEL_CLOSE;
}

/* A whole-book start continues the most recently interrupted file. At a
 * chapter boundary, advance to the next file rather than replaying it. */
static unsigned resume_index(const uint16_t *ids, unsigned n)
{
    unsigned first = n, recent = 0, next = 0;
    for (unsigned i = 0; i < n; ++i) {
        struct spoken_progress pos = progress_get(ids[i]);
        if (!pos.played && first == n) first = i;
        if (pos.serial > recent && (pos.seconds || (!shelf.podcast && pos.played))) {
            recent = pos.serial;
            next = i + (pos.played != 0);
        }
    }
    if (recent && next < n && !progress_get(ids[next]).played) return next;
    return first < n ? first : 0;
}

static int enter_group(struct rv_panel *p, unsigned index, int start)
{
    shelf.group = index;
    unsigned at = shelf.groups[index], n = shelf.groups[index + 1] - at;
    uint16_t *ids = shelf.files + at;
    browse_sort_ids(ids, n, before, &shelf.podcast);
    unsigned selected = resume_index(ids, n);
    if (start) return play(ids, n, selected, UINT32_MAX);
    if (!shelf.podcast && n == 1) {
        int chapters = read_chapters(ids[0]);
        if (chapters < 0) return RV_PANEL_UNAVAILABLE;
        if (chapters) {
            shelf.page = CHAPTERS;
            p->count = chapters + 1; /* Play/Continue, then exact starts */
            p->selected = 0;
            return RV_PANEL_OK;
        }
        release_chapters();
    }
    shelf.page = FILES;
    p->count = n;
    p->selected = selected;
    return RV_PANEL_OK;
}

int spoken_play_from(unsigned id)
{
    const struct rdb_track *t = music_track(id);
    if (!t || !(t->flags & RDB_TRACK_FLAG_SPOKEN)) return 0;
    if (t->flags & RDB_TRACK_FLAG_AUDIOBOOK) {
        unsigned count, selected;
        uint16_t *ids = book_files(id, &count, &selected);
        if (!ids) return 0;
        int started = player_start_spoken(ids, count, selected);
        rv_free(renew_shell->owner, ids);
        return started;
    }
    struct rv_panel p;
    if (open_shelf(&p, 1) != RV_PANEL_OK) return 0;
    int started = 0;
    for (unsigned i = 0; i < shelf.group_count; ++i) {
        if (rdb_strcasecmp_utf8(group_name(i), rdb_str(shelf.db, t->album_off))) continue;
        unsigned at = shelf.groups[i], n = shelf.groups[i + 1] - at;
        uint16_t *ids = shelf.files + at;
        unsigned selected = sort_from(ids, n, id, 1);
        if (selected < n) started = player_start_spoken(ids, n, selected);
        break;
    }
    close_shelf();
    return started;
}

static void file_row(struct rv_panel *p, unsigned id)
{
    static char value[96], elapsed[16];
    const struct rdb_track *t = music_track(id);
    struct spoken_progress pos = progress_get(id);
    p->label = rdb_str(shelf.db, t->title_off);
    if (shelf.page == CHAPTERS) p->label = ui_tr(pos.seconds ? "Continue" : "Play");
    if (pos.seconds) {
        rv_format_duration(elapsed, sizeof elapsed, pos.seconds);
        p->value = elapsed;
    } else p->value = ui_tr(pos.played ? "Played" : "Unplayed");
    unsigned date = shelf.podcast ? rdb_published(t) : 0;
    if (date) {
        rv_format(value, sizeof value, "%04u-%02u-%02u  %s", date / 10000, date / 100 % 100,
                  date % 100, p->value);
        p->value = value;
    }
}

static const char *group_author(unsigned group)
{
    const struct rdb_track *t = music_track(shelf.files[shelf.groups[group]]);
    const char *name = rdb_str(shelf.db, shelf.db->album_artists[t->album_artist_id].name_off);
    return !strcmp(name, "Unknown Artist") ? ui_tr("Unknown Author") : name;
}

/* Weight the saved position of each file by its actual length. A missing
 * duration makes the ratio unknowable, but not the two endpoints. */
static const char *completion(unsigned group)
{
    static char percent[5];
    uint64_t elapsed = 0, total = 0;
    int started = 0, finished = 1, missing = 0;
    for (unsigned i = shelf.groups[group]; i < shelf.groups[group + 1]; ++i) {
        unsigned id = shelf.files[i];
        struct spoken_progress pos = progress_get(id);
        unsigned length = music_track(id)->duration_ms;
        if (!length) missing = 1;
        if (pos.played || pos.seconds) started = 1;
        if (!pos.played) finished = 0;
        if (missing && started && !finished) return ui_tr("In Progress");
        uint64_t ms = (uint64_t)pos.seconds * 1000;
        elapsed += pos.played || ms > length ? length : ms;
        total += length;
    }
    if (!started) return "0%";
    if (finished) return "100%";
    rv_format(percent, sizeof percent, "%u%%", (unsigned)(elapsed * 100 / total));
    return percent;
}

static void group_row(struct rv_panel *p, unsigned group)
{
    const char *title = group_name(group);
    p->label = title;
    if (shelf.podcast) return;
    /* In title order namesakes are adjacent, but still separate albums. */
    if (!shelf.authors &&
        ((group && !rdb_strcasecmp_utf8(title, group_name(group - 1))) ||
         (group + 1 < shelf.group_count && !rdb_strcasecmp_utf8(title, group_name(group + 1))))) {
        static char label[256];
        rv_format(label, sizeof label, "%s (%s)", title, group_author(group));
        p->label = label;
    }
    if (music_shell()->settings.books.completion) p->value = completion(group);
}

static unsigned initial(unsigned row)
{
    if (shelf.page == AUTHORS) return browse_initial(group_author(shelf.authors[row]));
    return browse_initial(group_name(row + group_base()));
}

int spoken_jump_delta(const struct rv_panel *p, int dir)
{
    int at = p->selected, last = p->count - 1;
    if (dir > 0 ? at >= last : !at) return 0;
    /* Files and chapters are in playback order, not alphabetical order.
     * Step through them without opening tags or loading progress while held. */
    if (shelf.page == FILES || shelf.page == CHAPTERS) return dir;
    int row = dir > 0 ? at : at - 1;
    unsigned key = initial(row);
    if (dir > 0) {
        while (++row < last && initial(row) == key) {}
    } else {
        while (row && initial(row - 1) == key) --row;
    }
    return row - at;
}

static int panel(struct rv_panel *p, int event, int arg, int podcast)
{
    if (event == RV_PANEL_OPEN) return open_shelf(p, podcast);
    if (event == RV_PANEL_DISPOSE) {
        close_shelf();
        return RV_PANEL_OK;
    }
    if (event == RV_PANEL_BACK) {
        if (shelf.page == FILES || shelf.page == CHAPTERS) {
            if (shelf.page == CHAPTERS) release_chapters();
            list_groups(p);
        } else if (shelf.page == GROUPS && shelf.authors) {
            shelf.page = AUTHORS;
            p->count = shelf.author_count;
            p->selected = shelf.author;
        } else {
            close_shelf();
            return RV_PANEL_CLOSE;
        }
        return RV_PANEL_OK;
    }
    if (event != RV_PANEL_ROW && event != RV_PANEL_SELECT && event != RV_PANEL_PLAY)
        return RV_PANEL_OK;
    if (arg < 0 || arg >= p->count) return RV_PANEL_UNAVAILABLE;
    if (p->flags & RV_PANEL_TEXT) {
        if (arg == 0) p->label = ui_tr(podcast ? "No Podcasts" : "No Audiobooks");
        if (arg == 1) p->label = podcast ? "/Podcasts/Show/" : "/Audiobooks/Author/Book/";
        if (arg == 2) p->label = ui_tr("Rockbox scan paths or database.ignore can exclude this folder.");
    } else if (shelf.page == AUTHORS) {
        unsigned group = shelf.authors[arg];
        if (event == RV_PANEL_ROW) {
            p->label = group_author(group);
        } else {
            shelf.author = arg;
            shelf.group = group;
            list_groups(p);
        }
    } else if (shelf.page == GROUPS) {
        unsigned index = arg + group_base();
        if (event == RV_PANEL_ROW) group_row(p, index);
        else return enter_group(p, index, event == RV_PANEL_PLAY);
    } else {
        unsigned at = shelf.groups[shelf.group];
        uint16_t *ids = shelf.files + at;
        unsigned selected = shelf.page == CHAPTERS ? 0 : arg;
        int exact = shelf.page == CHAPTERS && arg;
        if (event == RV_PANEL_ROW) {
            if (exact) chapter_row(p, arg - 1);
            else file_row(p, ids[selected]);
        } else return play(ids, shelf.groups[shelf.group + 1] - at, selected,
                           exact ? chapter_row(NULL, arg - 1) : UINT32_MAX);
    }
    return RV_PANEL_OK;
}

int panel_books(struct rv_panel *p, int event, int arg)
{
    return panel(p, event, arg, 0);
}

int panel_podcasts(struct rv_panel *p, int event, int arg)
{
    return panel(p, event, arg, 1);
}
