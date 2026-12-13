/* SPDX-License-Identifier: GPL-3.0-only */
#include "usb_debug_proto.h"

/* Nibble lookup table for reflected IEEE 802.3 CRC32 (poly 0xEDB88320).
 * 64 bytes of .rodata — 4x faster than bit-by-bit while staying tiny on ARM. */
static const uint32_t crc32_nibble_lut[16] = {
    0x00000000u, 0x1DB71064u, 0x3B6E20C8u, 0x26D930ACu,
    0x76DC4190u, 0x6B6B51F4u, 0x4DB26158u, 0x5005713Cu,
    0xEDB88320u, 0xF00F9344u, 0xD6D6A3E8u, 0xCB61B38Cu,
    0x9B64C2B0u, 0x86D3D2D4u, 0xA00AE278u, 0xBDBDF21Cu,
};

static void byte_zero(uint8_t *dst, size_t n)
{
    for (size_t i = 0; i < n; i++)
        dst[i] = 0;
}

static void byte_copy(uint8_t *dst, const uint8_t *src, size_t n)
{
    for (size_t i = 0; i < n; i++)
        dst[i] = src[i];
}

static size_t cstr_len(const char *s)
{
    size_t n = 0;
    while (s && s[n] != '\0')
        n++;
    return n;
}

static void wr_le16(uint8_t *dst, uint16_t v)
{
    dst[0] = (uint8_t)(v & 0xFFu);
    dst[1] = (uint8_t)((v >> 8) & 0xFFu);
}

static void wr_le32(uint8_t *dst, uint32_t v)
{
    dst[0] = (uint8_t)(v & 0xFFu);
    dst[1] = (uint8_t)((v >> 8) & 0xFFu);
    dst[2] = (uint8_t)((v >> 16) & 0xFFu);
    dst[3] = (uint8_t)((v >> 24) & 0xFFu);
}

static uint16_t rd_le16(const uint8_t *src)
{
    return (uint16_t)(((uint16_t)src[0]) | ((uint16_t)src[1] << 8));
}

static uint32_t rd_le32(const uint8_t *src)
{
    return ((uint32_t)src[0]) | ((uint32_t)src[1] << 8) |
           ((uint32_t)src[2] << 16) | ((uint32_t)src[3] << 24);
}

uint32_t renew_dbg_crc32_init(void)
{
    return 0xFFFFFFFFu;
}

uint32_t renew_dbg_crc32_update(uint32_t crc, const uint8_t *data, size_t len)
{
    if (!data)
        return crc;
    for (size_t i = 0; i < len; i++) {
        crc ^= (uint32_t)data[i];
        crc = (crc >> 4) ^ crc32_nibble_lut[crc & 0x0Fu];
        crc = (crc >> 4) ^ crc32_nibble_lut[crc & 0x0Fu];
    }
    return crc;
}

uint32_t renew_dbg_crc32_final(uint32_t crc)
{
    return crc ^ 0xFFFFFFFFu;
}

uint32_t renew_dbg_crc32(const uint8_t *data, size_t len)
{
    return renew_dbg_crc32_final(renew_dbg_crc32_update(renew_dbg_crc32_init(), data, len));
}

bool renew_dbg_validate_path(const char *path, size_t len)
{
    if (!path || len == 0u || len > RENEW_DBG_MAX_DST_PATH)
        return false;

    /* Reject leading or trailing path separators. */
    if (path[0] == '/' || path[0] == '\\' ||
        path[len - 1u] == '/' || path[len - 1u] == '\\')
        return false;

    size_t seg_start = 0u;
    for (size_t i = 0u; i <= len; i++) {
        bool at_end = (i == len);
        uint8_t ch = at_end ? 0u : (uint8_t)path[i];
        bool is_sep = at_end || ch == '/' || ch == '\\';

        if (!at_end) {
            if (ch < 0x20u || ch == 0x7Fu || ch == ':')
                return false;
        }

        if (is_sep) {
            size_t seg_len = i - seg_start;
            if (seg_len == 0u)
                return false;
            if (seg_len == 1u && path[seg_start] == '.')
                return false;
            if (seg_len == 2u && path[seg_start] == '.' && path[seg_start + 1u] == '.')
                return false;
            seg_start = i + 1u;
        }
    }
    return true;
}

void renew_dbg_init(struct renew_dbg_ctx *ctx, const struct renew_dbg_ops *ops,
                    uint8_t *log_buf, size_t log_cap)
{
    if (!ctx)
        return;

    byte_zero((uint8_t *)ctx, sizeof(*ctx));
    if (ops)
        ctx->ops = *ops;
    ctx->log_buf = log_buf;
    ctx->log_cap = log_buf ? log_cap : 0u;
    ctx->state = RENEW_DBG_STATE_IDLE;
    ctx->last_error = RENEW_DBG_OK;
    ctx->crc_state = renew_dbg_crc32_init();
}

void renew_dbg_log_write(struct renew_dbg_ctx *ctx, const uint8_t *data, size_t len)
{
    if (!ctx || !ctx->log_buf || ctx->log_cap == 0u || !data || len == 0u)
        return;

    size_t cap = ctx->log_cap;
    if (len >= cap) {
        /* Only the last `cap` bytes survive in the ring. */
        if (len > cap || ctx->log_len > 0u)
            ctx->log_wrapped = true;
        byte_copy(ctx->log_buf, &data[len - cap], cap);
        ctx->log_head = 0u;
        ctx->log_len = cap;
        return;
    }

    size_t tail = ctx->log_head + ctx->log_len;
    if (tail >= cap)
        tail -= cap;

    for (size_t i = 0u; i < len; i++) {
        ctx->log_buf[tail] = data[i];
        tail++;
        if (tail == cap)
            tail = 0u;
        if (ctx->log_len < cap) {
            ctx->log_len++;
        } else {
            ctx->log_head++;
            if (ctx->log_head == cap)
                ctx->log_head = 0u;
            ctx->log_wrapped = true;
        }
    }
}

static void cleanup_open_staging(struct renew_dbg_ctx *ctx)
{
    if (ctx->file_handle) {
        if (ctx->ops.file_close)
            ctx->ops.file_close(ctx->ops.user, ctx->file_handle);
        ctx->file_handle = NULL;
    }
    if (ctx->tmp_path[0] != '\0' && ctx->ops.file_delete) {
        ctx->ops.file_delete(ctx->ops.user, ctx->tmp_path);
    }
    ctx->tmp_path[0] = '\0';
    ctx->dst_path[0] = '\0';
}

static int fail_transfer(struct renew_dbg_ctx *ctx, int err, bool abort_staging)
{
    if (abort_staging) {
        cleanup_open_staging(ctx);
        ctx->state = RENEW_DBG_STATE_ERROR;
    }
    ctx->last_error = err;
    return err;
}

static int handle_status(const struct renew_dbg_ctx *ctx, uint16_t w_length,
                         uint8_t *out, size_t out_cap, size_t *out_len)
{
    if (!out || out_cap < RENEW_DBG_STATUS_LEN || w_length < RENEW_DBG_STATUS_LEN)
        return RENEW_DBG_ERR_INVALID_ARG;

    uint8_t flags = 0u;
    if (ctx->reboot_pending)
        flags |= RENEW_DBG_STATUS_REBOOT_PEND;
    if (ctx->log_wrapped)
        flags |= RENEW_DBG_STATUS_LOG_WRAPPED;

    uint32_t reported_crc = (ctx->state == RENEW_DBG_STATE_OPEN)
                                ? renew_dbg_crc32_final(ctx->crc_state)
                                : ctx->last_final_crc32;

    wr_le32(&out[0], RENEW_DBG_STATUS_MAGIC);
    wr_le16(&out[4], RENEW_DBG_PROTO_VERSION);
    out[6] = (uint8_t)ctx->state;
    out[7] = flags;
    wr_le32(&out[8], (uint32_t)ctx->last_error);
    wr_le32(&out[12], ctx->session_id);
    wr_le32(&out[16], ctx->expected_size);
    wr_le32(&out[20], ctx->bytes_received);
    wr_le32(&out[24], reported_crc);
    wr_le32(&out[28], (uint32_t)ctx->log_len);
    wr_le32(&out[32], ctx->reboot_pending ? (uint32_t)ctx->reboot_mode : 0u);

    *out_len = RENEW_DBG_STATUS_LEN;
    return RENEW_DBG_OK;
}

static int handle_file_open(struct renew_dbg_ctx *ctx,
                            const uint8_t *in_data, size_t in_len)
{
    if (!ctx->ops.file_open_temp || !ctx->ops.file_write ||
        !ctx->ops.file_close || !ctx->ops.file_rename || !ctx->ops.file_delete)
        return fail_transfer(ctx, RENEW_DBG_ERR_NO_BACKEND, false);

    if (ctx->state == RENEW_DBG_STATE_OPEN)
        return fail_transfer(ctx, RENEW_DBG_ERR_BUSY, false);

    if (!in_data || in_len < RENEW_DBG_OPEN_HEADER_LEN)
        return fail_transfer(ctx, RENEW_DBG_ERR_INVALID_ARG, false);

    uint32_t expected_size = rd_le32(&in_data[0]);
    uint32_t expected_crc32 = rd_le32(&in_data[4]);
    uint32_t open_flags = rd_le32(&in_data[8]);
    uint16_t path_len = rd_le16(&in_data[12]);
    uint16_t reserved = rd_le16(&in_data[14]);

    if (reserved != 0u || (size_t)path_len != in_len - RENEW_DBG_OPEN_HEADER_LEN)
        return fail_transfer(ctx, RENEW_DBG_ERR_INVALID_ARG, false);

    const char *path_ptr = (const char *)&in_data[RENEW_DBG_OPEN_HEADER_LEN];
    if (!renew_dbg_validate_path(path_ptr, path_len))
        return fail_transfer(ctx, RENEW_DBG_ERR_BAD_PATH, false);

    /* Construct dst_path and staging tmp_path (<dst_path>.tmp). */
    byte_copy((uint8_t *)ctx->dst_path, (const uint8_t *)path_ptr, path_len);
    ctx->dst_path[path_len] = '\0';

    byte_copy((uint8_t *)ctx->tmp_path, (const uint8_t *)path_ptr, path_len);
    byte_copy((uint8_t *)&ctx->tmp_path[path_len],
              (const uint8_t *)RENEW_DBG_TMP_SUFFIX, RENEW_DBG_TMP_SUFFIX_LEN);
    ctx->tmp_path[path_len + RENEW_DBG_TMP_SUFFIX_LEN] = '\0';

    void *handle = NULL;
    if (ctx->ops.file_open_temp(ctx->ops.user, ctx->tmp_path, &handle) != 0 || !handle) {
        ctx->dst_path[0] = '\0';
        ctx->tmp_path[0] = '\0';
        return fail_transfer(ctx, RENEW_DBG_ERR_IO, false);
    }

    ctx->session_id++;
    if (ctx->session_id == 0u)
        ctx->session_id = 1u;

    ctx->file_handle = handle;
    ctx->expected_size = expected_size;
    ctx->expected_crc32 = expected_crc32;
    ctx->open_flags = open_flags;
    ctx->bytes_received = 0u;
    ctx->next_seq = 0u;
    ctx->crc_state = renew_dbg_crc32_init();
    ctx->state = RENEW_DBG_STATE_OPEN;
    ctx->last_error = RENEW_DBG_OK;
    return RENEW_DBG_OK;
}

static int handle_file_data(struct renew_dbg_ctx *ctx, uint16_t seq,
                            uint16_t session_lo,
                            const uint8_t *in_data, size_t in_len)
{
    if (ctx->state != RENEW_DBG_STATE_OPEN || !ctx->file_handle)
        return fail_transfer(ctx, RENEW_DBG_ERR_NOT_OPEN, false);

    if (session_lo != (uint16_t)(ctx->session_id & 0xFFFFu))
        return fail_transfer(ctx, RENEW_DBG_ERR_BAD_SESSION, false);

    if (seq != (uint16_t)(ctx->next_seq & 0xFFFFu))
        return fail_transfer(ctx, RENEW_DBG_ERR_BAD_SEQ, false);

    if (!in_data || in_len == 0u)
        return fail_transfer(ctx, RENEW_DBG_ERR_INVALID_ARG, false);

    uint32_t remaining = ctx->expected_size - ctx->bytes_received;
    if (in_len > (size_t)remaining)
        return fail_transfer(ctx, RENEW_DBG_ERR_SIZE_MISMATCH, false);

    if (ctx->ops.file_write(ctx->ops.user, ctx->file_handle, in_data, in_len) != 0)
        return fail_transfer(ctx, RENEW_DBG_ERR_IO, true);

    ctx->crc_state = renew_dbg_crc32_update(ctx->crc_state, in_data, in_len);
    ctx->bytes_received += (uint32_t)in_len;
    ctx->next_seq++;
    ctx->last_error = RENEW_DBG_OK;
    return RENEW_DBG_OK;
}

static int verify_disk_readback(struct renew_dbg_ctx *ctx, uint32_t expected_crc32)
{
    if (!ctx->ops.file_read)
        return RENEW_DBG_OK;

    uint8_t scratch[256];
    uint32_t offset = 0u;
    uint32_t crc = renew_dbg_crc32_init();

    while (offset < ctx->expected_size) {
        size_t want = (size_t)(ctx->expected_size - offset);
        if (want > sizeof(scratch))
            want = sizeof(scratch);
        size_t got = 0u;
        if (ctx->ops.file_read(ctx->ops.user, ctx->file_handle, offset,
                               scratch, want, &got) != 0 ||
            got == 0u || got > want) {
            return RENEW_DBG_ERR_IO;
        }
        crc = renew_dbg_crc32_update(crc, scratch, got);
        offset += (uint32_t)got;
    }

    if (renew_dbg_crc32_final(crc) != expected_crc32)
        return RENEW_DBG_ERR_CRC_MISMATCH;
    return RENEW_DBG_OK;
}

static int handle_file_commit(struct renew_dbg_ctx *ctx, uint16_t session_lo,
                              const uint8_t *in_data, size_t in_len)
{
    if (ctx->state != RENEW_DBG_STATE_OPEN || !ctx->file_handle)
        return fail_transfer(ctx, RENEW_DBG_ERR_NOT_OPEN, false);

    if (session_lo != (uint16_t)(ctx->session_id & 0xFFFFu))
        return fail_transfer(ctx, RENEW_DBG_ERR_BAD_SESSION, false);

    if (in_len != 0u && in_len != 4u)
        return fail_transfer(ctx, RENEW_DBG_ERR_INVALID_ARG, false);

    if (in_len == 4u) {
        if (!in_data)
            return fail_transfer(ctx, RENEW_DBG_ERR_INVALID_ARG, false);
        uint32_t confirm_crc = rd_le32(in_data);
        if (confirm_crc != ctx->expected_crc32)
            return fail_transfer(ctx, RENEW_DBG_ERR_CRC_MISMATCH, true);
    }

    uint32_t final_crc = renew_dbg_crc32_final(ctx->crc_state);
    ctx->last_final_crc32 = final_crc;

    /* Verify exact byte count BEFORE closing/renaming. */
    if (ctx->bytes_received != ctx->expected_size)
        return fail_transfer(ctx, RENEW_DBG_ERR_SIZE_MISMATCH, true);

    /* Verify streaming CRC32 BEFORE closing/renaming. */
    if (final_crc != ctx->expected_crc32)
        return fail_transfer(ctx, RENEW_DBG_ERR_CRC_MISMATCH, true);

    if (ctx->ops.file_sync && ctx->ops.file_sync(ctx->ops.user, ctx->file_handle) != 0)
        return fail_transfer(ctx, RENEW_DBG_ERR_IO, true);

    /* Optional storage readback verification BEFORE atomic rename. */
    int rb_err = verify_disk_readback(ctx, ctx->expected_crc32);
    if (rb_err != RENEW_DBG_OK)
        return fail_transfer(ctx, rb_err, true);

    /* Close staging file before atomic rename. */
    int close_rc = ctx->ops.file_close(ctx->ops.user, ctx->file_handle);
    ctx->file_handle = NULL;
    if (close_rc != 0)
        return fail_transfer(ctx, RENEW_DBG_ERR_IO, true);

    /* Atomic rename staging temp -> destination path. */
    bool overwrite = (ctx->open_flags & RENEW_DBG_OPEN_OVERWRITE) != 0u;
    if (ctx->ops.file_rename(ctx->ops.user, ctx->tmp_path, ctx->dst_path, overwrite) != 0)
        return fail_transfer(ctx, RENEW_DBG_ERR_IO, true);

    ctx->tmp_path[0] = '\0';
    ctx->dst_path[0] = '\0';
    ctx->state = RENEW_DBG_STATE_COMMITTED;
    ctx->last_error = RENEW_DBG_OK;
    return RENEW_DBG_OK;
}

static int handle_file_abort(struct renew_dbg_ctx *ctx)
{
    if (ctx->state == RENEW_DBG_STATE_OPEN)
        cleanup_open_staging(ctx);

    ctx->state = RENEW_DBG_STATE_IDLE;
    ctx->expected_size = 0u;
    ctx->expected_crc32 = 0u;
    ctx->bytes_received = 0u;
    ctx->next_seq = 0u;
    ctx->crc_state = renew_dbg_crc32_init();
    ctx->last_error = RENEW_DBG_ERR_ABORTED;
    return RENEW_DBG_OK;
}

static int handle_file_delete(struct renew_dbg_ctx *ctx,
                              const uint8_t *in_data, size_t in_len)
{
    if (!ctx->ops.file_delete)
        return fail_transfer(ctx, RENEW_DBG_ERR_NO_BACKEND, false);

    if (ctx->state == RENEW_DBG_STATE_OPEN)
        return fail_transfer(ctx, RENEW_DBG_ERR_BUSY, false);

    if (!in_data || !renew_dbg_validate_path((const char *)in_data, in_len))
        return fail_transfer(ctx, RENEW_DBG_ERR_BAD_PATH, false);

    char path[RENEW_DBG_MAX_PATH];
    byte_copy((uint8_t *)path, in_data, in_len);
    path[in_len] = '\0';

    if (ctx->ops.file_delete(ctx->ops.user, path) != 0)
        return fail_transfer(ctx, RENEW_DBG_ERR_IO, false);

    ctx->last_error = RENEW_DBG_OK;
    return RENEW_DBG_OK;
}

static int handle_boot_log(const struct renew_dbg_ctx *ctx,
                           const struct renew_dbg_setup *setup,
                           uint8_t *out, size_t out_cap, size_t *out_len)
{
    uint32_t offset = ((uint32_t)setup->w_index << 16) | (uint32_t)setup->w_value;
    size_t want = (size_t)setup->w_length;
    if (want > out_cap)
        want = out_cap;

    if (!ctx->log_buf || ctx->log_cap == 0u || offset >= ctx->log_len || want == 0u) {
        *out_len = 0u;
        return RENEW_DBG_OK;
    }
    if (!out)
        return RENEW_DBG_ERR_INVALID_ARG;

    size_t avail = ctx->log_len - (size_t)offset;
    size_t n = want < avail ? want : avail;
    size_t cap = ctx->log_cap;
    size_t pos = ctx->log_head + (size_t)offset;
    if (pos >= cap)
        pos -= cap;

    for (size_t i = 0u; i < n; i++) {
        out[i] = ctx->log_buf[pos];
        pos++;
        if (pos == cap)
            pos = 0u;
    }

    *out_len = n;
    return RENEW_DBG_OK;
}

static int handle_reboot(struct renew_dbg_ctx *ctx, const struct renew_dbg_setup *setup)
{
    if (setup->w_index != RENEW_DBG_REBOOT_MAGIC)
        return fail_transfer(ctx, RENEW_DBG_ERR_INVALID_ARG, false);

    uint16_t mode = (uint16_t)(setup->w_value & ~RENEW_DBG_REBOOT_FORCE);
    bool force = (setup->w_value & RENEW_DBG_REBOOT_FORCE) != 0u;
    if (mode > RENEW_DBG_REBOOT_SAFE)
        return fail_transfer(ctx, RENEW_DBG_ERR_INVALID_ARG, false);

    if (ctx->state == RENEW_DBG_STATE_OPEN) {
        if (!force)
            return fail_transfer(ctx, RENEW_DBG_ERR_BUSY, false);
        cleanup_open_staging(ctx);
        ctx->state = RENEW_DBG_STATE_IDLE;
    }

    if (ctx->ops.request_reboot && ctx->ops.request_reboot(ctx->ops.user, mode) != 0)
        return fail_transfer(ctx, RENEW_DBG_ERR_IO, false);

    ctx->reboot_pending = true;
    ctx->reboot_mode = mode;
    ctx->last_error = RENEW_DBG_OK;
    return RENEW_DBG_OK;
}

int renew_dbg_handle_ep0(struct renew_dbg_ctx *ctx,
                         const struct renew_dbg_setup *setup,
                         const uint8_t *in_data, size_t in_len,
                         uint8_t *out_data, size_t out_cap, size_t *out_len)
{
    if (!ctx || !setup)
        return RENEW_DBG_ERR_INVALID_ARG;

    if (out_len)
        *out_len = 0u;

    bool is_in = (setup->bm_request_type == RENEW_DBG_BMREQ_IN);
    bool is_out = (setup->bm_request_type == RENEW_DBG_BMREQ_OUT);
    if (!is_in && !is_out)
        return RENEW_DBG_ERR_UNHANDLED;

    switch (setup->b_request) {
    case RENEW_DBG_REQ_STATUS:
        if (!is_in || !out_len)
            return RENEW_DBG_ERR_INVALID_ARG;
        return handle_status(ctx, setup->w_length, out_data, out_cap, out_len);

    case RENEW_DBG_REQ_BOOT_LOG:
        if (!is_in || !out_len)
            return RENEW_DBG_ERR_INVALID_ARG;
        return handle_boot_log(ctx, setup, out_data, out_cap, out_len);

    case RENEW_DBG_REQ_FILE_OPEN:
        if (!is_out || in_len != setup->w_length)
            return fail_transfer(ctx, RENEW_DBG_ERR_INVALID_ARG, false);
        return handle_file_open(ctx, in_data, in_len);

    case RENEW_DBG_REQ_FILE_DATA:
        if (!is_out || in_len != setup->w_length)
            return fail_transfer(ctx, RENEW_DBG_ERR_INVALID_ARG, false);
        return handle_file_data(ctx, setup->w_value, setup->w_index, in_data, in_len);

    case RENEW_DBG_REQ_FILE_COMMIT:
        if (!is_out || in_len != setup->w_length)
            return fail_transfer(ctx, RENEW_DBG_ERR_INVALID_ARG, false);
        return handle_file_commit(ctx, setup->w_index, in_data, in_len);

    case RENEW_DBG_REQ_FILE_ABORT:
        if (!is_out || setup->w_length != 0u)
            return fail_transfer(ctx, RENEW_DBG_ERR_INVALID_ARG, false);
        return handle_file_abort(ctx);

    case RENEW_DBG_REQ_FILE_DELETE:
        if (!is_out || in_len != setup->w_length)
            return fail_transfer(ctx, RENEW_DBG_ERR_INVALID_ARG, false);
        return handle_file_delete(ctx, in_data, in_len);

    case RENEW_DBG_REQ_REBOOT:
        if (!is_out || setup->w_length != 0u)
            return fail_transfer(ctx, RENEW_DBG_ERR_INVALID_ARG, false);
        return handle_reboot(ctx, setup);

    default:
        return RENEW_DBG_ERR_UNHANDLED;
    }
}

size_t renew_dbg_encode_open(uint8_t *out, size_t cap, uint32_t expected_size,
                             uint32_t expected_crc32, uint32_t flags,
                             const char *path)
{
    size_t path_len = cstr_len(path);
    if (!out || !renew_dbg_validate_path(path, path_len))
        return 0u;

    size_t total = RENEW_DBG_OPEN_HEADER_LEN + path_len;
    if (cap < total)
        return 0u;

    wr_le32(&out[0], expected_size);
    wr_le32(&out[4], expected_crc32);
    wr_le32(&out[8], flags);
    wr_le16(&out[12], (uint16_t)path_len);
    wr_le16(&out[14], 0u);
    byte_copy(&out[RENEW_DBG_OPEN_HEADER_LEN], (const uint8_t *)path, path_len);
    return total;
}

bool renew_dbg_decode_status(const uint8_t *buf, size_t len,
                             struct renew_dbg_status *out)
{
    if (!buf || !out || len < RENEW_DBG_STATUS_LEN)
        return false;

    uint32_t magic = rd_le32(&buf[0]);
    if (magic != RENEW_DBG_STATUS_MAGIC)
        return false;

    out->magic = magic;
    out->version = rd_le16(&buf[4]);
    out->state = buf[6];
    out->flags = buf[7];
    out->last_error = (int32_t)rd_le32(&buf[8]);
    out->session_id = rd_le32(&buf[12]);
    out->expected_size = rd_le32(&buf[16]);
    out->bytes_received = rd_le32(&buf[20]);
    out->running_crc32 = rd_le32(&buf[24]);
    out->boot_log_len = rd_le32(&buf[28]);
    out->reboot_mode = rd_le32(&buf[32]);
    return true;
}
