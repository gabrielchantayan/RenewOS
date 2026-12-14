/* SPDX-License-Identifier: GPL-3.0-only */
/* Host file and memory services, feeding the extension's actual callbacks
 * with fragmented cache reads and the pinned SDK's PCM conversion. */
#include "../ogg_audio.h"
#include "decode.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

rv_extension_handle ogg_self;
struct codec_stream {
    FILE *fp;
    uint64_t size;
};

void *rv_alloc(rv_extension_handle self, uint32_t bytes)
{
    (void)self;
    return calloc(1, bytes);
}

void rv_free(rv_extension_handle self, void *p)
{
    (void)self;
    free(p);
}

uint32_t codec_read(struct codec_stream *s, uint64_t at, void *buffer, uint32_t bytes)
{
    return fseek(s->fp, (long)at, SEEK_SET) ? 0 : (uint32_t)fread(buffer, 1, bytes, s->fp);
}

uint64_t codec_file_size(struct codec_stream *s)
{
    return s->size;
}

static int play(struct codec_stream *file, int opus, uint32_t milliseconds)
{
    const struct codec_framer *r = opus ? &opus_framer : &vorbis_framer;
    const struct codec_decoder *d = opus ? &opus_decoder : &vorbis_decoder;
    void *input = NULL, *decoder = NULL;
    struct codec_format f;
    int result = 1;
    if (r->open(file, &f, &input) != CODEC_OPEN_STARTED || d->start(&decoder, &f, input))
        goto done;
    uint64_t target = (uint64_t)milliseconds * f.rate / 1000, at, pos;
    if (target >= f.frames || r->seek(input, target > f.preroll ? target - f.preroll : 0, &at, &pos))
        goto done;
    d->reset(decoder, pos);
    static uint8_t cache[MediaStream_BlockBytes];
    static int16_t output[OPUS_FRAMES * CODEC_PLANES];
    uint32_t begin = 0, end = 0;
    while (pos < f.frames) {
        struct codec_chunk c = {0};
        int found = r->next(input, cache + begin, end - begin, at, &c);
        if (found < 0)
            goto done;
        if (!found) {
            if (sizeof cache - end < 769) {
                memmove(cache, cache + begin, end - begin);
                end -= begin;
                begin = 0;
            }
            uint32_t n = sizeof cache - end < 769 ? (uint32_t)sizeof cache - end : 769;
            n = codec_read(file, at + end - begin, cache + end, n);
            if (!n)
                goto done;
            end += n;
            continue;
        }
        const uint8_t *packet = cache + begin + c.start;
        int frames, more = 0;
        const int16_t *pcm = output;
        if (opus) {
            frames = opus_pcm16(decoder, packet, c.bytes, &pcm, &more);
        } else {
            int32_t *planes[2];
            frames = d->decode(decoder, packet, c.bytes, planes, &more);
            if (frames > 0)
                decoder_convert(output, planes, 0, frames, f.channels, f.depth - 16, NULL);
        }
        if (frames < 0 || more)
            goto done;
        begin += c.consumed;
        at += c.consumed;
        uint64_t next = pos + frames < f.frames ? pos + frames : f.frames;
        uint64_t first = target > pos ? target : pos;
        if (first < next && fwrite(pcm + (first - pos) * f.channels, f.channels * 2,
                                   next - first, stdout) != next - first)
            goto done;
        pos = next;
    }
    result = 0;
done:
    if (decoder)
        d->stop(decoder);
    if (input)
        r->close(input);
    return result;
}

int main(int argc, char **argv)
{
    if (argc != 4)
        return 2;
    struct codec_stream stream = {.fp = fopen(argv[2], "rb")};
    if (!stream.fp || fseek(stream.fp, 0, SEEK_END))
        return 2;
    stream.size = ftell(stream.fp);
    int result = play(&stream, !strcmp(argv[1], "opus"), strtoul(argv[3], NULL, 10));
    fclose(stream.fp);
    return result;
}
