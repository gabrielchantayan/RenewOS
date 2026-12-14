/* SPDX-License-Identifier: GPL-3.0-only */
#include "../art_worker.h"

#include <assert.h>
#include <inttypes.h>
#include <stdio.h>
#include <string.h>

struct mock_decoder {
    uint32_t decode_calls;
    uint32_t defer_once;
    struct art_worker *cancel;
    uint32_t last_album_id;
    enum art_slot_kind last_kind;
    uint32_t no_art_from;  /* album_id >= no_art_from && < io_err_from => NO_ART */
    uint32_t io_err_from;  /* album_id >= io_err_from => IO_ERROR */
    uint32_t decoded_order[128];
    enum art_slot_kind decoded_kinds[128];
};

static uint16_t expected_pixel(uint32_t album_id, enum art_slot_kind kind, size_t idx)
{
    uint32_t tag = (album_id * 37u) ^ ((uint32_t)kind * 0x5A5Au) ^ (uint32_t)idx;
    return (uint16_t)(tag & 0xFFFFu);
}

static enum art_decode_result mock_decode_cb(void *vctx,
                                             uint32_t album_id,
                                             enum art_slot_kind kind,
                                             uint16_t *out_pixels,
                                             uint16_t width,
                                             uint16_t height)
{
    struct mock_decoder *dec = (struct mock_decoder *)vctx;
    if (dec->decode_calls < 128u) {
        dec->decoded_order[dec->decode_calls] = album_id;
        dec->decoded_kinds[dec->decode_calls] = kind;
    }
    dec->decode_calls++;
    dec->last_album_id = album_id;
    dec->last_kind = kind;
    if (dec->cancel)
        art_worker_bump_generation(dec->cancel);
    if (dec->defer_once) {
        dec->defer_once = 0;
        return ART_DECODE_MORE;
    }

    if (kind == ART_KIND_NP) {
        assert(width == ART_NP_W && height == ART_NP_H);
    } else {
        assert(width == ART_THUMB_W && height == ART_THUMB_H);
    }

    if (dec->io_err_from > 0u && album_id >= dec->io_err_from) {
        /* Intentionally scribble partial pixels before returning IO_ERROR! */
        out_pixels[0] = 0xDEADu;
        return ART_DECODE_IO_ERROR;
    }
    if (dec->no_art_from > 0u && album_id >= dec->no_art_from) {
        out_pixels[0] = 0xBEEFu;
        return ART_DECODE_NO_ART;
    }

    size_t count = (size_t)width * (size_t)height;
    for (size_t i = 0u; i < count; i++) {
        out_pixels[i] = expected_pixel(album_id, kind, i);
    }
    return ART_DECODE_OK;
}

struct ready_log {
    uint32_t calls;
    uint32_t last_album_id;
    enum art_slot_kind last_kind;
    bool last_has_art;
    const uint16_t *last_pixels;
};

static void on_ready_cb(void *vctx,
                        uint32_t album_id,
                        enum art_slot_kind kind,
                        const uint16_t *pixels,
                        bool has_art)
{
    struct ready_log *log = (struct ready_log *)vctx;
    log->calls++;
    log->last_album_id = album_id;
    log->last_kind = kind;
    log->last_has_art = has_art;
    log->last_pixels = pixels;
}

static void test_basic_decode_and_priority(void)
{
    static struct art_worker w;
    struct ready_log rlog = {0};
    struct mock_decoder dec = {0};

    art_worker_init(&w, on_ready_cb, &rlog);

    /* Enqueue 3 thumbs, then 1 Now Playing. NP MUST decode first! */
    const uint16_t *px = NULL;
    assert(art_worker_request_thumb(&w, 10u, &px) == ART_REQ_QUEUED && px == NULL);
    assert(art_worker_request_thumb(&w, 11u, &px) == ART_REQ_QUEUED);
    assert(art_worker_request_thumb(&w, 12u, &px) == ART_REQ_QUEUED);
    assert(art_worker_request_np(&w, 99u, &px) == ART_REQ_QUEUED);
    /* Duplicate requests must not duplicate queue entries */
    assert(art_worker_request_thumb(&w, 11u, &px) == ART_REQ_QUEUED);
    assert(art_worker_request_np(&w, 99u, &px) == ART_REQ_QUEUED);
    assert(art_worker_pending_count(&w) == 4u);

    /* Step 1: NP 99 */
    assert(art_worker_step(&w, mock_decode_cb, &dec) == true);
    assert(dec.last_album_id == 99u && dec.last_kind == ART_KIND_NP);
    assert(rlog.calls == 1u && rlog.last_album_id == 99u &&
           rlog.last_kind == ART_KIND_NP && rlog.last_has_art &&
           rlog.last_pixels != NULL);
    assert(rlog.last_pixels[0] == expected_pixel(99u, ART_KIND_NP, 0u));
    assert(rlog.last_pixels[ART_NP_PIXELS - 1u] ==
           expected_pixel(99u, ART_KIND_NP, ART_NP_PIXELS - 1u));

    /* Subsequent NP request for 99 is an immediate cache hit */
    assert(art_worker_request_np(&w, 99u, &px) == ART_REQ_HIT);
    assert(px != NULL && px[123] == expected_pixel(99u, ART_KIND_NP, 123u));

    /* Steps 2..4: Thumbs 10, 11, 12 in FIFO order */
    assert(art_worker_step(&w, mock_decode_cb, &dec) == true);
    assert(dec.last_album_id == 10u && dec.last_kind == ART_KIND_THUMB);
    assert(art_worker_step(&w, mock_decode_cb, &dec) == true);
    assert(dec.last_album_id == 11u && dec.last_kind == ART_KIND_THUMB);
    assert(art_worker_step(&w, mock_decode_cb, &dec) == true);
    assert(dec.last_album_id == 12u && dec.last_kind == ART_KIND_THUMB);
    assert(art_worker_step(&w, mock_decode_cb, &dec) == false);
    assert(dec.decode_calls == 4u);
    assert(rlog.calls == 4u);

    /* Verify thumb cache hits without decoding */
    assert(art_worker_request_thumb(&w, 10u, &px) == ART_REQ_HIT);
    assert(px != NULL && px[55] == expected_pixel(10u, ART_KIND_THUMB, 55u));
    assert(dec.decode_calls == 4u);
}

static void test_generation_fast_scroll_dropping(void)
{
    static struct art_worker w;
    struct mock_decoder dec = {0};

    /* Test with NULL on_ready callback */
    art_worker_init(&w, NULL, NULL);

    /* Enqueue NP + 8 thumbs, then bump ONLY thumb generation */
    assert(art_worker_request_np(&w, 500u, NULL) == ART_REQ_QUEUED);
    for (uint32_t i = 0u; i < 8u; i++) {
        assert(art_worker_request_thumb(&w, i, NULL) == ART_REQ_QUEUED);
    }
    assert(art_worker_pending_count(&w) == 9u);

    art_worker_bump_thumb_gen(&w);
    /* All 8 stale thumbs dropped immediately, NP preserved! */
    assert(w.stats.dropped_stale == 8u);
    assert(art_worker_pending_count(&w) == 1u);

    /* Enqueue fresh thumbs for fast scroll frame */
    for (uint32_t i = 100u; i < 104u; i++) {
        assert(art_worker_request_thumb(&w, i, NULL) == ART_REQ_QUEUED);
    }
    /* Bump ONLY NP gen -> NP 500 dropped, fresh thumbs 100..103 preserved! */
    art_worker_bump_np_gen(&w);
    assert(w.stats.dropped_stale == 9u);
    assert(art_worker_pending_count(&w) == 4u);

    /* Simulate rapid 50-frame wheel scroll (4 rows per frame, zero decodes mid-scroll) */
    for (uint32_t frame = 0u; frame < 50u; frame++) {
        art_worker_bump_thumb_gen(&w);
        uint32_t base = 200u + frame * 4u;
        for (uint32_t r = 0u; r < 4u; r++) {
            assert(art_worker_request_thumb(&w, base + r, NULL) == ART_REQ_QUEUED);
        }
    }
    /* Only the final 4 visible albums should decode! */
    assert(art_worker_pending_count(&w) == 4u);
    uint32_t stepped = 0u;
    while (art_worker_step(&w, mock_decode_cb, &dec)) {
        stepped++;
    }
    assert(stepped == 4u);
    assert(dec.decode_calls == 4u);
    uint32_t final_base = 200u + 49u * 4u;
    for (uint32_t r = 0u; r < 4u; r++) {
        assert(dec.decoded_order[r] == final_base + r);
        assert(art_worker_lookup_thumb(&w, final_base + r) != NULL);
    }

    /* Full generation bump drops both */
    assert(art_worker_request_thumb(&w, 900u, NULL) == ART_REQ_QUEUED);
    assert(art_worker_request_np(&w, 901u, NULL) == ART_REQ_QUEUED);
    art_worker_bump_generation(&w);
    assert(art_worker_pending_count(&w) == 0u);
    assert(art_worker_step(&w, mock_decode_cb, &dec) == false);
}

static void test_lru_caches_and_negative_cache(void)
{
    static struct art_worker w;
    struct ready_log rlog = {0};
    struct mock_decoder dec = {
        .no_art_from = 1000u,
        .io_err_from = 2000u,
    };

    art_worker_init(&w, on_ready_cb, &rlog);

    /* Fill the thumbnail LRU. */
    for (uint32_t id = 1u; id <= ART_THUMB_SLOTS; id++) {
        assert(art_worker_request_thumb(&w, id, NULL) == ART_REQ_QUEUED);
        assert(art_worker_step(&w, mock_decode_cb, &dec) == true);
    }
    assert(w.stats.evictions_thumb == 0u);

    /* Touch album 1 so album 2 becomes LRU victim */
    const uint16_t *p1 = NULL;
    assert(art_worker_request_thumb(&w, 1u, &p1) == ART_REQ_HIT);
    assert(p1 != NULL && p1[0] == expected_pixel(1u, ART_KIND_THUMB, 0u));

    /* A miss must never evict a cached thumbnail. */
    assert(art_worker_request_thumb(&w, 1000u, NULL) == ART_REQ_QUEUED);
    assert(art_worker_step(&w, mock_decode_cb, &dec) == true);
    assert(rlog.last_album_id == 1000u && !rlog.last_has_art && rlog.last_pixels == NULL);
    assert(w.stats.evictions_thumb == 0u);
    assert(art_worker_is_negative(&w, 1000u));
    for (uint32_t id = 1u; id <= ART_THUMB_SLOTS; id++) {
        /* Peek without altering LRU order for id==2? Let's verify id==2 first after! */
        assert(w.thumbs[id - 1u].valid == 1u);
        assert(w.thumbs[id - 1u].pixels[0] ==
               expected_pixel(w.thumbs[id - 1u].album_id, ART_KIND_THUMB, 0u));
    }

    /* Decode an album with transient IO_ERROR (2000) -> MUST NOT evict or negative-cache! */
    assert(art_worker_request_thumb(&w, 2000u, NULL) == ART_REQ_QUEUED);
    assert(art_worker_step(&w, mock_decode_cb, &dec) == true);
    assert(w.stats.decoded_io_err == 1u);
    assert(!art_worker_is_negative(&w, 2000u));
    assert(w.stats.evictions_thumb == 0u);
    /* Retrying 2000 queues again instead of returning ART_REQ_NEGATIVE */
    assert(art_worker_request_thumb(&w, 2000u, NULL) == ART_REQ_QUEUED);
    art_worker_bump_thumb_gen(&w);

    /* Negative cache hits for both THUMB and NP without decoding */
    uint32_t calls_before = dec.decode_calls;
    assert(art_worker_request_thumb(&w, 1000u, NULL) == ART_REQ_NEGATIVE);
    assert(art_worker_request_np(&w, 1000u, NULL) == ART_REQ_NEGATIVE);
    assert(dec.decode_calls == calls_before);

    /* A successful replacement evicts the oldest unreferenced thumbnail. */
    const unsigned next_thumb = ART_THUMB_SLOTS + 1u;
    assert(art_worker_request_thumb(&w, next_thumb, NULL) == ART_REQ_QUEUED);
    assert(art_worker_step(&w, mock_decode_cb, &dec) == true);
    assert(w.stats.evictions_thumb == 1u);
    assert(art_worker_lookup_thumb(&w, 2u) == NULL);
    const uint16_t *p1_after = art_worker_lookup_thumb(&w, 1u);
    const uint16_t *replacement = art_worker_lookup_thumb(&w, next_thumb);
    assert(p1_after != NULL && p1_after[77] == expected_pixel(1u, ART_KIND_THUMB, 77u));
    assert(replacement && replacement[77] == expected_pixel(next_thumb, ART_KIND_THUMB, 77u));

    /* Fill the full-size LRU, then protect the first cover from eviction. */
    for (uint32_t id = 50u; id < 50u + ART_NP_SLOTS; id++) {
        assert(art_worker_request_np(&w, id, NULL) == ART_REQ_QUEUED);
        assert(art_worker_step(&w, mock_decode_cb, &dec) == true);
    }
    assert(w.stats.evictions_np == 0u);
    assert(art_worker_lookup_np(&w, 50u) != NULL);

    const unsigned next_np = 50u + ART_NP_SLOTS;
    assert(art_worker_request_np(&w, next_np, NULL) == ART_REQ_QUEUED);
    assert(art_worker_step(&w, mock_decode_cb, &dec) == true);
    assert(w.stats.evictions_np == 1u);
    assert(art_worker_lookup_np(&w, 51u) == NULL);
    assert(art_worker_lookup_np(&w, 50u) != NULL);
    assert(art_worker_lookup_np(&w, next_np) != NULL);
    /* An evicted full slide should still work in the album browser. */
    assert(art_worker_request_thumb(&w, 51u, &replacement) == ART_REQ_HIT);
    for (unsigned y = 0; y < ART_THUMB_H; y++)
        for (unsigned x = 0; x < ART_THUMB_W; x++) {
            unsigned src = y * ART_NP_H / ART_THUMB_H * ART_NP_W + x * ART_NP_W / ART_THUMB_W;
            assert(replacement[y * ART_THUMB_W + x] == expected_pixel(51, ART_KIND_NP, src));
        }

    /* 3. Negative cache LRU eviction across ART_NEG_SLOTS + 5 untagged albums */
    for (uint32_t id = 1001u; id <= 1000u + ART_NEG_SLOTS + 5u; id++) {
        assert(art_worker_request_thumb(&w, id, NULL) == ART_REQ_QUEUED);
        assert(art_worker_step(&w, mock_decode_cb, &dec) == true);
    }
    assert(w.stats.evictions_neg == 6u);

    /* 4. Invalidate single album & clear caches */
    art_worker_invalidate_album(&w, next_np);
    assert(!art_worker_lookup_np(&w, next_np) && !art_worker_lookup_thumb(&w, next_np));
    art_worker_clear_caches(&w);
    assert(art_worker_lookup_thumb(&w, next_thumb) == NULL);
    assert(art_worker_lookup_np(&w, 50u) == NULL);
    assert(!art_worker_is_negative(&w, 1000u + ART_NEG_SLOTS + 5u));
}

static void test_queue_overflow_preserves_np(void)
{
    static struct art_worker w;
    struct mock_decoder dec = {0};

    art_worker_init(&w, NULL, NULL);

    /* Enqueue 1 high-priority NP + 40 thumbs into 32-slot queue */
    assert(art_worker_request_np(&w, 777u, NULL) == ART_REQ_QUEUED);
    for (uint32_t i = 0u; i < 40u; i++) {
        assert(art_worker_request_thumb(&w, 300u + i, NULL) == ART_REQ_QUEUED);
    }
    assert(art_worker_pending_count(&w) == ART_QUEUE_CAP);
    assert(w.stats.dropped_overflow == 9u); /* 41 - 32 = 9 oldest thumbs dropped */

    /* First decode MUST still be NP 777 (never evicted by thumb overflow!) */
    assert(art_worker_step(&w, mock_decode_cb, &dec) == true);
    assert(dec.last_album_id == 777u && dec.last_kind == ART_KIND_NP);

    /* Next thumb decoded MUST be 309 (300..308 were the 9 oldest overflow-dropped) */
    assert(art_worker_step(&w, mock_decode_cb, &dec) == true);
    assert(dec.last_album_id == 309u && dec.last_kind == ART_KIND_THUMB);
}

static void test_yield_and_cancel(void)
{
    static struct art_worker w;
    struct mock_decoder dec = {.defer_once = 1};
    struct ready_log ready = {0};
    art_worker_init(&w, on_ready_cb, &ready);
    art_worker_request_np(&w, 11, NULL);
    art_worker_request_thumb(&w, 12, NULL);
    assert(art_worker_step(&w, mock_decode_cb, &dec));
    assert(!ready.calls && !art_worker_is_negative(&w, 11));
    assert(art_worker_step(&w, mock_decode_cb, &dec));
    assert(ready.calls == 1 && ready.last_album_id == 11 && ready.last_has_art);
    dec.defer_once = 1;
    assert(art_worker_step(&w, mock_decode_cb, &dec));
    art_worker_bump_thumb_gen(&w);
    assert(!art_worker_step(&w, mock_decode_cb, &dec));
    assert(ready.calls == 1 && !art_worker_lookup_thumb(&w, 12));
}

static void test_long_probe_and_late_cancellation(void)
{
    static struct art_worker w;
    struct mock_decoder dec = {0};
    struct ready_log ready = {0};
    art_worker_init(&w, on_ready_cb, &ready);
    art_worker_request_np(&w, 21, NULL);
    art_worker_request_thumb(&w, 22, NULL);
    for (unsigned i = 0; i < 2; ++i) {
        dec.defer_once = 1;
        assert(art_worker_step(&w, mock_decode_cb, &dec));
        assert(dec.last_album_id == 21 && !ready.calls);
    }
    assert(art_worker_step(&w, mock_decode_cb, &dec));
    assert(ready.last_album_id == 22 && art_worker_lookup_thumb(&w, 22));

    /* A cancelled response must neither publish pixels nor poison a retry. */
    dec.cancel = &w;
    assert(art_worker_step(&w, mock_decode_cb, &dec));
    assert(ready.calls == 1 && !art_worker_lookup_np(&w, 21));
    dec.no_art_from = 23;
    art_worker_request_thumb(&w, 23, NULL);
    assert(art_worker_step(&w, mock_decode_cb, &dec));
    assert(ready.calls == 1 && !art_worker_is_negative(&w, 23));
    dec.cancel = NULL;
    dec.no_art_from = 0;
    assert(art_worker_request_thumb(&w, 23, NULL) == ART_REQ_QUEUED);
    assert(art_worker_step(&w, mock_decode_cb, &dec));
    assert(ready.calls == 2 && ready.last_pixels[10] == expected_pixel(23, ART_KIND_THUMB, 10));
}

static void test_reuse_and_prefetch(void)
{
    static struct art_worker w;
    struct mock_decoder dec = {0};
    art_worker_init(&w, NULL, NULL);
    art_worker_prefetch(&w, 1, ART_KIND_NP);
    art_worker_prefetch(&w, 2, ART_KIND_THUMB);
    art_worker_request_thumb(&w, 2, NULL); /* visible demand promotes queued work */
    art_worker_request_thumb(&w, 3, NULL);
    art_worker_request_np(&w, 3, NULL);
    assert(art_worker_pending_count(&w) == 4 && art_worker_visible_count(&w) == 3);
    for (unsigned i = 0; i < 2; ++i) {
        dec.defer_once = 1;
        assert(art_worker_step(&w, mock_decode_cb, &dec));
        assert(dec.last_album_id == 3 && !w.published_visible);
    }
    assert(art_worker_step(&w, mock_decode_cb, &dec));
    assert(dec.last_album_id == 2 && w.published_visible);
    assert(art_worker_step(&w, mock_decode_cb, &dec));
    assert(dec.last_album_id == 3 && dec.last_kind == ART_KIND_NP && w.published_visible);
    assert(art_worker_step(&w, mock_decode_cb, &dec));
    assert(dec.last_album_id == 1 && !w.published_visible && !w.queue_count);
    assert(dec.decode_calls == 5); /* the matching thumb needed no decode */

    /* Force the small derivative out of memory while the larger cover is
     * still resident. Requesting it again must never touch the decoder. */
    for (unsigned n = 0; n < ART_THUMB_SLOTS; ++n) {
        art_worker_request_thumb(&w, 100 + n, NULL);
        assert(art_worker_step(&w, mock_decode_cb, &dec));
    }
    assert(!art_worker_lookup_thumb(&w, 3));
    const uint16_t *px;
    assert(art_worker_request_thumb(&w, 3, &px) == ART_REQ_HIT && !w.queue_count);
    assert(px[5] == expected_pixel(3, ART_KIND_NP, 16));

    art_worker_prefetch(&w, 9, ART_KIND_NP);
    art_worker_invalidate_album(&w, 9);
    assert(!art_worker_step(&w, mock_decode_cb, &dec));
    art_worker_prefetch(&w, 10, ART_KIND_THUMB);
    art_worker_clear_caches(&w);
    assert(!art_worker_step(&w, mock_decode_cb, &dec));
}

static void test_startup_previews(void)
{
    static struct art_worker w;
    static struct art_preview previews[ART_THUMB_SLOTS + 4];
    struct mock_decoder dec = {0};
    art_worker_init(&w, NULL, NULL);
    unsigned count = sizeof previews / sizeof previews[0];
    art_worker_set_previews(&w, previews, count);
    for (unsigned i = 0; i < count; ++i) {
        uint16_t *pixels = art_worker_thumb_buffer(&w, i);
        pixels[0] = i + 1;
        assert(!art_worker_lookup_thumb(&w, i));
        art_worker_thumb_ready(&w, i);
        assert(!art_worker_thumb_buffer(&w, i));
    }
    assert(!art_worker_thumb_buffer(&w, count));
    for (unsigned i = count; i--;) {
        const uint16_t *pixels;
        art_worker_bump_generation(&w);
        assert(art_worker_request_thumb(&w, i, &pixels) == ART_REQ_HIT && pixels[0] == i + 1);
        art_worker_prefetch(&w, i, ART_KIND_THUMB);
        assert(!w.queue_count);
    }
    art_worker_remember_missing(&w, 0);
    assert(art_worker_request_np(&w, 0, NULL) == ART_REQ_QUEUED);
    assert(art_worker_step(&w, mock_decode_cb, &dec));
    assert(art_worker_lookup_thumb(&w, 0)[0] == 1);
    art_worker_invalidate_album(&w, 0);
    assert(!art_worker_lookup_thumb(&w, 0) && art_worker_lookup_thumb(&w, 1));
    assert(art_worker_request_np(&w, 0, NULL) == ART_REQ_QUEUED);
    assert(art_worker_step(&w, mock_decode_cb, &dec));
    assert(art_worker_lookup_thumb(&w, 0)[5] == expected_pixel(0, ART_KIND_NP, 16));
    art_worker_clear_caches(&w);
    assert(!art_worker_lookup_thumb(&w, 0) && !art_worker_lookup_thumb(&w, count - 1));
}

int main(void)
{
    test_startup_previews();
    test_basic_decode_and_priority();
    test_reuse_and_prefetch();
    test_yield_and_cancel();
    test_long_probe_and_late_cancellation();
    test_generation_fast_scroll_dropping();
    test_lru_caches_and_negative_cache();
    test_queue_overflow_preserves_np();
    printf("[art_worker] sizeof(struct art_worker) = %zu bytes (%.2f KB)\n",
           sizeof(struct art_worker), (double)sizeof(struct art_worker) / 1024.0);
    printf("test_art_worker: ALL PASSED\n");
    return 0;
}
