#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-only
"""Write Classic dark's generated recolour rule files from the stock colours.

Each bitmap in RULES gets `dark/apple/<Name>.toml` mapping every stock colour
through a tonal curve: two luma anchors joined by a line, clamped between
them, give the output grey; the stock alpha is kept. Colours with a chroma at
or above the rule's threshold (the red of a calendar header, the purple of a
Genius atom) pass through unchanged, so only the greys move. Every colour the
bitmap uses is listed, which is what keeps the iPod's result free of stray
stock pixels; a colour the curve leaves unchanged is left out because the
format forbids identity pairs. RGB565 targets lose the low bits the format
drops. The remaining .toml files in dark/apple/ are hand-written.

    python3 themes/classic/recolor.py --firmware osos.bin [--check]

--check regenerates in memory and reports files that differ, writing nothing.
"""

import argparse
import sys
from pathlib import Path

HERE = Path(__file__).resolve().parent
ROOT = HERE.parents[1]
sys.path.insert(0, str(ROOT))

from rvt import bitmaps, catalog, derive, firmware  # noqa: E402

# A curve: (stock luma, output grey) at two points; the line through them,
# clamped to the output range. A falling curve inverts a glyph.
SURFACE = ((0x5B, 0x10), (0xFC, 0x2F))  # the recoloured status bar's range
CELL = ((0x90, 0x26), (0xFF, 0x3C))  # a step above the #181818 background
CELL_DIM = ((0x90, 0x20), (0xFF, 0x30))
# Apple draws the day cells for a white page. Their corners hold its white and
# the pixels beside them blend toward it. Classic dark clears the corners and
# keeps the blend as alpha, so the cells round off on the dark grid.
CORNER_CELLS = ("Calendar_Active_Cell", "Calendar_Inactive_Cell")
WELL = ((0x80, 0x3C), (0xFF, 0x6E))  # the Disk Mode empty bar's grey
GLYPH = ((0x00, 0xE8), (0xA0, 0xA0))  # a dark glyph on transparent, inverted
PAGE = ((0x00, 0xD8), (0xFF, 0x2E))  # a dark glyph on an opaque white page
THUMB = ((0x80, 0x80), (0xFF, 0xC8))  # a white thumb that must stay a thumb
KNOB = ((0x25, 0x25), (0xFF, 0xC8))  # the Genius knob in THUMB's silver
TRACK = ((0xAC, 0x33), (0xFC, 0x4A))  # the playing progress track
# The track's translucent rows are its reflection on the floor below; at the
# stock alphas they need a brighter grey than the track to show on dark.
TRACK_REFLECTION = ((0xAC, 0x70), (0xFC, 0x90))
DIM = ((0x80, 0x80), (0xFF, 0xE4))  # light art kept, its white taken off glare
# Relight runs on paletted bitmaps only; the one RGB565 proxy square gets a
# curve that lands on relight's background and icon greys.
SQUARE = ((0xB0, 0x8C), (0xD8, 0x19))

CHROMA = 24  # below this a colour counts as grey; the extension's accent tint agrees
NEUTRAL = 2  # at most this much cast: the battery outline, not its blue-cast body
CAST = 64  # greys with a colour cast still count as grey; saturated dots pass
ALL = 256  # every colour, whatever its chroma
# The status bar battery has three treatments, told apart by colour cast. Its
# neutral-grey outline and nub go brighter than the stock #63 so the frame
# shows on the dark bar. Its blue-cast empty body goes dark. The translucent
# white reflection under it is dropped. The coloured charge fill keeps its hue
# and scales each channel by BATTERY_FILL, which darkens its highlights most.
# The stock charge and plug glyphs draw on the darkened fill.
BATTERY = object()
BATTERY_OUTLINE = ((0x60, 0x6A), (0xC8, 0x90))
BATTERY_BODY = ((0x54, 0x26), (0xA4, 0x50))
BATTERY_FILL = ((0x60, 0.9), (0xFF, 0.7))  # (stock luma, channel scale)

RULES = {
    "Lozenge_Left_White_Image": (SURFACE, CHROMA),
    "Lozenge_Middle_White_Image": (SURFACE, CHROMA),
    "Lozenge_Right_White_Image": (SURFACE, CHROMA),
    "System_Input_Field_Left_Image": (SURFACE, CHROMA),
    "System_Input_Field_Middle_Image": (SURFACE, CHROMA),
    "System_Input_Field_Right_Image": (SURFACE, CHROMA),
    "OptionBar_White_Well_Center_Image": (SURFACE, CHROMA),
    "OptionBar_White_Well_LeftCap_Image": (SURFACE, CHROMA),
    "OptionBar_White_Well_RightCap_Image": (SURFACE, CHROMA),
    "OptionBar_NowPlaying_Well_Center_Image": (SURFACE, CHROMA),
    "OptionBar_NowPlaying_Well_LeftCap_Image": (SURFACE, CHROMA),
    "OptionBar_NowPlaying_Well_RightCap_Image": (SURFACE, CHROMA),
    "WorldClock_Graybar_Image": (SURFACE, CHROMA),
    "Calendar_Active_Cell": (CELL, ALL),
    "Calendar_Inactive_Cell": (CELL_DIM, ALL),
    "Settings_DateTime_Calendar_Image": (DIM, 96),
    "Genius_Slider_Image": (KNOB, CHROMA),
    "NowPlaying_ProgressBar_Active_Background_Image": (TRACK, CHROMA),
    "CapacityView_Detailed_EmptyCenter_Image": (WELL, CHROMA),
    "CapacityView_Detailed_EmptyLeft_Image": (WELL, CHROMA),
    "CapacityView_Detailed_EmptyRight_Image": (WELL, CHROMA),
    "CapacityView_Detailed_Edge_Image": (WELL, CHROMA),
    "Settings_About_Capacity_Fill_Image": (WELL, CHROMA),
    "Settings_About_Capacity_LeftCap_Image": (WELL, CHROMA),
    "Settings_About_Capacity_RightCap_Image": (WELL, CHROMA),
    **{f"StatusBarWhite_Battery_Image_{i}": (BATTERY, CHROMA) for i in range(23)},
    "Media_VideoStatusIcon_Image": (GLYPH, CHROMA),
    "Podcasts_video_solo_Image": (GLYPH, CHROMA),
    "Media_Genius_Refresh_Image": (GLYPH, CHROMA),
    "Media_Genius_Normal_Image": (GLYPH, CAST),
    "Playlist_Genius_Icon": (GLYPH, CAST),
    "Settings_About_Bubble_Deselected_Image": (GLYPH, CHROMA),
    "Media_OTGPlaylist_Image": (PAGE, CHROMA),
    "No_Content_iTunesU_Small_Image": (SQUARE, ALL),
    "OptionBar_NowPlaying_Thumb_Center_Image": (THUMB, CHROMA),
    "OptionBar_NowPlaying_Thumb_LeftCap_Image": (THUMB, CHROMA),
    "OptionBar_NowPlaying_Thumb_RightCap_Image": (THUMB, CHROMA),
}


def line(curve, level: int) -> float:
    (x0, y0), (x1, y1) = curve
    value = y0 + (level - x0) * (y1 - y0) / (x1 - x0)
    return min(max(value, min(y0, y1)), max(y0, y1))


def gray(curve, level: int) -> int:
    return round(line(curve, level))


def target(color: bytes, curve, chroma: int, rgb565: bool) -> bytes | None:
    """The replacement for one stock colour, or None to leave it alone."""
    red, green, blue, alpha = color
    cast = max(red, green, blue) - min(red, green, blue)
    if alpha == 0:
        return None
    luma = derive.luma(red, green, blue)
    if curve is BATTERY and cast >= chroma:
        scale = line(BATTERY_FILL, luma)
        out = bytes((*(round(c * scale) for c in (red, green, blue)), alpha))
    elif cast >= chroma:
        return None
    else:
        if curve is BATTERY:
            if alpha < 255 and luma > 0xC0:
                return bytes(4)
            curve = BATTERY_OUTLINE if cast <= NEUTRAL else BATTERY_BODY
        elif curve is TRACK and alpha < 255:
            curve = TRACK_REFLECTION
        level = gray(curve, luma)
        out = bytes((level, level, level, alpha))
    if rgb565:
        out = firmware.quantize_565(out)
    return None if out == color else out


def corner_colors(info, bitmap: bytes, curve) -> dict[bytes, bytes]:
    """The day cell's corner colours. The corner turns clear. The pixel beside
    it takes the grey of the pixel further in. Its alpha is the share of colour
    its blend toward the white page kept."""
    pixels = bitmaps.decode_pixels(info, bitmap[info["data_offset"] :])
    width, height = info["width"], info["height"]

    def at(x: int, y: int) -> bytes:
        offset = (y * width + x) * 4
        return bytes(pixels[offset : offset + 4])

    out: dict[bytes, bytes] = {}
    places = set()
    for x, y, dx, dy in (
        (0, 0, 1, 1),
        (width - 1, 0, -1, 1),
        (0, height - 1, 1, -1),
        (width - 1, height - 1, -1, -1),
    ):
        out[at(x, y)] = bytes(4)
        places.add((x, y))
        for sx, sy in ((dx, 0), (0, dy)):
            edge, inner = at(x + sx, y + sy), at(x + 2 * sx, y + 2 * sy)
            if not inner[0] < edge[0] < 255:
                raise ValueError(
                    f"corner pixel {edge.hex()} is no blend of {inner.hex()}"
                )
            share = (255 - edge[0]) / (255 - inner[0])
            level = gray(curve, derive.luma(*inner[:3]))
            mapped = bytes((level, level, level, round(edge[3] * share)))
            if out.setdefault(edge, mapped) != mapped:
                raise ValueError(f"corner colour {edge.hex()} blends two ways")
            places.add((x + sx, y + sy))
    for y in range(height):
        for x in range(width):
            if (x, y) not in places and at(x, y) in out:
                raise ValueError(f"corner colour {at(x, y).hex()} also at ({x}, {y})")
    return out


def pairs(entries, stock, name: str):
    """The sorted colour pairs of one rule file."""
    index = entries.resolve(name, name)
    info = entries.assets[index]
    curve, chroma = RULES[name]
    rgb565 = derive.is_565(info)
    bitmap = stock.bitmap(index)
    corners = corner_colors(info, bitmap, curve) if name in CORNER_CELLS else {}
    result = []
    for color in firmware.stock_colors(info, bitmap):
        out = corners.get(color) or target(color, curve, chroma, rgb565)
        if out is not None:
            result.append((color, out))
    result.sort(key=lambda pair: derive.key(pair[0]))
    derive.check_recolor(result, info, name)
    return result


def main(argv=None) -> int:
    parser = argparse.ArgumentParser(description=__doc__.split("\n\n")[0])
    parser.add_argument("--firmware", type=Path, required=True, help="osos.bin")
    parser.add_argument("--check", action="store_true", help="compare, write nothing")
    args = parser.parse_args(argv)
    entries = catalog.load(None)
    stock = firmware.Firmware(args.firmware, entries)
    stale = []
    for name in sorted(RULES):
        path = HERE / "dark" / "apple" / f"{name}.toml"
        rules = pairs(entries, stock, name)
        text = firmware.recolor_text(rules)
        if args.check:
            if not path.exists() or path.read_text() != text:
                stale.append(path.name)
        else:
            path.write_text(text)
            print(f"{path.name}: {len(rules)} colour pairs")
    for name in stale:
        print(f"{name}: differs from the table", file=sys.stderr)
    return 1 if stale else 0


if __name__ == "__main__":
    sys.exit(main())
