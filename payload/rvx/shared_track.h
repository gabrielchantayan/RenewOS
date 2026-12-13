/* SPDX-License-Identifier: GPL-3.0-only */
#pragma once
#include <stdint.h>
#include "shared_path.h"

struct osos_path;

enum shared_audio_format { SHARED_MP3, SHARED_FLAC, SHARED_AAC, SHARED_ALAC };

/* Both AAC and ALAC are parsed from the same M4A container. */
static inline int shared_audio_type(const char *ext, unsigned len, int allow_flac)
{
    if (len == 3 && shared_ascii_lower(ext[0]) == 'm') {
        if (shared_ascii_lower(ext[1]) == 'p' && ext[2] == '3')
            return SHARED_MP3;
        if (ext[1] == '4' && shared_ascii_lower(ext[2]) == 'a')
            return SHARED_AAC;
    }
    if (allow_flac && len == 4 && shared_ascii_lower(ext[0]) == 'f' &&
        shared_ascii_lower(ext[1]) == 'l' && shared_ascii_lower(ext[2]) == 'a' &&
        shared_ascii_lower(ext[3]) == 'c')
        return SHARED_FLAC;
    return -1;
}

/* Maximum bytes retained per text field, including the final NUL. */
#define SHARED_TAG_BYTES 256
struct shared_track {
    uint32_t size, duration_ms, sample_rate;
    uint16_t track, tracks, disc, discs, year;
    enum shared_audio_format format;
    char title[SHARED_TAG_BYTES], album[SHARED_TAG_BYTES], artist[SHARED_TAG_BYTES];
    char album_artist[SHARED_TAG_BYTES], genre[SHARED_TAG_BYTES];
};

/* Open the original on volume 0, read only metadata and format headers,
 * and close it. Return 1 for valid audio, 0 for malformed or unsupported
 * content, -1 for a storage error (do not publish an incomplete index). */
int rvx_shared_track_read(const struct osos_path *path, unsigned extension, int allow_flac,
                          struct shared_track *track);
