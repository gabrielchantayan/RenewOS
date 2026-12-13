#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-only
"""Plan, build or publish a two-part RenewOS release from a clean checkout."""

import argparse
import hashlib
import json
import os
import re
import shutil
import subprocess
import sys
import tempfile
import zipfile
from datetime import date
from pathlib import Path

import build_renew_installer as installer
import release_assets
from renew_acceptance import sha256
from renew_sources import ROOT
from version import RENEW_VERSION, bundle_version, identity

CATEGORIES = ("Added", "Changed", "Deprecated", "Removed", "Fixed", "Security")


def git(*args):
    return subprocess.check_output(["git", *args], cwd=ROOT, text=True).strip()


def repository():
    origin = git("remote", "get-url", "origin")
    match = re.fullmatch(
        r"(?:https://|(?:ssh://)?git@)github\.com[:/]([\w.-]+/[\w.-]+)", origin
    )
    if not match:
        raise ValueError("Expected a github.com origin")
    return match[1].removesuffix(".git")


def plan(request, tags, at_head):
    versions = sorted(
        tuple(map(int, tag[1:].split(".")))
        for tag in tags
        if tag.startswith("v") and RENEW_VERSION.fullmatch(tag[1:])
    )
    latest = versions[-1] if versions else None
    resume = latest and f"v{latest[0]}.{latest[1]}" in at_head
    if request in ("hotfix", "next"):
        if resume:
            number = latest
        elif not latest:
            number = (1, 0)
        elif request == "next":
            number = (latest[0] + 1, 0)
        else:
            number = (latest[0], latest[1] + 1)
    elif RENEW_VERSION.fullmatch(request):
        number = tuple(map(int, request.split(".")))
    else:
        raise ValueError("Expected hotfix, next or VERSION.HOTFIX (e.g. 1.0)")
    if latest and (number < latest or (number == latest and not resume)):
        raise ValueError("Release version must increase; existing tags cannot move")
    if resume and number != latest:
        raise ValueError(
            "HEAD is already tagged; release new changes from a new commit"
        )
    if resume:
        versions.pop()
    previous = ".".join(map(str, versions[-1])) if versions else None
    return ".".join(map(str, number)), previous, bool(resume)


def release_notes(text, version, previous, repo):
    heading = re.search(r"^## \[([^\]]+)\] - (\d{4}-\d\d-\d\d)$", text, re.M)
    if (
        not heading
        or heading[1] != version
        or "## [Unreleased]" not in text[: heading.start()]
    ):
        raise ValueError(f"Expected Unreleased followed by a dated [{version}] entry")
    date.fromisoformat(heading[2])
    entry = re.split(
        r"^## |^\[[^\]]+\]:", text[heading.end() :], maxsplit=1, flags=re.M
    )[0]
    sections = re.split(r"^### (.+)$", entry, flags=re.M)
    if sections[0].strip() or len(sections) == 1:
        raise ValueError("Group release notes under Keep a Changelog headings")
    seen = set()
    for name, body in zip(sections[1::2], sections[2::2]):
        if (
            name not in CATEGORIES
            or name in seen
            or not re.search(r"^- \S", body, re.M)
        ):
            raise ValueError(f"Unknown, duplicate or empty changelog category: {name}")
        seen.add(name)
    link = (
        f"compare/v{previous}...v{version}" if previous else f"releases/tag/v{version}"
    )
    url = f"https://github.com/{repo}/{link}"
    if f"[{version}]: {url}" not in text.splitlines():
        raise ValueError(f"Missing changelog link for {version}: {url}")
    return f"## [{version}]({url}) - {heading[2]}\n\n{entry.strip()}\n"


def check_installer(app, manifest, version):
    embedded = app / "Contents/Resources" / installer.PUBLIC_RESOURCE
    with zipfile.ZipFile(embedded) as archive:
        if archive.read("manifest.json") != manifest:
            raise ValueError("Installer contains a different bundle manifest")
        data = json.loads(manifest)
        if (
            data["version"] != bundle_version(version)
            or "renewos_assets" not in data["components"]
        ):
            raise ValueError("Expected the tagged RenewOS package, not Classic")
        for digest in data["assets"]:
            with archive.open(f"{digest}.blob") as stream:
                if hashlib.file_digest(stream, "sha256").hexdigest() != digest:
                    raise ValueError(f"Installer contains a corrupt asset: {digest}")


def publish(app, version, repo, notes, evidence, seed, key):
    tag = f"v{version}"
    with tempfile.TemporaryDirectory(dir=ROOT / "build", prefix=".publish-") as tmp:
        assets = Path(tmp) / "assets"
        # The package exporter has already built the locked host CLI.
        target = Path(os.environ.get("CARGO_TARGET_DIR", ROOT / "host/target"))
        release_assets.collect(
            installer.RELEASE,
            assets,
            target / "debug/reprise",
            seed,
            key,
            bundle_version(version),
            renew_device_evidence=evidence,
        )
        check_installer(app, (assets / "classic-manifest.json").read_bytes(), version)
        archive = assets / f"RenewOS-Installer-{version}-macOS.zip"
        subprocess.run(["ditto", "-c", "-k", "--keepParent", app, archive], check=True)
        history = assets / "CHANGELOG.md"
        shutil.copyfile(ROOT / history.name, history)
        digest = sha256(archive)
        with (assets / "SHA256SUMS").open("a") as stream:
            stream.write(
                f"{digest}  {archive.name}\n{sha256(history)}  {history.name}\n"
            )
        identity(ROOT, tag)
        git("push", "origin", f"refs/tags/{tag}")
        subprocess.run(
            [
                "gh",
                "release",
                "create",
                tag,
                "--repo",
                repo,
                "--verify-tag",
                "--title",
                f"RenewOS {version}",
                "--notes-file",
                "-",
                "--latest",
                *sorted(assets.iterdir()),
            ],
            input=notes,
            text=True,
            check=True,
        )
        print(f"{tag} ({git('rev-parse', 'HEAD')}): {digest}  {archive.name}")


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("version", nargs="?", default="hotfix")
    mode = parser.add_mutually_exclusive_group()
    mode.add_argument("--plan", action="store_true", help="Read local tags only")
    mode.add_argument(
        "--publish", action="store_true", help="Sign and publish after acceptance"
    )
    parser.add_argument("--evidence", type=Path)
    local = ROOT / ".build/renew-arm-toolchain/bin/arm-elf-eabi-"
    prefix = str(local) if Path(f"{local}gcc").exists() else "arm-elf-eabi-"
    parser.add_argument(
        "--cross-prefix", default=os.environ.get("CROSS_COMPILE", prefix)
    )
    args = parser.parse_args()
    if args.publish != bool(args.evidence):
        parser.error("--publish and --evidence PATH must be supplied together")
    try:
        repo = repository()
        if not args.plan:
            git("fetch", "origin", "--tags")
        version, previous, resume = plan(
            args.version,
            git("tag", "-l", "v*.*").splitlines(),
            git("tag", "--points-at", "HEAD").splitlines(),
        )
        print(
            f"https://github.com/{repo} | v{version} | previous: {previous or 'none'} | resume: {resume}",
            flush=True,
        )
        if args.plan:
            return
        if sys.platform != "darwin":
            raise ValueError("The RenewOS macOS installer requires macOS")
        if git("status", "--porcelain", "--untracked-files=normal"):
            raise ValueError(
                "Commit the changelog and release changes in a clean checkout first"
            )
        notes = release_notes(
            (ROOT / "CHANGELOG.md").read_text(), version, previous, repo
        )
        tag = f"v{version}"
        if previous:
            git("merge-base", "--is-ancestor", f"v{previous}", "HEAD")
        if args.publish:
            for name in ("RENEWOS_SIGNING_SEED_FILE", "RENEWOS_PUBLIC_KEY_FILE"):
                if not Path(os.environ.get(name, "")).is_file():
                    raise ValueError(f"Set {name} to a local file path")
            if not args.evidence.is_file():
                raise ValueError(f"Missing device evidence: {args.evidence}")
            subprocess.run(
                ["gh", "api", "user", "--silent", "--hostname", "github.com"],
                check=True,
            )
        if not resume:
            git("tag", tag, "HEAD")
        identity(ROOT, tag)
        if args.publish:
            appdir = installer.build(
                args.cross_prefix, False, tag=tag, evidence=args.evidence.resolve()
            )
            publish(
                appdir / "RenewOS Installer.app",
                version,
                repo,
                notes,
                args.evidence,
                Path(os.environ["RENEWOS_SIGNING_SEED_FILE"]),
                Path(os.environ["RENEWOS_PUBLIC_KEY_FILE"]),
            )
        else:
            # Clean HEAD auto-resolves the local tag. No signing or remote write.
            app = installer.build(args.cross_prefix, False) / "RenewOS Installer.app"
            manifest = installer.RELEASE / "classic/package/manifest.json"
            check_installer(app, manifest.read_bytes(), version)
            print(
                f"Test candidate only: {app}. Resume with /release {version} --evidence PATH"
            )
    except (
        OSError,
        ValueError,
        subprocess.CalledProcessError,
        zipfile.BadZipFile,
    ) as error:
        parser.error(str(error))


if __name__ == "__main__":
    main()
