/* SPDX-License-Identifier: GPL-3.0-only */
#pragma once

#include "osos-2.0.5.h"

static inline int spoken_kind(unsigned kind)
{
    return (kind & (MediaKind_Audiobook | MediaKind_Podcast)) != 0;
}

int audio_spoken_stream(unsigned id);
void rate_open(void);
void rate_close(void);
uint32_t rate_track(struct MediaTrack *track, const void *next);
int rate_write(void *queue, unsigned stream, const int16_t *pcm, uint32_t frames,
               const void *next, uint32_t reserved, uint32_t position);

#define SPOKEN_RATE_HOOKS \
    RV_HOOK_FILTER(RV_SITE_MediaTrack_ApplyAudiobookSpeed_entry, rate_track), \
    RV_HOOK_REPLACE(RV_SITE_AudioOutputQueue_Write_call, rate_write)
