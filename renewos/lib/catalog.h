/* SPDX-License-Identifier: GPL-3.0-only */
#pragma once

#include "art_worker.h"
#include "renew_db.h"
#include "rv_api.h"

/* UI task, after the native music load. Only *blob is owned by the caller;
 * release it with rv_free(self, *blob) after all DB views have been dropped.
 * shared_bytes counts live audio not already included in Apple capacity. */
int renew_catalog_load(rv_extension_handle self, struct rdb *db, uint8_t **blob,
                       uint64_t *shared_bytes);

/* A live slide contains this header followed by independently checked
 * thumbnail and full-size pixels. It is not a host-exported raw .565. */
struct catalog_art_header {
    uint32_t magic, database, album, time, bytes;
    struct legacy_path {
        uint16_t volume;
        char text[258];
    } source;
    uint32_t thumb_crc, full_crc, header_crc;
};

struct catalog_art_probe {
    uint32_t album, used, track, dir;
    uint8_t name, parent, phase, checked_thumb;
};

/* One job per full-size LRU slot plus the independent idle staging slot.
 * No file handles, pixel pointers or decoder allocations survive a turn. */
struct catalog_art_cache {
    struct catalog_art_header jobs[ART_NP_SLOTS + 1], staging;
    uint32_t serial[ART_NP_SLOTS];
    uint32_t dirty, invalidation, clock, database;
    struct catalog_art_probe probes[ART_QUEUE_CAP];
    bool write_disabled;
    struct {
        uint32_t disk_hits, writes, warms;
    } stats;
};

/* Zero-init with the worker, reset only when dropping the mounted library.
 * Wheel generations cancel requests, not completed work or source scans. */
void renew_catalog_art_reset(struct catalog_art_cache *cache);

/* Perform one requested turn. True only for newly published visible art. */
bool renew_catalog_art_step(rv_extension_handle self, const struct rdb *db,
                            struct art_worker *worker, struct catalog_art_cache *cache);

/* When quiet, drain one deferred slide before advancing the idle cursor. */
bool renew_catalog_art_pending(const struct catalog_art_cache *cache);
void renew_catalog_art_flush(rv_extension_handle self, struct art_worker *worker,
                             struct catalog_art_cache *cache);

/* One idle turn; repeat the same album only on ART_DECODE_MORE. This
 * never enqueues foreground requests or evicts the displayed working set. */
enum art_decode_result renew_catalog_art_warm(rv_extension_handle self, const struct rdb *db,
                                              struct art_worker *worker,
                                              struct catalog_art_cache *cache,
                                              uint32_t album_id);
