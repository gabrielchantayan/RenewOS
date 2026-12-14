/* SPDX-License-Identifier: GPL-3.0-only */
#include <assert.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "../usb_debug_proto.h"
#include "../usb_msc.h"
#include "../../../payload/usb_disk.h"
#include "../../../payload/usb_mode_policy.h"

static uint16_t rd_le16(const uint8_t *p)
{
    return (uint16_t)((uint16_t)p[0] | ((uint16_t)p[1] << 8));
}

static uint32_t rd_le32(const uint8_t *p)
{
    return ((uint32_t)p[0]) | ((uint32_t)p[1] << 8) |
           ((uint32_t)p[2] << 16) | ((uint32_t)p[3] << 24);
}

static uint32_t rd_be32(const uint8_t *p)
{
    return ((uint32_t)p[0] << 24) | ((uint32_t)p[1] << 16) |
           ((uint32_t)p[2] << 8) | ((uint32_t)p[3]);
}

static void wr_le32(uint8_t *p, uint32_t v)
{
    p[0] = (uint8_t)(v & 0xFFu);
    p[1] = (uint8_t)((v >> 8) & 0xFFu);
    p[2] = (uint8_t)((v >> 16) & 0xFFu);
    p[3] = (uint8_t)((v >> 24) & 0xFFu);
}

static void make_cbw(uint8_t out[RENEW_MSC_CBW_LEN], uint32_t tag,
                     uint32_t xfer_len, uint8_t flags, uint8_t lun,
                     const uint8_t *cdb, uint8_t cdb_len)
{
    memset(out, 0, RENEW_MSC_CBW_LEN);
    wr_le32(&out[0], RENEW_MSC_CBW_SIGNATURE);
    wr_le32(&out[4], tag);
    wr_le32(&out[8], xfer_len);
    out[12] = flags;
    out[13] = lun;
    out[14] = cdb_len;
    if (cdb && cdb_len > 0)
        memcpy(&out[15], cdb, cdb_len <= 16 ? cdb_len : 16);
}

/* --------------------------------------------------------------------------
 * 1. USB 2.0 pure single-configuration MSC descriptor tests
 * -------------------------------------------------------------------------- */

static void test_usb_descriptors(void)
{
    uint8_t buf[256];

    /* Capacity guard checks */
    assert(renew_usb_build_device_desc(buf, RENEW_USB_DEVICE_DESC_LEN - 1u, NULL) == 0);
    assert(renew_usb_build_qualifier_desc(buf, RENEW_USB_QUALIFIER_DESC_LEN - 1u) == 0);
    assert(renew_usb_build_config_desc(buf, RENEW_USB_MSC_CONFIG_TOTAL_LEN - 1u, NULL, false) == 0);

    /* Device descriptor */
    struct renew_usb_msc_desc_cfg cfg = {
        .id_vendor = 0,
        .id_product = 0,
        .bcd_device = 0,
        .ep_in = 0x81u,
        .ep_out = 0x02u,
        .max_power_2ma = 250u,
        .high_speed = true,
        .has_serial = true,
    };
    size_t n = renew_usb_build_device_desc(buf, sizeof(buf), &cfg);
    assert(n == RENEW_USB_DEVICE_DESC_LEN);
    assert(buf[0] == 18u);
    assert(buf[1] == RENEW_USB_DT_DEVICE);
    assert(rd_le16(&buf[2]) == 0x0200u);
    assert(buf[4] == 0x00u && buf[5] == 0x00u && buf[6] == 0x00u);
    assert(buf[7] == 64u);
    assert(rd_le16(&buf[8]) == 0x05ACu);  /* Apple VID for renewos debug */
    assert(rd_le16(&buf[10]) == 0x1261u); /* Classic PID for renewos debug */
    assert(buf[14] == RENEW_USB_STR_IDX_MANUFACTURER);
    assert(buf[15] == RENEW_USB_STR_IDX_PRODUCT);
    assert(buf[16] == RENEW_USB_STR_IDX_SERIAL);
    assert(buf[17] == 1u); /* Strictly single configuration */

    /* Device qualifier descriptor */
    n = renew_usb_build_qualifier_desc(buf, sizeof(buf));
    assert(n == RENEW_USB_QUALIFIER_DESC_LEN);
    assert(buf[0] == 10u);
    assert(buf[1] == RENEW_USB_DT_DEVICE_QUALIFIER);
    assert(rd_le16(&buf[2]) == 0x0200u);
    assert(buf[8] == 1u);

    /* Configuration descriptor (High-Speed) */
    n = renew_usb_build_config_desc(buf, sizeof(buf), &cfg, false);
    assert(n == RENEW_USB_MSC_CONFIG_TOTAL_LEN);
    assert(n == 32u);
    assert(buf[0] == 9u);
    assert(buf[1] == RENEW_USB_DT_CONFIG);
    assert(rd_le16(&buf[2]) == 32u);
    assert(buf[4] == 1u); /* bNumInterfaces == 1 */
    assert(buf[5] == 1u); /* bConfigurationValue == 1 */
    assert((buf[7] & 0x80u) != 0u);

    /* Walk sub-descriptors by bLength and verify zero HID/Audio interfaces */
    size_t off = 0;
    int iface_count = 0;
    int ep_in_count = 0;
    int ep_out_count = 0;
    while (off < n) {
        uint8_t dlen = buf[off];
        uint8_t dtype = buf[off + 1u];
        assert(dlen >= 2u);
        assert(off + dlen <= n);
        if (dtype == RENEW_USB_DT_INTERFACE) {
            iface_count++;
            assert(dlen == 9u);
            assert(buf[off + 4u] == 2u);    /* bNumEndpoints */
            assert(buf[off + 5u] == 0x08u); /* Mass Storage */
            assert(buf[off + 6u] == 0x06u); /* SCSI Transparent */
            assert(buf[off + 7u] == 0x50u); /* Bulk-Only Transport */
        } else if (dtype == RENEW_USB_DT_ENDPOINT) {
            assert(dlen == 7u);
            assert(buf[off + 3u] == RENEW_USB_EP_XFER_BULK);
            assert(rd_le16(&buf[off + 4u]) == 512u);
            if (buf[off + 2u] & RENEW_USB_EP_DIR_IN)
                ep_in_count++;
            else
                ep_out_count++;
        }
        off += dlen;
    }
    assert(off == n);
    assert(iface_count == 1);
    assert(ep_in_count == 1);
    assert(ep_out_count == 1);

    /* Other-speed configuration descriptor flips 512 -> 64 */
    n = renew_usb_build_config_desc(buf, sizeof(buf), &cfg, true);
    assert(n == 32u);
    assert(buf[1] == RENEW_USB_DT_OTHER_SPEED_CFG);
    assert(rd_le16(&buf[18 + 4]) == 64u);
    assert(rd_le16(&buf[25 + 4]) == 64u);

    /* UTF-16LE String Descriptors */
    /* Index 0: LANGID US English */
    n = renew_usb_get_string_desc(RENEW_USB_STR_IDX_LANGID, NULL, buf, sizeof(buf));
    assert(n == 4u);
    assert(buf[0] == 4u && buf[1] == RENEW_USB_DT_STRING);
    assert(rd_le16(&buf[2]) == 0x0409u);

    /* Index 1: "RenewOS" */
    n = renew_usb_get_string_desc(RENEW_USB_STR_IDX_MANUFACTURER, NULL, buf, sizeof(buf));
    const char *mfg = "RenewOS";
    assert(n == 2u + strlen(mfg) * 2u);
    assert(buf[0] == n && buf[1] == RENEW_USB_DT_STRING);
    for (size_t i = 0; i < strlen(mfg); i++) {
        assert(buf[2u + i * 2u] == (uint8_t)mfg[i]);
        assert(buf[2u + i * 2u + 1u] == 0u);
    }

    /* Index 2: "RenewOS media player" */
    n = renew_usb_get_string_desc(RENEW_USB_STR_IDX_PRODUCT, NULL, buf, sizeof(buf));
    const char *prod = "RenewOS media player";
    assert(n == 2u + strlen(prod) * 2u);
    assert(buf[0] == n && buf[1] == RENEW_USB_DT_STRING);
    for (size_t i = 0; i < strlen(prod); i++) {
        assert(buf[2u + i * 2u] == (uint8_t)prod[i]);
        assert(buf[2u + i * 2u + 1u] == 0u);
    }

    /* Index 3: Custom serial */
    n = renew_usb_get_string_desc(RENEW_USB_STR_IDX_SERIAL, "RNW-1234", buf, sizeof(buf));
    assert(n == 2u + 8u * 2u);
    assert(rd_le16(&buf[2]) == (uint16_t)'R');
    assert(rd_le16(&buf[16]) == (uint16_t)'4');

    /* Multi-byte UTF-8: "A\xC3\xA9\xF0\x9D\x84\x9E" (A, U+00E9, U+1D11E) */
    n = renew_usb_build_string_desc(buf, sizeof(buf), "A\xC3\xA9\xF0\x9D\x84\x9E");
    assert(n == 2u + 4u * 2u); /* A + é + surrogate pair */
    assert(buf[0] == 10u);
    assert(rd_le16(&buf[2]) == 0x0041u);
    assert(rd_le16(&buf[4]) == 0x00E9u);
    assert(rd_le16(&buf[6]) == 0xD834u);
    assert(rd_le16(&buf[8]) == 0xDD1Eu);

    /* Unknown string index */
    assert(renew_usb_get_string_desc(99u, NULL, buf, sizeof(buf)) == 0u);
}

/* --------------------------------------------------------------------------
 * 2. SCSI INQUIRY, BOT parser, and eject vs unsolicited disconnect
 * -------------------------------------------------------------------------- */

static void test_scsi_bot_and_eject(void)
{
    /* Standalone 36-byte INQUIRY builder */
    uint8_t inq[RENEW_SCSI_INQUIRY_LEN];
    renew_scsi_build_inquiry(inq, NULL, NULL, NULL);
    assert(inq[0] == 0x00u);
    assert(inq[1] == 0x80u);
    assert(inq[2] == 0x04u);
    assert(inq[3] == 0x02u);
    assert(inq[4] == 0x1Fu);
    assert(memcmp(&inq[8], "RenewOS ", 8) == 0);
    assert(memcmp(&inq[16], "Internal Storage", 16) == 0);
    assert(memcmp(&inq[32], "2.00", 4) == 0);

    /* BOT state machine */
    struct renew_msc_state st;
    renew_msc_init(&st, 2000000ull, 512u);
    renew_msc_on_connect(&st);

    /* Control request: GET_MAX_LUN */
    uint8_t ctrl_out[4] = {0xFFu};
    size_t ctrl_len = 99u;
    struct renew_msc_setup get_lun = {0xA1u, RENEW_MSC_REQ_GET_MAX_LUN, 0u, 0u, 1u};
    assert(renew_msc_handle_control(&st, 0u, &get_lun, ctrl_out, sizeof(ctrl_out), &ctrl_len));
    assert(ctrl_len == 1u && ctrl_out[0] == 0u);

    /* INQUIRY over CBW */
    uint8_t cbw[RENEW_MSC_CBW_LEN];
    struct renew_msc_result res;
    uint8_t cdb_inq[6] = {RENEW_SCSI_INQUIRY, 0, 0, 0, 36, 0};
    make_cbw(cbw, 0x11223344u, 36u, 0x80u, 0u, cdb_inq, 6u);
    renew_msc_handle_cbw(&st, cbw, sizeof(cbw), &res);
    assert(res.action == RENEW_MSC_ACTION_DATA_IN);
    assert(res.csw_tag == 0x11223344u);
    assert(res.csw_status == RENEW_MSC_CSW_PASSED);
    assert(res.csw_residue == 0u);
    assert(res.data_len == 36u);
    assert(memcmp(&res.data[8], "RenewOS ", 8) == 0);
    assert(memcmp(&res.data[16], "Internal Storage", 16) == 0);

    /* Encode CSW and check wire bytes */
    uint8_t csw[RENEW_MSC_CSW_LEN];
    renew_msc_encode_csw(csw, res.csw_tag, res.csw_residue, res.csw_status);
    assert(rd_le32(&csw[0]) == RENEW_MSC_CSW_SIGNATURE);
    assert(rd_le32(&csw[4]) == 0x11223344u);
    assert(rd_le32(&csw[8]) == 0u);
    assert(csw[12] == RENEW_MSC_CSW_PASSED);

    /* TEST_UNIT_READY while mounted -> PASSED */
    uint8_t cdb_tur[6] = {RENEW_SCSI_TEST_UNIT_READY, 0, 0, 0, 0, 0};
    make_cbw(cbw, 2u, 0u, 0u, 0u, cdb_tur, 6u);
    renew_msc_handle_cbw(&st, cbw, sizeof(cbw), &res);
    assert(res.action == RENEW_MSC_ACTION_SEND_CSW);
    assert(res.csw_status == RENEW_MSC_CSW_PASSED);

    /* READ_CAPACITY_10 -> last_lba = 1999999, block_size = 512 */
    uint8_t cdb_rcap[10] = {RENEW_SCSI_READ_CAPACITY_10};
    make_cbw(cbw, 3u, 8u, 0x80u, 0u, cdb_rcap, 10u);
    renew_msc_handle_cbw(&st, cbw, sizeof(cbw), &res);
    assert(res.action == RENEW_MSC_ACTION_DATA_IN);
    assert(res.data_len == 8u);
    assert(rd_be32(&res.data[0]) == 1999999u);
    assert(rd_be32(&res.data[4]) == 512u);

    /* PREVENT_ALLOW_MEDIUM_REMOVAL (lock, then unlock) */
    uint8_t cdb_lock[6] = {RENEW_SCSI_PREVENT_ALLOW_REM, 0, 0, 0, 0x01u, 0};
    make_cbw(cbw, 4u, 0u, 0u, 0u, cdb_lock, 6u);
    renew_msc_handle_cbw(&st, cbw, sizeof(cbw), &res);
    assert(res.csw_status == RENEW_MSC_CSW_PASSED);
    assert(st.medium_locked == true);
    assert((res.events & RENEW_MSC_EVENT_LOCK_CHANGED) != 0u);

    /* START_STOP_UNIT: stop only (START=0, LOEJ=0) is NOT an eject */
    uint8_t cdb_stop[6] = {RENEW_SCSI_START_STOP_UNIT, 0, 0, 0, 0x00u, 0};
    make_cbw(cbw, 5u, 0u, 0u, 0u, cdb_stop, 6u);
    renew_msc_handle_cbw(&st, cbw, sizeof(cbw), &res);
    assert(res.csw_status == RENEW_MSC_CSW_PASSED);
    assert((res.events & RENEW_MSC_EVENT_UNIT_STOPPED) != 0u);
    assert((res.events & RENEW_MSC_EVENT_HOST_EJECT) == 0u);
    assert(st.host_ejected == false);

    /* Disconnecting now without host eject -> UNSOLICITED disconnect */
    assert(renew_msc_on_disconnect(&st) == RENEW_MSC_DISCONNECT_UNSOLICITED);
    assert(st.last_disconnect == RENEW_MSC_DISCONNECT_UNSOLICITED);

    /* Reconnect, lock, then host issues START_STOP_UNIT eject (START=0, LOEJ=1) */
    renew_msc_on_connect(&st);
    make_cbw(cbw, 6u, 0u, 0u, 0u, cdb_lock, 6u);
    renew_msc_handle_cbw(&st, cbw, sizeof(cbw), &res);
    assert(st.medium_locked == true);

    uint8_t cdb_eject[6] = {RENEW_SCSI_START_STOP_UNIT, 0, 0, 0, 0x02u, 0};
    make_cbw(cbw, 7u, 0u, 0u, 0u, cdb_eject, 6u);
    renew_msc_handle_cbw(&st, cbw, sizeof(cbw), &res);
    assert(res.csw_status == RENEW_MSC_CSW_PASSED);
    assert((res.events & RENEW_MSC_EVENT_HOST_EJECT) != 0u);
    assert(st.host_ejected == true);
    assert(st.medium_locked == false);

    /* TEST_UNIT_READY after eject fails with NOT_READY / MEDIUM_NOT_PRESENT */
    make_cbw(cbw, 8u, 0u, 0u, 0u, cdb_tur, 6u);
    renew_msc_handle_cbw(&st, cbw, sizeof(cbw), &res);
    assert(res.csw_status == RENEW_MSC_CSW_FAILED);

    /* REQUEST_SENSE returns NOT_READY / 0x3A and clears sense */
    uint8_t cdb_sense[6] = {RENEW_SCSI_REQUEST_SENSE, 0, 0, 0, 18u, 0};
    make_cbw(cbw, 9u, 18u, 0x80u, 0u, cdb_sense, 6u);
    renew_msc_handle_cbw(&st, cbw, sizeof(cbw), &res);
    assert(res.action == RENEW_MSC_ACTION_DATA_IN);
    assert(res.data_len == 18u);
    assert(res.data[0] == 0x70u);
    assert(res.data[2] == RENEW_SENSE_NOT_READY);
    assert(res.data[12] == RENEW_ASC_MEDIUM_NOT_PRESENT);

    /* INQUIRY still succeeds after host eject (SPC-2/3 requirement) */
    make_cbw(cbw, 10u, 36u, 0x80u, 0u, cdb_inq, 6u);
    renew_msc_handle_cbw(&st, cbw, sizeof(cbw), &res);
    assert(res.csw_status == RENEW_MSC_CSW_PASSED);

    /* Disconnecting after host eject -> CLEAN_EJECT */
    assert(renew_msc_on_disconnect(&st) == RENEW_MSC_DISCONNECT_CLEAN_EJECT);

    /* Invalid CBW triggers STALL_RECOVERY until BOT Reset clears it */
    renew_msc_on_connect(&st);
    cbw[0] ^= 0xFFu; /* corrupt signature */
    renew_msc_handle_cbw(&st, cbw, sizeof(cbw), &res);
    assert(res.action == RENEW_MSC_ACTION_STALL_RECOVERY);
    assert(st.need_reset_recovery == true);

    /* Valid CBW still rejected until BOT reset */
    make_cbw(cbw, 11u, 0u, 0u, 0u, cdb_tur, 6u);
    renew_msc_handle_cbw(&st, cbw, sizeof(cbw), &res);
    assert(res.action == RENEW_MSC_ACTION_STALL_RECOVERY);

    struct renew_msc_setup bot_reset = {0x21u, RENEW_MSC_REQ_BULK_RESET, 0u, 0u, 0u};
    assert(renew_msc_handle_control(&st, 0u, &bot_reset, NULL, 0u, &ctrl_len));
    assert(st.need_reset_recovery == false);

    renew_msc_handle_cbw(&st, cbw, sizeof(cbw), &res);
    assert(res.action == RENEW_MSC_ACTION_SEND_CSW);
    assert(res.csw_status == RENEW_MSC_CSW_PASSED);
}

/* --------------------------------------------------------------------------
 * 3. Live-testable USB mode trial watchdog (auto-revert + commit + wrap)
 * -------------------------------------------------------------------------- */

static void test_usb_trial_watchdog(void)
{
    struct renew_usb_trial trial;
    renew_usb_trial_init(&trial);
    assert(!renew_usb_trial_is_pure_msc(&trial));
    assert(trial.state == RENEW_USB_TRIAL_IDLE);

    /* Start 10s trial at t=5000ms */
    uint32_t tok1 = renew_usb_trial_begin(&trial, 5000u, 10000u);
    assert(tok1 != 0u);
    assert(renew_usb_trial_is_pure_msc(&trial));
    assert(trial.state == RENEW_USB_TRIAL_ACTIVE);
    assert(renew_usb_trial_remaining_ms(&trial, 5000u) == 10000u);
    assert(renew_usb_trial_remaining_ms(&trial, 14999u) == 1u);

    /* Not expired at t=14999 */
    assert(!renew_usb_trial_poll(&trial, 14999u));
    assert(renew_usb_trial_is_pure_msc(&trial));

    /* Wrong token does not commit */
    assert(!renew_usb_trial_ack(&trial, tok1 + 1u, 14999u));
    assert(trial.state == RENEW_USB_TRIAL_ACTIVE);

    /* Expires at t=15000 -> auto-reverts to stock! */
    assert(renew_usb_trial_poll(&trial, 15000u));
    assert(!renew_usb_trial_is_pure_msc(&trial));
    assert(trial.active_mode == RENEW_USB_MODE_STOCK);
    assert(trial.state == RENEW_USB_TRIAL_REVERTED);
    assert(trial.revert_count == 1u);
    assert(renew_usb_trial_remaining_ms(&trial, 15000u) == 0u);

    /* Second poll after revert is a no-op */
    assert(!renew_usb_trial_poll(&trial, 20000u));

    /* Late ACK without prior poll must still auto-revert, never commit! */
    uint32_t tok2 = renew_usb_trial_begin(&trial, 20000u, 0u); /* 0 -> default 10000ms */
    assert(tok2 != tok1);
    assert(trial.timeout_ms == RENEW_USB_TRIAL_DEFAULT_MS);
    assert(!renew_usb_trial_ack(&trial, tok2, 30000u)); /* exactly at deadline */
    assert(trial.state == RENEW_USB_TRIAL_REVERTED);
    assert(trial.active_mode == RENEW_USB_MODE_STOCK);
    assert(trial.revert_count == 2u);

    /* Timer wraparound across UINT32_MAX + valid host ACK commits */
    uint32_t start = 0xFFFFF000u; /* 4096ms before wrap */
    uint32_t tok3 = renew_usb_trial_begin(&trial, start, 10000u);
    renew_usb_trial_note_enumerated(&trial);
    assert(trial.host_enumerated == true);
    uint32_t after_wrap = start + 5000u; /* wraps past 0 */
    assert(renew_usb_trial_remaining_ms(&trial, after_wrap) == 5000u);
    assert(!renew_usb_trial_poll(&trial, after_wrap));
    assert(renew_usb_trial_ack(&trial, tok3, after_wrap));
    assert(trial.state == RENEW_USB_TRIAL_COMMITTED);
    assert(renew_usb_trial_is_pure_msc(&trial));

    /* Once committed, poll far in future never reverts */
    assert(!renew_usb_trial_poll(&trial, after_wrap + 100000u));
    assert(renew_usb_trial_is_pure_msc(&trial));

    /* Manual revert still works */
    renew_usb_trial_revert(&trial);
    assert(!renew_usb_trial_is_pure_msc(&trial));
    assert(trial.revert_count == 3u);

    /* Timeout clamping bounds */
    renew_usb_trial_begin(&trial, 0u, 50u);
    assert(trial.timeout_ms == RENEW_USB_TRIAL_MIN_MS);
    renew_usb_trial_begin(&trial, 0u, 999999u);
    assert(trial.timeout_ms == RENEW_USB_TRIAL_MAX_MS);
}

static void test_osos_disk_mode(void)
{
    struct usb_mode_policy policy = {0};
    usb_mode_cable(&policy, true, false);
    assert(usb_mode_msc(policy.session, USB_DEBUG_OFF));
    assert(!usb_mode_allow(&policy, USB_DEBUG_STORAGE)); /* no yield before settings */
    usb_mode_preference(&policy, CFW_USB_MODE_CHARGE_ONLY);
    policy.ready = true;
    assert(!usb_mode_msc(policy.session, USB_DEBUG_OFF));
    assert(usb_mode_msc(policy.session, USB_DEBUG_ONLY));
    assert(usb_mode_msc(policy.session, USB_DEBUG_STORAGE));
    usb_mode_cable(&policy, false, false);
    usb_mode_cable(&policy, true, true); /* one-connection override */
    assert(usb_mode_allow(&policy, USB_DEBUG_OFF));
    assert(!usb_mode_allow(&policy, USB_DEBUG_ONLY));
    assert(usb_mode_msc(policy.session, USB_DEBUG_OFF));
    assert(usb_mode_msc(policy.session, USB_DEBUG_ONLY));

    uint8_t b[256];
    assert(usb_disk_descriptor(0x0100, false, b, sizeof b, 8) == 8);
    assert(b[0] == 18 && b[7] == 64);
    assert(usb_disk_descriptor(0x0100, false, b, sizeof b, 255) == 18);
    assert(b[17] == 1 && b[16] == 3);
    assert(usb_disk_descriptor(0x0600, true, b, sizeof b, 255) == 10 && b[8] == 1);
    assert(usb_disk_descriptor(0x0200, true, b, sizeof b, 9) == 9);
    assert(rd_le16(b + 2) == 32 && b[4] == 1 && b[5] == 1);
    assert(usb_disk_descriptor(0x0200, true, b, sizeof b, 255) == 32);
    assert(b[11] == 0 && b[13] == 2 && b[14] == 8 && b[15] == 6 && b[16] == 0x50);
    assert(b[20] == 0x83 && b[27] == 2);
    assert(rd_le16(b + 22) == 512 && rd_le16(b + 29) == 512);
    assert(usb_disk_descriptor(0x0700, true, b, sizeof b, 255) == 32);
    assert(b[1] == 7 && rd_le16(b + 22) == 64 && rd_le16(b + 29) == 64);
    assert(usb_disk_descriptor(0x0200, false, b, sizeof b, 255) == 32);
    assert(rd_le16(b + 22) == 64 && rd_le16(b + 29) == 64);
    assert(usb_disk_descriptor(0x0700, false, b, sizeof b, 255) == 32);
    assert(rd_le16(b + 22) == 512 && rd_le16(b + 29) == 512);
    assert(usb_disk_descriptor(0x0201, true, b, sizeof b, 255) == 0);
    assert(usb_disk_descriptor(0x0701, true, b, sizeof b, 255) == 0);
    assert(usb_disk_descriptor(0x0301, true, b, sizeof b, 2) == 2 && b[0] == 16);
    assert(usb_disk_descriptor(0x0303, true, b, sizeof b, 255) == USB_DISK_NATIVE_SERIAL);
    assert(usb_disk_descriptor(0x0304, true, b, sizeof b, 255) == 0);

    struct usb_disk_trial disk;
    renew_usb_trial_init(&disk.watchdog);
    const uint32_t start = UINT32_MAX - 500000u;
    usb_disk_begin(&disk, start);
    assert(!usb_disk_configuration_allowed(&disk, 2, 0, 1));
    assert(!usb_disk_configuration_allowed(&disk, 1, 1, 1));
    assert(usb_disk_configuration_allowed(&disk, 0, 0, 10));
    usb_disk_configured(&disk, 0, 10);
    assert(disk.watchdog.state == RENEW_USB_TRIAL_ACTIVE);
    uint32_t ms = usb_disk_elapsed(&disk, start + 9999999u);
    assert(ms == 9999 && usb_disk_configuration_allowed(&disk, 1, 0, ms));
    usb_disk_configured(&disk, 1, ms);
    assert(disk.watchdog.host_enumerated && disk.watchdog.state == RENEW_USB_TRIAL_COMMITTED);
    assert(!renew_usb_trial_poll(&disk.watchdog, 30000)); /* never evict native BOT */
    assert(!usb_disk_configuration_allowed(&disk, 2, 0, 30000));
    usb_disk_begin(&disk, start);
    ms = usb_disk_elapsed(&disk, start + 10000000u);
    assert(!usb_disk_configuration_allowed(&disk, 1, 0, ms));
    assert(disk.watchdog.state == RENEW_USB_TRIAL_REVERTED);
    assert(!usb_disk_configuration_allowed(&disk, 1, 0, ms + 1));
    assert(!renew_usb_trial_accept_configuration(&disk.watchdog, ms + 1));
    usb_disk_begin(&disk, start);
    assert(!renew_usb_trial_accept_configuration(&disk.watchdog, ms));
    assert(!disk.watchdog.host_enumerated && !renew_usb_trial_is_pure_msc(&disk.watchdog));
}

/* --------------------------------------------------------------------------
 * 4. EP0 Debug Protocol: chunked upload, CRC32 rejection, boot log, reboot
 * -------------------------------------------------------------------------- */

#define MOCK_FS_MAX_FILES 8
#define MOCK_FS_MAX_SIZE  16384

struct mock_file {
    bool used;
    bool open;
    char path[RENEW_DBG_MAX_PATH];
    uint8_t data[MOCK_FS_MAX_SIZE];
    size_t len;
};

struct mock_fs {
    struct mock_file files[MOCK_FS_MAX_FILES];
    bool corrupt_next_readback;
    int reboot_calls;
    uint16_t last_reboot_mode;
};

static struct mock_file *mock_find(struct mock_fs *fs, const char *path)
{
    for (int i = 0; i < MOCK_FS_MAX_FILES; i++) {
        if (fs->files[i].used && strcmp(fs->files[i].path, path) == 0)
            return &fs->files[i];
    }
    return NULL;
}

static struct mock_file *mock_alloc(struct mock_fs *fs, const char *path)
{
    struct mock_file *f = mock_find(fs, path);
    if (f) {
        f->len = 0;
        return f;
    }
    for (int i = 0; i < MOCK_FS_MAX_FILES; i++) {
        if (!fs->files[i].used) {
            fs->files[i].used = true;
            fs->files[i].open = false;
            fs->files[i].len = 0;
            strncpy(fs->files[i].path, path, sizeof(fs->files[i].path) - 1u);
            fs->files[i].path[sizeof(fs->files[i].path) - 1u] = '\0';
            return &fs->files[i];
        }
    }
    return NULL;
}

static int mock_open_temp(void *user, const char *tmp_path, void **out_handle)
{
    struct mock_fs *fs = (struct mock_fs *)user;
    struct mock_file *f = mock_alloc(fs, tmp_path);
    if (!f)
        return -1;
    f->open = true;
    f->len = 0;
    *out_handle = f;
    return 0;
}

static int mock_write(void *user, void *handle, const uint8_t *buf, size_t len)
{
    (void)user;
    struct mock_file *f = (struct mock_file *)handle;
    if (!f || !f->open || f->len + len > MOCK_FS_MAX_SIZE)
        return -1;
    memcpy(&f->data[f->len], buf, len);
    f->len += len;
    return 0;
}

static int mock_read(void *user, void *handle, uint32_t offset, uint8_t *buf,
                     size_t len, size_t *out_read)
{
    struct mock_fs *fs = (struct mock_fs *)user;
    struct mock_file *f = (struct mock_file *)handle;
    if (!f || !f->open || offset > f->len)
        return -1;
    size_t avail = f->len - offset;
    size_t n = len < avail ? len : avail;
    memcpy(buf, &f->data[offset], n);
    if (fs->corrupt_next_readback && n > 0) {
        buf[0] ^= 0x01u;
        fs->corrupt_next_readback = false;
    }
    *out_read = n;
    return 0;
}

static int mock_sync(void *user, void *handle)
{
    (void)user;
    struct mock_file *f = (struct mock_file *)handle;
    return (f && f->open) ? 0 : -1;
}

static int mock_close(void *user, void *handle)
{
    (void)user;
    struct mock_file *f = (struct mock_file *)handle;
    if (!f || !f->open)
        return -1;
    f->open = false;
    return 0;
}

static int mock_rename(void *user, const char *tmp_path, const char *dst_path,
                       bool overwrite)
{
    struct mock_fs *fs = (struct mock_fs *)user;
    struct mock_file *src = mock_find(fs, tmp_path);
    if (!src || src->open)
        return -1;
    struct mock_file *dst = mock_find(fs, dst_path);
    if (dst) {
        if (!overwrite || dst->open)
            return -1;
        dst->used = false;
    }
    strncpy(src->path, dst_path, sizeof(src->path) - 1u);
    src->path[sizeof(src->path) - 1u] = '\0';
    return 0;
}

static int mock_delete(void *user, const char *path)
{
    struct mock_fs *fs = (struct mock_fs *)user;
    struct mock_file *f = mock_find(fs, path);
    if (!f)
        return -1;
    f->used = false;
    f->open = false;
    f->len = 0;
    return 0;
}

static int mock_reboot(void *user, uint16_t mode)
{
    struct mock_fs *fs = (struct mock_fs *)user;
    fs->reboot_calls++;
    fs->last_reboot_mode = mode;
    return 0;
}

static struct renew_dbg_status query_status(struct renew_dbg_ctx *ctx)
{
    struct renew_dbg_setup s = {
        RENEW_DBG_BMREQ_IN, RENEW_DBG_REQ_STATUS, 0u, 0u, RENEW_DBG_STATUS_LEN};
    uint8_t raw[RENEW_DBG_STATUS_LEN];
    size_t out_len = 0;
    assert(renew_dbg_handle_ep0(ctx, &s, NULL, 0, raw, sizeof(raw), &out_len) ==
           RENEW_DBG_OK);
    assert(out_len == RENEW_DBG_STATUS_LEN);
    struct renew_dbg_status st;
    assert(renew_dbg_decode_status(raw, out_len, &st));
    assert(st.magic == RENEW_DBG_STATUS_MAGIC);
    assert(st.version == RENEW_DBG_PROTO_VERSION);
    return st;
}

static void test_debug_proto(void)
{
    /* IEEE 802.3 CRC32 standard check vector */
    const uint8_t check_vec[] = "123456789";
    assert(renew_dbg_crc32(check_vec, 9u) == 0xCBF43926u);
    assert(renew_dbg_crc32(check_vec, 0u) == 0x00000000u);
    uint32_t stream = renew_dbg_crc32_init();
    stream = renew_dbg_crc32_update(stream, check_vec, 4u);
    stream = renew_dbg_crc32_update(stream, check_vec + 4u, 5u);
    assert(renew_dbg_crc32_final(stream) == 0xCBF43926u);

    /* Path safety checks */
    const char firmware[] = "RenewOS/Firmware/renewos.bin";
    assert(renew_dbg_validate_path(firmware, sizeof firmware - 1));
    static const char *const invalid[] = {
        "", "/etc/passwd", "iPod_Control/Device/test.dat", "Reprise/test", "Revola/test",
        "RenewOS/Previous/test", "RenewOS/pReViOuS/test", "RenewOS/PREVIO~1/test",
        "RenewOS/", "RenewOS/foo/", "RenewOS/foo//bar", "RenewOS/../evil", "RenewOS/a/../b",
        "RenewOS/a/./b", "RenewOS/C:evil.bin", "RenewOS/bad\npath", "RenewOS/bad. /test"
    };
    for (size_t i = 0; i < sizeof invalid / sizeof invalid[0]; ++i)
        assert(!renew_dbg_validate_path(invalid[i], strlen(invalid[i])));

    /* Setup mock filesystem and debug context */
    struct mock_fs fs;
    memset(&fs, 0, sizeof(fs));
    struct renew_dbg_ops ops = {
        .user = &fs,
        .file_open_temp = mock_open_temp,
        .file_write = mock_write,
        .file_read = mock_read,
        .file_sync = mock_sync,
        .file_close = mock_close,
        .file_rename = mock_rename,
        .file_delete = mock_delete,
        .request_reboot = mock_reboot,
    };
    uint8_t log_ring[32];
    struct renew_dbg_ctx ctx;
    renew_dbg_init(&ctx, &ops, log_ring, sizeof(log_ring));

    /* Unhandled vendor request passes through cleanly */
    struct renew_dbg_setup foreign = {RENEW_DBG_BMREQ_IN, 0xD0u, 0u, 0u, 64u};
    uint8_t dummy[64];
    size_t dummy_len = 0;
    assert(renew_dbg_handle_ep0(&ctx, &foreign, NULL, 0, dummy, sizeof(dummy), &dummy_len) ==
           RENEW_DBG_ERR_UNHANDLED);

    /* 1) End-to-end chunked file transfer (success + atomic rename) */
    uint8_t payload[1000];
    for (size_t i = 0; i < sizeof(payload); i++)
        payload[i] = (uint8_t)((i * 37u + 13u) & 0xFFu);
    uint32_t good_crc = renew_dbg_crc32(payload, sizeof(payload));

    uint8_t open_buf[256];
    size_t open_len = renew_dbg_encode_open(open_buf, sizeof(open_buf),
                                            (uint32_t)sizeof(payload), good_crc,
                                            RENEW_DBG_OPEN_OVERWRITE,
                                            "RenewOS/Data/file.bin");
    assert(open_len > RENEW_DBG_OPEN_HEADER_LEN);

    struct renew_dbg_setup s_open = {
        RENEW_DBG_BMREQ_OUT, RENEW_DBG_REQ_FILE_OPEN, 0u, 0u, (uint16_t)open_len};
    assert(renew_dbg_handle_ep0(&ctx, &s_open, open_buf, open_len, NULL, 0, NULL) ==
           RENEW_DBG_OK);

    struct renew_dbg_status st = query_status(&ctx);
    assert(st.state == RENEW_DBG_STATE_OPEN);
    uint16_t sid = (uint16_t)(st.session_id & 0xFFFFu);

    /* Destination MUST NOT exist before COMMIT; staging .tmp MUST exist */
    assert(mock_find(&fs, "RenewOS/Data/file.bin") == NULL);
    assert(mock_find(&fs, "RenewOS/Data/file.bin.tmp") != NULL);

    /* Send chunks of varying sizes; verify bad seq and bad session rejections */
    struct renew_dbg_setup s_bad_seq = {
        RENEW_DBG_BMREQ_OUT, RENEW_DBG_REQ_FILE_DATA, 1u, sid, 64u};
    assert(renew_dbg_handle_ep0(&ctx, &s_bad_seq, payload, 64u, NULL, 0, NULL) ==
           RENEW_DBG_ERR_BAD_SEQ);

    struct renew_dbg_setup s_bad_sid = {
        RENEW_DBG_BMREQ_OUT, RENEW_DBG_REQ_FILE_DATA, 0u, (uint16_t)(sid + 1u), 64u};
    assert(renew_dbg_handle_ep0(&ctx, &s_bad_sid, payload, 64u, NULL, 0, NULL) ==
           RENEW_DBG_ERR_BAD_SESSION);

    size_t sent = 0;
    uint16_t seq = 0;
    const size_t chunk_sizes[] = {256u, 300u, 400u, 44u};
    for (size_t c = 0; c < 4u; c++) {
        size_t clen = chunk_sizes[c];
        struct renew_dbg_setup s_data = {
            RENEW_DBG_BMREQ_OUT, RENEW_DBG_REQ_FILE_DATA, seq, sid, (uint16_t)clen};
        assert(renew_dbg_handle_ep0(&ctx, &s_data, &payload[sent], clen, NULL, 0, NULL) ==
               RENEW_DBG_OK);
        sent += clen;
        seq++;
    }
    assert(sent == sizeof(payload));

    /* Oversize chunk rejected cleanly */
    uint8_t extra = 0xAAu;
    struct renew_dbg_setup s_over = {
        RENEW_DBG_BMREQ_OUT, RENEW_DBG_REQ_FILE_DATA, seq, sid, 1u};
    assert(renew_dbg_handle_ep0(&ctx, &s_over, &extra, 1u, NULL, 0, NULL) ==
           RENEW_DBG_ERR_SIZE_MISMATCH);

    /* Commit with optional 4-byte CRC confirm */
    uint8_t crc_confirm[4];
    wr_le32(crc_confirm, good_crc);
    struct renew_dbg_setup s_commit = {
        RENEW_DBG_BMREQ_OUT, RENEW_DBG_REQ_FILE_COMMIT, 0u, sid, 4u};
    assert(renew_dbg_handle_ep0(&ctx, &s_commit, crc_confirm, 4u, NULL, 0, NULL) ==
           RENEW_DBG_OK);

    st = query_status(&ctx);
    assert(st.state == RENEW_DBG_STATE_COMMITTED);
    assert(st.last_error == RENEW_DBG_OK);
    assert(st.running_crc32 == good_crc);

    /* Atomic rename completed: destination matches payload, staging .tmp gone */
    assert(mock_find(&fs, "RenewOS/Data/file.bin.tmp") == NULL);
    struct mock_file *dst = mock_find(&fs, "RenewOS/Data/file.bin");
    assert(dst != NULL && !dst->open && dst->len == sizeof(payload));
    assert(memcmp(dst->data, payload, sizeof(payload)) == 0);

    /* 2) CRC32 wire-corruption rejection preserves previous committed file! */
    uint8_t new_payload[512];
    memset(new_payload, 0x5Au, sizeof(new_payload));
    uint32_t expected_new_crc = renew_dbg_crc32(new_payload, sizeof(new_payload));

    open_len = renew_dbg_encode_open(open_buf, sizeof(open_buf),
                                     (uint32_t)sizeof(new_payload), expected_new_crc,
                                     RENEW_DBG_OPEN_OVERWRITE, "RenewOS/Data/file.bin");
    s_open.w_length = (uint16_t)open_len;
    assert(renew_dbg_handle_ep0(&ctx, &s_open, open_buf, open_len, NULL, 0, NULL) ==
           RENEW_DBG_OK);
    st = query_status(&ctx);
    sid = (uint16_t)(st.session_id & 0xFFFFu);

    /* Corrupt 1 bit in transit in chunk 1 */
    uint8_t corrupted_chunk[256];
    memcpy(corrupted_chunk, new_payload, 256u);
    corrupted_chunk[123] ^= 0x04u;

    struct renew_dbg_setup s_d0 = {RENEW_DBG_BMREQ_OUT, RENEW_DBG_REQ_FILE_DATA, 0u, sid, 256u};
    struct renew_dbg_setup s_d1 = {RENEW_DBG_BMREQ_OUT, RENEW_DBG_REQ_FILE_DATA, 1u, sid, 256u};
    assert(renew_dbg_handle_ep0(&ctx, &s_d0, corrupted_chunk, 256u, NULL, 0, NULL) == RENEW_DBG_OK);
    assert(renew_dbg_handle_ep0(&ctx, &s_d1, new_payload + 256u, 256u, NULL, 0, NULL) == RENEW_DBG_OK);

    struct renew_dbg_setup s_commit0 = {
        RENEW_DBG_BMREQ_OUT, RENEW_DBG_REQ_FILE_COMMIT, 0u, sid, 0u};
    assert(renew_dbg_handle_ep0(&ctx, &s_commit0, NULL, 0u, NULL, 0, NULL) ==
           RENEW_DBG_ERR_CRC_MISMATCH);

    st = query_status(&ctx);
    assert(st.state == RENEW_DBG_STATE_ERROR);
    assert(st.last_error == RENEW_DBG_ERR_CRC_MISMATCH);
    /* Staging file MUST be cleaned up, and original destination MUST be intact! */
    assert(mock_find(&fs, "RenewOS/Data/file.bin.tmp") == NULL);
    dst = mock_find(&fs, "RenewOS/Data/file.bin");
    assert(dst != NULL && dst->len == sizeof(payload));
    assert(memcmp(dst->data, payload, sizeof(payload)) == 0);

    /* 3) On-disk storage readback CRC32 corruption rejection */
    open_len = renew_dbg_encode_open(open_buf, sizeof(open_buf),
                                     (uint32_t)sizeof(new_payload), expected_new_crc,
                                     RENEW_DBG_OPEN_OVERWRITE, "RenewOS/Data/file.bin");
    s_open.w_length = (uint16_t)open_len;
    assert(renew_dbg_handle_ep0(&ctx, &s_open, open_buf, open_len, NULL, 0, NULL) ==
           RENEW_DBG_OK);
    sid = (uint16_t)(query_status(&ctx).session_id & 0xFFFFu);
    s_d0.w_index = sid;
    s_d1.w_index = sid;
    assert(renew_dbg_handle_ep0(&ctx, &s_d0, new_payload, 256u, NULL, 0, NULL) == RENEW_DBG_OK);
    assert(renew_dbg_handle_ep0(&ctx, &s_d1, new_payload + 256u, 256u, NULL, 0, NULL) == RENEW_DBG_OK);

    fs.corrupt_next_readback = true;
    s_commit0.w_index = sid;
    assert(renew_dbg_handle_ep0(&ctx, &s_commit0, NULL, 0u, NULL, 0, NULL) ==
           RENEW_DBG_ERR_CRC_MISMATCH);
    assert(mock_find(&fs, "RenewOS/Data/file.bin.tmp") == NULL);
    dst = mock_find(&fs, "RenewOS/Data/file.bin");
    assert(dst != NULL && dst->len == sizeof(payload));
    assert(memcmp(dst->data, payload, sizeof(payload)) == 0);

    /* 4) ABORT cleans up staging file + DELETE removes file */
    open_len = renew_dbg_encode_open(open_buf, sizeof(open_buf), 128u, 0u,
                                     RENEW_DBG_OPEN_OVERWRITE, "RenewOS/Data/temp.bin");
    s_open.w_length = (uint16_t)open_len;
    assert(renew_dbg_handle_ep0(&ctx, &s_open, open_buf, open_len, NULL, 0, NULL) ==
           RENEW_DBG_OK);
    assert(mock_find(&fs, "RenewOS/Data/temp.bin.tmp") != NULL);

    /* DELETE refused while transfer open */
    const char *del_path = "RenewOS/Data/file.bin";
    struct renew_dbg_setup s_del = {
        RENEW_DBG_BMREQ_OUT, RENEW_DBG_REQ_FILE_DELETE, 0u, 0u, (uint16_t)strlen(del_path)};
    assert(renew_dbg_handle_ep0(&ctx, &s_del, (const uint8_t *)del_path, strlen(del_path),
                                NULL, 0, NULL) == RENEW_DBG_ERR_BUSY);

    struct renew_dbg_setup s_abort = {RENEW_DBG_BMREQ_OUT, RENEW_DBG_REQ_FILE_ABORT, 0u, 0u, 0u};
    assert(renew_dbg_handle_ep0(&ctx, &s_abort, NULL, 0, NULL, 0, NULL) == RENEW_DBG_OK);
    assert(mock_find(&fs, "RenewOS/Data/temp.bin.tmp") == NULL);
    assert(query_status(&ctx).state == RENEW_DBG_STATE_IDLE);

    /* DELETE succeeds now */
    assert(renew_dbg_handle_ep0(&ctx, &s_del, (const uint8_t *)del_path, strlen(del_path),
                                NULL, 0, NULL) == RENEW_DBG_OK);
    assert(mock_find(&fs, "RenewOS/Data/file.bin") == NULL);

    /* 5) Zero-byte file transfer */
    open_len = renew_dbg_encode_open(open_buf, sizeof(open_buf), 0u, 0x00000000u,
                                     RENEW_DBG_OPEN_OVERWRITE, "RenewOS/Data/empty.flag");
    s_open.w_length = (uint16_t)open_len;
    assert(renew_dbg_handle_ep0(&ctx, &s_open, open_buf, open_len, NULL, 0, NULL) ==
           RENEW_DBG_OK);
    sid = (uint16_t)(query_status(&ctx).session_id & 0xFFFFu);
    s_commit0.w_index = sid;
    assert(renew_dbg_handle_ep0(&ctx, &s_commit0, NULL, 0, NULL, 0, NULL) == RENEW_DBG_OK);
    struct mock_file *ef = mock_find(&fs, "RenewOS/Data/empty.flag");
    assert(ef != NULL && ef->len == 0u);

    /* 6) BOOT_LOG ring buffer (wraparound + paged reads) */
    const char *log1 = "0123456789ABCDEF"; /* 16 bytes */
    const char *log2 = "abcdefghijklmnopqrst"; /* 20 bytes -> total 36 > 32 cap */
    renew_dbg_log_write(&ctx, (const uint8_t *)log1, strlen(log1));
    renew_dbg_log_write(&ctx, (const uint8_t *)log2, strlen(log2));

    st = query_status(&ctx);
    assert(st.boot_log_len == 32u);
    assert((st.flags & RENEW_DBG_STATUS_LOG_WRAPPED) != 0u);

    uint8_t log_out[64];
    size_t log_n = 0;
    /* Read in two 16-byte slices */
    struct renew_dbg_setup s_log0 = {RENEW_DBG_BMREQ_IN, RENEW_DBG_REQ_BOOT_LOG, 0u, 0u, 16u};
    struct renew_dbg_setup s_log1 = {RENEW_DBG_BMREQ_IN, RENEW_DBG_REQ_BOOT_LOG, 16u, 0u, 32u};
    assert(renew_dbg_handle_ep0(&ctx, &s_log0, NULL, 0, log_out, 16u, &log_n) == RENEW_DBG_OK);
    assert(log_n == 16u);
    assert(renew_dbg_handle_ep0(&ctx, &s_log1, NULL, 0, log_out + 16u, 32u, &log_n) ==
           RENEW_DBG_OK);
    assert(log_n == 16u);
    /* First 4 bytes ("0123") were overwritten on wrap */
    assert(memcmp(log_out, "456789ABCDEFabcdefghijklmnopqrst", 32u) == 0);

    /* Read past EOF returns 0 bytes cleanly */
    struct renew_dbg_setup s_log_eof = {RENEW_DBG_BMREQ_IN, RENEW_DBG_REQ_BOOT_LOG, 32u, 0u, 16u};
    assert(renew_dbg_handle_ep0(&ctx, &s_log_eof, NULL, 0, log_out, 16u, &log_n) == RENEW_DBG_OK);
    assert(log_n == 0u);

    /* 7) REBOOT command state machine */
    /* Wrong magic rejected */
    struct renew_dbg_setup s_reb_bad = {
        RENEW_DBG_BMREQ_OUT, RENEW_DBG_REQ_REBOOT, RENEW_DBG_REBOOT_NORMAL, 0x1234u, 0u};
    assert(renew_dbg_handle_ep0(&ctx, &s_reb_bad, NULL, 0, NULL, 0, NULL) ==
           RENEW_DBG_ERR_INVALID_ARG);
    assert(fs.reboot_calls == 0);

    /* Active transfer blocks non-forced REBOOT, but FORCE aborts staging & reboots */
    open_len = renew_dbg_encode_open(open_buf, sizeof(open_buf), 64u, 0u,
                                     RENEW_DBG_OPEN_OVERWRITE, "RenewOS/Data/in_flight.bin");
    s_open.w_length = (uint16_t)open_len;
    assert(renew_dbg_handle_ep0(&ctx, &s_open, open_buf, open_len, NULL, 0, NULL) ==
           RENEW_DBG_OK);

    struct renew_dbg_setup s_reb_norm = {
        RENEW_DBG_BMREQ_OUT, RENEW_DBG_REQ_REBOOT, RENEW_DBG_REBOOT_DISK_MODE,
        RENEW_DBG_REBOOT_MAGIC, 0u};
    assert(renew_dbg_handle_ep0(&ctx, &s_reb_norm, NULL, 0, NULL, 0, NULL) ==
           RENEW_DBG_ERR_BUSY);
    assert(fs.reboot_calls == 0);

    struct renew_dbg_setup s_reb_force = {
        RENEW_DBG_BMREQ_OUT, RENEW_DBG_REQ_REBOOT,
        (uint16_t)(RENEW_DBG_REBOOT_DISK_MODE | RENEW_DBG_REBOOT_FORCE),
        RENEW_DBG_REBOOT_MAGIC, 0u};
    assert(renew_dbg_handle_ep0(&ctx, &s_reb_force, NULL, 0, NULL, 0, NULL) ==
           RENEW_DBG_OK);
    assert(mock_find(&fs, "RenewOS/Data/in_flight.bin.tmp") == NULL);
    assert(fs.reboot_calls == 1);
    assert(fs.last_reboot_mode == RENEW_DBG_REBOOT_DISK_MODE);

    st = query_status(&ctx);
    assert((st.flags & RENEW_DBG_STATUS_REBOOT_PEND) != 0u);
    assert(st.reboot_mode == RENEW_DBG_REBOOT_DISK_MODE);
}

int main(void)
{
    test_usb_descriptors();
    test_scsi_bot_and_eject();
    test_usb_trial_watchdog();
    test_osos_disk_mode();
    test_debug_proto();
    printf("test_usb: all tests passed!\n");
    return 0;
}
