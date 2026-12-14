#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-only
"""Build the Classic release bundle without Apple firmware inputs."""

import argparse
import json
import os
import re
import shutil
import subprocess
import sys
import tempfile
from pathlib import Path

import bundle
import export_bundle
import setup
from renew_acceptance import candidate_identity, verify_device_evidence
from version import bundle_version, identity, valid_version

import build
import firmware

ROOT = build.ROOT


def run(*args, env=None):
    subprocess.run([str(arg) for arg in args], cwd=ROOT, env=env, check=True)


def publish(output, destination):
    """Replace only artifacts produced by this release, preserving unrelated files."""
    if destination.is_symlink():
        raise ValueError("Output directory must not be a symlink")
    destination.mkdir(parents=True, exist_ok=True)
    artifacts = list(output.iterdir())
    for artifact in artifacts:
        previous = destination / artifact.name
        if previous.is_symlink():
            raise ValueError(f"Output artifact must not be a symlink: {previous}")
    with tempfile.TemporaryDirectory(
        prefix=".publish-", dir=destination.parent
    ) as temporary:
        staging = Path(temporary)
        incoming, backup = staging / "incoming", staging / "backup"
        shutil.copytree(output, incoming)
        backup.mkdir()
        installed = []
        try:
            for artifact in artifacts:
                previous = destination / artifact.name
                if previous.exists():
                    previous.rename(backup / artifact.name)
                (incoming / artifact.name).rename(previous)
                installed.append(previous)
        except BaseException:
            for path in installed:
                if path.is_dir():
                    shutil.rmtree(path)
                else:
                    path.unlink()
            for path in backup.iterdir():
                path.rename(destination / path.name)
            raise


def build_package(
    config, output, rockbox, info, minimum, extension_dir=None, *, renew_ui_dir=None
):
    output.mkdir()
    build.build_osos(config, output, None, recipe_only=True, info=info)
    build.build_apple(config, output, None, recipe_only=True)
    build.build_rockbox(config, output, rockbox)
    helper = config.work / "helper"
    run(
        sys.executable,
        ROOT / "usb-helper/build.py",
        "--rockbox",
        rockbox,
        "--toolchain",
        Path(config.prefix).parent,
        "--out",
        helper,
        "--jobs",
        config.jobs,
        # Match build_rockbox: never derive the helper's RBVERSION from the
        # local checkout, wall clock or a caller's VERSION override.
        env=dict(os.environ, VERSION=firmware.load()["rockbox_version"]),
    )
    (output / "helper").mkdir()
    for name in ("upload.dfu", "manifest.json"):
        shutil.copyfile(helper / name, output / "helper" / name)
    export_bundle.export(
        output,
        output / "helper",
        bundle_version(info["version"]),
        minimum,
        output / "package",
        extension_dir=extension_dir,
        renew_ui_dir=renew_ui_dir,
    )
    archive = output / ("renewos.zip" if renew_ui_dir else "repriseos.zip")
    bundle.pack(output / "package", archive)
    return archive.name


def sdk_name():
    config = (ROOT / "rvx-sdk/rv_firmware.mk").read_text()
    api = re.search(r"^RV_API := (\d+\.\d+)$", config, re.MULTILINE)
    if not api:
        raise ValueError("Missing RVX SDK API version")
    return f"repriseos-rvx-sdk-{api[1]}.0"


def archive_sdk(output, revision):
    name = sdk_name()
    commit_time = subprocess.check_output(
        ["git", "-C", ROOT, "log", "-1", "--format=%cI", revision], text=True
    ).strip()
    run(
        "git",
        "archive",
        "--format=tar.gz",
        f"--prefix={name}/",
        f"--mtime={commit_time}",
        "--output",
        output / f"{name}.tar.gz",
        f"{revision}:rvx-sdk",
    )


def archive_sources(output, tag, rockbox, dependencies):
    for repo, revision, name in (
        (ROOT, tag, "osos-lab"),
        (rockbox, dependencies["rockbox"]["commit"], "rockbox"),
    ):
        run(
            "git",
            "-C",
            repo,
            "archive",
            "--format=tar.gz",
            f"--prefix={name}/",
            "--output",
            output / f"{name}-source.tar.gz",
            revision,
        )


def renew_candidate(built, ui, package, tag, info=None):
    """Bind the public package to the checked-out source, including at signing."""
    current = identity(ROOT, tag)
    if info is not None and current != info:
        raise ValueError("Source identity changed during the RenewOS build")
    commit = subprocess.check_output(
        ["git", "-C", ROOT, "rev-parse", "HEAD"], text=True
    ).strip()
    if not commit.startswith(current["revision"].removesuffix("-dirty")):
        raise ValueError("HEAD changed during the RenewOS build")
    if tag is None and not current["version"].startswith("0.0.0-dev+"):
        tag = "v" + current["version"]
    return candidate_identity(built, ui, package, tag, commit)


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument(
        "--extension-dir", type=Path, help="Local copies of the pinned RVX packages"
    )
    parser.add_argument("--tag", help="Require a clean release tag at HEAD")
    parser.add_argument(
        "--cross-prefix", default=os.environ.get("CROSS_COMPILE", "arm-elf-eabi-")
    )
    parser.add_argument("--jobs", type=int, choices=range(1, 9), default=8)
    parser.add_argument(
        "--renew-ui-dir", type=Path, help="Public build/renew-ui/Reprise directory"
    )
    parser.add_argument(
        "--renew-device-evidence",
        type=Path,
        help="Schema 2 device evidence for this tagged RenewOS candidate",
    )
    parser.add_argument("--minimum-installer-version")
    parser.add_argument("--out", type=Path, default=ROOT / "build/releases")
    args = parser.parse_args()
    if args.renew_device_evidence and not args.renew_ui_dir:
        parser.error("--renew-device-evidence requires --renew-ui-dir")
    if args.renew_device_evidence and not args.tag:
        parser.error("--renew-device-evidence requires --tag")
    if args.tag and args.renew_ui_dir and not args.renew_device_evidence:
        parser.error("Tagged RenewOS publication requires --renew-device-evidence")
    minimum = export_bundle.minimum_installer_version(
        args.minimum_installer_version, args.renew_ui_dir
    )
    if not valid_version(minimum):
        parser.error("Minimum installer version must be SemVer")
    try:
        renew_ui_dir = (
            export_bundle.public_ui_dir(args.renew_ui_dir)
            if args.renew_ui_dir
            else None
        )
    except ValueError as error:
        parser.error(str(error))
    info = identity(ROOT, args.tag)
    target = firmware.load()
    prefix = build.compiler_prefix(args.cross_prefix, target["toolchain"]["gcc"])
    dependencies = json.loads((ROOT / "dependencies.lock").read_text())
    rockbox = setup.verify("rockbox", dependencies["rockbox"])
    work = ROOT / ".build"
    work.mkdir(exist_ok=True)
    with tempfile.TemporaryDirectory(prefix="release-", dir=work) as temporary:
        staging = Path(temporary)
        output = staging / "output"
        output.mkdir()
        config = build.BuildConfig(staging / "compile", prefix, args.jobs)
        archive_name = build_package(
            config,
            output / "classic",
            rockbox,
            info,
            minimum,
            args.extension_dir,
            renew_ui_dir=renew_ui_dir,
        )
        if renew_ui_dir:
            built = output / "classic"
            try:
                candidate = renew_candidate(
                    built, renew_ui_dir, built / "package", args.tag, info
                )
                (built / "candidate.json").write_text(
                    json.dumps(candidate, indent=2) + "\n"
                )
                if args.renew_device_evidence:
                    digest = verify_device_evidence(
                        args.renew_device_evidence, candidate
                    )
                    # A local candidate may auto-resolve a tag at HEAD, but only
                    # an explicit tagged build may issue a signing receipt.
                    (built / "accepted.json").write_text(
                        json.dumps({"tag": args.tag, "evidence_sha256": digest}) + "\n"
                    )
            except (OSError, ValueError) as error:
                parser.error(str(error))
        archive_sdk(output, args.tag or "HEAD")
        if args.tag:
            archive_sources(output, args.tag, rockbox, dependencies)
        destination = args.out.absolute()
        publish(output, destination)
    print(f"Built {info['version']}: {destination / 'classic' / archive_name}")
    if renew_ui_dir and not args.renew_device_evidence:
        print("RenewOS candidate only: on-device acceptance not verified.")


if __name__ == "__main__":
    main()
