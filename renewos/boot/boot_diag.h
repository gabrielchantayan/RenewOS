/* SPDX-License-Identifier: GPL-3.0-only */
#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

/* -------------------------------------------------------------------------
 * Shared constants (freestanding C11, ARM926EJ-S & host portable)
 * ------------------------------------------------------------------------- */

#define RENEW_BOOT_SECTOR_SIZE        512u
#define RENEW_BOOT_RING_MAGIC         0x524E4252u /* 'RNBR' */
#define RENEW_BOOT_RING_VERSION       1u
#define RENEW_BOOT_RING_CAPACITY      40u

#define RENEW_AB_MAGIC                0x524E4142u /* 'RNAB' */
#define RENEW_AB_VERSION              1u
#define RENEW_AB_DEFAULT_MAX_ATTEMPTS 3u
#define RENEW_AB_MAX_ATTEMPTS_LIMIT   32u

#define RENEW_FB_WIDTH                320
#define RENEW_FB_HEIGHT               240
#define RENEW_BOOT_STRIP_HEIGHT       2

/* RGB565 boot strip colors matching RenewOS monochrome aesthetic */
#define RENEW_BOOT_COLOR_FILL         0xFFFFu /* #FFFFFF */
#define RENEW_BOOT_COLOR_RAIL         0x2124u /* #262626 */
#define RENEW_BOOT_COLOR_ERROR        0xE186u /* #E03030 */

/* -------------------------------------------------------------------------
 * CRC32 (IEEE 802.3, polynomial 0xEDB88320)
 * ------------------------------------------------------------------------- */

uint32_t renew_boot_crc32(const void *data, size_t len);

/* -------------------------------------------------------------------------
 * Boot-stage breadcrumb ring
 * ------------------------------------------------------------------------- */

enum renew_boot_stage {
    BOOT_STAGE_INIT = 0,
    BOOT_STAGE_HAL,
    BOOT_STAGE_STORAGE,
    BOOT_STAGE_FB,
    BOOT_STAGE_AUDIO,
    BOOT_STAGE_LIBRARY,
    BOOT_STAGE_UI,
    BOOT_STAGE_READY,
    BOOT_STAGE_COUNT
};

struct renew_boot_entry {
    uint32_t stage_id;
    uint32_t timestamp_us;
    uint32_t detail;
};

struct renew_boot_ring {
    uint32_t boot_seq;
    uint32_t head;
    uint32_t count;
    uint32_t total_recorded;
    struct renew_boot_entry entries[RENEW_BOOT_RING_CAPACITY];
};

void renew_boot_ring_init(struct renew_boot_ring *ring, uint32_t boot_seq);
void renew_boot_ring_push(struct renew_boot_ring *ring,
                          uint32_t stage_id,
                          uint32_t timestamp_us,
                          uint32_t detail);
bool renew_boot_ring_get(const struct renew_boot_ring *ring,
                         uint32_t index_from_oldest,
                         struct renew_boot_entry *out);
bool renew_boot_ring_latest(const struct renew_boot_ring *ring,
                            struct renew_boot_entry *out);
bool renew_boot_ring_serialize(const struct renew_boot_ring *ring,
                               uint8_t sector[RENEW_BOOT_SECTOR_SIZE]);
bool renew_boot_ring_deserialize(const uint8_t sector[RENEW_BOOT_SECTOR_SIZE],
                                 struct renew_boot_ring *out);

/* -------------------------------------------------------------------------
 * A/B safe-boot slot controller
 * ------------------------------------------------------------------------- */

enum renew_boot_slot {
    SLOT_GOOD = 0,
    SLOT_CANDIDATE = 1
};

enum renew_ab_error {
    RENEW_AB_ERR_NONE = 0,
    RENEW_AB_ERR_CORRUPT = 1,
    RENEW_AB_ERR_ATTEMPTS_EXHAUSTED = 2,
    RENEW_AB_ERR_FORCED_ROLLBACK = 3
};

struct renew_ab_state {
    uint32_t magic;
    uint32_t version;
    uint32_t active_slot;   /* enum renew_boot_slot */
    uint32_t pending_trial; /* 1 while candidate trial is active, else 0 */
    uint32_t boot_attempts; /* attempts consumed in current trial */
    uint32_t max_attempts;  /* trial cap before auto-rollback to SLOT_GOOD */
    uint32_t candidate_gen; /* monotonic staged candidate generation */
    uint32_t last_error;    /* enum renew_ab_error */
    uint32_t crc32;         /* CRC32 over canonical LE encoding of fields above */
};

void renew_ab_init(struct renew_ab_state *st, uint32_t max_attempts);
bool renew_ab_validate(const struct renew_ab_state *st);
enum renew_boot_slot renew_ab_select_slot(struct renew_ab_state *st);
bool renew_ab_commit_ok(struct renew_ab_state *st);
bool renew_ab_stage_candidate(struct renew_ab_state *st, uint32_t max_attempts);
void renew_ab_force_rollback(struct renew_ab_state *st);
bool renew_ab_serialize(const struct renew_ab_state *st,
                        uint8_t sector[RENEW_BOOT_SECTOR_SIZE]);
bool renew_ab_deserialize(const uint8_t sector[RENEW_BOOT_SECTOR_SIZE],
                          struct renew_ab_state *out);

/* -------------------------------------------------------------------------
 * RGB565 2px framebuffer boot progress strip painter
 * ------------------------------------------------------------------------- */

void renew_boot_paint_progress(uint16_t *fb, int stage);

/* -------------------------------------------------------------------------
 * Live single-line scrolling RGB565 boot console (320x240, 26 rows x 52 cols)
 * ------------------------------------------------------------------------- */

#define RENEW_CONSOLE_ROW_H  9u
#define RENEW_CONSOLE_ROWS   25u /* rows 1..25 (y = 9..233); row 0 is header */
#define RENEW_CONSOLE_COLS   52u

struct renew_boot_console {
    char lines[RENEW_CONSOLE_ROWS][RENEW_CONSOLE_COLS + 1u];
    uint32_t total_lines;
    uint32_t t0_us;
    uint8_t started;
};

void renew_boot_console_init(struct renew_boot_console *con);
void renew_boot_console_log(struct renew_boot_console *con, uint32_t now_us,
                            const char *msg, uint16_t *fb);
void renew_boot_console_render(const struct renew_boot_console *con, uint16_t *fb);
