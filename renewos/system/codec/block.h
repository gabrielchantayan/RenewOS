/* SPDX-License-Identifier: GPL-3.0-only */

#ifndef CODEC_BLOCK_H
#define CODEC_BLOCK_H
#include "codec.h"

/* What block_fill reads and frames: the file through `read`, from
 * `position` on, cut into chunks by the framer. `frame` is the frame the
 * chunk at `position` starts at, kept across blocks for the trailer of a
 * block that ends up empty. `first` makes the next block short, for a fast
 * start after open or a seek: it reads `first_bytes` at most. */
struct block_input {
    uint32_t (*read)(void *context, uint64_t offset, void *buffer, uint32_t bytes);
    void *context;
    uint64_t size;
    uint64_t position;
    uint64_t frame;
    const struct codec_framer *framer;
    void *state;
    uint32_t rate;
    uint32_t first_bytes;
    uint8_t first;
};

/* Fills a stream block as Apple's parsers do: the file's bytes from the
 * block start, one descriptor per chunk the framer finds and the trailer at
 * the block end. Bytes after the last whole chunk stay unread and come again
 * in the next block. Returns a MediaParserResult: Ok, Ended once the file is
 * framed to its end, Stopped when *stop asks, Failed on a read error or a
 * framer error. */
int block_fill(struct block_input *in, uint8_t *block, uint32_t bytes,
               const volatile uint8_t *stop);
/* One block of `frames` frames of 16-bit stereo silence at `rate`, in one
 * chunk, for the placeholder of a refused file. */
void block_fill_silence(uint8_t *block, uint32_t bytes, uint32_t frames, uint32_t rate);

#endif
