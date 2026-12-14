#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-only
"""Share Theme Studio's named palettes and imagery between installer and player."""

import argparse
import json
import sys
from array import array
from pathlib import Path

STUDIO = Path(__file__).resolve().parents[1] / "showcase/themes/studio"


def catalog():
    source = (STUDIO / "catalog.js").read_text(encoding="utf-8")
    themes = json.loads(
        source.removeprefix("const themeCatalog = ").strip().removesuffix(";")
    )
    if [t["id"] for t in themes] != [*range(9, 27), *range(9)]:
        raise ValueError("Theme indices must match saved preferences")
    return themes


def artwork(theme):
    return STUDIO / "images" / Path(theme["image"]).name


def installer_catalog(path):
    themes = catalog()
    # Vite serves Theme Studio's image directory directly at the public root.
    for theme in themes:
        if theme["image"]:
            image = artwork(theme)
            if not image.is_file():
                raise FileNotFoundError(image)
            theme["image"] = "/" + image.name
    data = json.dumps(themes, ensure_ascii=False) + "\n"
    # Cargo and pnpm share the file. Avoid a Vite reload when both start in dev.
    if not path.is_file() or path.read_text(encoding="utf-8") != data:
        path.write_text(data, encoding="utf-8")


def rgb565(rgb):
    return ((rgb >> 8) & 0xF800) | ((rgb >> 5) & 0x7E0) | ((rgb >> 3) & 31)


def header(path):
    with path.open("w", encoding="utf-8") as out:
        for t in catalog():
            index = t["id"]
            image = index - 9 if t["image"] else -1
            bg, ac, paper, ink = (
                rgb565(int(t[k][1:], 16)) for k in ("dark", "night", "light", "day")
            )
            print(
                f'[{index}] = {{"{t["name"]}", {{{bg},{paper}}}, {{{ac},{ink}}}, '
                f'{{"{t["nightName"]}","{t["dayName"]}"}}, {image}}},',
                file=out,
            )


def scenery(path):
    from PIL import Image

    # A single sequential read supplies the picker. Full frames are read by index on demand.
    path.parent.mkdir(parents=True, exist_ok=True)
    tmp = path.with_suffix(".tmp")
    with tmp.open("wb") as out:
        themes = catalog()
        for size in ((160, 120), (320, 240)):
            for t in themes:
                if not t["image"]:
                    continue
                with Image.open(artwork(t)) as src:
                    image = src.convert("RGB").resize(size, Image.Resampling.LANCZOS)
                    # Pillow 12.1 renamed getdata to get_flattened_data.
                    data = getattr(image, "get_flattened_data", None)
                    pixels = array(
                        "H",
                        (
                            ((r & 248) << 8) | ((g & 252) << 3) | (b >> 3)
                            for r, g, b in (data() if data else image.getdata())
                        ),
                    )
                    if sys.byteorder != "little":
                        pixels.byteswap()
                    pixels.tofile(out)
    tmp.replace(path)


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    group = parser.add_mutually_exclusive_group(required=True)
    group.add_argument("--header", type=Path)
    group.add_argument("--scenery", type=Path)
    group.add_argument("--installer", type=Path)
    args = parser.parse_args()
    if args.installer:
        installer_catalog(args.installer)
    elif args.header:
        header(args.header)
    else:
        scenery(args.scenery)
