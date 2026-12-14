/* SPDX-License-Identifier: GPL-3.0-only */

#include "decode.h"

static int16_t clip(int32_t sample)
{
    return (int16_t)(sample > 32767 ? 32767 : sample < -32768 ? -32768 : sample);
}

/* A sample with a triangular dither of one output step: the difference of
 * two uniform values, each the top bits of a step of a linear congruential
 * generator, then rounded to the nearest step. */
static inline int16_t dithered(int32_t sample, uint32_t *state, uint32_t drop, uint32_t shift,
                               int32_t half)
{
    *state = *state * 1664525u + 1013904223u;
    sample += (int32_t)(*state >> drop);
    *state = *state * 1664525u + 1013904223u;
    sample -= (int32_t)(*state >> drop);
    return clip((sample + half) >> shift);
}

/* Interleaves `frames` frames from index `first` of the planes as 16-bit
 * samples at the source's channel count, as PCMDecoder commits them,
 * rounded to the nearest step; with `noise`, dithered first. */
void decoder_convert(int16_t *out, int32_t *const *planes, uint32_t first, uint32_t frames,
                     uint32_t channels, uint32_t shift, uint32_t *noise)
{
    int32_t half = shift ? 1 << (shift - 1) : 0;
    const int32_t *left = planes[0] + first, *right = planes[channels - 1] + first;
    if (!noise || !shift) {
        if (channels == 2) {
            while (frames--) {
                *out++ = clip((*left++ + half) >> shift);
                *out++ = clip((*right++ + half) >> shift);
            }
        } else {
            while (frames--)
                *out++ = clip((*left++ + half) >> shift);
        }
        return;
    }
    uint32_t state = *noise, drop = 32 - shift;
    if (channels == 2) {
        while (frames--) {
            *out++ = dithered(*left++, &state, drop, shift, half);
            *out++ = dithered(*right++, &state, drop, shift, half);
        }
    } else {
        while (frames--)
            *out++ = dithered(*left++, &state, drop, shift, half);
    }
    *noise = state;
}
