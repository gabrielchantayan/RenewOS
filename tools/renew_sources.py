# SPDX-License-Identifier: GPL-3.0-only
"""Stage pinned RenewOS upstream sources without changing the Git index."""

import hashlib
import shutil
import subprocess
import tarfile
import tempfile
from pathlib import Path, PurePosixPath
from urllib.request import urlopen

ROOT = Path(__file__).resolve().parents[1]
CACHE = ROOT / ".build/renew-sources"
SOURCES = {
    "extensions": (
        "73380bfc83c82719cef2a023c0dd03a4ad1f9488",
        1532246,
        "7902253912d8b3c4353e0197271ef6c6eb0ebd26ba3f59a006b41cd0db928257",
        "patches/extensions/renew-ui.patch",
    ),
    "installer": (
        "58244f7cd7eac3b80b6220c76ac116e863fe30e1",
        5077488,
        "589dc9f0715546c99eb30de7d1d35b345ec65fe84d3deead7f9b0e809fef28f4",
        "patches/installer/renew-installer.patch",
    ),
}


def verify(path, size, sha256):
    with path.open("rb") as stream:
        if (
            path.stat().st_size != size
            or hashlib.file_digest(stream, "sha256").hexdigest() != sha256
        ):
            raise ValueError(f"Source archive does not match pin: {path}")


def archive(repo, revision, size, sha256):
    CACHE.mkdir(parents=True, exist_ok=True)
    path = CACHE / f"{repo}-{revision}.tar.gz"
    if not path.exists():
        url = f"https://codeload.github.com/RepriseOS/{repo}/tar.gz/{revision}"
        with tempfile.TemporaryDirectory(dir=CACHE) as work:
            incoming = Path(work) / path.name
            with urlopen(url, timeout=30) as response, incoming.open("xb") as stream:
                remaining = size + 1
                while remaining and (chunk := response.read(min(remaining, 65536))):
                    stream.write(chunk)
                    remaining -= len(chunk)
            verify(incoming, size, sha256)
            incoming.replace(path)
    verify(path, size, sha256)
    return path


def extract(path, root, output):
    with tarfile.open(path, "r:gz") as tar:
        for member in tar:
            parts = PurePosixPath(member.name).parts
            if not parts or parts[0] != root or ".." in parts or "\\" in member.name:
                raise ValueError(f"Archive member escapes {root}: {member.name!r}")
            target = output.joinpath(*parts[1:])
            if member.isdir():
                target.mkdir(parents=True, exist_ok=True)
            elif member.type in (tarfile.REGTYPE, tarfile.AREGTYPE) and len(parts) > 1:
                target.parent.mkdir(parents=True, exist_ok=True)
                with tar.extractfile(member) as source, target.open("xb") as stream:
                    shutil.copyfileobj(source, stream)
                target.chmod(0o755 if member.mode & 0o111 else 0o644)
            else:
                raise ValueError(f"Unsupported archive member: {member.name!r}")


def publish(source, destination):
    """Replace a generated directory, rolling back if publication fails."""
    destination.parent.mkdir(parents=True, exist_ok=True)
    if destination.is_symlink() or (destination.exists() and not destination.is_dir()):
        raise ValueError(f"Output must be a generated directory: {destination}")
    with tempfile.TemporaryDirectory(dir=destination.parent) as work:
        backup = Path(work) / destination.name
        if destination.exists():
            destination.rename(backup)
        try:
            source.rename(destination)
        except OSError:
            if backup.exists():
                backup.rename(destination)
            raise


def stage(repo, destination):
    revision, size, sha256, patch = SOURCES[repo]
    path = archive(repo, revision, size, sha256)
    destination.parent.mkdir(parents=True, exist_ok=True)
    with tempfile.TemporaryDirectory(prefix=f"{repo}-", dir=destination.parent) as work:
        source = Path(work) / repo
        extract(path, f"{repo}-{revision}", source)
        args = [f"--directory={source.relative_to(ROOT).as_posix()}", patch]
        subprocess.run(["git", "apply", "--check", *args], cwd=ROOT, check=True)
        subprocess.run(["git", "apply", *args], cwd=ROOT, check=True)
        publish(source, destination)
    return destination
