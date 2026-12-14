# SPDX-License-Identifier: GPL-3.0-only
"""Sanitized host checks for native payload contracts."""

import os
import shutil
import subprocess
import sys
import tempfile
import unittest
from pathlib import Path

from patching import rvx_exports, rvx_texts

sys.path.insert(0, str(Path(__file__).resolve().parents[2] / "tools"))
from core_extensions import write_system_index

from tools.tests.system_fixture import write_system


def rvx_fixture_headers(root, directory):
    image = directory / "system.rsi"
    if source := os.getenv("RENEW_TEST_SYSTEM_IMAGE"):
        shutil.copyfile(source, image)
    else:
        write_system(image)
    write_system_index(directory, image)
    texts = rvx_texts.catalog(root / "payload")
    (directory / "translations.h").write_text(texts.header(symbol=False))
    # Keep the generated library IDs and just the symbols linked on the host.
    for library in rvx_exports.LIBRARIES:
        rows = rvx_exports.include(library).splitlines()
        (directory / f"rvx_{library}_exports.inc").write_text(
            "".join(
                row + "\n"
                for row in rows
                if row.startswith("#")
                or row.endswith((", rv_alloc)", ", reprise_extension_count)"))
            )
        )


@unittest.skipUnless(shutil.which("cc"), "Host C compiler is required")
class PayloadTests(unittest.TestCase):
    def test_native_contracts(self):
        root = Path(__file__).resolve().parents[2]
        with tempfile.TemporaryDirectory(prefix="payload-test-") as temporary:
            directory = Path(temporary)
            rvx_fixture_headers(root, directory)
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
                "rvx_boot",
                "rvx_package",
                "rvx_settings",
                "rvx_text",
                "rvx_push",
                "usb_mode",
                "usb_files",
                "player",
            ):
                with self.subTest(fixture=name):
                    executable = directory / name
                    flags = []
                    if name in (
                        "player",
                        "usb_files",
                        "rvx_boot",
                        "rvx_package",
                        "rvx_text",
                    ):
                        flags.extend(["-I", str(root / "rvx-sdk")])
                    if name in ("rvx_boot", "rvx_package", "rvx_text"):
                        flags.extend(["-I", str(directory)])
                    if name == "rvx_text":
                        flags.extend(
                            [
                                "-I",
                                str(root / "renewos/generated"),
                                "-I",
                                str(root / "renewos/ui"),
                            ]
                        )
                    if name == "player":
                        flags.extend(
                            [
                                "-I",
                                str(root / "renewos/ui"),
                                "-I",
                                str(root / "renewos/lib"),
                            ]
                        )
                    # On ELF, ASan registers even unused global hook tables,
                    # retaining callbacks that require the rest of the firmware.
                    # Eliminate unreachable tables before sanitizer instrumentation.
                    if sys.platform == "linux" and name in ("rvx_boot", "rvx_text"):
                        flags.extend(["-O1", "-flto"])
                    # Drop unrelated native services not linked on the host.
                    if name in (
                        "player",
                        "rvx_boot",
                        "rvx_package",
                        "rvx_settings",
                        "rvx_text",
                    ):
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
                    subprocess.run([str(executable)], cwd=directory, check=True)
