/* SPDX-License-Identifier: GPL-3.0-only */
#include "patch.h"
#include "recovery.h"
#include "usb_mode.h"
#include "usb_mode_policy.h"
#include "../rvx-sdk/osos-2.0.5.h"

uint32_t cfw_rvx_lock(void);
void cfw_rvx_unlock(uint32_t);

static struct usb_mode_policy policy;
static bool safe_boot;
static enum usb_debug_mode (*volatile usb_debug)(void);

void cfw_usb_mode_load(void)
{
    uint8_t mode = CFW_USB_MODE_MASS_STORAGE;
    cfw_store_get(CFW_STORE_USB_MODE, &mode, sizeof mode);
    uint32_t irq = cfw_rvx_lock();
    if (!policy.loaded)
        safe_boot = (*(const volatile uint32_t *)(ADDR_WheelState + WheelState_buttons) &
                     WheelButton_Previous) != 0;
    usb_mode_preference(&policy, mode);
    cfw_rvx_unlock(irq);
}

void cfw_usb_mode_ready(void)
{
    uint32_t irq = cfw_rvx_lock();
    policy.ready = true;
    cfw_rvx_unlock(irq);
}

void cfw_usb_mode_set(uint8_t mode)
{
    cfw_store_set(CFW_STORE_USB_MODE, &mode, sizeof mode);
    cfw_usb_mode_load();
}

void cfw_usb_mode_set_debug_override(enum usb_debug_mode (*mode)(void))
{
    usb_debug = mode;
}

static enum usb_debug_mode debug_mode(void)
{
    enum usb_debug_mode (*mode)(void) = usb_debug;
    return mode ? mode() : USB_DEBUG_OFF;
}

static bool wheel_button_held(void)
{
    return (*(const volatile uint32_t *)(ADDR_WheelState + WheelState_buttons) &
            (WheelButton_Center | WheelButton_Next | WheelButton_Previous |
             WheelButton_Play | WheelButton_Menu)) != 0;
}

static int report_vbus(int plugged)
{
    uint32_t irq = cfw_rvx_lock();
    usb_mode_cable(&policy, plugged, plugged && wheel_button_held());
    cfw_rvx_unlock(irq);
    return plugged;
}

/* Both PMU cable events check actual VBUS before acting. Capture that result,
 * not SCSI start/stop or a USB bus reset, which can happen on the same cable. */
PATCH_ARM int cfw_usb_vbus_changed(void)
{
    return report_vbus(((int (*)(void))0x082dc598)());
}

/* Initial power classification, including starts with the cable already in. */
PATCH_ARM int cfw_usb_vbus_initial(void)
{
    return report_vbus(((int (*)(void))0x0813e6e4)());
}

/* Under the IRQ lock: on an already connected cable the host can probe
 * before the first PMU notification. Keep the original button sample. */
static void observe_cable(void)
{
    if (policy.session == USB_SESSION_UNSEEN)
        usb_mode_cable(&policy, true, wheel_button_held());
}

int cfw_usb_mode_use_msc(void)
{
    uint32_t irq = cfw_rvx_lock();
    observe_cable();
    enum usb_session session = policy.session;
    cfw_rvx_unlock(irq);
    return !safe_boot && !cfw_recovery_valid() && usb_mode_msc(session, debug_mode());
}

/* The debug extension's vtable hook still has first refusal. Never take
 * storage back from SCSI, or grant an early probe before settings load. */
static PATCH_ARM __attribute__((used, noinline)) int usb_yield_allowed(void)
{
    uint32_t irq = cfw_rvx_lock();
    observe_cable();
    int allowed = usb_mode_allow(&policy, debug_mode());
    cfw_rvx_unlock(irq);
    return allowed;
}

/* Replay the two verified prologue words only when the OS agrees to yield. */
PATCH_ARM __attribute__((naked)) void cfw_disk_client_yield(void)
{
    __asm__ volatile("push {r0, lr}\n"
                     "bl usb_yield_allowed\n"
                     "cmp r0, #0\n"
                     "pop {r0, lr}\n"
                     "moveq r0, #0\n"
                     "bxeq lr\n"
                     "push {r4, lr}\n"
                     "mov r4, r0\n"
                     "ldr pc, =0x081d8260\n");
}

PATCH_CALL(0x08055aa8, 0x082dc598, cfw_usb_vbus_changed);
PATCH_CALL(0x08055b00, 0x082dc598, cfw_usb_vbus_changed);
PATCH_CALL(0x0813e714, 0x0813e6e4, cfw_usb_vbus_initial);
PATCH_JUMP(ADDR_DiskClient_Yield, 0xe92d4010, 0xe1a04000, cfw_disk_client_yield);
