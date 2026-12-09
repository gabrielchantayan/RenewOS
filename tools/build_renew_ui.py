#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-only
"""Build RenewOS's first-party iPod extensions and theme."""

import argparse
import json
import os
import shutil
import subprocess
import sys
import tempfile
from pathlib import Path

from core_extensions import PINS
from renew_apple_assets import add_symbols, copy_font, inputs
from renew_sources import ROOT, publish, stage, stage_native_flac

SDK = ROOT / "rvx-sdk"
THEME = ROOT / "themes/renew-dark"
PRIVATE = ROOT / "build/renew-ui-private"
EXTRA_EXTENSIONS = ("library-sorting", "playback-log")


def cross_prefix(prefix):
    gcc = shutil.which(prefix + "gcc")
    if not gcc:
        raise SystemExit(f"Cross-compiler not found: {prefix}gcc")
    return os.path.abspath(gcc).removesuffix("gcc")


def stage_theme(source, folder):
    classic = source / "themes/themes/classic/dark/apple"
    apple = folder / "dark/apple"
    shutil.copytree(classic, apple)
    shutil.copyfile(THEME / "theme.toml", folder / "theme.toml")
    for asset in (THEME / "dark/apple").iterdir():
        other = ".toml" if asset.suffix == ".png" else ".png"
        (apple / asset.with_suffix(other).name).unlink(missing_ok=True)
        shutil.copyfile(asset, apple / asset.name)


def compile_theme(source, folder, work, output, extension=None):
    command = [
        sys.executable,
        "-m",
        "rvt",
        "compile",
        folder,
        "--strict",
        "--out",
        work,
    ]
    if extension is not None:
        command.extend(("--extension", extension))
    subprocess.run(command, cwd=source / "themes", check=True)
    output.mkdir(parents=True, exist_ok=True)
    shutil.copyfile(work / "renew-dark/renew-dark.rvt", output / "renew-dark.rvt")


def _build_native_flac(work, output, make_args):
    source = stage_native_flac(output.parent / "Native-FLAC-Source")
    for package in ("codec", "flac"):
        obj = work / "native-flac" / package
        subprocess.run(
            ["make", "-j", "4", "all", *make_args, f"OUT={obj}"],
            cwd=source / "extensions" / package,
            check=True,
        )
        artifact = f"{package}.rvx"
        shutil.copyfile(obj / artifact, output / "Extensions" / artifact)


def build(prefix, private_apple_assets=False, *, with_flac=False):
    private = inputs() if private_apple_assets else None
    prefix = cross_prefix(prefix)
    variant = "renew-ui-flac" if with_flac else "renew-ui"
    source = stage("extensions", ROOT / ".build" / variant / "extensions")
    # The old migration binaries predate the current descriptor ABI. Rebuild
    # the same IDs alongside the fork's packages at the pinned source revision.
    extensions = (*json.loads(PINS.read_text()), *EXTRA_EXTENSIONS)
    appearance = source / "extensions/appearance"
    shutil.copyfile(
        THEME / "assets/lossless-mark.png", appearance / "assets/lossless-mark.png"
    )
    destination = ROOT / "build" / variant
    destination.parent.mkdir(parents=True, exist_ok=True)
    with tempfile.TemporaryDirectory(
        prefix=".renew-ui-", dir=destination.parent
    ) as work:
        work = Path(work)
        output = work / "output/Reprise"
        make_args = [
            f"SDK={SDK}",
            f"CROSS_COMPILE={prefix}",
            f"PYTHON={Path(sys.executable).absolute()}",
        ]
        subprocess.run(
            [
                "make",
                "-j",
                str(min(8, len(extensions))),
                *extensions,
                *make_args,
                f"OUT={work / 'obj'}",
            ],
            cwd=source,
            check=True,
        )
        shutil.copytree(work / "obj/Extensions", output / "Extensions")
        if with_flac:
            _build_native_flac(work, output, make_args)
        theme = work / "theme"
        stage_theme(source, theme)
        compile_theme(source, theme, work / "theme-output", output / "Themes")
        if private:
            font, symbols = private
            themed = work / "private/Reprise/Themes"
            themed.mkdir(parents=True)
            copy_font(font, themed / "renew-ui.ttf")
            catalog = work / "appearance.json"
            with catalog.open("wb") as stream:
                subprocess.run(
                    [
                        sys.executable,
                        SDK / "assets.py",
                        appearance / "manifest.toml",
                        output / "Extensions/appearance.rvx",
                    ],
                    stdout=stream,
                    check=True,
                )
            add_symbols(source / "themes/rvt/data/osos-2.0.5.json", symbols, theme)
            compile_theme(source, theme, work / "private-theme-output", themed, catalog)
            publish(work / "private", PRIVATE)
        publish(output.parent, destination)
    return destination / "Reprise"


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--cross-prefix", required=True)
    parser.add_argument(
        "--private-apple-assets",
        action="store_true",
        help="Use separately licensed local SF font and symbol inputs on macOS",
    )
    parser.add_argument(
        "--with-flac",
        action="store_true",
        help="Build experimental native FLAC and its Codec library for manual installation",
    )
    args = parser.parse_args()
    try:
        print(build(args.cross_prefix, args.private_apple_assets, with_flac=args.with_flac))
    except (OSError, ValueError) as error:
        parser.error(str(error))


if __name__ == "__main__":
    main()
