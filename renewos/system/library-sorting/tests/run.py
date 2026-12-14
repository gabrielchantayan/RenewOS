#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-only
"""Run the sort and track list tests with a staged SDK: python3 tests/run.py SDK."""

import re
import subprocess
import sys
import tempfile
from pathlib import Path

root = Path(__file__).resolve().parent
sdk = Path(sys.argv[1]).resolve()
with tempfile.TemporaryDirectory(prefix="library-sorting-tests-") as name:
    work = Path(name)
    # Widen the pointer-bearing native layouts for the host; record offsets stay.
    header = (sdk / "osos-2.0.5.h").read_text()

    def widen(match):
        key, value = match.groups()
        if key.startswith(("MediaBrowser_", "MediaList_", "MediaEntry_", "TrackData_")):
            return f"#define {key} {int(value, 16) * 2:#x}"
        return match[0]

    (work / "osos-2.0.5.h").write_text(
        re.sub(r"#define (\w+) (0x[0-9a-f]+)", widen, header)
    )
    for header in ("rv_api.h", "rv_text.h", "rv_libc.h", "rv_media.h"):
        (work / header).write_text((sdk / header).read_text())
    for test in ("sort_contracts", "songs_contracts"):
        executable = work / test
        subprocess.run(
            [
                "cc",
                "-std=c11",
                "-Wall",
                "-Wextra",
                "-Werror",
                "-g",
                "-fsanitize=address,undefined",
                "-I",
                str(work),
                str(root / f"{test}.c"),
                "-o",
                str(executable),
            ],
            check=True,
        )
        subprocess.run([str(executable)], check=True)
print("Library Sorting contracts passed")
