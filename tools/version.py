# SPDX-License-Identifier: GPL-3.0-only
"""Resolve firmware identity from the checked-out source."""

import re
import subprocess

RENEW_VERSION = re.compile(r"(0|[1-9][0-9]*)\.(0|[1-9][0-9]*)")


def bundle_version(version):
    """The installer wire format requires SemVer even for two-part releases."""
    return version + ".0" if RENEW_VERSION.fullmatch(version) else version


def release_tag(tag):
    return tag.startswith("v") and (
        RENEW_VERSION.fullmatch(tag[1:]) is not None or valid_version(tag[1:])
    )


def valid_version(value):
    number = r"(?:0|[1-9][0-9]*)"
    if not isinstance(value, str) or not re.fullmatch(
        rf"{number}\.{number}\.{number}(?:-[0-9A-Za-z-]+(?:\.[0-9A-Za-z-]+)*)?"
        r"(?:\+[0-9A-Za-z-]+(?:\.[0-9A-Za-z-]+)*)?",
        value,
    ):
        return False
    prerelease = value.partition("+")[0].partition("-")[2]
    return all(
        not p.isdigit() or p == "0" or not p.startswith("0")
        for p in prerelease.split(".")
    )


def identity(root, tag=None):
    def git(*args):
        return subprocess.check_output(
            ["git", "-C", str(root), *args], text=True
        ).strip()

    revision = git("rev-parse", "--short=8", "HEAD")
    dirty = bool(git("status", "--porcelain", "--untracked-files=normal"))
    tags = git("tag", "--points-at", "HEAD").splitlines()
    if tag is not None:
        if not release_tag(tag):
            raise ValueError("Expected vVERSION.HOTFIX or a legacy vSemVer tag")
        if dirty or tag not in tags:
            raise ValueError("A release requires a clean checkout at the requested tag")
    elif not dirty:
        releases = [t for t in tags if release_tag(t)]
        if len(releases) > 1:
            raise ValueError("Multiple release tags at HEAD; select one with --tag")
        tag = next(iter(releases), None)
    revision += "-dirty" if dirty else ""
    return {
        "version": tag[1:] if tag else "0.0.0-dev+" + revision,
        "revision": revision,
    }
