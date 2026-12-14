#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-only
"""Package compiled recipes, the bootloader, and the USB helper."""

import argparse
import json
import mmap
import struct
import sys
from pathlib import Path

import bundle
import core_extensions
from version import RENEW_VERSION, bundle_version, valid_version

import firmware

sys.path.insert(0, str(Path(__file__).resolve().parents[1]))

from patching.recipes import INTERFACE, fingerprint

ROOT = Path(__file__).resolve().parents[1]
PUBLIC_RENEW_UI = ROOT / "build/renew-ui/RenewOS"

# The release exporter and receipt verifier use the same component inventory.
COMPONENTS = {
    "osos": (
        "reprise-osos-recipe-v2",
        {"recipe": "osos.json", "data": "osos.data"},
    ),
    "companion": (
        "reprise-companion-recipe-v2",
        {"recipe": "companion.json", "data": "companion.data"},
    ),
    "nor": (
        "reprise-nor-template-v1",
        {
            "image": "install-rockbox-cfw.dfu",
            "descriptor": "nor.json",
            "uninstaller": "uninstall-rockbox-cfw.dfu",
        },
    ),
    "usb_helper": ("reprise-upload-v3", bundle.HELPER_FILES),
    "extensions": (
        "renewos-core-extensions",
        {
            name.replace("-", "_"): f"Extensions/{name}.rvx"
            for name in core_extensions.OPTIONAL_IDS
        },
    ),
    "renewos_assets": (
        "renewos-system-v1",
        {"system": "System/system.rsi", "theme": "Themes/renew-dark.rvt"},
    ),
}


def minimum_installer_version(requested):
    if not valid_version(requested):
        raise ValueError("Minimum installer version must be SemVer")
    version, _, prerelease = requested.split("+", 1)[0].partition("-")
    current = tuple(map(int, version.split(".")))
    floor = tuple(map(int, bundle.MINIMUM_INSTALLER_VERSION.split(".")))
    if current < floor or (current == floor and prerelease):
        raise ValueError(
            f"RenewOS requires installer {bundle.MINIMUM_INSTALLER_VERSION} or newer"
        )
    return requested


def release_version(tag):
    if (
        not isinstance(tag, str)
        or not tag.startswith("v")
        or not RENEW_VERSION.fullmatch(tag[1:])
    ):
        raise ValueError("Expected a RenewOS vVERSION.HOTFIX tag")
    return minimum_installer_version(bundle_version(tag[1:]))


def component_path(group, relative, built, helper, ui):
    if group in ("extensions", "renewos_assets"):
        return core_extensions.public_asset(ui, relative)
    return (helper if group == "usb_helper" else built).absolute() / relative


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


def validate_system_pair(image, data):
    """A compatible image alone is insufficient: the OSOS recipe pins its index."""
    core_extensions.validate_system(image)
    with image.open("rb") as stream:
        table = stream.read(core_extensions.INDEX_SIZE)
    with (
        data.open("rb") as stream,
        mmap.mmap(stream.fileno(), 0, access=mmap.ACCESS_READ) as payload,
    ):
        if payload.find(table) < 0:
            raise ValueError("OSOS recipe does not pin this RenewOS system image")


def export(build_dir, helper, version, minimum, out):
    spec = {
        "purpose": "release",
        "version": version,
        "minimum_installer_version": minimum_installer_version(minimum),
        "compatibility": firmware.load()["compatibility"],
        "components": {},
    }
    ui = PUBLIC_RENEW_UI
    for group, (format_name, files) in COMPONENTS.items():
        paths = {}
        for key, relative in files.items():
            if group == "extensions":
                path = core_extensions.local_rvx(ui, Path(relative).stem)
            else:
                path = component_path(group, relative, build_dir, helper, ui)
                if group == "renewos_assets" and key == "system":
                    validate_system_pair(path, build_dir / "osos.data")
            paths[key] = str(path)
        spec["components"][group] = {"format": format_name, "files": paths}
    nor = bundle.read(build_dir / "install-rockbox-cfw.dfu", 0x20000)
    descriptor = build_dir / "nor.json"
    if descriptor.is_symlink():
        raise ValueError(f"Expected a regular NOR descriptor: {descriptor}")
    descriptor.write_text(json.dumps(nor_descriptor(build_dir, nor)) + "\n")
    return bundle.export(spec, build_dir, out)


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--build", type=Path, default=ROOT / "build")
    parser.add_argument("--helper", type=Path, required=True)
    parser.add_argument("--version", required=True)
    parser.add_argument(
        "--minimum-installer-version", default=bundle.MINIMUM_INSTALLER_VERSION
    )
    parser.add_argument("--out", type=Path, required=True)
    args = parser.parse_args()
    export(
        args.build,
        args.helper,
        args.version,
        args.minimum_installer_version,
        args.out,
    )
    print(f"Exported firmware bundle: {args.out}")


if __name__ == "__main__":
    main()
