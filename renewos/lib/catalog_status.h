/* SPDX-License-Identifier: GPL-3.0-only */
#pragma once

#include <stdbool.h>
#include <stdint.h>

#define CATALOG_MAX_TRACKS UINT16_MAX
/* Applies to snapshots and the optional seed, not an in-memory live build. */
#define CATALOG_MAX_BYTES (16u * 1024u * 1024u)

enum catalog_failure {
    CATALOG_OK,
    CATALOG_UNAVAILABLE,
    CATALOG_TRACK_LIMIT,
    CATALOG_SIZE_LIMIT,
    CATALOG_NO_MEMORY,
    CATALOG_INVALID_SOURCE,
    CATALOG_INVALID_DB,
};

struct catalog_status {
    /* A seed fallback keeps the live failure visible, even on load success. */
    enum catalog_failure failure;
    enum catalog_failure seed_failure;
    uint32_t tracks, shared_songs, fingerprint_us, build_us;
    bool cache_hit, seed_fallback, oversized;
};

/* UI task. Replaced on each renew_catalog_load, including failures. */
const struct catalog_status *renew_catalog_status(void);
