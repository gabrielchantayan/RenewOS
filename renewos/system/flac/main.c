/* SPDX-License-Identifier: GPL-3.0-only */

/* FLAC: files named .flac play through the codec library. */

#include "codec.h"
#include "flac.h"
#include "rv_api.h"
#include "rv_libc.h"

static rv_extension_handle self;

static int claims(const char *path)
{
    uint32_t length = strlen(path);
    static const char suffix[] = ".flac";
    if (length < sizeof suffix - 1)
        return 0;
    path += length - (sizeof suffix - 1);
    for (uint32_t i = 0; i < sizeof suffix - 1; i++) {
        char c = path[i];
        if (c >= 'A' && c <= 'Z')
            c = (char)(c - 'A' + 'a');
        if (c != suffix[i])
            return 0;
    }
    return 1;
}

static uint32_t read_file(void *context, uint64_t offset, void *buffer, uint32_t bytes)
{
    return codec_read(context, offset, buffer, bytes);
}

static void *allocate(void *context, uint32_t bytes)
{
    (void)context;
    return rv_alloc(self, bytes);
}

/* ---- the framer ---- */

static enum codec_open_result open(struct codec_stream *stream, struct codec_format *format,
                                   void **state)
{
    struct flac *flac = rv_alloc(self, sizeof *flac);
    if (!flac)
        return CODEC_OPEN_APPLE;
    struct flac_io io = {read_file, stream, codec_file_size(stream)};
    const struct flac_info *info = &flac->info;
    int result = flac_open(flac, &io);
    if (result) {
        rv_free(self, flac);
        return result == FLAC_IO_ERROR ? CODEC_OPEN_APPLE : CODEC_OPEN_REFUSED;
    }
    *format = (struct codec_format){
        .rate = info->rate,
        .frames = info->samples,
        .channels = info->channels,
        .depth = FLAC_OUTPUT_DEPTH,
        .bits = info->bps,
        .preroll = 0,
        .chunk_frames_max = info->max_blocksize,
    };
    *state = flac;
    return CODEC_OPEN_STARTED;
}

static int next(void *state, uint8_t *data, uint32_t bytes, uint64_t offset,
                struct codec_chunk *out)
{
    return flac_next(state, data, bytes, offset, out);
}

static int seek(void *state, uint64_t frame, uint64_t *offset, uint64_t *start)
{
    return flac_seek(state, frame, offset, start);
}

static void close(void *state)
{
    rv_free(self, state);
}

/* ---- the decoder ---- */

static void stop(void *state)
{
    struct flac_decoder *d = state;
    for (int i = 0; i < d->context.channels; i++)
        rv_free(self, d->context.decoded[i]);
    rv_free(self, d->context.side);
    rv_free(self, d);
}

static int start(void **state, const struct codec_format *format, const void *framer)
{
    (void)format;
    struct flac_decoder *d = rv_alloc(self, sizeof *d);
    if (!d)
        return -1;
    if (flac_decoder_init(d, &((const struct flac *)framer)->info, allocate, 0)) {
        stop(d);
        return -1;
    }
    *state = d;
    return 0;
}

static int decode(void *state, const uint8_t *chunk, uint32_t bytes, int32_t **planes,
                  int *more)
{
    (void)more;
    return flac_decode(state, chunk, bytes, planes);
}

/* Every frame decodes on its own. */
static void reset(void *state, uint64_t start)
{
    (void)state;
    (void)start;
}

static const struct codec codec = {
    .name = "FLAC",
    .rate_max = SHARED_FLAC_RATE_MAX,
    .bits_max = 32,
    .claims = claims,
    .framer = {open, next, seek, close},
    .decoder = {start, decode, reset, stop},
};

static void unload(void)
{
    codec_unbind(&codec);
}

static const struct rv_descriptor extension = {
    .size = sizeof extension,
    .unload = unload,
};

const struct rv_descriptor *rv_module_entry(rv_extension_handle handle)
{
    self = handle;
    codec_bind(&codec);
    return &extension;
}
