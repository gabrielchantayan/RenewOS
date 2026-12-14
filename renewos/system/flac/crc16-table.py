# SPDX-License-Identifier: GPL-3.0-only
"""Emit the FLAC CRC-16 contributions for each byte in an eight-byte group."""


def advance(crc):
    for _ in range(8):
        crc = ((crc << 1) ^ (0x8005 if crc & 0x8000 else 0)) & 0xFFFF
    return crc


row = [advance(byte << 8) for byte in range(256)]
for _ in range(8):
    print("{")
    for start in range(0, 256, 8):
        print("    " + ", ".join(f"0x{v:04x}" for v in row[start : start + 8]) + ",")
    print("},")
    row = [advance(crc) for crc in row]
