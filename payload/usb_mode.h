/* SPDX-License-Identifier: GPL-3.0-only */
#pragma once
#include <stdint.h>

/* Reload the saved choice without changing an active connection. */
void cfw_usb_mode_load(void);
void cfw_usb_mode_set(uint8_t mode);
/* Snapshot only cached settings. The USB task must not access the filesystem. */
enum usb_debug_mode {
    USB_DEBUG_OFF,
    USB_DEBUG_ONLY,
    USB_DEBUG_STORAGE,
};
void cfw_usb_mode_set_debug_override(enum usb_debug_mode (*mode)(void));
int cfw_usb_mode_use_msc(void);
