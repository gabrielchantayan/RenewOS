/* SPDX-License-Identifier: GPL-3.0-only */
#pragma once
#include <stdint.h>
#include "shared_path.h"

struct osos_path;

enum shared_audio_format {
    SHARED_MP3, SHARED_FLAC, SHARED_AAC, SHARED_ALAC, SHARED_VORBIS, SHARED_OPUS,
    SHARED_FORMAT_COUNT
};
enum { SHARED_ALLOW_FLAC = 1, SHARED_ALLOW_OGG = 2 };

/* Extensions select the container, not necessarily the encoded format. */
static inline int shared_audio_type(const char *ext, unsigned len, int codecs)
{
    if (len == 3 && shared_ascii_lower(ext[0]) == 'm') {
        if (shared_ascii_lower(ext[1]) == 'p' && ext[2] == '3')
            return SHARED_MP3;
        if ((ext[1] == '4' && (shared_ascii_lower(ext[2]) == 'a' ||
                               shared_ascii_lower(ext[2]) == 'b')) ||
            (shared_ascii_lower(ext[1]) == 'p' && ext[2] == '4'))
            return SHARED_AAC;
    }
    if ((codecs & SHARED_ALLOW_FLAC) && len == 4 && shared_ascii_lower(ext[0]) == 'f' &&
        shared_ascii_lower(ext[1]) == 'l' && shared_ascii_lower(ext[2]) == 'a' &&
        shared_ascii_lower(ext[3]) == 'c')
        return SHARED_FLAC;
    if ((codecs & SHARED_ALLOW_OGG) && len >= 3 && shared_ascii_lower(ext[0]) == 'o') {
        if (len == 3 && shared_ascii_lower(ext[1]) == 'g' &&
            (shared_ascii_lower(ext[2]) == 'g' || shared_ascii_lower(ext[2]) == 'a'))
            return SHARED_VORBIS;
        if (len == 4 && shared_ascii_lower(ext[1]) == 'p' &&
            shared_ascii_lower(ext[2]) == 'u' && shared_ascii_lower(ext[3]) == 's')
            return SHARED_OPUS;
    }
    return -1;
}

static inline int shared_audio_matches(int type, enum shared_audio_format format)
{
    return type == (int)format || (type == SHARED_AAC && format == SHARED_ALAC) ||
           ((type == SHARED_VORBIS || type == SHARED_OPUS) &&
            (format == SHARED_VORBIS || format == SHARED_OPUS));
}

/* Maximum bytes retained per text field, including the final NUL. */
#define SHARED_TAG_BYTES 256
struct shared_track {
    uint64_t sample_count;
    uint32_t size, duration_ms, sample_rate;
    uint16_t track, tracks, disc, discs, year;
    uint16_t pregap, postgap;
    uint8_t compilation, month, day;
    enum shared_audio_format format;
    char title[SHARED_TAG_BYTES], album[SHARED_TAG_BYTES], artist[SHARED_TAG_BYTES];
    char album_artist[SHARED_TAG_BYTES], genre[SHARED_TAG_BYTES];
};

/* OSOS stores file dates as unsigned seconds since 1904-01-01. Keep the
 * calendar date as written, not a time-zone-shifted instant. Zero is absent. */
static inline uint32_t shared_published(unsigned year, unsigned month, unsigned day)
{
    static const uint16_t before[] = {0,31,59,90,120,151,181,212,243,273,304,334,365};
    if (year < 1904 || year > 2040 || !month || month > 12 || !day)
        return 0;
    unsigned leap = !(year % 4); /* only century in this range is 2000 */
    unsigned days_in_month = before[month] - before[month - 1] + (month == 2 && leap);
    if (day > days_in_month)
        return 0;
    unsigned y = year - 1904;
    unsigned days = 365 * y + (y + 3) / 4 + before[month - 1] + (month > 2 && leap) + day - 1;
    return days <= UINT32_MAX / 86400 ? days * 86400 : 0;
}

/* Open the original on volume 0, read only metadata and format headers,
 * and close it. Return 1 for valid audio, 0 for malformed or unsupported
 * content, -1 for a storage error (do not publish an incomplete index). */
int rvx_shared_track_read(const struct osos_path *path, unsigned extension, int codecs,
                          struct shared_track *track);
