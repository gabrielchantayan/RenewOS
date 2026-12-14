/* SPDX-License-Identifier: GPL-3.0-only */
#include <assert.h>
#include <stdlib.h>
#include <string.h>
#include "flac.h"
#include "decode.c"

/* Drive the real codec pump using an in-memory stream cache and PCM queue. */
static const uint8_t *source;
static const uint32_t *offsets;
static unsigned next_chunk, chunks, held, acquired, delivered, ends, posts, last_ms, priority;
static int16_t write_buffer[STREAM_OUTPUT_FRAMES_MAX], output[16384];
static unsigned irq_mask;
_Alignas(uint32_t) uint8_t AudioOutputQueue[AudioOutputQueue_ring_bytes + 4];
void *MeCCA_EndOfStreamSemaphore = &posts;

uint32_t rv_irq_save(void)
{
    return irq_mask++;
}

void rv_irq_restore(uint32_t saved)
{
    assert(irq_mask == saved + 1);
    irq_mask = saved;
}

void *rv_alloc(rv_extension_handle handle, uint32_t bytes)
{
    assert(!handle);
    return calloc(1, bytes);
}

void rv_free(rv_extension_handle handle, void *ptr)
{
    assert(!handle);
    free(ptr);
}

uint32_t Kernel_GetCurrentTask(void)
{
    return 1;
}

void Kernel_SetPriority(uint32_t task, uint32_t value)
{
    assert(task <= 1);
    priority = value;
}

void *StreamController_Get(void)
{
    return &next_chunk;
}

int StreamController_FetchFrame(void *controller, uint32_t id, int track, uint32_t unused,
                                uint32_t *bytes, void **data, uint32_t *ms, uint32_t *flags)
{
    assert(controller == &next_chunk && id == 1 && !track && !unused && !held);
    if (next_chunk == chunks)
        return 1;
    held = 1;
    *bytes = offsets[next_chunk + 1] - offsets[next_chunk];
    *data = (void *)(source + offsets[next_chunk]);
    *ms = *flags = 0;
    return 0;
}

int StreamController_ReleaseFrame(void *controller, uint32_t id, int track)
{
    assert(controller == &next_chunk && id == 1 && !track && held);
    next_chunk++;
    held = 0;
    return 0;
}

void *Audio_GetPCMBufferManager(void)
{
    return output;
}

int Audio_AcquirePCMWriteBuffer(void *manager, uint32_t queue, int16_t **pcm, int preserve)
{
    assert(manager == output && !queue && !preserve && !acquired);
    acquired = 1;
    *pcm = write_buffer;
    return 0;
}

void Audio_CommitPCMWriteBuffer(void *manager, uint32_t queue, uint32_t unused, int16_t *pcm,
                                uint32_t frames, uint32_t unused2, uint32_t ms, uint32_t flags,
                                uint32_t id)
{
    assert(manager == output && !queue && !unused && !unused2 && id == 1);
    assert(acquired && pcm == write_buffer && !ends && !posts);
    acquired = 0;
    if (flags & AudioPCMFlags_End) {
        assert(!frames && ms == last_ms);
        ends++;
        return;
    }
    assert(frames && delivered + frames <= sizeof output / sizeof *output);
    assert(flags == (delivered ? 0 : AudioPCMFlags_First));
    memcpy(output + delivered, pcm, frames * sizeof *pcm);
    delivered += frames;
    last_ms = ms;
}

void Semaphore_Post(void *semaphore)
{
    assert(semaphore == &posts && ends == 1 && !held && !acquired);
    posts++;
}

static void *allocate(void *ctx, uint32_t bytes)
{
    return rv_alloc(ctx, bytes);
}

static int decode(void *state, const uint8_t *chunk, uint32_t bytes, int32_t **planes, int *more)
{
    assert(!*more && held);
    return flac_decode(state, chunk, bytes, planes);
}

static void stop(void *state)
{
    struct flac_decoder *d = state;
    free(d->context.decoded[0]);
}

static void play(unsigned count, unsigned frames, unsigned per_read, unsigned rate)
{
    static const struct codec codec = {.decoder = {.decode = decode, .stop = stop}};
    int stages = rate_stages(rate);
    assert(stages >= 0);
    struct flac_decoder state;
    struct flac_info info = {.rate = rate, .min_blocksize = 16, .max_blocksize = 4096,
                             .channels = 1, .bps = 16, .samples = frames};
    assert(!flac_decoder_init(&state, &info, allocate, NULL));
    struct decoder d = {.codec = &codec, .state = &state, .stream_id = 1, .first = 1,
                        .per_read = per_read, .shift = FLAC_OUTPUT_DEPTH - 16,
                        .format = {.channels = 1, .rate = info.rate, .frames = frames}};
    assert(!rate_init(&d.rate, 1, stages));
    chunks = count;
    next_chunk = delivered = last_ms = ends = posts = 0;
    while (!posts)
        decoder_decode(&d);
    assert(next_chunk == count && delivered == rate_frames(stages, frames));
    assert(ends == 1 && posts == 1 && !d.state && !irq_mask && priority == CODEC_DECODE_TASK_PRIORITY);
}

/* A Nyquist tone must not fold into DC. A ramp on the other channel
 * identifies the exact source sample under each output, including after
 * seeks with the first few discarded samples split across input buffers. */
static void high_rate(void)
{
    enum { N = 4609 };
    static int32_t tone[N], ramp[N];
    for (int i = 0; i < N; i++) {
        tone[i] = (i & 1) ? 1 << 27 : -(1 << 27);
        ramp[i] = (i - N / 2) * 2048;
    }
    int stages = rate_stages(192000);
    assert(stages == 2 && rate_stages(176400) == 2 && rate_stages(192001) < 0);
    struct rate r;
    assert(!rate_init(&r, 2, stages));
    for (unsigned start = 0; start < 4; start++) {
        rate_reset(&r, start);
        unsigned out = (start + 3) / 4;
        for (unsigned at = start; at < N;) {
            unsigned n = at == start ? 1 : N - at;
            int32_t *plane[] = {tone + at, ramp + at};
            rate_feed(&r, plane, n);
            at += n;
            if (at == N)
                rate_end(&r);
            unsigned got;
            while ((got = rate_take(&r, plane))) {
                for (unsigned i = 0; i < got; i++, out++) {
                    unsigned centre = 4 * out;
                    if (centre >= start + 100 && centre < N - 100) {
                        assert(!plane[0][i]);
                        assert(abs(plane[1][i] - ramp[centre]) <= 1);
                    }
                }
            }
        }
        assert(out == (N + 3) / 4);
    }
    rate_free(&r);
}

void test_pcm(const uint8_t *data, const uint32_t *index, const uint32_t *samples)
{
    source = data;
    offsets = index;
    /* Exact and partial final buffers must commit every sample exactly once,
     * then one empty End at the previous PCM timestamp before handing off. */
    high_rate();
    play(1, samples[1], 1024, 44100);
    play(3, samples[3], 1024, 44100);
    for (unsigned i = 0; i < samples[3]; ++i) {
        unsigned sample = i < samples[1] ? 0 : i < samples[2] ? i : samples[2];
        assert(output[i] == (int16_t)(sample * 331u));
    }
    play(1, samples[1], 1024, 192000);
    play(3, samples[3], 319, 192000);
    assert(delivered == (samples[3] + 3) / 4);
    play(3, samples[3], 1024, 88200);
    int16_t first[8192];
    memcpy(first, output, delivered * sizeof *first);
    play(3, samples[3], 319, 88200);
    assert(!memcmp(output, first, delivered * sizeof *first));

    /* A seek to an odd source boundary must produce the same filtered PCM
     * after pre-roll as straight playback, including the odd-sized tail. */
    struct rate r;
    assert(!rate_init(&r, 1, 1));
    rate_reset(&r, samples[2]);
    int32_t tail[4096], *plane[1] = {tail};
    for (unsigned i = 0; i < 4096; ++i)
        tail[i] = (int16_t)(samples[2] * 331u) * 8192;
    rate_feed(&r, plane, samples[3] - samples[2]);
    rate_end(&r);
    unsigned at = rate_frames(1, samples[2]);
    uint32_t got;
    while ((got = rate_take(&r, plane))) {
        int16_t values[RATE_CHUNK];
        decoder_convert(values, plane, 0, got, 1, FLAC_OUTPUT_DEPTH - 16, NULL);
        assert(at + got <= delivered);
        for (unsigned i = 0; i < got; i++, at++)
            if (at > samples[2] / 2 + rate_lead(1))
                assert(values[i] == output[at]);
    }
    assert(at == delivered);
    rate_free(&r);
}
