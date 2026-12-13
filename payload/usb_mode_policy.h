/* SPDX-License-Identifier: GPL-3.0-only */
#pragma once
#include <stdbool.h>
#include "store.h"
#include "usb_mode.h"

/* Keep the plug-in gesture even when VBUS arrives before Preferences_LoadFile. */
enum usb_session {
    USB_SESSION_UNSEEN,
    USB_SESSION_UNPLUGGED,
    USB_SESSION_BUTTON_UP,
    USB_SESSION_BUTTON_DOWN,
    USB_SESSION_STORAGE,
    USB_SESSION_CHARGE,
};

struct usb_mode_policy {
    enum usb_session session;
    bool loaded, charge_only, ready;
};

static inline void usb_mode_latch(struct usb_mode_policy *mode)
{
    if (mode->loaded && (mode->session == USB_SESSION_BUTTON_UP ||
                         mode->session == USB_SESSION_BUTTON_DOWN)) {
        bool held = mode->session == USB_SESSION_BUTTON_DOWN;
        mode->session = mode->charge_only != held ? USB_SESSION_CHARGE
                                                   : USB_SESSION_STORAGE;
    }
}

static inline void usb_mode_preference(struct usb_mode_policy *mode, uint8_t saved)
{
    mode->loaded = true;
    mode->charge_only = saved == CFW_USB_MODE_CHARGE_ONLY;
    usb_mode_latch(mode);
}

static inline void usb_mode_cable(struct usb_mode_policy *mode, bool plugged,
                                  bool button_held)
{
    if (!plugged) {
        mode->session = USB_SESSION_UNPLUGGED;
    } else if (mode->session <= USB_SESSION_UNPLUGGED) {
        mode->session = button_held ? USB_SESSION_BUTTON_DOWN : USB_SESSION_BUTTON_UP;
        usb_mode_latch(mode);
    }
}

static inline bool usb_mode_allow(const struct usb_mode_policy *mode, enum usb_debug_mode debug)
{
    if (!mode->ready || (mode->session != USB_SESSION_STORAGE &&
                         mode->session != USB_SESSION_CHARGE))
        return false;
    return debug == USB_DEBUG_STORAGE ||
           (debug == USB_DEBUG_OFF && mode->session == USB_SESSION_STORAGE);
}

/* Descriptors latch at enumeration. An early boot with VBUS already high
 * may precede settings: advertise the normal disk interface but keep the
 * native yield gate closed until the real choice is known. */
static inline bool usb_mode_msc(enum usb_session session, enum usb_debug_mode debug)
{
    /* EP0 remains available on the disk profile. Debugging can grant
     * storage later on this cable; its yield hook keeps media offline
     * until then. Never expose the composite profile to desktop debug. */
    if (debug != USB_DEBUG_OFF)
        return true;
    return session == USB_SESSION_STORAGE || session == USB_SESSION_BUTTON_UP;
}
