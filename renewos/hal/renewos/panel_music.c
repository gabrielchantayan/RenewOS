/* SPDX-License-Identifier: GPL-3.0-only */
#include "music_tools.h"
#include "browse.h"
#include "catalog.h"
#include "catalog_status.h"
#include "rv_libc.h"
#include "rv_ui.h"
#include "ui_locale.h"

/* One panel is visible at a time. Subpages borrow their data from the
 * mounted catalog, never from the player or an evictable cover slot. */
static char value[80];
static int song, favorite, bookmarked;
static rv_panel_fn child;
static struct rv_panel parent;

static const char *number(uint32_t n, const char *unit)
{
    rv_format(value, sizeof value, "%lu%s", (unsigned long)n, unit);
    return value;
}

static int details(struct rv_panel *p, int event, int arg)
{
    static const char *const labels[] = {
        "Title", "Artist", "Album", "Album Artist", "Genre", "Year", "File Type",
        "Length", "Sample Rate", "Bit Rate", "Disc Number", "Track Number", "File Path"
    };
    static const char *const codecs[] = {
        NULL, "MP3", "AAC", "ALAC", "FLAC", "WAV", "AIFF", "Vorbis", "Opus"
    };
    if (event == RV_PANEL_OPEN) {
        *p = (struct rv_panel){.count = RV_COUNT(labels), .meter = -1};
    } else if (event == RV_PANEL_BACK) {
        if (!(p->flags & RV_PANEL_TEXT)) return RV_PANEL_CLOSE;
        *p = (struct rv_panel){.count = RV_COUNT(labels), .selected = RV_COUNT(labels) - 1, .meter = -1};
    } else if (event == RV_PANEL_SELECT && arg == (int)RV_COUNT(labels) - 1) {
        *p = (struct rv_panel){.count = 1, .flags = RV_PANEL_TEXT, .meter = -1};
    } else if (event == RV_PANEL_ROW) {
        if (p->flags & RV_PANEL_TEXT) {
            p->label = music_path(song);
            return RV_PANEL_OK;
        }
        const struct rdb *db = (unsigned)song < music_count() ? music_db() : spoken_db();
        const struct rdb_track *t = music_track(song);
        p->label = ui_tr(labels[arg]);
        p->value = NULL;
        switch (arg) {
        case 0: p->value = rdb_str(db, t->title_off); break;
        case 1: p->value = rdb_str(db, t->artist_off); break;
        case 2: p->value = rdb_str(db, t->album_off); break;
        case 3: p->value = rdb_str(db, t->album_artist_off); break;
        case 4: p->value = rdb_str(db, t->genre_off); break;
        case 5: if (t->year) p->value = number(t->year, ""); break;
        case 6: if (t->codec < RV_COUNT(codecs)) p->value = codecs[t->codec]; break;
        case 7:
            rv_format_duration(value, sizeof value, t->duration_ms / 1000);
            p->value = value;
            break;
        case 8: if (t->sample_rate) p->value = number(t->sample_rate, " Hz"); break;
        case 9:
            if ((unsigned)song < music_count() && t->bitrate_kbps)
                p->value = number(t->bitrate_kbps, " kbps");
            break;
        case 10: if (t->disc_number) p->value = number(t->disc_number, ""); break;
        case 11: if (t->track_number) p->value = number(t->track_number, ""); break;
        case 12: p->value = music_path(song); break;
        }
        if (!p->value || !*p->value) p->value = "—";
    }
    return RV_PANEL_OK;
}

int song_tick(struct rv_panel *p)
{
    return child == panel_words && words_tick(p);
}

int panel_song(struct rv_panel *p, int event, int arg)
{
    enum { ALBUM, ARTIST, INFO, STAR, SETS, LYRICS, CHAPTERS, SLEEP, BOOKMARK, SPEED };
    static const uint8_t spoken[] = {SPEED, CHAPTERS, BOOKMARK, SLEEP, INFO, SETS};
    static const char *const labels[] = {
        "Go to Album", "Go to Artist", "Song Info", "Toggle Favorite", "Saved Playlists",
        "Lyrics", "Chapters", "Sleep Timer", "Save Bookmark", "Playback Speed"
    };
    static const rv_panel_fn pages[] = {
        [INFO] = details, [SETS] = panel_sets, [LYRICS] = panel_words,
        [CHAPTERS] = panel_chapters, [SLEEP] = panel_sleep, [SPEED] = panel_speed
    };
    if (event == RV_PANEL_OPEN) {
        if (!music_track(arg)) return RV_PANEL_UNAVAILABLE;
        song = arg;
        int music = (unsigned)song < music_count();
        favorite = music ? listening_is_favorite(song) : -1;
        bookmarked = 0;
        child = NULL;
        *p = (struct rv_panel){.count = music ? SPEED : RV_COUNT(spoken), .meter = -1};
        return RV_PANEL_OK;
    }
    if (child) {
        int result = child(p, event, arg);
        if (event == RV_PANEL_DISPOSE || result == RV_PANEL_CLOSE) {
            child = NULL;
            *p = parent;
            if (event == RV_PANEL_BACK) return RV_PANEL_OK;
        }
        return result;
    }
    if (event == RV_PANEL_BACK) return RV_PANEL_CLOSE;
    if (event != RV_PANEL_ROW && event != RV_PANEL_SELECT) return RV_PANEL_OK;
    if ((unsigned)song >= music_count()) arg = spoken[arg];
    if (event == RV_PANEL_ROW) {
        p->label = ui_tr(labels[arg]);
        const ui_track_t *track = music_shell()->lib->tracks + song;
        if (arg == SPEED) p->value = ui_rate_label(music_shell()->settings.spoken_quarters);
        if (arg == ALBUM) p->value = music_shell()->lib->albums[track->album_index].title;
        if (arg == ARTIST) p->value = track->artist;
        if (arg == STAR && favorite >= 0) p->value = ui_tr(favorite ? "On" : "Off");
        if (arg == BOOKMARK && bookmarked) p->value = ui_tr("Saved");
    } else if (event == RV_PANEL_SELECT) {
        const struct rdb_track *track = music_track(song);
        const ui_playback_t *now = &music_shell()->playback;
        switch (arg) {
        case ALBUM: music_show_album(track->album_id); break;
        case ARTIST: music_show_artist(track->artist_id); break;
        case STAR:
            if (!listening_favorite(song)) return RV_PANEL_UNAVAILABLE;
            favorite = listening_is_favorite(song);
            return RV_PANEL_OK;
        case BOOKMARK:
            if (now->track_index != song || !listening_bookmark(song, now->elapsed_sec))
                return RV_PANEL_UNAVAILABLE;
            bookmarked = 1;
            return RV_PANEL_OK;
        default: {
            parent = *p;
            *p = (struct rv_panel){.meter = -1};
            int result = pages[arg](p, RV_PANEL_OPEN, song);
            if (result == RV_PANEL_OK) child = pages[arg];
            else *p = parent;
            return result;
        }
        }
        return RV_PANEL_CLOSE;
    }
    return RV_PANEL_OK;
}

/* Fold using the catalog's UTF-8 collation. Store only the first occurrence
 * of each initial. Do not assume playlists, year sorts or guest appearances
 * are alphabetical. Temporary storage is released before navigating. */
struct initial {
    uint32_t key;
    uint16_t row;
};
static struct initial *letters;
static uint16_t *order;
static int selected_row;

static unsigned slot(struct initial *table, unsigned capacity, uint32_t key)
{
    unsigned i = (key * 2654435761u) & (capacity - 1);
    while (table[i].key && table[i].key != key) i = (i + 1) & (capacity - 1);
    return i;
}

static int letter_before(unsigned a, unsigned b, const void *context)
{
    const struct initial *items = context;
    return items[a].key < items[b].key;
}

static void release_letters(void)
{
    if (letters) rv_free(renew_shell->owner, letters);
    if (order) rv_free(renew_shell->owner, order);
    letters = NULL;
    order = NULL;
}

static int collect_letters(struct rv_panel *p)
{
    const ui_shell_t *sh = music_shell();
    unsigned capacity = 0, count = 0;
    int start = ui_shell_screen(sh) != UI_SCREEN_COVER_FLOW;
    for (int row = start; ; ++row) {
        const char *name = ui_browse_label(sh, row);
        if (!name) break;
        uint32_t key = browse_initial(name);
        if (capacity && letters[slot(letters, capacity, key)].key) continue;
        if (count * 2 >= capacity) {
            unsigned next = capacity ? 2 * capacity : 64;
            struct initial *items = rv_alloc(renew_shell->owner, next * sizeof *items);
            if (!items) return 0;
            memset(items, 0, next * sizeof *items);
            for (unsigned i = 0; i < capacity; ++i)
                if (letters[i].key) items[slot(items, next, letters[i].key)] = letters[i];
            if (letters) rv_free(renew_shell->owner, letters);
            letters = items;
            capacity = next;
        }
        letters[slot(letters, capacity, key)] = (struct initial){key, (uint16_t)row};
        ++count;
    }
    if (!count) return 0;
    order = rv_alloc(renew_shell->owner, count * sizeof *order);
    if (!order) return 0;
    unsigned n = 0;
    for (unsigned i = 0; i < capacity; ++i) {
        if (!letters[i].key) continue;
        letters[n] = letters[i];
        order[n] = n;
        ++n;
    }
    browse_sort_ids(order, count, letter_before, letters);
    *p = (struct rv_panel){.count = (int)count, .meter = -1, .flags = UI_PANEL_LARGE};
    return 1;
}

int letter_selection(void)
{
    return selected_row;
}

int panel_letters(struct rv_panel *p, int event, int arg)
{
    if (event == RV_PANEL_OPEN) {
        selected_row = -1;
        if (!collect_letters(p)) {
            release_letters();
            return RV_PANEL_UNAVAILABLE;
        }
    } else if (event == RV_PANEL_ROW) {
        uint32_t ch = letters[order[arg]].key;
        if (ch >= 'a' && ch <= 'z') ch -= 'a' - 'A';
        unsigned n = ch < 128 ? 1 : ch < 2048 ? 2 : ch < 65536 ? 3 : 4;
        value[n] = 0;
        for (unsigned i = n - 1; i; --i, ch >>= 6) value[i] = 0x80 | (ch & 63);
        value[0] = (n == 1 ? 0 : n == 2 ? 0xc0 : n == 3 ? 0xe0 : 0xf0) | ch;
        p->label = value;
    } else if (event == RV_PANEL_SELECT || event == RV_PANEL_BACK || event == RV_PANEL_DISPOSE) {
        if (event == RV_PANEL_SELECT) selected_row = letters[order[arg]].row;
        release_letters();
        return RV_PANEL_CLOSE;
    }
    return RV_PANEL_OK;
}

static struct rv_shared_stats import;
static int imported;

static const char *issue(unsigned mask)
{
    if (mask & RV_SHARED_PARTIAL_TREE) return "Scan incomplete";
    if (mask & RV_SHARED_PARTIAL_READ) return "Read error";
    if (mask & RV_SHARED_PARTIAL_MEMORY) return "Out of memory";
    if (mask & RV_SHARED_PARTIAL_LIMIT) return "Library too large";
    if (mask & RV_SHARED_PARTIAL_NATIVE) return "Record unavailable";
    if (mask & RV_SHARED_PARTIAL_CACHE) return "Cache unavailable";
    return "OK";
}

int panel_health(struct rv_panel *p, int event, int arg)
{
    static const char *const labels[] = {
        "Library Health", "Songs", "Free Memory", "Fingerprint", "Index Build",
        "Artwork Hits", "Artwork Saved", "Scan", "Apple Songs", "Shared Songs",
        "Cache Hits", "Skipped", "Duplicates", "Import Time", "Cache Read", "Walk",
        "Lookup", "Metadata", "Native Records", "Strings", "Paths", "Allocate", "Lists", "Cache Write"
    };
    if (event == RV_PANEL_OPEN) {
        imported = rv_shared_catalog_stats(&import);
        *p = (struct rv_panel){.flags = RV_PANEL_READONLY, .count = imported ? RV_COUNT(labels) : 7,
                               .meter = -1};
    } else if (event == RV_PANEL_BACK) {
        return RV_PANEL_CLOSE;
    } else if (event == RV_PANEL_ROW) {
        const struct catalog_status *db = renew_catalog_status();
        p->label = ui_tr(labels[arg]);
        switch (arg) {
        case 0: p->value = ui_tr(music_state()); break;
        case 1: p->value = number(music_shell()->lib->track_count, ""); break;
        case 2: p->value = number(rv_heap_free_bytes() / 1024, " KiB"); break;
        case 3: p->value = number(db->fingerprint_us / 1000, " ms"); break;
        case 4: p->value = db->cache_hit ? ui_tr("Saved library") : number(db->build_us / 1000, " ms"); break;
        case 5: p->value = number(music_art()->stats.disk_hits, ""); break;
        case 6: p->value = number(music_art()->stats.writes, ""); break;
        case 7: p->value = ui_tr(issue(import.partial)); break;
        case 8: p->value = !db->failure && !import.partial ?
                           number(db->tracks - db->shared_songs, "") : "—"; break;
        case 9: p->value = db->failure ? "—" : number(db->shared_songs, ""); break;
        case 10: p->value = number(import.hits, ""); break;
        case 11: p->value = number(import.skipped, ""); break;
        case 12: p->value = number(import.duplicates, ""); break;
        default: {
            const uint32_t times[] = {import.total_us, import.load_us, import.walk_us, import.lookup_us,
                                      import.parse_us, import.native_us, import.strings_us, import.paths_us,
                                      import.alloc_us, import.list_us, import.save_us};
            p->value = number(times[arg - 13] / 1000, " ms");
        }
        }
    }
    return RV_PANEL_OK;
}
