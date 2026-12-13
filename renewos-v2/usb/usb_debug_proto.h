/* SPDX-License-Identifier: GPL-3.0-only */
#ifndef RENEWOS_V2_USB_DEBUG_PROTO_H
#define RENEWOS_V2_USB_DEBUG_PROTO_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

/* USB EP0 bmRequestType values (Vendor, Device recipient — no interface claim
 * required, so the host's mass-storage driver can keep the MSC interface). */
#define RENEW_DBG_BMREQ_OUT           0x40u
#define RENEW_DBG_BMREQ_IN            0xC0u

/* Vendor EP0 request codes (0xF0..0xF7; disjoint from legacy 0xD0..0xE8). */
#define RENEW_DBG_REQ_STATUS          0xF0u /* IN:  36-byte status snapshot */
#define RENEW_DBG_REQ_FILE_OPEN       0xF1u /* OUT: open staged file transfer */
#define RENEW_DBG_REQ_FILE_DATA       0xF2u /* OUT: write sequenced chunk */
#define RENEW_DBG_REQ_FILE_COMMIT     0xF3u /* OUT: verify CRC32 + atomic rename */
#define RENEW_DBG_REQ_FILE_ABORT      0xF4u /* OUT: abort & unlink staging file */
#define RENEW_DBG_REQ_FILE_DELETE     0xF5u /* OUT: delete validated path */
#define RENEW_DBG_REQ_BOOT_LOG        0xF6u /* IN:  read chronological boot log */
#define RENEW_DBG_REQ_REBOOT          0xF7u /* OUT: schedule device reboot */

/* Wire constants. */
#define RENEW_DBG_STATUS_MAGIC        0x42444E52u /* "RNDB" LE */
#define RENEW_DBG_PROTO_VERSION       1u
#define RENEW_DBG_STATUS_LEN          36u
#define RENEW_DBG_OPEN_HEADER_LEN     16u
#define RENEW_DBG_MAX_PATH            192u
#define RENEW_DBG_TMP_SUFFIX          ".tmp"
#define RENEW_DBG_TMP_SUFFIX_LEN      4u
#define RENEW_DBG_MAX_DST_PATH        (RENEW_DBG_MAX_PATH - RENEW_DBG_TMP_SUFFIX_LEN - 1u)

/* FILE_OPEN flags. */
#define RENEW_DBG_OPEN_OVERWRITE      (1u << 0)

/* STATUS flags. */
#define RENEW_DBG_STATUS_REBOOT_PEND  (1u << 0)
#define RENEW_DBG_STATUS_LOG_WRAPPED  (1u << 1)

/* REBOOT confirmation magic (in wIndex) and modes (in wValue). */
#define RENEW_DBG_REBOOT_MAGIC        0xB007u
#define RENEW_DBG_REBOOT_NORMAL       0u
#define RENEW_DBG_REBOOT_DISK_MODE    1u
#define RENEW_DBG_REBOOT_DFU          2u
#define RENEW_DBG_REBOOT_SAFE         3u
#define RENEW_DBG_REBOOT_FORCE        0x8000u

/* Protocol error codes (0 = OK, negative = failure). */
enum renew_dbg_err {
    RENEW_DBG_OK = 0,
    RENEW_DBG_ERR_UNHANDLED = -1,
    RENEW_DBG_ERR_INVALID_ARG = -2,
    RENEW_DBG_ERR_BAD_PATH = -3,
    RENEW_DBG_ERR_BUSY = -4,
    RENEW_DBG_ERR_NOT_OPEN = -5,
    RENEW_DBG_ERR_BAD_SESSION = -6,
    RENEW_DBG_ERR_BAD_SEQ = -7,
    RENEW_DBG_ERR_SIZE_MISMATCH = -8,
    RENEW_DBG_ERR_CRC_MISMATCH = -9,
    RENEW_DBG_ERR_IO = -10,
    RENEW_DBG_ERR_ABORTED = -11,
    RENEW_DBG_ERR_NO_BACKEND = -12,
};

enum renew_dbg_state {
    RENEW_DBG_STATE_IDLE = 0,
    RENEW_DBG_STATE_OPEN = 1,
    RENEW_DBG_STATE_COMMITTED = 2,
    RENEW_DBG_STATE_ERROR = 3,
};

struct renew_dbg_setup {
    uint8_t bm_request_type;
    uint8_t b_request;
    uint16_t w_value;
    uint16_t w_index;
    uint16_t w_length;
};

/* Platform/filesystem callbacks — completely decoupled from OSOS hooks. */
struct renew_dbg_ops {
    void *user;
    int (*file_open_temp)(void *user, const char *tmp_path, void **out_handle);
    int (*file_write)(void *user, void *handle, const uint8_t *buf, size_t len);
    /* Optional: if non-NULL, COMMIT reads back the staging file and verifies
     * on-disk CRC32 before closing and renaming over dst_path. */
    int (*file_read)(void *user, void *handle, uint32_t offset, uint8_t *buf,
                     size_t len, size_t *out_read);
    int (*file_sync)(void *user, void *handle);
    int (*file_close)(void *user, void *handle);
    int (*file_rename)(void *user, const char *tmp_path, const char *dst_path,
                       bool overwrite);
    int (*file_delete)(void *user, const char *path);
    int (*request_reboot)(void *user, uint16_t mode);
};

struct renew_dbg_status {
    uint32_t magic;
    uint16_t version;
    uint8_t state;
    uint8_t flags;
    int32_t last_error;
    uint32_t session_id;
    uint32_t expected_size;
    uint32_t bytes_received;
    uint32_t running_crc32;
    uint32_t boot_log_len;
    uint32_t reboot_mode;
};

struct renew_dbg_ctx {
    struct renew_dbg_ops ops;

    /* File-transfer state machine. */
    enum renew_dbg_state state;
    int32_t last_error;
    uint32_t session_id;
    uint32_t expected_size;
    uint32_t expected_crc32;
    uint32_t open_flags;
    uint32_t bytes_received;
    uint32_t next_seq;
    uint32_t crc_state;
    uint32_t last_final_crc32;
    void *file_handle;
    char dst_path[RENEW_DBG_MAX_PATH];
    char tmp_path[RENEW_DBG_MAX_PATH];

    /* Caller-owned ring buffer for boot log storage. */
    uint8_t *log_buf;
    size_t log_cap;
    size_t log_head;
    size_t log_len;
    bool log_wrapped;

    /* Latched reboot request (actual reset runs after EP0 status ACK). */
    bool reboot_pending;
    uint16_t reboot_mode;
};

/* IEEE 802.3 CRC32 (reflected polynomial 0xEDB88320). */
uint32_t renew_dbg_crc32_init(void);
uint32_t renew_dbg_crc32_update(uint32_t crc, const uint8_t *data, size_t len);
uint32_t renew_dbg_crc32_final(uint32_t crc);
uint32_t renew_dbg_crc32(const uint8_t *data, size_t len);

/* Initialize protocol context with platform ops and optional boot-log ring. */
void renew_dbg_init(struct renew_dbg_ctx *ctx, const struct renew_dbg_ops *ops,
                    uint8_t *log_buf, size_t log_cap);

/* Append bytes into the chronological boot-log ring buffer. */
void renew_dbg_log_write(struct renew_dbg_ctx *ctx, const uint8_t *data, size_t len);

/* Validate a relative target path (no leading/trailing slash, no empty
 * segments, no "." or "..", no ':', no control chars, fits with ".tmp"). */
bool renew_dbg_validate_path(const char *path, size_t len);

/* Dispatch an EP0 vendor control transfer.
 * - For OUT requests: `in_data`/`in_len` holds host payload.
 * - For IN requests: writes reply into `out_data` (up to `out_cap`) and sets `*out_len`.
 * Returns RENEW_DBG_OK on success, RENEW_DBG_ERR_UNHANDLED if request is not
 * a RenewOS debug vendor request, or a negative enum renew_dbg_err on rejection. */
int renew_dbg_handle_ep0(struct renew_dbg_ctx *ctx,
                         const struct renew_dbg_setup *setup,
                         const uint8_t *in_data, size_t in_len,
                         uint8_t *out_data, size_t out_cap, size_t *out_len);

/* Encode a FILE_OPEN OUT payload. Returns payload byte length, or 0 on error. */
size_t renew_dbg_encode_open(uint8_t *out, size_t cap, uint32_t expected_size,
                             uint32_t expected_crc32, uint32_t flags,
                             const char *path);

/* Decode a 36-byte STATUS IN payload. Returns false if malformed. */
bool renew_dbg_decode_status(const uint8_t *buf, size_t len,
                             struct renew_dbg_status *out);

#endif /* RENEWOS_V2_USB_DEBUG_PROTO_H */
