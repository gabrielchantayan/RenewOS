#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-only
"""Build the complete RenewOS release bundle without Apple firmware inputs."""

import argparse
import gzip
import json
import os
import re
import shutil
import subprocess
import sys
import tarfile
import tempfile
from pathlib import Path

import build_renew_ui
import bundle
import export_bundle
import setup
from renew_acceptance import candidate_identity, verify_device_evidence
from version import RENEW_VERSION, bundle_version, identity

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


def build_package(config, output, rockbox, info, minimum, *, private=False):
    output.mkdir()
    # The resident recipe binds the image table, so it must be built second.
    build_renew_ui.build(config.prefix, private_apple_assets=private)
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
    )
    archive = output / "renewos.zip"
    bundle.pack(output / "package", archive)
    return archive.name


def sdk_name():
    config = (ROOT / "rvx-sdk/rv_firmware.mk").read_text()
    api = re.search(r"^RV_API := (\d+\.\d+)$", config, re.MULTILINE)
    if not api:
        raise ValueError("Missing RVX SDK API version")
    return f"renewos-rvx-sdk-{api[1]}.0"


def archive_sdk(output, revision):
    name = sdk_name()
    if revision is None:
        # A local candidate must ship the headers and tools it actually used,
        # including new sources not yet committed, but never generated outputs.
        sdk = ROOT / "rvx-sdk"
        files = subprocess.check_output(
            [
                "git",
                "-C",
                sdk,
                "ls-files",
                "-z",
                "--cached",
                "--others",
                "--exclude-standard",
                "--exclude=build/",
                "--exclude=*.rvx",
                "--exclude=*.rsm",
            ]
        )

        def source_metadata(entry):
            entry.uid = entry.gid = entry.mtime = 0
            entry.uname = entry.gname = ""
            return entry

        with (
            (output / f"{name}.tar.gz").open("wb") as destination,
            gzip.GzipFile("", "wb", fileobj=destination, mtime=0) as compressed,
            tarfile.open(mode="w|", fileobj=compressed) as archive,
        ):
            for relative in sorted(os.fsdecode(files).split("\0")):
                path = sdk / relative
                if path.is_file() and not path.is_symlink():
                    archive.add(
                        path,
                        f"{name}/{relative}",
                        recursive=False,
                        filter=source_metadata,
                    )
        return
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
        (ROOT, tag, "renewos"),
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
    if tag is None and RENEW_VERSION.fullmatch(current["version"]):
        tag = "v" + current["version"]
    return candidate_identity(built, ui, package, tag, commit)


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--tag", help="Require a clean release tag at HEAD")
    parser.add_argument(
        "--cross-prefix", default=os.environ.get("CROSS_COMPILE", "arm-elf-eabi-")
    )
    parser.add_argument("--jobs", type=int, choices=range(1, 9), default=8)
    parser.add_argument(
        "--private-apple-assets",
        action="store_true",
        help="Also generate separate local-only installer resources (untagged only)",
    )
    parser.add_argument(
        "--renew-device-evidence",
        type=Path,
        help="Schema 2 device evidence for this tagged RenewOS candidate",
    )
    parser.add_argument(
        "--minimum-installer-version", default=bundle.MINIMUM_INSTALLER_VERSION
    )
    parser.add_argument("--out", type=Path, default=ROOT / "build/releases")
    args = parser.parse_args()
    if args.renew_device_evidence and not args.tag:
        parser.error("--renew-device-evidence requires --tag")
    try:
        if args.tag is not None:
            export_bundle.release_version(args.tag)
            if args.private_apple_assets:
                parser.error("Tagged installers require public assets")
        minimum = export_bundle.minimum_installer_version(
            args.minimum_installer_version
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
        built = output / "classic"
        archive_name = build_package(
            config, built, rockbox, info, minimum, private=args.private_apple_assets
        )
        try:
            candidate = renew_candidate(
                built, export_bundle.PUBLIC_RENEW_UI, built / "package", args.tag, info
            )
            (built / "candidate.json").write_text(
                json.dumps(candidate, indent=2) + "\n"
            )
            # A local candidate can identify a tag but cannot authorize signing.
            if args.tag:
                receipt = {"candidate": candidate}
                if args.renew_device_evidence:
                    receipt["evidence_sha256"] = verify_device_evidence(
                        args.renew_device_evidence, candidate
                    )
                (built / "accepted.json").write_text(json.dumps(receipt) + "\n")
        except (OSError, ValueError) as error:
            parser.error(str(error))
        archive_sdk(output, args.tag)
        if args.tag:
            archive_sources(output, args.tag, rockbox, dependencies)
        destination = args.out.absolute()
        publish(output, destination)
    print(f"Built {info['version']}: {destination / 'classic' / archive_name}")
    if not args.tag:
        print("Unsigned candidate only; promotion requires an explicit clean --tag.")
    elif not args.renew_device_evidence:
        print("Tagged RenewOS build without device evidence.")


if __name__ == "__main__":
    main()
