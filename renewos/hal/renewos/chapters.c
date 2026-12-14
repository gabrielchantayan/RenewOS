/* SPDX-License-Identifier: GPL-3.0-only */
#include "music_tools.h"
#include "player.h"
#include "tag_reader.h"
#include "ui_locale.h"
#include "rv_libc.h"
#include "osos-2.0.5.h"
#ifdef __arm__
#include "rv_media.h"
#include "../../../payload/usb_mode.h"
#endif

/* Only the open panel owns a chapter list. Keep times in milliseconds;
 * whole seconds at the right are only for display. */
struct chapter {
    uint32_t ms;
    char title[80];
};
static struct {
    struct chapter *rows;
    unsigned count, capacity;
    uint32_t duration;
    int track, failed;
} chapters;

static void release_chapters(void)
{
    if (chapters.rows) rv_free(g_self, chapters.rows);
    memset(&chapters, 0, sizeof chapters);
}

static int reserve(unsigned count)
{
    if (count <= chapters.capacity) return 1;
    /* Bound even a file consisting entirely of tiny CHAP frames. */
    struct chapter *rows = count <= 1024 ? rv_alloc(g_self, count * sizeof *rows) : NULL;
    if (!rows) {
        chapters.failed = 1;
        return 0;
    }
    if (chapters.rows) {
        memcpy(rows, chapters.rows, chapters.count * sizeof *rows);
        rv_free(g_self, chapters.rows);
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

static int mp4_chapters(struct tag_reader *r)
{
    struct tag_span box = {0, r->size};
    uint8_t header[9], title[255];
    if (!tag_box(r, box, "moov", &box) || !tag_box(r, box, "udta", &box) ||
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

static int open_chapters(struct rv_panel *p, int id)
{
    release_chapters();
    const ui_playback_t *now = &music_shell()->playback;
    const struct rdb_track *track = id >= 0 && id == now->track_index ? music_track(id) : NULL;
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
        if (path && !chapters.count && !chapters.failed && !player_track_shared(id))
            native_chapters(path);
#endif
        if (chapters.failed) {
            release_chapters();
            return RV_PANEL_UNAVAILABLE;
        }
    }
    p->flags = chapters.count ? 0 : RV_PANEL_READONLY;
    p->count = chapters.count ? chapters.count : 1;
    p->selected = 0;
    uint32_t elapsed = player_elapsed_ms();
    for (unsigned i = 1; i < chapters.count && chapters.rows[i].ms <= elapsed; ++i)
        p->selected = i;
    return RV_PANEL_OK;
}

int panel_chapters(struct rv_panel *p, int event, int arg)
{
    static char label[48], time[16];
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
    const struct chapter *row = chapters.rows + arg;
    if (event == RV_PANEL_ROW) {
        p->label = row->title;
        if (!*row->title) {
            rv_format(label, sizeof label, "%s %d", ui_tr("Chapter"), arg + 1);
            p->label = label;
        }
        rv_format_duration(time, sizeof time, row->ms / 1000);
        p->value = time;
    } else if (event == RV_PANEL_SELECT || event == RV_PANEL_PLAY) {
        /* player_seek_to also checks the live item under the player mutex. */
        if (music_shell()->playback.track_index != chapters.track ||
            !player_seek_to(chapters.track, row->ms)) return RV_PANEL_UNAVAILABLE;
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
