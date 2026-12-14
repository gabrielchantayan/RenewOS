/* SPDX-License-Identifier: GPL-3.0-only */
#include <assert.h>
#include <stdlib.h>
#include "../../../payload/native/bindings.h"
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

static void access_init(void *access, unsigned volume);
static void *access_get(void *access, int mode);
static void access_destroy(void *access);
#undef OSOS_VOLUME_ACCESS_INIT
#undef OSOS_VOLUME_ACCESS_GET
#undef OSOS_VOLUME_ACCESS_DESTROY
#define OSOS_VOLUME_ACCESS_INIT access_init
#define OSOS_VOLUME_ACCESS_GET access_get
#define OSOS_VOLUME_ACCESS_DESTROY access_destroy
#include "../../../renewos/hal/usb-debug/files.c"

static uint32_t gate;
#undef ClockRegister_PowerGate0
#define ClockRegister_PowerGate0 ((uintptr_t)&gate)
_Alignas(uint32_t) uint8_t AudioOutputQueue[AudioOutputQueue_underruns + 4];
#include "../../../renewos/hal/usb-debug/events.c"

#define TEST_PATH "/RenewOS/test"
#define LARGE (FILE_TRANSFER * 20 + 13)
static uint32_t now, read_time;
static unsigned opened, closed, deleted, reads, flushes, fail_flush;
static int lose_on_read, short_write;
static struct image {
    uint8_t data[LARGE];
    uint32_t bytes, pos;
    int exists;
} live, part, saved;

static struct image *lookup(void *p)
{
    assert(cfw_disk_idle());
    const char *name = ((struct path *)p)->text;
    if (!strcmp(name, TEST_PATH)) return &live;
    if (!strcmp(name, TEST_PATH ".rvpart")) return &part;
    assert(!strcmp(name, TEST_PATH ".rvbak"));
    return &saved;
}

static int flush_fs(void *fs)
{
    assert(cfw_disk_idle() && fs);
    return ++flushes == fail_flush ? -99 : 0;
}

static void access_init(void *access, unsigned volume)
{
    assert(cfw_disk_idle() && access && !volume);
}

static void *access_get(void *access, int mode)
{
    static void *vtable[] = {[OSOS_VOLUME_FLUSH_SLOT / 4] = flush_fs};
    static void **fs = vtable;
    assert(cfw_disk_idle() && access && mode == 1);
    return &fs;
}

static void access_destroy(void *access) { assert(access); }

uint32_t Clock_GetMicroseconds(void) { return now; }
uint32_t rv_irq_save(void) { return 0; }
void rv_irq_restore(uint32_t irq) { assert(!irq); }

int File_OpenLegacyPath(void *p, uint32_t fork, int mode, void **out)
{
    assert(cfw_disk_idle() && fork == 0x64617461 && (mode == 1 || mode == 2));
    struct image *image = lookup(p);
    if (!image->exists && mode == 1)
        return MISSING;
    image->exists = 1;
    image->pos = 0;
    *out = image;
    ++opened;
    return 0;
}

int File_GetLegacyHandleSize(void *f, uint32_t *bytes)
{
    assert(cfw_disk_idle());
    *bytes = ((struct image *)f)->bytes;
    return 0;
}

int File_DeleteLegacyPath(void *p)
{
    struct image *image = lookup(p);
    ++deleted;
    if (!image->exists)
        return MISSING;
    image->exists = 0;
    image->bytes = 0;
    return 0;
}

int File_CloseLegacyHandle(void *f)
{
    assert(cfw_disk_idle() && f);
    ++closed;
    return 0;
}

int File_ReadLegacyHandle(void *f, void *buf, uint32_t bytes, uint32_t flags, uint32_t *read)
{
    struct image *image = f;
    assert(cfw_disk_idle() && image->exists && !flags && bytes <= FILE_TRANSFER);
    assert(image->pos + bytes <= image->bytes);
    ++reads;
    now += read_time;
    memcpy(buf, image->data + image->pos, bytes);
    image->pos += bytes;
    *read = bytes;
    if (lose_on_read)
        owner = 2;
    return 0;
}

int File_WriteLegacyHandle(void *f, const void *buf, uint32_t bytes, uint32_t flags, uint32_t *written)
{
    struct image *image = f;
    assert(cfw_disk_idle() && image->exists && flags && buf == files_buffer());
    if (short_write) {
        --bytes;
        short_write = 0;
    }
    assert(image->pos + bytes <= sizeof image->data);
    memcpy(image->data + image->pos, buf, bytes);
    image->pos += bytes;
    if (image->bytes < image->pos)
        image->bytes = image->pos;
    *written = bytes;
    return 0;
}

static void request(uint16_t kind, uint16_t nonce)
{
    static const char path[] = TEST_PATH;
    uint32_t header[] = {4, 0};
    unsigned prefix = kind == OPEN_WRITE ? sizeof header : 0;
    memcpy(files_buffer(), header, prefix);
    memcpy(files_buffer() + prefix, path, sizeof path - 1);
    assert(files_receive(kind, nonce, prefix + sizeof path - 1, 1));
    files_apply(1);
}

static void session_test(void)
{
    live.exists = 1;
    live.bytes = 4;
    memcpy(live.data, "test", 4);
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
}

static uint8_t old_data[LARGE - 37], new_data[LARGE];

static void upload(uint32_t length, int replacing)
{
    assert(!files_active());
    owner = ADDR_DiskClient;
    opened = closed = reads = flushes = fail_flush = 0;
    lose_on_read = short_write = read_time = 0;
    live.exists = replacing;
    live.bytes = replacing ? sizeof old_data : 0;
    memcpy(live.data, old_data, live.bytes);
    saved.exists = saved.bytes = 0;

    uint32_t hash = FNV_INIT;
    for (uint32_t i = 0; i < length; ++i)
        hash = (hash ^ new_data[i]) * 16777619u;
    uint32_t header[] = {length, hash};
    memcpy(files_buffer(), header, sizeof header);
    memcpy(files_buffer() + sizeof header, TEST_PATH, sizeof TEST_PATH - 1);
    assert(files_receive(OPEN_WRITE, 9, sizeof header + sizeof TEST_PATH - 1, 1));
    assert(!files_apply(1) && state == OK);
    for (uint32_t pos = 0; pos < length;) {
        uint32_t n = length - pos;
        if (n > FILE_TRANSFER)
            n = FILE_TRANSFER;
        memcpy(files_buffer(), new_data + pos, n);
        assert(files_receive(WRITE_BLOCK, 9, n, 1));
        assert(!files_apply(1) && state == OK);
        pos += n;
        assert(((uint32_t *)files_status(9))[2] == pos);
    }
    assert(files_command(COMMIT, 9));
    assert(!files_status(8));
}

static uint32_t *status(void) { return (uint32_t *)files_status(9); }

static int tick(int allowed)
{
    unsigned before = reads;
    int again = files_apply(allowed);
    assert(reads - before <= SLICE_BLOCKS);
    assert(again == files_active() && again == (status()[0] == BUSY));
    return again;
}

static void until_phase(enum file_phase phase)
{
    unsigned turns = 0;
    while (status()[1] != (uint32_t)phase) {
        assert(++turns < 64 && tick(1));
        assert(!files_command(ABORT, 9) && !files_accept(WRITE_BLOCK, 9, 1));
    }
    assert(!status()[2]);
}

static void complete(int allowed, int expected, uint32_t bytes)
{
    for (unsigned turns = 0; tick(allowed); ++turns)
        assert(turns < 64);
    assert(status()[0] == (expected ? FAILED : OK));
    assert((int32_t)status()[1] == expected && status()[2] == bytes);
    assert(!part.exists && opened == closed);
}

static void check_original(const struct image *file)
{
    assert(file->exists && file->bytes == sizeof old_data);
    assert(!memcmp(file->data, old_data, sizeof old_data));
}

static void commit_test(void)
{
    for (unsigned i = 0; i < sizeof old_data; ++i)
        old_data[i] = i * 31u;
    for (unsigned i = 0; i < sizeof new_data; ++i)
        new_data[i] = i * 13u + 1;

    upload(LARGE, 1);
    until_phase(QUEUED);
    for (enum file_phase p = VERIFY_STAGE; p <= VERIFY_INSTALL; ++p) {
        until_phase(p);
        if (p < INSTALL)
            check_original(&live);
        if (p >= INSTALL)
            check_original(&saved);
        /* Elapsed time wraps while reading the first block. */
        now = UINT32_MAX - 1;
        read_time = SLICE_US;
        assert(tick(1) && status()[1] == (uint32_t)p && status()[2] == FILE_TRANSFER);
        read_time = 0;
        assert(tick(1) && status()[2] > FILE_TRANSFER && status()[2] < sizeof old_data);
    }
    complete(1, 0, LARGE);
    assert(flushes == 3 && live.exists && live.bytes == LARGE);
    assert(!memcmp(live.data, new_data, LARGE));
    check_original(&saved);

    upload(0, 0);
    complete(1, 0, 0);
    assert(live.exists && !live.bytes && !saved.exists);

    for (enum file_phase p = VERIFY_STAGE; p <= VERIFY_INSTALL; ++p) {
        upload(LARGE, 1);
        until_phase(p);
        assert(tick(1));
        int rolling_back = files_stop();
        assert(rolling_back == (p >= INSTALL));
        if (rolling_back)
            until_phase(RESTORE);
        complete(0, EXPIRED, LARGE);
        check_original(&live);

        /* A corrupt readback or a source mutation on the second pass must
         * never count as a successful install. */
        if (p != COPY_BACKUP) {
            upload(LARGE, 1);
            until_phase(p);
            struct image *file = p == VERIFY_BACKUP ? &saved : p == VERIFY_INSTALL ? &live : &part;
            file->data[0] ^= 1;
            complete(1, BAD_HASH, LARGE);
            check_original(&live);
        }
    }
    for (unsigned n = 1; n <= 3; ++n) {
        upload(LARGE, 1);
        fail_flush = n;
        complete(1, -99, LARGE);
        check_original(&live);
    }

    upload(LARGE, 0);
    until_phase(INSTALL);
    short_write = 1;
    complete(1, BAD_SIZE, LARGE);
    assert(!live.exists);

    for (enum file_phase p = RESTORE; p <= VERIFY_RESTORE; ++p) {
        upload(LARGE, 1);
        until_phase(INSTALL);
        short_write = 1;
        until_phase(p);
        assert(files_stop()); /* a second stop cannot interrupt rollback */
        complete(0, BAD_SIZE, LARGE);
        check_original(&live);
        check_original(&saved);

        upload(LARGE, 1);
        until_phase(INSTALL);
        short_write = 1;
        until_phase(p);
        (p == RESTORE ? &saved : &live)->data[0] ^= 1;
        complete(1, RESTORE_FAILED, LARGE);
    }

    for (enum file_phase p = VERIFY_STAGE; p <= VERIFY_RESTORE; ++p) {
        upload(LARGE, 1);
        if (p >= RESTORE) {
            until_phase(INSTALL);
            short_write = 1;
        }
        until_phase(p);
        /* Lose the volume between a read and its paired write. All native
         * operations above assert ownership, including close and delete. */
        lose_on_read = 1;
        assert(!tick(1));
        assert((int32_t)status()[1] == (p >= INSTALL ? RESTORE_FAILED : EXPIRED));
        assert(part.exists);
        if (p < INSTALL)
            check_original(&live);
        else
            check_original(&saved);
    }
    owner = ADDR_DiskClient;
    lose_on_read = 0;
}

static void migration_test(void)
{
    static const char *const read_only[] = {
        "/Reprise/Data/Extensions/renewos/library.db", "/Revola/Data/catalog",
        "/RenewOS/Previous/Firmware/renewos.bin", "/RenewOS/PREVIOUS/active.bin", "/.scrobbler.log"
    };
    unsigned before = deleted;
    assert(!files_command(9, 9)); /* The old bootstrap removal command is retired. */
    for (unsigned i = 0; i < sizeof read_only / sizeof read_only[0]; ++i) {
        const char *name = read_only[i];
        size_t n = strlen(name);
        assert(renew_debug_path((const uint8_t *)name + 1, n - 1, true));
        memcpy(files_buffer() + 8, name, n);
        assert(files_receive(OPEN_WRITE, 9, n + 8, 1));
        assert(!files_apply(1) && !files_active() && state == FAILED);
        assert(error == BAD_TRANSFER && deleted == before);
    }
}

static rv_trace_probe probe;
static void *allocation;
rv_trace_probe volatile *rv_debug_trace_slot(void) { return &probe; }

void *rv_alloc(rv_extension_handle self, uint32_t bytes)
{
    assert(!self && !allocation);
    allocation = calloc(1, bytes);
    return allocation;
}

void rv_free(rv_extension_handle self, void *ptr)
{
    assert(!self && allocation == ptr);
    free(ptr);
    allocation = NULL;
}

static void monitor_test(void)
{
    uint32_t reply[8];
    now = UINT32_MAX - 5;
    events_start(NULL, 2);
    assert(probe && events_poll(NULL));
    now += EVENT_LEASE_US - 1;
    assert(events_drain(reply, sizeof reply) == 8 && !reply[0]);
    now += 2; /* an empty drain also renewed the lease */
    gate = PowerGate0_ATA;
    assert(events_poll(NULL));
    probe(RV_TRACE_LOAD_BEGIN, 5);
    assert(events_drain(reply, sizeof reply) == sizeof reply);
    assert(reply[0] == 2 && reply[3] == EVENT_DISK_POWER && reply[4] == 0);
    assert(reply[6] == RV_TRACE_LOAD_BEGIN && reply[7] == 5);
    now += EVENT_LEASE_US - 1;
    probe(RV_TRACE_LOAD_END, 1);
    assert(events_poll(NULL));
    ++now;
    assert(!events_poll(NULL) && !probe && !allocation);
    assert(events_drain(reply, sizeof reply) == 8 && !reply[0]);
    events_start(NULL, 2);
    assert(events_poll(NULL));
    events_start(NULL, 0);
    assert(!events_poll(NULL) && !probe && !allocation);
}

int main(void)
{
    session_test();
    commit_test();
    migration_test();
    monitor_test();
    return 0;
}
