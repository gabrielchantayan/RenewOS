# SPDX-License-Identifier: GPL-3.0-only
"""Small linked-image fixtures for host-side bundle and image validation tests."""

import tomllib
from core_extensions import OPTIONAL_IDS, SYSTEM_IDS, pack_system, rvx, sdk_target
from renew_sources import component_source


def component(identifier):
    spec = "system.toml" if identifier == "renewos" else "manifest.toml"
    document = tomllib.loads((component_source(identifier) / spec).read_text())
    manifest = rvx.manifest.compile_manifest(document)
    # A single ARM BX LR, with no data or relocations, per declared module.
    image = rvx.MODULE.pack(4, 0, 0, 0, 0, 0, 0) + bytes.fromhex("1eff2fe1")
    modules = [(entry["name"], image) for entry in document["module"]]
    magic = rvx.SYSTEM_MAGIC if identifier in SYSTEM_IDS else rvx.MAGIC
    data, _ = rvx.pack_extension(manifest, modules, [], *sdk_target(), magic=magic)
    return data


def write_system(path):
    path.parent.mkdir(parents=True, exist_ok=True)
    return pack_system(path, (component(name) for name in SYSTEM_IDS))


def write_optional(root):
    directory = root / "Extensions"
    directory.mkdir(parents=True, exist_ok=True)
    for name in OPTIONAL_IDS:
        (directory / f"{name}.rvx").write_bytes(component(name))
