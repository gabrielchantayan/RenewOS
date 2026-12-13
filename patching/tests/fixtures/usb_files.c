/* SPDX-License-Identifier: GPL-3.0-only */
#include <assert.h>
#include "rv_api.h"
#include "osos-2.0.5.h"
#undef RV_ARM
#define RV_ARM

/* Supply the same arbiter and application fields sampled by the firmware. */
static uint8_t app[App_disk_mode_state + 1], *published = app;
static uintptr_t owner;
#undef ADDR_App
#undef ADDR_StorageArbiter
#undef ADDR_DiskClient
#define ADDR_App ((uintptr_t)&published)
#define ADDR_StorageArbiter ((uintptr_t)&owner - StorageArbiter_owner)
#define ADDR_DiskClient 1u
#include "../../../renewos/hal/usb-debug/files.c"

static uint32_t now;
static unsigned opened, closed, deleted;
static int file;

uint32_t Clock_GetMicroseconds(void) { return now; }
uint32_t rv_irq_save(void) { return 0; }
void rv_irq_restore(uint32_t irq) { assert(!irq); }

int File_OpenLegacyPath(void *p, uint32_t fork, int mode, void **out)
{
    assert(cfw_disk_idle() && fork == 0x64617461 && (mode == 1 || mode == 2));
    assert(!strcmp(((struct path *)p)->text, mode == 1 ? "/Reprise/test" : "/Reprise/test.rvpart"));
    *out = &file;
    ++opened;
    return 0;
}

int File_GetLegacyHandleSize(void *f, uint32_t *bytes)
{
    assert(cfw_disk_idle() && f == &file);
    *bytes = 4;
    return 0;
}

int File_DeleteLegacyPath(void *p)
{
    assert(cfw_disk_idle() && !strcmp(((struct path *)p)->text, "/Reprise/test.rvpart"));
    ++deleted;
    return 0;
}

int File_CloseLegacyHandle(void *f)
{
    assert(cfw_disk_idle() && f == &file);
    ++closed;
    return 0;
}

int File_ReadLegacyHandle(void *f, void *buf, uint32_t bytes, uint32_t flags, uint32_t *read)
{
    assert(cfw_disk_idle() && f == &file && !flags && bytes == 4);
    memcpy(buf, "test", 4);
    *read = bytes;
    return 0;
}

int File_WriteLegacyHandle(void *f, const void *buf, uint32_t bytes, uint32_t flags, uint32_t *written)
{
    assert(cfw_disk_idle() && f == &file && flags && buf == files_buffer());
    *written = bytes;
    return 0;
}

static void request(uint16_t kind, uint16_t nonce)
{
    static const char path[] = "/Reprise/test";
    uint32_t header[] = {4, 0};
    unsigned prefix = kind == OPEN_WRITE ? sizeof header : 0;
    memcpy(files_buffer(), header, prefix);
    memcpy(files_buffer() + prefix, path, sizeof path - 1);
    assert(files_receive(kind, nonce, prefix + sizeof path - 1, 1));
    files_apply(1);
}

int main(void)
{
    /* A debug preference change alone cannot take the disk from SCSI. */
    app[App_disk_mode_state] = DiskModeState_Idle;
    request(OPEN_READ, 1);
    assert(!files_active() && state == FAILED && !opened);
    owner = ADDR_DiskClient;
    app[App_disk_mode_state] = DiskModeState_Reloading;
    request(OPEN_WRITE, 2);
    assert(!files_active() && state == FAILED && !opened && !deleted);

    app[App_disk_mode_state] = DiskModeState_Idle;
    request(OPEN_READ, 3);
    assert(files_active() && opened == 1);
    assert(files_command(0x8004, 3));
    owner = 2; /* handed off after USB accepted work, before the UI timer */
    files_apply(1);
    assert(!files_active() && !files_reply(3, 4) && !closed);
    owner = ADDR_DiskClient;
    request(OPEN_READ, 4);
    assert(files_command(0x8004, 4));
    files_apply(1);
    assert(!memcmp(files_reply(4, 4), "test", 4));
    assert(files_command(CLOSE, 4));
    files_apply(1);
    assert(!files_active() && closed == 1);

    request(OPEN_WRITE, 5);
    assert(files_active() && deleted == 1);
    app[App_in_disk_mode] = 1;
    files_expire();
    assert(!files_active() && state == FAILED && closed == 1 && deleted == 1);
    app[App_in_disk_mode] = 0;
    request(OPEN_WRITE, 6);
    files_stop(); /* normal handoff cleans up before the yield hook unbinds */
    assert(!files_active() && closed == 2 && deleted == 3);
    now = UINT32_MAX - 50;
    request(OPEN_WRITE, 7);
    now += SESSION_US + 1;
    files_expire();
    assert(!files_active() && closed == 3 && deleted == 5);
    return 0;
}
