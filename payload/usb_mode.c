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

struct usb_mode_status cfw_usb_mode_status(void)
{
    uint32_t irq = cfw_rvx_lock();
    struct usb_mode_status status = {
        .saved = policy.charge_only ? CFW_USB_MODE_CHARGE_ONLY : CFW_USB_MODE_MASS_STORAGE,
        .current = usb_mode_current(&policy, debug_mode()),
    };
    cfw_rvx_unlock(irq);
    return status;
}

uint32_t cfw_usb_generation(void)
{
    uint32_t irq = cfw_rvx_lock();
    uint32_t generation = policy.generation;
    cfw_rvx_unlock(irq);
    return generation;
}

bool cfw_usb_retry(uint32_t generation, uint8_t task_state, bool stopped, bool vbus)
{
    uint32_t irq = cfw_rvx_lock();
    bool retry = usb_mode_retry(&policy, generation, task_state, stopped, vbus);
    cfw_rvx_unlock(irq);
    return retry;
}

/* USBDeviceTask posts a new request after storing state (+6) under its
 * lock. Stop only sets the native flag while the controller is connected;
 * remember the request itself, including during the powered-down delay. */
static void cancel_retry(void)
{
    uint32_t irq = cfw_rvx_lock();
    usb_mode_cancel_retry(&policy);
    cfw_rvx_unlock(irq);
}

PATCH_ARM void cfw_usb_task_signal(void *event)
{
    cancel_retry();
    ((void (*)(void *))0x0808346c)(event);
}

PATCH_ARM int cfw_usb_task_stop(void *usb)
{
    cancel_retry();
    return ((int (*)(void *))0x0828b330)(usb);
}

static bool wheel_button_held(void)
{
    return (*(const volatile uint32_t *)(ADDR_WheelState + WheelState_buttons) &
            (WheelButton_Center | WheelButton_Next | WheelButton_Previous |
             WheelButton_Play | WheelButton_Menu)) != 0;
}

static int report_vbus(int plugged, bool falling)
{
    uint32_t irq = cfw_rvx_lock();
    /* PMU bits 0x20 and 0x40 can be pending together. If VBUS is already
     * high again, retire the old retry without synthesizing a button edge. */
    if (falling && plugged)
        usb_mode_cancel_retry(&policy);
    usb_mode_cable(&policy, plugged, plugged && wheel_button_held());
    cfw_rvx_unlock(irq);
    return plugged;
}

/* Both PMU cable events check actual VBUS before acting. Capture that result,
 * not SCSI start/stop or a USB bus reset, which can happen on the same cable. */
PATCH_ARM int cfw_usb_vbus_changed(void)
{
    return report_vbus(((int (*)(void))0x082dc598)(), false);
}

PATCH_ARM int cfw_usb_vbus_falling(void)
{
    return report_vbus(((int (*)(void))0x082dc598)(), true);
}

/* Initial power classification, including starts with the cable already in. */
PATCH_ARM int cfw_usb_vbus_initial(void)
{
    return report_vbus(((int (*)(void))0x0813e6e4)(), false);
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

/* These two timer callers discard r0. Never replace the model methods:
 * activation and RVX progress screens still use the originals. */
volatile uint8_t cfw_usb_screen_bound, cfw_power_screen_bound;

PATCH_ARM void cfw_usb_sync_tick(void *model)
{
    /* Original BLNE follows cmp r0,#0. Leave the countdown, timer rearm
     * and return-to-Connected branches at 0814e710 and below alone. */
    if (model && !cfw_usb_screen_bound)
        ((void (*)(void *))ADDR_DiskModeModel_NotifySyncArrows)(model);
}

PATCH_ARM void cfw_power_tick(void)
{
    if (!cfw_power_screen_bound) {
        ((void (*)(void))0x081c056c)();
        return;
    }
    /* 081c056c -> 081c0880: keep the native model update (+18, +1c),
     * omit only its two property broadcasts to the removed views.
     * 081c0594 still performs the independent state-3 layout transition. */
    void *model = *(void *volatile *)0x089d86f8;
    if (model)
        ((void (*)(void *))0x081c07e0)(model);
}

PATCH_CALL_WORD(0x0814e70c, 0x1b0000ef, cfw_usb_sync_tick);
PATCH_CALL(0x081c058c, 0x081c056c, cfw_power_tick);
PATCH_CALL(0x0813e548, 0x0808346c, cfw_usb_task_signal);
PATCH_CALL(0x0813e580, 0x0828b330, cfw_usb_task_stop);
PATCH_CALL(0x08055aa8, 0x082dc598, cfw_usb_vbus_changed);
PATCH_CALL(0x08055b00, 0x082dc598, cfw_usb_vbus_falling);
PATCH_CALL(0x0813e714, 0x0813e6e4, cfw_usb_vbus_initial);
PATCH_JUMP(ADDR_DiskClient_Yield, 0xe92d4010, 0xe1a04000, cfw_disk_client_yield);
