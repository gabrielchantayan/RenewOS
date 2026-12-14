# SPDX-License-Identifier: GPL-3.0-only
"""In-tree RenewOS build inputs and generated-directory publication."""

import tempfile
from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]
SYSTEM = ROOT / "renewos/system"


def component_source(identifier):
    if identifier in ("renewos", "usb-debug", "ogg"):
        return ROOT / "renewos/hal" / identifier
    return SYSTEM / identifier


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
