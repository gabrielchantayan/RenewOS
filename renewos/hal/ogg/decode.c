/* SPDX-License-Identifier: GPL-3.0-only */
#include "ogg_audio.h"
#include "codecs.h"
#include "libopus/opus.h"
#include "libtremor/ivorbiscodec.h"
#include "libtremor/backends.h"
#include "tlsf.h"

/* The codec library runs exactly one decoder at a time. Rockbox's Opus
 * pseudo-stack and Tremor's pool are therefore decoder-local, never used by
 * open/seek/next (which can run concurrently on other streams). */
extern char *global_stack, *scratch_ptr;

void *opus_alloc(size_t bytes)
{
    return rv_alloc(ogg_self, bytes);
}

void opus_free(void *ptr)
{
    rv_free(ogg_self, ptr);
}

struct opus_state {
    OpusDecoder *decoder;
    uint16_t preskip, remaining;
    uint8_t channels, prime;
    int16_t pcm[];
};

static void stop_opus(void *state)
{
    struct opus_state *d = state;
    opus_free(scratch_ptr);
    scratch_ptr = global_stack = NULL;
    opus_free(d->decoder);
    opus_free(d);
}

static int start_opus(void **state, const struct codec_format *f, const void *framer)
{
    const struct ogg_headers *h = framer;
    struct opus_state *d = opus_alloc(sizeof *d + OPUS_FRAMES * f->channels * sizeof(int16_t));
    if (!d)
        return -1;
    d->channels = f->channels;
    d->remaining = d->preskip = h->info.preskip;
    d->decoder = opus_alloc(opus_decoder_get_size(f->channels));
    scratch_ptr = global_stack = opus_alloc(120000); /* libopus/celt/arch.h: GLOBAL_STACK_SIZE */
    int16_t gain = (int16_t)(h->id[16] | h->id[17] << 8);
    if (!d->decoder || !global_stack || opus_decoder_init(d->decoder, f->rate, f->channels) ||
        opus_decoder_ctl(d->decoder, OPUS_SET_GAIN(gain))) {
        stop_opus(d);
        return -1;
    }
    *state = d;
    return 0;
}

static void reset_opus(void *state, uint64_t start)
{
    struct opus_state *d = state;
    opus_decoder_ctl(d->decoder, OPUS_RESET_STATE);
    d->remaining = start ? 0 : d->preskip;
    d->prime = start != 0;
}

int opus_pcm16(void *state, const uint8_t *chunk, uint32_t bytes, const int16_t **pcm, int *more)
{
    struct opus_state *d = state;
    (void)more;
    global_stack = scratch_ptr;
    int n = opus_decode(d->decoder, chunk, bytes, d->pcm, OPUS_FRAMES, 0);
    if (d->prime) {
        d->prime = 0;
        return 0;
    }
    if (n <= 0)
        return n;
    unsigned drop = d->remaining < n ? d->remaining : n;
    d->remaining -= drop;
    *pcm = d->pcm + drop * d->channels;
    return n - (int)drop;
}

/* Fixed 48 kHz/16-bit output always uses the checked packed registration,
 * so no stereo deinterleave, separate planes or output conversion. */
const struct codec_decoder opus_decoder = {
    .start = start_opus, .reset = reset_opus, .stop = stop_opus,
};

/* Tremor assumes allocation succeeds. Keep its many small allocations in
 * one bounded TLSF arena and escape on exhaustion, as Rockbox does. Dropping
 * the arena also releases any partially constructed codebooks. */
#ifdef __arm__
static intptr_t failure[5];
#define guard() __builtin_setjmp((void **)failure)
_Noreturn void ogg_fail(void) { __builtin_longjmp((void **)failure, 1); }
#else
#include <setjmp.h>
static jmp_buf failure;
#define guard() setjmp(failure)
_Noreturn void ogg_fail(void) { longjmp(failure, 1); }
#endif

void *ogg_malloc(size_t n)
{
    void *p = n <= CODEC_SIZE ? tlsf_malloc(n ? n : 1) : NULL;
    if (!p)
        ogg_fail();
    return p;
}

void *ogg_calloc(size_t count, size_t size)
{
    if (size && count > CODEC_SIZE / size)
        ogg_fail();
    return memset(ogg_malloc(count * size), 0, count * size);
}

void *ogg_realloc(void *old, size_t size)
{
    void *p = size <= CODEC_SIZE ? tlsf_realloc(old, size) : NULL;
    if (!p)
        ogg_fail();
    return p;
}

void ogg_free(void *p)
{
    tlsf_free(p);
}

/* Nonrecursive heapsort for Tremor's arrays of codeword and floor pointers. */
void ogg_sort(void *base, size_t n, size_t size, int (*compare)(const void *, const void *))
{
    void **a = base;
    if (size != sizeof *a)
        ogg_fail();
    for (size_t parent = n / 2; n > 1;) {
        size_t i;
        void *item;
        if (parent) {
            i = --parent;
            item = a[i];
        } else {
            item = a[--n];
            a[n] = a[0];
            i = 0;
        }
        while (2 * i + 1 < n) {
            size_t child = 2 * i + 1;
            if (child + 1 < n && compare(&a[child], &a[child + 1]) < 0)
                child++;
            if (compare(&item, &a[child]) >= 0)
                break;
            a[i] = a[child];
            i = child;
        }
        a[i] = item;
    }
}

struct vorbis_state {
    vorbis_info info;
    vorbis_dsp_state dsp;
    vorbis_block block;
    int64_t packet;
    int failed;
    uint64_t pool[];
};

/* Rockbox's vectorized residue paths consume full vectors, and residue 0
 * uses two partition-sized arrays on the decode task stack. */
static int valid_setup(const vorbis_info *info)
{
    const codec_setup_info *c = info->codec_setup;
    for (int i = 0; i < c->modes; i++) {
        const vorbis_info_mode *mode = c->mode_param[i];
        const vorbis_info_mapping0 *map = c->map_param[mode->mapping];
        for (int j = 0; j < map->submaps; j++) {
            int floor = map->floorsubmap[j];
            if (c->floor_type[floor] == 1) {
                const vorbis_info_floor1 *f = c->floor_param[floor];
                if (f->postlist[1] > c->blocksizes[mode->blockflag] / 2)
                    return 0; /* render_line writes up to the last floor post */
            } else {
                const vorbis_info_floor0 *f = c->floor_param[floor];
                if (f->rate < 2 || f->ampbits > 31 || f->barkmap > 32767)
                    return 0;
            }
        }
    }
    for (int i = 0; i < c->residues; i++) {
        const vorbis_info_residue0 *r = c->residue_param[i];
        if ((c->residue_type[i] == 0 && r->grouping > 256) ||
            (c->residue_type[i] == 2 && r->grouping % info->channels))
            return 0;
        int book = 0;
        for (int j = 0; j < r->partitions; j++) {
            for (unsigned mask = r->secondstages[j]; mask; mask >>= 1) {
                if (!(mask & 1))
                    continue;
                long dim = c->book_param[r->booklist[book++]]->dim;
                if (dim <= 0 || r->grouping % dim)
                    return 0;
            }
        }
    }
    return 1;
}

static void stop_vorbis(void *state)
{
    struct vorbis_state *d = state;
    destroy_memory_pool(d->pool);
    rv_free(ogg_self, d);
}

static int start_vorbis(void **state, const struct codec_format *f, const void *framer)
{
    const struct ogg_headers *h = framer;
    struct vorbis_state *d = rv_alloc(ogg_self, sizeof *d + CODEC_SIZE);
    if (!d)
        return -1;
    if (guard())
        goto fail;
    if (init_memory_pool(CODEC_SIZE, d->pool) == (size_t)-1)
        goto fail;
    vorbis_info_init(&d->info);
    ogg_packet id = {.packet = (uint8_t *)h->id, .bytes = sizeof h->id, .b_o_s = 1};
    ogg_packet setup = {.packet = h->setup, .bytes = h->setup_bytes, .packetno = 2};
    if (vorbis_synthesis_headerin(&d->info, &id) || d->info.channels != f->channels ||
        vorbis_synthesis_headerin(&d->info, &setup) || !valid_setup(&d->info) ||
        vorbis_synthesis_init(&d->dsp, &d->info) || vorbis_block_init(&d->dsp, &d->block))
        goto fail;
    d->packet = 3;
    *state = d;
    return 0;
fail:
    stop_vorbis(d);
    return -1;
}

static void reset_vorbis(void *state, uint64_t start)
{
    struct vorbis_state *d = state;
    (void)start;
    vorbis_synthesis_restart(&d->dsp);
    d->packet = 3;
}

static int decode_vorbis(void *state, const uint8_t *chunk, uint32_t bytes,
                         int32_t **planes, int *more)
{
    struct vorbis_state *d = state;
    (void)more;
    if (d->failed)
        return -1;
    if (guard()) {
        d->failed = 1;
        return -1;
    }
    /* The codec library trims the output to the final granule. */
    ogg_packet packet = {.packet = (uint8_t *)chunk, .bytes = bytes,
                         .granulepos = -1, .packetno = d->packet++};
    if (vorbis_synthesis(&d->block, &packet) || vorbis_synthesis_blockin(&d->dsp, &d->block))
        return -1;
    int32_t **pcm;
    int n = vorbis_synthesis_pcmout(&d->dsp, &pcm);
    if (n > 0) {
        for (int c = 0; c < d->info.channels; c++)
            planes[c] = pcm[c];
        vorbis_synthesis_read(&d->dsp, n);
    }
    return n;
}

const struct codec_decoder vorbis_decoder = {start_vorbis, decode_vorbis, reset_vorbis, stop_vorbis};
