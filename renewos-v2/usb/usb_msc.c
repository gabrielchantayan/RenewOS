/* SPDX-License-Identifier: GPL-3.0-only */
#include "usb_msc.h"

static void wr_le16(uint8_t *dst, uint16_t v)
{
    dst[0] = (uint8_t)(v & 0xFFu);
    dst[1] = (uint8_t)((v >> 8) & 0xFFu);
}

#ifndef RENEW_USB_NATIVE_BOT
static void byte_zero(uint8_t *dst, size_t n)
{
    for (size_t i = 0; i < n; i++)
        dst[i] = 0;
}

static void wr_le32(uint8_t *dst, uint32_t v)
{
    dst[0] = (uint8_t)(v & 0xFFu);
    dst[1] = (uint8_t)((v >> 8) & 0xFFu);
    dst[2] = (uint8_t)((v >> 16) & 0xFFu);
    dst[3] = (uint8_t)((v >> 24) & 0xFFu);
}

static uint32_t rd_le32(const uint8_t *src)
{
    return ((uint32_t)src[0]) | ((uint32_t)src[1] << 8) |
           ((uint32_t)src[2] << 16) | ((uint32_t)src[3] << 24);
}

static void wr_be32(uint8_t *dst, uint32_t v)
{
    dst[0] = (uint8_t)((v >> 24) & 0xFFu);
    dst[1] = (uint8_t)((v >> 16) & 0xFFu);
    dst[2] = (uint8_t)((v >> 8) & 0xFFu);
    dst[3] = (uint8_t)(v & 0xFFu);
}

static uint16_t rd_be16(const uint8_t *src)
{
    return (uint16_t)(((uint16_t)src[0] << 8) | (uint16_t)src[1]);
}

static uint32_t rd_be32(const uint8_t *src)
{
    return ((uint32_t)src[0] << 24) | ((uint32_t)src[1] << 16) |
           ((uint32_t)src[2] << 8) | ((uint32_t)src[3]);
}

static uint32_t min_u32(uint32_t a, uint32_t b)
{
    return a < b ? a : b;
}

static void copy_ascii_padded(uint8_t *dst, size_t len, const char *src)
{
    size_t i = 0;
    if (src) {
        while (i < len && src[i] != '\0') {
            dst[i] = (uint8_t)src[i];
            i++;
        }
    }
    while (i < len) {
        dst[i++] = (uint8_t)' ';
    }
}
#endif

/* --------------------------------------------------------------------------
 * USB 2.0 pure single-configuration MSC BOT descriptor builders
 * -------------------------------------------------------------------------- */

size_t renew_usb_build_device_desc(uint8_t *out, size_t cap,
                                   const struct renew_usb_msc_desc_cfg *cfg)
{
    if (!out || cap < RENEW_USB_DEVICE_DESC_LEN)
        return 0;

    uint16_t vid = (cfg && cfg->id_vendor) ? cfg->id_vendor : RENEW_USB_VID;
    uint16_t pid = (cfg && cfg->id_product) ? cfg->id_product : RENEW_USB_PID;
    uint16_t bcd_dev = (cfg && cfg->bcd_device) ? cfg->bcd_device : RENEW_USB_BCD_DEVICE;
    bool has_serial = cfg ? cfg->has_serial : true;

    out[0] = RENEW_USB_DEVICE_DESC_LEN;
    out[1] = RENEW_USB_DT_DEVICE;
    wr_le16(&out[2], RENEW_USB_BCD_USB_2_0);
    out[4] = 0x00u; /* bDeviceClass: per-interface */
    out[5] = 0x00u; /* bDeviceSubClass */
    out[6] = 0x00u; /* bDeviceProtocol */
    out[7] = 64u;   /* bMaxPacketSize0 */
    wr_le16(&out[8], vid);
    wr_le16(&out[10], pid);
    wr_le16(&out[12], bcd_dev);
    out[14] = RENEW_USB_STR_IDX_MANUFACTURER;
    out[15] = RENEW_USB_STR_IDX_PRODUCT;
    out[16] = has_serial ? RENEW_USB_STR_IDX_SERIAL : 0u;
    out[17] = 1u; /* bNumConfigurations: strictly 1 (pure MSC, no Apple HID/Audio) */

    return RENEW_USB_DEVICE_DESC_LEN;
}

size_t renew_usb_build_qualifier_desc(uint8_t *out, size_t cap)
{
    if (!out || cap < RENEW_USB_QUALIFIER_DESC_LEN)
        return 0;

    out[0] = RENEW_USB_QUALIFIER_DESC_LEN;
    out[1] = RENEW_USB_DT_DEVICE_QUALIFIER;
    wr_le16(&out[2], RENEW_USB_BCD_USB_2_0);
    out[4] = 0x00u;
    out[5] = 0x00u;
    out[6] = 0x00u;
    out[7] = 64u;
    out[8] = 1u; /* bNumConfigurations = 1 */
    out[9] = 0u; /* bReserved */

    return RENEW_USB_QUALIFIER_DESC_LEN;
}

size_t renew_usb_build_config_desc(uint8_t *out, size_t cap,
                                   const struct renew_usb_msc_desc_cfg *cfg,
                                   bool other_speed)
{
    if (!out || cap < RENEW_USB_MSC_CONFIG_TOTAL_LEN)
        return 0;

    uint8_t ep_in = (cfg && (cfg->ep_in & 0x0Fu)) ? (uint8_t)(cfg->ep_in | RENEW_USB_EP_DIR_IN)
                                                  : 0x81u;
    uint8_t ep_out = (cfg && (cfg->ep_out & 0x0Fu)) ? (uint8_t)(cfg->ep_out & 0x0Fu) : 0x02u;
    uint8_t max_power = (cfg && cfg->max_power_2ma) ? cfg->max_power_2ma : 250u;
    bool hs = cfg ? cfg->high_speed : true;
    if (other_speed)
        hs = !hs;
    uint16_t mps = hs ? 512u : 64u;

    /* Configuration descriptor (9 bytes) */
    out[0] = RENEW_USB_CONFIG_DESC_LEN;
    out[1] = other_speed ? RENEW_USB_DT_OTHER_SPEED_CFG : RENEW_USB_DT_CONFIG;
    wr_le16(&out[2], RENEW_USB_MSC_CONFIG_TOTAL_LEN);
    out[4] = 1u; /* bNumInterfaces: strictly 1 (pure MSC BOT) */
    out[5] = 1u; /* bConfigurationValue */
    out[6] = 0u; /* iConfiguration */
    out[7] = RENEW_USB_CFG_ATTR_BASE | RENEW_USB_CFG_ATTR_SELFPOWER;
    out[8] = max_power;

    /* Interface 0 descriptor (9 bytes): MSC / SCSI Transparent / BOT */
    uint8_t *iface = &out[9];
    iface[0] = RENEW_USB_IFACE_DESC_LEN;
    iface[1] = RENEW_USB_DT_INTERFACE;
    iface[2] = 0u; /* bInterfaceNumber */
    iface[3] = 0u; /* bAlternateSetting */
    iface[4] = 2u; /* bNumEndpoints: Bulk IN + Bulk OUT */
    iface[5] = RENEW_USB_CLASS_MSC;
    iface[6] = RENEW_USB_SUBCLASS_SCSI;
    iface[7] = RENEW_USB_PROTO_BOT;
    iface[8] = 0u; /* iInterface */

    /* Endpoint 1 descriptor (7 bytes): Bulk IN */
    uint8_t *ep1 = &out[18];
    ep1[0] = RENEW_USB_EP_DESC_LEN;
    ep1[1] = RENEW_USB_DT_ENDPOINT;
    ep1[2] = ep_in;
    ep1[3] = RENEW_USB_EP_XFER_BULK;
    wr_le16(&ep1[4], mps);
    ep1[6] = 0u;

    /* Endpoint 2 descriptor (7 bytes): Bulk OUT */
    uint8_t *ep2 = &out[25];
    ep2[0] = RENEW_USB_EP_DESC_LEN;
    ep2[1] = RENEW_USB_DT_ENDPOINT;
    ep2[2] = ep_out;
    ep2[3] = RENEW_USB_EP_XFER_BULK;
    wr_le16(&ep2[4], mps);
    ep2[6] = 0u;

    return RENEW_USB_MSC_CONFIG_TOTAL_LEN;
}

/* Decode one UTF-8 scalar value, advancing *p. Replaces malformed sequences
 * with U+FFFD so descriptor encoding is always deterministic and safe. */
static uint32_t utf8_next(const uint8_t **p)
{
    const uint8_t *s = *p;
    uint8_t c0 = s[0];
    if (c0 < 0x80u) {
        *p = s + 1;
        return c0;
    }
    if ((c0 & 0xE0u) == 0xC0u && (s[1] & 0xC0u) == 0x80u) {
        uint32_t cp = ((uint32_t)(c0 & 0x1Fu) << 6) | (uint32_t)(s[1] & 0x3Fu);
        *p = s + 2;
        return cp >= 0x80u ? cp : 0xFFFDu;
    }
    if ((c0 & 0xF0u) == 0xE0u && (s[1] & 0xC0u) == 0x80u &&
        (s[2] & 0xC0u) == 0x80u) {
        uint32_t cp = ((uint32_t)(c0 & 0x0Fu) << 12) |
                      ((uint32_t)(s[1] & 0x3Fu) << 6) |
                      (uint32_t)(s[2] & 0x3Fu);
        *p = s + 3;
        if (cp < 0x800u || (cp >= 0xD800u && cp <= 0xDFFFu))
            return 0xFFFDu;
        return cp;
    }
    if ((c0 & 0xF8u) == 0xF0u && (s[1] & 0xC0u) == 0x80u &&
        (s[2] & 0xC0u) == 0x80u && (s[3] & 0xC0u) == 0x80u) {
        uint32_t cp = ((uint32_t)(c0 & 0x07u) << 18) |
                      ((uint32_t)(s[1] & 0x3Fu) << 12) |
                      ((uint32_t)(s[2] & 0x3Fu) << 6) |
                      (uint32_t)(s[3] & 0x3Fu);
        *p = s + 4;
        if (cp < 0x10000u || cp > 0x10FFFFu)
            return 0xFFFDu;
        return cp;
    }
    *p = s + 1;
    return 0xFFFDu;
}

size_t renew_usb_build_string_desc(uint8_t *out, size_t cap, const char *utf8)
{
    if (!out || !utf8 || cap < 2u)
        return 0;

    /* USB bLength is uint8_t, and UTF-16LE descriptors are always even length
     * (max 254 bytes = 2 header + 126 UTF-16 code units). */
    size_t max_bytes = cap < 254u ? (cap & ~(size_t)1u) : 254u;
    size_t pos = 2u;
    const uint8_t *p = (const uint8_t *)utf8;

    while (*p != '\0') {
        uint32_t cp = utf8_next(&p);
        if (cp <= 0xFFFFu) {
            if (pos + 2u > max_bytes)
                break;
            wr_le16(&out[pos], (uint16_t)cp);
            pos += 2u;
        } else {
            /* Surrogate pair for supplementary Unicode planes. */
            if (pos + 4u > max_bytes)
                break;
            uint32_t u = cp - 0x10000u;
            uint16_t hi = (uint16_t)(0xD800u | (u >> 10));
            uint16_t lo = (uint16_t)(0xDC00u | (u & 0x3FFu));
            wr_le16(&out[pos], hi);
            wr_le16(&out[pos + 2u], lo);
            pos += 4u;
        }
    }

    out[0] = (uint8_t)pos;
    out[1] = RENEW_USB_DT_STRING;
    return pos;
}

size_t renew_usb_get_string_desc(uint8_t index, const char *serial,
                                 uint8_t *out, size_t cap)
{
    if (!out)
        return 0;

    switch (index) {
    case RENEW_USB_STR_IDX_LANGID:
        if (cap < 4u)
            return 0;
        out[0] = 4u;
        out[1] = RENEW_USB_DT_STRING;
        wr_le16(&out[2], 0x0409u); /* US English */
        return 4u;
    case RENEW_USB_STR_IDX_MANUFACTURER:
        return renew_usb_build_string_desc(out, cap, RENEW_USB_MANUFACTURER_STR);
    case RENEW_USB_STR_IDX_PRODUCT:
        return renew_usb_build_string_desc(out, cap, RENEW_USB_PRODUCT_STR);
    case RENEW_USB_STR_IDX_SERIAL:
        return renew_usb_build_string_desc(
            out, cap, (serial && serial[0] != '\0') ? serial : RENEW_USB_DEFAULT_SERIAL_STR);
    default:
        return 0;
    }
}

#ifndef RENEW_USB_NATIVE_BOT
void renew_scsi_build_inquiry(uint8_t out[RENEW_SCSI_INQUIRY_LEN],
                              const char *vendor, const char *product,
                              const char *revision)
{
    if (!out)
        return;

    byte_zero(out, RENEW_SCSI_INQUIRY_LEN);
    out[0] = 0x00u; /* Direct-access block device */
    out[1] = 0x80u; /* RMB = 1 (removable media) */
    out[2] = 0x04u; /* Version: SPC-2 */
    out[3] = 0x02u; /* Response Data Format: SPC-2/3 */
    out[4] = 0x1Fu; /* Additional Length: 31 (total 36 bytes) */

    copy_ascii_padded(&out[8], 8u, vendor ? vendor : RENEW_SCSI_VENDOR_ID);
    copy_ascii_padded(&out[16], 16u, product ? product : RENEW_SCSI_PRODUCT_ID);
    copy_ascii_padded(&out[32], 4u, revision ? revision : RENEW_SCSI_PRODUCT_REV);
}
#endif

/* --------------------------------------------------------------------------
 * Live-testable USB mode watchdog
 * -------------------------------------------------------------------------- */

void renew_usb_trial_init(struct renew_usb_trial *trial)
{
    if (!trial)
        return;
    trial->active_mode = RENEW_USB_MODE_STOCK;
    trial->state = RENEW_USB_TRIAL_IDLE;
    trial->start_ms = 0;
    trial->timeout_ms = RENEW_USB_TRIAL_DEFAULT_MS;
    trial->trial_token = 0;
    trial->revert_count = 0;
    trial->host_enumerated = false;
}

uint32_t renew_usb_trial_begin(struct renew_usb_trial *trial, uint32_t now_ms,
                               uint32_t timeout_ms)
{
    if (!trial)
        return 0;

    if (timeout_ms == 0u)
        timeout_ms = RENEW_USB_TRIAL_DEFAULT_MS;
    else if (timeout_ms < RENEW_USB_TRIAL_MIN_MS)
        timeout_ms = RENEW_USB_TRIAL_MIN_MS;
    else if (timeout_ms > RENEW_USB_TRIAL_MAX_MS)
        timeout_ms = RENEW_USB_TRIAL_MAX_MS;

    trial->trial_token++;
    if (trial->trial_token == 0u)
        trial->trial_token = 1u;

    trial->active_mode = RENEW_USB_MODE_PURE_MSC;
    trial->state = RENEW_USB_TRIAL_ACTIVE;
    trial->start_ms = now_ms;
    trial->timeout_ms = timeout_ms;
    trial->host_enumerated = false;
    return trial->trial_token;
}

void renew_usb_trial_note_enumerated(struct renew_usb_trial *trial)
{
    if (trial && trial->state == RENEW_USB_TRIAL_ACTIVE)
        trial->host_enumerated = true;
}

bool renew_usb_trial_poll(struct renew_usb_trial *trial, uint32_t now_ms)
{
    if (!trial || trial->state != RENEW_USB_TRIAL_ACTIVE)
        return false;

    uint32_t elapsed = (uint32_t)(now_ms - trial->start_ms);
    if (elapsed >= trial->timeout_ms) {
        trial->active_mode = RENEW_USB_MODE_STOCK;
        trial->state = RENEW_USB_TRIAL_REVERTED;
        trial->revert_count++;
        return true;
    }
    return false;
}

bool renew_usb_trial_accept_configuration(struct renew_usb_trial *trial,
                                          uint32_t received_ms)
{
    if (!trial || trial->state != RENEW_USB_TRIAL_ACTIVE ||
        renew_usb_trial_poll(trial, received_ms))
        return false;
    trial->host_enumerated = true;
    trial->state = RENEW_USB_TRIAL_COMMITTED;
    return true;
}

bool renew_usb_trial_ack(struct renew_usb_trial *trial, uint32_t token,
                         uint32_t now_ms)
{
    if (!trial || trial->state != RENEW_USB_TRIAL_ACTIVE ||
        renew_usb_trial_poll(trial, now_ms) || !token || token != trial->trial_token)
        return false;
    trial->state = RENEW_USB_TRIAL_COMMITTED;
    return true;
}

void renew_usb_trial_revert(struct renew_usb_trial *trial)
{
    if (!trial)
        return;
    if (trial->active_mode != RENEW_USB_MODE_STOCK ||
        trial->state == RENEW_USB_TRIAL_ACTIVE) {
        trial->revert_count++;
    }
    trial->active_mode = RENEW_USB_MODE_STOCK;
    trial->state = RENEW_USB_TRIAL_REVERTED;
}

uint32_t renew_usb_trial_remaining_ms(const struct renew_usb_trial *trial,
                                      uint32_t now_ms)
{
    if (!trial || trial->state != RENEW_USB_TRIAL_ACTIVE)
        return 0;

    uint32_t elapsed = (uint32_t)(now_ms - trial->start_ms);
    if (elapsed >= trial->timeout_ms)
        return 0;
    return trial->timeout_ms - elapsed;
}

bool renew_usb_trial_is_pure_msc(const struct renew_usb_trial *trial)
{
    return trial && trial->active_mode == RENEW_USB_MODE_PURE_MSC;
}

#ifndef RENEW_USB_NATIVE_BOT
/* --------------------------------------------------------------------------
 * SCSI Bulk-Only Transport (BOT) command parser
 * -------------------------------------------------------------------------- */

static void msc_set_sense(struct renew_msc_state *st, uint8_t key, uint8_t asc,
                          uint8_t ascq, uint32_t info)
{
    st->sense.key = key;
    st->sense.asc = asc;
    st->sense.ascq = ascq;
    st->sense.info = info;
}

static void msc_clear_sense(struct renew_msc_state *st)
{
    msc_set_sense(st, RENEW_SENSE_NO_SENSE, RENEW_ASC_NO_ERROR, 0u, 0u);
}

static bool msc_medium_ready(const struct renew_msc_state *st)
{
    return st->medium_present && !st->host_ejected && st->total_blocks > 0u &&
           st->block_size > 0u;
}

void renew_msc_init(struct renew_msc_state *st, uint64_t total_blocks,
                    uint32_t block_size)
{
    if (!st)
        return;

    st->total_blocks = total_blocks;
    st->block_size = block_size;
    st->vendor = NULL;
    st->product = NULL;
    st->revision = NULL;

    st->connected = false;
    st->medium_present = total_blocks > 0u && block_size > 0u;
    st->host_ejected = false;
    st->unit_stopped = false;
    st->medium_locked = false;
    st->need_reset_recovery = false;
    st->last_disconnect = RENEW_MSC_DISCONNECT_NONE;
    msc_clear_sense(st);
}

void renew_msc_on_connect(struct renew_msc_state *st)
{
    if (!st)
        return;
    st->connected = true;
    st->host_ejected = false;
    st->unit_stopped = false;
    st->medium_locked = false;
    st->need_reset_recovery = false;
    st->last_disconnect = RENEW_MSC_DISCONNECT_NONE;
    msc_clear_sense(st);
}

void renew_msc_on_bus_reset(struct renew_msc_state *st)
{
    if (!st)
        return;
    /* A USB bus reset while cabled clears BOT transport stalls, but does NOT
     * fabricate a host eject. */
    st->need_reset_recovery = false;
}

enum renew_msc_disconnect_kind renew_msc_on_disconnect(struct renew_msc_state *st)
{
    if (!st)
        return RENEW_MSC_DISCONNECT_NONE;

    enum renew_msc_disconnect_kind kind;
    if (!st->connected) {
        kind = st->last_disconnect;
    } else if (st->host_ejected) {
        kind = RENEW_MSC_DISCONNECT_CLEAN_EJECT;
    } else {
        kind = RENEW_MSC_DISCONNECT_UNSOLICITED;
    }

    st->connected = false;
    st->medium_locked = false;
    st->need_reset_recovery = false;
    st->last_disconnect = kind;
    return kind;
}

bool renew_msc_handle_control(struct renew_msc_state *st, uint8_t iface_num,
                              const struct renew_msc_setup *setup,
                              uint8_t *out, size_t out_cap, size_t *out_len)
{
    if (!st || !setup || !out_len)
        return false;

    *out_len = 0;

    if (setup->w_index != (uint16_t)iface_num || setup->w_value != 0u)
        return false;

    /* GET_MAX_LUN: bmRequestType = 0xA1 (Dir=IN, Class, Interface) */
    if (setup->bm_request_type == 0xA1u &&
        setup->b_request == RENEW_MSC_REQ_GET_MAX_LUN &&
        setup->w_length == 1u) {
        if (!out || out_cap < 1u)
            return false;
        out[0] = 0u; /* Single LUN (LUN 0) */
        *out_len = 1u;
        return true;
    }

    /* BULK_ONLY_MASS_STORAGE_RESET: bmRequestType = 0x21 (Dir=OUT, Class, Interface) */
    if (setup->bm_request_type == 0x21u &&
        setup->b_request == RENEW_MSC_REQ_BULK_RESET &&
        setup->w_length == 0u) {
        st->need_reset_recovery = false;
        *out_len = 0u;
        return true;
    }

    return false;
}

bool renew_msc_parse_cbw(const uint8_t *raw, size_t raw_len,
                         struct renew_msc_cbw *cbw)
{
    if (!raw || !cbw || raw_len != RENEW_MSC_CBW_LEN)
        return false;

    uint32_t sig = rd_le32(&raw[0]);
    if (sig != RENEW_MSC_CBW_SIGNATURE)
        return false;

    uint8_t flags = raw[12];
    uint8_t lun = raw[13];
    uint8_t cb_len = raw[14];

    /* USB MSC BOT 1.0 Section 6.2.1/6.2.2: reserved bits must be zero,
     * LUN must be 0 (single-LUN device), CB length must be 1..16. */
    if ((flags & 0x7Fu) != 0u)
        return false;
    if (lun != 0u)
        return false;
    if (cb_len < 1u || cb_len > 16u)
        return false;

    cbw->signature = sig;
    cbw->tag = rd_le32(&raw[4]);
    cbw->data_transfer_length = rd_le32(&raw[8]);
    cbw->flags = flags;
    cbw->lun = lun;
    cbw->cb_length = cb_len;
    for (size_t i = 0; i < 16u; i++)
        cbw->cb[i] = raw[15u + i];
    return true;
}

static void msc_fail(struct renew_msc_state *st, struct renew_msc_result *res,
                     uint32_t transfer_len, uint8_t key, uint8_t asc,
                     uint8_t ascq, uint32_t info)
{
    msc_set_sense(st, key, asc, ascq, info);
    res->action = RENEW_MSC_ACTION_SEND_CSW;
    res->csw_status = RENEW_MSC_CSW_FAILED;
    res->csw_residue = transfer_len;
    res->stall_data_ep = (transfer_len > 0u);
}

static void msc_send_data(struct renew_msc_result *res, uint32_t transfer_len,
                          uint32_t data_len)
{
    res->action = RENEW_MSC_ACTION_DATA_IN;
    res->data_len = data_len;
    res->csw_status = RENEW_MSC_CSW_PASSED;
    res->csw_residue = (transfer_len > data_len) ? (transfer_len - data_len) : 0u;
    res->stall_data_ep = false;
}

void renew_msc_handle_cbw(struct renew_msc_state *st, const uint8_t *raw_cbw,
                          size_t raw_len, struct renew_msc_result *res)
{
    if (!st || !res)
        return;

    byte_zero((uint8_t *)res, sizeof(*res));

    struct renew_msc_cbw cbw;
    if (st->need_reset_recovery || !renew_msc_parse_cbw(raw_cbw, raw_len, &cbw)) {
        st->need_reset_recovery = true;
        res->action = RENEW_MSC_ACTION_STALL_RECOVERY;
        res->stall_data_ep = true;
        return;
    }

    res->csw_tag = cbw.tag;
    uint8_t opcode = cbw.cb[0];
    uint32_t xfer_len = cbw.data_transfer_length;

    switch (opcode) {
    case RENEW_SCSI_TEST_UNIT_READY:
        if (msc_medium_ready(st)) {
            msc_clear_sense(st);
            res->action = RENEW_MSC_ACTION_SEND_CSW;
            res->csw_status = RENEW_MSC_CSW_PASSED;
            res->csw_residue = xfer_len;
        } else {
            msc_fail(st, res, xfer_len, RENEW_SENSE_NOT_READY,
                     RENEW_ASC_MEDIUM_NOT_PRESENT, 0u, 0u);
        }
        break;

    case RENEW_SCSI_INQUIRY: {
        /* Reject EVPD/CMDDT page requests we don't expose. */
        if ((cbw.cb[1] & 0x03u) != 0u || cbw.cb[2] != 0u) {
            msc_fail(st, res, xfer_len, RENEW_SENSE_ILLEGAL_REQUEST,
                     RENEW_ASC_INVALID_FIELD_CDB, 0u, 0u);
            break;
        }
        /* SPC-2/3: INQUIRY succeeds even when medium is not present. */
        renew_scsi_build_inquiry(res->data, st->vendor, st->product, st->revision);
        uint32_t alloc_len = (cbw.cb_length >= 5u) ? (uint32_t)cbw.cb[4] : RENEW_SCSI_INQUIRY_LEN;
        uint32_t send_len = min_u32(RENEW_SCSI_INQUIRY_LEN, min_u32(alloc_len, xfer_len));
        msc_clear_sense(st);
        msc_send_data(res, xfer_len, send_len);
        break;
    }

    case RENEW_SCSI_REQUEST_SENSE: {
        byte_zero(res->data, RENEW_SCSI_SENSE_LEN);
        res->data[0] = 0x70u; /* Current error, fixed format */
        res->data[2] = (uint8_t)(st->sense.key & 0x0Fu);
        wr_be32(&res->data[3], st->sense.info);
        res->data[7] = 10u; /* Additional sense length (bytes 8..17) */
        res->data[12] = st->sense.asc;
        res->data[13] = st->sense.ascq;

        uint32_t alloc_len = (cbw.cb_length >= 5u) ? (uint32_t)cbw.cb[4] : RENEW_SCSI_SENSE_LEN;
        uint32_t send_len = min_u32(RENEW_SCSI_SENSE_LEN, min_u32(alloc_len, xfer_len));
        msc_clear_sense(st);
        msc_send_data(res, xfer_len, send_len);
        break;
    }

    case RENEW_SCSI_READ_CAPACITY_10: {
        if (!msc_medium_ready(st)) {
            msc_fail(st, res, xfer_len, RENEW_SENSE_NOT_READY,
                     RENEW_ASC_MEDIUM_NOT_PRESENT, 0u, 0u);
            break;
        }
        uint64_t last_lba64 = st->total_blocks - 1u;
        uint32_t last_lba = (last_lba64 > 0xFFFFFFFFull) ? 0xFFFFFFFFu : (uint32_t)last_lba64;
        wr_be32(&res->data[0], last_lba);
        wr_be32(&res->data[4], st->block_size);

        uint32_t send_len = min_u32(RENEW_SCSI_CAPACITY_10_LEN, xfer_len);
        msc_clear_sense(st);
        msc_send_data(res, xfer_len, send_len);
        break;
    }

    case RENEW_SCSI_PREVENT_ALLOW_REM: {
        bool prevent = (cbw.cb[4] & 0x03u) != 0u;
        if (st->medium_locked != prevent) {
            st->medium_locked = prevent;
            res->events |= RENEW_MSC_EVENT_LOCK_CHANGED;
        }
        msc_clear_sense(st);
        res->action = RENEW_MSC_ACTION_SEND_CSW;
        res->csw_status = RENEW_MSC_CSW_PASSED;
        res->csw_residue = xfer_len;
        break;
    }

    case RENEW_SCSI_START_STOP_UNIT: {
        uint8_t flags = cbw.cb[4];
        uint8_t power_cond = (uint8_t)((flags >> 4) & 0x0Fu);
        bool loej = (flags & 0x02u) != 0u;
        bool start = (flags & 0x01u) != 0u;

        if (power_cond == 0u) {
            if (!start && loej) {
                /* Host-initiated clean eject (e.g. macOS Finder Eject / diskutil eject). */
                st->host_ejected = true;
                st->unit_stopped = true;
                st->medium_locked = false;
                res->events |= RENEW_MSC_EVENT_HOST_EJECT;
            } else if (!start && !loej) {
                /* Spin down / stop without ejecting medium. */
                st->unit_stopped = true;
                res->events |= RENEW_MSC_EVENT_UNIT_STOPPED;
            } else {
                /* Start (and load if loej && medium physically present). */
                if (loej && st->medium_present)
                    st->host_ejected = false;
                st->unit_stopped = false;
                res->events |= RENEW_MSC_EVENT_UNIT_STARTED;
            }
        }

        msc_clear_sense(st);
        res->action = RENEW_MSC_ACTION_SEND_CSW;
        res->csw_status = RENEW_MSC_CSW_PASSED;
        res->csw_residue = xfer_len;
        break;
    }

    case RENEW_SCSI_READ_10:
    case RENEW_SCSI_WRITE_10: {
        if (!msc_medium_ready(st)) {
            msc_fail(st, res, xfer_len, RENEW_SENSE_NOT_READY,
                     RENEW_ASC_MEDIUM_NOT_PRESENT, 0u, 0u);
            break;
        }
        if (cbw.cb_length < 10u) {
            msc_fail(st, res, xfer_len, RENEW_SENSE_ILLEGAL_REQUEST,
                     RENEW_ASC_INVALID_FIELD_CDB, 0u, 0u);
            break;
        }

        uint32_t lba = rd_be32(&cbw.cb[2]);
        uint32_t blocks = (uint32_t)rd_be16(&cbw.cb[7]);
        uint64_t end_lba = (uint64_t)lba + (uint64_t)blocks;
        if (end_lba > st->total_blocks) {
            msc_fail(st, res, xfer_len, RENEW_SENSE_ILLEGAL_REQUEST,
                     RENEW_ASC_LBA_OUT_OF_RANGE, 0u, lba);
            break;
        }

        uint64_t expected_bytes = (uint64_t)blocks * (uint64_t)st->block_size;
        bool is_read = (opcode == RENEW_SCSI_READ_10);
        bool dir_in = (cbw.flags & 0x80u) != 0u;
        if (blocks > 0u && (dir_in != is_read || expected_bytes != (uint64_t)xfer_len)) {
            res->action = RENEW_MSC_ACTION_SEND_CSW;
            res->csw_status = RENEW_MSC_CSW_PHASE_ERROR;
            res->csw_residue = xfer_len;
            res->stall_data_ep = (xfer_len > 0u);
            break;
        }

        msc_clear_sense(st);
        res->lba = lba;
        res->block_count = blocks;
        res->csw_status = RENEW_MSC_CSW_PASSED;
        res->csw_residue = 0u;
        if (blocks == 0u)
            res->action = RENEW_MSC_ACTION_SEND_CSW;
        else
            res->action = is_read ? RENEW_MSC_ACTION_READ_BLOCKS
                                  : RENEW_MSC_ACTION_WRITE_BLOCKS;
        break;
    }

    default:
        msc_fail(st, res, xfer_len, RENEW_SENSE_ILLEGAL_REQUEST,
                 RENEW_ASC_INVALID_COMMAND, 0u, 0u);
        break;
    }
}

void renew_msc_encode_csw(uint8_t out[RENEW_MSC_CSW_LEN], uint32_t tag,
                          uint32_t residue, uint8_t status)
{
    if (!out)
        return;
    wr_le32(&out[0], RENEW_MSC_CSW_SIGNATURE);
    wr_le32(&out[4], tag);
    wr_le32(&out[8], residue);
    out[12] = status;
}
#endif
