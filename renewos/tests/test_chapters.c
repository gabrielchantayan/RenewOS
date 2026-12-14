/* SPDX-License-Identifier: GPL-3.0-only */
#include "music_tools.h"
#include "player.h"
#include "spoken.h"
#include "osos-2.0.5.h"
#include "ui_locale.h"
#include <assert.h>
#include <stdlib.h>
#include <string.h>

/* In-memory volume and player boundary for the production tag reader and
 * panels. The native track can change ahead of the UI's last snapshot. */
rv_extension_handle g_self;
static ui_shell_t shell;
static uint8_t source[1024];
static unsigned length, cursor, opened, allocations, live, seeks;
static uint32_t elapsed, sought;
static struct rv_panel panel;

void *rv_alloc(rv_extension_handle self, uint32_t bytes)
{
    (void)self;
    ++allocations;
    return calloc(1, bytes);
}
void rv_free(rv_extension_handle self, void *p)
{
    (void)self;
    assert(p && allocations);
    --allocations;
    free(p);
}
int File_OpenLegacyPath(void *path, uint32_t fork, int mode, void **file)
{
    assert(!opened && mode == 1 && fork == 0x64617461);
    assert(!*(uint16_t *)path && !strcmp((char *)path + 2, "/Music/book"));
    *file = source;
    cursor = 0;
    opened = 1;
    return 0;
}
int File_GetLegacyHandleSize(void *file, uint32_t *bytes)
{
    assert(opened && file == source);
    *bytes = length;
    return 0;
}
int File_ReadLegacyHandle(void *file, void *out, uint32_t n, uint32_t flags, uint32_t *got)
{
    assert(opened && file == source && !flags && n <= length - cursor);
    memcpy(out, source + cursor, n);
    cursor += n;
    *got = n;
    return 0;
}
int File_SeekLegacyHandle64(void *file, int64_t pos, int origin)
{
    assert(opened && file == source && !origin && pos >= 0 && pos <= length);
    cursor = pos;
    return 0;
}
int File_CloseLegacyHandle(void *file)
{
    assert(opened && file == source);
    opened = 0;
    return 0;
}
const char *ui_tr(const char *key) { return key; }
const ui_shell_t *music_shell(void) { return &shell; }
const char *music_path(unsigned id) { assert(id == 7); return "/Music/book"; }
const struct rdb_track *music_track(unsigned id)
{
    static const struct rdb_track track = {.duration_ms = 7200000};
    assert(id == 7);
    return &track;
}
uint32_t player_elapsed_ms(void) { return elapsed; }
int player_seek_to(unsigned id, uint32_t ms)
{
    if (id != live) return 0;
    sought = ms;
    ++seeks;
    return 1;
}

static void be(unsigned at, uint64_t value, unsigned bytes)
{
    while (bytes) {
        source[at + --bytes] = value;
        value >>= 8;
    }
}

static void open_book(uint32_t ms, int count, int selected)
{
    shell.playback.track_index = live = 7;
    elapsed = ms;
    seeks = 0;
    assert(panel_chapters(&panel, RV_PANEL_OPEN, 7) == RV_PANEL_OK && !opened);
    assert(panel.count == count && panel.selected == selected);
}

static void expect(int index, const char *label, const char *time)
{
    struct rv_panel row = panel;
    assert(panel_chapters(&row, RV_PANEL_ROW, index) == RV_PANEL_OK);
    assert(!strcmp(row.label, label));
    if (time) assert(!strcmp(row.value, time));
}

static void mp4(void)
{
    /* moov/udta/chpl v1. Second timestamp exceeds 32 bits in 100ns units. */
    memset(source, 0, sizeof source);
    length = 58;
    static const char boxes[][5] = {"moov", "udta", "chpl"};
    for (unsigned i = 0; i < 3; ++i) {
        be(i * 8, length - i * 8, 4);
        memcpy(source + i * 8 + 4, boxes[i], 4);
    }
    source[24] = 1;
    source[32] = 2;
    source[41] = 4;
    memcpy(source + 42, "Open", 4);
    be(46, 36012340000ull, 8);
    source[54] = 3;
    memcpy(source + 55, "End", 3);
    open_book(3601234, 2, 1);
    expect(1, "End", "1:00:01");
    live = 8;
    assert(panel_chapters(&panel, RV_PANEL_SELECT, 1) == RV_PANEL_UNAVAILABLE && !seeks);
    live = 7;
    assert(panel_chapters(&panel, RV_PANEL_PLAY, 1) == RV_PANEL_CLOSE);
    assert(seeks == 1 && sought == 3601234 && !allocations);
    /* A bad second title must not expose a partial table. */
    source[54] = 4;
    open_book(0, 1, 0);
    assert(panel.flags == RV_PANEL_READONLY);
    expect(0, "No Chapters", NULL);
    assert(panel_chapters(&panel, RV_PANEL_BACK, 0) == RV_PANEL_CLOSE && !allocations);
}

static unsigned box(const char name[4], unsigned body)
{
    unsigned at = length;
    assert(length + 8 + body <= sizeof source);
    length += 8 + body;
    memcpy(source + at + 4, name, 4);
    be(at, body + 8, 4);
    return at;
}

static void quicktime(void)
{
    /* No Nero chpl: the referenced text track has two chunks, three
     * variable-size samples and a 48 kHz clock. No playing item is needed
     * to expose the titles or the exact chapter seek times. */
    memset(source, 0, sizeof source);
    length = 0;
    unsigned moov = box("moov", 0);
    unsigned audio = box("trak", 0), ref = box("tref", 0), chap = box("chap", 4);
    be(chap + 8, 4, 4);
    be(ref, length - ref, 4);
    be(audio, length - audio, 4);
    unsigned text = box("trak", 0), tkhd = box("tkhd", 24);
    source[tkhd + 8] = 1;
    be(tkhd + 28, 4, 4);
    unsigned media = box("mdia", 0), mdhd = box("mdhd", 16);
    be(mdhd + 20, 48000, 4);
    unsigned minf = box("minf", 0), stbl = box("stbl", 0);
    unsigned times = box("stts", 24);
    be(times + 12, 2, 4);
    be(times + 16, 2, 4);
    be(times + 20, 72048, 4);
    be(times + 24, 1, 4);
    be(times + 28, 48000, 4);
    unsigned map = box("stsc", 32);
    be(map + 12, 2, 4);
    be(map + 16, 1, 4);
    be(map + 20, 2, 4);
    be(map + 24, 1, 4);
    be(map + 28, 2, 4);
    be(map + 32, 1, 4);
    be(map + 36, 1, 4);
    unsigned sizes = box("stsz", 24);
    be(sizes + 16, 3, 4);
    be(sizes + 20, 3, 4);
    be(sizes + 24, 6, 4);
    be(sizes + 28, 5, 4);
    unsigned offsets = box("co64", 24);
    be(offsets + 12, 2, 4);
    be(stbl, length - stbl, 4);
    be(minf, length - minf, 4);
    be(media, length - media, 4);
    be(text, length - text, 4);
    be(moov, length - moov, 4);
    unsigned at = box("mdat", 24) + 8;
    be(offsets + 16, at, 8);
    be(offsets + 24, at + 19, 8);
    memcpy(source + at, "\0\1A\0\4\xfe\xff\0B", 9);
    memcpy(source + at + 19, "\0\3End", 5);
    shell.playback.track_index = -1;
    assert(read_chapters(7) == 3 && !opened);
    assert(chapter_row(&panel, 1) == 1501 && !strcmp(panel.label, "B"));
    assert(chapter_row(&panel, 2) == 3002 && !strcmp(panel.label, "End"));
    release_chapters();
    open_book(3002, 3, 2);
    assert(panel_chapters(&panel, RV_PANEL_SELECT, 2) == RV_PANEL_CLOSE && sought == 3002);
    /* Invalid sample boundaries, chunk maps or a different reference must
     * not expose a partial list or reuse an earlier chapter. */
    source[at + 20] = 4;
    assert(read_chapters(7) == 0);
    source[at + 20] = 3;
    be(map + 28, 1, 4);
    assert(read_chapters(7) == 0);
    be(map + 28, 2, 4);
    be(chap + 8, 5, 4);
    assert(read_chapters(7) == 0);
    release_chapters();
    assert(!allocations && !opened);
}

static void id3(void)
{
    /* ID3v2.4, reversed physical order, nested UTF-16BE TIT2. */
    memset(source, 0, sizeof source);
    memcpy(source, "ID3\4", 4);
    length = 80;
    source[9] = length - 10;
    memcpy(source + 10, "CHAP", 4);
    source[17] = 32;
    source[20] = 'b';
    be(22, 61234, 4);
    memset(source + 26, 0xff, 12);
    memcpy(source + 38, "TIT2", 4);
    source[45] = 3;
    source[48] = 2;
    source[50] = 'B';
    memcpy(source + 52, "CHAP", 4);
    source[59] = 18;
    source[62] = 'a';
    be(68, 61234, 4);
    open_book(61233, 2, 0);
    expect(0, "Chapter 1", "0:00");
    expect(1, "B", "1:01");
    assert(panel_chapters(&panel, RV_PANEL_SELECT, 1) == RV_PANEL_CLOSE);
    assert(seeks == 1 && sought == 61234 && !allocations);
}

static void flac(void)
{
    memset(source, 0, sizeof source);
    memcpy(source, "fLaC", 4);
    source[7] = 34;
    be(18, 48000 << 4, 3);
    source[42] = 0x85;
    length = 586;
    be(43, length - 46, 3);
    source[441] = 3;
    source[450] = source[477] = source[486] = 1;
    be(490, 48000, 8);
    source[498] = source[525] = 2;
    be(538, 24000, 8); /* INDEX 01 follows a 0.5s pregap */
    source[546] = 1;
    be(550, 240000, 8);
    source[558] = 170; /* lead-out */
    open_book(1500, 2, 1);
    expect(1, "Chapter 2", "0:01");
    assert(panel_chapters(&panel, RV_PANEL_SELECT, 1) == RV_PANEL_CLOSE);
    assert(seeks == 1 && sought == 1500 && !allocations);
}

uint32_t SleepTimerChoices[] = {0, 0, 0, 15, 0, 30, 0, 60, 0, 90, 0, 120};
static uint32_t alarm[0xd0 / 4];
static int published, timer, chosen;
void *UI_FindServiceById(uint32_t id)
{
    if (id == Service_Alarms) return published ? alarm : NULL;
    assert(id == 0x3280);
    return timer ? &timer : NULL;
}
void AlarmsService_SelectSleepTimer(void *service, uint32_t choice)
{
    assert(published && timer && service == alarm);
    chosen = choice;
    alarm[AlarmsService_sleep_timer_choice / 4] = choice;
}

static void sleep_timer(void)
{
    alarm[AlarmsService_sleep_timer_choices / 4] = (uint32_t)(uintptr_t)SleepTimerChoices;
    alarm[AlarmsService_sleep_timer_choice_count / 4] = 6;
    alarm[AlarmsService_sleep_timer_choice / 4] = 3;
    assert(panel_sleep(&panel, RV_PANEL_OPEN, 0) == RV_PANEL_UNAVAILABLE);
    published = timer = 1;
    assert(panel_sleep(&panel, RV_PANEL_OPEN, 0) == RV_PANEL_OK && panel.selected == 3);
    assert(panel_sleep(&panel, RV_PANEL_ROW, 3) == RV_PANEL_OK);
    assert(!strcmp(panel.label, "60 min") && !strcmp(panel.value, "\xe2\x9c\x93"));
    timer = 0;
    assert(panel_sleep(&panel, RV_PANEL_SELECT, 4) == RV_PANEL_UNAVAILABLE);
    timer = 1;
    assert(panel_sleep(&panel, RV_PANEL_SELECT, 6) == RV_PANEL_UNAVAILABLE);
    assert(panel_sleep(&panel, RV_PANEL_SELECT, 4) == RV_PANEL_CLOSE && chosen == 4);
    assert(panel_sleep(&panel, RV_PANEL_OPEN, 0) == RV_PANEL_OK && panel.selected == 4);
    assert(panel_sleep(&panel, RV_PANEL_SELECT, 0) == RV_PANEL_CLOSE && chosen == 0);
}

int main(void)
{
    mp4();
    quicktime();
    id3();
    flac();
    sleep_timer();
    return 0;
}
