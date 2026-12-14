# SPDX-License-Identifier: GPL-3.0-only
import struct
import sys
import tempfile
import unittest
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parents[1]))
sys.path.insert(0, str(Path(__file__).resolve().parent))

from core_extensions import SYSTEM_IDS, local_rvx, pack_system, rvx, validate_system
from system_fixture import component, write_optional, write_system


class SystemImageTests(unittest.TestCase):
    def setUp(self):
        work = tempfile.TemporaryDirectory()
        self.addCleanup(work.cleanup)
        self.root = Path(work.name).resolve()
        self.image = self.root / "System/system.rsi"
        self.image.parent.mkdir()

    def test_firmware_can_seek_directly_to_each_module(self):
        data = write_system(self.image).read_bytes()
        self.assertEqual(data[:8], b"RSI1\x0e\0\0\0")
        end = 8 + 14 * 44
        for i, identifier in enumerate(SYSTEM_IDS):
            name, offset, length, checksum = struct.unpack_from(
                "<32sIII", data, 8 + i * 44
            )
            self.assertEqual(name, identifier.encode().ljust(32, b"\0"))
            self.assertEqual(offset, (end + 3) & ~3)
            end = offset + length
            self.assertEqual(data[offset : offset + 4], b"RSM1")
            self.assertEqual(checksum, rvx.fnv1a(data[offset + 28 : end]))
        self.assertEqual(end, len(data))

    def test_rejects_damaged_index_and_components(self):
        data = write_system(self.image).read_bytes()
        first = 8 + 14 * 44
        for offset in (
            0,
            4,
            8,
            39,
            40,
            44,
            48,
            first,
            first + 8,
            first + 12,
            len(data) - 1,
        ):
            with self.subTest(offset=offset), self.assertRaises(ValueError):
                damaged = bytearray(data)
                damaged[offset] ^= 1
                self.image.write_bytes(damaged)
                validate_system(self.image)
        for invalid in (data[:-1], data + b"\0"):
            with self.assertRaises(ValueError):
                self.image.write_bytes(invalid)
                validate_system(self.image)

    def test_rejects_valid_module_under_wrong_id(self):
        order = [*SYSTEM_IDS]
        order[0], order[1] = order[1], order[0]
        with self.assertRaisesRegex(ValueError, "codec.*package id"):
            pack_system(self.image, map(component, order))

    def test_system_and_optional_packages_are_not_interchangeable(self):
        write_optional(self.root)
        homebrew = local_rvx(self.root, "homebrew")
        homebrew.write_bytes(b"RSM1" + homebrew.read_bytes()[4:])
        with self.assertRaises(ValueError):
            local_rvx(self.root, "homebrew")
        with self.assertRaises(ValueError):
            local_rvx(self.root, "renewos")
        data = write_system(self.image).read_bytes()
        self.image.write_bytes(data.replace(b"RSM1", b"RVX0", 1))
        with self.assertRaises(ValueError):
            validate_system(self.image)
