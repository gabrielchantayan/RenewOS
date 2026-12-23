/* SPDX-License-Identifier: GPL-3.0-only */
#include "music_tools.h"
#include "player.h"
#include "spoken.h"
#include "tag_reader.h"
#include "ui_locale.h"
#include "rv_libc.h"
#include "osos-2.0.5.h"
#ifdef __arm__
#include "rv_media.h"
#include "../../../payload/usb_mode.h"
#endif

/* The UI task owns one chapter list. Keep times in milliseconds;
 * whole seconds at the right are only for display. */
struct chapter {
    uint32_t ms;
    union {
        char title[80];
        /* QuickTime sample tables are read once in order. Reuse this space
         * until each final text sample replaces its offsets with a title. */
        struct { uint32_t size, offset, chunk_count; } sample;
    };
};
static struct chapter_list {
    struct chapter *rows;
    unsigned count, capacity;
    uint32_t duration;
    int track, failed;
} chapters = {.track = -1};

void release_chapters(void)
{
    if (chapters.rows) rv_free(renew_shell->owner, chapters.rows);
    chapters = (struct chapter_list){.track = -1};
}

static int reserve(unsigned count)
{
    if (count <= chapters.capacity) return 1;
    /* Bound even a file consisting entirely of tiny CHAP frames. */
    struct chapter *rows = count <= 1024 ? rv_alloc(renew_shell->owner, count * sizeof *rows) : NULL;
    if (!rows) {
        chapters.failed = 1;
        return 0;
    }
    if (chapters.rows) {
        memcpy(rows, chapters.rows, chapters.count * sizeof *rows);
        rv_free(renew_shell->owner, chapters.rows);
    }
    chapters.rows = rows;
    chapters.capacity = count;
    return 1;
}

/* CHAP frames need not occur in playback order. Equal starts are one
 * seek target, even when several table-of-contents levels point there. */
static struct chapter *add(uint64_t ms)
{
    if (ms >= UINT32_MAX || (chapters.duration && ms >= chapters.duration)) return NULL;
    unsigned i = chapters.count;
    while (i && chapters.rows[i - 1].ms > ms) --i;
    if (i && chapters.rows[i - 1].ms == ms) return &chapters.rows[i - 1];
    if (chapters.count == chapters.capacity && !reserve(chapters.count ? chapters.count * 2 : 8))
        return NULL;
    struct chapter *row = chapters.rows + i;
    if (i < chapters.count) memmove(row + 1, row, (chapters.count - i) * sizeof *row);
    ++chapters.count;
    row->ms = (uint32_t)ms;
    row->title[0] = 0;
    return row;
}

static int id3_chapter(const uint8_t *p, unsigned n, unsigned version, void *context)
{
    (void)context;
    unsigned id = 0;
    while (id < n && p[id]) ++id;
    if (!id || n - id < 17) return 0;
    p += id + 1;
    struct chapter *row = add(tag_be(p, 4));
    if (!row || row->title[0]) return chapters.failed;
    /* The element ID and four big-endian words precede nested ID3 frames.
     * The CHAP time is never synchsafe, even when the frame lengths are. */
    p += 16;
    n -= id + 17;
    while (n >= 10 && *p) {
        unsigned bytes = version == 4 ? tag_sync(p + 4) : tag_be(p + 4, 4);
        if (!bytes || bytes > n - 10) break;
        if (!memcmp(p, "TIT2", 4) && !p[9]) {
            tag_text(row->title, sizeof row->title, p + 11, bytes - 1, p[10]);
            break;
        }
        p += bytes + 10;
        n -= bytes + 10;
    }
    return 0;
}

static uint64_t be64(const uint8_t *p)
{
    return (uint64_t)tag_be(p, 4) << 32 | tag_be(p + 4, 4);
}

static int nero_chapters(struct tag_reader *r, struct tag_span box)
{
    uint8_t header[9], title[255];
    if (!tag_box(r, box, "udta", &box) ||
        !tag_box(r, box, "chpl", &box) || box.end - box.at < 5 ||
        !tag_read(r, box.at, header, 5) || header[0] > 1) return 0;
    /* Nero version 1 inserts four reserved bytes after the full box flags. */
    if (header[0]) {
        if (box.end - box.at < 9 || !tag_read(r, box.at + 8, header + 4, 1)) return 0;
        box.at += 4;
    }
    box.at += 5;
    unsigned count = header[4];
    if (count > (box.end - box.at) / 9 || !reserve(count)) return 0;
    for (unsigned i = 0; i < count; ++i) {
        if (box.end - box.at < 9 || !tag_read(r, box.at, header, 9)) return 0;
        box.at += 9;
        unsigned bytes = header[8];
        if (bytes > box.end - box.at) return 0;
        struct chapter *row = add(be64(header) / 10000); /* 100 ns units */
        if (row && bytes && !row->title[0]) {
            if (!tag_read(r, box.at, title, bytes)) return 0;
            tag_text(row->title, sizeof row->title, title, bytes, TAG_UTF8);
        }
        box.at += bytes;
    }
    return 1;
}

/* Apple M4B files often omit Nero chpl. An audio track's tref/chap points
 * to the track ID of a timed text stream; do not treat unrelated captions
 * as chapters. tkhd.track_ID and mdhd.timescale share a versioned offset. */
static uint32_t track_field(struct tag_reader *r, struct tag_span box, const char name[4])
{
    uint8_t data[4];
    if (!tag_box(r, box, name, &box) || box.at == box.end ||
        !tag_read(r, box.at, data, 1) || data[0] > 1) return 0;
    unsigned offset = data[0] ? 20 : 12;
    if (box.end - box.at < offset + 4 || !tag_read(r, box.at + offset, data, 4)) return 0;
    return tag_be(data, 4);
}

/* Full boxes with a count followed by fixed-size entries. */
static unsigned table(struct tag_reader *r, struct tag_span stbl, const char name[4],
                      unsigned stride, struct tag_span *box)
{
    uint8_t data[4];
    if (!tag_box(r, stbl, name, box) || box->end - box->at < 8 ||
        !tag_read(r, box->at + 4, data, 4)) return 0;
    unsigned count = tag_be(data, 4);
    box->at += 8;
    return count <= (box->end - box->at) / stride ? count : 0;
}

static int qt_offsets(struct tag_reader *r, struct tag_span stbl, unsigned count)
{
    struct tag_span map, offsets;
    uint8_t data[8];
    unsigned stride = 4, chunks = table(r, stbl, "stco", 4, &offsets);
    if (!chunks) {
        stride = 8;
        chunks = table(r, stbl, "co64", 8, &offsets);
    }
    unsigned runs = table(r, stbl, "stsc", 12, &map);
    if (!runs || runs > chunks || chunks > count) return 0;
    /* stsc entries start at one-based chunk indices, not sample indices. */
    unsigned filled = 0, per = 0;
    for (unsigned i = 0; i < runs; ++i) {
        if (!tag_read(r, map.at + i * 12, data, 8)) return 0;
        unsigned first = tag_be(data, 4);
        if (first <= filled || first > chunks || (!i && first != 1)) return 0;
        if (i && first == filled + 1) return 0;
        while (filled < first - 1) chapters.rows[filled++].sample.chunk_count = per;
        per = tag_be(data + 4, 4);
        if (!per || per > count) return 0;
    }
    while (filled < chunks) chapters.rows[filled++].sample.chunk_count = per;
    unsigned sample = 0;
    for (unsigned i = 0; i < chunks; ++i) {
        if (!tag_read(r, offsets.at + i * stride, data, stride)) return 0;
        if (stride == 8 && tag_be(data, 4)) return 0;
        uint32_t at = tag_be(data + stride - 4, 4);
        per = chapters.rows[i].sample.chunk_count;
        if (per > count - sample) return 0;
        while (per--) {
            struct chapter *row = chapters.rows + sample++;
            if (at > r->size || row->sample.size > r->size - at) return 0;
            row->sample.offset = at;
            at += row->sample.size;
        }
    }
    return sample == count;
}

static int qt_samples(struct tag_reader *r, struct tag_span stbl, unsigned scale)
{
    struct tag_span sizes, times;
    uint8_t data[256];
    if (!tag_box(r, stbl, "stsz", &sizes) || sizes.end - sizes.at < 12 ||
        !tag_read(r, sizes.at + 4, data, 8)) return 0;
    unsigned size = tag_be(data, 4), count = tag_be(data + 4, 4);
    sizes.at += 12;
    if (!count || (!size && count > (sizes.end - sizes.at) / 4) || !reserve(count)) return 0;
    for (unsigned i = 0; i < count; ++i) {
        if (!size && !tag_read(r, sizes.at + i * 4, data, 4)) return 0;
        chapters.rows[i].sample.size = size ? size : tag_be(data, 4);
    }
    if (!qt_offsets(r, stbl, count)) return 0;
    unsigned runs = table(r, stbl, "stts", 8, &times), sample = 0;
    uint64_t ticks = 0;
    if (runs > count) return 0;
    for (unsigned i = 0; i < runs; ++i) {
        if (!tag_read(r, times.at + i * 8, data, 8)) return 0;
        unsigned n = tag_be(data, 4), delta = tag_be(data + 4, 4);
        if (!n || n > count - sample) return 0;
        while (n--) {
            uint64_t ms = ticks * 1000 / scale;
            if (ms >= UINT32_MAX) return 0;
            chapters.rows[sample++].ms = ms;
            ticks += delta;
        }
    }
    if (sample != count) return 0;
    for (unsigned i = 0; i < count; ++i) {
        struct chapter *row = chapters.rows + i;
        uint32_t at = row->sample.offset, bytes = row->sample.size;
        if (bytes < 2 || !tag_read(r, at, data, 2)) return 0;
        unsigned n = tag_be(data, 2);
        if (n > bytes - 2) return 0;
        if (n > sizeof data) n = sizeof data;
        if (!tag_read(r, at + 2, data, n)) return 0;
        unsigned bom = n >= 2 ? tag_be(data, 2) : 0;
        unsigned enc = bom == 0xfeff || bom == 0xfffe ? TAG_UTF16 : TAG_UTF8;
        /* Some chapter tracks end with an empty sample at media end. */
        if (chapters.duration && row->ms >= chapters.duration) continue;
        if (chapters.count && row->ms == chapters.rows[chapters.count - 1].ms) continue;
        struct chapter *dst = chapters.rows + chapters.count++;
        dst->ms = row->ms;
        tag_text(dst->title, sizeof dst->title, data, n, enc);
    }
    return chapters.count != 0;
}

static int mp4_chapters(struct tag_reader *r)
{
    struct tag_span movie = {0, r->size}, rest, track, ref;
    if (!tag_box(r, movie, "moov", &movie)) return 0;
    if (nero_chapters(r, movie) && chapters.count) return 1;
    chapters.count = 0;
    rest = movie;
    unsigned id = 0;
    while (tag_box(r, rest, "trak", &track)) {
        uint8_t data[4];
        rest.at = track.end;
        if (tag_box(r, track, "tref", &ref) && tag_box(r, ref, "chap", &ref) &&
            ref.end - ref.at >= 4 && tag_read(r, ref.at, data, 4)) {
            id = tag_be(data, 4);
            if (id) break;
        }
    }
    if (!id) return 0;
    rest = movie;
    while (tag_box(r, rest, "trak", &track)) {
        rest.at = track.end;
        if (track_field(r, track, "tkhd") != id) continue;
        if (!tag_box(r, track, "mdia", &track)) return 0;
        unsigned scale = track_field(r, track, "mdhd");
        return scale && tag_box(r, track, "minf", &track) &&
               tag_box(r, track, "stbl", &track) && qt_samples(r, track, scale);
    }
    return 0;
}

static int flac_chapters(struct tag_reader *r)
{
    struct tag_span info, cue;
    uint8_t data[36];
    if (!tag_flac(r, 0, &info) || info.end - info.at != 34 ||
        !tag_read(r, info.at + 10, data, 3)) return 0;
    uint32_t rate = tag_be(data, 3) >> 4;
    if (!rate || !tag_flac(r, 5, &cue) || cue.end - cue.at < 396 ||
        !tag_read(r, cue.at + 395, data, 1)) return 0;
    unsigned count = data[0];
    cue.at += 396;
    if (count < 2 || count > (cue.end - cue.at) / 36 || !reserve(count - 1)) return 0;
    for (unsigned i = 0; i < count; ++i) {
        if (cue.end - cue.at < 36 || !tag_read(r, cue.at, data, 36)) return 0;
        cue.at += 36;
        unsigned indices = data[35];
        if (indices > (cue.end - cue.at) / 12) return 0;
        if (i == count - 1) return !indices; /* lead-out, never a chapter */
        if (!(data[21] & 0x80)) {
            /* The track offset includes any pregap. INDEX 01 is relative
             * to it, not to the start of the FLAC stream. */
            uint64_t samples = be64(data);
            for (unsigned j = 0; j < indices; ++j) {
                if (!tag_read(r, cue.at + j * 12, data, 9)) return 0;
                if (data[8] != 1) continue;
                uint64_t offset = be64(data);
                if (samples >> 36 || offset >> 36) return 0;
                add((samples + offset) * 1000 / rate);
                break;
            }
        }
        cue.at += indices * 12;
    }
    return 0;
}

static int embedded(struct tag_reader *r)
{
    uint8_t magic[4];
    if (!tag_read(r, 0, magic, 4)) return 0;
    if (!memcmp(magic, "ID3", 3)) {
        if (tag_id3(r, "CHAP", id3_chapter, NULL) && chapters.count) return 1;
        chapters.count = 0;
        return flac_chapters(r); /* FLAC with an ID3 prefix */
    }
    if (!memcmp(magic, "fLaC", 4)) return flac_chapters(r);
    return mp4_chapters(r);
}

#ifdef __arm__
/* Apple-synced audiobooks can have an indexed chapter list but no chpl.
 * OSOS 2.0.5's Next Chapter (0816eccc) calls these MediaItem slots on the
 * locked track and passes the zero-based start result straight to Seek.
 * Do not call the title accessor: it consumes an unchecked lookup result. */
static RV_ARM void native_chapters(const char *path)
{
    if (!cfw_disk_idle()) return;
    void *player = rv_player_lock();
    uint8_t *track = RV_FIELD(player, MediaPlayer_current_track, uint8_t *);
    const void *item = track ? track + MediaTrack_item : NULL;
    if (rv_item_valid(item) && RV_FIELD(item, 0, uintptr_t) == 0x089ada34) {
        const void *record = RV_FIELD(item, MediaItem_record, const void *);
        char playing[258];
        if (RV_FIELD(record, MediaRecord_extension, void *) && player_path(record, playing) &&
            !strcmp(path, playing)) {
            unsigned n = rv_item_value(item, MediaItem_chapter_count_method);
            typedef uint32_t (*start_fn)(const void *, unsigned);
            start_fn start = RV_METHOD(item, MediaItem_chapter_start_method, start_fn);
            if (reserve(n))
                for (unsigned i = 0; i < n; ++i) add(start(item, i));
        }
    }
    rv_player_unlock(player);
}
#endif

int read_chapters(int id)
{
    release_chapters();
    const struct rdb_track *track = id >= 0 ? music_track(id) : NULL;
    chapters.track = track ? id : -1;
    if (track) {
        chapters.duration = track->duration_ms;
        const char *path = music_path(id);
        struct tag_reader *reader = tag_open(path);
        if (reader) {
            if (!embedded(reader)) chapters.count = 0;
            tag_close(reader);
        }
#ifdef __arm__
        if (path && !chapters.count && !chapters.failed &&
            id == music_shell()->playback.track_index && !player_track_shared(id))
            native_chapters(path);
#endif
        if (chapters.failed) {
            release_chapters();
            return -1;
        }
    }
    return chapters.count;
}

/* Upper bound: an exact start belongs to the new chapter. */
unsigned chapter_number(uint32_t elapsed_ms)
{
    unsigned lo = 0, hi = chapters.count;
    while (lo < hi) {
        unsigned mid = (lo + hi) / 2;
        if (chapters.rows[mid].ms <= elapsed_ms) lo = mid + 1;
        else hi = mid;
    }
    return lo;
}

/* Use the same three-second restart rule as the native track buttons.
 * Before the first marker and beyond the last, leave file steps to OSOS. */
static int step_marker(int dir, uint32_t ms)
{
    unsigned number = chapter_number(ms);
    if (dir > 0) {
        if (number == chapters.count) return 0;
    } else {
        if (!number) return 0;
        --number;
        if (ms - chapters.rows[number].ms < 3000) {
            if (!number) return 0;
            --number;
        }
    }
    return player_seek_to(chapters.track, chapters.rows[number].ms) ? 1 : -1;
}

int book_step(int dir)
{
    int id = music_shell()->playback.track_index;
    const struct rdb_track *track = id >= 0 ? music_track(id) : NULL;
    if (!track || !(track->flags & RDB_TRACK_FLAG_AUDIOBOOK)) return 0;
    uint32_t ms = player_elapsed_ms();
    if (chapters.track == id) return step_marker(dir, ms);

    /* Outside Now Playing a shelf or picker may own another book's rows.
     * Borrow the UI-task reader without freeing or replacing those rows. */
    struct chapter_list saved = chapters;
    chapters = (struct chapter_list){.track = -1};
    int result = read_chapters(id) < 0 ? -1 : step_marker(dir, ms);
    release_chapters();
    chapters = saved;
    return result;
}

const char *chapter_title(unsigned index)
{
    return chapters.rows[index].title[0] ? chapters.rows[index].title : NULL;
}

static int open_chapters(struct rv_panel *p, int id)
{
    if (read_chapters(id == music_shell()->playback.track_index ? id : -1) < 0)
        return RV_PANEL_UNAVAILABLE;
    p->flags = chapters.count ? 0 : RV_PANEL_READONLY;
    p->count = chapters.count ? chapters.count : 1;
    unsigned number = chapter_number(player_elapsed_ms());
    p->selected = number ? number - 1 : 0;
    return RV_PANEL_OK;
}

uint32_t chapter_row(struct rv_panel *p, unsigned index)
{
    static char label[48], time[16];
    const struct chapter *row = chapters.rows + index;
    if (p) {
        p->label = row->title;
        if (!*row->title) {
            rv_format(label, sizeof label, "%s %u", ui_tr("Chapter"), index + 1);
            p->label = label;
        }
        rv_format_duration(time, sizeof time, row->ms / 1000);
        p->value = time;
    }
    return row->ms;
}

int panel_chapters(struct rv_panel *p, int event, int arg)
{
    if (event == RV_PANEL_OPEN) return open_chapters(p, arg);
    if (event == RV_PANEL_BACK || event == RV_PANEL_DISPOSE) {
        release_chapters();
        return event == RV_PANEL_BACK ? RV_PANEL_CLOSE : RV_PANEL_OK;
    }
    if (!chapters.count) {
        if (event == RV_PANEL_ROW)
            p->label = ui_tr(chapters.track < 0 ? "Not Playing" : "No Chapters");
        return RV_PANEL_OK;
    }
    if ((unsigned)arg >= chapters.count) return RV_PANEL_UNAVAILABLE;
    if (event == RV_PANEL_ROW) {
        chapter_row(p, arg);
    } else if (event == RV_PANEL_SELECT || event == RV_PANEL_PLAY) {
        /* player_seek_to also checks the live item under the player mutex. */
        if (music_shell()->playback.track_index != chapters.track ||
            !player_seek_to(chapters.track, chapter_row(NULL, arg))) return RV_PANEL_UNAVAILABLE;
        release_chapters();
        return RV_PANEL_CLOSE;
    }
    return RV_PANEL_OK;
}

/* OSOS 2.0.5: the alarms constructor (080ffd1c) registers itself. Lookup
 * only; AlarmsService_Get (080ff998) would construct the service on demand.
 * The setter (080fdf5c) dereferences the timer service without a null check. */
static void *sleep_service(void)
{
    void *alarms = UI_FindServiceById(Service_Alarms);
    if (!alarms || RV_FIELD(alarms, AlarmsService_sleep_timer_choices, uint32_t) !=
                      (uint32_t)(uintptr_t)SleepTimerChoices ||
        RV_FIELD(alarms, AlarmsService_sleep_timer_choice_count, uint32_t) != SleepTimerChoice_Count ||
        RV_FIELD(alarms, AlarmsService_sleep_timer_choice, uint32_t) >= SleepTimerChoice_Count ||
        !UI_FindServiceById(0x3280)) return NULL;
    return alarms;
}

int panel_sleep(struct rv_panel *p, int event, int arg)
{
    static int current;
    static char label[32];
    if (event == RV_PANEL_BACK) return RV_PANEL_CLOSE;
    if (event == RV_PANEL_OPEN) {
        void *alarms = sleep_service();
        if (!alarms) return RV_PANEL_UNAVAILABLE;
        p->count = SleepTimerChoice_Count;
        p->selected = current = RV_FIELD(alarms, AlarmsService_sleep_timer_choice, uint32_t);
        p->flags = 0;
    } else if (event == RV_PANEL_ROW || event == RV_PANEL_SELECT) {
        if ((unsigned)arg >= SleepTimerChoice_Count) return RV_PANEL_UNAVAILABLE;
        if (event == RV_PANEL_SELECT) {
            void *alarms = sleep_service();
            if (!alarms) return RV_PANEL_UNAVAILABLE;
            AlarmsService_SelectSleepTimer(alarms, arg);
            return RV_PANEL_CLOSE;
        }
        int minutes = RV_FIELD(SleepTimerChoices, arg * SleepTimerChoice_bytes +
                                                 SleepTimerChoice_minutes, uint32_t);
        if (minutes) {
            rv_format(label, sizeof label, "%d %s", minutes, ui_tr("min"));
            p->label = label;
        } else p->label = ui_tr("Off");
        if (arg == current) p->value = "\xe2\x9c\x93";
    }
    return RV_PANEL_OK;
}
