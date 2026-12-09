/* SPDX-License-Identifier: GPL-3.0-only */
#pragma once
#include <stdint.h>

struct osos_path;

enum shared_audio_format { SHARED_MP3, SHARED_FLAC, SHARED_AAC, SHARED_ALAC };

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
 * and close it. Return 0 for unreadable, malformed or unsupported audio. */
int rvx_shared_track_read(const struct osos_path *path, unsigned extension, int allow_flac,
                          struct shared_track *track);
