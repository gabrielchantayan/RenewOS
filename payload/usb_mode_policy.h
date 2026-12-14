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
    uint32_t generation;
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

/* Neither a bus reset nor a preference change ends an attachment. A task
 * stop does invalidate its retry, even with VBUS high throughout. */
static inline void usb_mode_cancel_retry(struct usb_mode_policy *mode)
{
    mode->generation++;
}

static inline void usb_mode_cable(struct usb_mode_policy *mode, bool plugged,
                                  bool button_held)
{
    if (!plugged) {
        if (mode->session != USB_SESSION_UNPLUGGED)
            usb_mode_cancel_retry(mode);
        mode->session = USB_SESSION_UNPLUGGED;
    } else if (mode->session <= USB_SESSION_UNPLUGGED) {
        mode->session = button_held ? USB_SESSION_BUTTON_DOWN : USB_SESSION_BUTTON_UP;
        usb_mode_latch(mode);
    }
}

static inline bool usb_mode_retry(const struct usb_mode_policy *mode, uint32_t generation,
                                  uint8_t task_state, bool stopped, bool vbus)
{
    return vbus && !stopped && task_state == 3 && mode->generation == generation &&
           mode->session > USB_SESSION_UNPLUGGED;
}

uint32_t cfw_usb_generation(void);
bool cfw_usb_retry(uint32_t generation, uint8_t task_state, bool stopped, bool vbus);

static inline enum usb_active_mode usb_mode_current(const struct usb_mode_policy *mode,
                                                   enum usb_debug_mode debug)
{
    if (!mode->ready || (mode->session != USB_SESSION_STORAGE &&
                         mode->session != USB_SESSION_CHARGE))
        return USB_INACTIVE;
    if (debug == USB_DEBUG_ONLY)
        return USB_DEBUGGING;
    if (debug == USB_DEBUG_STORAGE)
        return USB_DEBUGGING_STORAGE;
    return mode->session == USB_SESSION_STORAGE ? USB_STORAGE : USB_CHARGE;
}

static inline bool usb_mode_allow(const struct usb_mode_policy *mode, enum usb_debug_mode debug)
{
    enum usb_active_mode current = usb_mode_current(mode, debug);
    return current == USB_STORAGE || current == USB_DEBUGGING_STORAGE;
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
