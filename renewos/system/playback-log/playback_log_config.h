/* SPDX-License-Identifier: GPL-3.0-only */
/* The playback-log.cfg of earlier versions, read once to import its options. */
#pragma once
#include <stdint.h>
#include "columns.h"

enum { PLAYBACK_LOG_CONFIG_MAX = 1024 };

struct playback_log_config {
    /* PLAYBACK_LOG_SCROBBLER, PLAYBACK_LOG_DETAILED or both bits */
    uint8_t format, podcasts, audiobooks, column_count;
    uint8_t columns[PLAYBACK_LOG_COLUMN_COUNT];
};

void playback_log_config_parse(struct playback_log_config *config, const char *text,
                               uint32_t size);
