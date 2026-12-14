/* SPDX-License-Identifier: GPL-3.0-only */
#pragma once
#include <stdint.h>
#include "../rvx-sdk/osos-2.0.5.h"

/* Refusing future SCSI requests does not eject a mounted disk. The arbiter,
 * not the USB preference or cable state, tells us who owns the volume. */
static inline int cfw_disk_owned(void)
{
    return *(volatile uintptr_t *)(ADDR_StorageArbiter + StorageArbiter_owner) ==
           ADDR_DiskClient;
}

/* While OSOS is entering disk mode or reloading, even a locally owned
 * volume may already be unmounted. Only for work after App publication. */
static inline int cfw_disk_idle(void)
{
    const volatile uint8_t *app = *(uint8_t *volatile *)ADDR_App;
    return app && app[App_disk_mode_state] == DiskModeState_Idle &&
           !app[App_in_disk_mode] && cfw_disk_owned();
}

/* Reload the saved choice without changing an active connection. */
void cfw_usb_mode_load(void);
/* Enable native handoff once boot-time volume users and debug setup finish. */
void cfw_usb_mode_ready(void);
void cfw_usb_mode_set(uint8_t mode);
/* Snapshot only cached settings. The USB task must not access the filesystem. */
enum usb_debug_mode {
    USB_DEBUG_OFF,
    USB_DEBUG_ONLY,
    USB_DEBUG_STORAGE,
};
void cfw_usb_mode_set_debug_override(enum usb_debug_mode (*mode)(void));
int cfw_usb_mode_use_msc(void);

/* The current policy governs new requests, not ownership or safe removal. */
enum usb_active_mode {
    USB_INACTIVE,
    USB_STORAGE,
    USB_CHARGE,
    USB_DEBUGGING,
    USB_DEBUGGING_STORAGE,
};

struct usb_mode_status {
    uint8_t saved;
    enum usb_active_mode current;
};
struct usb_mode_status cfw_usb_mode_status(void);

/* RVX publishes these only after installing the replacement layouts. */
extern volatile uint8_t cfw_usb_screen_bound, cfw_power_screen_bound;
