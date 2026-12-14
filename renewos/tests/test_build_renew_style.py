#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-only
"""Package round trips with the device style loader and the production renderer."""

import importlib.util
import os
import struct
import subprocess
import sys
import tempfile
import unittest
import zlib
from pathlib import Path

ROOT = Path(__file__).resolve().parents[2]
SDK = ROOT / "rvx-sdk"
RENEW = ROOT / "renewos"
sys.path.insert(0, str(ROOT / "tools"))
import build_renew_style as style  # noqa: E402


def atlas(advance: int) -> bytes:
    """A minimal monospaced test face with a different advance in each package."""
    body = bytearray()
    for _ in range(4):
        body.extend(struct.pack("<I", 95))
        bitmap = bytearray()
        for cp in range(32, 127):
            size = 0 if cp == 32 else 2
            metric = advance << 22 | len(bitmap)
            body.extend(struct.pack("<HHBBbbI", cp, 0, size, size, 0, 0, metric))
            if size:
                bitmap.extend(b"\xf0\x0f")
        body.extend(bitmap)
        body.extend(bytes(-len(body) % 4))
    return body


class RenewStyle(unittest.TestCase):
    def test_palette_rejects_unreadable_and_reversed_colors(self):
        for colors in (["161616", "222222"], ["ffffff", "000000"], ["333", "fff"]):
            with self.subTest(colors=colors), self.assertRaises(ValueError):
                style.palette(colors, ["ffffff", "000000"])

    @unittest.skipUnless(
        importlib.util.find_spec("fontTools") and importlib.util.find_spec("PIL"),
        "font conversion requires Pillow and fonttools",
    )
    def test_rasterize_an_outline_font(self):
        from fontTools.fontBuilder import FontBuilder
        from fontTools.pens.ttGlyphPen import TTGlyphPen

        # A deterministic outline, not a system font or a bundled asset.
        builder = FontBuilder(1000, isTTF=True)
        names = [".notdef", "space", "block"]
        builder.setupGlyphOrder(names)
        cmap = {cp: "block" for cp in range(33, 127)}
        cmap.update({32: "space", 0x3A9: "block"})
        builder.setupCharacterMap(cmap)
        pen = TTGlyphPen(None)
        empty = pen.glyph()
        pen.moveTo((0, 0))
        pen.lineTo((0, 600))
        pen.lineTo((400, 600))
        pen.lineTo((400, 0))
        pen.closePath()
        builder.setupGlyf({".notdef": empty, "space": empty, "block": pen.glyph()})
        builder.setupHorizontalMetrics({name: (500, 0) for name in names})
        builder.setupHorizontalHeader(ascent=800, descent=-200)
        builder.setupNameTable({"familyName": "Block", "styleName": "Regular"})
        builder.setupOS2(sTypoAscender=800, sTypoDescender=-200)
        builder.setupPost()
        with tempfile.TemporaryDirectory() as tmp:
            source = Path(tmp) / "Block.ttf"
            builder.save(source)
            data = style.font(source, "Ω")
            with self.assertRaisesRegex(ValueError, "U\\+0416"):
                style.font(source, "Ж")
        magic, size, crc = struct.unpack_from("<4sII", data)
        self.assertEqual(
            (magic, size, crc), (b"RNF1", len(data) - 12, zlib.crc32(data[12:]))
        )
        offset = 12
        for px, line_height in style.FACES:
            count = struct.unpack_from("<I", data, offset)[0]
            self.assertEqual(count, 96)  # No placeholders for missing Latin-1.
            offset += 4 + count * 12
            cp, _, w, h, x, y, metric = struct.unpack_from(
                "<HHBBbbI", data, offset - 12
            )
            self.assertEqual((cp, metric >> 18, x), (0x3A9, px * 8, 0))
            self.assertLessEqual(h + y, line_height)
            last = offset + (metric & 0x3FFFF)
            self.assertEqual(data[last], 0xFF)
            offset = (last + ((w + 1) // 2) * h + 3) & ~3
        self.assertEqual(offset, len(data))

    def test_device_round_trip(self):
        with tempfile.TemporaryDirectory() as tmp:
            folder = Path(tmp) / "Styles"
            folder.mkdir()
            sky = style.palette(["081830", "#BBEAFF"], ["F2F6FF", "183268"])
            (folder / "Sky.RNP").write_bytes(sky)
            (folder / ".hidden.rnp").write_bytes(sky)
            (folder / "Folder.rnp").mkdir()
            (folder / "Short.rnp").write_bytes(sky[:-1])
            (folder / "Long.rnp").write_bytes(sky + b"!")
            (folder / "Damaged.rnp").write_bytes(sky[:-1] + bytes([sky[-1] ^ 1]))
            (folder / "Dim.rnp").write_bytes(style.package(b"RNP1", bytes(8)))
            (folder / "Tiny.rnf").write_bytes(style.package(b"RNF1", atlas(3)))
            (folder / "Wide.rnf").write_bytes(style.package(b"RNF1", atlas(7)))
            (folder / "Huge.rnf").write_bytes(
                struct.pack("<4sII", b"RNF1", 0xFFFFFFFF, 0)
            )
            invalid = atlas(5)
            struct.pack_into("<I", invalid, 12, 0xFFFFFFFF)
            (folder / "Malformed.rnf").write_bytes(style.package(b"RNF1", invalid))

            # Untrusted settings must not resolve paths outside Styles, or
            # read past an unterminated filename to find the suffix.
            (Path(tmp) / "prefs").write_bytes(
                b"\x01" + b"../Sky.RNP".ljust(48, b"\0") + b"x" * 44 + b".rnf"
            )
            # The locale generator uses the stdlib tomllib from Python 3.11.
            python = sys.executable if sys.version_info >= (3, 11) else "python3.11"
            with (Path(tmp) / "ui_locale.inc").open("wb") as out:
                subprocess.run(
                    [python, "-B", "ui/gen_locale.py", "--host"],
                    cwd=RENEW,
                    env={**os.environ, "PYTHONPATH": str(SDK)},
                    stdout=out,
                    check=True,
                )
            exe = Path(tmp) / "style_host"
            subprocess.run(
                [
                    "cc",
                    "-std=c11",
                    "-D_POSIX_C_SOURCE=200809L",
                    "-Wall",
                    "-Wextra",
                    "-Werror",
                    "-fsanitize=undefined",
                    "-fno-sanitize-recover=all",
                    f"-I{tmp}",
                    f"-I{SDK}",
                    "-Iui",
                    "-Ilib",
                    "-Ihal/renewos",
                    "tests/style_host.c",
                    "hal/renewos/style.c",
                    "lib/renew_db.c",
                    "ui/ui_font.c",
                    "ui/ui_locale.c",
                    "-o",
                    exe,
                ],
                cwd=RENEW,
                check=True,
            )
            subprocess.run([exe], cwd=tmp, check=True)


if __name__ == "__main__":
    unittest.main()
