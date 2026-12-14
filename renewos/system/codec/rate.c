/* SPDX-License-Identifier: GPL-3.0-only */

/* Sources above 48 kHz are halved. Output n of a stage is the filter centred
 * on its input 2n, with silence before the first input and after the last.
 * A stage keeps its inputs in one linear buffer that starts HALVE_REACH
 * inputs before the next output's centre and filters RATE_CHUNK outputs at a
 * time. A seek starts the decoder rate_lead frames before the target, so the
 * filter holds real input by the time the target comes out and the output
 * matches straight playback.
 *
 * Based on morgenman/repriseos-with-more-codecs payload/codecs/convert.c
 * (fca3a74) by morgenman. */

#include "halve.h"
#include "rate.h"
#include "rv_api.h"
#include "rv_libc.h"

enum { BUFFER = HALVE_SPAN + 2 * RATE_CHUNK };

struct channel {
    int32_t buffer[BUFFER], out[RATE_CHUNK];
};

struct halver {
    uint32_t length;           /* inputs buffered */
    uint64_t taken, made;      /* inputs taken and outputs made */
    struct channel ch[];
};

extern rv_extension_handle codec_self;

int rate_stages(uint32_t rate)
{
    int stages = 0;
    while (rate > CODEC_RATE_MAX) {
        rate = (rate >> 1) + (rate & 1);
        if (++stages > RATE_STAGES_MAX)
            return -1;
    }
    return stages;
}

uint64_t rate_frames(uint8_t stages, uint64_t frames)
{
    for (int i = 0; i < stages; i++)
        frames = (frames + 1) / 2;
    return frames;
}

uint32_t rate_lead(uint8_t stages)
{
    return stages ? 2u * (HALVE_REACH + 1) << stages : 0;
}

static void clear(struct halver *h, uint8_t channels)
{
    for (unsigned c = 0; c < channels; c++)
        memset(h->ch[c].buffer, 0, HALVE_REACH * sizeof(int32_t));
    h->length = HALVE_REACH;
    h->taken = h->made = 0;
}

int rate_init(struct rate *rate, uint8_t channels, uint8_t stages)
{
    *rate = (struct rate){.channels = channels, .stages = stages};
    for (int i = 0; i < stages; i++) {
        uint32_t bytes = sizeof(struct halver) + channels * sizeof(struct channel);
        rate->stage[i] = rv_alloc(codec_self, bytes);
        if (!rate->stage[i])
            return -1;
        clear(rate->stage[i], rate->channels);
    }
    return 0;
}

void rate_free(struct rate *rate)
{
    for (int i = 0; i < RATE_STAGES_MAX; i++) {
        rv_free(codec_self, rate->stage[i]);
        rate->stage[i] = 0;
    }
    rate->stages = 0;
    rate->input[0].left = 0;
    rate->ended = 0;
}

void rate_reset(struct rate *rate, uint64_t start)
{
    /* Align the first centre to the same 2^stages grid as playback.
     * The discarded samples are covered by the seek pre-roll. */
    rate->skip = (uint32_t)-start & ((1u << rate->stages) - 1);
    for (int i = 0; i < rate->stages; i++)
        clear(rate->stage[i], rate->channels);
    for (int i = 0; i < RATE_STAGES_MAX; i++)
        rate->input[i].left = 0;
    rate->ended = 0;
}

void rate_feed(struct rate *rate, int32_t *const *planes, uint32_t frames)
{
    struct rate_input *in = &rate->input[0];
    for (uint32_t c = 0; c < rate->channels; c++)
        in->plane[c] = planes[c];
    in->at = frames < rate->skip ? frames : rate->skip;
    in->left = frames - in->at;
    rate->skip -= in->at;
}

void rate_end(struct rate *rate)
{
    rate->ended = 1;
}

/* Each stage pulls only when it has consumed the previous stage's
 * entire output. Its input stays valid across short decoder reads. */
static uint32_t take_stage(struct rate *rate, unsigned index, int32_t **planes)
{
    uint32_t channels = rate->channels;
    struct rate_input *in = &rate->input[index];
    struct halver *h = rate->stage[index];
    int first = index + 1 < rate->stages;
    /* Once the history and the next window both lie in the same decoder
     * plane, filter it there. Keep its tail for a subsequent split window. */
    uint32_t step = 2 * RATE_CHUNK;
    if (h->length == HALVE_SPAN && in->at >= HALVE_SPAN && in->left >= step) {
        for (uint32_t c = 0; c < channels; c++) {
            const int32_t *window = in->plane[c] + in->at - HALVE_SPAN;
            halve_block(window, h->ch[c].out, RATE_CHUNK, first);
            memcpy(h->ch[c].buffer, window + step, HALVE_SPAN * sizeof *window);
            planes[c] = h->ch[c].out;
        }
        in->at += step;
        in->left -= step;
        h->taken += step;
        h->made += RATE_CHUNK;
        return RATE_CHUNK;
    }
    /* Fill the buffer from the fed block, or with silence at the end. */
    while (h->length < BUFFER) {
        if (index && !in->left) {
            in->at = 0;
            in->left = take_stage(rate, index - 1, in->plane);
        }
        uint32_t take = BUFFER - h->length;
        if (in->left) {
            if (take > in->left)
                take = in->left;
            for (uint32_t c = 0; c < channels; c++)
                memcpy(&h->ch[c].buffer[h->length], in->plane[c] + in->at,
                       take * sizeof(int32_t));
            in->at += take;
            in->left -= take;
            h->taken += take;
        } else if (rate->ended) {
            for (uint32_t c = 0; c < channels; c++)
                memset(&h->ch[c].buffer[h->length], 0, take * sizeof(int32_t));
        } else {
            break;
        }
        h->length += take;
    }
    /* Every output whose window is complete; at the end, as many as the
     * inputs make, (taken + 1) / 2 in all. */
    uint32_t count = h->length > HALVE_SPAN ? (h->length - HALVE_SPAN) / 2 : 0;
    if (count > RATE_CHUNK)
        count = RATE_CHUNK;
    if (rate->ended && !in->left) {
        uint64_t total = (h->taken + 1) / 2;
        if (count > total - h->made)
            count = (uint32_t)(total - h->made);
    } else if (h->length < BUFFER) {
        return 0; /* more input first, so that every take is a whole chunk */
    }
    if (!count)
        return 0;
    for (uint32_t c = 0; c < channels; c++) {
        halve_block(h->ch[c].buffer, h->ch[c].out, count, first);
        memmove(h->ch[c].buffer, h->ch[c].buffer + 2 * count,
                (h->length - 2 * count) * sizeof(int32_t));
        planes[c] = h->ch[c].out;
    }
    h->length -= 2 * count;
    h->made += count;
    return count;
}

uint32_t rate_take(struct rate *rate, int32_t **planes)
{
    if (rate->stages)
        return take_stage(rate, rate->stages - 1, planes);
    struct rate_input *in = &rate->input[0];
    uint32_t frames = in->left;
    if (frames) {
        for (unsigned c = 0; c < rate->channels; c++)
            planes[c] = in->plane[c] + in->at;
        in->left = 0;
    }
    return frames;
}
