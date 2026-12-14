/* SPDX-License-Identifier: GPL-3.0-only */
#pragma once
#include "codec.h"
#include "rv_api.h"
#include "shared_ogg.h"

enum { OPUS_FRAMES = 5760 }; /* 120 ms at 48 kHz */

/* Immutable snapshot used by decoder.start, independent of cache reads. */
struct ogg_headers {
    struct shared_ogg_info info;
    uint8_t id[30];
    uint8_t *setup;
    uint32_t setup_bytes;
};

extern rv_extension_handle ogg_self;
extern const struct codec_framer opus_framer, vorbis_framer;
extern const struct codec_decoder opus_decoder, vorbis_decoder;
int opus_pcm16(void *state, const uint8_t *chunk, uint32_t bytes, const int16_t **pcm, int *more);
