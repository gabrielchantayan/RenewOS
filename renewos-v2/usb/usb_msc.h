/* SPDX-License-Identifier: GPL-3.0-only */
#ifndef RENEWOS_V2_USB_MSC_H
#define RENEWOS_V2_USB_MSC_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

/* USB 2.0 identity: keep Apple VID/PID 0x05ac:0x1261 so `reprise debug`
 * keeps finding the device on EP0 while exposing a pure MSC BOT interface. */
#define RENEW_USB_VID                 0x05ACu
#define RENEW_USB_PID                 0x1261u
#define RENEW_USB_BCD_USB_2_0         0x0200u
#define RENEW_USB_BCD_DEVICE          0x0200u

/* USB descriptor types (USB 2.0 Chapter 9). */
#define RENEW_USB_DT_DEVICE           0x01u
#define RENEW_USB_DT_CONFIG           0x02u
#define RENEW_USB_DT_STRING           0x03u
#define RENEW_USB_DT_INTERFACE        0x04u
#define RENEW_USB_DT_ENDPOINT         0x05u
#define RENEW_USB_DT_DEVICE_QUALIFIER 0x06u
#define RENEW_USB_DT_OTHER_SPEED_CFG  0x07u

/* USB Mass Storage Bulk-Only Transport class codes. */
#define RENEW_USB_CLASS_MSC           0x08u
#define RENEW_USB_SUBCLASS_SCSI       0x06u
#define RENEW_USB_PROTO_BOT           0x50u

/* USB endpoint attributes / directions. */
#define RENEW_USB_EP_DIR_IN           0x80u
#define RENEW_USB_EP_XFER_BULK        0x02u

/* USB configuration bmAttributes. */
#define RENEW_USB_CFG_ATTR_BASE       0x80u
#define RENEW_USB_CFG_ATTR_SELFPOWER  0x40u

/* Standard descriptor sizes for pure single-config MSC BOT. */
#define RENEW_USB_DEVICE_DESC_LEN     18u
#define RENEW_USB_QUALIFIER_DESC_LEN  10u
#define RENEW_USB_CONFIG_DESC_LEN     9u
#define RENEW_USB_IFACE_DESC_LEN      9u
#define RENEW_USB_EP_DESC_LEN         7u
#define RENEW_USB_MSC_CONFIG_TOTAL_LEN \
    (RENEW_USB_CONFIG_DESC_LEN + RENEW_USB_IFACE_DESC_LEN + 2u * RENEW_USB_EP_DESC_LEN)

/* String descriptor indices. */
#define RENEW_USB_STR_IDX_LANGID       0u
#define RENEW_USB_STR_IDX_MANUFACTURER 1u
#define RENEW_USB_STR_IDX_PRODUCT      2u
#define RENEW_USB_STR_IDX_SERIAL       3u

/* Default USB strings and fixed-width SCSI INQUIRY identity. Host driver
 * selection must be verified separately from descriptor enumeration. */
#define RENEW_USB_MANUFACTURER_STR    "RenewOS"
#define RENEW_USB_PRODUCT_STR         "RenewOS media player"
#define RENEW_USB_DEFAULT_SERIAL_STR  "000000000000"

#define RENEW_SCSI_VENDOR_ID          "RenewOS "
#define RENEW_SCSI_PRODUCT_ID         "Internal Storage"
#define RENEW_SCSI_PRODUCT_REV        "2.00"

/* USB MSC BOT class-specific control requests. */
#define RENEW_MSC_REQ_GET_MAX_LUN     0xFEu
#define RENEW_MSC_REQ_BULK_RESET      0xFFu

/* USB MSC BOT wire framing constants. */
#define RENEW_MSC_CBW_SIGNATURE       0x43425355u /* "USBC" */
#define RENEW_MSC_CSW_SIGNATURE       0x53425355u /* "USBS" */
#define RENEW_MSC_CBW_LEN             31u
#define RENEW_MSC_CSW_LEN             13u

#define RENEW_MSC_CSW_PASSED          0x00u
#define RENEW_MSC_CSW_FAILED          0x01u
#define RENEW_MSC_CSW_PHASE_ERROR     0x02u

/* SCSI opcodes handled by the BOT command parser. */
#define RENEW_SCSI_TEST_UNIT_READY    0x00u
#define RENEW_SCSI_REQUEST_SENSE      0x03u
#define RENEW_SCSI_INQUIRY            0x12u
#define RENEW_SCSI_START_STOP_UNIT    0x1Bu
#define RENEW_SCSI_PREVENT_ALLOW_REM  0x1Eu
#define RENEW_SCSI_READ_CAPACITY_10   0x25u
#define RENEW_SCSI_READ_10            0x28u
#define RENEW_SCSI_WRITE_10           0x2Au

/* SCSI response lengths. */
#define RENEW_SCSI_INQUIRY_LEN        36u
#define RENEW_SCSI_SENSE_LEN          18u
#define RENEW_SCSI_CAPACITY_10_LEN    8u

/* SCSI Sense Keys & ASC/ASCQ codes. */
#define RENEW_SENSE_NO_SENSE          0x00u
#define RENEW_SENSE_NOT_READY         0x02u
#define RENEW_SENSE_MEDIUM_ERROR      0x03u
#define RENEW_SENSE_ILLEGAL_REQUEST   0x05u
#define RENEW_SENSE_UNIT_ATTENTION    0x06u

#define RENEW_ASC_NO_ERROR            0x00u
#define RENEW_ASC_INVALID_COMMAND     0x20u
#define RENEW_ASC_LBA_OUT_OF_RANGE    0x21u
#define RENEW_ASC_INVALID_FIELD_CDB   0x24u
#define RENEW_ASC_MEDIUM_NOT_PRESENT  0x3Au

/* Watchdog trial timeout bounds (milliseconds). */
#define RENEW_USB_TRIAL_DEFAULT_MS    10000u
#define RENEW_USB_TRIAL_MIN_MS        1000u
#define RENEW_USB_TRIAL_MAX_MS        60000u

/* --------------------------------------------------------------------------
 * Descriptor builders (pure single-configuration USB 2.0 MSC BOT)
 * -------------------------------------------------------------------------- */

struct renew_usb_msc_desc_cfg {
    uint16_t id_vendor;    /* 0 -> RENEW_USB_VID (0x05ac) */
    uint16_t id_product;   /* 0 -> RENEW_USB_PID (0x1261) */
    uint16_t bcd_device;   /* 0 -> RENEW_USB_BCD_DEVICE */
    uint8_t ep_in;         /* 0 -> 0x81 (bit 7 forced to 1) */
    uint8_t ep_out;        /* 0 -> 0x02 (bit 7 forced to 0) */
    uint8_t max_power_2ma; /* 0 -> 250 (500 mA) */
    bool high_speed;       /* true -> 512B bulk MPS, false -> 64B bulk MPS */
    bool has_serial;       /* true -> iSerialNumber = 3, false -> 0 */
};

/* Build 18-byte USB 2.0 Device Descriptor with bNumConfigurations = 1. */
size_t renew_usb_build_device_desc(uint8_t *out, size_t cap,
                                   const struct renew_usb_msc_desc_cfg *cfg);

/* Build 10-byte USB 2.0 Device Qualifier Descriptor (bNumConfigurations = 1). */
size_t renew_usb_build_qualifier_desc(uint8_t *out, size_t cap);

/* Build 32-byte pure MSC BOT Configuration Descriptor (Config + Interface +
 * Bulk IN + Bulk OUT). Set other_speed=true for OTHER_SPEED_CONFIGURATION (0x07). */
size_t renew_usb_build_config_desc(uint8_t *out, size_t cap,
                                   const struct renew_usb_msc_desc_cfg *cfg,
                                   bool other_speed);

/* Build a UTF-16LE USB String Descriptor (bLength, 0x03, UTF-16LE code units)
 * from a UTF-8 C string. Returns total bytes written, or 0 on error. */
size_t renew_usb_build_string_desc(uint8_t *out, size_t cap, const char *utf8);

/* Build a standard string descriptor by index:
 *   0 -> US English LANGID (0x0409)
 *   1 -> "RenewOS"
 *   2 -> "RenewOS media player"
 *   3 -> serial (or RENEW_USB_DEFAULT_SERIAL_STR if NULL)
 * Returns total bytes written, or 0 if index is unknown or cap is too small. */
size_t renew_usb_get_string_desc(uint8_t index, const char *serial,
                                 uint8_t *out, size_t cap);

/* Build 36-byte SCSI INQUIRY response (defaults to "RenewOS " /
 * "Internal Storage" / "2.00" for any NULL argument). */
void renew_scsi_build_inquiry(uint8_t out[RENEW_SCSI_INQUIRY_LEN],
                              const char *vendor, const char *product,
                              const char *revision);

/* --------------------------------------------------------------------------
 * Live-testable USB mode watchdog (auto-reverts to stock on timeout)
 * -------------------------------------------------------------------------- */

enum renew_usb_mode {
    RENEW_USB_MODE_STOCK = 0,
    RENEW_USB_MODE_PURE_MSC = 1,
};

enum renew_usb_trial_state {
    RENEW_USB_TRIAL_IDLE = 0,
    RENEW_USB_TRIAL_ACTIVE = 1,
    RENEW_USB_TRIAL_COMMITTED = 2,
    RENEW_USB_TRIAL_REVERTED = 3,
};

struct renew_usb_trial {
    enum renew_usb_mode active_mode;
    enum renew_usb_trial_state state;
    uint32_t start_ms;
    uint32_t timeout_ms;
    uint32_t trial_token;
    uint32_t revert_count;
    bool host_enumerated;
};

/* Initialize watchdog in stock USB mode. */
void renew_usb_trial_init(struct renew_usb_trial *trial);

/* Begin a bounded pure-MSC trial. Returns a non-zero token for explicit
 * host ACKs; ordinary desktop hosts use the configuration handshake below. */
uint32_t renew_usb_trial_begin(struct renew_usb_trial *trial, uint32_t now_ms,
                               uint32_t timeout_ms);

/* Note that host completed SET_CONFIGURATION during the active trial. */
void renew_usb_trial_note_enumerated(struct renew_usb_trial *trial);

/* Commit on a successful native SET_CONFIGURATION(1) whose SETUP packet
 * arrived before the deadline. This confirms enumeration, not mounting. */
bool renew_usb_trial_accept_configuration(struct renew_usb_trial *trial,
                                          uint32_t received_ms);

/* Poll watchdog timer. Returns true iff the trial just timed out and
 * automatically reverted to RENEW_USB_MODE_STOCK (caller must re-enumerate). */
bool renew_usb_trial_poll(struct renew_usb_trial *trial, uint32_t now_ms);

/* Host ACK to commit pure-MSC mode. Checks deadline first; returns true only
 * if active, not expired, and token matches. If expired, auto-reverts to stock. */
bool renew_usb_trial_ack(struct renew_usb_trial *trial, uint32_t token,
                         uint32_t now_ms);

/* Immediately revert to stock USB mode (manual abort or transport fault). */
void renew_usb_trial_revert(struct renew_usb_trial *trial);

/* Remaining milliseconds before auto-revert while ACTIVE, or 0 otherwise. */
uint32_t renew_usb_trial_remaining_ms(const struct renew_usb_trial *trial,
                                      uint32_t now_ms);

/* True when pure-MSC descriptors should be served (ACTIVE or COMMITTED). */
bool renew_usb_trial_is_pure_msc(const struct renew_usb_trial *trial);

/* --------------------------------------------------------------------------
 * SCSI Bulk-Only Transport (BOT) command parser & eject/disconnect state
 * -------------------------------------------------------------------------- */

enum renew_msc_disconnect_kind {
    RENEW_MSC_DISCONNECT_NONE = 0,
    RENEW_MSC_DISCONNECT_CLEAN_EJECT = 1, /* Host sent START_STOP_UNIT eject first */
    RENEW_MSC_DISCONNECT_UNSOLICITED = 2, /* Cable pull / drop without host eject */
};

enum renew_msc_action {
    RENEW_MSC_ACTION_STALL_RECOVERY = 0, /* Invalid CBW: stall bulk EPs until BOT reset */
    RENEW_MSC_ACTION_SEND_CSW = 1,       /* No data stage; send CSW immediately */
    RENEW_MSC_ACTION_DATA_IN = 2,        /* Send inline response data, then CSW */
    RENEW_MSC_ACTION_READ_BLOCKS = 3,    /* Read lba..lba+count to host, then CSW */
    RENEW_MSC_ACTION_WRITE_BLOCKS = 4,   /* Receive lba..lba+count from host, then CSW */
};

/* Event bitmask emitted by renew_msc_handle_cbw(). */
#define RENEW_MSC_EVENT_NONE          0u
#define RENEW_MSC_EVENT_HOST_EJECT    (1u << 0)
#define RENEW_MSC_EVENT_UNIT_STOPPED  (1u << 1)
#define RENEW_MSC_EVENT_UNIT_STARTED  (1u << 2)
#define RENEW_MSC_EVENT_LOCK_CHANGED  (1u << 3)

struct renew_msc_sense {
    uint8_t key;
    uint8_t asc;
    uint8_t ascq;
    uint32_t info;
};

struct renew_msc_state {
    uint64_t total_blocks;
    uint32_t block_size;
    const char *vendor;   /* NULL -> "RenewOS " */
    const char *product;  /* NULL -> "Internal Storage" */
    const char *revision; /* NULL -> "2.00" */

    bool connected;
    bool medium_present;
    bool host_ejected;
    bool unit_stopped;
    bool medium_locked;
    bool need_reset_recovery;

    enum renew_msc_disconnect_kind last_disconnect;
    struct renew_msc_sense sense;
};

struct renew_msc_cbw {
    uint32_t signature;
    uint32_t tag;
    uint32_t data_transfer_length;
    uint8_t flags;
    uint8_t lun;
    uint8_t cb_length;
    uint8_t cb[16];
};

struct renew_msc_result {
    enum renew_msc_action action;
    uint32_t events;
    uint32_t csw_tag;
    uint32_t csw_residue;
    uint8_t csw_status;
    bool stall_data_ep;

    /* Valid for RENEW_MSC_ACTION_DATA_IN (INQUIRY, SENSE, READ_CAPACITY_10). */
    uint8_t data[RENEW_SCSI_INQUIRY_LEN];
    uint32_t data_len;

    /* Valid for RENEW_MSC_ACTION_READ_BLOCKS / WRITE_BLOCKS. */
    uint32_t lba;
    uint32_t block_count;
};

struct renew_msc_setup {
    uint8_t bm_request_type;
    uint8_t b_request;
    uint16_t w_value;
    uint16_t w_index;
    uint16_t w_length;
};

/* Initialize MSC BOT state for a single-LUN block device. */
void renew_msc_init(struct renew_msc_state *st, uint64_t total_blocks,
                    uint32_t block_size);

/* Notify USB connection established (SET_CONFIGURATION received). */
void renew_msc_on_connect(struct renew_msc_state *st);

/* Notify USB bus reset while still physically attached. */
void renew_msc_on_bus_reset(struct renew_msc_state *st);

/* Notify USB disconnect / VBUS drop. Cleanly classifies whether the host
 * already ejected the volume vs an unsolicited disconnect. */
enum renew_msc_disconnect_kind renew_msc_on_disconnect(struct renew_msc_state *st);

/* Handle USB MSC BOT class-specific EP0 control request (GET_MAX_LUN /
 * BULK_ONLY_MASS_STORAGE_RESET) for interface `iface_num`.
 * Returns true if handled (writes response length to *out_len). */
bool renew_msc_handle_control(struct renew_msc_state *st, uint8_t iface_num,
                              const struct renew_msc_setup *setup,
                              uint8_t *out, size_t out_cap, size_t *out_len);

/* Parse a raw 31-byte CBW into struct renew_msc_cbw. Returns false if invalid. */
bool renew_msc_parse_cbw(const uint8_t *raw, size_t raw_len,
                         struct renew_msc_cbw *cbw);

/* Process a raw CBW packet and populate *res (including CSW fields and any
 * inline SCSI response payload). */
void renew_msc_handle_cbw(struct renew_msc_state *st, const uint8_t *raw_cbw,
                          size_t raw_len, struct renew_msc_result *res);

/* Encode a 13-byte BOT Command Status Wrapper (CSW). */
void renew_msc_encode_csw(uint8_t out[RENEW_MSC_CSW_LEN], uint32_t tag,
                          uint32_t residue, uint8_t status);

#endif /* RENEWOS_V2_USB_MSC_H */
