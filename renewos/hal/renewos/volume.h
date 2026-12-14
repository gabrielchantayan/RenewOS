/* SPDX-License-Identifier: GPL-3.0-only */
#pragma once
#include <stdint.h>

/* KEY_VOLUME blob. The settings reset also needs the locked mute bit. */
enum { PERCEPTUAL = 1, ZERO_LIMIT = 2 };

struct rv_panel;
int panel_volume(struct rv_panel *p, int event, int arg);

/* Native combination service. Its getter resolves the lazy state (3)
 * before returning the current state. */
static inline int volume_lock_state(void *service)
{
    typedef int (*get_state)(void *);
    return ((get_state)0x082760a0)(service);
}

/* Operate only on validated interleaved stereo S16 output, not decoder
 * input. Muting is independent of EQ, track gain and accessory routing. */
static inline void volume_output_pcm(int16_t *pcm, uint32_t frames, int level, int limit)
{
    if (!level || !limit)
        __builtin_memset(pcm, 0, frames * 2 * sizeof *pcm);
}

/* Native levels run from 0 to 256 (less on some devices). Only actual
 * silence should display as 0%, even at the first perceptual detent. */
static inline int volume_percent(int level, int ceiling)
{
    if (!level || !ceiling) return 0;
    if (level >= ceiling) return 100;
    int pct = (level * 100 + ceiling / 2) / ceiling;
    return pct < 1 ? 1 : pct > 99 ? 99 : pct;
}

/* Rockbox normalizes position against the cube root of amplitude. OSOS
 * exposes native units, not calibrated dB. Approximate the inverse with
 * a cubic taper plus one native unit per detent so none round to a dead
 * step near silence. The ends stay at 0 and 256 across both curves. */
static inline int volume_detent(int i)
{
    return i + (3 * i * i * i + 2048) / 4096;
}

static inline int volume_step(int level, int steps, int limit, int perceptual)
{
    if (steps > 64) steps = 64;
    if (steps < -64) steps = -64;
    if (perceptual && steps) {
        /* Start at the next detent in the requested direction, even after
         * an accessory changed the level or a limit cut a step short. */
        int lo = 0, hi = 64;
        while (lo < hi) {
            int mid = (lo + hi) / 2;
            if (volume_detent(mid) < level) lo = mid + 1;
            else hi = mid;
        }
        if (steps > 0 && volume_detent(lo) > level) --lo;
        int pos = lo + steps;
        level = pos <= 0 ? 0 : pos >= 64 ? 256 : volume_detent(pos);
    } else {
        level += 4 * steps;
    }
    return level < 0 ? 0 : level > limit ? limit : level;
}

/* OSOS floors a positive user limit at one tenth of the regional ceiling.
 * Give a saved mute a separate detent below that floor in both directions. */
static inline int volume_limit_step(int level, int steps, int ceiling)
{
    int floor = ceiling / 10;
    if (!level && steps > 0) {
        level = floor;
        --steps;
    }
    int next = volume_step(level, steps, ceiling, 0);
    if (next >= floor) return next;
    return level > floor && next + 4 > floor ? floor : 0;
}
