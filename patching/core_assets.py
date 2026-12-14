# SPDX-License-Identifier: GPL-3.0-only
"""The runtime's own bitmaps, payload/rvx/assets/<name>.png as Settings pane
icons (menu masks), lz-compressed behind a header and an rvx entry table after
the runtime in renewos.bin, then its text pools raw. Entry offsets are relative
to the trailer; the runtime reads an icon while it is shown and a pool at boot
and on a language switch."""

import struct
import sys
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parents[1] / "rvx-sdk"))
import bitmap
import rvx

MAGIC = 0x41435652  # RVCA
HEADER = struct.Struct("<4I")  # magic, count, bytes, reserved
MAX_COUNT = 32  # RVX_CORE_ASSETS_MAX in payload/rvx/internal.h


def build(folder, pools=()):
    """The trailer of the bitmaps in `folder` and the (name, data) text pools."""
    pngs = sorted(folder.glob("*.png"))
    pools = list(pools)
    entries = bytearray()
    payloads = bytearray()
    base = HEADER.size + rvx.ENTRY.size * (len(pngs) + len(pools))
    for png in pngs:
        mask = bitmap.png_to_bmap(png.read_bytes(), "icon")
        stream = rvx.lz_encode(mask)
        entries += rvx.ENTRY.pack(
            rvx.fnv1a(png.stem.encode()),
            rvx.KIND_BITMAP,
            rvx.LZ,
            rvx.PRELOAD.index("optional"),
            0,
            base + len(payloads),
            len(stream),
            len(mask),
        )
        payloads += rvx.padded(stream)
    for name, data in pools:
        entries += rvx.ENTRY.pack(
            rvx.fnv1a(name.encode()),
            rvx.KIND_TRANSLATIONS,
            rvx.RAW,
            rvx.PRELOAD.index("never"),
            0,
            base + len(payloads),
            len(data),
            len(data),
        )
        payloads += rvx.padded(data)
    count = len(pngs) + len(pools)
    if count > MAX_COUNT:
        raise ValueError(f"The runtime reads at most {MAX_COUNT} assets, not {count}")
    total = base + len(payloads)
    return HEADER.pack(MAGIC, count, total, 0) + entries + payloads
