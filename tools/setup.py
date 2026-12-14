#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-only
"""Prepare pinned upstream checkouts and apply the project patches."""

import argparse
import hashlib
import json
import subprocess
import tempfile
from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]


def git(directory, *args):
    return subprocess.check_output(["git", "-C", str(directory), *args], text=True)


def verify(name, spec, *, patches=True):
    directory = ROOT / "vendor" / name
    if not (directory / ".git").exists():
        raise ValueError(f"{name}: checkout missing; run tools/setup.py")
    if git(directory, "rev-parse", "HEAD").strip() != spec["commit"]:
        raise ValueError(f"{name}: checkout revision differs from dependencies.lock")
    if patches:
        for patch in spec["patches"]:
            if not patch_applied(directory, ROOT / patch):
                raise ValueError(
                    f"{name}: required patch missing or changed: {patch}; run tools/setup.py"
                )
    return directory


def patch_applied(directory, path, *filters):
    return (
        subprocess.run(
            [
                "git",
                "-C",
                str(directory),
                "apply",
                "--reverse",
                "--check",
                *filters,
                str(path),
            ],
            capture_output=True,
        ).returncode
        == 0
    )


# Only these two files changed in the replacement file-boot patch. Never
# restore, reset or overwrite unrecognized edits in an existing checkout.
_PREVIOUS_BOOT_FILES = {
    "bootloader/ipod-s5l87xx.c": "d4b3f8569a7dc0a70c79fb8abcd986514b17a5b0b719ee6cb0dcd77ea2ff8436",
    "bootloader/cfw-file-ipod6g.c": "3191ba214af371741478525391e09a3a5fa793da35ea443bd52075dc2d3f6f1e",
}


def _upgrade_boot_patch(directory, path, preimages):
    if not patch_applied(directory, path, *(f"--exclude={p}" for p in preimages)):
        return False
    with tempfile.TemporaryDirectory(dir=directory) as temporary:
        work = Path(temporary)
        source = "bootloader/ipod-s5l87xx.c"
        (work / source).parent.mkdir()
        (work / source).write_bytes(
            subprocess.check_output(
                ["git", "-C", str(directory), "show", f"HEAD:{source}"]
            )
        )
        git(
            directory,
            "apply",
            f"--directory={work.name}",
            *(f"--include={work.name}/{p}" for p in preimages),
            str(path),
        )
        replacements = []
        for name, previous in preimages.items():
            current, updated = directory / name, work / name
            if current.is_symlink() or not current.is_file():
                return False
            data = current.read_bytes()
            if data == updated.read_bytes():
                continue  # A previous prepare may have been interrupted.
            if hashlib.sha256(data).hexdigest() != previous:
                return False
            replacements.append((updated, current))
        for updated, current in replacements:
            updated.replace(current)
    return True


def prepare(name, spec, source=None):
    directory = ROOT / "vendor" / name
    if directory.exists():
        verify(name, spec, patches=False)
    else:
        directory.parent.mkdir(parents=True, exist_ok=True)
        subprocess.run(
            [
                "git",
                "clone",
                "--no-hardlinks",
                "--no-checkout",
                str(source or spec["url"]),
                str(directory),
            ],
            check=True,
        )
        git(directory, "remote", "set-url", "origin", spec["url"])
        git(directory, "checkout", "--detach", spec["commit"])
    for patch in spec["patches"]:
        path = str(ROOT / patch)
        if not patch_applied(directory, path):
            if (
                name == "rockbox"
                and patch == "patches/rockbox/0001-cfw-file-boot.patch"
                and _upgrade_boot_patch(directory, path, _PREVIOUS_BOOT_FILES)
            ):
                continue
            git(directory, "apply", "--check", path)
            git(directory, "apply", path)
    print(f"{name}: ready")


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument(
        "--rockbox-source",
        type=Path,
        help="Optional local clone to seed an offline checkout",
    )
    parser.add_argument(
        "--check", action="store_true", help="Only verify prepared dependencies"
    )
    args = parser.parse_args()
    dependencies = json.loads((ROOT / "dependencies.lock").read_text())
    for name, spec in dependencies.items():
        if args.check:
            verify(name, spec)
            print(f"{name}: verified")
        else:
            prepare(name, spec, args.rockbox_source)


if __name__ == "__main__":
    main()
