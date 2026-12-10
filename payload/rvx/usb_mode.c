/* SPDX-License-Identifier: GPL-3.0-only */
#include "internal.h"
#include "cfw.h"
#include "usb_mode.h"

static Pkg *usb_debug;

static int debug_enabled(void)
{
    /* USB Debug reads this setting when it starts. The storage task only
     * consults the cached value; it cannot load a setting from disk. */
    enum { USB_DEBUG_KEY_DEBUGGING = 3 };
    return rvx_cached_int(usb_debug, USB_DEBUG_KEY_DEBUGGING) != 0;
}

void rvx_usb_mode_bind(void)
{
    for (Pkg *p = rvx_packages; p; p = p->next) {
        if (p->state == 2 && cfw_string_equal(p->id, "usb-debug")) {
            usb_debug = p;
            cfw_usb_mode_set_debug_override(debug_enabled);
            return;
        }
    }
}
