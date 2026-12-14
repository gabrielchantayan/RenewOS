/* SPDX-License-Identifier: GPL-3.0-only */

/* The block layout Apple's parsers write and the stream cache reads. Data
 * fills the block from its start. The MediaBlockTrailer words sit below
 * end = bytes & ~3, the ms length lowest, and the MediaChunkDescriptor
 * entries run downward from MediaBlockTrailer_FirstDescriptor. The stream
 * accepts a chunk only while its start ms is at most the block's start ms
 * plus the whole ms of its length, so the length is rounded up.
 *
 * File bytes are read in groups of WAVParser_ReadGroupBytes and framed as
 * they arrive. A chunk that runs past the bytes read waits for the next
 * group; one that runs past the block stays for the next block, which reads
 * it again from the file, as MP3Parser_IndexFrames leaves a frame that fails
 * MP3Parser_FrameFits. The first block of a stream, and the first after a
 * seek, is short for a quick start, as Apple's MP3 and MP4 parsers cap theirs
 * at MP3Parser_FirstBlockBytes; the caller sizes it so that it holds about a
 * second of audio, which covers the read of the blocks after it. */

#include "block.h"
#include "osos-2.0.5.h"
#include "rv_libc.h"

static void put(uint8_t *block, uint32_t at, uint32_t value)
{
    *(uint32_t *)(void *)(block + at) = value;
}

/* Milliseconds of `frame` at `rate`, truncated, as WAVParser_BytesToMs. */
static uint32_t block_ms(uint32_t rate, uint64_t frame)
{
    return (uint32_t)(frame * 1000 / rate);
}

static uint32_t ms_up(uint32_t rate, uint64_t frames)
{
    return (uint32_t)((frames * 1000 + rate - 1) / rate);
}

int block_fill(struct block_input *in, uint8_t *block, uint32_t bytes,
               const volatile uint8_t *stop)
{
    uint32_t end = bytes & ~3u;
    uint8_t *descriptor = block + end - MediaBlockTrailer_FirstDescriptor;
    uint32_t count = 0, loaded = 0, framed = 0;
    uint64_t first_frame = in->frame, last_frame = in->frame;
    int ended = 0, full = 0;

    put(block, end - MediaBlockTrailer_ZeroWord, 0);
    put(block, end - MediaBlockTrailer_ChunkCount, 0);
    put(block, end - MediaBlockTrailer_StartMs, block_ms(in->rate, in->frame));
    put(block, end - MediaBlockTrailer_LengthMs, 0);
    if (*stop == MediaStream_StopRequested)
        return MediaParserResult_Stopped;

    while (!ended && !full) {
        /* The next group of file bytes, as far as the descriptors leave room. */
        uint32_t room = (uint32_t)(descriptor - (block + loaded));
        uint64_t left = in->position + loaded < in->size ? in->size - in->position - loaded : 0;
        uint32_t take = WAVParser_ReadGroupBytes;
        /* The short block stops at the cap once it holds a chunk. */
        if (in->first && count && loaded + take > in->first_bytes)
            take = loaded < in->first_bytes ? in->first_bytes - loaded : 0;
        if (room <= MediaChunkDescriptor_bytes)
            take = 0;
        else if (take > room - MediaChunkDescriptor_bytes)
            take = room - MediaChunkDescriptor_bytes;
        if (take > left)
            take = (uint32_t)left;
        if (take) {
            uint32_t got = in->read(in->context, in->position + loaded, block + loaded, take);
            if (got != take)
                return MediaParserResult_Failed;
            loaded += got;
        }
        /* Frame what has arrived. */
        for (;;) {
            struct codec_chunk chunk = {0};
            int found = in->framer->next(in->state, block + framed, loaded - framed,
                                         in->position + framed, &chunk);
            if (found < 0)
                return MediaParserResult_Failed;
            if (!found) {
                framed += chunk.consumed;
                if (chunk.consumed)
                    continue;
                /* A chunk needs more bytes: another group, unless the file or
                 * the block is out of room. */
                if (in->position + loaded >= in->size) {
                    framed = loaded;
                    ended = 1;
                } else if (!take || (in->first && count && loaded >= in->first_bytes)) {
                    full = 1;
                }
                break;
            }
            put(descriptor, MediaChunkDescriptor_data,
                (uint32_t)(uintptr_t)(block + framed + chunk.start));
            put(descriptor, MediaChunkDescriptor_data_bytes, chunk.bytes);
            put(descriptor, MediaChunkDescriptor_start_ms, block_ms(in->rate, chunk.frame));
            descriptor -= MediaChunkDescriptor_bytes;
            if (!count)
                first_frame = chunk.frame;
            last_frame = chunk.frame + chunk.frames;
            in->frame = last_frame;
            count++;
            framed += chunk.consumed;
            if (*stop == MediaStream_StopRequested)
                return MediaParserResult_Stopped;
            if ((uint32_t)(descriptor - (block + loaded)) <= MediaChunkDescriptor_bytes) {
                full = 1;
                break;
            }
        }
        if (!take && !ended)
            full = 1;
    }
    if (!count && !ended)
        return MediaParserResult_Failed; /* a chunk larger than a block */
    in->position += framed;
    in->first = 0;
    put(block, end - MediaBlockTrailer_ChunkCount, count);
    put(block, end - MediaBlockTrailer_StartMs, block_ms(in->rate, first_frame));
    put(block, end - MediaBlockTrailer_LengthMs,
        ms_up(in->rate, last_frame > first_frame ? last_frame - first_frame : 0));
    return ended ? MediaParserResult_Ended : MediaParserResult_Ok;
}

void block_fill_silence(uint8_t *block, uint32_t bytes, uint32_t frames, uint32_t rate)
{
    uint32_t end = bytes & ~3u, data = frames * 4;
    uint8_t *descriptor = block + end - MediaBlockTrailer_FirstDescriptor;
    memset(block, 0, data);
    put(descriptor, MediaChunkDescriptor_data, (uint32_t)(uintptr_t)block);
    put(descriptor, MediaChunkDescriptor_data_bytes, data);
    put(descriptor, MediaChunkDescriptor_start_ms, 0);
    put(block, end - MediaBlockTrailer_ZeroWord, 0);
    put(block, end - MediaBlockTrailer_ChunkCount, 1);
    put(block, end - MediaBlockTrailer_StartMs, 0);
    put(block, end - MediaBlockTrailer_LengthMs, ms_up(rate, frames));
}
