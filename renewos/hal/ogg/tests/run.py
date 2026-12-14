#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-only
"""Decode real Ogg streams through both callback pairs and compare the PCM."""

import os
import subprocess
import sys
import tempfile
from array import array
from pathlib import Path

HERE = Path(__file__).resolve().parents[1]
CODEC = HERE.parents[2] / "build/renew-ui/Native-FLAC-Source/extensions/codec"


def ffmpeg(*args):
    return subprocess.check_output(["ffmpeg", "-v", "error", *args], timeout=5)


def compare(pcm, reference):
    assert len(pcm) == len(reference), (len(pcm), len(reference))
    actual, expected = array("h", pcm), array("h", reference)
    power = sum(x * x for x in expected)
    error = sum((x - y) ** 2 for x, y in zip(actual, expected))
    assert power and error < power * 0.0001, (power, error)


def fixture(work, codec, rate, stereo):
    path = work / f"{codec}-{rate}.ogg"
    signal = "0.17*sin(2*PI*397*t)"
    tags, options = [], []
    if stereo:
        signal += "|0.4*sin(2*PI*577*t)"
        # More than one Apple cache block before the first audio packet.
        metadata = work / "tags.txt"
        metadata.write_text(";FFMETADATA1\ncomment=" + "x" * 530000 + "\n")
        tags = ["-f", "ffmetadata", "-i", metadata, "-map_metadata", "1"]
    elif codec == "opus":
        options = ["-b:a", "16000"]  # exercise SILK as well as CELT
    ffmpeg(
        "-f",
        "lavfi",
        "-i",
        f"aevalsrc={signal}:s={rate}:d=4.173",
        *tags,
        "-c:a",
        "lib" + codec,
        *options,
        path,
    )
    return path


def check(work, codec, rate, stereo):
    path = fixture(work, codec, rate, stereo)
    command = [work / "player", codec, path]
    decoder = ["-c:a", "libopus"] if codec == "opus" else []
    reference = ffmpeg(*decoder, "-i", path, "-f", "s16le", "-")
    pcm = subprocess.check_output([*command, "0"], timeout=3)
    compare(pcm, reference)
    seek_ms = 2754
    start = seek_ms * (48000 if codec == "opus" else rate) // 1000
    after_seek = subprocess.check_output([*command, str(seek_ms)], timeout=3)
    compare(after_seek, pcm[start * (4 if stereo else 2) :])
    print(f"{codec} {rate} Hz: {len(pcm) // (4 if stereo else 2)} frames, seek matched")

    # A corrupt final audio page must not be treated as a short success.
    damaged = bytearray(path.read_bytes())
    damaged[-1] ^= 1
    path.write_bytes(damaged)
    rejected = subprocess.run([*command, "0"], stdout=subprocess.DEVNULL, timeout=3)
    assert rejected.returncode == 1, rejected.returncode


def main():
    with tempfile.TemporaryDirectory() as tmp:
        work = Path(tmp)
        subprocess.run(
            [
                "make",
                "-s",
                "-j4",
                "host",
                f"OUT={work}",
                f"SDK={sys.argv[1]}",
                f"CODEC_DIR={os.environ.get('CODEC_DIR', CODEC)}",
            ],
            cwd=HERE,
            check=True,
        )
        for codec in ("opus", "vorbis"):
            check(work, codec, 48000, True)
            check(work, codec, 16000 if codec == "opus" else 44100, False)


if __name__ == "__main__":
    main()
