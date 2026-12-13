# SPDX-License-Identifier: GPL-3.0-only
"""Sanitized host checks for native payload contracts."""

import shutil
import subprocess
import sys
import tempfile
import unittest
from pathlib import Path


@unittest.skipUnless(shutil.which("cc"), "Host C compiler is required")
class PayloadTests(unittest.TestCase):
    def test_native_contracts(self):
        root = Path(__file__).resolve().parents[2]
        with tempfile.TemporaryDirectory(prefix="payload-test-") as temporary:
            directory = Path(temporary)
            for name in (
                "media_menus",
                "ui_visibility",
                "rvx_compression",
                "store",
                "osos_handoff",
                "storage",
                "reprise_directory",
                "memory",
                "recovery",
                "panic_backlight",
                "rvx_crash",
                "rvx_push",
                "usb_mode",
                "usb_files",
                "player",
            ):
                with self.subTest(fixture=name):
                    executable = directory / name
                    # The queue fixture uses the real adapter, but not its
                    # unrelated native audio/volume controls.
                    flags = []
                    if name in ("player", "usb_files"):
                        flags.extend(["-I", str(root / "rvx-sdk")])
                    if name == "player":
                        flags.extend(
                            [
                                "-I",
                                str(root / "renewos/ui"),
                                "-I",
                                str(root / "renewos/lib"),
                            ]
                        )
                        flags.extend(
                            ["-Wl,-dead_strip"]
                            if sys.platform == "darwin"
                            else ["-ffunction-sections", "-Wl,--gc-sections"]
                        )
                    subprocess.run(
                        [
                            "cc",
                            "-std=c11",
                            "-Wall",
                            "-Wextra",
                            "-Werror",
                            "-fsanitize=address,undefined",
                            "-g",
                            "-I",
                            str(root / "payload"),
                            *flags,
                            str(Path(__file__).parent / "fixtures" / f"{name}.c"),
                            "-o",
                            str(executable),
                            "-lm",
                        ],
                        check=True,
                    )
                    subprocess.run([str(executable)], check=True)
