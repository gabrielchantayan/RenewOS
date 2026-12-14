#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-only
"""Run the row and formatting tests with a staged SDK: python3 tests/run.py SDK."""

import re
import subprocess
import sys
import tempfile
from pathlib import Path

root = Path(__file__).resolve().parent
sdk = Path(sys.argv[1]).resolve()
with tempfile.TemporaryDirectory(prefix="file-info-tests-") as name:
    work = Path(name)
    # Widen the pointer-bearing native layouts for the host; record offsets stay.
    header = (sdk / "osos-2.0.5.h").read_text()

    def widen(match):
        key, value = match.groups()
        if key.startswith(("MediaItem_", "NativeString_")):
            return f"#define {key} {int(value, 16) * 2:#x}"
        return match[0]

    (work / "osos-2.0.5.h").write_text(
        re.sub(r"#define (\w+) (0x[0-9a-f]+)", widen, header)
    )
    (work / "rv_api.h").write_text((sdk / "rv_api.h").read_text())
    (work / "rv_libc.h").write_text((sdk / "rv_libc.h").read_text())
    (work / "rv_media.h").write_text((sdk / "rv_media.h").read_text())
    sys.path.insert(0, str(root.parents[1] / "shared"))
    import testtext

    text_flags = testtext.flags(sdk, root.parent, work)
    executable = work / "contracts"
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
            *text_flags,
            str(root / "contracts.c"),
            "-o",
            str(executable),
        ],
        check=True,
    )
    subprocess.run([str(executable)], check=True)
print("File Info contracts passed")
