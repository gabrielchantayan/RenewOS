# SPDX-License-Identifier: GPL-3.0-only
import subprocess
import tempfile
import unittest
from pathlib import Path


ROOT = Path(__file__).resolve().parents[2]
FIXTURE = Path(__file__).with_name("rockbox_music_tree_host.c")


class RockboxMusicTreeTests(unittest.TestCase):
    def test_native_iterator_boundary(self):
        with tempfile.TemporaryDirectory() as work:
            test = Path(work) / "rockbox_music_tree_host"
            subprocess.run(
                ["cc", "-std=c99", "-O2", "-Wno-int-to-pointer-cast", "-I", str(ROOT),
                 str(FIXTURE), "-o", str(test)],
                check=True,
            )
            for scenario in (
                "marker-inheritance", "visitor-cancellation", "poll-cancellation",
                "unavailable", "path-bounds", "depth-bounds",
            ):
                with self.subTest(scenario=scenario):
                    subprocess.run([str(test), scenario], check=True)
