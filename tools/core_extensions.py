"""Resolve the former built-in features for the firmware bundle."""

import hashlib
import json
import struct
import sys
import urllib.request
from functools import cache
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parents[1] / "rvx-sdk"))
import rvx

ROOT = Path(__file__).resolve().parents[1]
PINS = ROOT / "firmware/core-extensions.json"
MAX_RVX_BYTES = 16 * 1024 * 1024
RENEW_EXTRAS = (
    "library-sorting",
    "playback-log",
    "renewos",
    "usb-debug",
    "codec",
    "flac",
    "ogg",
)


def public_asset(directory, relative):
    path = directory / relative
    if path.resolve(strict=True) != path or not path.is_file():
        raise ValueError(f"Expected a regular public RenewOS asset: {path}")
    return path


@cache
def sdk_target():
    config = dict(
        line.split(" := ", 1)
        for line in (ROOT / "rvx-sdk/rv_firmware.mk").read_text().splitlines()
        if " := " in line
    )
    return rvx.manifest.api_word(config["RV_API"]), int(config["RV_FIRMWARE_ID"], 0)


def local_rvx(directory, identifier):
    path = public_asset(directory, f"Extensions/{identifier}.rvx")
    with path.open("rb") as stream:
        data = stream.read(MAX_RVX_BYTES + 1)
    if len(data) > MAX_RVX_BYTES:
        raise ValueError(f"{path.name}: RVX exceeds the bundle size limit")
    try:
        header, _ = rvx.unpack(data)
        manifest = data[rvx.HEADER.size : rvx.HEADER.size + header["manifest"]]
        fields = rvx.manifest.HEADER.unpack_from(manifest)
        api, firmware = sdk_target()
        minimum = fields[2]
        if (
            (header["api"], header["firmware"]) != (api, firmware)
            or minimum >> 16 != api >> 16
            or minimum > api
        ):
            raise ValueError(
                "not built for the current firmware SDK; rebuild RenewOS UI"
            )
        modules, sites, string_bytes, id_offset = fields[4:8]
        start = rvx.manifest.HEADER.size + sites * rvx.manifest.SITE.size
        start += modules * rvx.manifest.MODULE.size
        strings = manifest[start:]
        if (
            len(strings) != string_bytes
            or strings[id_offset:].partition(b"\0")[:2] != (identifier.encode(), b"\0")
            or rvx.fnv1a(data[rvx.HEADER.size :]) != header["body_hash"]
        ):
            raise ValueError(f"invalid checksum or package id (expected {identifier})")
    except (ValueError, struct.error) as error:
        raise ValueError(f"{path.name}: {error}") from error
    return path


def resolve(directory, local=None, *, renew_ui_dir=None):
    files = {}
    if renew_ui_dir is not None:
        if (renew_ui_dir / "Extensions/appearance.rvx").exists():
            raise ValueError("Remove active Appearance and rebuild the RenewOS UI")
        return {
            "format": "renewos-core-extensions",
            "files": {
                package_id.replace("-", "_"): str(local_rvx(renew_ui_dir, package_id))
                for package_id in json.loads(PINS.read_text())
                if package_id != "appearance"
            },
        }
    for package_id, pin in json.loads(PINS.read_text()).items():
        filename = f"{package_id}.rvx"
        if local is None:
            tag = f"{package_id}/v{pin['version']}"
            url = f"https://github.com/RepriseOS/extensions/releases/download/{tag}/{filename}"
            path = directory / filename
            with urllib.request.urlopen(url, timeout=60) as response:
                data = response.read(MAX_RVX_BYTES + 1)
            path.write_bytes(data)
        else:
            path = local / filename
            data = path.read_bytes()
        if hashlib.sha256(data).hexdigest() != pin["sha256"]:
            raise ValueError(
                f"{filename} differs from the pinned {pin['version']} package"
            )
        files[package_id.replace("-", "_")] = str(path.resolve())
    return {"format": "reprise-core-extensions-v1", "files": files}
