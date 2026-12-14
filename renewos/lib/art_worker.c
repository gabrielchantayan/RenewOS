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

void art_make_thumb(uint16_t *thumb, const uint16_t *full)
{
    /* 128 / 40 = 3 + 1/5. Avoid a software division in the inner loop
     * on ARM9. Sample at the same positions as the album card scaler. */
    for (unsigned y = 0; y < ART_THUMB_H; ++y) {
        const uint16_t *row = full + (y * ART_NP_H / ART_THUMB_H) * ART_NP_W;
        for (unsigned x = 0; x < ART_THUMB_W; x += 5, row += 16) {
            *thumb++ = row[0];
            *thumb++ = row[3];
            *thumb++ = row[6];
            *thumb++ = row[9];
            *thumb++ = row[12];
        }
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

static bool preview_ready(const struct art_worker *w, uint32_t id)
{
    return id < w->preview_count && w->previews[id].ready;
}

void art_worker_set_previews(struct art_worker *w, struct art_preview *previews, uint32_t count)
{
    w->previews = previews;
    w->preview_count = previews ? count : 0;
    for (uint32_t i = 0; i < w->preview_count; ++i)
        w->previews[i].ready = false;
}

uint16_t *art_worker_thumb_buffer(struct art_worker *w, uint32_t id)
{
    return id < w->preview_count && !w->previews[id].ready ? w->previews[id].pixels : NULL;
}

void art_worker_thumb_ready(struct art_worker *w, uint32_t id)
{
    if (id < w->preview_count)
        w->previews[id].ready = true;
}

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

void art_worker_remember_missing(struct art_worker *w, uint32_t album_id)
{
    if (preview_ready(w, album_id) || art_find_thumb(w, album_id) || art_find_np(w, album_id))
        return;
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

static void art_cancel_decode(struct art_worker *w)
{
    if (w->cancel_decode) {
        w->cancel_decode(w->decode_ctx);
        w->cancel_decode = NULL;
    }
}

static void art_purge_stale_kind(struct art_worker *w, enum art_slot_kind kind)
{
    if (w->decode_idle || w->decode_kind == kind)
        art_cancel_decode(w);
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
    art_zero(w, offsetof(struct art_worker, full_pixels));
    for (unsigned i = 0; i < ART_NP_SLOTS; ++i)
        w->np[i].pixels = w->full_pixels[i];
    for (unsigned i = 0; i < ART_THUMB_SLOTS; ++i)
        w->thumbs[i].pixels = w->thumb_pixels[i];
    w->decode_scratch = w->full_pixels[ART_NP_SLOTS];
    w->warm_pixels = w->full_pixels[ART_NP_SLOTS + 1];
    w->thumb_scratch = w->thumb_pixels[ART_THUMB_SLOTS];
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
    w->np_probes = 0;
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
    if (preview_ready(w, album_id))
        return w->previews[album_id].pixels;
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

static const uint16_t *art_store_thumb(struct art_worker *w, uint32_t album_id,
                                        const uint16_t *full)
{
    if (preview_ready(w, album_id))
        return w->previews[album_id].pixels;
    if (full && album_id < w->preview_count) {
        uint16_t *pixels = w->previews[album_id].pixels;
        art_make_thumb(pixels, full);
        art_worker_thumb_ready(w, album_id);
        return pixels;
    }
    struct art_thumb_slot *slot = art_find_thumb(w, album_id);
    if (!slot) {
        bool evict;
        slot = art_select_thumb_slot(w, &evict);
        if (evict)
            w->stats.evictions_thumb++;
        slot->album_id = album_id;
        slot->valid = 1;
    }
    if (full) {
        art_make_thumb(slot->pixels, full);
    } else {
        uint16_t *old = slot->pixels;
        slot->pixels = w->thumb_scratch;
        w->thumb_scratch = old;
    }
    slot->last_used = ++w->lru_clock;
    return slot->pixels;
}

static enum art_request_status art_request_common(struct art_worker *w,
                                                  uint32_t album_id,
                                                  enum art_slot_kind kind,
                                                  uint8_t prio,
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
    if (!cached && kind == ART_KIND_THUMB) {
        struct art_np_slot *np = art_find_np(w, album_id);
        if (np)
            cached = art_store_thumb(w, album_id, np->pixels);
    }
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
            if (e->priority < prio)
                e->priority = prio;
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
        w->stats.dropped_overflow++;
        if (w->queue[victim].priority > prio)
            return ART_REQ_INVALID;
        if (!w->queue[victim].seq)
            art_cancel_decode(w);
        free_idx = victim;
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
    return art_request_common(w, album_id, ART_KIND_THUMB, art_priority_for_kind(ART_KIND_THUMB),
                              out_pixels);
}

enum art_request_status art_worker_request_np(struct art_worker *w,
                                              uint32_t album_id,
                                              const uint16_t **out_pixels)
{
    return art_request_common(w, album_id, ART_KIND_NP, art_priority_for_kind(ART_KIND_NP),
                              out_pixels);
}

void art_worker_prefetch(struct art_worker *w, uint32_t album_id, enum art_slot_kind kind)
{
    /* A speculative hit must not push the visible cards out of the LRU. */
    if (!w || art_find_np(w, album_id) ||
        (kind == ART_KIND_THUMB && (preview_ready(w, album_id) || art_find_thumb(w, album_id))))
        return;
    art_request_common(w, album_id, kind, 0, NULL);
}

uint32_t art_worker_visible_count(const struct art_worker *w)
{
    uint32_t count = 0;
    if (w && w->queue_count)
        for (unsigned i = 0; i < ART_QUEUE_CAP; i++)
            count += w->queue[i].occupied && w->queue[i].priority;
    return count;
}

bool art_worker_step(struct art_worker *w, art_decode_fn decode_cb, void *ctx)
{
    if (!w || !decode_cb) {
        return false;
    }

    w->published_visible = false;
    while (w->queue_count) {
        /* Don't let a tagless compilation hide every cached wing while its
         * center probes hundreds of tracks. Yield one FIFO turn at a time. */
        bool fifo = w->np_probes >= 2u;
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
            /* Fairness only within the visible tier. */
            if (best == ART_QUEUE_CAP) {
                best = i;
                continue;
            }
            const struct art_queue_entry *b = &w->queue[best];
            unsigned priority = fifo ? !!e->priority : e->priority;
            unsigned other = fifo ? !!b->priority : b->priority;
            if (priority > other || (priority == other && e->seq < b->seq))
                best = i;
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

        /* Recycle the displaced buffer only after successful publication.
         * MORE, errors and cancellation never alter a borrowed pixel. */
        uint16_t *target = kind == ART_KIND_NP ? w->decode_scratch : w->thumb_scratch;
        uint16_t edge = kind == ART_KIND_NP ? ART_NP_W : ART_THUMB_W;
        uint32_t epoch = w->invalidation;
        enum art_decode_result res = decode_cb(ctx, req.album_id, kind, target, edge, edge);
        if (req.generation != art_active_gen(w, kind) || epoch != w->invalidation) {
            art_cancel_decode(w);
            w->stats.dropped_stale++;
            return true;
        }
        if (kind != ART_KIND_NP || res != ART_DECODE_MORE || !req.priority)
            w->np_probes = 0;
        else if (!fifo)
            w->np_probes++;
        if (res == ART_DECODE_MORE || res == ART_DECODE_SLICE) {
            /* Rotate file probes for fairness. Partial pixels, however,
             * must finish before another same-tier job reuses scratch.
             * Higher priority work can still preempt a slice. */
            if (!w->queue[best].occupied) {
                req.seq = res == ART_DECODE_SLICE ? 0 : ++w->next_seq;
                w->queue[best] = req;
                w->queue_count++;
            } else {
                art_request_common(w, req.album_id, kind, req.priority, NULL);
            }
            return true;
        }
        const uint16_t *pixels = NULL;
        if (res == ART_DECODE_OK || res == ART_DECODE_FULL) {
            const uint16_t *full = NULL;
            if (kind == ART_KIND_NP || res == ART_DECODE_FULL) {
                bool evict;
                struct art_np_slot *np = art_select_np_slot(w, &evict);
                if (evict)
                    w->stats.evictions_np++;
                uint16_t *old = np->pixels;
                np->pixels = w->decode_scratch;
                w->decode_scratch = old;
                np->album_id = req.album_id;
                np->valid = 1;
                np->serial++;
                np->last_used = ++w->lru_clock;
                full = np->pixels;
            }
            const uint16_t *thumb = art_store_thumb(w, req.album_id, full);
            pixels = kind == ART_KIND_NP ? full : thumb;
            w->stats.decoded_ok++;
            w->published_visible = req.priority != 0;
        } else if (res == ART_DECODE_NO_ART) {
            w->stats.decoded_no_art++;
            art_worker_remember_missing(w, req.album_id);
        } else {
            w->stats.decoded_io_err++;
        }
        if (w->on_ready)
            w->on_ready(w->on_ready_ctx, req.album_id, kind, pixels, pixels != NULL);
        return true;
    }
    return false;
}

void art_worker_clear_caches(struct art_worker *w)
{
    if (!w) {
        return;
    }
    art_worker_bump_generation(w);
    ++w->invalidation;
    w->browse_view = 0;
    for (uint32_t i = 0; i < w->preview_count; ++i)
        w->previews[i].ready = false;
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
    ++w->invalidation;
    art_cancel_decode(w);
    if (album_id < w->preview_count)
        w->previews[album_id].ready = false;
    for (unsigned i = 0; i < ART_QUEUE_CAP; i++) {
        if (w->queue[i].occupied && w->queue[i].album_id == album_id) {
            w->queue[i].occupied = 0;
            w->queue_count--;
            w->stats.dropped_stale++;
        }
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
