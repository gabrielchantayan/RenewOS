/* SPDX-License-Identifier: GPL-3.0-only */
#include <assert.h>
#include <stdlib.h>
#include "rv_api.h"
#include "rv_libc.h"
#include <string.h>
#include "../../payload/usb_mode.h"

#undef RV_ARM
#define RV_ARM
static int idle = 1;
#define cfw_disk_idle() idle
#include "../hal/renewos/sound.c"
#include "../hal/renewos/rate.c"

/* A single read-only media handle, and the native stream which owns it. */
const struct renew_system_context *renew_shell = &(const struct renew_system_context){0};
uint32_t Audio_CurrentStreamId;
uint8_t MeCCAPlayer_state[32];
static ui_shell_t shell;
static unsigned opened_files, position, irq, allocations, replace_during_read;
static uint8_t file[1024], saved;
static uint32_t bytes;
static _Alignas(4) uint8_t context[AudioEffectsContext_output_channels + 4];

/* The host player starts with Classic set to Faster. Its active track and
 * record may only be inspected under the player mutex. */
void *volatile MediaPlayer_Instance;
volatile uint8_t Audio_PumpCancelled;
static int player_locked, native_rate;
static const int classic_rate = 1250;
/* These two ARM pointer fields have offsets congruent to 4 mod 8. */
static _Alignas(void *) uint8_t player_bytes[MediaPlayer_mutex + 8];
static _Alignas(void *) uint8_t track_bytes[MediaTrack_record + sizeof(void *) + 4];
static uint8_t *const player = player_bytes + 4, *const track = track_bytes + 4;
static _Alignas(void *) uint8_t spoken_record[MediaRecord_media_kind + 4];

void *MediaPlayer_GetInstance(void) { assert(MediaPlayer_Instance == player); return player; }
int Mutex_Lock(void *m)
{
    assert(m == player + MediaPlayer_mutex && !player_locked && !irq);
    player_locked = 1;
    return 0;
}
int Mutex_Unlock(void *m)
{
    assert(m == player + MediaPlayer_mutex && player_locked);
    player_locked = 0;
    return 0;
}
int MediaTrack_IsReady(struct MediaTrack *t)
{
    assert(player_locked && (void *)t == track);
    return track[0] == 3 || track[0] == 4;
}
int MediaItem_IsValid(struct MediaItem *i)
{
    assert(player_locked && (void *)i == track + MediaTrack_item);
    return 1;
}
void MediaTrack_ApplyAudiobookSpeed(struct MediaTrack *t)
{
    rate_track(t, &classic_rate);
}
void Audio_RequestSpeed(uint8_t effect, int16_t value)
{
    assert(player_locked && !effect && !value);
    native_rate = 1000;
}

enum { INPUT = 4096 + 3, VOICE = 24000 };
static int16_t original[2 * INPUT], emitted[2 * VOICE];
static unsigned produced, writable, waited, cancel, first, last;
int AudioOutputQueue_GetFreeBytes(void *queue, uint32_t *bytes)
{
    assert(queue == emitted);
    *bytes = writable;
    return 0;
}
void Scheduler_YieldOrDelay(uint32_t delay)
{
    assert(!irq && !player_locked && delay && waited++ < 16);
    if (cancel) Audio_PumpCancelled = 1;
    else writable = 131072;
}
int AudioOutputQueue_Write(void *queue, uint32_t unused, const int16_t *pcm,
                           uint32_t n, uint32_t reserved, uint32_t stamp, uint32_t flags)
{
    assert(queue == emitted && !unused && reserved == 321 && stamp == 123456);
    assert(!player_locked && !irq && !last && writable > n * 4 && produced + n <= VOICE);
    if (flags & AudioPCMFlags_First) { assert(!produced); ++first; }
    if (flags & AudioPCMFlags_End) ++last;
    memcpy(emitted + 2 * produced, pcm, n * 4);
    produced += n;
    writable -= n * 4;
    return 0;
}

const ui_shell_t *music_shell(void) { return &shell; }
const char *music_path(unsigned id) { return id == 0 ? "/track" : NULL; }
int player_track_shared(unsigned id) { return id == 0; }
const char *ui_tr(const char *s) { return s; }
uint32_t rv_irq_save(void) { assert(!irq); return irq++; }
void rv_irq_restore(uint32_t state) { assert(!state && irq); irq = 0; }
void *rv_alloc(renew_owner h, uint32_t n)
{
    (void)h;
    assert(!irq);
    ++allocations;
    return calloc(1, n);
}
void rv_free(renew_owner h, void *p) { (void)h; --allocations; free(p); }
int LegacyMediaPath_Expand(const void *key, void *out)
{
    struct legacy_path *p = out;
    assert(!irq && *(const uint8_t *)key == 1);
    p->volume = 0;
    strcpy(p->text, "/track");
    return 0;
}
int File_OpenLegacyPath(void *path, uint32_t fork, int access, void **out)
{
    assert(!irq && idle && fork == 0x64617461 && access == 1);
    assert(!strcmp(((struct legacy_path *)path)->text, "/track"));
    ++opened_files;
    position = 0;
    *out = file;
    return 0;
}
int File_GetLegacyHandleSize(void *f, uint32_t *n) { assert(f == file); *n = bytes; return 0; }
int File_SeekLegacyHandle64(void *f, int64_t off, int origin)
{
    assert(f == file && !origin && off >= 0 && off <= bytes);
    position = (unsigned)off;
    return 0;
}
int File_CloseLegacyHandle(void *f) { assert(f == file); return 0; }
int File_ReadLegacyHandle(void *f, void *dst, uint32_t n, uint32_t flags, uint32_t *got)
{
    assert(!irq && f == file && !flags && n <= bytes - position);
    if (replace_during_read) {
        replace_during_read = 0;
        stream_opened(Audio_CurrentStreamId, NULL, MediaKind_Music);
    }
    /* Model legal short reads, including reads across atom and page headers. */
    if (n > 31) n = 31;
    memcpy(dst, file + position, n);
    position += n;
    *got = n;
    return 0;
}
uint32_t rv_setting_read(renew_owner h, uint16_t key, void *out, uint32_t n)
{
    (void)h;
    assert(key == KEY_AUDIO && n);
    *(uint8_t *)out = saved;
    return 1;
}
int rv_setting_write(renew_owner h, uint16_t key, uint8_t type, const void *data, uint32_t n)
{
    (void)h;
    assert(key == KEY_AUDIO && type == RV_SETTING_TYPE_BLOB && n == 1);
    saved = *(const uint8_t *)data;
    return RV_OK;
}
void rv_setting_flush(void) { assert(idle); }
uint32_t rv_hook_next(const void *next, uint32_t a, uint32_t b, uint32_t c, uint32_t d,
                      uint32_t e, uint32_t f)
{
    if (next == &classic_rate) {
        assert(player_locked && !b && !c && !d && !e && !f);
        native_rate = classic_rate;
        return 0;
    }
    assert(next == context && a == 0x100000u && b == 512 && c == 0x200000u);
    assert(!irq && !d && !e && !f);
    return 0x55aa;
}

static void put(const void *p, unsigned n)
{
    assert(n <= sizeof file - bytes);
    memcpy(file + bytes, p, n);
    bytes += n;
}
static void le(unsigned x) { put(&x, 4); }
static void size_at(unsigned start) { file[start + 3] = (uint8_t)(bytes - start); }
static unsigned box(const char *id)
{
    unsigned at = bytes;
    le(0);
    put(id, 4);
    return at;
}
static void mp4_field(const char *name, const char *value)
{
    unsigned item = box("----"), at = box("mean");
    le(0);
    put("com.apple.iTunes", 16);
    size_at(at);
    at = box("name");
    le(0);
    put(name, strlen(name));
    size_at(at);
    at = box("data");
    le(0);
    le(0);
    put(value, strlen(value));
    size_at(at);
    size_at(item);
}
static void comment(const char *s)
{
    le(strlen(s));
    put(s, strlen(s));
}
static void ogr(unsigned seq, unsigned flags, unsigned n)
{
    put("OggS", 4);
    file[bytes++] = 0;
    file[bytes++] = flags;
    le(0); le(0); le(42); le(seq); le(0);
    file[bytes++] = 1;
    file[bytes++] = n;
}

static void containers(void)
{
    /* A valid iTunes freeform gain and a peak over 1.0 also constrain album fallback. */
    size_at(box("ftyp"));
    unsigned moov = box("moov"), udta = box("udta"), meta = box("meta");
    le(0);
    unsigned list = box("ilst");
    mp4_field("replaygain_track_gain", "+5.50 dB");
    mp4_field("REPLAYGAIN_TRACK_PEAK", "1.250000");
    size_at(list); size_at(meta); size_at(udta); size_at(moov);
    assert(read_gains("/track") == 0x33333333u);

    bytes = 0;
    ogr(0, 2, 19);
    put("OpusHead\1\2", 10);
    le(0); le(0); file[bytes++] = 0;
    ogr(1, 0, 255);
    put("OpusTags", 8);
    le(241);
    memset(file + bytes, 'x', 241);
    bytes += 241;
    put("\1\0", 2); /* comment count crosses the page boundary */
    const char *r128 = "R128_TRACK_GAIN=-2816";
    ogr(2, 1, 6 + strlen(r128));
    put("\0\0", 2);
    comment(r128);
    assert((read_gains("/track") & 0xffff) == 8211);
    --bytes;
    assert(read_gains("/track") == BOTH_UNITY);

    bytes = 0;
    put("\xff\xfb\x90\0", 4);
    unsigned entry = bytes;
    le(6); le(0);
    put("REPLAYGAIN_TRACK_GAIN", 22);
    put("-12 dB", 6);
    unsigned length = bytes - entry + 32;
    put("APETAGEX", 8); le(2000); le(length); le(1); le(0); le(0); le(0);
    put("TAG", 3);
    memset(file + bytes, 0, 125);
    bytes += 125;
    assert((read_gains("/track") & 0xffff) == 4115);

    bytes = 0;
    put("ID3\4\0\0\0\0\0\0TXXX\0\0\0\0\0\0\1\xff\xfe", 23);
    const char *key = "REPLAYGAIN_ALBUM_GAIN", *value = "-8 dB";
    for (unsigned i = 0; i <= strlen(key); i++) { file[bytes++] = key[i]; file[bytes++] = 0; }
    for (unsigned i = 0; i < strlen(value); i++) { file[bytes++] = value[i]; file[bytes++] = 0; }
    file[9] = bytes - 10;
    file[17] = bytes - 20;
    assert(read_gains("/track") == (UNITY | 6523u << 16));
    file[17] = 0xff;
    assert(read_gains("/track") == BOTH_UNITY);
}

static void flac_comments(const char *gain, const char *peak)
{
    bytes = 0;
    put("fLaC\x84\0\0\0", 8);
    le(0); le(3);
    comment(gain);
    comment(peak);
    comment("REPLAYGAIN_ALBUM_GAIN=-6.00 dB");
    file[7] = bytes - 8;
}

static void playback(void)
{
    flac_comments("REPLAYGAIN_TRACK_GAIN=+42 dB", "REPLAYGAIN_TRACK_PEAK=0.8");
    RV_FIELD(context, AudioEffectsContext_output_rate, uint32_t) = 44100;
    RV_FIELD(context, AudioEffectsContext_output_bits, uint32_t) = 16;
    RV_FIELD(context, AudioEffectsContext_output_channels, uint32_t) = 2;
    _Alignas(void *) uint8_t source[MediaPlaybackSource_item + MediaItem_record + sizeof(void *)];
    uint8_t record[MediaRecord_path + 38] = {0};
    RV_FIELD(source, 0, uint32_t) = 0;
    assert(!media_record(source)); /* not a media playback object */
    RV_FIELD(source, 0, uint32_t) = 0x089a9298;
    RV_FIELD(source, MediaPlaybackSource_item + MediaItem_record, const uint8_t *) = record;
    record[MediaRecord_path] = 1;
    record[MediaRecord_path_mode] = RenewSharedLosslessPathMode;
    const uint8_t *key = shared_key(media_record(source));
    Audio_CurrentStreamId = 5;
    shell.playback.track_index = 0;
    stream_opened(5, key, MediaKind_Music);
    record[MediaRecord_path_mode] = 1;
    stream_opened(6, shared_key(media_record(source)), MediaKind_Music); /* ordinary Apple song */
    record[MediaRecord_path_mode] = RenewSharedPathMode;
    key = shared_key(media_record(source));
    saved = 0xff;
    unsigned before = opened_files;
    audio_open();
    audio_update();
    int16_t pcm[] = {16000, -16000};
    output_pcm(pcm, 1, context);
    assert(opened_files == before && pcm[0] == 16000 && pcm[1] == -16000);
    struct rv_panel p = {0};
    assert(panel_audio(&p, RV_PANEL_OPEN, -1) == RV_PANEL_OK && !p.selected);
    idle = 0;
    assert(panel_audio(&p, RV_PANEL_SELECT, TRACK) == RV_PANEL_UNAVAILABLE);
    idle = 1;
    assert(panel_audio(&p, RV_PANEL_SELECT, TRACK) == RV_PANEL_CLOSE);
    audio_update();
    output_pcm(pcm, 1, context);
    assert(pcm[0] == 20000 && pcm[1] == -20000); /* 1/peak, not +42 dB */
    pcm[0] = 30000; pcm[1] = -15000;
    output_pcm(pcm, 1, context);
    assert(pcm[0] >= 32765 && pcm[1] == -16383); /* EQ raised the peak; preserve balance */
    Audio_CurrentStreamId = 6;
    int16_t full[] = {INT16_MIN, INT16_MAX};
    output_pcm(full, 1, context);
    audio_update();
    assert(full[0] == INT16_MIN && full[1] == INT16_MAX && opened_files == before + 1);
    Audio_CurrentStreamId = 5;
    stream_opened(5, key, MediaKind_Music);
    replace_during_read = 1;
    audio_update();
    output_pcm(pcm, 1, context);
    assert(pcm[0] >= 32765 && pcm[1] == -16383);
    stream_opened(7, key, MediaKind_Music);
    audio_update(); /* preload exactly one newly opened shared track */
    Audio_CurrentStreamId = 7;
    assert(panel_audio(&p, RV_PANEL_SELECT, ALBUM) == RV_PANEL_CLOSE);
    pcm[0] = UNITY; pcm[1] = -UNITY;
    RV_FIELD(context, AudioEffectsContext_output_bits, uint32_t) = 24;
    output_pcm(pcm, 1, context);
    assert(pcm[0] == UNITY && pcm[1] == -UNITY);
    RV_FIELD(context, AudioEffectsContext_output_bits, uint32_t) = 16;
    output_pcm(pcm, 1, context);
    assert(pcm[0] == 8211 && pcm[1] == -8211 && opened_files == before + 3);
    assert(panel_audio(&p, RV_PANEL_SELECT, OFF) == RV_PANEL_CLOSE);
    output_pcm(pcm, 1, context);
    assert(pcm[0] == 8211 && pcm[1] == -8211);
    assert(audio_output(0x100000, 512, 0x200000, context) == 0x55aa);
    audio_close();

    /* Shell activation during playback, before an observed stream open. */
    saved = ALBUM;
    Audio_CurrentStreamId = 8;
    shell.playback.track_index = 1;
    audio_open();
    audio_update();
    assert(opened_files == before + 3);
    shell.playback.track_index = 0;
    audio_update();
    pcm[0] = UNITY; pcm[1] = -UNITY;
    output_pcm(pcm, 1, context);
    assert(opened_files == before + 4 && pcm[0] == 8211 && pcm[1] == -8211);
    audio_close();
}

static void submit_pcm(unsigned id, const int16_t *pcm, unsigned frames, unsigned flags)
{
    uint32_t next[] = {0, flags};
    assert(!rate_write(emitted, id, pcm, frames, next, 321, 123456));
}

static void submit(unsigned id, unsigned frames, unsigned flags)
{
    submit_pcm(id, original, frames, flags);
}

static void start_capture(void)
{
    writable = 131072;
    first = last = produced = waited = cancel = Audio_PumpCancelled = 0;
}

static void check_passthrough(unsigned id)
{
    start_capture();
    submit(id, INPUT, AudioPCMFlags_First);
    assert(produced == INPUT && !memcmp(emitted, original, sizeof original));
}

/* A voiced harmonic signal near 194 Hz at 44.1 kHz. The period does not
 * divide the packet size or any speed's nominal skip. Fixed cuts introduce
 * phase jumps and amplitude dips even if a zero-crossing pitch test passes. */
static int triangle(unsigned i)
{
    return 2 * abs((int)(i % 227) - 113) - 113;
}

static void voiced(void)
{
    static int16_t voice[2 * VOICE], reference[2 * VOICE];
    for (unsigned i = 0; i < VOICE; ++i) {
        int sample = 140 * triangle(i) + 60 * triangle(3 * i) + 30 * triangle(7 * i);
        voice[2 * i] = sample;
        voice[2 * i + 1] = -sample;
    }
    for (unsigned q = 5; q <= 8; ++q) {
        spoken_rate(q);
        start_capture();
        submit_pcm(9, voice, VOICE, AudioPCMFlags_First | AudioPCMFlags_End);
        unsigned expected = (4 * VOICE + q / 2) / q;
        assert(produced == expected && first == 1 && last == 1);
        unsigned difference = 0, energy = 0;
        for (unsigned i = 227; i < produced; ++i) {
            difference += abs(emitted[2 * i] - emitted[2 * (i - 227)]);
            energy += abs(emitted[2 * i]);
        }
        assert(difference < energy / 20);
        memcpy(reference, emitted, produced * 4);

        /* Identical speech through uneven packets and a separate end marker. */
        start_capture();
        for (unsigned at = 0; at < VOICE;) {
            unsigned n = 1 + at % 997;
            if (n > VOICE - at) n = VOICE - at;
            submit_pcm(9, voice + 2 * at, n, at ? 0 : AudioPCMFlags_First);
            at += n;
        }
        submit(9, 0, AudioPCMFlags_End);
        assert(first == 1 && last == 1 && produced == expected);
        assert(!memcmp(emitted, reference, produced * 4));
    }

    /* Never leak a pre-seek partial packet. A live speed change, unlike
     * a seek, must finish the old packet before passing through 1x PCM. */
    start_capture();
    submit(9, 333, AudioPCMFlags_First);
    submit_pcm(9, voice, 400, AudioPCMFlags_First);
    spoken_rate(4);
    writable = 512 * 4 + 1; /* reserved for 1x, not the pending speech as well */
    submit(9, 512, AudioPCMFlags_End);
    assert(waited == 1 && first == 1 && last == 1 && produced == 712);
    assert(!memcmp(emitted + 400, original, 512 * 4));
    spoken_rate(8);
    start_capture();
    writable = 64;
    cancel = 1;
    submit(9, INPUT, AudioPCMFlags_First);
    assert(waited == 1 && !produced);
}

static void speeds(void)
{
    /* Period 32 stereo tone. Resampling instead of splicing would make
     * the observed pitch track the selected rate, even at the extremes. */
    for (unsigned i = 0; i < INPUT; ++i) {
        int sample = i % 32 < 16 ? 30000 : -30000;
        original[2 * i] = sample;
        original[2 * i + 1] = -sample;
    }
    MediaPlayer_Instance = player;
    RV_FIELD(player, MediaPlayer_current_track, void *) = track;
    RV_FIELD(track, MediaTrack_record, const void *) = spoken_record;
    RV_FIELD(spoken_record, MediaRecord_media_kind, uint32_t) = MediaKind_Audiobook;
    Audio_CurrentStreamId = 9;
    track[0] = 3;
    native_rate = classic_rate;
    audio_open(); /* midway through a playing audiobook, before an observed open */
    assert(native_rate == 1000);
    check_passthrough(9);
    for (unsigned q = 2; q <= 8; ++q) {
        spoken_rate(q);
        start_capture();
        submit(9, INPUT, AudioPCMFlags_First | AudioPCMFlags_End);
        assert(first == 1 && last == 1 && produced == (INPUT * 4 + q / 2) / q);
        unsigned rises = 0;
        for (unsigned i = 0; i < produced; ++i) {
            int l = emitted[2 * i], r = emitted[2 * i + 1];
            assert(l + r == 0 || l + r == 1);
            if (i && l > 0 && emitted[2 * i - 2] <= 0) ++rises;
        }
        assert(rises * 32 + 128 >= produced && rises * 32 <= produced + 128);
    }
    voiced();
    stream_opened(10, NULL, MediaKind_Music);
    check_passthrough(10); /* upcoming song not yet reflected by the player */
    stream_opened(9, NULL, MediaKind_Music);
    check_passthrough(9); /* reused stream number */
    stream_opened(9, NULL, MediaKind_Podcast);
    RV_FIELD(spoken_record, MediaRecord_media_kind, uint32_t) = MediaKind_Music;
    MediaTrack_ApplyAudiobookSpeed(RV_FIELD(rv_player_lock(), MediaPlayer_current_track,
                                          struct MediaTrack *));
    rv_player_unlock(player);
    check_passthrough(9);
    RV_FIELD(spoken_record, MediaRecord_media_kind, uint32_t) = MediaKind_Podcast;
    track[0] = 4;
    MediaTrack_ApplyAudiobookSpeed(RV_FIELD(rv_player_lock(), MediaPlayer_current_track,
                                          struct MediaTrack *));
    rv_player_unlock(player);
    assert(native_rate == 1000);
    spoken_rate(2);
    start_capture();
    writable = 8192; /* strictly more room required, even when exactly equal */
    submit(9, 2048, AudioPCMFlags_First);
    assert(produced == 4096 && waited == 1);
    start_capture();
    cancel = 1;
    writable = 64;
    submit(9, 19, AudioPCMFlags_First);
    assert(!produced && waited == 1);
    /* Awkward consecutive sizes, including one-sample tails: true long-run
     * duration, not a per-block rounded count or duplicated full buffers. */
    for (unsigned q = 2; q <= 8; ++q) {
        spoken_rate(q);
        start_capture();
        unsigned n = 0;
        for (unsigned i = 1; i <= 89; ++i) {
            submit(9, i, n ? 0 : AudioPCMFlags_First);
            n += i;
            unsigned due = (4 * n + q / 2) / q;
            if (q > 4) assert(produced <= due && due - produced <= 640);
            else assert(produced == due);
        }
        submit(9, 0, AudioPCMFlags_End);
        assert(first == 1 && last == 1 && produced == (4 * n + q / 2) / q);
    }
    audio_close();
    assert(native_rate == classic_rate && !player_locked);
    check_passthrough(9);
}

int main(void)
{
    containers();
    flac_comments("REPLAYGAIN_TRACK_GAIN=+1.2.3 dB", "REPLAYGAIN_TRACK_PEAK=0.5");
    assert((read_gains("/track") & 0xffff) == UNITY);
    flac_comments("REPLAYGAIN_TRACK_GAIN=+2.5 dB", "REPLAYGAIN_TRACK_PEAK=0");
    assert((read_gains("/track") & 0xffff) == UNITY);
    flac_comments("REPLAYGAIN_TRACK_GAIN=-100 dB", "REPLAYGAIN_TRACK_PEAK=1");
    assert((read_gains("/track") & 0xffff) == 1034);
    --bytes;
    assert(read_gains("/track") == BOTH_UNITY);
    playback();
    speeds();
    assert(!allocations && !irq);
    return 0;
}
