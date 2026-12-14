/* SPDX-License-Identifier: GPL-3.0-only */
#include "music_tools.h"
#include "rate.h"
#include "rv_media.h"
#include "rv_libc.h"

/* The UI chooses the rate. Only the player under its mutex changes ownership.
 * The pump reads scalars, never a MediaItem, UI snapshot or settings pointer. */
static volatile uint8_t requested = 4, owned;
static uint8_t shell_active;

void spoken_rate(unsigned quarters)
{
    if (quarters >= 2 && quarters <= 8) requested = quarters;
}

static int spoken_track(struct MediaTrack *track)
{
    const void *item = (const uint8_t *)track + MediaTrack_item;
    if (!rv_item_valid(item)) return 0;
    const void *record = RV_FIELD(item, MediaItem_record, const void *);
    return spoken_kind(RV_FIELD(record, MediaRecord_media_kind, uint32_t));
}

/* 2.0.5: 081737d0 (track start), 0817317c (seek end) and 0816fb14
 * (Classic setting) all enter 08173814 with r0=track. Match its ready-state
 * guard. Disable Apple's effect, including for 1x, without changing either
 * the saved Classic byte or the separate game speed at player+0x950. */
uint32_t rate_track(struct MediaTrack *track, const void *next)
{
    if (shell_active && MediaTrack_IsReady(track)) {
        owned = 0;
        if (spoken_track(track)) {
            Audio_RequestSpeed(0, 0);
            owned = 1;
            return 0;
        }
    }
    return rv_hook_next(next, (uintptr_t)track, 0, 0, 0, 0, 0);
}

/* The shell can open or close halfway through an audiobook. Reapply through
 * the same entry (and thus the same hook) after changing ownership. Do not
 * instantiate the player merely to check for a live track. */
static void activate(int enable)
{
    void *player = MediaPlayer_Instance ? rv_player_lock() : NULL;
    shell_active = enable;
    owned = 0;
    if (!player) return;
    struct MediaTrack *track;
    __builtin_memcpy(&track, (const uint8_t *)player + MediaPlayer_current_track, sizeof track);
    if (track && MediaTrack_IsReady(track) && spoken_track(track))
        MediaTrack_ApplyAudiobookSpeed(track);
    rv_player_unlock(player);
}

void rate_open(void) { activate(1); }
void rate_close(void) { activate(0); }

/* Apple mode 1 interpolates samples (changes pitch). Mode 2 has no 0.75 or
 * 1.75 preset and its extreme settings can emit 0 or 3 blocks at once. Do
 * bounded overlap-add at the actual stereo S16 submission instead. Between
 * splices, both channels advance one source sample per output sample. */
enum { GRAIN = 1024, FADE = 128 };

static RV_ARM void splice(int16_t *out, const int16_t *a, const int16_t *b, unsigned count)
{
    unsigned step = 32768 / (count + 1), weight = step;
    while (count--) {
        for (unsigned ch = 0; ch < 2; ++ch)
            *out++ = ((int)(32768 - weight) * *a++ + (int)weight * *b++ + 16384) >> 15;
        weight += step;
    }
}

static void stretch(int16_t *out, const int16_t *in, unsigned n, unsigned m)
{
    /* Keep both endpoints. Shortening skips a center span; lengthening
     * repeats one. At half speed use two half-grain repeats so each join
     * has real samples on both sides, even on an odd final block. */
    unsigned shorter = m < n ? m : n;
    unsigned fade = shorter / 4;
    if (fade > FADE) fade = FADE;
    unsigned repeated = 0, written = 0;
    if (m == 2 * n) {
        repeated = n / 2;
        unsigned first = (n + repeated - fade) / 2;
        memcpy(out, in, first * 4);
        splice(out + first * 2, in + first * 2, in + (first - repeated) * 2, fade);
        written = first + fade;
    }
    unsigned at = (m + repeated - fade) / 2;
    unsigned after = at + n - m;
    memcpy(out + written * 2, in + (written - repeated) * 2, (at - written) * 4);
    splice(out + at * 2, in + (at - repeated) * 2, in + after * 2, fade);
    memcpy(out + (at + fade) * 2, in + (after + fade) * 2, (m - at - fade) * 4);
}

/* Same strict admission and cancellation as the native pump at 0815d064.
 * It reserved space for the source block; a slow rate needs more. Stop and
 * seek set 22008d54 before waiting for the pump, so never wait past them. */
static RV_ARM int space_for(void *queue, unsigned frames)
{
    for (;;) {
        uint32_t bytes;
        AudioOutputQueue_GetFreeBytes(queue, &bytes);
        if (Audio_PumpCancelled) return 0;
        if (bytes > frames * 4) return 1;
        Scheduler_YieldOrDelay(10);
    }
}

/* Exclusive BL at 0818cd98. 0818cd84 loads the descriptor tail into r2-r5:
 * reserved, source ms, flags and stream ID. The site takes the two stack
 * words, adds r4 and substitutes r5 for unused r1. Write directly to the
 * original IRAM target, which reads through flags only and copies PCM before
 * returning. It stamps the source position on each occupied ring page. */
RV_ARM int rate_write(void *queue, unsigned stream, const int16_t *pcm, uint32_t frames,
                      const void *next, uint32_t reserved, uint32_t position)
{
    static int16_t output[2 * 2 * GRAIN];
    static unsigned previous_rate, previous_stream, remainder;
    unsigned q = requested;
    uint32_t flags = rv_hook_added(next);
    if (!frames || q == 4 || !owned || !audio_spoken_stream(stream)) {
        previous_rate = 0;
        return AudioOutputQueue_Write(queue, 0, pcm, frames, reserved, position, flags);
    }
    if (q != previous_rate || stream != previous_stream || (flags & AudioPCMFlags_First)) {
        previous_stream = stream;
        previous_rate = q;
        remainder = q / 2;
    }
    while (frames) {
        /* Balance the last two grains rather than splice a tiny tail. */
        unsigned n = frames > 2 * GRAIN ? GRAIN : frames > GRAIN ? frames / 2 : frames;
        unsigned total = 4 * n + remainder;
        unsigned m = total / q;
        remainder = total % q;
        uint32_t part = frames == n ? flags : flags & ~AudioPCMFlags_End;
        if (q < 4 && !space_for(queue, m)) return 0;
        if (m) stretch(output, pcm, n, m);
        if (m || part) {
            int result = AudioOutputQueue_Write(queue, 0, output, m, reserved, position, part);
            if (result) return result;
        }
        flags &= ~AudioPCMFlags_First;
        pcm += 2 * n;
        frames -= n;
    }
    return 0;
}
