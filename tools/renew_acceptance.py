# SPDX-License-Identifier: GPL-3.0-only
"""Check the on-device acceptance record before promoting a tagged RenewOS bundle."""

import hashlib
import json
import struct
from pathlib import Path

import core_extensions

SCREENS = (
    "home", "music", "settings", "artists", "album_artists", "albums", "album_tracks",
    "now_playing_short", "now_playing_long", "cover_flow", "classic_restore",
)
CHECKS = (
    "cold_boot", "navigation_and_scroll", "english_settings", "automatic_rockbox_library",
    "original_files_unchanged", "apple_library_preserved", "native_playback",
    "album_order_and_queue", "artwork_fallback_and_blur", "lossless_format_badge", "rollback",
)
V2_SCREENS = (*SCREENS, "cover_flow_glide")
V2_CHECKS = (
    *CHECKS, "auto_launch", "classic_switch", "fullscreen_and_clock",
    "native_flac", "native_mp3", "native_aac", "seek_and_transport",
    "debug_put_readback", "debug_restart", "usb_mass_storage", "mixed_library",
)
IMAGE_HEADER = b"\x89PNG\r\n\x1a\n" + struct.pack(">I4sII", 13, b"IHDR", 320, 240)

def sha256(path: Path):
    with path.open("rb") as stream:
        return hashlib.file_digest(stream, "sha256").hexdigest()


def verify_device_evidence(record_path: Path, built: Path, renew_ui_dir: Path, manifest: dict):
    record = json.loads(record_path.read_text())
    if not isinstance(record, dict) or record.get("schema") != 1:
        raise ValueError("Expected RenewOS device evidence schema 1")
    components = manifest["components"]
    assets = components["renewos_assets"]
    v2 = assets["format"] == "renewos-assets-v2"
    if not v2 and assets["format"] != "renewos-assets-v1":
        raise ValueError("Unknown RenewOS evidence target")
    screens, checks = (V2_SCREENS, V2_CHECKS) if v2 else (SCREENS, CHECKS)
    # Compare with the actual packaged bytes, not just the current UI build
    # directory, which may have been rebuilt after export or before signing.
    required = {
        "osos_recipe": components["osos"]["files"]["recipe"],
        "osos_data": components["osos"]["files"]["data"],
        **components["extensions"]["files"],
        **assets["files"],
    }
    paths = {
        "osos_recipe": built / "osos.json",
        "osos_data": built / "osos.data",
        "theme": core_extensions.public_asset(renew_ui_dir, "Themes/renew-dark.rvt"),
    }
    if v2:
        if "appearance" in required or (renew_ui_dir / "Extensions/appearance.rvx").exists():
            raise ValueError("Appearance must be disabled for RenewOS")
        required["appearance"] = sha256(
            core_extensions.public_asset(renew_ui_dir, "Extensions.disabled/appearance.rvx")
        )
    else:
        paths["appearance"] = core_extensions.public_asset(renew_ui_dir, "Extensions/appearance.rvx")
        required = {name: required[name] for name in paths}
    artifacts = record.get("artifacts")
    if not isinstance(artifacts, dict):
        raise ValueError("Device evidence does not identify the tested artifacts")
    for name, digest in required.items():
        if artifacts.get(name) != digest or (name in paths and digest != sha256(paths[name])):
            raise ValueError(f"Device evidence is for different bytes: {name}")
    results = record.get("results")
    if not isinstance(results, dict):
        raise ValueError("Device evidence has no results")
    root = record_path.resolve().parent
    screens_seen = set()
    for name in (*screens, *checks):
        entry = results.get(name)
        if not isinstance(entry, dict) or entry.get("status") != "pass":
            raise ValueError(f"Missing passing device evidence: {name}")
        observed, filename = entry.get("observed"), entry.get("file")
        if not isinstance(observed, str) or not observed.strip() or not isinstance(filename, str):
            raise ValueError(f"Missing observation or evidence file: {name}")
        path = (root / filename).resolve()
        if Path(filename).is_absolute() or not path.is_relative_to(root) or not path.is_file() or not path.stat().st_size:
            raise ValueError(f"Missing or out-of-tree evidence file: {name}")
        digest = sha256(path)
        if entry.get("sha256") != digest:
            raise ValueError(f"Device evidence file changed: {name}")
        if name in screens:
            with path.open("rb") as stream:
                header = stream.read(len(IMAGE_HEADER))
            if header != IMAGE_HEADER or digest in screens_seen:
                raise ValueError(f"Expected a distinct native 320×240 capture: {name}")
            screens_seen.add(digest)
