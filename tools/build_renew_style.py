#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-only
"""Build a RenewOS palette or font. Copy the result into
/Reprise/Data/Extensions/renewos/Styles/ on the iPod, then eject.

  python3 tools/build_renew_style.py palette Sky.rnp --dark 081830 BBEAFF --light F2F6FF 183268
  python3 tools/build_renew_style.py font MyFont.ttf Book.rnf --extra 'ΑΒΓαβγ'

Use up to 32 files of each type. The filename becomes the display name.
Font conversion needs Pillow 9.2+ and fonttools; no font parser runs on the iPod.
"""

from __future__ import annotations

import argparse
import re
import struct
import zlib
from pathlib import Path

MAX_FONT = 256 * 1024
# Pixel size (and baseline) and line box as used by the built-in faces.
FACES = ((12, 15), (14, 17), (16, 20), (20, 25))


def package(magic: bytes, data: bytes) -> bytes:
    return struct.pack("<4sII", magic, len(data), zlib.crc32(data)) + data


def color(text: str) -> int:
    if not re.fullmatch(r"#?[0-9a-fA-F]{6}", text):
        raise ValueError(f"expected RRGGBB, got {text!r}")
    r, g, b = bytes.fromhex(text.removeprefix("#"))
    return (r >> 3) << 11 | (g >> 2) << 5 | (b >> 3)


def luminance(bg: int, accent: int, alpha: int) -> int:
    # Mirror ui_blend565_32, including truncation to panel precision. Use
    # integer linear channel levels as in style.c, including the .05 offset.
    result = 5_000_000
    for shift, mask, weight in ((11, 31, 2126), (5, 63, 7152), (0, 31, 722)):
        a, b = (value >> shift & mask for value in (bg, accent))
        c = ((a * (32 - alpha) + b * alpha) >> 5) / mask
        linear = c / 12.92 if c <= 0.04045 else ((c + 0.055) / 1.055) ** 2.4
        result += weight * round(10_000 * linear)
    return result


def palette(dark: list[str], light: list[str]) -> bytes:
    data = bytearray()
    for mode, pair in (("dark", dark), ("light", light)):
        bg, accent = map(color, pair)
        surfaces = [luminance(bg, accent, alpha) for alpha in (0, 6)]
        text = [luminance(bg, accent, alpha) for alpha in (27, 32)]
        low, high = (surfaces, text) if mode == "dark" else (text, surfaces)
        if min(high) * 2 < max(low) * 9:
            raise ValueError(
                f"{mode} palette: text needs 4.5:1 contrast on both plain and "
                "selected rows; move the background and accent closer to "
                + ("black and white" if mode == "dark" else "white and black")
            )
        data.extend(struct.pack("<HH", bg, accent))
    return package(b"RNP1", data)


def glyph(face, cp: int, height: int) -> tuple[int, int, int, int, int, bytes]:
    char = chr(cp)
    advance = round(face.getlength(char) * 16)
    if not 1 <= advance <= 32 * 16:
        raise ValueError(f"invalid advance for U+{cp:04X} at {face.size}px")
    if cp == 32:
        return advance, 0, 0, 0, 0, b""
    mask, (x, top) = face.getmask2(char, mode="L", anchor="ls")
    box = mask.getbbox()
    if not box:
        raise ValueError(f"blank glyph for U+{cp:04X} at {face.size}px")
    left, first, right, end = box
    w, h = right - left, end - first
    x += left
    if w > 40 or h > height or not -8 <= x <= 8:
        raise ValueError(f"U+{cp:04X} does not fit the {face.size}px line box")
    y = min(height - h, max(0, face.size + top + first))
    # Two coverage samples per byte; row-aligned, high nibble first.
    pixels = bytearray()
    for row in range(first, end):
        start = row * mask.size[0]
        for col in range(left, right, 2):
            a = (mask[start + col] + 8) // 17
            b = (mask[start + col + 1] + 8) // 17 if col + 1 < right else 0
            pixels.append(a << 4 | b)
    if not any(pixels):
        raise ValueError(f"glyph for U+{cp:04X} is too faint at {face.size}px")
    return advance, w, h, x, y, pixels


def font(source: Path, extra: str) -> bytes:
    try:
        from fontTools.ttLib import TTFont, TTLibError
        from PIL import ImageFont
    except ImportError as error:
        raise ValueError("install Pillow and fonttools for font conversion") from error

    # FreeType will happily draw .notdef for missing characters. Never put
    # those in the atlas: real built-in glyphs must remain reachable.
    try:
        with TTFont(source, lazy=True) as tt:
            available = set(tt.getBestCmap() or ())
    except TTLibError as error:
        raise ValueError(f"invalid font: {error}") from error
    required = set(range(32, 127))
    requested = {ord(c) for c in extra}
    for cp in sorted(required | requested):
        if not chr(cp).isprintable() or cp > 0xFFFF or cp not in available:
            raise ValueError(f"unsupported or missing character U+{cp:04X}")
    latin = {cp for cp in range(161, 256) if chr(cp).isprintable()}
    points = sorted(required | requested | (latin & available))
    if len(points) * 12 * len(FACES) > MAX_FONT:
        raise ValueError("too many characters for a 256 KiB font")

    body = bytearray()
    for size, height in FACES:
        face = ImageFont.truetype(
            str(source), size, layout_engine=ImageFont.Layout.BASIC
        )
        body.extend(struct.pack("<I", len(points)))
        bitmap = bytearray()
        for cp in points:
            advance, w, h, x, y, pixels = glyph(face, cp, height)
            metrics = advance << 18 | len(bitmap)
            body.extend(struct.pack("<HHBBbbI", cp, 0, w, h, x, y, metrics))
            bitmap.extend(pixels)
            if len(body) + len(bitmap) > MAX_FONT:
                raise ValueError("font exceeds 256 KiB; use fewer extra characters")
        body.extend(bitmap)
        body.extend(bytes(-len(body) % 4))
    return package(b"RNF1", body)


def main() -> None:
    parser = argparse.ArgumentParser(
        description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter
    )
    commands = parser.add_subparsers(dest="kind", required=True)
    colors = commands.add_parser(
        "palette", help="paired dark and light colors in RGB hex"
    )
    colors.add_argument("output", type=Path, metavar="NAME.rnp")
    for mode in ("dark", "light"):
        colors.add_argument(
            f"--{mode}", nargs=2, required=True, metavar=("BACKGROUND", "ACCENT")
        )
    fonts = commands.add_parser("font", help="rasterize a TrueType or OpenType font")
    fonts.add_argument("source", type=Path)
    fonts.add_argument("output", type=Path, metavar="NAME.rnf")
    fonts.add_argument(
        "--extra",
        default="",
        help=(
            "additional BMP characters beyond Latin-1; for joining Arabic "
            "letters include the shaped presentation forms. Missing glyphs "
            "fall back to the built-in font."
        ),
    )
    args = parser.parse_args()
    suffix = ".rnp" if args.kind == "palette" else ".rnf"
    name = args.output.name
    if (
        args.output.suffix.lower() != suffix
        or name.startswith((".", " "))
        or len(name.encode("utf-8")) > 47
        or re.search(r'[\x00-\x1f:*?"<>|\\]', name)
    ):
        parser.error(f"use a filename of at most 47 UTF-8 bytes ending in {suffix}")
    try:
        data = (
            palette(args.dark, args.light)
            if args.kind == "palette"
            else font(args.source, args.extra)
        )
        args.output.write_bytes(data)
    except (ValueError, OSError) as error:
        parser.error(str(error))


if __name__ == "__main__":
    main()
