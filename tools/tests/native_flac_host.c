/* SPDX-License-Identifier: GPL-3.0-only */
#include <assert.h>
#include <stdlib.h>
#include <string.h>
#include "decode.h"
#include "flac.h"
#include "stream.c"

/* A file consisting of variable-block FLAC frames, alternately constant and
 * verbatim. Record their offsets independently of the framer under test. */
enum { COUNT = 97, TABLE = 46, AUDIO = TABLE + 4 * 18 };
static uint8_t image[512 * 1024];
static uint32_t offsets[COUNT + 1], samples[COUNT + 1];
static uint32_t reads, fetched, short_read, cursor, seeks, seek_error;

static void put_be(uint8_t *dest, unsigned bytes, uint64_t value)
{
    while (bytes) {
        dest[--bytes] = (uint8_t)value;
        value >>= 8;
    }
}

static void point(unsigned index, unsigned frame)
{
    uint8_t *p = image + TABLE + 18 * index;
    put_be(p, 8, samples[frame]);
    put_be(p + 8, 8, offsets[frame] - AUDIO);
    put_be(p + 16, 2, samples[frame + 1] - samples[frame]);
}

static void make_stream(void)
{
    memcpy(image, "fLaC", 4);
    image[7] = 34;
    put_be(image + 8, 2, 16);
    put_be(image + 10, 2, 4096);
    image[42] = 0x83;
    image[45] = 4 * 18;
    offsets[0] = AUDIO;
    unsigned longest = 0;
    for (unsigned n = 0; n < COUNT; n++) {
        uint8_t *p = image + offsets[n];
        unsigned count = n == COUNT - 1 ? 3 : 4096 - n % 5;
        uint32_t sample = samples[n];
        memcpy(p, "\xff\xf9\x70\x08", 4);
        unsigned i = 4;
        if (!sample) {
            p[i++] = 0;
        } else {
            unsigned extra = sample < 65536 ? 2 : 3;
            p[i++] = (uint8_t)((extra == 2 ? 0xe0 : 0xf0) | (sample >> (6 * extra)));
            while (extra)
                p[i++] = 0x80 | ((sample >> (6 * --extra)) & 63);
        }
        put_be(p + i, 2, count - 1);
        i += 2;
        p[i] = shared_flac_crc8(p, i);
        i++;
        int constant = n % 2 == 0;
        p[i++] = constant ? 0 : 2;
        for (unsigned j = 0; j < (constant ? 1 : count); j++, i += 2)
            put_be(p + i, 2, (sample + j) * 331u);
        put_be(p + i, 2, flac_crc16(p, i));
        i += 2;
        offsets[n + 1] = offsets[n] + i;
        samples[n + 1] = sample + count;
        if (i > longest)
            longest = i;
    }
    put_be(image + 15, 3, longest);
    put_be(image + 18, 8, (UINT64_C(44100) << 44) | (UINT64_C(15) << 36) | samples[COUNT]);
    point(0, 0);
    point(1, 35);
    point(2, 85);
    memset(image + TABLE + 54, 0xff, 18);
}

/* Sparse regions after the real audio let us exercise disk-sized broken
 * ranges without materializing them or running an unbounded seek. */
static uint32_t read_file(void *ctx, uint64_t at, void *buffer, uint32_t bytes)
{
    (void)ctx;
    fetched += bytes;
    assert(fetched <= 2 * 1024 * 1024);
    if (++reads == short_read)
        return bytes - 1;
    if (at >= sizeof image)
        memset(buffer, 0, bytes);
    else {
        assert(at + bytes <= sizeof image);
        memcpy(buffer, image + at, bytes);
    }
    return bytes;
}

static void check_seek(struct flac *f, unsigned n)
{
    uint64_t at, start;
    fetched = reads = 0;
    assert(!flac_seek(f, samples[n + 1] - 1, &at, &start));
    assert(at == offsets[n] && start == samples[n]);
}

static void seeking(void)
{
    struct flac_io io = {read_file, NULL, offsets[COUNT]};
    struct flac f;
    short_read = 1;
    assert(flac_open(&f, &io) == FLAC_IO_ERROR);
    short_read = 0;
    assert(!flac_open(&f, &io));
    for (unsigned n = 0; n < COUNT; ++n)
        check_seek(&f, n);
    uint64_t at = 77, start = 88;
    short_read = reads + 1;
    assert(flac_seek(&f, samples[35], &at, &start) == FLAC_IO_ERROR);
    assert(at == 77 && start == 88);
    short_read = 0;
    /* A wrapped offset, decreasing offset, and a plausible but false hit. */
    put_be(image + TABLE + 18 + 8, 8, UINT64_MAX - 1);
    check_seek(&f, 35);
    point(1, 35);
    put_be(image + TABLE + 18 + 8, 8, offsets[86] - AUDIO);
    check_seek(&f, 40);
    put_be(image + TABLE + 18 + 8, 8, offsets[34] - AUDIO);
    check_seek(&f, 35);
    f.info.seekpoints = 0;
    for (unsigned n = 0; n < COUNT; ++n)
        check_seek(&f, n);
    /* Probe in trailing metadata longer than several compressed frames. */
    f.io.size += 24000;
    check_seek(&f, COUNT - 2);
    check_seek(&f, COUNT - 1);
    f.io.size = io.size;
    f.info.max_framesize = 0;
    for (unsigned n = 0; n < COUNT; n += 5)
        check_seek(&f, n);
    f.io.size = 128u << 20;
    reads = fetched = 0;
    assert(flac_seek(&f, samples[COUNT] / 2, &at, &start) == FLAC_UNPLAYABLE);
    assert(at == 77 && start == 88 && reads <= 34 && fetched < 135168);
    short_read = reads + 2;
    assert(flac_seek(&f, samples[COUNT] / 2, &at, &start) == FLAC_IO_ERROR);
    assert(at == 77 && start == 88);
    short_read = 0;
    image[21] &= 0xf0;
    memset(image + 22, 0, 4);
    fetched = reads = 0;
    assert(!flac_open(&f, &io) && f.info.samples == samples[COUNT] && fetched < 135168);
    short_read = reads + 9; /* after several valid headers in the tail */
    assert(flac_open(&f, &io) == FLAC_IO_ERROR);
    short_read = 0;
    io.size = 128u << 20;
    assert(flac_open(&f, &io) == FLAC_UNPLAYABLE);
    make_stream();

    /* The table's type is damaged. Only a checked frame pair may replace
     * the metadata chain; seeking must then use the real audio offset. */
    io.size = offsets[COUNT];
    image[42] = 0;
    reads = fetched = 0;
    assert(!flac_open(&f, &io) && f.info.first_frame == AUDIO);
    check_seek(&f, 0);
    check_seek(&f, COUNT - 1);
    image[offsets[1] - 1] ^= 1;
    reads = fetched = 0;
    assert(flac_open(&f, &io) == FLAC_UNPLAYABLE);
    assert(fetched <= SHARED_FLAC_RECOVERY_LIMIT + 2048);
    short_read = reads + 5;
    assert(flac_open(&f, &io) == FLAC_IO_ERROR);
    short_read = 0;
    make_stream();
}

int MediaFile_Seek(void *file, uint32_t unused, int64_t at, uint32_t origin)
{
    assert(file && !unused && origin == FileSeek_Start && at >= 0 && at <= offsets[COUNT]);
    seeks++;
    if (seek_error)
        return 3;
    cursor = at;
    return 0;
}

uint32_t MediaFile_Read(void *file, void *buffer, uint32_t bytes, uint32_t mode)
{
    assert(file && mode == MediaFileRead_Raw && cursor + bytes <= offsets[COUNT]);
    uint32_t got = read_file(file, cursor, buffer, bytes);
    cursor += got;
    return got;
}

static int next_frame(void *state, uint8_t *data, uint32_t bytes, uint64_t at, struct codec_chunk *out)
{
    return flac_next(state, data, bytes, at, out);
}

static void sequential(void)
{
    struct codec_stream s = {.cursor = UINT64_MAX};
    s.input.size = offsets[COUNT];
    reads = seeks = fetched = 0;
    uint8_t header[24];
    assert(codec_read(&s, 4090, header, sizeof header) == sizeof header);
    assert(!memcmp(header, image + 4090, sizeof header) && seeks == 1 && reads == 2);
    assert(read_raw(&s, 8192, header, sizeof header) == sizeof header && seeks == 1);
    assert(codec_read(&s, 4100, header, sizeof header) == sizeof header && reads == 3);
    seek_error = 1;
    assert(!read_raw(&s, 90, header, sizeof header));
    seek_error = 0;
    assert(read_raw(&s, 8216, header, sizeof header) == sizeof header && seeks == 3);
    short_read = reads + 1;
    assert(!codec_read(&s, 15, header, sizeof header));
    assert(codec_read(&s, 15, header, sizeof header) == sizeof header);
    assert(!memcmp(header, image + 15, sizeof header) && seeks == 5);
    short_read = 0;

    static const struct codec_framer framer = {.next = next_frame};
    struct flac f;
    struct flac_io io = {read_file, NULL, offsets[COUNT]};
    assert(!flac_open(&f, &io));
    s.input = (struct block_input){.read = read_raw, .context = &s, .size = io.size,
                                   .position = AUDIO, .framer = &framer, .state = &f, .rate = 44100};
    static uint32_t words[40000];
    uint8_t *block = (uint8_t *)words;
    unsigned n = 0;
    uint8_t stop = 0;
    while (n < COUNT) {
        unsigned before = seeks;
        int result = block_fill(&s.input, block, sizeof words, &stop);
        assert(seeks == before + 1); /* initial position or a split-frame reread */
        uint8_t *end = block + sizeof words;
        uint32_t count = *(uint32_t *)(end - MediaBlockTrailer_ChunkCount);
        assert(count && count <= COUNT - n);
        uint8_t *d = end - MediaBlockTrailer_FirstDescriptor;
        for (unsigned j = 0; j < count; ++j, d -= MediaChunkDescriptor_bytes) {
            unsigned i = n + j;
            assert(*(uint32_t *)(d + MediaChunkDescriptor_data) ==
                   (uint32_t)(uintptr_t)(block + (offsets[i] - offsets[n])));
            assert(*(uint32_t *)(d + MediaChunkDescriptor_data_bytes) == offsets[i + 1] - offsets[i]);
            assert(*(uint32_t *)(d + MediaChunkDescriptor_start_ms) == samples[i] * 1000u / 44100);
        }
        assert(!memcmp(block, image + offsets[n], offsets[n + count] - offsets[n]));
        n += count;
        assert(s.input.position == offsets[n] && s.input.frame == samples[n]);
        assert(result == (n == COUNT ? MediaParserResult_Ended : MediaParserResult_Ok));
    }
}

static void *allocate(void *ctx, uint32_t bytes)
{
    *(uint32_t *)ctx += bytes;
    return calloc(1, bytes);
}

static void high_rate_stereo(void)
{
    /* Explicit 192 kHz, 24-bit stereo and a 4608-sample block. */
    uint8_t frame[] = {0xff, 0xf8, 0x53, 0x1c, 0, 0, 0, 0x40, 0, 0, 0, 0xc0, 0, 0, 0, 0};
    frame[5] = shared_flac_crc8(frame, 5);
    put_be(frame + sizeof frame - 2, 2, flac_crc16(frame, sizeof frame - 2));
    struct flac_info info = {.min_blocksize = 4608, .max_blocksize = 4608, .channels = 2,
                             .rate = 192000, .bps = 24};
    struct flac_decoder d;
    uint32_t allocated = 0;
    assert(!flac_decoder_init(&d, &info, allocate, &allocated));
    int32_t *planes[2];
    assert(flac_decode(&d, frame, sizeof frame, planes) == 4608);
    for (unsigned i = 0; i < 4608; ++i)
        assert(planes[0][i] == (1 << 27) && planes[1][i] == -(1 << 27));
    free(planes[0]);
    free(planes[1]);
}

static void mono_and_side(void)
{
    /* Constant samples at the negative rail, including a ten-byte frame
     * and depths both above and below the decoder's internal precision. */
    for (unsigned bits = 4; bits <= 32; ++bits) {
        struct flac_info info = {.min_blocksize = 192, .max_blocksize = 4096, .channels = 1,
                                 .rate = 44100, .bps = bits};
        struct flac_decoder d;
        uint32_t allocated = 0;
        assert(!flac_decoder_init(&d, &info, allocate, &allocated));
        assert(allocated == 4096 * 4);
        uint8_t frame[16] = {0xff, 0xf8, 0x10, 0, 0, 0, 0, 0x80};
        frame[5] = shared_flac_crc8(frame, 5);
        unsigned bytes = 9 + (bits + 7) / 8;
        put_be(frame + bytes - 2, 2, flac_crc16(frame, bytes - 2));
        int32_t *plane[1];
        assert(flac_decode(&d, frame, bytes, plane) == 192);
        for (unsigned i = 0; i < 192; i++)
            assert(plane[0][i] == -(1 << 28));
        frame[bytes - 1] ^= 1;
        assert(flac_decode(&d, frame, bytes, plane) == 192);
        for (unsigned i = 0; i < 192; i++)
            assert(!plane[0][i]);
        free(plane[0]);
    }
    struct flac_info info = {.min_blocksize = 192, .max_blocksize = 192, .channels = 2,
                             .rate = 44100, .bps = 32};
    struct flac_decoder d;
    uint32_t allocated = 0;
    assert(!flac_decoder_init(&d, &info, allocate, &allocated));
    /* Mid = -1, 33-bit side = -4294967295, right = INT32_MAX. */
    uint8_t frame[] = {0xff, 0xf8, 0x10, 0xa0, 0, 0, 0, 255, 255, 255, 255,
                       0, 0x80, 0, 0, 0, 0x80, 0, 0};
    frame[5] = shared_flac_crc8(frame, 5);
    put_be(frame + sizeof frame - 2, 2, flac_crc16(frame, sizeof frame - 2));
    int32_t *planes[2];
    assert(flac_decode(&d, frame, sizeof frame, planes) == 192);
    for (unsigned i = 0; i < 192; ++i)
        assert(planes[0][i] == -(1 << 28) && planes[1][i] == (1 << 28) - 1);
    free(planes[0]);
    free(planes[1]);
    free(d.context.side);
}

void test_pcm(const uint8_t *data, const uint32_t *offsets, const uint32_t *samples);

int main(void)
{
    make_stream();
    seeking();
    sequential();
    mono_and_side();
    high_rate_stereo();
    test_pcm(image, offsets, samples);
    return 0;
}
