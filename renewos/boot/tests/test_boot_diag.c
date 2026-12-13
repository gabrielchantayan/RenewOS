/* SPDX-License-Identifier: GPL-3.0-only */
#include "../boot_diag.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define CHECK(cond)                                                                                \
    do {                                                                                           \
        if (!(cond)) {                                                                             \
            fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond);                        \
            exit(1);                                                                               \
        }                                                                                          \
    } while (0)

static void test_crc32_known_vector(void)
{
    static const char vec[] = "123456789";
    CHECK(renew_boot_crc32(vec, 9u) == 0xCBF43926u);
    CHECK(renew_boot_crc32("", 0u) == 0x00000000u);
    CHECK(renew_boot_crc32(NULL, 4u) == 0x00000000u);
}

static void test_boot_ring_basic_and_wrap(void)
{
    struct renew_boot_ring ring;
    struct renew_boot_entry e;

    renew_boot_ring_init(&ring, 7u);
    CHECK(ring.boot_seq == 7u);
    CHECK(ring.count == 0u);
    CHECK(!renew_boot_ring_latest(&ring, &e));
    CHECK(!renew_boot_ring_get(&ring, 0u, &e));

    /* Push every boot stage once. */
    for (uint32_t s = (uint32_t)BOOT_STAGE_INIT; s < (uint32_t)BOOT_STAGE_COUNT; ++s) {
        renew_boot_ring_push(&ring, s, 1000u * (s + 1u), 0xA000u + s);
    }
    CHECK(ring.count == (uint32_t)BOOT_STAGE_COUNT);
    CHECK(ring.total_recorded == (uint32_t)BOOT_STAGE_COUNT);
    CHECK(renew_boot_ring_latest(&ring, &e));
    CHECK(e.stage_id == (uint32_t)BOOT_STAGE_READY);
    CHECK(e.timestamp_us == 8000u);
    CHECK(e.detail == 0xA007u);

    /* Wrap past capacity (40 entries -> push 65 total). */
    renew_boot_ring_init(&ring, 42u);
    for (uint32_t i = 0; i < 65u; ++i) {
        renew_boot_ring_push(&ring, i % (uint32_t)BOOT_STAGE_COUNT, 100u + i, i);
    }
    CHECK(ring.count == RENEW_BOOT_RING_CAPACITY);
    CHECK(ring.total_recorded == 65u);

    /* Oldest surviving entry must be #25 (65 - 40), newest must be #64. */
    CHECK(renew_boot_ring_get(&ring, 0u, &e));
    CHECK(e.detail == 25u);
    CHECK(e.timestamp_us == 125u);

    CHECK(renew_boot_ring_latest(&ring, &e));
    CHECK(e.detail == 64u);
    CHECK(e.timestamp_us == 164u);

    /* Out-of-bounds index rejected. */
    CHECK(!renew_boot_ring_get(&ring, RENEW_BOOT_RING_CAPACITY, &e));
}

static void test_boot_ring_sector_serialization_and_corruption(void)
{
    struct renew_boot_ring src, dst;
    uint8_t sector[RENEW_BOOT_SECTOR_SIZE];
    struct renew_boot_entry e_src, e_dst;

    renew_boot_ring_init(&src, 99u);
    for (uint32_t i = 0; i < 53u; ++i) {
        renew_boot_ring_push(&src, i % (uint32_t)BOOT_STAGE_COUNT, i * 37u, 0x10000u + i);
    }

    CHECK(renew_boot_ring_serialize(&src, sector));
    memset(&dst, 0xCC, sizeof(dst));
    CHECK(renew_boot_ring_deserialize(sector, &dst));
    CHECK(dst.boot_seq == src.boot_seq);
    CHECK(dst.head == src.head);
    CHECK(dst.count == src.count);
    CHECK(dst.total_recorded == src.total_recorded);
    for (uint32_t i = 0; i < src.count; ++i) {
        CHECK(renew_boot_ring_get(&src, i, &e_src));
        CHECK(renew_boot_ring_get(&dst, i, &e_dst));
        CHECK(e_src.stage_id == e_dst.stage_id);
        CHECK(e_src.timestamp_us == e_dst.timestamp_us);
        CHECK(e_src.detail == e_dst.detail);
    }

    /* Flip a single bit in payload -> CRC32 must reject. */
    sector[40] ^= 0x01u;
    CHECK(!renew_boot_ring_deserialize(sector, &dst));
    sector[40] ^= 0x01u;
    CHECK(renew_boot_ring_deserialize(sector, &dst));

    /* Corrupt magic -> must reject. */
    sector[0] ^= 0xFFu;
    CHECK(!renew_boot_ring_deserialize(sector, &dst));
}

static void test_ab_slot_lifecycle_commit_and_rollback(void)
{
    struct renew_ab_state st, loaded;
    uint8_t sector[RENEW_BOOT_SECTOR_SIZE];

    /* Fresh init defaults to SLOT_GOOD. */
    renew_ab_init(&st, 3u);
    CHECK(renew_ab_validate(&st));
    CHECK(renew_ab_select_slot(&st) == SLOT_GOOD);
    CHECK(st.boot_attempts == 0u);
    CHECK(st.pending_trial == 0u);

    /* Stage candidate with max_attempts = 2, simulate 2 failed boots, 3rd auto-rolls back. */
    CHECK(renew_ab_stage_candidate(&st, 2u));
    CHECK(st.pending_trial == 1u);
    CHECK(st.boot_attempts == 0u);
    CHECK(st.candidate_gen == 1u);

    CHECK(renew_ab_select_slot(&st) == SLOT_CANDIDATE);
    CHECK(st.boot_attempts == 1u);
    CHECK(st.pending_trial == 1u);

    CHECK(renew_ab_select_slot(&st) == SLOT_CANDIDATE);
    CHECK(st.boot_attempts == 2u);
    CHECK(st.pending_trial == 1u);

    /* Attempt cap exhausted -> automatic rollback to SLOT_GOOD. */
    CHECK(renew_ab_select_slot(&st) == SLOT_GOOD);
    CHECK(st.active_slot == (uint32_t)SLOT_GOOD);
    CHECK(st.pending_trial == 0u);
    CHECK(st.boot_attempts == 0u);
    CHECK(st.last_error == (uint32_t)RENEW_AB_ERR_ATTEMPTS_EXHAUSTED);
    CHECK(renew_ab_validate(&st));

    /* Stage new candidate, boot succeeds on attempt 1, commit_ok locks it in. */
    CHECK(renew_ab_stage_candidate(&st, 3u));
    CHECK(st.candidate_gen == 2u);
    CHECK(renew_ab_select_slot(&st) == SLOT_CANDIDATE);
    CHECK(st.boot_attempts == 1u);
    CHECK(renew_ab_commit_ok(&st));
    CHECK(st.pending_trial == 0u);
    CHECK(st.boot_attempts == 0u);
    CHECK(st.active_slot == (uint32_t)SLOT_CANDIDATE);

    /* Subsequent boots stay on committed SLOT_CANDIDATE without consuming attempts. */
    for (int i = 0; i < 5; ++i) {
        CHECK(renew_ab_select_slot(&st) == SLOT_CANDIDATE);
        CHECK(st.boot_attempts == 0u);
    }

    /* Sector round-trip preserves valid committed state. */
    CHECK(renew_ab_serialize(&st, sector));
    memset(&loaded, 0x55, sizeof(loaded));
    CHECK(renew_ab_deserialize(sector, &loaded));
    CHECK(loaded.active_slot == (uint32_t)SLOT_CANDIDATE);
    CHECK(loaded.candidate_gen == 2u);
    CHECK(renew_ab_validate(&loaded));

    /* Bit flip in sector rejected by deserialize. */
    sector[12] ^= 0x80u;
    CHECK(!renew_ab_deserialize(sector, &loaded));

    /* Force rollback returns to SLOT_GOOD. */
    renew_ab_force_rollback(&st);
    CHECK(renew_ab_validate(&st));
    CHECK(st.active_slot == (uint32_t)SLOT_GOOD);
    CHECK(st.pending_trial == 0u);
    CHECK(st.last_error == (uint32_t)RENEW_AB_ERR_FORCED_ROLLBACK);
    CHECK(renew_ab_select_slot(&st) == SLOT_GOOD);

    /* In-memory corruption triggers automatic rollback to SLOT_GOOD on select_slot(). */
    CHECK(renew_ab_stage_candidate(&st, 3u));
    st.boot_attempts ^= 0x1234u; /* corrupt without updating CRC */
    CHECK(!renew_ab_validate(&st));
    CHECK(!renew_ab_commit_ok(&st));
    CHECK(renew_ab_select_slot(&st) == SLOT_GOOD);
    CHECK(renew_ab_validate(&st));
    CHECK(st.last_error == (uint32_t)RENEW_AB_ERR_CORRUPT);
}

static void test_paint_progress_strip(void)
{
    uint16_t fb[RENEW_FB_WIDTH * RENEW_FB_HEIGHT];
    const uint16_t sentinel = 0x5A5Au;

    /* NULL framebuffer must be a safe no-op. */
    renew_boot_paint_progress(NULL, BOOT_STAGE_INIT);

    /* Fill framebuffer with sentinel and verify only rows 0..1 are painted. */
    for (size_t i = 0; i < (size_t)(RENEW_FB_WIDTH * RENEW_FB_HEIGHT); ++i) {
        fb[i] = sentinel;
    }

    /* BOOT_STAGE_INIT (0): 40px filled, 280px rail. */
    renew_boot_paint_progress(fb, BOOT_STAGE_INIT);
    for (int y = 0; y < RENEW_BOOT_STRIP_HEIGHT; ++y) {
        for (int x = 0; x < 40; ++x) {
            CHECK(fb[y * RENEW_FB_WIDTH + x] == RENEW_BOOT_COLOR_FILL);
        }
        for (int x = 40; x < RENEW_FB_WIDTH; ++x) {
            CHECK(fb[y * RENEW_FB_WIDTH + x] == RENEW_BOOT_COLOR_RAIL);
        }
    }
    /* Row 2 and beyond must remain untouched. */
    for (int x = 0; x < RENEW_FB_WIDTH; ++x) {
        CHECK(fb[2 * RENEW_FB_WIDTH + x] == sentinel);
    }

    /* BOOT_STAGE_READY: full 320px white strip. */
    renew_boot_paint_progress(fb, BOOT_STAGE_READY);
    for (int y = 0; y < RENEW_BOOT_STRIP_HEIGHT; ++y) {
        for (int x = 0; x < RENEW_FB_WIDTH; ++x) {
            CHECK(fb[y * RENEW_FB_WIDTH + x] == RENEW_BOOT_COLOR_FILL);
        }
    }

    /* Stage > BOOT_STAGE_READY clamps cleanly to 320px without OOB writes. */
    renew_boot_paint_progress(fb, 999);
    CHECK(fb[2 * RENEW_FB_WIDTH] == sentinel);

    /* Negative stage paints full-width 2px error strip. */
    renew_boot_paint_progress(fb, -1);
    for (int y = 0; y < RENEW_BOOT_STRIP_HEIGHT; ++y) {
        for (int x = 0; x < RENEW_FB_WIDTH; ++x) {
            CHECK(fb[y * RENEW_FB_WIDTH + x] == RENEW_BOOT_COLOR_ERROR);
        }
    }
    CHECK(fb[2 * RENEW_FB_WIDTH] == sentinel);
}

static void test_boot_console_scroll_and_render(void)
{
    struct renew_boot_console con;
    renew_boot_console_init(&con);
    uint16_t fb[RENEW_FB_WIDTH * RENEW_FB_HEIGHT];
    memset(fb, 0, sizeof(fb));

    for (uint32_t i = 0; i < 30u; ++i) {
        renew_boot_console_log(&con, 100000u + i * 50000u, "LOAD STAGE OK", fb);
    }
    CHECK(con.total_lines == 30u);
    /* Header bar row 0 has green accent at x=0 and dark-green bg at x=2 */
    CHECK(fb[0] == 0x07e0u);
    CHECK(fb[2] == 0x0240u);
    /* Latest wrapped slot is 29 % 25 = 4 -> row y0 = 5 * 9 = 45 */
    CHECK(fb[45u * RENEW_FB_WIDTH] == 0x07e0u);
    /* Full redraw succeeds and preserves non-zero white glyph pixels */
    memset(fb, 0, sizeof(fb));
    renew_boot_console_render(&con, fb);
    uint32_t white = 0;
    for (size_t i = 0; i < RENEW_FB_WIDTH * RENEW_FB_HEIGHT; ++i) {
        if (fb[i] == 0xffffu) {
            white++;
        }
    }
    CHECK(white > 500u);
}

int main(void)
{
    test_crc32_known_vector();
    test_boot_ring_basic_and_wrap();
    test_boot_ring_sector_serialization_and_corruption();
    test_ab_slot_lifecycle_commit_and_rollback();
    test_paint_progress_strip();
    test_boot_console_scroll_and_render();
    printf("PASS: test_boot_diag\n");
    return 0;
}
