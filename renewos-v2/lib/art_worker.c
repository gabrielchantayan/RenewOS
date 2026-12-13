/* SPDX-License-Identifier: GPL-3.0-only */
#include "art_worker.h"

/* --- Freestanding helpers --- */

static void art_zero(void *dst, size_t n)
{
    uint8_t *p = (uint8_t *)dst;
    for (size_t i = 0u; i < n; i++) {
        p[i] = 0u;
    }
}

static void art_copy_pixels(uint16_t *dst, const uint16_t *src, size_t count)
{
    for (size_t i = 0u; i < count; i++) {
        dst[i] = src[i];
    }
}

static uint32_t art_active_gen(const struct art_worker *w, enum art_slot_kind kind)
{
    return (kind == ART_KIND_NP) ? w->np_gen : w->thumb_gen;
}

static uint8_t art_priority_for_kind(enum art_slot_kind kind)
{
    return (kind == ART_KIND_NP) ? 2u : 1u;
}

/* --- Cache helpers --- */

static struct art_thumb_slot *art_find_thumb(struct art_worker *w, uint32_t album_id)
{
    for (uint32_t i = 0u; i < ART_THUMB_SLOTS; i++) {
        if (w->thumbs[i].valid && w->thumbs[i].album_id == album_id) {
            return &w->thumbs[i];
        }
    }
    return NULL;
}

static struct art_np_slot *art_find_np(struct art_worker *w, uint32_t album_id)
{
    for (uint32_t i = 0u; i < ART_NP_SLOTS; i++) {
        if (w->np[i].valid && w->np[i].album_id == album_id) {
            return &w->np[i];
        }
    }
    return NULL;
}

static struct art_neg_slot *art_find_neg(struct art_worker *w, uint32_t album_id)
{
    for (uint32_t i = 0u; i < ART_NEG_SLOTS; i++) {
        if (w->neg[i].valid && w->neg[i].album_id == album_id) {
            return &w->neg[i];
        }
    }
    return NULL;
}

static void art_insert_neg(struct art_worker *w, uint32_t album_id)
{
    struct art_neg_slot *existing = art_find_neg(w, album_id);
    if (existing) {
        existing->last_used = ++w->lru_clock;
        return;
    }

    uint32_t victim = 0u;
    bool found_free = false;
    uint64_t oldest = UINT64_MAX;
    for (uint32_t i = 0u; i < ART_NEG_SLOTS; i++) {
        if (!w->neg[i].valid) {
            victim = i;
            found_free = true;
            break;
        }
        if (w->neg[i].last_used < oldest) {
            oldest = w->neg[i].last_used;
            victim = i;
        }
    }
    if (!found_free) {
        w->stats.evictions_neg++;
    }
    w->neg[victim].album_id = album_id;
    w->neg[victim].valid = 1u;
    w->neg[victim].last_used = ++w->lru_clock;
}

static struct art_thumb_slot *art_select_thumb_slot(struct art_worker *w,
                                                    bool *out_is_eviction)
{
    uint32_t victim = 0u;
    uint64_t oldest = UINT64_MAX;
    for (uint32_t i = 0u; i < ART_THUMB_SLOTS; i++) {
        if (!w->thumbs[i].valid) {
            *out_is_eviction = false;
            return &w->thumbs[i];
        }
        if (w->thumbs[i].last_used < oldest) {
            oldest = w->thumbs[i].last_used;
            victim = i;
        }
    }
    *out_is_eviction = true;
    return &w->thumbs[victim];
}

static struct art_np_slot *art_select_np_slot(struct art_worker *w,
                                              bool *out_is_eviction)
{
    uint32_t victim = 0u;
    uint64_t oldest = UINT64_MAX;
    for (uint32_t i = 0u; i < ART_NP_SLOTS; i++) {
        if (!w->np[i].valid) {
            *out_is_eviction = false;
            return &w->np[i];
        }
        if (w->np[i].last_used < oldest) {
            oldest = w->np[i].last_used;
            victim = i;
        }
    }
    *out_is_eviction = true;
    return &w->np[victim];
}

static void art_purge_stale_kind(struct art_worker *w, enum art_slot_kind kind)
{
    uint32_t active = art_active_gen(w, kind);
    for (uint32_t i = 0u; i < ART_QUEUE_CAP; i++) {
        struct art_queue_entry *e = &w->queue[i];
        if (e->occupied && e->kind == (uint8_t)kind && e->generation != active) {
            e->occupied = 0u;
            if (w->queue_count > 0u) {
                w->queue_count--;
            }
            w->stats.dropped_stale++;
        }
    }
}

/* --- Public API --- */

void art_worker_init(struct art_worker *w,
                     art_ready_fn on_ready,
                     void *on_ready_ctx)
{
    if (!w) {
        return;
    }
    art_zero(w, sizeof(*w));
    w->thumb_gen = 1u;
    w->np_gen = 1u;
    w->on_ready = on_ready;
    w->on_ready_ctx = on_ready_ctx;
}

void art_worker_set_on_ready(struct art_worker *w,
                             art_ready_fn on_ready,
                             void *on_ready_ctx)
{
    if (!w) {
        return;
    }
    w->on_ready = on_ready;
    w->on_ready_ctx = on_ready_ctx;
}

uint32_t art_worker_bump_thumb_gen(struct art_worker *w)
{
    if (!w) {
        return 0u;
    }
    w->thumb_gen++;
    if (w->thumb_gen == 0u) {
        w->thumb_gen = 1u;
    }
    art_purge_stale_kind(w, ART_KIND_THUMB);
    return w->thumb_gen;
}

uint32_t art_worker_bump_np_gen(struct art_worker *w)
{
    if (!w) {
        return 0u;
    }
    w->np_gen++;
    if (w->np_gen == 0u) {
        w->np_gen = 1u;
    }
    art_purge_stale_kind(w, ART_KIND_NP);
    return w->np_gen;
}

void art_worker_bump_generation(struct art_worker *w)
{
    if (!w) {
        return;
    }
    (void)art_worker_bump_thumb_gen(w);
    (void)art_worker_bump_np_gen(w);
}

const uint16_t *art_worker_lookup_thumb(struct art_worker *w, uint32_t album_id)
{
    if (!w) {
        return NULL;
    }
    struct art_thumb_slot *s = art_find_thumb(w, album_id);
    if (!s) {
        return NULL;
    }
    s->last_used = ++w->lru_clock;
    return s->pixels;
}

const uint16_t *art_worker_lookup_np(struct art_worker *w, uint32_t album_id)
{
    if (!w) {
        return NULL;
    }
    struct art_np_slot *s = art_find_np(w, album_id);
    if (!s) {
        return NULL;
    }
    s->last_used = ++w->lru_clock;
    return s->pixels;
}

bool art_worker_is_negative(const struct art_worker *w, uint32_t album_id)
{
    if (!w) {
        return false;
    }
    for (uint32_t i = 0u; i < ART_NEG_SLOTS; i++) {
        if (w->neg[i].valid && w->neg[i].album_id == album_id) {
            return true;
        }
    }
    return false;
}

static enum art_request_status art_request_common(struct art_worker *w,
                                                  uint32_t album_id,
                                                  enum art_slot_kind kind,
                                                  const uint16_t **out_pixels)
{
    if (out_pixels) {
        *out_pixels = NULL;
    }
    if (!w) {
        return ART_REQ_INVALID;
    }

    /* 1. Positive cache lookup (touches LRU). */
    const uint16_t *cached = (kind == ART_KIND_NP)
                                 ? art_worker_lookup_np(w, album_id)
                                 : art_worker_lookup_thumb(w, album_id);
    if (cached) {
        w->stats.hits++;
        if (out_pixels) {
            *out_pixels = cached;
        }
        return ART_REQ_HIT;
    }

    /* 2. Negative cache lookup (touches LRU). */
    struct art_neg_slot *neg = art_find_neg(w, album_id);
    if (neg) {
        neg->last_used = ++w->lru_clock;
        w->stats.neg_hits++;
        return ART_REQ_NEGATIVE;
    }

    w->stats.misses++;

    const uint32_t active_gen = art_active_gen(w, kind);
    const uint8_t prio = art_priority_for_kind(kind);

    /* 3. Deduplicate if already queued; refresh generation so it stays fresh. */
    uint32_t free_idx = ART_QUEUE_CAP;
    for (uint32_t i = 0u; i < ART_QUEUE_CAP; i++) {
        struct art_queue_entry *e = &w->queue[i];
        if (!e->occupied) {
            if (free_idx == ART_QUEUE_CAP) {
                free_idx = i;
            }
            continue;
        }
        if (e->generation != art_active_gen(w, (enum art_slot_kind)e->kind)) {
            e->occupied = 0u;
            if (w->queue_count > 0u) {
                w->queue_count--;
            }
            w->stats.dropped_stale++;
            if (free_idx == ART_QUEUE_CAP) {
                free_idx = i;
            }
            continue;
        }
        if (e->album_id == album_id && e->kind == (uint8_t)kind) {
            e->generation = active_gen;
            return ART_REQ_QUEUED;
        }
    }

    /* 4. If queue full, drop oldest lowest-priority entry so newest wins. */
    if (free_idx == ART_QUEUE_CAP) {
        uint32_t victim = 0u;
        bool has_victim = false;
        for (uint32_t i = 0u; i < ART_QUEUE_CAP; i++) {
            const struct art_queue_entry *e = &w->queue[i];
            if (!e->occupied) {
                continue;
            }
            if (!has_victim || e->priority < w->queue[victim].priority ||
                (e->priority == w->queue[victim].priority &&
                 e->seq < w->queue[victim].seq)) {
                victim = i;
                has_victim = true;
            }
        }
        free_idx = victim;
        w->stats.dropped_overflow++;
    } else {
        w->queue_count++;
    }

    struct art_queue_entry *slot = &w->queue[free_idx];
    slot->album_id = album_id;
    slot->generation = active_gen;
    slot->seq = ++w->next_seq;
    slot->kind = (uint8_t)kind;
    slot->priority = prio;
    slot->occupied = 1u;
    slot->reserved = 0u;
    return ART_REQ_QUEUED;
}

enum art_request_status art_worker_request_thumb(struct art_worker *w,
                                                 uint32_t album_id,
                                                 const uint16_t **out_pixels)
{
    return art_request_common(w, album_id, ART_KIND_THUMB, out_pixels);
}

enum art_request_status art_worker_request_np(struct art_worker *w,
                                              uint32_t album_id,
                                              const uint16_t **out_pixels)
{
    return art_request_common(w, album_id, ART_KIND_NP, out_pixels);
}

bool art_worker_step(struct art_worker *w, art_decode_fn decode_cb, void *ctx)
{
    if (!w || !decode_cb) {
        return false;
    }

    for (;;) {
        /* Pick highest-priority, oldest-FIFO fresh queued request. */
        uint32_t best = ART_QUEUE_CAP;
        for (uint32_t i = 0u; i < ART_QUEUE_CAP; i++) {
            struct art_queue_entry *e = &w->queue[i];
            if (!e->occupied) {
                continue;
            }
            if (e->generation != art_active_gen(w, (enum art_slot_kind)e->kind)) {
                e->occupied = 0u;
                if (w->queue_count > 0u) {
                    w->queue_count--;
                }
                w->stats.dropped_stale++;
                continue;
            }
            if (best == ART_QUEUE_CAP || e->priority > w->queue[best].priority ||
                (e->priority == w->queue[best].priority &&
                 e->seq < w->queue[best].seq)) {
                best = i;
            }
        }

        if (best == ART_QUEUE_CAP) {
            return false;
        }

        struct art_queue_entry req = w->queue[best];
        w->queue[best].occupied = 0u;
        if (w->queue_count > 0u) {
            w->queue_count--;
        }

        const enum art_slot_kind kind = (enum art_slot_kind)req.kind;

        /* Skip decode if already resolved in positive or negative cache. */
        const uint16_t *already = (kind == ART_KIND_NP)
                                      ? art_worker_lookup_np(w, req.album_id)
                                      : art_worker_lookup_thumb(w, req.album_id);
        if (already) {
            w->stats.hits++;
            if (w->on_ready) {
                w->on_ready(w->on_ready_ctx, req.album_id, kind, already, true);
            }
            continue;
        }
        struct art_neg_slot *neg = art_find_neg(w, req.album_id);
        if (neg) {
            neg->last_used = ++w->lru_clock;
            w->stats.neg_hits++;
            if (w->on_ready) {
                w->on_ready(w->on_ready_ctx, req.album_id, kind, NULL, false);
            }
            continue;
        }

        /*
         * Decode directly into a free slot when available (zero copy).
         * When all slots are valid, decode into the worker's static scratch
         * buffer so a NO_ART or IO_ERROR never evicts a valid cached cover.
         */
        if (kind == ART_KIND_NP) {
            bool is_eviction = false;
            struct art_np_slot *slot = art_select_np_slot(w, &is_eviction);
            uint16_t *target = is_eviction ? w->decode_scratch : slot->pixels;

            enum art_decode_result res =
                decode_cb(ctx, req.album_id, kind, target, (uint16_t)ART_NP_W,
                          (uint16_t)ART_NP_H);

            if (res == ART_DECODE_MORE) {
                if (req.generation == art_active_gen(w, kind))
                    art_request_common(w, req.album_id, kind, NULL);
            } else if (res == ART_DECODE_OK) {
                if (is_eviction) {
                    art_copy_pixels(slot->pixels, target, ART_NP_PIXELS);
                    w->stats.evictions_np++;
                }
                slot->album_id = req.album_id;
                slot->valid = 1u;
                slot->last_used = ++w->lru_clock;
                w->stats.decoded_ok++;
                if (w->on_ready) {
                    w->on_ready(w->on_ready_ctx, req.album_id, kind, slot->pixels, true);
                }
            } else if (res == ART_DECODE_NO_ART) {
                w->stats.decoded_no_art++;
                art_insert_neg(w, req.album_id);
                if (w->on_ready) {
                    w->on_ready(w->on_ready_ctx, req.album_id, kind, NULL, false);
                }
            } else {
                w->stats.decoded_io_err++;
                if (w->on_ready) {
                    w->on_ready(w->on_ready_ctx, req.album_id, kind, NULL, false);
                }
            }
        } else {
            bool is_eviction = false;
            struct art_thumb_slot *slot = art_select_thumb_slot(w, &is_eviction);
            uint16_t *target = is_eviction ? w->decode_scratch : slot->pixels;

            enum art_decode_result res =
                decode_cb(ctx, req.album_id, kind, target, (uint16_t)ART_THUMB_W,
                          (uint16_t)ART_THUMB_H);

            if (res == ART_DECODE_MORE) {
                if (req.generation == art_active_gen(w, kind))
                    art_request_common(w, req.album_id, kind, NULL);
            } else if (res == ART_DECODE_OK) {
                if (is_eviction) {
                    art_copy_pixels(slot->pixels, target, ART_THUMB_PIXELS);
                    w->stats.evictions_thumb++;
                }
                slot->album_id = req.album_id;
                slot->valid = 1u;
                slot->last_used = ++w->lru_clock;
                w->stats.decoded_ok++;
                if (w->on_ready) {
                    w->on_ready(w->on_ready_ctx, req.album_id, kind, slot->pixels, true);
                }
            } else if (res == ART_DECODE_NO_ART) {
                w->stats.decoded_no_art++;
                art_insert_neg(w, req.album_id);
                if (w->on_ready) {
                    w->on_ready(w->on_ready_ctx, req.album_id, kind, NULL, false);
                }
            } else {
                w->stats.decoded_io_err++;
                if (w->on_ready) {
                    w->on_ready(w->on_ready_ctx, req.album_id, kind, NULL, false);
                }
            }
        }

        return true;
    }
}

void art_worker_clear_caches(struct art_worker *w)
{
    if (!w) {
        return;
    }
    for (uint32_t i = 0u; i < ART_THUMB_SLOTS; i++) {
        w->thumbs[i].valid = 0u;
    }
    for (uint32_t i = 0u; i < ART_NP_SLOTS; i++) {
        w->np[i].valid = 0u;
    }
    for (uint32_t i = 0u; i < ART_NEG_SLOTS; i++) {
        w->neg[i].valid = 0u;
    }
}

void art_worker_invalidate_album(struct art_worker *w, uint32_t album_id)
{
    if (!w) {
        return;
    }
    for (uint32_t i = 0u; i < ART_THUMB_SLOTS; i++) {
        if (w->thumbs[i].valid && w->thumbs[i].album_id == album_id) {
            w->thumbs[i].valid = 0u;
        }
    }
    for (uint32_t i = 0u; i < ART_NP_SLOTS; i++) {
        if (w->np[i].valid && w->np[i].album_id == album_id) {
            w->np[i].valid = 0u;
        }
    }
    for (uint32_t i = 0u; i < ART_NEG_SLOTS; i++) {
        if (w->neg[i].valid && w->neg[i].album_id == album_id) {
            w->neg[i].valid = 0u;
        }
    }
}

uint32_t art_worker_pending_count(const struct art_worker *w)
{
    if (!w) {
        return 0u;
    }
    uint32_t count = 0u;
    for (uint32_t i = 0u; i < ART_QUEUE_CAP; i++) {
        const struct art_queue_entry *e = &w->queue[i];
        if (e->occupied &&
            e->generation == art_active_gen(w, (enum art_slot_kind)e->kind)) {
            count++;
        }
    }
    return count;
}
