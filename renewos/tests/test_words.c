/* SPDX-License-Identifier: GPL-3.0-only */
/* Host file adapter + bounded byte fixtures for the production panel. */
#include "music_tools.h"
#include "player.h"
#include "tag_reader.h"
#include "ui_font.h"
#include "ui_locale.h"
#include "osos-2.0.5.h"
#include <assert.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

const struct renew_system_context *renew_shell = &(const struct renew_system_context){0};
static ui_shell_t shell;
static uint32_t elapsed;
static int allocations, handles;
static unsigned opens, reads, bytes;
static const char *source;
static struct rv_panel panel;
static struct fixture {
    const uint8_t *data;
    uint32_t size, at;
} audio, sidecar;

void *rv_alloc(renew_owner self, uint32_t n)
{
    assert(self == renew_shell->owner && n);
    allocations++;
    return malloc(n);
}
void rv_free(renew_owner self, void *p)
{
    assert(self == renew_shell->owner && p && allocations > 0);
    allocations--;
    free(p);
}
const char *ui_tr(const char *s) { return s; }
const ui_shell_t *music_shell(void) { return &shell; }
const char *music_path(unsigned id)
{
    assert(id == (unsigned)shell.playback.track_index);
    return source;
}
uint32_t player_elapsed_ms(void) { return elapsed; }

int File_OpenLegacyPath(void *path, uint32_t fork, int mode, void **out)
{
    assert(!*(uint16_t *)path && mode == 1 && fork == 0x64617461);
    const char *name = (const char *)path + 2;
    struct fixture *file = !strcmp(name, source) ? &audio : &sidecar;
    assert(file == &audio || !strcmp(name, "/music.v1/test.lrc"));
    opens++;
    if (!file->data) return -1;
    handles++;
    file->at = 0;
    *out = file;
    return 0;
}
int File_GetLegacyHandleSize(void *handle, uint32_t *size)
{
    *size = ((struct fixture *)handle)->size;
    return 0;
}
int File_SeekLegacyHandle64(void *handle, int64_t at, int whence)
{
    struct fixture *f = handle;
    assert(!whence && at >= 0 && at <= f->size);
    f->at = at;
    return 0;
}
int File_ReadLegacyHandle(void *handle, void *out, uint32_t n, uint32_t flags, uint32_t *got)
{
    struct fixture *f = handle;
    assert(!flags && n <= f->size - f->at);
    reads++;
    /* Short successful reads split multibyte strings and headers. */
    *got = n > 23 ? 23 : n;
    memcpy(out, f->data + f->at, *got);
    f->at += *got;
    bytes += *got;
    return 0;
}
int File_CloseLegacyHandle(void *handle)
{
    assert((handle == &audio || handle == &sidecar) && handles == 1);
    handles--;
    return 0;
}

static void show(const char *path, const void *data, unsigned n)
{
    source = path;
    audio = (struct fixture){data, n, 0};
    shell.playback.track_index = 7;
    opens = reads = bytes = 0;
    assert(panel_words(&panel, RV_PANEL_OPEN, 7) == RV_PANEL_OK);
    assert(!handles);
}
static const char *row(int i)
{
    unsigned before = reads;
    struct rv_panel draw = panel;
    assert(i >= 0 && i < panel.count);
    assert(panel_words(&draw, RV_PANEL_ROW, i) == RV_PANEL_OK);
    assert(before == reads);
    return draw.label;
}
static void back(void)
{
    assert(panel_words(&panel, RV_PANEL_BACK, 0) == RV_PANEL_CLOSE);
    assert(!allocations && !handles);
}
static void unavailable(void)
{
    assert(!strcmp(row(0), "No Lyrics"));
    back();
}

static void lrc(void)
{
    static const uint8_t timed[] = "\xef\xbb\xbf[ar:artist]\r\n[00:02.5][00:07.125]two\r\n"
        "[00:01.00]one\n[00:04.50]three\r[offset:+125]\n";
    sidecar = (struct fixture){timed, sizeof timed - 1, 0};
    elapsed = 2374;
    show("/music.v1/test.m4a", NULL, 0);
    assert(opens == 1 && panel.count == 4 && panel.selected == 0);
    assert(!strcmp(row(0), "one") && !strcmp(row(1), "two") && !strcmp(row(3), "two"));
    elapsed++;
    assert(words_tick(&panel) && panel.selected == 1);
    assert(!words_tick(&panel));
    panel_words(&panel, RV_PANEL_WHEEL, -8);
    elapsed = 7000;
    assert(!words_tick(&panel) && panel.selected == 0);
    panel_words(&panel, RV_PANEL_SELECT, 0);
    assert(panel.selected == 3);
    elapsed = 4375;
    assert(words_tick(&panel) && !strcmp(row(panel.selected), "three"));
    assert(opens == 1);
    static const uint8_t other[] = "[00:00]new song";
    sidecar = (struct fixture){other, sizeof other - 1, 0};
    shell.playback.track_index++;
    assert(words_tick(&panel) && !strcmp(row(0), "new song"));
    assert(panel_words(&panel, RV_PANEL_DISPOSE, 0) == RV_PANEL_OK);
    assert(!handles && !allocations);
    static const uint8_t wide[] = {
        0xff,0xfe,'[',0,'0',0,':',0,'0',0,']',0,'a',0,'\n',0,
        '[',0,'0',0,':',0,'1',0,']',0,'b',0
    };
    sidecar = (struct fixture){wide, sizeof wide, 0};
    elapsed = 1200;
    show("/music.v1/test.flac", NULL, 0);
    assert(panel.selected == 1 && !strcmp(row(1), "b"));
    back();
    static const uint8_t oversized[TAG_FIELD_MAX + 1] = "[0:0]x";
    sidecar = (struct fixture){oversized, sizeof oversized, 0};
    show("/music.v1/test.flac", NULL, 0);
    assert(!bytes);
    unavailable();
    sidecar = (struct fixture){0};
}

static void id3(void)
{
    /* ID3v2.3 counts the logical bytes before byte stuffing. A description
     * with a UTF-16LE BOM, followed by text without a second BOM. */
    static const uint8_t mp3[] = {
        'I','D','3',3,0,128,0,0,0,31,
        'U','S','L','T',0,0,0,20,0,0,
        1,'e','n','g',255,0,254,'x',0,0,0,'a',0,10,0,0x3d,0xd8,0x00,0xde,'b',0
    };
    static const uint8_t broken[] = "[00:00]\xed\xa0\x80";
    sidecar = (struct fixture){broken, sizeof broken - 1, 0};
    show("/music.v1/test.mp3", mp3, sizeof mp3);
    assert(panel.count == 2 && !strcmp(row(0), "a") && !strcmp(row(1), "\xf0\x9f\x98\x80" "b"));
    back();
    sidecar = (struct fixture){0};
    show("/music.v1/test.mp3", mp3, sizeof mp3 - 1);
    unavailable();

    /* A skipped cover must not be copied or scanned. v2.4 frame size is
     * synchsafe and includes the four-byte data length indicator. */
    static uint8_t tagged[10 + 10 + 16384 + 10 + 139];
    memcpy(tagged, "ID3\4\0\0\0\1\1\37APIC\0\1\0\0\0\0", 20);
    uint8_t *frame = tagged + 20 + 16384;
    memcpy(frame, "USLT\0\0\1\13\0\1\0\0\1\7\0eng\0", 19);
    memset(frame + 19, 'x', 130);
    frame[19] = 0xe9;
    show("/music.v1/test.mp3", tagged, sizeof tagged);
    assert(bytes < 256 && panel.count > 1);
    assert(!strncmp(row(0), "\xc3\xa9", 2));
    int initial = panel.count;
    panel_words(&panel, RV_PANEL_HOLD, 0);
    assert((panel.flags & UI_PANEL_LARGE) && panel.count > initial);
    unsigned length = 0;
    for (int i = 0; i < panel.count; i++) {
        const char *text = row(i);
        assert(ui_font_measure(UI_FONT_20, text) <= UI_TEXT_ROW_VAL_RX - UI_TEXT_ROW_TEXT_X);
        length += strlen(text);
    }
    assert(length == 131);
    panel_words(&panel, RV_PANEL_WHEEL, panel.count);
    panel_words(&panel, RV_PANEL_SELECT, 0);
    assert((panel.flags & UI_PANEL_SMALL) && panel.selected > 0);
    back();
}

static void flac(void)
{
    uint8_t data[] = "fLaC\0\0\0\42" /* STREAMINFO */
        "\0\0\0\0\0\0\0\0\0\0\0\0\0\0\0\0\0\0\0\0\0\0\0\0\0\0\0\0\0\0\0\0\0\0"
        "\204\0\0\45" /* VORBIS_COMMENT */
        "\1\0\0\0v\1\0\0\0\30\0\0\0UnSyncedLyrics=red\nblues";
    show("/music.v1/test.flac", data, sizeof data - 1);
    assert(!strcmp(row(0), "red") && !strcmp(row(1), "blues"));
    back();
    data[55] = 255; /* field extends beyond its block */
    show("/music.v1/test.flac", data, sizeof data - 1);
    unavailable();
}

static void mp4(void)
{
    uint8_t data[] = "\0\0\0\10ftyp\0\0\0\1moov\0\0\0\0\0\0\0\116"
        "\0\0\0\76udta\0\0\0\66meta\0\0\0\0\0\0\0\52ilst"
        "\0\0\0\42\xa9lyr\0\0\0\32data\0\0\0\2\0\0\0\0\0h\0e\0l\0l\0o";
    show("/music.v1/test.m4a", data, sizeof data - 1);
    assert(!strcmp(row(0), "hello"));
    back();
    data[sizeof data - 3] = 0xd8; /* trailing unpaired high surrogate */
    show("/music.v1/test.m4a", data, sizeof data - 1);
    unavailable();
    data[sizeof data - 3] = 0;
    data[23]--; /* children would cross the declared end of moov */
    show("/music.v1/test.m4a", data, sizeof data - 1);
    unavailable();
}

int main(void)
{
    lrc();
    id3();
    flac();
    mp4();
    puts("Lyrics tests passed");
    return 0;
}
