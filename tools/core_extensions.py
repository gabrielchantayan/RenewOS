# SPDX-License-Identifier: GPL-3.0-only
"""Pack and validate the RenewOS system image and optional extensions."""

import struct
import sys
from functools import cache

from renew_sources import ROOT

sys.path.insert(0, str(ROOT / "rvx-sdk"))
import rvx

# Firmware registry order: libraries first, shell last. This is not discovery.
SYSTEM_IDS = (
    "codec",
    "dsp",
    "album-artists",
    "clicker-modes",
    "equalizer",
    "eu-volume-limit",
    "file-info",
    "flac",
    "library-sorting",
    "ogg",
    "playback-log",
    "playback-queue",
    "usb-debug",
    "renewos",
)
OPTIONAL_IDS = ("homebrew", "iap-auth-bypass")
MAX_RVX_BYTES = 16 * 1024 * 1024
MAX_SYSTEM_BYTES = 32 * 1024 * 1024
SYSTEM_HEADER = struct.Struct("<4sI")
SYSTEM_RECORD = struct.Struct("<32sIII")
INDEX_SIZE = SYSTEM_HEADER.size + len(SYSTEM_IDS) * SYSTEM_RECORD.size


def public_asset(directory, relative):
    path = directory / relative
    if (
        not path.is_relative_to(directory)
        or path.resolve(strict=True) != path
        or not path.is_file()
    ):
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


def _validate_component(data, identifier, magic, checksum=None):
    try:
        header, _ = rvx.unpack(data, magic=magic)
        body = memoryview(data)[rvx.HEADER.size :]
        if (checksum is not None and checksum != header["body_hash"]) or rvx.fnv1a(
            body
        ) != header["body_hash"]:
            raise ValueError("invalid body checksum")
        manifest = body[: header["manifest"]]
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
        expected = identifier.encode("ascii") + b"\0"
        if (
            not 1 <= modules <= rvx.manifest.MAX_MODULES
            or sites > rvx.manifest.MAX_SITES
            or len(manifest) != start + string_bytes
            or manifest[start + id_offset : start + id_offset + len(expected)]
            != expected
        ):
            raise ValueError("invalid manifest or package id")
    except (ValueError, struct.error) as error:
        raise ValueError(f"{identifier}: {error}") from error


def local_rvx(directory, identifier):
    if identifier not in OPTIONAL_IDS:
        raise ValueError(f"Not an optional RenewOS extension: {identifier}")
    path = public_asset(directory, f"Extensions/{identifier}.rvx")
    with path.open("rb") as stream:
        data = stream.read(MAX_RVX_BYTES + 1)
    if len(data) > MAX_RVX_BYTES:
        raise ValueError(f"{path.name}: RVX exceeds the bundle size limit")
    _validate_component(data, identifier, rvx.MAGIC)
    return path


def pack_system(path, components):
    """Write RSM bytes in registry order, keeping all internal offsets relative."""
    index = bytearray(INDEX_SIZE)
    SYSTEM_HEADER.pack_into(index, 0, b"RSI1", len(SYSTEM_IDS))
    with path.open("wb") as stream:
        stream.seek(INDEX_SIZE)
        record = SYSTEM_HEADER.size
        for identifier, data in zip(SYSTEM_IDS, components, strict=True):
            if not rvx.HEADER.size <= len(data) <= MAX_RVX_BYTES:
                raise ValueError(f"{identifier}: invalid component size")
            checksum = rvx.HEADER.unpack_from(data)[-1]
            SYSTEM_RECORD.pack_into(
                index,
                record,
                identifier.encode("ascii"),
                stream.tell(),
                len(data),
                checksum,
            )
            stream.write(data)
            record += SYSTEM_RECORD.size
        stream.seek(0)
        stream.write(index)
    return validate_system(path)


def _validated_index(path):
    """Check the exact firmware index, then the indexed link images and their IDs."""
    size = path.stat().st_size
    if not INDEX_SIZE <= size <= MAX_SYSTEM_BYTES:
        raise ValueError(f"{path}: invalid system image size")
    with path.open("rb") as stream:
        index = stream.read(INDEX_SIZE)
        if len(index) != INDEX_SIZE or SYSTEM_HEADER.unpack_from(index) != (
            b"RSI1",
            len(SYSTEM_IDS),
        ):
            raise ValueError(f"{path}: invalid RSI1 header")
        records = SYSTEM_RECORD.iter_unpack(memoryview(index)[SYSTEM_HEADER.size :])
        for identifier, (name, offset, length, checksum) in zip(
            SYSTEM_IDS, records, strict=True
        ):
            if (
                name != identifier.encode("ascii").ljust(32, b"\0")
                or offset != stream.tell()
                or not rvx.HEADER.size <= length <= MAX_RVX_BYTES
                or length % 4
                or offset + length > size
            ):
                raise ValueError(f"{path}: invalid system record for {identifier}")
            _validate_component(
                stream.read(length), identifier, rvx.SYSTEM_MAGIC, checksum
            )
        if stream.tell() != size:
            raise ValueError(f"{path}: trailing data after system components")
    return index


def validate_system(path):
    _validated_index(path)
    return path


def write_system_index(directory, image):
    """Pin the validated directory in OSOS, including component body checksums."""
    index = _validated_index(image)
    records = SYSTEM_RECORD.iter_unpack(memoryview(index)[SYSTEM_HEADER.size :])
    rows = []
    for name, (_, start, size, checksum) in zip(SYSTEM_IDS, records, strict=True):
        rows.append(f'    {{"{name}", {start}u, {size}u, {checksum:#010x}u}},\n')
    directory.mkdir(exist_ok=True, parents=True)
    (directory / "renew_system_index.inc").write_text(
        f"#define RENEW_SYSTEM_COUNT {len(rows)}u\n"
        f"#define RENEW_SYSTEM_BYTES {start + size}u\n"
        "static const struct {\n"
        "    u32 magic, count;\n"
        "    struct renew_component records[RENEW_SYSTEM_COUNT];\n"
        "} system_index = {0x31495352u, RENEW_SYSTEM_COUNT, {\n"
        + "".join(rows)
        + "}};\n"
    )
