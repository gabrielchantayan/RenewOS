/* SPDX-License-Identifier: GPL-3.0-only */
#ifndef ART_WORKER_H
#define ART_WORKER_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/*
 * RenewOS Non-Blocking Artwork Worker & Fixed Static RGB565 LRU Caches
 *
 * - Zero dynamic allocation: all pixel caches, negative cache, and request
 *   queue live inside `struct art_worker` (place in static/BSS storage).
 * - Generation counters immediately drop stale scroll requests during fast
 *   click-wheel scrolling.
 * - Fixed caches:
 *     * 128x128 RGB565 Now Playing LRU cache (ART_NP_SLOTS)
 *     * 40x40   RGB565 Albums thumbnail LRU cache (24 slots)
 *     * Negative cache (64 slots) to avoid re-probing untagged albums
 * - Cooperative stepping: art_worker_step() decodes at most one fresh
 *   request per invocation (prioritizing Now Playing over thumbnails) and
 *   invokes the optional `on_ready` callback.
 */

#define ART_THUMB_W      40u
#define ART_THUMB_H      40u
#define ART_THUMB_PIXELS (ART_THUMB_W * ART_THUMB_H)
#define ART_THUMB_SLOTS  24u

#define ART_NP_W         128u
#define ART_NP_H         128u
#define ART_NP_PIXELS    (ART_NP_W * ART_NP_H)
#define ART_NP_SLOTS     4u

#define ART_NEG_SLOTS    64u
#define ART_QUEUE_CAP    32u

enum art_slot_kind {
    ART_KIND_THUMB = 0, /* 40x40 RGB565 */
    ART_KIND_NP    = 1  /* 128x128 RGB565 */
};

enum art_request_status {
    ART_REQ_HIT      = 0, /* already in positive cache; *out_pixels populated */
    ART_REQ_NEGATIVE = 1, /* known to have no artwork (negative cache hit) */
    ART_REQ_QUEUED   = 2, /* enqueued for asynchronous art_worker_step() */
    ART_REQ_INVALID  = -1
};

enum art_decode_result {
    ART_DECODE_OK       = 0, /* decoded into out_pixels; insert into LRU cache */
    ART_DECODE_NO_ART   = 1, /* album has no art; insert into negative cache */
    ART_DECODE_IO_ERROR = 2, /* transient error; do not negative-cache */
    ART_DECODE_MORE     = 3  /* bounded probe yielded; continue on another tick */
};

typedef enum art_decode_result (*art_decode_fn)(void *ctx,
                                                uint32_t album_id,
                                                enum art_slot_kind kind,
                                                uint16_t *out_pixels,
                                                uint16_t width,
                                                uint16_t height);

typedef void (*art_ready_fn)(void *ctx,
                             uint32_t album_id,
                             enum art_slot_kind kind,
                             const uint16_t *pixels,
                             bool has_art);

struct art_thumb_slot {
    uint64_t last_used;
    uint32_t album_id;
    uint8_t valid;
    uint8_t reserved[3];
    uint16_t pixels[ART_THUMB_PIXELS];
};

struct art_np_slot {
    uint64_t last_used;
    uint32_t album_id;
    uint8_t valid;
    uint8_t reserved[3];
    uint16_t pixels[ART_NP_PIXELS];
};

struct art_neg_slot {
    uint64_t last_used;
    uint32_t album_id;
    uint8_t valid;
    uint8_t reserved[3];
};

struct art_queue_entry {
    uint64_t seq;
    uint32_t album_id;
    uint32_t generation;
    uint8_t kind;     /* enum art_slot_kind */
    uint8_t priority; /* higher decoded first (NP > THUMB) */
    uint8_t occupied;
    uint8_t reserved;
};

struct art_worker_stats {
    uint32_t hits;
    uint32_t misses;
    uint32_t neg_hits;
    uint32_t decoded_ok;
    uint32_t decoded_no_art;
    uint32_t decoded_io_err;
    uint32_t evictions_thumb;
    uint32_t evictions_np;
    uint32_t evictions_neg;
    uint32_t dropped_stale;
    uint32_t dropped_overflow;
};

struct art_worker {
    struct art_thumb_slot thumbs[ART_THUMB_SLOTS];
    struct art_np_slot np[ART_NP_SLOTS];
    struct art_neg_slot neg[ART_NEG_SLOTS];
    struct art_queue_entry queue[ART_QUEUE_CAP];
    uint16_t decode_scratch[ART_NP_PIXELS];

    uint64_t lru_clock;
    uint64_t next_seq;
    uint32_t thumb_gen;
    uint32_t np_gen;
    uint32_t queue_count;

    art_ready_fn on_ready;
    void *on_ready_ctx;

    struct art_worker_stats stats;
};

/* Initialize worker and clear all caches, queue, and stats. */
void art_worker_init(struct art_worker *w,
                     art_ready_fn on_ready,
                     void *on_ready_ctx);

/* Update or clear the optional completion callback. */
void art_worker_set_on_ready(struct art_worker *w,
                             art_ready_fn on_ready,
                             void *on_ready_ctx);

/*
 * Advance generation counters and immediately drop stale queued requests.
 * - bump_thumb_gen: invalidates pending thumbnail scroll requests (keeps NP).
 * - bump_np_gen: invalidates pending Now Playing requests (keeps thumbs).
 * - bump_generation: invalidates both.
 */
uint32_t art_worker_bump_thumb_gen(struct art_worker *w);
uint32_t art_worker_bump_np_gen(struct art_worker *w);
void art_worker_bump_generation(struct art_worker *w);

/*
 * Non-blocking artwork requests.
 * If already cached, returns ART_REQ_HIT and sets `*out_pixels` (if non-NULL).
 * If negative-cached, returns ART_REQ_NEGATIVE and sets `*out_pixels = NULL`.
 * Otherwise enqueues (or refreshes existing queued entry) and returns ART_REQ_QUEUED.
 */
enum art_request_status art_worker_request_thumb(struct art_worker *w,
                                                 uint32_t album_id,
                                                 const uint16_t **out_pixels);

enum art_request_status art_worker_request_np(struct art_worker *w,
                                              uint32_t album_id,
                                              const uint16_t **out_pixels);

/*
 * Pure cache lookups (update LRU recency on hit, never enqueue).
 * Returns NULL on cache miss.
 */
const uint16_t *art_worker_lookup_thumb(struct art_worker *w, uint32_t album_id);
const uint16_t *art_worker_lookup_np(struct art_worker *w, uint32_t album_id);
bool art_worker_is_negative(const struct art_worker *w, uint32_t album_id);

/*
 * Execute at most one decode step:
 * Drops any stale or already-resolved entries, pops the highest-priority
 * fresh request (NP before THUMB, FIFO within priority), invokes `decode_cb`,
 * updates the positive or negative cache, and calls `on_ready` if set.
 *
 * Returns true if a decode callback was executed, false if no fresh work remained.
 */
bool art_worker_step(struct art_worker *w, art_decode_fn decode_cb, void *ctx);

/* Clear all positive/negative caches (e.g. on database rebuild). */
void art_worker_clear_caches(struct art_worker *w);

/* Evict a single album from positive and negative caches. */
void art_worker_invalidate_album(struct art_worker *w, uint32_t album_id);

/* Number of currently queued non-stale requests. */
uint32_t art_worker_pending_count(const struct art_worker *w);

#ifdef __cplusplus
}
#endif

#endif /* ART_WORKER_H */
