/* SPDX-License-Identifier: GPL-3.0-only */
#pragma once
#include "../renewos-v2/usb/usb_msc.h"

/* 2.0.5's MSC interface (0x08a125f8) opens OUT 2 and IN 3 at 0x081564c8.
 * Never advertise the standalone transport's default IN 1 to this controller. */
enum { USB_DISK_NATIVE_SERIAL = -1 };

/* Positive: actual control read length. Zero: stall unsupported requests.
 * Build the entire descriptor even for the initial 8/9-byte host probes. */
static inline int usb_disk_descriptor(uint16_t value, bool high_speed, uint8_t *out,
                                      size_t capacity, uint32_t requested)
{
    const struct renew_usb_msc_desc_cfg cfg = {
        .ep_in = 0x83, .ep_out = 0x02, .high_speed = high_speed, .has_serial = true,
    };
    uint8_t type = value >> 8, index = value;
    size_t n;
    if (type == RENEW_USB_DT_STRING) {
        if (index == RENEW_USB_STR_IDX_SERIAL)
            return USB_DISK_NATIVE_SERIAL;
        n = renew_usb_get_string_desc(index, NULL, out, capacity);
    } else if (index) {
        return 0;
    } else if (type == RENEW_USB_DT_DEVICE) {
        n = renew_usb_build_device_desc(out, capacity, &cfg);
    } else if (type == RENEW_USB_DT_DEVICE_QUALIFIER) {
        n = renew_usb_build_qualifier_desc(out, capacity);
    } else if (type == RENEW_USB_DT_CONFIG || type == RENEW_USB_DT_OTHER_SPEED_CFG) {
        n = renew_usb_build_config_desc(out, capacity, &cfg,
                                        type == RENEW_USB_DT_OTHER_SPEED_CFG);
    } else {
        return 0;
    }
    return (int)(n < requested ? n : requested);
}

/* Clock_GetMicroseconds wraps every ~71 minutes, not at a millisecond
 * boundary. Subtract first, then convert the short trial interval. */
struct usb_disk_trial {
    struct renew_usb_trial watchdog;
    uint32_t origin_us;
};

static inline void usb_disk_begin(struct usb_disk_trial *disk, uint32_t now_us)
{
    disk->origin_us = now_us;
    renew_usb_trial_begin(&disk->watchdog, 0, RENEW_USB_TRIAL_DEFAULT_MS);
}

static inline uint32_t usb_disk_elapsed(const struct usb_disk_trial *disk, uint32_t now_us)
{
    return (now_us - disk->origin_us) / 1000u;
}

static inline bool usb_disk_configuration_allowed(struct usb_disk_trial *disk,
                                                   uint16_t value, uint16_t index,
                                                   uint32_t received_ms)
{
    return value <= 1 && !index && disk->watchdog.state != RENEW_USB_TRIAL_REVERTED &&
           !renew_usb_trial_poll(&disk->watchdog, received_ms);
}

/* SET_CONFIGURATION(1) is the standard host ACK, not an extra vendor
 * operation requiring a Mac helper. Use the request time: opening endpoints
 * can take time, and once native BOT starts we must never yank a live volume. */
static inline void usb_disk_configured(struct usb_disk_trial *disk, uint16_t value,
                                       uint32_t received_ms)
{
    if (value == 1)
        renew_usb_trial_accept_configuration(&disk->watchdog, received_ms);
}
