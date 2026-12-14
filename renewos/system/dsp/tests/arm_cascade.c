/* SPDX-License-Identifier: GPL-3.0-only */

#include "dsp.h"

void reference_run(struct dsp_stage *, unsigned int, const int16_t *, int32_t *,
                   uint32_t);

static struct dsp_stage reference[3], optimized[3];
static uint32_t seed = 43;

static uint32_t random_word(void)
{
    seed = seed * 1664525u + 1013904223u;
    return seed;
}

int main(void)
{
    unsigned int clipped = 0;
    for (unsigned int trial = 0; trial < 64; trial++) {
        for (unsigned int stage = 0; stage < 3; stage++) {
            int32_t coefficients[5];
            for (unsigned int i = 0; i < 5; i++)
                coefficients[i] = (int32_t)(random_word() >> 3) - (1 << 28);
            dsp_stage_set(&reference[stage], coefficients);
            reference[stage].bypass = trial % 7 == stage;
        }
        dsp_cascade_rest(reference, 3);
        memcpy(optimized, reference, sizeof reference);

        for (unsigned int frames = 0; frames <= 64; frames++) {
            int16_t input[128];
            int32_t expected[128], actual[128];
            for (unsigned int i = 0; i < 128; i++) {
                input[i] = (int16_t)(random_word() >> 16);
                actual[i] = expected[i] = 0x12345678;
            }
            reference_run(reference, 3, input, expected, frames);
            dsp_cascade_run(optimized, 3, input, actual, frames);
            if (memcmp(expected, actual, sizeof expected) ||
                memcmp(reference, optimized, sizeof reference))
                return 1;
            for (unsigned int i = 0; i < 3; i++)
                for (unsigned int ch = 0; ch < 2; ch++) {
                    int32_t y = optimized[i].history[ch][2];
                    clipped += y == INT32_MIN || y == INT32_MAX;
                }
        }
    }
    return clipped == 0;
}
