/* SPDX-License-Identifier: GPL-3.0-only */
#include <assert.h>
#include "usb_mode_policy.h"

static bool host_can_request(const struct usb_mode_policy *mode)
{
    return usb_mode_allow(mode, USB_DEBUG_OFF);
}

int main(void)
{
    struct usb_mode_policy mode = {0};

    /* An early host probe cannot take the disk before settings have loaded. */
    usb_mode_cable(&mode, true, true);
    assert(!host_can_request(&mode));
    usb_mode_preference(&mode, CFW_USB_MODE_CHARGE_ONLY);
    assert(!host_can_request(&mode)); /* recovery and RVX are still using the disk */
    assert(!usb_mode_allow(&mode, USB_DEBUG_STORAGE));
    mode.ready = true;
    assert(!usb_mode_allow(&mode, USB_DEBUG_ONLY)); /* even with a storage gesture */
    assert(usb_mode_allow(&mode, USB_DEBUG_STORAGE));
    assert(host_can_request(&mode));
    usb_mode_cable(&mode, true, false);
    assert(host_can_request(&mode)); /* release of the plug-in button */

    usb_mode_cable(&mode, false, false);
    assert(!host_can_request(&mode));
    usb_mode_cable(&mode, true, false);
    assert(!host_can_request(&mode)); /* opposite-mode override did not persist */
    assert(usb_mode_allow(&mode, USB_DEBUG_STORAGE)); /* USB Debug override */
    assert(!usb_mode_allow(&mode, USB_DEBUG_ONLY));
    usb_mode_preference(&mode, CFW_USB_MODE_MASS_STORAGE);
    usb_mode_cable(&mode, true, true);
    assert(!host_can_request(&mode)); /* setting and later buttons apply on next attach */

    usb_mode_cable(&mode, false, false);
    usb_mode_cable(&mode, true, true);
    assert(!host_can_request(&mode)); /* held button also overrides Mass Storage */
    usb_mode_cable(&mode, false, false);
    assert(!usb_mode_allow(&mode, USB_DEBUG_STORAGE)); /* no new yield after disconnect */
    usb_mode_cable(&mode, true, false);
    assert(host_can_request(&mode));

    mode = (struct usb_mode_policy){.ready = true};
    usb_mode_preference(&mode, 255);
    usb_mode_cable(&mode, true, false);
    assert(host_can_request(&mode)); /* unknown stored values keep the default */
    return 0;
}
