/* SPDX-License-Identifier: GPL-3.0-only */
#pragma once
#include <stdint.h>

/* One admission policy for shared music and the native FLAC extension. */
enum {
    SHARED_FLAC_RATE_MIN = 8000,
    SHARED_FLAC_RATE_MAX = 192000,
    SHARED_FLAC_BLOCK_MAX = 16384,
    SHARED_FLAC_CHANNELS_MAX = 2,
    SHARED_FLAC_FRAME_MAX = 1 << 17,
    SHARED_FLAC_TAIL_BYTES = SHARED_FLAC_FRAME_MAX,
    SHARED_FLAC_METADATA_MAX = 1024,
    SHARED_FLAC_HEADER_MAX = 16,
    SHARED_FLAC_RECOVERY_WINDOW = 4096,
    SHARED_FLAC_RECOVERY_LIMIT = 2 * SHARED_FLAC_FRAME_MAX,
    SHARED_FLAC_STREAMINFO_BYTES = 34,
};

static inline int shared_flac_supported(uint32_t rate, unsigned channels, unsigned bps,
                                         unsigned min_block, unsigned max_block, uint32_t max_frame)
{
    return rate >= SHARED_FLAC_RATE_MIN && rate <= SHARED_FLAC_RATE_MAX &&
           channels >= 1 && channels <= SHARED_FLAC_CHANNELS_MAX && bps >= 4 && bps <= 32 &&
           min_block >= 16 && min_block <= max_block && max_block <= SHARED_FLAC_BLOCK_MAX &&
           max_frame <= SHARED_FLAC_FRAME_MAX;
}

static inline uint8_t shared_flac_crc8(const uint8_t *at, uint32_t bytes)
{
    uint8_t crc = 0;
    while (bytes--) {
        crc ^= *at++;
        for (int bit = 0; bit < 8; bit++)
            crc = (uint8_t)(crc & 0x80 ? crc << 1 ^ 0x07 : crc << 1);
    }
    return crc;
}

/* RFC 9639 frame header, based on the pinned RepriseOS FLAC framer. A
 * sample number from audio data is trustworthy only after the CRC and
 * stream parameters agree. The last block may be shorter than min_block. */
static inline int shared_flac_header(const uint8_t *at, uint32_t bytes, uint32_t rate,
                                     unsigned channels, unsigned bps, unsigned min_block,
                                     unsigned max_block, uint64_t *sample, uint32_t *blocksize,
                                     uint32_t *header_bytes)
{
    static const uint16_t blocks[] = {0, 192, 576, 1152, 2304, 4608, 0, 0,
                                      256, 512, 1024, 2048, 4096, 8192, 16384, 32768};
    static const uint8_t bits[] = {0, 8, 12, 0, 16, 20, 24, 32};
    static const uint32_t rates[] = {0, 88200, 176400, 192000, 8000, 16000,
                                     22050, 24000, 32000, 44100, 48000, 96000};
    if (bytes < 6 || at[0] != 0xff || (at[1] & 0xfe) != 0xf8)
        return 0;
    unsigned code = at[2] >> 4, freq = at[2] & 15;
    unsigned assignment = at[3] >> 4, size = at[3] >> 1 & 7;
    if (!code || freq == 15 || assignment > 10 || (at[3] & 1) ||
        (assignment < 8 ? assignment + 1 : 2) != channels || (size && bits[size] != bps))
        return 0;
    unsigned i = 5;
    uint64_t number = at[4];
    if (number & 0x80) {
        if ((number & 0xc0) == 0x80 || number == 0xff)
            return 0;
        unsigned extra = 0;
        while (number & (0x40 >> extra))
            extra++;
        number &= 0x3f >> extra;
        while (extra--) {
            if (i >= bytes || (at[i] & 0xc0) != 0x80)
                return 0;
            number = number << 6 | (at[i++] & 0x3f);
        }
    }
    uint32_t block = blocks[code];
    if (code == 6 || code == 7) {
        if (i + code - 5 >= bytes)
            return 0;
        block = at[i++];
        if (code == 7)
            block = block << 8 | at[i++];
        block++;
    }
    if (freq >= 12) {
        if (i + (freq == 12 ? 1 : 2) >= bytes)
            return 0;
        uint32_t hz = at[i++];
        if (freq != 12)
            hz = hz << 8 | at[i++];
        hz *= freq == 12 ? 1000 : freq == 14 ? 10 : 1;
        if (hz != rate)
            return 0;
    } else if (freq && rates[freq] != rate) {
        return 0;
    }
    if (i >= bytes || block > max_block || shared_flac_crc8(at, i) != at[i])
        return 0;
    if (!(at[1] & 1) && min_block == max_block)
        number *= max_block;
    if (number + block >= (UINT64_C(1) << 36))
        return 0;
    *sample = number;
    *blocksize = block;
    *header_bytes = i + 1;
    return 1;
}

/* Only after a valid STREAMINFO and a broken metadata chain. Scan once,
 * keeping the CRC across windows. Require two consecutive checked headers
 * starting at sample zero and the complete first frame's CRC-16. A failed
 * read (-1) is distinct from an unsuccessful search (0). */
typedef const uint8_t *(*shared_flac_view)(void *, uint64_t, uint32_t);

static inline int shared_flac_recover(shared_flac_view view, void *context,
                                      uint64_t from, uint64_t size, uint32_t rate,
                                      unsigned channels, unsigned bps, unsigned min_block,
                                      unsigned max_block, uint32_t max_frame,
                                      uint64_t samples, uint64_t *first)
{
    uint32_t limit = size - from < SHARED_FLAC_RECOVERY_LIMIT ?
                     (uint32_t)(size - from) : SHARED_FLAC_RECOVERY_LIMIT;
    if (!max_frame)
        max_frame = SHARED_FLAC_FRAME_MAX;
    uint32_t start = 0, length = 0, header = 0;
    uint16_t crc = 0;
    uint8_t strategy = 0;
    for (uint32_t pos = 0; pos < limit;) {
        uint32_t bytes = limit - pos, starts = bytes;
        if (bytes > SHARED_FLAC_RECOVERY_WINDOW) {
            bytes = SHARED_FLAC_RECOVERY_WINDOW;
            starts = bytes - (SHARED_FLAC_HEADER_MAX - 1);
        }
        const uint8_t *p = view(context, from + pos, bytes);
        if (!p)
            return -1;
        for (uint32_t i = 0; i < starts; i++) {
            uint32_t at = pos + i, block, n;
            uint64_t sample;
            if (length && at - start > max_frame)
                length = 0;
            if (p[i] == 0xff &&
                shared_flac_header(p + i, bytes - i, rate, channels, bps, min_block,
                                   max_block, &sample, &block, &n) &&
                n + 4 <= size - from - at && (!samples || sample + block <= samples)) {
                if (!sample) {
                    start = at;
                    length = block;
                    header = n;
                    strategy = p[i + 1];
                    crc = 0;
                } else if (sample == length && p[i + 1] == strategy &&
                           at - start >= header + 4 && !crc) {
                    *first = from + start;
                    return 1;
                }
            }
            if (length) {
                crc ^= (uint16_t)p[i] << 8;
                for (unsigned bit = 0; bit < 8; bit++)
                    crc = (uint16_t)(crc & 0x8000 ? crc << 1 ^ 0x8005 : crc << 1);
            }
        }
        pos += starts;
    }
    return 0;
}
