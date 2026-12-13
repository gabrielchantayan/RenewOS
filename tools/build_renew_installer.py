#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-only
"""Build a RenewOS desktop installer with its verified firmware ZIP included."""

import argparse
import hashlib
import json
import os
import shutil
import subprocess
import sys
import tempfile
import zipfile
from pathlib import Path

from build_renew_ui import PRIVATE
from build_renew_ui import build as build_ui
from export_bundle import PUBLIC_RENEW_UI, RENEW_MINIMUM_INSTALLER_VERSION
from renew_sources import ROOT, publish, stage

RELEASE = ROOT / "build/renew-installer-release"
PUBLIC_RESOURCE = "resources/renewos.zip"
PRIVATE_RESOURCES = {
    "renew-dark.rvt": "RENEWOS_PRIVATE_THEME_SHA256",
    "renew-ui.ttf": "RENEWOS_PRIVATE_FONT_SHA256",
}


def stage_resources(source, package, private):
    tauri = source / "src-tauri"
    resource = tauri / PUBLIC_RESOURCE
    resource.parent.mkdir(exist_ok=True)
    shutil.copyfile(package, resource)
    env = os.environ.copy()
    env["RENEWOS_OFFLINE_INSTALLER"] = "1"
    with zipfile.ZipFile(resource) as zip_file:
        env["RENEWOS_PACKAGE_DIGEST"] = hashlib.sha256(
            zip_file.read("manifest.json")
        ).hexdigest()
    for variable in PRIVATE_RESOURCES.values():
        env.pop(variable, None)
    flags = []
    if private:
        resources = [PUBLIC_RESOURCE]
        directory = tauri / "resources/private"
        directory.mkdir()
        for name, variable in PRIVATE_RESOURCES.items():
            path = directory / name
            shutil.copyfile(PRIVATE / "Reprise/Themes" / name, path)
            with path.open("rb") as stream:
                env[variable] = hashlib.file_digest(stream, "sha256").hexdigest()
            resources.append(f"resources/private/{name}")
        config = tauri / "renew-private.conf.json"
        config.write_text(json.dumps({"bundle": {"resources": resources}}) + "\n")
        flags.extend(("--config", str(config)))
    return env, flags


def publish_app(bundles, destination, mac):
    destination.parent.mkdir(parents=True, exist_ok=True)
    with tempfile.TemporaryDirectory(
        prefix=".renew-installer-", dir=destination.parent
    ) as work:
        output = Path(work) / "output"
        if mac:
            app = bundles / "macos/RenewOS Installer.app"
            if not app.is_dir():
                raise ValueError(f"Tauri did not produce {app.name}")
            shutil.copytree(app, output / app.name, symlinks=True)
        else:
            if not bundles.is_dir() or not any(bundles.iterdir()):
                raise ValueError("Tauri did not produce an installer bundle")
            shutil.copytree(bundles, output, symlinks=True)
        publish(output, destination)


def build(prefix, private, *, tag=None, evidence=None):
    if tag and (private or not evidence):
        raise ValueError("Tagged installers require public assets and device evidence")
    name = "renew-installer-private" if private else "renew-installer"
    build_ui(prefix, private)
    subprocess.run(
        [
            sys.executable,
            ROOT / "tools/release.py",
            "--cross-prefix",
            prefix,
            "--renew-ui-dir",
            PUBLIC_RENEW_UI,
            "--minimum-installer-version",
            RENEW_MINIMUM_INSTALLER_VERSION,
            "--out",
            RELEASE,
            *(["--tag", tag, "--renew-device-evidence", evidence] if tag else []),
        ],
        cwd=ROOT,
        check=True,
    )
    source = stage("installer", ROOT / ".build" / name)
    env, flags = stage_resources(source, RELEASE / "classic/repriseos.zip", private)
    target = source / "target"
    env["CARGO_TARGET_DIR"] = str(target)
    env.pop("CARGO_BUILD_TARGET", None)
    mac = sys.platform == "darwin"
    if mac:
        flags.extend(("--bundles", "app"))
    subprocess.run(
        ["pnpm", "install", "--frozen-lockfile"], cwd=source, env=env, check=True
    )
    subprocess.run(
        ["pnpm", "tauri", "build", *flags, "--", "--locked"],
        cwd=source,
        env=env,
        check=True,
    )
    destination = ROOT / "build" / name
    publish_app(target / "release/bundle", destination, mac)
    return destination


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--cross-prefix", required=True)
    parser.add_argument(
        "--private-apple-assets",
        action="store_true",
        help="Bundle separately licensed local Apple assets (macOS only)",
    )
    args = parser.parse_args()
    try:
        print(build(args.cross_prefix, args.private_apple_assets))
    except (OSError, ValueError, subprocess.CalledProcessError) as error:
        parser.error(str(error))


if __name__ == "__main__":
    main()
