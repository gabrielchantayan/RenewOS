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

/* Live audiobook and audio podcast records only; same ownership as above.
 * Success with no records leaves the view zeroed and *blob NULL. */
int renew_spoken_load(rv_extension_handle self, struct rdb *db, uint8_t **blob);

/* A live slide contains this header followed by independently checked
 * thumbnail and full-size pixels. It is not a host-exported raw .565. */
struct catalog_art_key {
    uint32_t high, low, artist_crc, title_crc;
};

struct catalog_art_header {
    uint32_t magic;
    struct catalog_art_key key;
    uint32_t preceding, priority_crc, time, bytes;
    struct legacy_path {
        uint16_t volume;
        char text[258];
    } source;
    uint32_t thumb_crc, full_crc, header_crc;
};

struct catalog_art_cursor {
    uint32_t track, dir, preceding, priority_crc;
    uint8_t name, parent;
};

struct catalog_art_probe {
    uint32_t album, used;
    struct catalog_art_cursor cursor;
    uint8_t phase, checked_thumb, collision;
};

/* Position within a container, including the best non-front picture
 * found so far and the enclosing MP4 boxes needed for fallbacks. */
struct art_locator {
    uint32_t at, end, start, skip;
    uint32_t offset, length;
    uint32_t moov, moov_end, meta;
    unsigned count;
    uint8_t stage, version, escaped, unsync;
    bool direct, quicktime;
};

/* Only the UI task decodes. The file is closed between slices; buffered
 * input, bit state and the unpublished canvas belong to a single request. */
struct art_stream {
    rv_extension_handle self;
    void *file, *codec;
    uint32_t base, len, pos, buf_start, buf_len, next;
    uint32_t album, time, bytes;
    unsigned row, refills;
    uint8_t format, unsync, after_ff;
    bool seek, io_error, header_done;
    union {
        struct art_locator locator;
        uint8_t bmp[54];
    };
    /* Warm image reads borrow the otherwise idle foreground scratch.
     * Tag searches and interactive probes retain the small I/O window. */
    uint8_t *ahead;
    struct legacy_path *source;
    uint8_t buf[2048];
};

struct catalog_art_cache {
    const struct rdb *spoken;
    struct catalog_art_header jobs[ART_NP_SLOTS + 1], staging;
    uint32_t job_album[ART_NP_SLOTS + 1], published_album;
    struct art_stream stream;
    uint32_t serial[ART_NP_SLOTS];
    uint32_t dirty, invalidation, clock, database;
    struct catalog_art_probe probes[ART_QUEUE_CAP];
    rv_extension_handle session_owner;
    uint32_t *session, session_count;
    uint16_t reserved_writes;
    bool write_disabled, preparing;
    struct {
        uint32_t disk_hits, writes, warms, page_hits;
    } stats;
    struct catalog_art_page *page;
    uint32_t next_album;
    bool scanning, page_attempted;
};

/* Zero-init with the worker. Reset on library release to free the session
 * index and any suspended decoder. Navigation preserves both caches. */
void renew_catalog_art_reset(struct catalog_art_cache *cache);

/* True only for a new visible publication; cache->published_album names it. */
bool renew_catalog_art_step(rv_extension_handle self, const struct rdb *db,
                            struct art_worker *worker, struct catalog_art_cache *cache);

/* When quiet, drain one deferred slide before advancing the idle cursor. */
bool renew_catalog_art_pending(const struct catalog_art_cache *cache);
void renew_catalog_art_flush(rv_extension_handle self, struct art_worker *worker,
                             struct catalog_art_cache *cache);

/* One sequential background turn, after foreground requests and pending
 * writeback. Stops itself on completion or a read-only/full volume. */
void renew_catalog_art_scan(rv_extension_handle self, const struct rdb *db,
                            struct art_worker *worker, struct catalog_art_cache *cache);

/* One idle turn; repeat the same album only on ART_DECODE_MORE. This
 * never enqueues foreground requests or evicts the displayed working set. */
enum art_decode_result renew_catalog_art_warm(rv_extension_handle self, const struct rdb *db,
                                              struct art_worker *worker,
                                              struct catalog_art_cache *cache,
                                              uint32_t album_id);
