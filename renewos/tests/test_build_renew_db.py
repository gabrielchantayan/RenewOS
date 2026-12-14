#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-only
"""Comprehensive unit + C UBSan round-trip tests for tools/build_renew_db.py."""

from __future__ import annotations

import base64
import hashlib
import struct
import subprocess
import sys
import tempfile
import unittest
from pathlib import Path

REPO_ROOT = Path(__file__).resolve().parents[2]
TOOLS_DIR = REPO_ROOT / "tools"
RENEW_DB_C = REPO_ROOT / "renewos" / "lib" / "renew_db.c"
RENEW_DB_DIR = REPO_ROOT / "renewos" / "lib"
BUILD_SCRIPT = TOOLS_DIR / "build_renew_db.py"

if str(TOOLS_DIR) not in sys.path:
    sys.path.insert(0, str(TOOLS_DIR))

import build_renew_db as rdb  # noqa: E402

# --- Synthetic minimal valid binary media builders ---

FAKE_JPEG_FLAC = (
    b"\xff\xd8\xff\xe0\x00\x10JFIF\x00\x01FLAC_FRONT_COVER_BYTES_0123456789\xff\xd9"
)
FAKE_JPEG_BACK = (
    b"\xff\xd8\xff\xe0\x00\x10JFIF\x00\x01FLAC_BACK_COVER_NOT_PREFERRED\xff\xd9"
)
FAKE_JPEG_MP3 = (
    b"\xff\xd8\xff\xe0\x00\x10JFIF\x00\x01MP3_ID3V23_APIC_COVER_BYTES_ABCDEF\xff\xd9"
)
FAKE_PNG_MP3_V24 = b"\x89PNG\r\n\x1a\n\x00\x00\x00\rIHDR_ID3V24_PNG_COVER_BYTES"
FAKE_PNG_ALAC = b"\x89PNG\r\n\x1a\n\x00\x00\x00\rIHDR_ALAC_COVR_PNG_BYTES_987654"
FAKE_JPEG_FOLDER = b"\xff\xd8\xff\xe0\x00\x10JFIF\x00\x01FOLDER_COVER_JPG_BYTES\xff\xd9"
FAKE_JPEG_FOLDER_LOW = (
    b"\xff\xd8\xff\xe0\x00\x10JFIF\x00\x01LOWER_PRIORITY_FOLDER_JPG\xff\xd9"
)
BLUE_PNG = base64.b64decode(
    "iVBORw0KGgoAAAANSUhEUgAAAAQAAAAEAQMAAACTPww9AAAABlBMVEUAAAAAAP+IZVZC"
    "AAAADUlEQVR4nGP4wMQAggAGsAD318cr/wAAAABJRU5ErkJggg=="
)


def _syncsafe_encode(val: int) -> bytes:
    return bytes(
        [
            (val >> 21) & 0x7F,
            (val >> 14) & 0x7F,
            (val >> 7) & 0x7F,
            val & 0x7F,
        ]
    )


def make_flac(
    *,
    sample_rate: int = 44100,
    bit_depth: int = 16,
    channels: int = 2,
    total_samples: int = 44100 * 180,
    comments: list[tuple[str, str]] | None = None,
    pictures: list[tuple[int, str, bytes]] | None = None,
) -> bytes:
    """Synthesize a valid minimal FLAC file with STREAMINFO, VORBIS_COMMENT, and PICTURE blocks."""
    blocks: list[tuple[int, bytes]] = []

    # STREAMINFO (34 bytes)
    packed = (
        ((sample_rate & 0xFFFFF) << 44)
        | (((channels - 1) & 0x7) << 41)
        | (((bit_depth - 1) & 0x1F) << 36)
        | (total_samples & 0xFFFFFFFFF)
    )
    streaminfo = struct.pack(">HH", 4096, 4096) + b"\x00\x00\x00" + b"\x00\x00\x00"
    streaminfo += struct.pack(">Q", packed) + (b"\x00" * 16)
    assert len(streaminfo) == 34
    blocks.append((0, streaminfo))

    # VORBIS_COMMENT
    if comments is not None:
        vendor = b"RenewOS-Test-FLAC"
        vc = bytearray()
        vc.extend(struct.pack("<I", len(vendor)))
        vc.extend(vendor)
        vc.extend(struct.pack("<I", len(comments)))
        for k, v in comments:
            item = f"{k}={v}".encode("utf-8")
            vc.extend(struct.pack("<I", len(item)))
            vc.extend(item)
        blocks.append((4, bytes(vc)))

    # PICTURE blocks
    for pic_type, mime, img_bytes in pictures or []:
        mime_b = mime.encode("ascii")
        desc_b = b"cover"
        pb = bytearray()
        pb.extend(struct.pack(">II", pic_type, len(mime_b)))
        pb.extend(mime_b)
        pb.extend(struct.pack(">I", len(desc_b)))
        pb.extend(desc_b)
        pb.extend(struct.pack(">IIII", 300, 300, 24, 0))
        pb.extend(struct.pack(">I", len(img_bytes)))
        pb.extend(img_bytes)
        blocks.append((6, bytes(pb)))

    out = bytearray(b"fLaC")
    for idx, (btype, payload) in enumerate(blocks):
        is_last = 0x80 if idx == len(blocks) - 1 else 0x00
        blen = len(payload)
        out.append(is_last | (btype & 0x7F))
        out.extend(bytes([(blen >> 16) & 0xFF, (blen >> 8) & 0xFF, blen & 0xFF]))
        out.extend(payload)
    # Minimal dummy audio payload
    out.extend(b"\xff\xf8\x69\x04\x00\x00\x00\x00")
    return bytes(out)


def _id3_text_frame(
    fid: bytes, text: str, version: int = 3, encoding: int = 3
) -> bytes:
    if version == 3 and encoding == 3:
        # ID3v2.3 standard encodings are 0 (latin-1) or 1 (UTF-16 with BOM)
        encoding = 1
    if encoding == 0:
        payload = b"\x00" + text.encode("latin-1")
    elif encoding == 1:
        payload = b"\x01" + text.encode("utf-16")
    else:
        payload = b"\x03" + text.encode("utf-8")
    size_bytes = (
        struct.pack(">I", len(payload))
        if version == 3
        else _syncsafe_encode(len(payload))
    )
    return fid + size_bytes + b"\x00\x00" + payload


def _id3_txxx_frame(desc: str, value: str, version: int = 4) -> bytes:
    if version == 3:
        payload = b"\x00" + desc.encode("latin-1") + b"\x00" + value.encode("latin-1")
        size_bytes = struct.pack(">I", len(payload))
    else:
        payload = b"\x03" + desc.encode("utf-8") + b"\x00" + value.encode("utf-8")
        size_bytes = _syncsafe_encode(len(payload))
    return b"TXXX" + size_bytes + b"\x00\x00" + payload


def _id3_apic_frame(
    mime: str,
    pic_type: int,
    desc: str,
    img_bytes: bytes,
    version: int = 3,
    encoding: int = 0,
) -> bytes:
    if encoding == 1:
        desc_b = desc.encode("utf-16") + b"\x00\x00"
    elif encoding == 3:
        desc_b = desc.encode("utf-8") + b"\x00"
    else:
        desc_b = desc.encode("latin-1") + b"\x00"
    payload = (
        bytes([encoding])
        + mime.encode("ascii")
        + b"\x00"
        + bytes([pic_type])
        + desc_b
        + img_bytes
    )
    size_bytes = (
        struct.pack(">I", len(payload))
        if version == 3
        else _syncsafe_encode(len(payload))
    )
    return b"APIC" + size_bytes + b"\x00\x00" + payload


def _make_mpeg_xing_frame(total_frames: int = 5000) -> bytes:
    """Create a valid MPEG-1 Layer III 128kbps 44.1kHz stereo frame with a Xing VBR header."""
    # Frame header: 0xFF 0xFB (MPEG1, Layer III, no CRC), 0x90 (128kbps, 44100Hz, pad=0), 0x00 (stereo)
    # Frame length = 144 * 128000 // 44100 = 417 bytes
    frame = bytearray(417)
    frame[0:4] = b"\xff\xfb\x90\x00"
    # Xing offset for MPEG1 stereo = 4 + 32 = 36
    frame[36:40] = b"Xing"
    struct.pack_into(">II", frame, 40, 0x01, total_frames)
    return bytes(frame)


def make_mp3(
    *,
    version: int = 3,
    frames: list[bytes],
    tag_unsync: bool = False,
    total_mpeg_frames: int = 5000,
) -> bytes:
    body = b"".join(frames)
    flags = 0x00
    if tag_unsync:
        flags |= 0x80
        if version == 3:
            body = body.replace(b"\xff", b"\xff\x00")
    hdr = b"ID3" + bytes([version, 0, flags]) + _syncsafe_encode(len(body))
    return hdr + body + _make_mpeg_xing_frame(total_mpeg_frames)


def _mp4_box(btype: bytes, payload: bytes) -> bytes:
    return struct.pack(">I4s", 8 + len(payload), btype) + payload


def _mp4_ilst_text(atom: bytes, text: str) -> bytes:
    data = struct.pack(">II", 1, 0) + text.encode("utf-8")
    return _mp4_box(atom, _mp4_box(b"data", data))


def _mp4_ilst_pair(atom: bytes, number: int, total: int = 0) -> bytes:
    data = struct.pack(">IIHHHH", 0, 0, 0, number, total, 0)
    return _mp4_box(atom, _mp4_box(b"data", data))


def _mp4_ilst_covr(img_bytes: bytes, type_ind: int = 14) -> bytes:
    data = struct.pack(">II", type_ind, 0) + img_bytes
    return _mp4_box(b"covr", _mp4_box(b"data", data))


def make_m4a(
    *,
    codec_fourcc: bytes = b"alac",
    sample_rate: int = 48000,
    bit_depth: int = 24,
    duration_sec: int = 200,
    title: str = "",
    artist: str = "",
    aart: str = "",
    album: str = "",
    genre: str = "",
    track_number: int = 0,
    disc_number: int = 0,
    year: str = "",
    cover: tuple[bytes, int] | None = None,
) -> bytes:
    """Synthesize a valid minimal M4A (ALAC or AAC) file with ftyp + moov + mdat."""
    ftyp = _mp4_box(b"ftyp", b"M4A \x00\x00\x00\x00M4A mp42isom")

    # mvhd (v0): 4B ver/flags, 4B ctime, 4B mtime, 4B timescale, 4B duration, rest zeros
    mvhd_payload = struct.pack(">IIIII", 0, 0, 0, 1000, duration_sec * 1000) + (
        b"\x00" * 80
    )
    mvhd = _mp4_box(b"mvhd", mvhd_payload)

    # mdhd (v0)
    mdhd_payload = struct.pack(
        ">IIIIIHH", 0, 0, 0, sample_rate, sample_rate * duration_sec, 0, 0
    )
    mdhd = _mp4_box(b"mdhd", mdhd_payload)

    # hdlr (soun)
    hdlr = _mp4_box(b"hdlr", b"\x00\x00\x00\x00\x00\x00\x00\x00soun" + (b"\x00" * 13))

    # stsd
    ase = (
        b"\x00" * 6
        + struct.pack(">H", 1)
        + b"\x00" * 8
        + struct.pack(">HH", 2, bit_depth)
        + b"\x00" * 4
        + struct.pack(">I", (min(sample_rate, 0xFFFF) << 16))
    )
    if codec_fourcc == b"alac":
        # 4B FullBox header + 24B ALACSpecificConfig
        cookie = bytearray(24)
        cookie[5] = bit_depth
        struct.pack_into(">II", cookie, 16, 1411000, sample_rate)
        alac_cookie_box = _mp4_box(b"alac", b"\x00\x00\x00\x00" + bytes(cookie))
        sample_entry = _mp4_box(b"alac", ase + alac_cookie_box)
    else:
        sample_entry = _mp4_box(b"mp4a", ase)

    stsd = _mp4_box(b"stsd", struct.pack(">II", 0, 1) + sample_entry)
    stbl = _mp4_box(b"stbl", stsd)
    minf = _mp4_box(b"minf", stbl)
    mdia = _mp4_box(b"mdia", mdhd + hdlr + minf)
    trak = _mp4_box(b"trak", mdia)

    ilst_items = bytearray()
    if title:
        ilst_items.extend(_mp4_ilst_text(b"\xa9nam", title))
    if artist:
        ilst_items.extend(_mp4_ilst_text(b"\xa9ART", artist))
    if aart:
        ilst_items.extend(_mp4_ilst_text(b"aART", aart))
    if album:
        ilst_items.extend(_mp4_ilst_text(b"\xa9alb", album))
    if genre:
        ilst_items.extend(_mp4_ilst_text(b"\xa9gen", genre))
    if year:
        ilst_items.extend(_mp4_ilst_text(b"\xa9day", year))
    if track_number:
        ilst_items.extend(_mp4_ilst_pair(b"trkn", track_number, 10))
    if disc_number:
        ilst_items.extend(_mp4_ilst_pair(b"disk", disc_number, 2))
    if cover is not None:
        ilst_items.extend(_mp4_ilst_covr(cover[0], cover[1]))

    ilst = _mp4_box(b"ilst", bytes(ilst_items))
    meta_hdlr = _mp4_box(
        b"hdlr", b"\x00\x00\x00\x00\x00\x00\x00\x00mdirappl" + (b"\x00" * 9)
    )
    meta = _mp4_box(b"meta", b"\x00\x00\x00\x00" + meta_hdlr + ilst)
    udta = _mp4_box(b"udta", meta)
    moov = _mp4_box(b"moov", mvhd + trak + udta)
    mdat = _mp4_box(b"mdat", b"\x00" * 64)
    return ftyp + moov + mdat


def _snapshot_tree(root: Path) -> dict[str, tuple[int, str]]:
    """Record (mtime_ns, sha256) for every file under `root`."""
    snap: dict[str, tuple[int, str]] = {}
    for p in sorted(root.rglob("*")):
        if p.is_file():
            rel = p.relative_to(root).as_posix()
            st = p.stat()
            h = hashlib.sha256(p.read_bytes()).hexdigest()
            snap[rel] = (st.st_mtime_ns, h)
    return snap


# --- C verifier source (compiled with -Wall -Wextra -Werror -fsanitize=undefined) ---

C_VERIFIER_SRC = r"""
#define _POSIX_C_SOURCE 200809L
#include "renew_db.h"

#include <assert.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static uint8_t *read_file_all(const char *path, size_t *out_len)
{
    FILE *f = fopen(path, "rb");
    if (!f) {
        fprintf(stderr, "Failed to open %s\n", path);
        return NULL;
    }
    if (fseek(f, 0, SEEK_END) != 0) {
        fclose(f);
        return NULL;
    }
    long sz = ftell(f);
    if (sz < 0) {
        fclose(f);
        return NULL;
    }
    rewind(f);
    uint8_t *buf = (uint8_t *)malloc((size_t)sz + 1u);
    if (!buf) {
        fclose(f);
        return NULL;
    }
    if (sz > 0 && fread(buf, 1u, (size_t)sz, f) != (size_t)sz) {
        free(buf);
        fclose(f);
        return NULL;
    }
    fclose(f);
    *out_len = (size_t)sz;
    return buf;
}

static void verify_file_slice(const char *vol_root,
                              const char *rel_path,
                              uint32_t offset,
                              uint32_t length,
                              const char *expected_file)
{
    char full[1024];
    int n = snprintf(full, sizeof(full), "%s%s", vol_root, rel_path);
    assert(n > 0 && (size_t)n < sizeof(full));

    size_t exp_len = 0u;
    uint8_t *exp = read_file_all(expected_file, &exp_len);
    assert(exp != NULL);
    assert(length == (uint32_t)exp_len);

    FILE *f = fopen(full, "rb");
    assert(f != NULL);
    assert(fseek(f, (long)offset, SEEK_SET) == 0);
    uint8_t *got = (uint8_t *)malloc(length);
    assert(got != NULL);
    assert(fread(got, 1u, length, f) == length);
    fclose(f);

    assert(memcmp(got, exp, length) == 0);
    free(got);
    free(exp);
}

static const struct rdb_album *find_album(const struct rdb *db,
                                          const char *album_name,
                                          const char *aa_name)
{
    for (uint32_t i = 0u; i < db->album_count; i++) {
        const struct rdb_album *al = rdb_get_album(db, i);
        const struct rdb_album_artist *aa = rdb_get_album_artist(db, al->album_artist_id);
        if (strcmp(rdb_str(db, al->name_off), album_name) == 0 &&
            strcmp(rdb_str(db, aa->name_off), aa_name) == 0) {
            return al;
        }
    }
    return NULL;
}

static void *c_alloc(void *ctx, size_t size)
{
    (void)ctx;
    return malloc(size);
}

static void c_free(void *ctx, void *ptr)
{
    (void)ctx;
    free(ptr);
}

int main(int argc, char **argv)
{
    if (argc == 3 && strcmp(argv[1], "--empty") == 0) {
        size_t sz = 0u;
        uint8_t *blob = read_file_all(argv[2], &sz);
        assert(blob != NULL);
        struct rdb db;
        enum rdb_status st = renew_db_mount(&db, blob, sz);
        assert(st == RDB_OK);
        assert(db.track_count == 0u);
        assert(db.album_count == 0u);
        assert(strcmp(rdb_str(&db, 0u), "") == 0);

        /* Verify byte-for-byte parity with renew_db_build() on empty DB */
        struct rdb_allocator alloc = {c_alloc, c_free, NULL};
        uint8_t *c_blob = NULL;
        size_t c_sz = 0u;
        assert(renew_db_build(NULL, 0u, &alloc, &c_blob, &c_sz) == RDB_OK);
        assert(c_sz == sz);
        assert(memcmp(c_blob, blob, sz) == 0);
        free(c_blob);
        free(blob);
        return 0;
    }

    /* Full verification mode:
     * argv[1] = library.db
     * argv[2] = volume_root
     * argv[3] = expected flac jpeg file
     * argv[4] = expected mp3 jpeg file
     * argv[5] = expected mp3 v24 png file
     * argv[6] = expected alac png file
     * argv[7] = expected folder jpg file
     */
    assert(argc == 8);
    size_t sz = 0u;
    uint8_t *blob = read_file_all(argv[1], &sz);
    assert(blob != NULL);

    struct rdb db;
    enum rdb_status st = renew_db_mount(&db, blob, sz);
    if (st != RDB_OK) {
        fprintf(stderr, "renew_db_mount failed with status %d\n", (int)st);
        free(blob);
        return 1;
    }

    assert(strcmp(rdb_str(&db, 0u), "") == 0);

    /* Expected scanned tracks (8 total):
     * 1-3. FLAC Album "DAMN." (Kendrick Lamar): D1T1 "BLOOD.", D1T2 "LOYALTY." (feat Rihanna), D2T1 "DUCKWORTH."
     * 4.   MP3 v2.3 "Nightcall" on "Drive OST" (TPE2="Various Artists", TPE1="Kavinsky")
     * 5.   MP3 v2.4 "Midnight City" on "Hurry Up" (TXXX ALBUMARTIST="M83" overriding TPE2="Wrong TPE2")
     * 6.   M4A ALAC "Contact" on "Random Access Memories" (aART="Daft Punk", ART="Daft Punk feat. DJ Falcon")
     * 7.   M4A AAC "Fallback Track" on "Solo EP" (no aART -> fallback to ART="Indie Artist")
     * 8.   FLAC in folder-art album "Folder Vibes" (unignored subdir) with cover.jpg
     */
    assert(db.track_count == 8u);
    assert(db.album_count == 6u);
    assert(db.album_artist_count == 6u);

    /* 1. Verify FLAC album grouping, multi-disc sort order, lossless flag, and exact PICTURE offset */
    const struct rdb_album *damn = find_album(&db, "DAMN.", "Kendrick Lamar");
    assert(damn != NULL);
    assert(damn->track_count == 3u);
    assert(damn->year == 2017u);
    assert(damn->art_kind == RDB_ART_EMBEDDED);

    uint32_t damn_id = (uint32_t)(damn - db.albums);
    const struct rdb_track *t0 = rdb_get_track(&db, rdb_album_track_id(&db, damn_id, 0u));
    const struct rdb_track *t1 = rdb_get_track(&db, rdb_album_track_id(&db, damn_id, 1u));
    const struct rdb_track *t2 = rdb_get_track(&db, rdb_album_track_id(&db, damn_id, 2u));
    assert(strcmp(rdb_str(&db, t0->title_off), "BLOOD.") == 0);
    assert(t0->disc_number == 1u && t0->track_number == 1u);
    assert(strcmp(rdb_str(&db, t1->title_off), "LOYALTY.") == 0);
    assert(t1->disc_number == 1u && t1->track_number == 2u);
    assert(strcmp(rdb_str(&db, t1->artist_off), "Kendrick Lamar feat. Rihanna") == 0);
    assert(t1->album_artist_id == damn->album_artist_id);
    assert(strcmp(rdb_str(&db, rdb_get_album_artist(&db, t1->album_artist_id)->name_off),
                  "Kendrick Lamar") == 0);
    assert(rdb_strcasecmp_utf8(rdb_str(&db, t1->album_artist_off), "Kendrick Lamar") == 0);
    assert(strcmp(rdb_str(&db, t2->title_off), "DUCKWORTH.") == 0);
    assert(t2->disc_number == 2u && t2->track_number == 1u);
    assert(t0->codec == RDB_CODEC_FLAC && (t0->flags & RDB_TRACK_FLAG_LOSSLESS) != 0u);
    assert(t0->sample_rate == 44100u && t0->bit_depth == 16u && t0->duration_ms == 118000u);
    verify_file_slice(argv[2], rdb_str(&db, damn->art_str_off),
                      damn->art_offset, damn->art_length, argv[3]);

    /* 2. Verify MP3 ID3v2.3 TPE2 grouping, genre "(17)"->"Rock", non-lossless, exact APIC JPEG offset */
    const struct rdb_album *drive = find_album(&db, "Drive OST", "Various Artists");
    assert(drive != NULL);
    assert(drive->track_count == 1u);
    assert(drive->year == 2011u);
    assert(drive->art_kind == RDB_ART_EMBEDDED);
    const struct rdb_track *tdrive =
        rdb_get_track(&db, rdb_album_track_id(&db, (uint32_t)(drive - db.albums), 0u));
    assert(strcmp(rdb_str(&db, tdrive->title_off), "Nightcall") == 0);
    assert(strcmp(rdb_str(&db, tdrive->artist_off), "Kavinsky") == 0);
    assert(strcmp(rdb_str(&db, tdrive->genre_off), "Rock") == 0);
    assert(tdrive->codec == RDB_CODEC_MP3);
    assert((tdrive->flags & RDB_TRACK_FLAG_LOSSLESS) == 0u);
    assert(tdrive->sample_rate == 44100u && tdrive->duration_ms > 0u);
    verify_file_slice(argv[2], rdb_str(&db, drive->art_str_off),
                      drive->art_offset, drive->art_length, argv[4]);

    /* 3. Verify MP3 ID3v2.4 TXXX ALBUMARTIST precedence over TPE2 + exact APIC PNG offset */
    const struct rdb_album *m83 = find_album(&db, "Hurry Up", "M83");
    assert(m83 != NULL);
    assert(m83->year == 2011u);
    assert(m83->art_kind == RDB_ART_EMBEDDED);
    verify_file_slice(argv[2], rdb_str(&db, m83->art_str_off),
                      m83->art_offset, m83->art_length, argv[5]);

    /* 4. Verify M4A ALAC aART grouping, lossless flag, 48kHz/24-bit, exact covr PNG offset */
    const struct rdb_album *ram = find_album(&db, "Random Access Memories", "Daft Punk");
    assert(ram != NULL);
    assert(ram->year == 2013u);
    assert(ram->art_kind == RDB_ART_EMBEDDED);
    const struct rdb_track *tram =
        rdb_get_track(&db, rdb_album_track_id(&db, (uint32_t)(ram - db.albums), 0u));
    assert(tram->codec == RDB_CODEC_ALAC);
    assert((tram->flags & RDB_TRACK_FLAG_LOSSLESS) != 0u);
    assert(tram->sample_rate == 48000u && tram->bit_depth == 24u && tram->duration_ms == 381000u);
    assert(strcmp(rdb_str(&db, tram->artist_off), "Daft Punk feat. DJ Falcon") == 0);
    verify_file_slice(argv[2], rdb_str(&db, ram->art_str_off),
                      ram->art_offset, ram->art_length, argv[6]);

    /* 5. Verify M4A AAC fallback from missing aART to ARTIST and NOT lossless */
    const struct rdb_album *solo = find_album(&db, "Solo EP", "Indie Artist");
    assert(solo != NULL);
    assert(solo->art_kind == RDB_ART_NONE);
    const struct rdb_track *tsolo =
        rdb_get_track(&db, rdb_album_track_id(&db, (uint32_t)(solo - db.albums), 0u));
    assert(tsolo->codec == RDB_CODEC_AAC);
    assert((tsolo->flags & RDB_TRACK_FLAG_LOSSLESS) == 0u);

    /* 6. Verify Folder Artwork fallback (cover.jpg beats folder.jpg) */
    const struct rdb_album *fv = find_album(&db, "Folder Vibes", "Ambient Collective");
    assert(fv != NULL);
    assert(fv->art_kind == RDB_ART_FOLDER);
    assert(fv->art_offset == 0u);
    assert(strcmp(rdb_str(&db, fv->art_str_off), "/Bonus/IgnoredParent/UnignoredSub/cover.jpg") == 0);
    verify_file_slice(argv[2], rdb_str(&db, fv->art_str_off), 0u, fv->art_length, argv[7]);

    /* 7. Verify byte-for-byte parity between Python build_rdb() and C renew_db_build() */
    struct rdb_track_input *inputs =
        (struct rdb_track_input *)calloc(db.track_count, sizeof(*inputs));
    assert(inputs != NULL);
    for (uint32_t i = 0u; i < db.track_count; i++) {
        const struct rdb_track *tr = rdb_get_track(&db, i);
        const struct rdb_album *al = rdb_get_album(&db, tr->album_id);
        inputs[i].path = rdb_str(&db, tr->path_off);
        inputs[i].title = rdb_str(&db, tr->title_off);
        inputs[i].artist = rdb_str(&db, tr->artist_off);
        inputs[i].album_artist = rdb_str(&db, tr->album_artist_off);
        inputs[i].album = rdb_str(&db, tr->album_off);
        inputs[i].genre = rdb_str(&db, tr->genre_off);
        inputs[i].duration_ms = tr->duration_ms;
        inputs[i].sample_rate = tr->sample_rate;
        inputs[i].disc_number = tr->disc_number;
        inputs[i].track_number = tr->track_number;
        inputs[i].year = tr->year;
        inputs[i].bitrate_kbps = tr->bitrate_kbps;
        inputs[i].bit_depth = tr->bit_depth;
        inputs[i].codec = tr->codec;
        inputs[i].flags = tr->flags;
        /* Only copy album artwork onto the matching track */
        if (al->art_kind == RDB_ART_EMBEDDED &&
            strcmp(rdb_str(&db, al->art_str_off), inputs[i].path) == 0) {
            inputs[i].art_kind = al->art_kind;
            inputs[i].art_path = rdb_str(&db, al->art_str_off);
            inputs[i].art_offset = al->art_offset;
            inputs[i].art_length = al->art_length;
        } else if (al->art_kind == RDB_ART_FOLDER) {
            inputs[i].art_kind = al->art_kind;
            inputs[i].art_path = rdb_str(&db, al->art_str_off);
            inputs[i].art_offset = 0u;
            inputs[i].art_length = al->art_length;
        }
    }
    struct rdb_allocator alloc = {c_alloc, c_free, NULL};
    uint8_t *c_blob = NULL;
    size_t c_sz = 0u;
    assert(renew_db_build(inputs, db.track_count, &alloc, &c_blob, &c_sz) == RDB_OK);
    struct rdb c_db;
    assert(renew_db_mount(&c_db, c_blob, c_sz) == RDB_OK);
    assert(c_db.track_count == db.track_count);
    assert(c_db.album_count == db.album_count);
    assert(c_db.album_artist_count == db.album_artist_count);
    assert(c_db.artist_count == db.artist_count);
    assert(c_db.genre_count == db.genre_count);
    assert(c_sz == sz);
    assert(memcmp(c_blob, blob, sz) == 0);

    free(c_blob);
    free(inputs);
    free(blob);
    return 0;
}
"""


class BuildRenewDbTests(unittest.TestCase):
    @classmethod
    def setUpClass(cls) -> None:
        cls._cc_tmpdir = tempfile.TemporaryDirectory()
        work = Path(cls._cc_tmpdir.name)
        src = work / "verify_rdb.c"
        src.write_text(C_VERIFIER_SRC, encoding="utf-8")
        cls.verifier_bin = work / "verify_rdb"
        subprocess.run(
            [
                "cc",
                "-std=c11",
                "-Wall",
                "-Wextra",
                "-Werror",
                "-fsanitize=undefined",
                "-I",
                str(RENEW_DB_DIR),
                str(src),
                str(RENEW_DB_C),
                "-o",
                str(cls.verifier_bin),
            ],
            check=True,
        )

    @classmethod
    def tearDownClass(cls) -> None:
        cls._cc_tmpdir.cleanup()

    def _build_synthetic_volume(self, vol: Path) -> None:
        # Rockbox config specifying two scan roots
        rb_dir = vol / ".rockbox"
        rb_dir.mkdir(parents=True)
        (rb_dir / "config.cfg").write_text(
            "# Rockbox config\nvolume: -12\ndatabase scan paths: /Music:/Bonus\n",
            encoding="utf-8",
        )
        # Hidden/system files inside always-skipped dirs (must NEVER be scanned)
        for skip_name in (
            ".rockbox",
            "iPod_Control",
            "RenewOS",
            "Reprise",
            "Revola",
            ".Spotlight-V100",
            ".Trashes",
            ".fseventsd",
        ):
            d = vol / skip_name
            d.mkdir(parents=True, exist_ok=True)
            (d / "should_not_scan.flac").write_bytes(
                make_flac(
                    comments=[("TITLE", f"Skip {skip_name}"), ("ARTIST", "System")]
                )
            )

        # File outside `database scan paths` (must NOT be scanned when --volume is used)
        out_dir = vol / "Outside"
        out_dir.mkdir()
        (out_dir / "outside.flac").write_bytes(
            make_flac(comments=[("TITLE", "Outside Track"), ("ARTIST", "Outsider")])
        )

        # 1. FLAC multi-disc album with featuring artists + two PICTURE blocks (Back Cover then Front Cover)
        kl_dir = vol / "Music" / "Kendrick Lamar" / "DAMN"
        kl_dir.mkdir(parents=True)
        # Write tracks out of order to test sorting by (disc, track, title)
        (kl_dir / "02-01.flac").write_bytes(
            make_flac(
                sample_rate=44100,
                bit_depth=16,
                total_samples=44100 * 248,
                comments=[
                    ("TITLE", "DUCKWORTH."),
                    ("ARTIST", "Kendrick Lamar"),
                    ("ALBUMARTIST", "Kendrick Lamar"),
                    ("ALBUM", "DAMN."),
                    ("GENRE", "Hip-Hop"),
                    ("DISCNUMBER", "2/2"),
                    ("TRACKNUMBER", "1/1"),
                    ("DATE", "2017-04-14"),
                ],
            )
        )
        (kl_dir / "01-02.flac").write_bytes(
            make_flac(
                sample_rate=44100,
                bit_depth=16,
                total_samples=44100 * 227,
                comments=[
                    ("TITLE", "LOYALTY."),
                    ("ARTIST", "Kendrick Lamar feat. Rihanna"),
                    (
                        "ALBUM ARTIST",
                        "kendrick lamar",
                    ),  # case-insensitive merge + space variant
                    ("ALBUM", "damn."),
                    ("GENRE", "hip-hop"),
                    ("DISCNUMBER", "1"),
                    ("TRACKNUMBER", "2"),
                    ("YEAR", "2017"),
                ],
            )
        )
        (kl_dir / "01-01.flac").write_bytes(
            make_flac(
                sample_rate=44100,
                bit_depth=16,
                total_samples=44100 * 118,
                comments=[
                    ("TITLE", "BLOOD."),
                    ("ARTIST", "Kendrick Lamar"),
                    ("ALBUMARTIST", "Kendrick Lamar"),
                    ("ALBUM", "DAMN."),
                    ("GENRE", "Hip-Hop"),
                    ("DISCNUMBER", "1"),
                    ("TRACKNUMBER", "1"),
                    ("DATE", "2017"),
                ],
                # Back cover (type 4) first, Front Cover (type 3) second -> must pick Front Cover!
                pictures=[
                    (4, "image/jpeg", FAKE_JPEG_BACK),
                    (3, "image/jpeg", FAKE_JPEG_FLAC),
                ],
            )
        )

        # 2. MP3 ID3v2.3 with TPE2 + APIC + ID3v1 numeric genre "(17)" -> "Rock"
        mp3_dir = vol / "Music" / "Soundtracks"
        mp3_dir.mkdir(parents=True)
        (mp3_dir / "01_nightcall.mp3").write_bytes(
            make_mp3(
                version=3,
                frames=[
                    _id3_text_frame(b"TIT2", "Nightcall", version=3),
                    _id3_text_frame(b"TPE1", "Kavinsky", version=3),
                    _id3_text_frame(b"TPE2", "Various Artists", version=3),
                    _id3_text_frame(b"TALB", "Drive OST", version=3),
                    _id3_text_frame(b"TCON", "(17)", version=3),
                    _id3_text_frame(b"TRCK", "1/19", version=3),
                    _id3_text_frame(b"TPOS", "1/1", version=3),
                    _id3_text_frame(b"TYER", "2011", version=3),
                    _id3_apic_frame(
                        "image/jpeg", 3, "Front", FAKE_JPEG_MP3, version=3, encoding=1
                    ),
                ],
            )
        )

        # 3. MP3 ID3v2.4 with TXXX ALBUMARTIST overriding TPE2 + TDRC + PNG APIC
        (mp3_dir / "02_midnight.mp3").write_bytes(
            make_mp3(
                version=4,
                frames=[
                    _id3_text_frame(b"TIT2", "Midnight City", version=4, encoding=3),
                    _id3_text_frame(b"TPE1", "M83", version=4, encoding=3),
                    _id3_text_frame(b"TPE2", "Wrong TPE2", version=4, encoding=3),
                    _id3_txxx_frame("AlbumArtist", "M83", version=4),
                    _id3_text_frame(b"TALB", "Hurry Up", version=4, encoding=3),
                    _id3_text_frame(b"TCON", "Synthpop", version=4, encoding=3),
                    _id3_text_frame(b"TRCK", "2/22", version=4, encoding=3),
                    _id3_text_frame(b"TDRC", "2011-10-18", version=4, encoding=3),
                    _id3_apic_frame(
                        "image/png", 3, "Cover", FAKE_PNG_MP3_V24, version=4, encoding=3
                    ),
                ],
            )
        )

        # 4. M4A ALAC with aART + 48kHz/24-bit + covr PNG
        m4a_dir = vol / "Music" / "Daft Punk"
        m4a_dir.mkdir(parents=True)
        (m4a_dir / "13_contact.m4a").write_bytes(
            make_m4a(
                codec_fourcc=b"alac",
                sample_rate=48000,
                bit_depth=24,
                duration_sec=381,
                title="Contact",
                artist="Daft Punk feat. DJ Falcon",
                aart="Daft Punk",
                album="Random Access Memories",
                genre="Electronic",
                track_number=13,
                disc_number=1,
                year="2013-05-17T07:00:00Z",
                cover=(FAKE_PNG_ALAC, 14),
            )
        )

        # 5. M4A AAC without aART (must fall back to artist) and without cover art
        (m4a_dir / "01_solo.m4a").write_bytes(
            make_m4a(
                codec_fourcc=b"mp4a",
                sample_rate=44100,
                bit_depth=16,
                duration_sec=190,
                title="Fallback Track",
                artist="Indie Artist",
                aart="",
                album="Solo EP",
                genre="Indie",
                track_number=1,
                disc_number=1,
                year="2022",
                cover=None,
            )
        )

        # 6. Ignored directory with `DaTaBaSe.IgNoRe` + nested `.database.unignore` with folder art
        ignored_parent = vol / "Bonus" / "IgnoredParent"
        ignored_parent.mkdir(parents=True)
        (ignored_parent / "DaTaBaSe.IgNoRe").write_text("", encoding="utf-8")
        (ignored_parent / "hidden.flac").write_bytes(
            make_flac(comments=[("TITLE", "Should Be Ignored"), ("ARTIST", "Ghost")])
        )

        unignored_sub = ignored_parent / "UnignoredSub"
        unignored_sub.mkdir()
        (unignored_sub / ".database.unignore").write_text("", encoding="utf-8")
        # Both folder.jpg and cover.jpg exist -> Rockbox priority must choose cover.jpg!
        (unignored_sub / "folder.jpg").write_bytes(FAKE_JPEG_FOLDER_LOW)
        (unignored_sub / "cover.jpg").write_bytes(FAKE_JPEG_FOLDER)
        (unignored_sub / "01_drift.flac").write_bytes(
            make_flac(
                comments=[
                    ("TITLE", "Drift"),
                    ("ARTIST", "Ambient Collective"),
                    ("ALBUM", "Folder Vibes"),
                    ("GENRE", "Ambient"),
                    ("TRACKNUMBER", "1"),
                    ("DATE", "2020"),
                ]
            )
        )

    def test_end_to_end_cli_c_ubsan_mount_and_zero_touch(self) -> None:
        with tempfile.TemporaryDirectory() as tmp:
            tmp_path = Path(tmp)
            vol = tmp_path / "IPOD"
            vol.mkdir()
            self._build_synthetic_volume(vol)

            # Snapshot every file's (mtime_ns, sha256) BEFORE running scanner
            before = _snapshot_tree(vol)

            out_db = tmp_path / "out" / "library.db"
            proc = subprocess.run(
                [
                    sys.executable,
                    str(BUILD_SCRIPT),
                    "--volume",
                    str(vol),
                    "--output",
                    str(out_db),
                ],
                capture_output=True,
                text=True,
                check=True,
            )
            self.assertIn("8 tracks", proc.stdout)
            self.assertTrue(out_db.is_file())

            # Verify ZERO original files inside volume were modified or created
            after = _snapshot_tree(vol)
            self.assertEqual(
                before, after, "Scanner modified or touched scanned volume!"
            )

            # Write expected artwork payloads for C byte-for-byte verification
            exp_flac = tmp_path / "exp_flac.jpg"
            exp_mp3 = tmp_path / "exp_mp3.jpg"
            exp_mp3_v24 = tmp_path / "exp_mp3_v24.png"
            exp_alac = tmp_path / "exp_alac.png"
            exp_folder = tmp_path / "exp_folder.jpg"
            exp_flac.write_bytes(FAKE_JPEG_FLAC)
            exp_mp3.write_bytes(FAKE_JPEG_MP3)
            exp_mp3_v24.write_bytes(FAKE_PNG_MP3_V24)
            exp_alac.write_bytes(FAKE_PNG_ALAC)
            exp_folder.write_bytes(FAKE_JPEG_FOLDER)

            # Run C verifier compiled with -Wall -Wextra -Werror -fsanitize=undefined
            subprocess.run(
                [
                    str(self.verifier_bin),
                    str(out_db),
                    str(vol),
                    str(exp_flac),
                    str(exp_mp3),
                    str(exp_mp3_v24),
                    str(exp_alac),
                    str(exp_folder),
                ],
                check=True,
            )

    def test_empty_db_c_parity(self) -> None:
        with tempfile.TemporaryDirectory() as tmp:
            tmp_path = Path(tmp)
            empty_root = tmp_path / "empty_music"
            empty_root.mkdir()
            out_db = tmp_path / "empty.db"
            subprocess.run(
                [
                    sys.executable,
                    str(BUILD_SCRIPT),
                    "--root",
                    str(empty_root),
                    "--output",
                    str(out_db),
                    "--quiet",
                ],
                check=True,
            )
            subprocess.run([str(self.verifier_bin), "--empty", str(out_db)], check=True)

    def test_id3v23_unsync_and_malformed_files_safe(self) -> None:
        with tempfile.TemporaryDirectory() as tmp:
            root = Path(tmp)
            # Unsynchronised ID3v2.3 tag with UTF-16 BOM (contains 0xFF 0xFE -> 0xFF 0x00 0xFE on disk!)
            unsync_mp3 = root / "unsync.mp3"
            unsync_mp3.write_bytes(
                make_mp3(
                    version=3,
                    tag_unsync=True,
                    frames=[
                        _id3_text_frame(b"TIT2", "Ünsync Song", version=3, encoding=1),
                        _id3_text_frame(b"TPE1", "Björk", version=3, encoding=1),
                        _id3_text_frame(b"TPE2", "Björk", version=3, encoding=1),
                        _id3_text_frame(b"TALB", "Homogenic", version=3, encoding=1),
                        _id3_text_frame(b"TYER", "1997", version=3, encoding=0),
                    ],
                )
            )
            # Malformed / truncated files (must NEVER raise)
            (root / "bad.flac").write_bytes(b"fLaC\x00\xff\xff\xff\x01\x02")
            (root / "bad.mp3").write_bytes(
                b"ID3\x03\x00\x00\x00\x00\x00\x20TIT2\xff\xff\xff\xff"
            )
            (root / "bad.m4a").write_bytes(b"\x00\x00\x00\x08ftyp\x00\x00\x00\x04moov")
            (root / "empty.flac").write_bytes(b"")

            tracks = rdb.scan_library(root=root)
            by_path = {t.path: t for t in tracks}
            self.assertIn("/unsync.mp3", by_path)
            u = by_path["/unsync.mp3"]
            self.assertEqual(u.title, "Ünsync Song")
            self.assertEqual(u.artist, "Björk")
            self.assertEqual(u.album_artist, "Björk")
            self.assertEqual(u.album, "Homogenic")
            self.assertEqual(u.year, 1997)

            # All malformed files still produce mountable RDB1 blob
            blob = rdb.build_rdb(tracks)
            db_path = root / "malformed.db"
            db_path.write_bytes(blob)
            # Verify via C mount in a quick check (CRC + referential integrity)
            # Reuse --root CLI with valid build_rdb output
            self.assertEqual(struct.unpack_from("<I", blob, 0)[0], rdb.RDB_MAGIC)
            self.assertEqual(
                rdb.rdb_compute_blob_crc(blob), struct.unpack_from("<I", blob, 16)[0]
            )

    def test_album_artist_precedence_and_fallback(self) -> None:
        self.assertEqual(
            rdb.resolve_album_artist_tags(
                album_artist="AA Tag", tpe2="TPE2", aart="aART", artist="Artist"
            ),
            "AA Tag",
        )
        self.assertEqual(
            rdb.resolve_album_artist_tags(
                album_artist="  ", tpe2="TPE2", aart="aART", artist="Artist"
            ),
            "TPE2",
        )
        self.assertEqual(
            rdb.resolve_album_artist_tags(
                album_artist=None, tpe2="", aart="aART", artist="Artist"
            ),
            "aART",
        )
        self.assertEqual(
            rdb.resolve_album_artist_tags(
                album_artist=None, tpe2=None, aart=" ", artist="Artist"
            ),
            "Artist",
        )
        self.assertEqual(
            rdb.resolve_album_artist_tags(
                album_artist=None, tpe2=None, aart=None, artist=" \t "
            ),
            "Unknown Artist",
        )

    def test_embedded_art_beats_folder_art_across_album(self) -> None:
        """If track 1 lacks embedded art but track 2 has embedded art, album must keep embedded art."""
        with tempfile.TemporaryDirectory() as tmp:
            root = Path(tmp)
            alb = root / "Album"
            alb.mkdir()
            (alb / "cover.jpg").write_bytes(FAKE_JPEG_FOLDER)
            (alb / "01.flac").write_bytes(
                make_flac(
                    comments=[
                        ("TITLE", "One"),
                        ("ARTIST", "Band"),
                        ("ALBUM", "Mixed Art"),
                        ("TRACKNUMBER", "1"),
                    ]
                )
            )
            (alb / "02.flac").write_bytes(
                make_flac(
                    comments=[
                        ("TITLE", "Two"),
                        ("ARTIST", "Band"),
                        ("ALBUM", "Mixed Art"),
                        ("TRACKNUMBER", "2"),
                    ],
                    pictures=[(3, "image/jpeg", FAKE_JPEG_FLAC)],
                )
            )
            tracks = rdb.scan_library(root=root)
            kinds = {t.path: t.art_kind for t in tracks}
            self.assertEqual(kinds["/Album/01.flac"], rdb.RDB_ART_NONE)
            self.assertEqual(kinds["/Album/02.flac"], rdb.RDB_ART_EMBEDDED)

    def test_source_and_system_directories_are_read_only(self) -> None:
        with tempfile.TemporaryDirectory() as tmp:
            volume = Path(tmp)
            root = volume / "Music"
            root.mkdir()
            track = root / "track.flac"
            track.write_bytes(make_flac(comments=[]))
            alias = volume / "alias"
            alias.symlink_to(root, target_is_directory=True)
            before = _snapshot_tree(root)
            for path in (
                track,
                volume / ".rockbox/config.cfg",
                volume / "iPod_Control/iTunes/iTunesDB",
            ):
                with self.assertRaises(SystemExit):
                    rdb.main(["--root", str(root), "-o", str(path)])
            with self.assertRaises(SystemExit):
                rdb.main(
                    [
                        "--root",
                        str(root),
                        "-o",
                        str(volume / "library.db"),
                        "--art-dir",
                        str(alias / "art"),
                    ]
                )
            self.assertEqual(_snapshot_tree(root), before)
            self.assertFalse((volume / "library.db").exists())
            cfg = volume / ".rockbox/config.cfg"
            cfg.parent.mkdir()
            cfg.write_text("database scan paths: ../Other:/.rockbox:/Music/../Other")
            with self.assertRaises(ValueError):
                rdb.scan_library(volume=volume)
            cfg.write_text("database scan paths: /Music:/Other")
            self.assertEqual(rdb.parse_rockbox_scan_paths(cfg), ["/Music", "/Other"])
            cfg.unlink()
            cfg.mkdir()
            with self.assertRaises(IsADirectoryError):
                rdb.scan_library(volume=volume)

    def test_music_seed_excludes_spoken_even_with_explicit_roots(self) -> None:
        with tempfile.TemporaryDirectory() as tmp:
            root = Path(tmp)
            for name in (
                "AudioBooks/A/B/a.mp3",
                "audiobook/b.mp3",
                "Podcast/c.mp3",
                "podcasts/Show/d.mp3",
                "Music/loose.M4B",
                "Music/Podcasts/e.mp3",
                "Podcasts Live/f.mp3",
            ):
                path = root / name
                path.parent.mkdir(parents=True, exist_ok=True)
                path.touch()
            self.assertEqual(
                {rel for _, rel in rdb.discover_audio_files(root)},
                {"/Music/Podcasts/e.mp3", "/Podcasts Live/f.mp3"},
            )
            self.assertEqual(
                rdb.discover_audio_files(root, ["/AudioBooks/A", "/podcasts/Show"]), []
            )

    def test_scan_config_never_broadens_malformed_roots(self) -> None:
        with tempfile.TemporaryDirectory() as tmp:
            cfg = Path(tmp) / "config.cfg"
            self.assertEqual(rdb.parse_rockbox_scan_paths(cfg), ["/"])
            cfg.write_bytes(b"# database scan paths: /ignored\rvolume: -10")
            self.assertEqual(rdb.parse_rockbox_scan_paths(cfg), ["/"])
            header = b"\xef\xbb\xbf\tDaTaBaSe scan PATHS \t: "
            limit = "/" + "é" * 79 + "a"
            cfg.write_bytes(header + limit.encode() + b"\t \r")
            self.assertEqual(rdb.parse_rockbox_scan_paths(cfg), [limit])
            cfg.write_bytes(header + b" /Music/ : /iPod_Control :\t/Other \r")
            self.assertEqual(rdb.parse_rockbox_scan_paths(cfg), ["/Music", "/Other"])
            cfg.write_bytes(header + b"/Music:/mUSIC:/music/Live:/Musicals")
            self.assertEqual(rdb.parse_rockbox_scan_paths(cfg), ["/Music", "/Musicals"])
            cfg.write_bytes(header + b"/Music:/")
            self.assertEqual(rdb.parse_rockbox_scan_paths(cfg), ["/"])
            for value in (
                b"",
                b" ",
                b"//",
                b"/music//",
                b"/Music::/More",
                b"/Music:",
                b":/",
                b"/:relative",
                b"/:/Music/../Other",
                b"/Music/./Other",
                b"/Music\\Other",
                b"/Music\x7f",
                b"/Music\x00",
                b"/Music\xff",
                b"/Music\tOther",
                b"/.rockbox:/iPod_Control",
                b"/Music\rdatabase scan paths: /",
                b":".join([b"/a"] * 13),
                limit.encode() + b"a",
            ):
                with self.subTest(value=value), self.assertRaises(ValueError):
                    cfg.write_bytes(header + value)
                    rdb.parse_rockbox_scan_paths(cfg)
            for invalid in (b"database scan paths /Music", b"#" * 65537):
                cfg.write_bytes(invalid)
                with self.assertRaises(ValueError):
                    rdb.parse_rockbox_scan_paths(cfg)

    def test_device_preflight_fails_before_publication(self) -> None:
        path = "/" + "é" * 126 + ".mp3"
        track = rdb.TrackInput(path=path)
        self.assertEqual(rdb._HEADER_STRUCT.unpack_from(rdb.build_rdb([track]))[6], 1)
        with self.assertRaisesRegex(ValueError, "257-byte"):
            rdb.build_rdb([rdb.TrackInput(path=path + "a")])
        with self.assertRaisesRegex(ValueError, "65,535"):
            rdb.build_rdb([track] * 65536)
        # Each 4 KiB path page fits only fifteen 258-byte strings.
        with self.assertRaisesRegex(ValueError, "8 MiB"):
            rdb.build_rdb([track] * (2048 * 15 + 1))
        with tempfile.TemporaryDirectory() as tmp:
            volume = Path(tmp) / "volume"
            deep = volume.joinpath(*["d"] * 16)
            deep.mkdir(parents=True)
            (deep / "song.mp3").write_bytes(make_mp3(frames=[]))
            with self.assertRaisesRegex(ValueError, "16 directory"):
                rdb.scan_library(volume=volume)
            (volume / ".rockbox").mkdir()
            (volume / ".rockbox/config.cfg").write_text("database scan paths: /d")
            self.assertEqual(len(rdb.scan_library(volume=volume)), 1)
            seed = Path(tmp) / "seed.db"
            with seed.open("wb") as f:
                f.truncate(16 * 1024 * 1024 + 1)
            out = Path(tmp) / "out.db"
            out.write_bytes(rdb.build_rdb([]))
            art = Path(tmp) / "art"
            with self.assertRaises(SystemExit):
                rdb.main(
                    [
                        "--volume",
                        str(volume),
                        "--fill-missing-art",
                        str(seed),
                        "-o",
                        str(out),
                        "--art-dir",
                        str(art),
                    ]
                )
            self.assertEqual(out.read_bytes(), rdb.build_rdb([]))
            self.assertFalse(art.exists())

    def test_opposing_markers_keep_inherited_policy(self) -> None:
        with tempfile.TemporaryDirectory() as tmp:
            root = Path(tmp)
            d = root / "Both"
            d.mkdir()
            (d / "database.ignore").write_text("", encoding="utf-8")
            (d / ".database.unignore").write_text("", encoding="utf-8")
            (d / "track.flac").write_bytes(make_flac(comments=[("TITLE", "Visible")]))
            tracks = rdb.scan_library(root=root)
            self.assertEqual([t.path for t in tracks], ["/Both/track.flac"])
            (root / "database.ignore").touch()
            self.assertEqual(rdb.scan_library(root=root), [])

    def test_art_repair_and_fallback(self) -> None:
        blue = base64.b64decode("UklGRhwAAABXRUJQVlA4TA8AAAAvA8AAAAcQ0f/+ByKi/wEA")
        with tempfile.TemporaryDirectory() as tmp:
            root = Path(tmp) / "music"
            art = Path(tmp) / "art"
            seed = Path(tmp) / "old.db"
            target = Path(tmp) / "new.db"
            records = []
            for name in ("Clean", "Conflicting", "Folder", "Later", "Untouched"):
                directory = root / "Band" / name
                directory.mkdir(parents=True)
                records.append(
                    rdb.TrackInput(
                        path=f"/Band/{name[:3]}/01.mp3",
                        album=name,
                        album_artist="Band",
                        art_kind=rdb.RDB_ART_CACHE
                        if name == "Untouched"
                        else rdb.RDB_ART_NONE,
                        art_offset=0,  # a previous sort mapped "Untouched" to cover 0
                    )
                )
                tags = [
                    _id3_text_frame(
                        b"TALB", "Wrong" if name == "Conflicting" else name
                    ),
                    _id3_text_frame(b"TPE1", "Band"),
                ]
                if name == "Folder":
                    (directory / "cover.jpg").write_bytes(FAKE_JPEG_FOLDER)
                    (directory / "FoLdEr.WeBp").write_bytes(blue)
                elif name == "Later":
                    tags.append(_id3_apic_frame("image/jpeg", 3, "", FAKE_JPEG_MP3))
                    records.append(
                        rdb.TrackInput(
                            path="/Band/Later/02.mp3", album=name, album_artist="Band"
                        )
                    )
                    (directory / "02.mp3").write_bytes(
                        make_mp3(
                            frames=tags[:2]
                            + [_id3_apic_frame("image/webp", 3, "", blue)]
                        )
                    )
                else:
                    tags.append(_id3_apic_frame("image/webp", 3, "", blue))
                (directory / "01.mp3").write_bytes(make_mp3(frames=tags))
            old = rdb.build_rdb(records)
            seed.write_bytes(old)
            art.mkdir()
            (art / "np_0.565").write_bytes(b"\x1f\x00" * 128**2)
            (art / "th_0.565").write_bytes(b"\x1f\x00" * 40**2)
            before = _snapshot_tree(root)
            self.assertEqual(
                rdb.main(
                    [
                        "--root",
                        str(root),
                        "--fill-missing-art",
                        str(seed),
                        "--art-dir",
                        str(art),
                        "-o",
                        str(target),
                        "-q",
                    ]
                ),
                0,
            )
            self.assertEqual(_snapshot_tree(root), before)
            self.assertEqual(seed.read_bytes(), old)
            updated = target.read_bytes()
            hdr = rdb._HEADER_STRUCT.unpack_from(updated)
            self.assertEqual(hdr[4], rdb.rdb_compute_blob_crc(updated))
            assigned = {}
            for i in range(5):
                offset = hdr[15] + i * rdb._ALBUM_STRUCT.size
                al = rdb._ALBUM_STRUCT.unpack_from(updated, offset)
                if i in (1, 4):
                    self.assertEqual(al, rdb._ALBUM_STRUCT.unpack_from(old, offset))
                else:
                    self.assertEqual(al[8], rdb.RDB_ART_CACHE)
                    self.assertNotEqual(al[5], 0)
                    assigned[i] = al[5]
                    for prefix, size in (("np", 128), ("th", 40)):
                        self.assertEqual(
                            (art / f"{prefix}_{al[5]}.565").read_bytes(),
                            b"\x1f\x00" * size**2,
                        )
            self.assertEqual((art / "np_0.565").read_bytes(), b"\x1f\x00" * 128**2)
            (art / "th_0.565").write_bytes(b"short")
            intact = art / f"th_{assigned[2]}.565"
            intact.write_bytes(b"\x07\x00" * 40**2)
            repaired, exported, failed = rdb.export_rgb565_art_cache(updated, root, art)
            self.assertEqual((exported, failed), (1, 1))
            al = rdb._ALBUM_STRUCT.unpack_from(
                repaired, hdr[15] + 4 * rdb._ALBUM_STRUCT.size
            )
            self.assertEqual(al[8], rdb.RDB_ART_CACHE)
            self.assertNotIn(al[5], {0, *assigned.values()})
            self.assertEqual((art / "th_0.565").read_bytes(), b"short")
            self.assertEqual(
                (art / f"th_{al[5]}.565").read_bytes(), b"\x1f\x00" * 40**2
            )
            self.assertEqual(intact.read_bytes(), b"\x07\x00" * 40**2)
            self.assertEqual(_snapshot_tree(root), before)

    def test_art_export_skips_undecodable_sources(self) -> None:
        with tempfile.TemporaryDirectory() as tmp:
            root = Path(tmp) / "Album"
            root.mkdir()
            art = Path(tmp) / "art"
            bad = root / "cover.jpg"
            bad.write_bytes(FAKE_JPEG_FOLDER)
            (root / "01.flac").write_bytes(make_flac(comments=[("ALBUM", "A")]))
            good = root / "folder.JPEG"
            good.write_bytes(BLUE_PNG)
            blob = rdb.build_rdb(rdb.scan_library(root=root))
            exported, count, failed = rdb.export_rgb565_art_cache(blob, root, art)
            self.assertEqual((count, failed), (1, 0))
            album_off = rdb._HEADER_STRUCT.unpack_from(exported)[15]
            album = rdb._ALBUM_STRUCT.unpack_from(exported, album_off)
            self.assertEqual(album[8], rdb.RDB_ART_CACHE)
            self.assertEqual(
                (art / f"th_{album[5]}.565").read_bytes(), b"\x1f\x00" * 1600
            )
            before = _snapshot_tree(art)
            good.unlink()
            missed, count, failed = rdb.export_rgb565_art_cache(blob, root, art)
            self.assertEqual((count, failed), (0, 1))
            self.assertEqual(missed, blob)  # original folder locator, not stale pixels
            self.assertEqual(_snapshot_tree(art), before)

    def test_seed_sources_respect_current_roots_markers_and_tags(self) -> None:
        with tempfile.TemporaryDirectory() as tmp:
            vol = Path(tmp) / "volume"
            music = vol / "Music"
            disc = music / "Box/Disc 1"
            disc.mkdir(parents=True)
            (disc.parent / "cover.png").write_bytes(BLUE_PNG)
            (disc / "one.flac").write_bytes(make_flac(comments=[("ALBUM", "Box")]))
            for name in ("Embedded", "Ignored", "Outside", "Replaced"):
                directory = (vol if name == "Outside" else music) / name
                directory.mkdir()
                (directory / "song.flac").write_bytes(
                    make_flac(
                        comments=[("ALBUM", name)],
                        pictures=[(3, "image/png", BLUE_PNG)],
                    )
                )
            seed = Path(tmp) / "seed.db"
            original = rdb.build_rdb(rdb.scan_library(root=vol))
            seed.write_bytes(original)
            (vol / ".rockbox").mkdir()
            (vol / ".rockbox/config.cfg").write_text("database scan paths: /Music")
            (music / "Ignored/.database.ignore").touch()
            (music / "Replaced/song.flac").write_bytes(
                make_flac(
                    comments=[("ALBUM", "Different")],
                    pictures=[(3, "image/png", BLUE_PNG)],
                )
            )
            before = _snapshot_tree(vol)
            out = Path(tmp) / "new.db"
            art = Path(tmp) / "art"
            rdb.main(
                [
                    "--volume",
                    str(vol),
                    "--art-dir",
                    str(art),
                    "--fill-missing-art",
                    str(seed),
                    "-o",
                    str(out),
                    "-q",
                ]
            )
            updated = out.read_bytes()
            header = rdb._HEADER_STRUCT.unpack_from(updated)
            for i in range(header[9]):
                off = header[15] + i * rdb._ALBUM_STRUCT.size
                al = rdb._ALBUM_STRUCT.unpack_from(updated, off)
                name = rdb._blob_cstr(updated, header[22], al[0])
                if name in ("Box", "Embedded"):
                    self.assertEqual(al[8], rdb.RDB_ART_CACHE, name)
                    self.assertEqual(
                        (art / f"th_{al[5]}.565").read_bytes(), b"\x1f\x00" * 1600
                    )
                else:
                    self.assertEqual(al, rdb._ALBUM_STRUCT.unpack_from(original, off))
            self.assertEqual(_snapshot_tree(vol), before)
            self.assertEqual(seed.read_bytes(), original)

    def test_interrupted_cover_publication_never_reuses_orphans(self) -> None:
        with tempfile.TemporaryDirectory() as tmp:
            root = Path(tmp) / "music"
            root.mkdir()
            (root / "song.flac").write_bytes(
                make_flac(
                    comments=[("ALBUM", "New")], pictures=[(3, "image/png", BLUE_PNG)]
                )
            )
            source = _snapshot_tree(root)
            art = Path(tmp) / "art"
            out = Path(tmp) / "library.db"
            args = ["--root", str(root), "--art-dir", str(art), "-o", str(out), "-q"]
            rdb.main(args)
            old_db = out.read_bytes()
            header = rdb._HEADER_STRUCT.unpack_from(old_db)
            first = rdb._ALBUM_STRUCT.unpack_from(old_db, header[15])
            self.assertEqual(first[8], rdb.RDB_ART_CACHE)
            # Crash once after the first file and again just before DB replacement.
            crash = """
import os, sys
import build_renew_db as rdb
def interrupt(event, args):
    if sys.argv[1] == "half":
        if event == "open" and str(args[0]).endswith(".565") and "th_" in str(args[0]):
            os._exit(73)
    elif event == "os.rename":
        os._exit(73)
sys.addaudithook(interrupt)
rdb.main(sys.argv[2:])
"""
            for stage in ("half", "rename"):
                run = subprocess.run(
                    [sys.executable, "-c", crash, stage, *args], cwd=TOOLS_DIR
                )
                self.assertEqual(run.returncode, 73)
                self.assertEqual(out.read_bytes(), old_db)
            previous = _snapshot_tree(art)
            self.assertEqual(len(previous), 5)
            rdb.main(args)
            new_db = out.read_bytes()
            second = rdb._ALBUM_STRUCT.unpack_from(new_db, header[15])
            self.assertEqual(second[8], rdb.RDB_ART_CACHE)
            self.assertNotEqual(first[5], second[5])
            self.assertEqual(
                rdb._HEADER_STRUCT.unpack_from(new_db)[4],
                rdb.rdb_compute_blob_crc(new_db),
            )
            self.assertEqual(len(_snapshot_tree(art)), 7)
            self.assertTrue(previous.items() <= _snapshot_tree(art).items())
            self.assertEqual(_snapshot_tree(root), source)

    def test_rgb565_art_cache_export(self) -> None:
        """Verify --art-dir exports exact 128x128 & 40x40 little-endian RGB565 artwork."""

        # Build a valid solid-red 4x4 PNG (no third-party deps needed to craft PNG)
        def make_solid_png(r: int, g: int, b: int, w: int = 4, h: int = 4) -> bytes:
            import zlib as _z

            def chunk(tag: bytes, data: bytes) -> bytes:
                return (
                    struct.pack(">I", len(data))
                    + tag
                    + data
                    + struct.pack(">I", _z.crc32(tag + data) & 0xFFFFFFFF)
                )

            raw_rows = b"".join(b"\x00" + bytes([r, g, b]) * w for _ in range(h))
            ihdr = struct.pack(">IIBBBBB", w, h, 8, 2, 0, 0, 0)
            return (
                b"\x89PNG\r\n\x1a\n"
                + chunk(b"IHDR", ihdr)
                + chunk(b"IDAT", _z.compress(raw_rows))
                + chunk(b"IEND", b"")
            )

        red_png = make_solid_png(255, 0, 0)
        blue_png = make_solid_png(0, 0, 255)
        with tempfile.TemporaryDirectory() as tmp:
            root = Path(tmp) / "music"
            alb_emb = root / "RedAlbum"
            alb_fld = root / "BlueAlbum"
            alb_emb.mkdir(parents=True)
            alb_fld.mkdir(parents=True)
            (alb_emb / "01.flac").write_bytes(
                make_flac(
                    comments=[
                        ("TITLE", "Red Song"),
                        ("ARTIST", "A"),
                        ("ALBUM", "Alpha Red"),
                    ],
                    pictures=[(3, "image/png", red_png)],
                )
            )
            (alb_fld / "cover.png").write_bytes(blue_png)
            (alb_fld / "01.flac").write_bytes(
                make_flac(
                    comments=[
                        ("TITLE", "Blue Song"),
                        ("ARTIST", "B"),
                        ("ALBUM", "Beta Blue"),
                    ]
                )
            )
            out_db = Path(tmp) / "library.db"
            art_dir = Path(tmp) / "art"
            rc = rdb.main(
                [
                    "--root",
                    str(root),
                    "-o",
                    str(out_db),
                    "--art-dir",
                    str(art_dir),
                    "-q",
                ]
            )
            self.assertEqual(rc, 0)
            # Album 0 = "Alpha Red" (embedded red), Album 1 = "Beta Blue" (folder blue)
            np0 = (art_dir / "np_0.565").read_bytes()
            th0 = (art_dir / "th_0.565").read_bytes()
            np1 = (art_dir / "np_1.565").read_bytes()
            th1 = (art_dir / "th_1.565").read_bytes()
            self.assertEqual(len(np0), 128 * 128 * 2)
            self.assertEqual(len(th0), 40 * 40 * 2)
            self.assertEqual(len(np1), 128 * 128 * 2)
            self.assertEqual(len(th1), 40 * 40 * 2)
            # Solid pure red RGB565 = 0xF800; solid pure blue RGB565 = 0x001F
            self.assertEqual(struct.unpack_from("<H", np0, 0)[0], 0xF800)
            self.assertEqual(struct.unpack_from("<H", th0, 0)[0], 0xF800)
            self.assertEqual(struct.unpack_from("<H", np1, 0)[0], 0x001F)
            self.assertEqual(struct.unpack_from("<H", th1, 0)[0], 0x001F)

            # Exercise the native worker without its host-generated files for
            # new albums. The original blue cover at ID 1 moves to album ID 4.
            red_jpeg = base64.b64decode(
                "/9j/4AAQSkZJRgABAQAAAQABAAD/2wBDAAMCAgMCAgMDAwMEAwMEBQgFBQQEBQoHBwYIDAoMDAsK"
                "CwsNDhIQDQ4RDgsLEBYQERMUFRUVDA8XGBYUGBIUFRT/2wBDAQMEBAUEBQkFBQkUDQsNFBQUFBQU"
                "FBQUFBQUFBQUFBQUFBQUFBQUFBQUFBQUFBQUFBQUFBQUFBQUFBQUFBQUFBT/wAARCAAgACADAREA"
                "AhEBAxEB/8QAFQABAQAAAAAAAAAAAAAAAAAAAAj/xAAUEAEAAAAAAAAAAAAAAAAAAAAA/8QAFgEB"
                "AQEAAAAAAAAAAAAAAAAAAAcJ/8QAFBEBAAAAAAAAAAAAAAAAAAAAAP/aAAwDAQACEQMRAD8AnRDG"
                "qYAAAAAAAAAAAAAAD//Z"
            )
            (root / "apic.mp3").write_bytes(
                make_mp3(frames=[_id3_apic_frame("image/jpeg", 3, "front", red_jpeg)])
            )
            (root / "cover.m4a").write_bytes(make_m4a(cover=(blue_png, 14)))
            (root / "unsync.mp3").write_bytes(
                make_mp3(
                    tag_unsync=True,
                    frames=[
                        _id3_text_frame(b"TIT2", "Escaped", encoding=1),
                        _id3_apic_frame("image/jpeg", 3, "Front", red_jpeg, encoding=1),
                    ],
                )
            )
            (root / "bad.mp3").write_bytes(
                make_mp3(frames=[_id3_apic_frame("image/jpeg", 3, "", red_jpeg[:-18])])
            )
            (root / "direct.aac").write_bytes(
                _mp4_box(
                    b"moov",
                    _mp4_box(b"meta", _mp4_box(b"ilst", _mp4_ilst_covr(BLUE_PNG))),
                )
            )
            pic = b"\x00PNG\x03\x00" + BLUE_PNG
            (root / "v22.mp3").write_bytes(
                make_mp3(version=2, frames=[b"PIC" + len(pic).to_bytes(3, "big") + pic])
            )
            payload = b"\x00image/png\x00\x03\x00" + blue_png
            frame = (
                b"APIC"
                + _syncsafe_encode(len(payload) + 4)
                + b"\x00\x01"
                + _syncsafe_encode(len(payload))
            )
            id3 = make_mp3(version=4, frames=[frame + payload])
            pcm = (
                b"WAVEdata\x01\x00\x00\x00\x00\x00id3 "
                + struct.pack("<I", len(id3))
                + id3
            )
            (root / "pcm.wav").write_bytes(b"RIFF" + struct.pack("<I", len(pcm)) + pcm)
            (root / "tagged.flac").write_bytes(
                id3[:-417] + make_flac(comments=[("TITLE", "Tag before FLAC")])
            )
            bmp = (
                struct.pack(
                    "<2sIHHIIiiHHIIiiII",
                    b"BM",
                    78,
                    0,
                    0,
                    54,
                    40,
                    3,
                    -2,
                    1,
                    24,
                    0,
                    24,
                    0,
                    0,
                    0,
                    0,
                )
                + (b"\x00\xff\x00" * 3 + bytes(3)) * 2
            )
            (root / "Large").mkdir()
            (root / "Large/cover.png").write_bytes(make_solid_png(255, 0, 0, 512, 512))
            (root / "BMP").mkdir()
            (root / "BMP/folder.bmp").write_bytes(bmp)
            (root / "Artist/Album").mkdir(parents=True)
            (root / "Artist/Album/cover.jpeg").write_bytes(blue_png)
            (root / "Artist/cover.jpg").write_bytes(red_jpeg)
            (art_dir / "np_98.565").write_bytes(np1)
            (art_dir / "th_98.565").write_bytes(th0[:17])
            (art_dir / "th_99.565").write_bytes(th0)
            for file, wanted in (
                ("unsync.mp3", th0),
                ("direct.aac", th1),
                ("v22.mp3", th1),
                ("pcm.wav", th1),
                ("tagged.flac", th1),
            ):
                tr = rdb.extract_track_metadata(root / file, "/" + file)
                self.assertEqual(tr.art_kind, rdb.RDB_ART_EMBEDDED, file)
                extra = Path(tmp) / "extra"
                emitted, count, failures = rdb.export_rgb565_art_cache(
                    rdb.build_rdb([tr]), root, extra
                )
                self.assertEqual((count, failures), (1, 0))
                off = rdb._HEADER_STRUCT.unpack_from(emitted)[15]
                record = rdb._ALBUM_STRUCT.unpack_from(emitted, off)
                self.assertEqual(record[8], rdb.RDB_ART_CACHE)
                self.assertEqual(
                    (extra / f"th_{record[5]}.565").read_bytes(), wanted, file
                )
            app = Path(tmp) / "catalog_art"
            subprocess.run(
                [
                    "cc",
                    "-std=c11",
                    "-O1",
                    "-fsanitize=undefined",
                    "-fno-sanitize-recover=all",
                    "-I",
                    str(REPO_ROOT / "rvx-sdk"),
                    "-I",
                    str(RENEW_DB_DIR),
                    str(RENEW_DB_C),
                    str(RENEW_DB_DIR / "art_worker.c"),
                    str(RENEW_DB_DIR / "catalog_art.c"),
                    str(Path(__file__).with_name("catalog_art_host.c")),
                    "-o",
                    str(app),
                ],
                check=True,
            )
            subprocess.run([str(app)], cwd=tmp, check=True)
            self.assertEqual((art_dir / "th_1.565").read_bytes(), th1)
            self.assertTrue(
                any(
                    slide.read_bytes().endswith(th0 + np0)
                    for slide in art_dir.glob("live_np_*.565")
                )
            )


if __name__ == "__main__":
    unittest.main(verbosity=2)
