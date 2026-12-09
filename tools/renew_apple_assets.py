# SPDX-License-Identifier: GPL-3.0-only
"""Prepare explicitly authorized local assets for private iPod builds."""

import json
import os
import shutil
import subprocess
import sys
from pathlib import Path

FONT_NAME = "SFProRounded-Semibold"
BATTERY_LEVELS = (0, 25, 50, 75, 100)
SYMBOLS = {
    "StatusBarWhite_PlayStatus_Image": "play.fill",
    "NowPlaying_White_Play_Image": "play.fill",
    "NowPlaying_White_Pause_Image": "pause.fill",
    "StatusBarWhite_Lock_Image": "lock.fill",
    "StatusBarWhite_Battery_Image_Plug": "powerplug.fill",
    "StatusBarWhite_Battery_Image_Charge": "battery.100percent.bolt",
    # The pinned stock recolour maps run from empty grey (_0) to full green (_22).
    **{
        f"StatusBarWhite_Battery_Image_{i}": f"battery.{BATTERY_LEVELS[(i * 4 + 11) // 22]}percent"
        for i in range(23)
    },
}


def required_path(variable, is_directory=False):
    value = os.environ.get(variable)
    if not value:
        raise ValueError(f"Private builds require {variable}")
    path = Path(value)
    if not path.is_absolute() or not (
        path.is_dir() if is_directory else path.is_file()
    ):
        expected = "directory" if is_directory else "file"
        raise ValueError(
            f"{variable} must name an existing absolute {expected}: {path}"
        )
    return path


def inputs():
    if sys.platform != "darwin":
        raise ValueError("Private Apple asset builds require macOS")
    font = required_path("RENEWOS_SF_ROUNDED_FONT")
    directory = required_path("RENEWOS_SF_SYMBOLS_DIR", is_directory=True)
    symbols = {
        name: directory / f"{name}.png"
        for name in (*sorted(set(SYMBOLS.values())), "waveform")
    }
    for path in symbols.values():
        if not path.is_file():
            raise ValueError(f"Missing authorized symbol export: {path.name}")
    return font, symbols


def font_kind(path):
    try:
        from fontTools.ttLib import TTFont, TTLibError
    except ImportError as error:
        raise ValueError(
            "Private builds require fonttools in the build Python"
        ) from error
    try:
        with TTFont(path) as font:
            name = font["name"].getDebugName(6)
            if name != FONT_NAME:
                raise ValueError(
                    f"{path.name}: expected PostScript name {FONT_NAME}, got {name!r}"
                )
            if "glyf" in font and "loca" in font:
                return "truetype"
            if "CFF " in font or "CFF2" in font:
                return "cff"
    except (TTLibError, KeyError) as error:
        raise ValueError(f"{path.name}: unreadable font: {error}") from error
    raise ValueError(f"{path.name}: expected TrueType or CFF outlines")


def copy_font(source, destination):
    kind = font_kind(source)
    if kind == "truetype":
        shutil.copyfile(source, destination)
    else:
        if os.environ.get("RENEWOS_ALLOW_FONT_CONVERSION") != "1":
            raise ValueError(
                "Supply a TrueType face, or set RENEWOS_ALLOW_FONT_CONVERSION=1 if licensed to convert"
            )
        subprocess.run(
            [
                "fontforge",
                "-lang=ff",
                "-c",
                "Open($1); Generate($2)",
                source,
                destination,
            ],
            check=True,
        )
    if font_kind(destination) != "truetype":
        raise ValueError("renew-ui.ttf does not have TrueType outlines")


def add_symbols(catalog, paths, folder):
    try:
        from PIL import Image, ImageChops
    except ImportError as error:
        raise ValueError("Private builds require Pillow in the build Python") from error

    def read_alpha(path):
        with Image.open(path) as image:
            if image.format != "PNG" or image.n_frames != 1:
                raise ValueError(f"{path.name}: expected a single PNG image")
            r, g, b, alpha = image.convert("RGBA").split()
        bounds = alpha.getbbox()
        if not bounds or alpha.getextrema()[0] != 0:
            raise ValueError(f"{path.name}: expected a nonempty glyph on transparency")
        mask = alpha.point(lambda value: 255 if value else 0)
        for other in (g, b):
            if ImageChops.multiply(ImageChops.difference(r, other), mask).getbbox():
                raise ValueError(f"{path.name}: expected a monochrome glyph")
        return alpha.crop(bounds)

    def place(alpha, width, height, palette, path):
        scale = min(width / alpha.width, height / alpha.height)
        w = max(1, round(alpha.width * scale))
        h = max(1, round(alpha.height * scale))
        alpha = alpha.resize((w, h), Image.Resampling.LANCZOS)
        if palette:
            intervals = palette - 1  # index zero is transparent
            alpha = alpha.point(
                lambda a: round(round(a * intervals / 255) * 255 / intervals)
                if intervals
                else 0
            )
        canvas = Image.new("L", (width, height))
        canvas.paste(alpha, ((width - w) // 2, (height - h) // 2))
        glyph = Image.new("RGBA", (width, height), "white")
        glyph.putalpha(canvas)
        glyph.save(path, format="PNG")

    masks = {name: read_alpha(path) for name, path in paths.items()}
    assets = {
        entry["name"]: entry for entry in json.loads(catalog.read_text())["bitmaps"]
    }
    apple = folder / "dark/apple"
    for asset, symbol in SYMBOLS.items():
        info = assets[asset]
        (apple / f"{asset}.toml").unlink(missing_ok=True)
        place(
            masks[symbol],
            info["width"],
            info["height"],
            info["palette_colors"],
            apple / f"{asset}.png",
        )
    appearance = folder / "dark/extensions/appearance"
    appearance.mkdir(parents=True)
    place(masks["waveform"], 20, 14, 0, appearance / "lossless-mark.png")
