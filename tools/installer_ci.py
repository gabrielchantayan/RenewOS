#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-only
"""Prepare the pinned desktop app and collect one signed installer per target."""

import argparse
import base64
import json
import os
import shutil
import subprocess
import tempfile
import zipfile
from pathlib import Path

from build_renew_installer import stage_resources
from renew_acceptance import sha256
from renew_sources import ROOT, stage
from version import RENEW_VERSION, bundle_version

SOURCE = ROOT / ".build/installer-ci"
FIRMWARE = "renewos-classic.zip"
# Paths relative to Cargo's release directory; do not publish intermediate binaries.
BUNDLES = {
    "universal-apple-darwin": {
        "bundle/dmg/*.dmg": "darwin_universal.dmg",
        "bundle/macos/*.app.tar.gz": "darwin_universal.app.tar.gz",
    },
    "x86_64-pc-windows-msvc": {
        "bundle/nsis/*-setup.exe": "windows_x64-setup.exe",
        "renewos-installer.exe": "windows_x64.exe",
    },
    "x86_64-unknown-linux-gnu": {
        "bundle/deb/*.deb": "linux_amd64.deb",
        "bundle/rpm/*.rpm": "linux_x86_64.rpm",
        "bundle/appimage/*.AppImage": "linux_amd64.AppImage",
    },
}
UPDATES = {
    "darwin_universal.app.tar.gz": ("darwin-aarch64", "darwin-x86_64"),
    "windows_x64-setup.exe": ("windows-x86_64", "windows-x86_64-nsis"),
    "linux_amd64.AppImage": ("linux-x86_64",),
}
PREFIX = "renewos-installer_"
INSTALLERS = {
    PREFIX + suffix for group in BUNDLES.values() for suffix in group.values()
}
INSTALLERS.update(PREFIX + suffix + ".sig" for suffix in UPDATES)


def release_version(tag):
    if not tag.startswith("v") or not RENEW_VERSION.fullmatch(tag[1:]):
        raise ValueError("Installer builds require a vVERSION.HOTFIX tag")
    return bundle_version(tag[1:])


def prepare(package, digest, tag, pubkey, target):
    version = release_version(tag)
    if not pubkey.strip() or sha256(package) != digest:
        raise ValueError("Missing updater public key or mismatched firmware ZIP")
    with zipfile.ZipFile(package) as archive:
        manifest = json.loads(archive.read("manifest.json"))
        if (
            manifest["version"] != version
            or manifest["purpose"] != "release"
            or "renewos_assets" not in manifest["components"]
            or len(archive.read("manifest.json.sig")) != 64
        ):
            raise ValueError("Expected the signed RenewOS package for this tag")
    source = stage("installer", SOURCE)
    env, _ = stage_resources(source, package, False)
    tauri = source / "src-tauri"
    # Keep the pinned app, Cargo lock and update feed on the same SemVer value.
    frontend = source / "package.json"
    project = json.loads(frontend.read_text())
    old = project["version"]
    project["version"] = version
    frontend.write_text(json.dumps(project, indent=2) + "\n")
    for path in (tauri / "Cargo.toml", tauri / "Cargo.lock"):
        raw = path.read_text()
        pin = f'name = "renewos-installer"\nversion = "{old}"'
        if raw.count(pin) != 1:
            raise ValueError(f"Unexpected installer version in {path}")
        path.write_text(
            raw.replace(pin, f'name = "renewos-installer"\nversion = "{version}"')
        )
    path = tauri / "tauri.conf.json"
    config = json.loads(path.read_text())
    config["version"] = version
    config["bundle"]["createUpdaterArtifacts"] = True
    if target.endswith("windows-msvc"):
        # Both NSIS and portable executables include the firmware at compile time.
        config["bundle"]["resources"] = []
    config.setdefault("plugins", {})["updater"] = {
        "pubkey": pubkey.strip(),
        "windows": {"installMode": "passive"},
    }
    path.write_text(json.dumps(config, indent=2) + "\n")
    # Local builds intentionally disable updates. Export only the package digest.
    return env["RENEWOS_PACKAGE_DIGEST"]


def collect(target, output):
    release = SOURCE / "src-tauri/target" / target / "release"
    output.mkdir(parents=True)
    for pattern, suffix in BUNDLES[target].items():
        matches = list(release.glob(pattern))
        if len(matches) != 1:
            raise ValueError(f"Expected one {pattern}, got {matches}")
        path = matches[0]
        for ext in ("", ".sig") if suffix in UPDATES else ("",):
            shutil.copyfile(
                path.with_name(path.name + ext), output / (PREFIX + suffix + ext)
            )


def check_files(folder):
    found = {p.name for p in folder.iterdir() if p.is_file() and p.stat().st_size}
    if found != INSTALLERS:
        raise ValueError(
            f"Unexpected or missing installer assets: {sorted(found ^ INSTALLERS)}"
        )


def verify_signatures(folder, pubkey):
    check_files(folder)
    with tempfile.TemporaryDirectory() as tmp:
        key, sig = Path(tmp) / "public.key", Path(tmp) / "signature"
        key.write_bytes(base64.b64decode(pubkey.strip(), validate=True))
        for suffix in UPDATES:
            name = PREFIX + suffix
            sig.write_bytes(
                base64.b64decode(
                    (folder / (name + ".sig")).read_text().strip(), validate=True
                )
            )
            subprocess.run(
                ["minisign", "-Vm", folder / name, "-p", key, "-x", sig], check=True
            )


def updater_feed(folder, repo, tag, notes):
    check_files(folder)
    platforms = {}
    for suffix, targets in UPDATES.items():
        name = PREFIX + suffix
        signature = (folder / (name + ".sig")).read_text().strip()
        if not signature:
            raise ValueError(f"Empty updater signature for {name}")
        for target in targets:
            platforms[target] = {
                "url": f"https://github.com/{repo}/releases/download/{tag}/{name}",
                "signature": signature,
            }
    return {"version": release_version(tag), "notes": notes, "platforms": platforms}


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    modes = parser.add_subparsers(dest="mode", required=True)
    prepare_cmd = modes.add_parser("prepare")
    prepare_cmd.add_argument("target", choices=BUNDLES)
    collect_cmd = modes.add_parser("collect")
    collect_cmd.add_argument("target", choices=BUNDLES)
    modes.add_parser("verify")
    args = parser.parse_args()
    folder = ROOT / "build/installers"
    if args.mode == "prepare":
        digest = prepare(
            ROOT / "build" / FIRMWARE,
            os.environ["FIRMWARE_SHA256"],
            os.environ["GITHUB_REF_NAME"],
            os.environ["TAURI_SIGNING_PUBLIC_KEY"],
            args.target,
        )
        with Path(os.environ["GITHUB_ENV"]).open("a", encoding="utf-8") as stream:
            stream.write(f"RENEWOS_PACKAGE_DIGEST={digest}\n")
    elif args.mode == "collect":
        collect(args.target, folder)
    else:
        verify_signatures(folder, os.environ["TAURI_SIGNING_PUBLIC_KEY"])


if __name__ == "__main__":
    main()
