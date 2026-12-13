/* SPDX-License-Identifier: GPL-3.0-only */
#include "patch.h"
#include "usb_disk.h"
#include "usb_mode.h"
#include "../rvx-sdk/osos-2.0.5.h"

/* 2.0.5 USBDeviceTask is the sole owner of the controller and this trial.
 * The SCSI task only samples the identity for its INQUIRY response. */
static struct usb_disk_trial disk;
static bool choose_profile;
static volatile bool pure_msc;

/* USBDevice + 0x6c is a 256-byte native DMA buffer object (0x0828b900).
 * +4 is its aligned, uncached pointer, +8 its capacity (0x08394b1c).
 * The separate USBDevice_ep0_buffer is only 32 bytes; don't use it here. */
enum { DESCRIPTOR_DATA = 0x70, DESCRIPTOR_CAPACITY = 0x74 };
#define FIELD(usb, offset, type) (*(type *)((uint8_t *)(usb) + (offset)))

static PATCH_ARM uint32_t clock_us(void)
{
    return ((uint32_t (*)(void))ADDR_Clock_GetMicroseconds)();
}

/* A host with cached descriptors can select a configuration directly.
 * Freeze the profile before either request, including across bus resets. */
static void select_profile(void)
{
    if (!choose_profile)
        return;
    choose_profile = false;
    if (cfw_usb_mode_use_msc()) {
        usb_disk_begin(&disk, clock_us());
        pure_msc = true;
    }
}

/* Only the standard device GET_DESCRIPTOR branch. Vendor EP0, class requests,
 * control writes and native string 3 (the individual serial) stay intact. */
PATCH_ARM void *cfw_usb_descriptor(void *usb, uint32_t *length)
{
    select_profile();
    if (pure_msc) {
        uint16_t value = FIELD(usb, USBDevice_value, uint16_t);
        uint8_t type = value >> 8;
        bool speed = (type == RENEW_USB_DT_CONFIG || type == RENEW_USB_DT_OTHER_SPEED_CFG) &&
                     ((int (*)(void))0x080fd0e4)();
        uint8_t *data = FIELD(usb, DESCRIPTOR_DATA, uint8_t *);
        int n = usb_disk_descriptor(value, speed, data,
                                    FIELD(usb, DESCRIPTOR_CAPACITY, uint32_t), *length);
        if (n != USB_DISK_NATIVE_SERIAL) {
            *length = n;
            return n ? data : NULL;
        }
    }
    return ((void *(*)(void *, uint32_t *))0x0828abf0)(usb, length);
}

PATCH_ARM int cfw_usb_set_configuration(void *usb)
{
    int (*configure)(void *) = (int (*)(void *))0x0828adac;
    select_profile();
    if (!pure_msc)
        return configure(usb);
    uint16_t value = FIELD(usb, USBDevice_value, uint16_t);
    uint32_t ms = usb_disk_elapsed(&disk, clock_us());
    uint16_t index = FIELD(usb, USBDevice_index, uint16_t);
    if (!usb_disk_configuration_allowed(&disk, value, index, ms))
        return 0;
    int ok = configure(usb);
    if (ok)
        usb_disk_configured(&disk, value, ms);
    return ok;
}

/* Both checks are needed: USB_RunDeviceLoop has a separate 2 s idle-timeout
 * path. Returning disconnected takes its normal interface teardown path. */
PATCH_ARM int cfw_usb_connected(void *controller)
{
    int connected = ((int (*)(void *))0x080fcb7c)(controller);
    if (disk.watchdog.state == RENEW_USB_TRIAL_ACTIVE && connected)
        renew_usb_trial_poll(&disk.watchdog, usb_disk_elapsed(&disk, clock_us()));
    if (disk.watchdog.state != RENEW_USB_TRIAL_REVERTED)
        return connected;
    /* Respect a simultaneous physical disconnect or native task stop.
     * 0x0828b330 sets this flag; the loop consumes it at 0x0828b03c. */
    if (!connected || *(volatile uint8_t *)0x089d8af5) {
        renew_usb_trial_init(&disk.watchdog);
        return connected;
    }
    return 0;
}

PATCH_ARM int cfw_usb_device_loop(void *usb)
{
    int (*run)(void *) = (int (*)(void *))ADDR_USB_RunDeviceLoop;
    /* USB_SelectConfigurationOrder sets two configurations only for desktop
     * hosts: [MSC, end] first, then the accessory interfaces. Never change
     * the accessory-only order, or rewrite these shared interface tables. */
    choose_profile = FIELD(usb, USBDevice_configuration_set, uint32_t) == 2;
    renew_usb_trial_init(&disk.watchdog);
    int result = run(usb);
    pure_msc = false;
    choose_profile = false;
    if (disk.watchdog.state != RENEW_USB_TRIAL_REVERTED)
        return result;

    /* The trial timed out before configuration. Retry stock once in this
     * same task using the native shutdown/init pair; the caller performs the
     * final shutdown. No raw storage, arbiter, or controller register writes. */
    renew_usb_trial_init(&disk.watchdog);
    ((int (*)(void *))0x0828b714)(usb);
    ((void (*)(uint32_t))ADDR_Scheduler_YieldOrDelay)(100);
    int accessory = ((int (*)(void))ADDR_USB_IsAccessoryMode)();
    if (((int (*)(void *, int))ADDR_USB_SelectConfigurationOrder)(usb, accessory))
        return result;
    return run(usb);
}

/* The final native identity copy at 0x080f2218 writes [32,36) of the
 * uncached 56-byte standard response. Preserve the native flags, additional
 * length, vendor extension, transfer length and end-pointer return value. */
PATCH_ARM uint8_t *cfw_usb_inquiry(const uint8_t *first, const uint8_t *end, uint8_t *revision)
{
    static const uint8_t identity[] =
        RENEW_SCSI_VENDOR_ID RENEW_SCSI_PRODUCT_ID RENEW_SCSI_PRODUCT_REV;
    _Static_assert(sizeof identity == 8 + 16 + 4 + 1, "SCSI INQUIRY fields");
    if (pure_msc) {
        first = identity;
        end = identity + sizeof identity - 1;
        revision -= 8 + 16;
    }
    return ((uint8_t *(*)(const uint8_t *, const uint8_t *, uint8_t *))0x083e0b08)(
        first, end, revision);
}

PATCH_CALL(0x0813e634, ADDR_USB_RunDeviceLoop, cfw_usb_device_loop);
PATCH_CALL(0x08289be0, 0x0828abf0, cfw_usb_descriptor);
PATCH_CALL(0x0828a6d8, 0x0828adac, cfw_usb_set_configuration);
PATCH_CALL(0x0828b008, 0x080fcb7c, cfw_usb_connected);
PATCH_CALL(0x0828b030, 0x080fcb7c, cfw_usb_connected);
PATCH_CALL(0x080f2218, 0x083e0b08, cfw_usb_inquiry);
