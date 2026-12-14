#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-only
"""Build RenewOS's system image, optional extensions and theme from source."""

import argparse
import os
import shutil
import subprocess
import sys
import tempfile
from pathlib import Path

from core_extensions import OPTIONAL_IDS, SYSTEM_IDS, local_rvx, pack_system
from renew_apple_assets import add_symbols, copy_font, inputs
from renew_sources import ROOT, SYSTEM, component_source, publish

SDK = ROOT / "rvx-sdk"
THEME = ROOT / "themes/renew-dark"
THEMES = SYSTEM / "themes"
PRIVATE = ROOT / "build/renew-ui-private"


def cross_prefix(prefix):
    gcc = shutil.which(prefix + "gcc")
    if not gcc:
        raise SystemExit(f"Cross-compiler not found: {prefix}gcc")
    return os.path.abspath(gcc).removesuffix("gcc")


def stage_theme(folder):
    apple = folder / "dark/apple"
    shutil.copytree(THEMES / "themes/classic/dark/apple", apple)
    shutil.copyfile(THEME / "theme.toml", folder / "theme.toml")
    for asset in (THEME / "dark/apple").iterdir():
        other = ".toml" if asset.suffix == ".png" else ".png"
        (apple / asset.with_suffix(other).name).unlink(missing_ok=True)
        shutil.copyfile(asset, apple / asset.name)


def compile_theme(folder, work, output):
    subprocess.run(
        [
            sys.executable,
            "-B",
            "-m",
            "rvt",
            "compile",
            folder,
            "--strict",
            "--out",
            work,
        ],
        cwd=THEMES,
        check=True,
    )
    output.mkdir(parents=True, exist_ok=True)
    (work / "renew-dark/renew-dark.rvt").rename(output / "renew-dark.rvt")


def _build_components(work, output, prefix):
    make = [
        "make",
        "-j4",
        "all",
        f"SDK={SDK}",
        f"CROSS_COMPILE={prefix}",
        f"PYTHON={Path(sys.executable).absolute()} -B",
    ]

    def compile_component(identifier, *, system):
        obj = work / "obj" / identifier
        subprocess.run(
            [*make, f"SYSTEM={int(system)}", f"OUT={obj}"],
            cwd=component_source(identifier),
            check=True,
        )
        return obj / f"{identifier}.{'rsm' if system else 'rvx'}"

    image = output / "System/system.rsi"
    image.parent.mkdir(parents=True)
    pack_system(
        image,
        (compile_component(name, system=True).read_bytes() for name in SYSTEM_IDS),
    )
    extensions = output / "Extensions"
    extensions.mkdir()
    for name in OPTIONAL_IDS:
        artifact = compile_component(name, system=False)
        artifact.rename(extensions / artifact.name)
        local_rvx(output, name)


def build(prefix, private_apple_assets=False):
    private = inputs() if private_apple_assets else None
    prefix = cross_prefix(prefix)
    destination = ROOT / "build/renew-ui"
    destination.parent.mkdir(parents=True, exist_ok=True)
    with tempfile.TemporaryDirectory(
        prefix=".renew-ui-", dir=destination.parent
    ) as work:
        work = Path(work)
        output = work / "output/RenewOS"
        _build_components(work, output, prefix)
        theme = work / "theme"
        stage_theme(theme)
        compile_theme(theme, work / "theme-output", output / "Themes")
        if private:
            font, symbols = private
            themed = work / "private/RenewOS/Themes"
            themed.mkdir(parents=True)
            copy_font(font, themed / "renew-ui.ttf")
            add_symbols(THEMES / "rvt/data/osos-2.0.5.json", symbols, theme)
            compile_theme(theme, work / "private-theme-output", themed)
            publish(work / "private", PRIVATE)
        publish(output.parent, destination)
    return destination / "RenewOS"


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--cross-prefix", required=True)
    parser.add_argument(
        "--private-apple-assets",
        action="store_true",
        help="Use separately licensed local SF font and symbol inputs on macOS",
    )
    args = parser.parse_args()
    try:
        print(build(args.cross_prefix, args.private_apple_assets))
    except (OSError, ValueError) as error:
        parser.error(str(error))


if __name__ == "__main__":
    main()
