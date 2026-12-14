/* SPDX-License-Identifier: GPL-3.0-only */
#include "internal.h"
#include "cfw.h"
#include "usb_mode.h"

static Pkg *usb_debug;

static enum usb_debug_mode debug_mode(void)
{
    enum { USB_DEBUG_KEY_DISK_MODE = 2, USB_DEBUG_KEY_DEBUGGING = 3 };
    if (!rvx_cached_int(usb_debug, USB_DEBUG_KEY_DEBUGGING))
        return USB_DEBUG_OFF;
    return rvx_cached_int(usb_debug, USB_DEBUG_KEY_DISK_MODE) ? USB_DEBUG_STORAGE
                                                            : USB_DEBUG_ONLY;
}

void rvx_usb_mode_bind(void)
{
    for (Pkg *p = rvx_packages; p && p->system; p = p->next) {
        if (p->state == 2 && cfw_string_equal(p->id, "usb-debug")) {
            usb_debug = p;
            cfw_usb_mode_set_debug_override(debug_mode);
            return;
        }
    }
}
