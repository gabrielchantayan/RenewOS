#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-only
"""Package compiled recipes, the bootloader, and the USB helper."""

import argparse
import json
import struct
import sys
import tempfile
from pathlib import Path

import bundle
import core_extensions

sys.path.insert(0, str(Path(__file__).resolve().parents[1]))

from patching.recipes import INTERFACE, fingerprint

ROOT = Path(__file__).resolve().parents[1]
MINIMUM_INSTALLER_VERSION = "0.3.4"
RENEW_MINIMUM_INSTALLER_VERSION = "0.3.5"
PUBLIC_RENEW_UI = ROOT / "build/renew-ui/Reprise"


def public_ui_dir(path):
    if path.resolve() != PUBLIC_RENEW_UI:
        raise ValueError(f"--renew-ui-dir must resolve to {PUBLIC_RENEW_UI}")
    return PUBLIC_RENEW_UI


def minimum_installer_version(requested, renew_ui_dir):
    if requested is not None:
        return requested
    return (
        RENEW_MINIMUM_INSTALLER_VERSION if renew_ui_dir else MINIMUM_INSTALLER_VERSION
    )


def nor_descriptor(build_dir, image):
    ipod = bundle.read(build_dir / "bootloader-ipod6g.ipod", 0x20000)
    code = ipod[8:]
    padded = (len(code) + 15) & ~15
    offset = len(image) - padded
    header = offset - 0x800
    if (
        ipod[4:8] != b"ip6g"
        or int.from_bytes(ipod[:4], "big") != (71 + sum(code)) & 0xFFFFFFFF
        or not code
        or header < 0x310
        or image[:8] != b"87021.0\x03"
        or image[header : header + 8] != b"87021.0\x02"
        or struct.unpack_from("<I", image, header + 12)[0] != padded
        or image[header + 0x40 : header + 0x50] != bytes(16)
        or image[offset:] != code.ljust(padded, b"\0")
    ):
        raise ValueError("Expected a matching Rockbox dual-boot installer")
    return {
        "schema": 1,
        "interface": INTERFACE,
        **fingerprint(image),
        "bootloader_offset": offset,
    }


def export(
    build_dir, helper, version, minimum, out, *, extension_dir=None, renew_ui_dir=None
):
    if renew_ui_dir is not None:
        renew_ui_dir = public_ui_dir(renew_ui_dir)
    nor = bundle.read(build_dir / "install-rockbox-cfw.dfu", 0x20000)
    nor_spec = nor_descriptor(build_dir, nor)
    spec = bundle.helper_spec(helper, version, minimum)
    spec["purpose"] = "release"
    with tempfile.TemporaryDirectory(prefix="reprise-recipes-") as temporary:
        directory = Path(temporary)
        spec["components"]["extensions"] = core_extensions.resolve(
            directory, extension_dir, renew_ui_dir=renew_ui_dir
        )
        if renew_ui_dir is not None:
            spec["components"]["renewos_assets"] = {
                "format": "renewos-assets-v1",
                "files": {
                    "library_sorting": str(
                        core_extensions.local_rvx(renew_ui_dir, "library-sorting")
                    ),
                    "playback_log": str(
                        core_extensions.local_rvx(renew_ui_dir, "playback-log")
                    ),
                    "theme": str(
                        core_extensions.public_asset(
                            renew_ui_dir, "Themes/renew-dark.rvt"
                        )
                    ),
                },
            }
        for name in ("osos", "companion"):
            spec["components"][name] = {
                "format": f"reprise-{name}-recipe-v2",
                "files": {
                    "recipe": str((build_dir / (name + ".json")).resolve()),
                    "data": str((build_dir / (name + ".data")).resolve()),
                },
            }
        descriptor = directory / "nor.json"
        descriptor.write_text(json.dumps(nor_spec) + "\n")
        spec["components"]["nor"] = {
            "format": "reprise-nor-template-v1",
            "files": {
                "image": str((build_dir / "install-rockbox-cfw.dfu").resolve()),
                "descriptor": str(descriptor),
                "uninstaller": str((build_dir / "uninstall-rockbox-cfw.dfu").resolve()),
            },
        }
        return bundle.export(spec, directory, out)


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--build", type=Path, default=ROOT / "build")
    parser.add_argument("--helper", type=Path, required=True)
    parser.add_argument("--version", required=True)
    parser.add_argument(
        "--extension-dir", type=Path, help="Local copies of the pinned RVX packages"
    )
    parser.add_argument(
        "--renew-ui-dir", type=Path, help="Public build/renew-ui/Reprise directory"
    )
    parser.add_argument("--minimum-installer-version")
    parser.add_argument("--out", type=Path, required=True)
    args = parser.parse_args()
    export(
        args.build,
        args.helper,
        args.version,
        minimum_installer_version(args.minimum_installer_version, args.renew_ui_dir),
        args.out,
        extension_dir=args.extension_dir,
        renew_ui_dir=args.renew_ui_dir,
    )
    print(f"Exported firmware bundle: {args.out}")


if __name__ == "__main__":
    main()
