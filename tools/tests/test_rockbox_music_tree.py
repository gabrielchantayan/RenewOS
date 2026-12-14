# SPDX-License-Identifier: GPL-3.0-only
import subprocess
import sys
import tempfile
import unittest
from pathlib import Path

ROOT = Path(__file__).resolve().parents[2]
FIXTURE = Path(__file__).with_name("rockbox_music_tree_host.c")


class RockboxMusicTreeTests(unittest.TestCase):
    def test_browse_catalog_recovery(self):
        with tempfile.TemporaryDirectory() as work:
            test = Path(work) / "browse_catalog_host"
            lib = ROOT / "renewos/lib"
            subprocess.run(
                [
                    "cc",
                    "-std=c11",
                    "-O1",
                    "-fsanitize=undefined",
                    "-fno-sanitize-recover=all",
                    "-I",
                    str(ROOT),
                    "-I",
                    str(ROOT / "rvx-sdk"),
                    "-I",
                    str(lib),
                    "-I",
                    str(ROOT / "renewos/ui"),
                    str(lib / "renew_db.c"),
                    str(FIXTURE.with_name("browse_catalog_host.c")),
                    "-o",
                    str(test),
                ],
                check=True,
            )
            subprocess.run([str(test)], cwd=work, check=True)

    def test_audio_metadata_io(self):
        with tempfile.TemporaryDirectory() as work:
            test = Path(work) / "shared_track_host"
            subprocess.run(
                [
                    "cc",
                    "-std=c11",
                    "-O2",
                    "-I",
                    str(ROOT),
                    str(FIXTURE.with_name("shared_track_host.c")),
                    "-o",
                    str(test),
                ],
                check=True,
            )
            subprocess.run([str(test)], cwd=work, check=True)

    def test_incremental_metadata_cache(self):
        with tempfile.TemporaryDirectory() as work:
            test = Path(work) / "shared_catalog_host"
            gc = "-Wl,-dead_strip" if sys.platform == "darwin" else "-Wl,--gc-sections"
            subprocess.run(
                [
                    "cc",
                    "-std=c11",
                    "-O2",
                    "-ffunction-sections",
                    gc,
                    "-Wno-int-to-pointer-cast",
                    "-I",
                    str(ROOT),
                    str(FIXTURE.with_name("shared_catalog_host.c")),
                    "-o",
                    str(test),
                ],
                check=True,
            )
            subprocess.run([str(test)], cwd=work, check=True)

    def test_native_iterator_boundary(self):
        with tempfile.TemporaryDirectory() as work:
            test = Path(work) / "rockbox_music_tree_host"
            subprocess.run(
                [
                    "cc",
                    "-std=c99",
                    "-O2",
                    "-Wno-int-to-pointer-cast",
                    "-I",
                    str(ROOT),
                    str(FIXTURE),
                    "-o",
                    str(test),
                ],
                check=True,
            )
            for scenario in (
                "provision",
                "marker-inheritance",
                "visitor-cancellation",
                "poll-cancellation",
                "unavailable",
                "path-bounds",
                "depth-bounds",
                "configured-roots",
                "invalid-settings",
                "setting-bytes",
                "absent-key",
                "configured-markers",
                "filtered-markers",
                "filtered-only",
                "filtered-cursor",
                "filtered-fallback",
                "volume-root",
                "default-volume-root",
                "stat-fallback",
                "stale",
                "storage-changes",
            ):
                with self.subTest(scenario=scenario):
                    subprocess.run([str(test), scenario], check=True)
