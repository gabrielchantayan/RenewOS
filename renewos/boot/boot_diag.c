/* SPDX-License-Identifier: GPL-3.0-only */
#include "boot_diag.h"

/* -------------------------------------------------------------------------
 * Internal freestanding byte helpers (no libc dependency, strict alignment)
 * ------------------------------------------------------------------------- */

static void put_le16(uint8_t *dst, uint16_t v)
{
    dst[0] = (uint8_t)(v & 0xFFu);
    dst[1] = (uint8_t)((v >> 8) & 0xFFu);
}

static void put_le32(uint8_t *dst, uint32_t v)
{
    dst[0] = (uint8_t)(v & 0xFFu);
    dst[1] = (uint8_t)((v >> 8) & 0xFFu);
    dst[2] = (uint8_t)((v >> 16) & 0xFFu);
    dst[3] = (uint8_t)((v >> 24) & 0xFFu);
}

static uint16_t get_le16(const uint8_t *src)
{
    return (uint16_t)((uint16_t)src[0] | ((uint16_t)src[1] << 8));
}

static uint32_t get_le32(const uint8_t *src)
{
    return ((uint32_t)src[0]) |
           ((uint32_t)src[1] << 8) |
           ((uint32_t)src[2] << 16) |
           ((uint32_t)src[3] << 24);
}

static void zero_bytes(uint8_t *dst, size_t len)
{
    for (size_t i = 0; i < len; ++i) {
        dst[i] = 0u;
    }
}

/* -------------------------------------------------------------------------
 * CRC32 (IEEE 802.3, reflected polynomial 0xEDB88320)
 * ------------------------------------------------------------------------- */

uint32_t renew_boot_crc32(const void *data, size_t len)
{
    const uint8_t *bytes = (const uint8_t *)data;
    uint32_t crc = 0xFFFFFFFFu;

    if (!bytes && len > 0u) {
        return 0u;
    }
    for (size_t i = 0; i < len; ++i) {
        crc ^= (uint32_t)bytes[i];
        for (unsigned bit = 0; bit < 8u; ++bit) {
            uint32_t mask = (uint32_t)(-(int32_t)(crc & 1u));
            crc = (crc >> 1) ^ (0xEDB88320u & mask);
        }
    }
    return ~crc;
}

/* -------------------------------------------------------------------------
 * Boot-stage breadcrumb ring
 *
 * Sector layout (512 bytes, little-endian):
 *   0..3     magic          (RENEW_BOOT_RING_MAGIC)
 *   4..5     version        (RENEW_BOOT_RING_VERSION)
 *   6..7     capacity       (RENEW_BOOT_RING_CAPACITY = 40)
 *   8..11    boot_seq
 *   12..15   head           (next write index, 0..39)
 *   16..19   count          (valid entry count, 0..40)
 *   20..23   total_recorded
 *   24..503  entries[40]    (40 * 12 = 480 bytes: stage_id, timestamp_us, detail)
 *   504..507 reserved       (0)
 *   508..511 crc32          (CRC32 of bytes 0..507)
 * ------------------------------------------------------------------------- */

enum {
    RING_HEADER_BYTES = 24,
    RING_ENTRY_BYTES = 12,
    RING_CRC_OFFSET = 508
};

void renew_boot_ring_init(struct renew_boot_ring *ring, uint32_t boot_seq)
{
    if (!ring) {
        return;
    }
    ring->boot_seq = boot_seq;
    ring->head = 0u;
    ring->count = 0u;
    ring->total_recorded = 0u;
    for (uint32_t i = 0; i < RENEW_BOOT_RING_CAPACITY; ++i) {
        ring->entries[i].stage_id = 0u;
        ring->entries[i].timestamp_us = 0u;
        ring->entries[i].detail = 0u;
    }
}

void renew_boot_ring_push(struct renew_boot_ring *ring,
                          uint32_t stage_id,
                          uint32_t timestamp_us,
                          uint32_t detail)
{
    if (!ring) {
        return;
    }
    uint32_t slot = ring->head % RENEW_BOOT_RING_CAPACITY;
    ring->entries[slot].stage_id = stage_id;
    ring->entries[slot].timestamp_us = timestamp_us;
    ring->entries[slot].detail = detail;

    ring->head = (slot + 1u) % RENEW_BOOT_RING_CAPACITY;
    if (ring->count < RENEW_BOOT_RING_CAPACITY) {
        ring->count++;
    }
    ring->total_recorded++;
}

bool renew_boot_ring_get(const struct renew_boot_ring *ring,
                         uint32_t index_from_oldest,
                         struct renew_boot_entry *out)
{
    if (!ring || !out || ring->count == 0u ||
        ring->count > RENEW_BOOT_RING_CAPACITY ||
        ring->head >= RENEW_BOOT_RING_CAPACITY ||
        index_from_oldest >= ring->count) {
        return false;
    }
    uint32_t oldest = (ring->head + RENEW_BOOT_RING_CAPACITY - ring->count) %
                      RENEW_BOOT_RING_CAPACITY;
    uint32_t slot = (oldest + index_from_oldest) % RENEW_BOOT_RING_CAPACITY;
    *out = ring->entries[slot];
    return true;
}

bool renew_boot_ring_latest(const struct renew_boot_ring *ring,
                            struct renew_boot_entry *out)
{
    if (!ring || !out || ring->count == 0u) {
        return false;
    }
    return renew_boot_ring_get(ring, ring->count - 1u, out);
}

bool renew_boot_ring_serialize(const struct renew_boot_ring *ring,
                               uint8_t sector[RENEW_BOOT_SECTOR_SIZE])
{
    if (!ring || !sector ||
        ring->head >= RENEW_BOOT_RING_CAPACITY ||
        ring->count > RENEW_BOOT_RING_CAPACITY) {
        return false;
    }

    zero_bytes(sector, RENEW_BOOT_SECTOR_SIZE);
    put_le32(sector + 0, RENEW_BOOT_RING_MAGIC);
    put_le16(sector + 4, (uint16_t)RENEW_BOOT_RING_VERSION);
    put_le16(sector + 6, (uint16_t)RENEW_BOOT_RING_CAPACITY);
    put_le32(sector + 8, ring->boot_seq);
    put_le32(sector + 12, ring->head);
    put_le32(sector + 16, ring->count);
    put_le32(sector + 20, ring->total_recorded);

    for (uint32_t i = 0; i < RENEW_BOOT_RING_CAPACITY; ++i) {
        size_t off = (size_t)RING_HEADER_BYTES + (size_t)i * (size_t)RING_ENTRY_BYTES;
        put_le32(sector + off + 0, ring->entries[i].stage_id);
        put_le32(sector + off + 4, ring->entries[i].timestamp_us);
        put_le32(sector + off + 8, ring->entries[i].detail);
    }

    uint32_t crc = renew_boot_crc32(sector, RING_CRC_OFFSET);
    put_le32(sector + RING_CRC_OFFSET, crc);
    return true;
}

bool renew_boot_ring_deserialize(const uint8_t sector[RENEW_BOOT_SECTOR_SIZE],
                                 struct renew_boot_ring *out)
{
    if (!sector || !out) {
        return false;
    }

    uint32_t magic = get_le32(sector + 0);
    uint16_t version = get_le16(sector + 4);
    uint16_t capacity = get_le16(sector + 6);
    if (magic != RENEW_BOOT_RING_MAGIC ||
        version != (uint16_t)RENEW_BOOT_RING_VERSION ||
        capacity != (uint16_t)RENEW_BOOT_RING_CAPACITY) {
        return false;
    }

    uint32_t stored_crc = get_le32(sector + RING_CRC_OFFSET);
    uint32_t computed_crc = renew_boot_crc32(sector, RING_CRC_OFFSET);
    if (stored_crc != computed_crc) {
        return false;
    }

    uint32_t boot_seq = get_le32(sector + 8);
    uint32_t head = get_le32(sector + 12);
    uint32_t count = get_le32(sector + 16);
    uint32_t total_recorded = get_le32(sector + 20);
    if (head >= RENEW_BOOT_RING_CAPACITY ||
        count > RENEW_BOOT_RING_CAPACITY ||
        total_recorded < count) {
        return false;
    }

    out->boot_seq = boot_seq;
    out->head = head;
    out->count = count;
    out->total_recorded = total_recorded;
    for (uint32_t i = 0; i < RENEW_BOOT_RING_CAPACITY; ++i) {
        size_t off = (size_t)RING_HEADER_BYTES + (size_t)i * (size_t)RING_ENTRY_BYTES;
        out->entries[i].stage_id = get_le32(sector + off + 0);
        out->entries[i].timestamp_us = get_le32(sector + off + 4);
        out->entries[i].detail = get_le32(sector + off + 8);
    }
    return true;
}

/* -------------------------------------------------------------------------
 * A/B safe-boot slot controller
 * ------------------------------------------------------------------------- */

enum {
    AB_PAYLOAD_BYTES = 32,
    AB_SECTOR_CRC_OFFSET = 508
};

static uint32_t ab_clamp_max_attempts(uint32_t max_attempts)
{
    if (max_attempts == 0u) {
        return RENEW_AB_DEFAULT_MAX_ATTEMPTS;
    }
    if (max_attempts > RENEW_AB_MAX_ATTEMPTS_LIMIT) {
        return RENEW_AB_MAX_ATTEMPTS_LIMIT;
    }
    return max_attempts;
}

static void ab_encode_payload(const struct renew_ab_state *st, uint8_t buf[AB_PAYLOAD_BYTES])
{
    put_le32(buf + 0, st->magic);
    put_le32(buf + 4, st->version);
    put_le32(buf + 8, st->active_slot);
    put_le32(buf + 12, st->pending_trial);
    put_le32(buf + 16, st->boot_attempts);
    put_le32(buf + 20, st->max_attempts);
    put_le32(buf + 24, st->candidate_gen);
    put_le32(buf + 28, st->last_error);
}

static uint32_t ab_compute_crc(const struct renew_ab_state *st)
{
    uint8_t buf[AB_PAYLOAD_BYTES];
    ab_encode_payload(st, buf);
    return renew_boot_crc32(buf, sizeof(buf));
}

static void ab_seal(struct renew_ab_state *st)
{
    st->magic = RENEW_AB_MAGIC;
    st->version = RENEW_AB_VERSION;
    st->crc32 = ab_compute_crc(st);
}

static void ab_reset_to_good(struct renew_ab_state *st,
                             uint32_t max_attempts,
                             uint32_t candidate_gen,
                             uint32_t error_code)
{
    st->active_slot = (uint32_t)SLOT_GOOD;
    st->pending_trial = 0u;
    st->boot_attempts = 0u;
    st->max_attempts = ab_clamp_max_attempts(max_attempts);
    st->candidate_gen = candidate_gen;
    st->last_error = error_code;
    ab_seal(st);
}

void renew_ab_init(struct renew_ab_state *st, uint32_t max_attempts)
{
    if (!st) {
        return;
    }
    ab_reset_to_good(st, max_attempts, 0u, (uint32_t)RENEW_AB_ERR_NONE);
}

bool renew_ab_validate(const struct renew_ab_state *st)
{
    if (!st) {
        return false;
    }
    if (st->magic != RENEW_AB_MAGIC || st->version != RENEW_AB_VERSION) {
        return false;
    }
    if (st->active_slot != (uint32_t)SLOT_GOOD &&
        st->active_slot != (uint32_t)SLOT_CANDIDATE) {
        return false;
    }
    if (st->pending_trial > 1u) {
        return false;
    }
    if (st->max_attempts == 0u || st->max_attempts > RENEW_AB_MAX_ATTEMPTS_LIMIT) {
        return false;
    }
    if (st->crc32 != ab_compute_crc(st)) {
        return false;
    }
    return true;
}

enum renew_boot_slot renew_ab_select_slot(struct renew_ab_state *st)
{
    if (!st) {
        return SLOT_GOOD;
    }
    if (!renew_ab_validate(st)) {
        ab_reset_to_good(st, RENEW_AB_DEFAULT_MAX_ATTEMPTS, 0u, (uint32_t)RENEW_AB_ERR_CORRUPT);
        return SLOT_GOOD;
    }
    if (st->pending_trial != 0u) {
        if (st->boot_attempts >= st->max_attempts) {
            ab_reset_to_good(st,
                             st->max_attempts,
                             st->candidate_gen,
                             (uint32_t)RENEW_AB_ERR_ATTEMPTS_EXHAUSTED);
            return SLOT_GOOD;
        }
        st->boot_attempts++;
        st->active_slot = (uint32_t)SLOT_CANDIDATE;
        ab_seal(st);
        return SLOT_CANDIDATE;
    }
    return (st->active_slot == (uint32_t)SLOT_CANDIDATE) ? SLOT_CANDIDATE : SLOT_GOOD;
}

bool renew_ab_commit_ok(struct renew_ab_state *st)
{
    if (!renew_ab_validate(st)) {
        return false;
    }
    st->pending_trial = 0u;
    st->boot_attempts = 0u;
    st->last_error = (uint32_t)RENEW_AB_ERR_NONE;
    ab_seal(st);
    return true;
}

bool renew_ab_stage_candidate(struct renew_ab_state *st, uint32_t max_attempts)
{
    if (!st) {
        return false;
    }
    uint32_t prev_gen = 0u;
    uint32_t prev_max = RENEW_AB_DEFAULT_MAX_ATTEMPTS;
    if (renew_ab_validate(st)) {
        prev_gen = st->candidate_gen;
        prev_max = st->max_attempts;
    }
    st->active_slot = (uint32_t)SLOT_CANDIDATE;
    st->pending_trial = 1u;
    st->boot_attempts = 0u;
    st->max_attempts = ab_clamp_max_attempts(max_attempts != 0u ? max_attempts : prev_max);
    st->candidate_gen = prev_gen + 1u;
    st->last_error = (uint32_t)RENEW_AB_ERR_NONE;
    ab_seal(st);
    return true;
}

void renew_ab_force_rollback(struct renew_ab_state *st)
{
    if (!st) {
        return;
    }
    uint32_t prev_gen = 0u;
    uint32_t prev_max = RENEW_AB_DEFAULT_MAX_ATTEMPTS;
    if (renew_ab_validate(st)) {
        prev_gen = st->candidate_gen;
        prev_max = st->max_attempts;
    }
    ab_reset_to_good(st, prev_max, prev_gen, (uint32_t)RENEW_AB_ERR_FORCED_ROLLBACK);
}

bool renew_ab_serialize(const struct renew_ab_state *st,
                        uint8_t sector[RENEW_BOOT_SECTOR_SIZE])
{
    if (!sector || !renew_ab_validate(st)) {
        return false;
    }
    zero_bytes(sector, RENEW_BOOT_SECTOR_SIZE);
    ab_encode_payload(st, sector);
    put_le32(sector + AB_PAYLOAD_BYTES, st->crc32);
    uint32_t sector_crc = renew_boot_crc32(sector, AB_SECTOR_CRC_OFFSET);
    put_le32(sector + AB_SECTOR_CRC_OFFSET, sector_crc);
    return true;
}

bool renew_ab_deserialize(const uint8_t sector[RENEW_BOOT_SECTOR_SIZE],
                          struct renew_ab_state *out)
{
    if (!sector || !out) {
        return false;
    }
    uint32_t stored_sector_crc = get_le32(sector + AB_SECTOR_CRC_OFFSET);
    uint32_t computed_sector_crc = renew_boot_crc32(sector, AB_SECTOR_CRC_OFFSET);
    if (stored_sector_crc != computed_sector_crc) {
        return false;
    }

    struct renew_ab_state tmp;
    tmp.magic = get_le32(sector + 0);
    tmp.version = get_le32(sector + 4);
    tmp.active_slot = get_le32(sector + 8);
    tmp.pending_trial = get_le32(sector + 12);
    tmp.boot_attempts = get_le32(sector + 16);
    tmp.max_attempts = get_le32(sector + 20);
    tmp.candidate_gen = get_le32(sector + 24);
    tmp.last_error = get_le32(sector + 28);
    tmp.crc32 = get_le32(sector + 32);

    if (!renew_ab_validate(&tmp)) {
        return false;
    }
    *out = tmp;
    return true;
}

/* -------------------------------------------------------------------------
 * RGB565 2px framebuffer boot progress strip painter
 * ------------------------------------------------------------------------- */

void renew_boot_paint_progress(uint16_t *fb, int stage)
{
    if (!fb) {
        return;
    }

    uint16_t fill_color = RENEW_BOOT_COLOR_FILL;
    int filled_px;
    if (stage < 0) {
        fill_color = RENEW_BOOT_COLOR_ERROR;
        filled_px = RENEW_FB_WIDTH;
    } else {
        int clamped = stage;
        if (clamped >= (int)BOOT_STAGE_READY) {
            clamped = (int)BOOT_STAGE_READY;
        }
        filled_px = ((clamped + 1) * RENEW_FB_WIDTH) / (int)BOOT_STAGE_COUNT;
    }

    for (int y = 0; y < RENEW_BOOT_STRIP_HEIGHT; ++y) {
        uint16_t *row = fb + y * RENEW_FB_WIDTH;
        for (int x = 0; x < filled_px; ++x) {
            row[x] = fill_color;
        }
        for (int x = filled_px; x < RENEW_FB_WIDTH; ++x) {
            row[x] = RENEW_BOOT_COLOR_RAIL;
        }
    }
}

/* -------------------------------------------------------------------------
 * Live single-line scrolling RGB565 boot console
 * ------------------------------------------------------------------------- */

static const char bc_alphabet[] = "0123456789ABCDEFGHIJKLMNOPQRSTUVWXYZ-+:./_=[]()<>#*";
static const uint8_t bc_glyphs[][7] = {
    {14, 17, 19, 21, 25, 17, 14}, {4, 12, 4, 4, 4, 4, 14},
    {14, 17, 1, 2, 4, 8, 31},     {30, 1, 1, 14, 1, 1, 30},
    {2, 6, 10, 18, 31, 2, 2},     {31, 16, 16, 30, 1, 1, 30},
    {14, 16, 16, 30, 17, 17, 14}, {31, 1, 2, 4, 8, 8, 8},
    {14, 17, 17, 14, 17, 17, 14}, {14, 17, 17, 15, 1, 1, 14},
    {14, 17, 17, 31, 17, 17, 17}, {30, 17, 17, 30, 17, 17, 30},
    {14, 17, 16, 16, 16, 17, 14}, {30, 17, 17, 17, 17, 17, 30},
    {31, 16, 16, 30, 16, 16, 31}, {31, 16, 16, 30, 16, 16, 16},
    {14, 17, 16, 23, 17, 17, 15}, {17, 17, 17, 31, 17, 17, 17},
    {14, 4, 4, 4, 4, 4, 14},      {7, 2, 2, 2, 2, 18, 12},
    {17, 18, 20, 24, 20, 18, 17}, {16, 16, 16, 16, 16, 16, 31},
    {17, 27, 21, 21, 17, 17, 17}, {17, 25, 21, 19, 17, 17, 17},
    {14, 17, 17, 17, 17, 17, 14}, {30, 17, 17, 30, 16, 16, 16},
    {14, 17, 17, 17, 21, 18, 13}, {30, 17, 17, 30, 20, 18, 17},
    {15, 16, 16, 14, 1, 1, 30},   {31, 4, 4, 4, 4, 4, 4},
    {17, 17, 17, 17, 17, 17, 14}, {17, 17, 17, 17, 17, 10, 4},
    {17, 17, 17, 21, 21, 21, 10}, {17, 17, 10, 4, 10, 17, 17},
    {17, 17, 10, 4, 4, 4, 4},     {31, 1, 2, 4, 8, 16, 31},
    {0, 0, 0, 31, 0, 0, 0},       {0, 4, 4, 31, 4, 4, 0},
    {0, 4, 4, 0, 4, 4, 0},        {0, 0, 0, 0, 0, 6, 6},
    {1, 2, 2, 4, 8, 8, 16},       {0, 0, 0, 0, 0, 0, 31},
    {0, 0, 31, 0, 31, 0, 0},      {14, 8, 8, 8, 8, 8, 14},
    {14, 2, 2, 2, 2, 2, 14},      {2, 4, 8, 8, 8, 4, 2},
    {8, 4, 2, 2, 2, 4, 8},        {2, 4, 8, 16, 8, 4, 2},
    {8, 4, 2, 1, 2, 4, 8},        {10, 31, 10, 10, 31, 10, 0},
    {0, 21, 14, 31, 14, 21, 0},
};

static void bc_draw_row(uint16_t *fb, unsigned y0, const char *text,
                        uint16_t bg, uint16_t fg, uint16_t accent)
{
    if (!fb || y0 + RENEW_CONSOLE_ROW_H > (unsigned)RENEW_FB_HEIGHT) {
        return;
    }
    for (unsigned dy = 0; dy < RENEW_CONSOLE_ROW_H; ++dy) {
        uint16_t *row = fb + (y0 + dy) * (unsigned)RENEW_FB_WIDTH;
        for (unsigned x = 0; x < (unsigned)RENEW_FB_WIDTH; ++x) {
            row[x] = (x < 2u) ? accent : bg;
        }
    }
    unsigned x = 4u;
    for (unsigned c = 0; text[c] && c < RENEW_CONSOLE_COLS; ++c, x += 6u) {
        char ch = text[c];
        if (ch >= 'a' && ch <= 'z') {
            ch = (char)(ch - ('a' - 'A'));
        }
        if (ch == ' ') {
            continue;
        }
        unsigned idx = 0;
        while (bc_alphabet[idx] && bc_alphabet[idx] != ch) {
            ++idx;
        }
        if (!bc_alphabet[idx]) {
            continue;
        }
        uint16_t color = (c < 8u && bg == 0x0000u) ? 0xad55u : fg;
        for (unsigned gy = 0; gy < 7u; ++gy) {
            uint8_t bits = bc_glyphs[idx][gy];
            uint16_t *dst = fb + (y0 + gy + 1u) * (unsigned)RENEW_FB_WIDTH + x;
            for (unsigned gx = 0; gx < 5u; ++gx) {
                if (bits & (16u >> gx)) {
                    dst[gx] = color;
                }
            }
        }
    }
}

void renew_boot_console_init(struct renew_boot_console *con)
{
    if (!con) {
        return;
    }
    for (unsigned r = 0; r < RENEW_CONSOLE_ROWS; ++r) {
        con->lines[r][0] = '\0';
    }
    con->total_lines = 0u;
    con->t0_us = 0u;
    con->started = 0u;
}

void renew_boot_console_log(struct renew_boot_console *con, uint32_t now_us,
                            const char *msg, uint16_t *fb)
{
    if (!con) {
        return;
    }
    if (!con->started) {
        con->started = 1u;
        con->t0_us = now_us;
    }
    uint32_t dt_ms = (now_us - con->t0_us) / 1000u;
    uint32_t sec = dt_ms / 1000u;
    uint32_t cs = (dt_ms % 1000u) / 10u;

    unsigned slot = (unsigned)(con->total_lines % RENEW_CONSOLE_ROWS);
    char *dst = con->lines[slot];
    dst[0] = '[';
    dst[1] = (char)('0' + (sec / 10u) % 10u);
    dst[2] = (char)('0' + (sec % 10u));
    dst[3] = '.';
    dst[4] = (char)('0' + (cs / 10u) % 10u);
    dst[5] = (char)('0' + (cs % 10u));
    dst[6] = ']';
    dst[7] = ' ';
    unsigned pos = 8u;
    if (msg) {
        for (const char *s = msg; *s && pos < RENEW_CONSOLE_COLS; ++s) {
            dst[pos++] = *s;
        }
    }
    dst[pos] = '\0';
    con->total_lines++;

    if (fb) {
        if (con->total_lines == 1u) {
            bc_draw_row(fb, 0u, "RENEWOS LIVE BOOT LOG", 0x0240u, 0xffffu, 0x07e0u);
        }
        bc_draw_row(fb, (1u + slot) * RENEW_CONSOLE_ROW_H, dst, 0x0000u, 0xffffu, 0x07e0u);
        unsigned next = (slot + 1u) % RENEW_CONSOLE_ROWS;
        bc_draw_row(fb, (1u + next) * RENEW_CONSOLE_ROW_H, "--- NEXT ---", 0x18e3u, 0xad55u, 0x18e3u);
    }
}

void renew_boot_console_render(const struct renew_boot_console *con, uint16_t *fb)
{
    if (!con || !fb) {
        return;
    }
    bc_draw_row(fb, 0u, "RENEWOS LIVE BOOT LOG", 0x0240u, 0xffffu, 0x07e0u);
    unsigned visible = (con->total_lines < RENEW_CONSOLE_ROWS)
                           ? (unsigned)con->total_lines
                           : RENEW_CONSOLE_ROWS;
    for (unsigned r = 0; r < RENEW_CONSOLE_ROWS; ++r) {
        const char *txt = (r < visible) ? con->lines[r] : "";
        bc_draw_row(fb, (1u + r) * RENEW_CONSOLE_ROW_H, txt, 0x0000u, 0xffffu,
                    (r < visible) ? 0x07e0u : 0x0000u);
    }
}
