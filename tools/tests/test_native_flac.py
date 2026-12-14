# SPDX-License-Identifier: GPL-3.0-only
import subprocess
import sys
import tempfile
import unittest
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parents[1]))
from renew_sources import ROOT, SYSTEM


class NativeFlacTests(unittest.TestCase):
    def test_framing_seeking_and_pcm(self):
        with tempfile.TemporaryDirectory() as folder:
            work = Path(folder)
            codec = SYSTEM / "codec"
            flac = SYSTEM / "flac"
            decoder = flac / "libffmpegFLAC"
            with (work / "crc16-table.h").open("wb") as table:
                subprocess.run(
                    [sys.executable, flac / "crc16-table.py"], stdout=table, check=True
                )
            host = work / "native_flac_host"
            gc = "-Wl,-dead_strip" if sys.platform == "darwin" else "-Wl,--gc-sections"
            subprocess.run(
                [
                    "cc",
                    "-std=c11",
                    "-O2",
                    "-fsanitize=undefined",
                    "-fno-sanitize-recover=all",
                    "-ffunction-sections",
                    "-fdata-sections",
                    "-Wno-int-to-pointer-cast",
                    "-Wno-override-init",  # Apple's byte-offset vtables use 32-bit pointers.
                    gc,
                    f"-I{ROOT / 'rvx-sdk'}",
                    f"-I{work}",
                    f"-I{codec}",
                    f"-I{flac}",
                    f"-I{flac / 'include'}",
                    f"-I{decoder}",
                    codec / "block.c",
                    codec / "convert.c",
                    codec / "rate.c",
                    codec / "halve.c",
                    flac / "flac.c",
                    flac / "crc16.c",
                    decoder / "decoder.c",
                    Path(__file__).with_name("native_flac_host.c"),
                    Path(__file__).with_name("native_pcm_host.c"),
                    "-o",
                    host,
                ],
                check=True,
            )
            subprocess.run([host], check=True, timeout=5)
