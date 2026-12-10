/* SPDX-License-Identifier: GPL-3.0-only */
#pragma once
#include <stdbool.h>
#include "store.h"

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
    bool loaded, charge_only;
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

static inline bool usb_mode_allow(enum usb_session session, bool debug_override)
{
    return session == USB_SESSION_STORAGE ||
           (session == USB_SESSION_CHARGE && debug_override);
}
