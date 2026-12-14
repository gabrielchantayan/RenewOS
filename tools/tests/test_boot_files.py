# SPDX-License-Identifier: GPL-3.0-only
"""Exercise the patched bootloader's file reads against host files and disk images."""

import platform
import shutil
import struct
import subprocess
import tempfile
import unittest
import zlib
from pathlib import Path

ROOT = Path(__file__).resolve().parents[2]

# Stand-ins for the Rockbox headers cfw-file-ipod6g.c includes. Staging goes to
# a host buffer, FAT files are host files below the working directory, and the
# disk is an image file read through storage_read_sectors.
SHIM = r"""
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include <fcntl.h>
#include <sys/stat.h>
#include <setjmp.h>
#include <assert.h>
#include <zlib.h>
#define CFW_STAGE_START 0x0b000000u
#define CFW_COMPANION_START 0x0bc00000u
#define CFW_STAGE_END 0x0bffc000u
#define CFW_BOOTSTRAP_BYTES 0x1f800u
#define CACHEALIGN_ATTR
#define HZ 100
#define IF_MD(...)
#define MIN(a, b) ((a) < (b) ? (a) : (b))
static unsigned char staging[CFW_STAGE_END - CFW_STAGE_START], iram[CFW_BOOTSTRAP_BYTES];
#define S5L8702_UNCACHED_ADDR(p) (staging + ((uintptr_t)(p) - CFW_STAGE_START))
#define IRAM0_ORIG iram
static jmp_buf stopped;
static bool display_off;
#define printf(...) ((void)0)
static void lcd_shutdown(void) { display_off = true; }
static void disable_irq(void) {}
static void disable_fiq(void) {}
static void eint_init(void) {}
static unsigned ATA_IRQ_MASK, ATA_IRQ;
#define commit_discard_idcache() longjmp(stopped, 1)
static uint32_t crc_32r(const void *p, uint32_t n, uint32_t crc)
{
    return ~(uint32_t)crc32(~crc, p, n);
}
static off_t filesize(int fd) { struct stat s; assert(!fstat(fd, &s)); return s.st_size; }
static int host_open(const char *p, int flags) { return open(p + 1, flags); }
#define open host_open
struct storage_info { unsigned int sector_size; uint64_t num_sectors; };
static FILE *disk;
static unsigned sector_size;
static void storage_get_info(int drive, struct storage_info *info)
{
    (void)drive;
    fseeko(disk, 0, SEEK_END);
    info->sector_size = sector_size;
    info->num_sectors = ftello(disk) / sector_size;
}
static int storage_read_sectors(uint64_t start, int count, void *buf)
{
    return fseeko(disk, (off_t)(start * sector_size), SEEK_SET) ||
           fread(buf, sector_size, count, disk) != (size_t)count;
}
"""

MAIN = r"""
static void check_file(const char *path, const unsigned char *actual)
{
    FILE *f = fopen(path, "rb");
    assert(f);
    unsigned char want[16384];
    size_t count;
    while ((count = fread(want, 1, sizeof(want), f))) {
        assert(!memcmp(actual, want, count));
        actual += count;
    }
    assert(feof(f));
    fclose(f);
}

/* Return to the caller with the display active to launch Apple firmware, or
 * verify both staged files, including the companion beyond its bootstrap. */
int main(int argc, char **argv)
{
    assert(argc >= 3);
    bool hfs = strcmp(argv[2], "fat");
    if (hfs) {
        assert(argc == 4 && (disk = fopen(argv[2], "rb")));
        sector_size = atoi(argv[3]);
    }
    if (!setjmp(stopped)) {
        cfw_run_file(hfs);
        assert(!display_off);
        return strcmp(argv[1], "stock") ? 2 : 0;
    }
    assert(display_off);
    if (!strcmp(argv[1], "stock"))
        return 3;
    const unsigned char *loader = S5L8702_UNCACHED_ADDR(CFW_COMPANION_START);
    bool prior = !strcmp(argv[1], "prior");
    check_file(prior ? "Reprise/Firmware/reprise.bin" : "RenewOS/Firmware/renewos.bin", staging);
    check_file(prior ? "Reprise/Firmware/loader.bin" : "RenewOS/Firmware/loader.bin", loader);
    assert(!memcmp(iram, loader, CFW_BOOTSTRAP_BYTES));
    return 0;
}
"""

PAYLOAD_OFFSET, PAYLOAD_LIMIT, LOADER = 0xA24500, 0xF0000, 0x2B800
BLOCK = 4096
RENEW = "RenewOS/Firmware/renewos.bin"
LOADER_PATH = "RenewOS/Firmware/loader.bin"
ACTIVE = "RenewOS/Firmware/active.bin"
PRIOR = "Reprise/Firmware/reprise.bin"
PRIOR_LOADER = "Reprise/Firmware/loader.bin"


def boot_source():
    patch = (ROOT / "patches/rockbox/0001-cfw-file-boot.patch").read_text()
    section = patch.split("+++ b/bootloader/cfw-file-ipod6g.c\n", 1)[1]
    section = section.split("diff --git", 1)[0]
    lines = [line[1:] for line in section.splitlines() if line.startswith("+")]
    return "\n".join(
        line
        for line in lines
        if not line.startswith('#include "') or line.endswith('.c"')
    )


def build(root):
    code, binary = root / "boot.c", root / "boot-test"
    code.write_text(SHIM + boot_source() + MAIN)
    subprocess.run(
        ["cc", "-O2", "-I", ROOT / "loader", code, "-lz", "-o", binary], check=True
    )
    return binary


def contents(fill, payload=32769):
    firmware = bytearray([fill]) * (PAYLOAD_OFFSET + payload)
    firmware[:7] = b"87021.0"
    struct.pack_into("<III", firmware, 12, *([len(firmware) - 0x800] * 3))
    loader = bytearray([fill ^ 255]) * LOADER
    for i in range(0, 32, 4):
        struct.pack_into("<I", loader, i, 0xEA000000 | ((0x1A730 - 8 - i) >> 2))
    return firmware, loader


def marker(firmware, loader):
    return struct.pack(
        "<IIII", len(firmware), zlib.crc32(firmware), len(loader), zlib.crc32(loader)
    )


def install(root, files):
    for name, data in files.items():
        target = root / name
        target.parent.mkdir(parents=True, exist_ok=True)
        if data is None:
            target.unlink(missing_ok=True)
        else:
            target.write_bytes(data)


def catalog_disk(files):
    """One leaf, one extent per file. Retain fork offsets for torn-size cases."""
    volume = bytearray(3 * BLOCK)
    struct.pack_into(">2sHI", volume, 1024, b"H+", 4, 1 << 8)

    def fork(buffer, offset, start, size):
        blocks = -(-size // BLOCK)
        struct.pack_into(">Q4xIII", buffer, offset, size, blocks, start, blocks)

    fork(volume, 1024 + 272, 1, 2 * BLOCK)
    volume[BLOCK + 8] = 1
    struct.pack_into(">HI12xH2xI", volume, BLOCK + 14, 1, 1, BLOCK, 2)
    records = []
    for name, folder in (("RenewOS", 16), ("Reprise", 17)):
        for parent, child, ident in (
            (2, name, folder),
            (folder, "Firmware", folder + 2),
        ):
            record = bytearray(88)
            struct.pack_into(">H6xI", record, 0, 1, ident)
            records.append((parent, child, record, None))
    for path, data in files.items():
        root, _, name = path.split("/")
        record = bytearray(248)
        struct.pack_into(">H", record, 0, 2)
        fork(record, 88, len(volume) // BLOCK, len(data))
        records.append((18 if root == "RenewOS" else 19, name, record, path))
        volume.extend(data)
        volume.extend(bytes(-len(data) % BLOCK))
    struct.pack_into(">II", volume, 1024 + 40, BLOCK, len(volume) // BLOCK)
    leaf = 2 * BLOCK
    struct.pack_into(">bBH", volume, leaf + 8, -1, 1, len(records))
    cursor = leaf + 14
    lengths = {}
    for i, (parent, name, record, path) in enumerate(sorted(records), 1):
        struct.pack_into(">H", volume, leaf + BLOCK - 2 * i, cursor - leaf)
        text = name.encode("utf-16-be")
        key = struct.pack(">HIH", 6 + len(text), parent, len(name)) + text
        volume[cursor : cursor + len(key)] = key
        cursor += len(key)
        if path:
            lengths[path] = cursor + 88
        volume[cursor : cursor + len(record)] = record
        cursor += len(record)
    struct.pack_into(">H", volume, leaf + BLOCK - 2 * (len(records) + 1), cursor - leaf)
    disk = classic_disk(volume)
    return disk, {name: len(disk) - len(volume) + pos for name, pos in lengths.items()}


def hfs_volume(root, files):
    """A journaled HFS+ volume holding files, as raw bytes (macOS only)."""
    image, mount = root / "volume.dmg", root / "mount"
    mount.mkdir()
    subprocess.run(
        ["hdiutil", "create", "-size", "16m", "-layout", "SPUD", "-fs", "HFS+J"]
        + ["-volname", "IPOD", "-o", str(image)],
        check=True,
        capture_output=True,
    )
    subprocess.run(
        ["hdiutil", "attach", "-nobrowse", "-mountpoint", str(mount), str(image)],
        check=True,
        capture_output=True,
    )
    try:
        for i in range(300):
            (mount / f"filler-{i}.txt").write_text(str(i))
        for path, data in files.items():
            target = mount / path.lstrip("/")
            target.parent.mkdir(parents=True, exist_ok=True)
            target.write_bytes(data)
    finally:
        subprocess.run(
            ["hdiutil", "detach", str(mount)], check=True, capture_output=True
        )
    raw = root / "volume"
    subprocess.run(
        ["hdiutil", "convert", str(image), "-format", "UDTO", "-o", str(raw)],
        check=True,
        capture_output=True,
    )
    disk = (root / "volume.cdr").read_bytes()
    for i in range(1, 16):
        entry = disk[i * 512 : (i + 1) * 512]
        if entry[48:57] == b"Apple_HFS":
            start, count = struct.unpack_from(">II", entry, 8)
            return disk, disk[start * 512 : (start + count) * 512]
    raise AssertionError("no Apple_HFS partition")


def unclean(disk):
    """The disk with the volume's kHFSVolumeUnmountedBit cleared."""
    disk = bytearray(disk)
    header = disk.index(b"H+\x00\x04")
    disk[header + 6] &= ~1
    return bytes(disk)


def classic_disk(volume, firmware_type=0):
    """An iPod classic disk: MBR in 4 KiB units with the firmware partition
    first, then a 4 KiB-block partition map holding one Apple_HFS volume."""
    firmware_blocks, map_blocks = 64, 63
    volume_blocks = -(-len(volume) // BLOCK)
    data_blocks = 1 + map_blocks + volume_blocks
    disk = bytearray((8 + firmware_blocks + data_blocks) * BLOCK)
    for i, (kind, start, count) in enumerate(
        [(firmware_type, 8, firmware_blocks), (0xAF, 8 + firmware_blocks, data_blocks)]
    ):
        struct.pack_into("<4xB3xII", disk, 446 + 16 * i, kind, start, count)
    disk[510:512] = b"\x55\xaa"
    base = (8 + firmware_blocks) * BLOCK
    disk[base : base + 8] = b"ER" + struct.pack(">HI", BLOCK, data_blocks)
    for i, (start, count, kind) in enumerate(
        [
            (1, map_blocks, b"Apple_partition_map"),
            (1 + map_blocks, volume_blocks, b"Apple_HFS"),
        ],
        1,
    ):
        entry = base + i * BLOCK
        disk[entry : entry + 2] = b"PM"
        struct.pack_into(">III", disk, entry + 4, 2, start, count)
        disk[entry + 48 : entry + 48 + len(kind)] = kind
    start = base + (1 + map_blocks) * BLOCK
    disk[start : start + len(volume)] = volume
    return bytes(disk)


class BootFilesTests(unittest.TestCase):
    def run_boot(self, binary, root, expected, *disk):
        result = subprocess.run(
            [str(binary), expected, *map(str, disk)], cwd=root, capture_output=True
        )
        self.assertEqual(result.returncode, 0, result.stderr.decode())

    def test_fat_activation_and_interrupted_updates(self):
        with tempfile.TemporaryDirectory() as temporary:
            root = Path(temporary)
            binary = build(root)
            firmware, loader = contents(0x34)
            prior, prior_loader = contents(0x78, payload=16385)
            active = marker(firmware, loader)
            # A marker written last only commits one exact, personalized pair.
            steps = [
                ({}, "stock"),
                ({RENEW: firmware, PRIOR_LOADER: prior_loader}, "stock"),
                ({ACTIVE: active}, "stock"),
                ({PRIOR: prior}, "prior"),
                ({ACTIVE: None, LOADER_PATH: loader}, "prior"),
                ({ACTIVE: active[:-1]}, "prior"),
                ({ACTIVE: active + b"x"}, "prior"),
                ({ACTIVE: active}, "renew"),
                ({LOADER_PATH: prior_loader}, "prior"),
                ({LOADER_PATH: loader, ACTIVE: marker(prior, loader)}, "prior"),
                ({ACTIVE: active, RENEW: None}, "prior"),
                ({PRIOR_LOADER: None}, "stock"),
                ({RENEW: firmware}, "renew"),
                ({ACTIVE: None}, "stock"),
            ]
            for index, (updates, expected) in enumerate(steps):
                with self.subTest(step=index):
                    install(root, updates)
                    self.run_boot(binary, root, expected, "fat")

            # Same-size replacement before publication cannot reuse a stale marker.
            install(root, {ACTIVE: active, PRIOR_LOADER: prior_loader})
            with (root / RENEW).open("r+b") as image:
                image.seek(-1, 2)
                image.write(b"!")
            self.run_boot(binary, root, "prior", "fat")

    def test_fat_size_limits_and_wire_layout_both_generations(self):
        with tempfile.TemporaryDirectory() as temporary:
            root = Path(temporary)
            binary = build(root)
            firmware, loader = contents(0x21, payload=PAYLOAD_LIMIT)
            install(root, {PRIOR: firmware, PRIOR_LOADER: loader})
            self.run_boot(binary, root, "prior", "fat")
            install(root, {PRIOR: None, PRIOR_LOADER: None})

            for current in (True, False):
                osos_path, companion_path = (
                    (RENEW, LOADER_PATH) if current else (PRIOR, PRIOR_LOADER)
                )
                for size in (0, PAYLOAD_OFFSET, PAYLOAD_OFFSET + PAYLOAD_LIMIT + 1):
                    with self.subTest(current=current, firmware_size=size):
                        bad = firmware[:size]
                        if size > len(bad):
                            bad += b"x"
                        if size > 24:
                            struct.pack_into("<III", bad, 12, *([size - 0x800] * 3))
                        install(root, {osos_path: bad, companion_path: loader})
                        if current:
                            install(root, {ACTIVE: marker(bad, loader)})
                        self.run_boot(binary, root, "stock", "fat")
                install(root, {osos_path: firmware})
                for bad in (loader[:-1], loader + b"x", bytes(LOADER)):
                    with self.subTest(current=current, loader_size=len(bad)):
                        install(root, {companion_path: bad})
                        if current:
                            install(root, {ACTIVE: marker(firmware, bad)})
                        self.run_boot(binary, root, "stock", "fat")
                install(root, {companion_path: loader})
                for offset in (0, 12, 16, 20):
                    with self.subTest(current=current, header_offset=offset):
                        firmware[offset] ^= 1
                        install(root, {osos_path: firmware})
                        if current:
                            install(root, {ACTIVE: marker(firmware, loader)})
                        self.run_boot(binary, root, "stock", "fat")
                        firmware[offset] ^= 1
                install(root, {osos_path: None, companion_path: None, ACTIVE: None})

    def test_hfs_interrupted_activation_and_complete_pair_fallback(self):
        with tempfile.TemporaryDirectory() as temporary:
            root = Path(temporary)
            binary = build(root)
            firmware, loader = contents(0x56)
            prior, prior_loader = contents(0x89, payload=4096)
            files = {
                RENEW: firmware,
                LOADER_PATH: loader,
                ACTIVE: marker(firmware, loader),
                PRIOR: prior,
                PRIOR_LOADER: prior_loader,
            }
            install(root, files)
            data, sizes = catalog_disk(files)
            image = root / "classic.img"
            image.write_bytes(data)
            self.run_boot(binary, root, "renew", image, 512)
            # A torn loader write past the bootstrap still invalidates the pair.
            last = data.index(loader) + len(loader) - 1
            with image.open("r+b") as handle:
                handle.seek(last)
                handle.write(bytes([loader[-1] ^ 1]))
            self.run_boot(binary, root, "prior", image, 512)
            with image.open("r+b") as handle:
                handle.seek(last)
                handle.write(loader[-1:])
            for path, size, expected in (
                (ACTIVE, 0, "prior"),
                (ACTIVE, 16, "renew"),
                (RENEW, 1 << 32 | len(firmware), "prior"),
                (RENEW, len(firmware), "renew"),
                (LOADER_PATH, LOADER - 1, "prior"),
                (PRIOR_LOADER, LOADER + 1, "stock"),
            ):
                with self.subTest(path=path, size=size):
                    with image.open("r+b") as handle:
                        handle.seek(sizes[path])
                        handle.write(struct.pack(">Q", size))
                    self.run_boot(binary, root, expected, image, 4096)

    @unittest.skipUnless(
        platform.system() == "Darwin" and shutil.which("hdiutil"), "needs hdiutil"
    )
    def test_hfs_layouts_sector_sizes_and_missing_files(self):
        with tempfile.TemporaryDirectory() as temporary:
            root = Path(temporary)
            binary = build(root)
            firmware, loader = contents(0x67)
            active = marker(firmware, loader)
            install(root, {RENEW: firmware, LOADER_PATH: loader})
            files = {
                RENEW: firmware,
                "renewos/firmware/LOADER.BIN": loader,
                ACTIVE: active,
            }
            (root / "full").mkdir()
            (root / "partial").mkdir()
            apm, volume = hfs_volume(root / "full", files)
            _, partial = hfs_volume(
                root / "partial",
                {RENEW: firmware, ACTIVE: active, PRIOR_LOADER: loader},
            )
            images = {
                "apm.img": apm,
                "classic.img": classic_disk(volume),
                "classic-3f.img": classic_disk(volume, 0x3F),
                "partial.img": classic_disk(partial),
                "unclean.img": unclean(classic_disk(volume)),
                "blank.img": bytes(1 << 20),
            }
            for name, data in images.items():
                (root / name).write_bytes(data)
            cases = [
                ("apm.img", 512, "renew"),
                ("classic.img", 512, "renew"),
                ("classic.img", 4096, "renew"),
                ("classic-3f.img", 4096, "renew"),
                ("partial.img", 4096, "stock"),
                ("unclean.img", 4096, "renew"),
                ("blank.img", 4096, "stock"),
                ("classic.img", 2048, "stock"),
            ]
            for name, sector, expected in cases:
                with self.subTest(image=name, sector=sector):
                    self.run_boot(binary, root, expected, root / name, sector)
