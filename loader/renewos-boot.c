/* RenewOS Classic file boot, included by the Rockbox NOR bootloader.
 * SPDX-License-Identifier: GPL-2.0-or-later
 */
#include "apple/layout.h"
#include "apple/nor/s5l8702/layout.h"
#include "../payload/native/layout.h"
#include "../payload/renew_layout.h"

#define LEGACY_FIRMWARE "/Reprise/Firmware/"
#define COMPANION_BYTES (BOOTSTRAP_BYTES + EXTENSION_BYTES)

_Static_assert(CFW_STAGE_START == OSOS_STAGE && CFW_COMPANION_START == COMPANION_STAGE &&
               CFW_BOOTSTRAP_BYTES == BOOTSTRAP_BYTES &&
               COMPANION_STAGE + COMPANION_BYTES <= CFW_STAGE_END,
               "Bootloader and Apple staging layouts must agree");

#if CFW_PAYLOAD_FILE_OFFSET + CFW_PAYLOAD_BYTES > OSOS_HEADER_BYTES + OSOS_BODY_CAPACITY
#error RenewOS payload exceeds OSOS body capacity
#endif

static unsigned char io_buffer[16384] CACHEALIGN_ATTR;
static unsigned char node_scratch[32768];

/* Hash the DMA buffer before copying through the uncached alias. Reading the
 * entire image back through that alias would cost another pass over DRAM. */
static void stage_bytes(void *out, const void *data, size_t count, uint32_t *crc)
{
    if (crc)
        *crc = crc_32r(data, count, *crc);
    memcpy(out, data, count);
}

/* A failed read never commits a candidate, even if it wrote a partial file. */
typedef uint32_t (*file_reader)(const char *, void *, uint32_t, uint32_t, uint32_t *);

static uint32_t read_fat_file(const char *path, void *out, uint32_t minimum,
                              uint32_t capacity, uint32_t *crc)
{
    int fd = open(path, O_RDONLY);
    if (fd < 0)
        return 0;
    off_t size = filesize(fd);
    uint32_t position = 0;
    if (size >= (off_t)minimum && size <= (off_t)capacity) {
        while (position < (uint32_t)size) {
            uint32_t count = MIN((uint32_t)size - position, sizeof(io_buffer));
            ssize_t got = read(fd, io_buffer, count);
            if (got <= 0 || (uint32_t)got > count)
                break;
            stage_bytes((unsigned char *)out + position, io_buffer, got, crc);
            position += got;
        }
    }
    return close(fd) == 0 && (off_t)position == size ? position : 0;
}

struct boot_disk {
    struct storage_info info;
    uint32_t *crc;
};
static struct boot_disk disk_context;
static struct hfs_volume volume;

static bool read_bytes(void *context, uint64_t offset, void *dst, size_t length)
{
    struct boot_disk *disk = context;
    unsigned shift = disk->info.sector_size == 4096 ? 12 : 9;
    unsigned mask = disk->info.sector_size - 1;
    unsigned char *out = dst;
    while (length) {
        unsigned skip = offset & mask;
        size_t chunk = MIN(length, sizeof(io_buffer) - skip);
        int sectors = (skip + chunk + mask) >> shift;
        if (storage_read_sectors(IF_MD(0,) offset >> shift, sectors, io_buffer))
            return false;
        stage_bytes(out, io_buffer + skip, chunk, disk->crc);
        offset += chunk;
        out += chunk;
        length -= chunk;
    }
    return true;
}

static uint32_t read_hfs_file(const char *path, void *out, uint32_t minimum,
                              uint32_t capacity, uint32_t *crc)
{
    uint8_t fork[80];
    if (hfs_find_file(&volume, path, fork, node_scratch, sizeof(node_scratch)) != HFS_OK)
        return 0;
    uint32_t size = be32(fork + 4);
    if (be32(fork) || size < minimum || size > capacity)
        return 0;
    /* Only hash file data, not the HFS+ catalog and partition reads. */
    disk_context.crc = crc;
    enum hfs_result rc = hfs_fork_transfer(&volume, fork, 0, out, size, read_bytes);
    disk_context.crc = NULL;
    return rc == HFS_OK ? size : 0;
}

/* Original installations have no activation record. Check the same OSOS
 * header and payload bounds as the assembler and Apple handoff, and require
 * a complete companion whose ARM vectors enter the patched startup region. */
static bool valid_companion(const unsigned char *image)
{
    for (unsigned i = 0; i < 32; i += 4) {
        uint32_t instruction = le32_at(image + i);
        uint32_t target = i + 8 + ((instruction & 0xffffff) << 2);
        if (instruction >> 24 != 0xea || target < APPLE_STARTUP_BASE - APPLE_LOADER_BASE ||
            target >= APPLE_ROM_BASE - APPLE_LOADER_BASE)
            return false;
    }
    return true;
}

/* active.bin is published last: little-endian size, IEEE CRC32 for each of
 * renewos.bin and the personalized loader.bin, in that order. No marker is
 * valid for the legacy directory, which is never rewritten by migration. */
static uint32_t load_pair(file_reader load, bool renew)
{
    unsigned char *osos = S5L8702_UNCACHED_ADDR((void *)CFW_STAGE_START);
    unsigned char *loader = S5L8702_UNCACHED_ADDR((void *)CFW_COMPANION_START);
    uint32_t minimum = CFW_PAYLOAD_FILE_OFFSET + 1;
    uint32_t maximum = CFW_PAYLOAD_FILE_OFFSET + CFW_PAYLOAD_BYTES;
    uint8_t marker[16];
    if (renew) {
        if (!load(RENEW_ACTIVE, marker, sizeof(marker), sizeof(marker), NULL))
            return 0;
        uint32_t expected = le32_at(marker);
        if (expected < minimum || expected > maximum || le32_at(marker + 8) != COMPANION_BYTES)
            return 0;
        minimum = maximum = expected;
    }

    uint32_t crc = UINT32_MAX;
    uint32_t bytes = load(renew ? RENEW_FIRMWARE : LEGACY_FIRMWARE "reprise.bin",
                          osos, minimum, maximum, renew ? &crc : NULL);
    if (!bytes || (renew && ~crc != le32_at(marker + 4)) || memcmp(osos, "87021.0", 7))
        return 0;
    for (unsigned i = 12; i <= 20; i += 4)
        if (le32_at(osos + i) != bytes - OSOS_HEADER_BYTES)
            return 0;

    crc = UINT32_MAX;
    if (!load(renew ? RENEW_LOADER : LEGACY_FIRMWARE "loader.bin",
              loader, COMPANION_BYTES, COMPANION_BYTES, renew ? &crc : NULL) ||
        (renew && ~crc != le32_at(marker + 12)) || !valid_companion(loader))
        return 0;
    return bytes;
}

/* FAT did not mount when hfs is true. On failure return to the caller with
 * interrupts and display still active so it can enter the original Apple OS. */
void cfw_run_file(bool hfs)
{
    static struct hfs_disk disk = {read_bytes, &disk_context, 0};
    if (hfs) {
        struct storage_info *info = &disk_context.info;
        storage_get_info(0, info);
        if (info->sector_size != 512 && info->sector_size != 4096)
            return;
        disk.bytes = (uint64_t)info->sector_size * info->num_sectors;
        enum hfs_result rc = hfs_open(&volume, &disk);
        if (rc != HFS_OK && rc != HFS_NOT_UNMOUNTED)
            return;
    }

    file_reader load = hfs ? read_hfs_file : read_fat_file;
    printf("Checking RenewOS...");
    uint32_t osos_bytes = load_pair(load, true);
    if (!osos_bytes) {
        printf("Checking prior firmware...");
        osos_bytes = load_pair(load, false);
        if (!osos_bytes)
            return;
        printf("Booting prior firmware");
    } else {
        printf("Booting RenewOS");
    }

    /* Drain display DMA before transferring control with interrupts masked. */
    const void *companion = S5L8702_UNCACHED_ADDR((void *)CFW_COMPANION_START);
    lcd_shutdown();
    disable_irq();
    disable_fiq();
    ATA_IRQ_MASK = 0;
    ATA_IRQ = ATA_IRQ;
    eint_init();
    memcpy((void *)IRAM0_ORIG, companion, BOOTSTRAP_BYTES);
    commit_discard_idcache();

    /* r0/r1: firmware address/length; r2/r3: companion address/length. */
    typedef void (*entry_fn)(uint32_t, uint32_t, uint32_t, uint32_t);
    ((entry_fn)IRAM0_ORIG)(CFW_STAGE_START, osos_bytes,
                          CFW_COMPANION_START, COMPANION_BYTES);
    while (1);
}
