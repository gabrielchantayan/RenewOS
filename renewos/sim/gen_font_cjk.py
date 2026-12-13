# SPDX-License-Identifier: GPL-3.0-only
"""Build the embedded, lossless CJK bitmap atlas from GNU Unifont.

Run `make -C renewos font-cjk` to fetch and verify the two upstream HEX files.
For offline regeneration pass their directory to this script instead. Normal
firmware and simulator builds use the checked-in header and need no downloads.
"""

import gzip
import hashlib
import sys
from pathlib import Path
from urllib.request import urlopen

VERSION = "17.0.05"
SOURCE = f"https://unifoundry.com/pub/unifont/unifont-{VERSION}/font-builds/"
DIGESTS = {
    "unifont": "2ae5311c8e123e9e85f5331cd012aa99757071df23243f1487fdbf8f3acd86be",
    "unifont_jp": "ecf9455c8a44b09e3f645e6b1bab4ac22a57399bf19b1f8e950e11af9523df8c",
}
OUTPUT = Path(__file__).resolve().parents[1] / "ui/ui_cjk_data.h"

# Dense blocks, most frequent first. The modern Hangul syllables have their
# own two-part index. Avoid Unifont's visible placeholders for unassigned slots.
RANGES = (
    (0x4E00, 0x9FFF),
    (0x3041, 0x3096),
    (0x3099, 0x30FF),
    (0x3000, 0x303F),
    (0x3400, 0x4DBF),
    (0xFF01, 0xFFBE),
    (0xFFC2, 0xFFC7),
    (0xFFCA, 0xFFCF),
    (0xFFD2, 0xFFD7),
    (0xFFDA, 0xFFDC),
    (0xFFE0, 0xFFE6),
    (0x3105, 0x312F),
    (0x31A0, 0x31BF),
    (0x31F0, 0x31FF),
    (0x3131, 0x318E),
    (0x1100, 0x11FF),
    (0xA960, 0xA97C),
    (0xD7B0, 0xD7C6),
    (0xD7CB, 0xD7FB),
    (0xF900, 0xFA6D),
    (0xFA70, 0xFAD9),
    (0xFE10, 0xFE19),
    (0xFE30, 0xFE4F),
    (0x3200, 0x321E),
    (0x3220, 0x33FF),
    # Bopomofo tones, Korean won, and punctuation/symbols used in track titles.
    (0x02C7, 0x02C7),
    (0x02C9, 0x02CB),
    (0x02D9, 0x02D9),
    (0x203B, 0x203B),
    (0x20A9, 0x20A9),
    (0x2605, 0x2606),
    (0x2661, 0x2661),
    (0x2665, 0x2665),
    (0x2669, 0x266F),
    (0x2764, 0x2764),
)


def load(name):
    filename = f"{name}-{VERSION}.hex.gz"
    if len(sys.argv) > 1:
        raw = (Path(sys.argv[1]) / filename).read_bytes()
    else:
        with urlopen(SOURCE + filename, timeout=30) as response:
            raw = response.read()
    if hashlib.sha256(raw).hexdigest() != DIGESTS[name]:
        raise ValueError(f"Unexpected SHA-256 for {filename}")
    return {
        int(cp, 16): bytes.fromhex(bits)
        for cp, bits in (
            line.split(":") for line in gzip.decompress(raw).decode().splitlines()
        )
    }


def bitmap(cp, data):
    if cp in (0x115F, 0x1160, 0x3164, 0xFFA0):
        return bytes(32)  # Hangul fillers, not the font's diagnostic boxes.
    if cp != 0x3000 and not any(data):
        raise ValueError(f"Blank U+{cp:04X}")
    if len(data) == 16:
        if 0xFF61 <= cp <= 0xFFDC:
            return bytes(b for row in data for b in (row, 0))
        return b"".join((row << 4).to_bytes(2, "big") for row in data)
    if len(data) != 32:
        raise ValueError(f"Invalid dimensions for U+{cp:04X}")
    return data


def generate():
    standard, japanese = (load(name) for name in DIGESTS)
    # The Japanese font also carries Plane 2/3 ideographs including JIS X 0213.
    # Add the common Japanese surname variant tsuchiyoshi (土 over 口) by
    # exchanging the two horizontal bars of the 士 radical in 吉.
    tsuchi = bytearray(japanese[0x5409])
    tsuchi[6:8], tsuchi[14:16] = tsuchi[14:16], tsuchi[6:8]
    japanese[0x20BB7] = bytes(tsuchi)

    # A glyph is four pairs of 8x4 tiles. Separate left and right dictionaries
    # keep indices within uint16_t. Hangul additionally reuses whole 16x8 halves.
    tiles = ({}, {})

    def encode(data):
        return tuple(
            tiles[side].setdefault(data[i + side : i + 8 : 2], len(tiles[side]))
            for i in range(0, len(data), 8)
            for side in (0, 1)
        )

    glyphs = []
    variants = []
    ranges = []
    for first, last in RANGES:
        ranges.append((first, last, len(glyphs)))
        for cp in range(first, last + 1):
            # Kana use Japanese forms even when displaying a Japanese title in
            # another locale. Unified Han defaults to the Chinese glyph.
            source = japanese if 0x3041 <= cp <= 0x30FF else standard
            glyphs.append(encode(bitmap(cp, source[cp])))
            if (0x3400 <= cp <= 0x9FFF or 0xF900 <= cp <= 0xFAD9) and (
                japanese[cp] != standard[cp]
            ):
                variants.append(cp)

    sparse = []
    for name, keys in (
        ("jp", sorted(variants)),
        ("plane2", sorted(cp for cp in japanese if 0x20000 <= cp < 0x30000)),
        ("plane3", sorted(cp for cp in japanese if 0x30000 <= cp < 0x40000)),
    ):
        sparse.append((name, len(glyphs), [cp & 0xFFFF for cp in keys]))
        glyphs.extend(encode(bitmap(cp, japanese[cp])) for cp in keys)

    halves = {}
    hangul = []
    for cp in range(0xAC00, 0xD7A4):
        data = bitmap(cp, standard[cp])
        hangul.append(
            tuple(halves.setdefault(data[i : i + 16], len(halves)) for i in (0, 16))
        )
    pieces = [encode(data) for data in halves]
    if max(map(len, (*tiles, halves, glyphs))) > 65536:
        raise ValueError("CJK atlas exceeds 16-bit indices")

    size = (
        4 * sum(map(len, tiles)) + 16 * len(glyphs) + 8 * len(pieces) + 4 * len(hangul)
    )
    size += 2 * sum(len(keys) for _, _, keys in sparse)
    if size > 1100 * 1024:
        raise ValueError(f"CJK atlas exceeds native image budget: {size} bytes")

    with OUTPUT.open("w", encoding="utf-8", newline="\n") as out:
        out.write(f"""/* SPDX-License-Identifier: GPL-2.0-or-later WITH Font-exception-2.0
 * Generated by renewos/sim/gen_font_cjk.py from GNU Unifont {VERSION}.
 * Copyright (C) 1998-2026 Roman Czyborra, Paul Hardy, Qianqian Fang,
 * Andrew Miller, Johnnie Weaver, David Corbett, Ælla Chiana Moskopp,
 * Rebecca Bettencourt, Minseo Lee, Ho-Seok Ee, et al. See NOTICE.
 */
#ifndef RENEWOS_UI_CJK_DATA_H
#define RENEWOS_UI_CJK_DATA_H

#include <stdint.h>

""")

        def array(name, rows, width, bits=16):
            out.write(f"static const uint{bits}_t ui_cjk_{name}[][{width}] = {{\n")
            for row in rows:
                out.write("    {" + ",".join(map(str, row)) + "},\n")
            out.write("};\n\n")

        array("left", tiles[0], 4, 8)
        array("right", tiles[1], 4, 8)
        array("glyphs", glyphs, 8)
        array("halves", pieces, 4)
        array("hangul", hangul, 2)
        for name, start, keys in sparse:
            out.write(f"enum {{ UI_CJK_{name.upper()} = {start} }};\n")
            out.write(f"static const uint16_t ui_cjk_{name}[] = {{\n")
            for i in range(0, len(keys), 12):
                out.write("    " + ",".join(map(str, keys[i : i + 12])) + ",\n")
            out.write("};\n\n")
        out.write("static const uint16_t *ui_cjk_bitmap(uint32_t cp) {\n")
        for first, last, offset in ranges:
            out.write(
                f"    if (cp >= 0x{first:04X}u && cp <= 0x{last:04X}u) "
                f"return ui_cjk_glyphs[{offset}u + cp - 0x{first:04X}u];\n"
            )
        out.write("    return NULL;\n}\n\n#endif /* RENEWOS_UI_CJK_DATA_H */\n")
    print(f"{OUTPUT.name}: {len(glyphs) + len(hangul)} glyphs, {size} B")


if __name__ == "__main__":
    generate()
