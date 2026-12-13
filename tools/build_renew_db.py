#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-only
"""Build RenewOS flat binary music databases (RDB1) from a music tree.

Read-only scanner supporting Rockbox config/marker conventions, FLAC, MP3
(ID3v2.3 / ID3v2.4, syncsafe & unsync-safe), M4A/MP4/ALAC, and folder artwork
fallback. Zero third-party dependencies (Python 3.11 stdlib only).
"""

from __future__ import annotations

import argparse
import io
import os
import re
import struct
import subprocess
import sys
import tempfile
import unicodedata
import zlib
from array import array
from bisect import bisect_left
from dataclasses import dataclass
from pathlib import Path
from typing import BinaryIO, Callable, Iterator, Sequence

# --- RDB1 binary constants (must match renewos/lib/renew_db.h) ---

RDB_MAGIC = 0x31424452  # "RDB1" little-endian
RDB_VERSION = 1
RDB_INVALID_ID = 0xFFFFFFFF

RDB_ART_NONE = 0
RDB_ART_FOLDER = 1
RDB_ART_EMBEDDED = 2
RDB_ART_CACHE = 3

RDB_CODEC_UNKNOWN = 0
RDB_CODEC_MP3 = 1
RDB_CODEC_AAC = 2
RDB_CODEC_ALAC = 3
RDB_CODEC_FLAC = 4
RDB_CODEC_WAV = 5
RDB_CODEC_AIFF = 6
RDB_CODEC_OGG = 7
RDB_CODEC_OPUS = 8

RDB_TRACK_FLAG_LOSSLESS = 1 << 0
RDB_TRACK_FLAG_COMPILATION = 1 << 1

RDB_ALBUM_FLAG_COMPILATION = 1 << 0

_HEADER_STRUCT = struct.Struct("<23I")
_TRACK_STRUCT = struct.Struct("<12I4H4B")
_ALBUM_ARTIST_STRUCT = struct.Struct("<4I")
_ARTIST_STRUCT = struct.Struct("<3I")
_ALBUM_STRUCT = struct.Struct("<7IHBB")
_GENRE_STRUCT = struct.Struct("<3I")
_U32_STRUCT = struct.Struct("<I")

assert _HEADER_STRUCT.size == 92
assert _TRACK_STRUCT.size == 60
assert _ALBUM_ARTIST_STRUCT.size == 16
assert _ARTIST_STRUCT.size == 12
assert _ALBUM_STRUCT.size == 32
assert _GENRE_STRUCT.size == 12

# --- Discovery constants ---

ALWAYS_SKIP_DIRS: frozenset[str] = frozenset(
    {
        ".rockbox",
        "ipod_control",
        "reprise",
        "revola",
        "system volume information",
        ".spotlight-v100",
        ".trashes",
        ".fseventsd",
    }
)

IGNORE_MARKERS: frozenset[str] = frozenset(
    {
        "database.ignore",
        ".database.ignore",
    }
)

UNIGNORE_MARKERS: frozenset[str] = frozenset(
    {
        ".database.unignore",
        "database.unignore",
    }
)

FOLDER_ART_NAMES: tuple[str, ...] = (
    "cover.jpg",
    "folder.jpg",
    "front.jpg",
    "album.jpg",
    "cover.png",
    "folder.png",
    "front.png",
    "cover.jpeg",
    "folder.jpeg",
    "albumart.jpg",
    "cover.bmp",
    "folder.bmp",
    "album.png",
    "front.jpeg",
    "album.jpeg",
    "front.bmp",
    "album.bmp",
    "cover.webp",
    "folder.webp",
    "front.webp",
    "album.webp",
)

_MAX_ART_BYTES = 16 * 1024 * 1024

SUPPORTED_EXTENSIONS: frozenset[str] = frozenset(
    {
        ".flac",
        ".mp3",
        ".m4a",
        ".mp4",
        ".m4b",
        ".aac",
        ".wav",
        ".aiff",
        ".aif",
        ".ogg",
        ".opus",
    }
)

_JPEG_MAGIC = b"\xff\xd8\xff"
_PNG_MAGIC = b"\x89PNG\r\n\x1a\n"
_YEAR_RE = re.compile(r"(?<!\d)(\d{4})(?!\d)")

# Standard ID3v1 genre list (0..147)
_ID3V1_GENRES: tuple[str, ...] = (
    "Blues",
    "Classic Rock",
    "Country",
    "Dance",
    "Disco",
    "Funk",
    "Grunge",
    "Hip-Hop",
    "Jazz",
    "Metal",
    "New Age",
    "Oldies",
    "Other",
    "Pop",
    "R&B",
    "Rap",
    "Reggae",
    "Rock",
    "Techno",
    "Industrial",
    "Alternative",
    "Ska",
    "Death Metal",
    "Pranks",
    "Soundtrack",
    "Euro-Techno",
    "Ambient",
    "Trip-Hop",
    "Vocal",
    "Jazz+Funk",
    "Fusion",
    "Trance",
    "Classical",
    "Instrumental",
    "Acid",
    "House",
    "Game",
    "Sound Clip",
    "Gospel",
    "Noise",
    "AlternRock",
    "Bass",
    "Soul",
    "Punk",
    "Space",
    "Meditative",
    "Instrumental Pop",
    "Instrumental Rock",
    "Ethnic",
    "Gothic",
    "Darkwave",
    "Techno-Industrial",
    "Electronic",
    "Pop-Folk",
    "Eurodance",
    "Dream",
    "Southern Rock",
    "Comedy",
    "Cult",
    "Gangsta",
    "Top 40",
    "Christian Rap",
    "Pop/Funk",
    "Jungle",
    "Native American",
    "Cabaret",
    "New Wave",
    "Psychedelic",
    "Rave",
    "Showtunes",
    "Trailer",
    "Lo-Fi",
    "Tribal",
    "Acid Punk",
    "Acid Jazz",
    "Polka",
    "Retro",
    "Musical",
    "Rock & Roll",
    "Hard Rock",
    "Folk",
    "Folk-Rock",
    "National Folk",
    "Swing",
    "Fast Fusion",
    "Bebop",
    "Latin",
    "Revival",
    "Celtic",
    "Bluegrass",
    "Avantgarde",
    "Gothic Rock",
    "Progressive Rock",
    "Psychedelic Rock",
    "Symphonic Rock",
    "Slow Rock",
    "Big Band",
    "Chorus",
    "Easy Listening",
    "Acoustic",
    "Humour",
    "Speech",
    "Chanson",
    "Opera",
    "Chamber Music",
    "Sonata",
    "Symphony",
    "Booty Bass",
    "Primus",
    "Porn Groove",
    "Satire",
    "Slow Jam",
    "Club",
    "Tango",
    "Samba",
    "Folklore",
    "Ballad",
    "Power Ballad",
    "Rhythmic Soul",
    "Freestyle",
    "Duet",
    "Punk Rock",
    "Drum Solo",
    "A Cappella",
    "Euro-House",
    "Dance Hall",
    "Goa",
    "Drum & Bass",
    "Club-House",
    "Hardcore",
    "Terror",
    "Indie",
    "BritPop",
    "Negerpunk",
    "Polsk Punk",
    "Beat",
    "Christian Gangsta Rap",
    "Heavy Metal",
    "Black Metal",
    "Crossover",
    "Contemporary Christian",
    "Christian Rock",
    "Merengue",
    "Salsa",
    "Thrash Metal",
    "Anime",
    "JPop",
    "Synthpop",
)


# --- Data structures ---


@dataclass
class TrackInput:
    path: str
    title: str = ""
    artist: str = ""
    album_artist: str = ""
    album: str = ""
    genre: str = ""
    duration_ms: int = 0
    sample_rate: int = 0
    disc_number: int = 0
    track_number: int = 0
    year: int = 0
    bitrate_kbps: int = 0
    bit_depth: int = 0
    codec: int = RDB_CODEC_UNKNOWN
    flags: int = 0
    art_kind: int = RDB_ART_NONE
    art_path: str = ""
    art_offset: int = 0
    art_length: int = 0


# --- Unicode case folding & comparison (exact match to renew_db.c) ---


def fold_codepoint(cp: int) -> int:
    if 0x41 <= cp <= 0x5A:
        return cp + 32
    if cp < 0x80:
        return cp
    if (0x00C0 <= cp <= 0x00D6) or (0x00D8 <= cp <= 0x00DE):
        return cp + 32
    if (0x0100 <= cp <= 0x012E) or (0x0132 <= cp <= 0x0136) or (0x014A <= cp <= 0x0176):
        return (cp + 1) if (cp & 1) == 0 else cp
    if (0x0139 <= cp <= 0x0147) or (0x0179 <= cp <= 0x017D):
        return (cp + 1) if (cp & 1) == 1 else cp
    if cp == 0x0178:
        return 0x00FF
    if (0x0391 <= cp <= 0x03A1) or (0x03A3 <= cp <= 0x03AB):
        return cp + 32
    if 0x0410 <= cp <= 0x042F:
        return cp + 32
    if cp == 0x0401:
        return 0x0451
    return cp


def fold_str(s: str) -> tuple[int, ...]:
    return tuple(fold_codepoint(ord(ch)) for ch in s)


def strcasecmp_utf8(a: str | None, b: str | None) -> int:
    fa = fold_str(a or "")
    fb = fold_str(b or "")
    if fa < fb:
        return -1
    if fa > fb:
        return 1
    return 0


def _is_blank(s: str | None) -> bool:
    if not s:
        return True
    for ch in s:
        if ch not in (" ", "\t", "\r", "\n"):
            return False
    return True


def _clean_tag_str(s: str | None) -> str:
    if not s:
        return ""
    # Strip embedded NULs and surrounding whitespace
    s = s.replace("\x00", "").strip()
    return s


def _path_basename(path: str) -> str:
    if _is_blank(path):
        return "Untitled"
    idx = max(path.rfind("/"), path.rfind("\\"))
    base = path[idx + 1 :] if idx >= 0 else path
    return path if _is_blank(base) else base


def resolve_album_artist(album_artist: str | None, artist: str | None) -> str:
    if not _is_blank(album_artist):
        assert album_artist is not None
        return album_artist
    if not _is_blank(artist):
        assert artist is not None
        return artist
    return "Unknown Artist"


def resolve_album_artist_tags(
    album_artist: str | None = None,
    tpe2: str | None = None,
    aart: str | None = None,
    artist: str | None = None,
) -> str:
    """Rockbox-compatible Album Artist precedence:
    ALBUMARTIST / ALBUM ARTIST -> TPE2 -> aART -> ARTIST -> Unknown Artist.
    """
    for candidate in (album_artist, tpe2, aart, artist):
        if not _is_blank(candidate):
            assert candidate is not None
            return candidate
    return "Unknown Artist"


# --- Parsing helpers ---


def _parse_int_pair(raw: str | None) -> int:
    if not raw:
        return 0
    part = raw.strip().split("/", 1)[0].strip()
    if not part:
        return 0
    m = re.match(r"^(\d+)", part)
    if not m:
        return 0
    val = int(m.group(1))
    return min(max(val, 0), 0xFFFF)


def _parse_year(raw: str | None) -> int:
    if not raw:
        return 0
    m = _YEAR_RE.search(raw)
    if not m:
        return 0
    val = int(m.group(1))
    return min(max(val, 0), 0xFFFF)


def _parse_bool_tag(raw: str | None) -> bool:
    if not raw:
        return False
    v = raw.strip().lower()
    return v in ("1", "true", "yes")


def _parse_id3_genre(raw: str) -> str:
    s = _clean_tag_str(raw)
    if not s:
        return ""
    # Handle "(17)", "(17)Rock", "17"
    m = re.match(r"^\((\d+)\)(.*)$", s)
    if m:
        idx = int(m.group(1))
        tail = m.group(2).strip()
        if tail:
            return tail
        if 0 <= idx < len(_ID3V1_GENRES):
            return _ID3V1_GENRES[idx]
        return s
    if s.isdigit():
        idx = int(s)
        if 0 <= idx < len(_ID3V1_GENRES):
            return _ID3V1_GENRES[idx]
    return s


def _is_supported_image(mime: str, magic: bytes) -> bool:
    ml = mime.strip().lower()
    if ml == "-->":
        return False
    if magic.startswith((_JPEG_MAGIC, _PNG_MAGIC, b"BM")) or (
        magic.startswith(b"RIFF") and ml == "image/webp"
    ):
        return True
    if ml in ("image/jpeg", "image/jpg", "image/png", "jpg", "jpeg", "png"):
        return True
    return False


def _clamp_u32(v: int) -> int:
    return 0 if v < 0 else (0xFFFFFFFF if v > 0xFFFFFFFF else v)


def _clamp_u16(v: int) -> int:
    return 0 if v < 0 else (0xFFFF if v > 0xFFFF else v)


def _clamp_u8(v: int) -> int:
    return 0 if v < 0 else (0xFF if v > 0xFF else v)


# --- FLAC parser ---


def parse_flac(path: Path, rel_path: str = "") -> TrackInput:
    tr = TrackInput(
        path=rel_path,
        codec=RDB_CODEC_FLAC,
        flags=RDB_TRACK_FLAG_LOSSLESS,
    )
    try:
        file_size = path.stat().st_size
        with path.open("rb") as f:
            pos = 0
            head = f.read(10)
            if len(head) < 4:
                return tr
            # Skip optional prepended ID3v2 header
            if head[:3] == b"ID3" and len(head) == 10:
                b0, b1, b2, b3 = head[6], head[7], head[8], head[9]
                if (b0 | b1 | b2 | b3) < 0x80:
                    id3_size = (b0 << 21) | (b1 << 14) | (b2 << 7) | b3
                    pos = 10 + id3_size
                    if head[5] & 0x10:
                        pos += 10
                    if pos + 4 > file_size:
                        return tr
                    f.seek(pos)
                    magic = f.read(4)
                else:
                    return tr
            else:
                magic = head[:4]
                f.seek(4)
            if magic != b"fLaC":
                return tr
            pos += 4

            album_artist_tag = ""
            date_tag = ""
            year_tag = ""
            best_art_prio = -1  # 2 = front cover (type 3), 1 = other valid image

            while pos + 4 <= file_size:
                f.seek(pos)
                bh = f.read(4)
                if len(bh) < 4:
                    break
                is_last = (bh[0] & 0x80) != 0
                block_type = bh[0] & 0x7F
                block_len = (bh[1] << 16) | (bh[2] << 8) | bh[3]
                payload_off = pos + 4
                next_pos = payload_off + block_len
                if next_pos > file_size:
                    break

                if block_type == 0 and block_len >= 34:
                    # STREAMINFO
                    si = f.read(34)
                    if len(si) == 34:
                        packed = struct.unpack(">Q", si[10:18])[0]
                        sample_rate = (packed >> 44) & 0xFFFFF
                        bit_depth = ((packed >> 36) & 0x1F) + 1
                        total_samples = packed & 0xFFFFFFFFF
                        tr.sample_rate = sample_rate
                        tr.bit_depth = bit_depth
                        if sample_rate > 0 and total_samples > 0:
                            tr.duration_ms = _clamp_u32(
                                (total_samples * 1000) // sample_rate
                            )

                elif block_type == 4 and block_len >= 8:
                    # VORBIS_COMMENT (little-endian)
                    # Cap comment block read at 4 MiB for safety on malformed files
                    if block_len <= 4 * 1024 * 1024:
                        vc = f.read(block_len)
                        cur = 0
                        if cur + 4 <= len(vc):
                            vendor_len = struct.unpack_from("<I", vc, cur)[0]
                            cur += 4 + vendor_len
                        if cur + 4 <= len(vc):
                            count = struct.unpack_from("<I", vc, cur)[0]
                            cur += 4
                            for _ in range(count):
                                if cur + 4 > len(vc):
                                    break
                                clen = struct.unpack_from("<I", vc, cur)[0]
                                cur += 4
                                if cur + clen > len(vc):
                                    break
                                entry = vc[cur : cur + clen].decode(
                                    "utf-8", errors="replace"
                                )
                                cur += clen
                                k, sep, v = entry.partition("=")
                                if not sep:
                                    continue
                                key = k.strip().upper()
                                val = _clean_tag_str(v)
                                if not val:
                                    continue
                                if key == "TITLE" and not tr.title:
                                    tr.title = val
                                elif key == "ARTIST" and not tr.artist:
                                    tr.artist = val
                                elif (
                                    key in ("ALBUMARTIST", "ALBUM ARTIST")
                                    and not album_artist_tag
                                ):
                                    album_artist_tag = val
                                elif key == "ALBUM" and not tr.album:
                                    tr.album = val
                                elif key == "GENRE" and not tr.genre:
                                    tr.genre = val
                                elif (
                                    key in ("TRACKNUMBER", "TRACK")
                                    and tr.track_number == 0
                                ):
                                    tr.track_number = _parse_int_pair(val)
                                elif (
                                    key in ("DISCNUMBER", "DISC")
                                    and tr.disc_number == 0
                                ):
                                    tr.disc_number = _parse_int_pair(val)
                                elif key == "DATE" and not date_tag:
                                    date_tag = val
                                elif key == "YEAR" and not year_tag:
                                    year_tag = val
                                elif key == "COMPILATION" and _parse_bool_tag(val):
                                    tr.flags |= RDB_TRACK_FLAG_COMPILATION

                elif block_type == 6 and block_len >= 32:
                    # PICTURE metadata block — parse header without reading image payload
                    try:
                        hdr4 = f.read(8)
                        if len(hdr4) == 8:
                            pic_type, mime_len = struct.unpack(">II", hdr4)
                            if mime_len <= block_len - 32:
                                mime = f.read(mime_len).decode(
                                    "latin-1", errors="replace"
                                )
                                dlen_b = f.read(4)
                                if len(dlen_b) == 4:
                                    desc_len = struct.unpack(">I", dlen_b)[0]
                                    after_desc_rel = 8 + mime_len + 4 + desc_len
                                    if after_desc_rel + 20 <= block_len:
                                        f.seek(payload_off + after_desc_rel + 16)
                                        img_len_b = f.read(4)
                                        if len(img_len_b) == 4:
                                            img_len = struct.unpack(">I", img_len_b)[0]
                                            img_rel = after_desc_rel + 20
                                            if (
                                                img_len > 0
                                                and img_rel + img_len <= block_len
                                            ):
                                                img_file_off = payload_off + img_rel
                                                magic_peek = f.read(min(8, img_len))
                                                if _is_supported_image(
                                                    mime, magic_peek
                                                ):
                                                    prio = 2 if pic_type == 3 else 1
                                                    if prio > best_art_prio:
                                                        best_art_prio = prio
                                                        tr.art_kind = RDB_ART_EMBEDDED
                                                        tr.art_path = rel_path
                                                        tr.art_offset = _clamp_u32(
                                                            img_file_off
                                                        )
                                                        tr.art_length = _clamp_u32(
                                                            img_len
                                                        )
                    except OSError:
                        pass

                pos = next_pos
                if is_last:
                    break

            tr.album_artist = resolve_album_artist_tags(
                album_artist=album_artist_tag, artist=tr.artist
            )
            tr.year = _parse_year(date_tag) or _parse_year(year_tag)
            if head.startswith(b"ID3") and tr.art_kind == RDB_ART_NONE:
                tags = parse_mp3(path, rel_path, id3_length=id3_size + 10)
                tr.art_kind, tr.art_path = tags.art_kind, tags.art_path
                tr.art_offset, tr.art_length = tags.art_offset, tags.art_length
            if tr.duration_ms > 0 and file_size > 0:
                tr.bitrate_kbps = _clamp_u16((file_size * 8) // tr.duration_ms)
    except OSError:
        pass
    return tr


# --- MP3 / ID3v2.3 & ID3v2.4 parser ---

# MPEG bitrate tables: [mpeg_ver_idx (0=v1, 1=v2/2.5)][layer_idx (1=L3, 2=L2, 3=L1)][idx]
_MPEG_BITRATES = {
    (1, 3): (0, 32, 64, 96, 128, 160, 192, 224, 256, 288, 320, 352, 384, 416, 448, 0),
    (1, 2): (0, 32, 48, 56, 64, 80, 96, 112, 128, 160, 192, 224, 256, 320, 384, 0),
    (1, 1): (0, 32, 40, 48, 56, 64, 80, 96, 112, 128, 160, 192, 224, 256, 320, 0),
    (2, 3): (0, 32, 48, 56, 64, 80, 96, 112, 128, 144, 160, 176, 192, 224, 256, 0),
    (2, 2): (0, 8, 16, 24, 32, 40, 48, 56, 64, 80, 96, 112, 128, 144, 160, 0),
    (2, 1): (0, 8, 16, 24, 32, 40, 48, 56, 64, 80, 96, 112, 128, 144, 160, 0),
}

# Sample rate table by version_bits (0=v2.5, 2=v2, 3=v1)
_MPEG_SAMPLE_RATES = {
    3: (44100, 48000, 32000),
    2: (22050, 24000, 16000),
    0: (11025, 12000, 8000),
}


def _syncsafe_to_int(b: bytes) -> int | None:
    if len(b) != 4:
        return None
    if (b[0] | b[1] | b[2] | b[3]) & 0x80:
        return None
    return (b[0] << 21) | (b[1] << 14) | (b[2] << 7) | b[3]


def _deunsync_with_offsets(
    raw: bytes, base_off: int
) -> tuple[bytes, Callable[[int], int]]:
    """Map logical ID3 offsets back to disk without storing an int per image byte."""
    escapes = array("I")
    start = 0
    while (pos := raw.find(b"\xff\x00", start)) >= 0:
        escapes.append(pos - len(escapes))
        start = pos + 2

    def on_disk(pos: int) -> int:
        return base_off + pos + bisect_left(escapes, pos)

    return raw.replace(b"\xff\x00", b"\xff"), on_disk


def _decode_id3_text(encoding: int, data: bytes) -> str:
    if not data:
        return ""
    if encoding == 0:
        part = data.split(b"\x00", 1)[0]
        return _clean_tag_str(part.decode("latin-1", errors="replace"))
    if encoding == 3:
        part = data.split(b"\x00", 1)[0]
        return _clean_tag_str(part.decode("utf-8", errors="replace"))
    if encoding in (1, 2):
        # Find 2-byte aligned NUL terminator
        end = len(data)
        for i in range(0, len(data) - 1, 2):
            if data[i] == 0 and data[i + 1] == 0:
                end = i
                break
        chunk = data[:end]
        if len(chunk) & 1:
            chunk = chunk[:-1]
        if not chunk:
            return ""
        if encoding == 1:
            if chunk.startswith(b"\xff\xfe"):
                return _clean_tag_str(chunk[2:].decode("utf-16-le", errors="replace"))
            if chunk.startswith(b"\xfe\xff"):
                return _clean_tag_str(chunk[2:].decode("utf-16-be", errors="replace"))
            return _clean_tag_str(chunk.decode("utf-16-le", errors="replace"))
        return _clean_tag_str(chunk.decode("utf-16-be", errors="replace"))
    return _clean_tag_str(data.decode("latin-1", errors="replace"))


def _split_id3_encoded_nul(
    encoding: int, data: bytes, start: int = 0
) -> tuple[str, int]:
    """Split a NUL-terminated ID3 string starting at `start`; returns (decoded, next_offset)."""
    n = len(data)
    if encoding in (0, 3):
        nul = data.find(b"\x00", start)
        if nul < 0:
            raw = data[start:]
            next_pos = n
        else:
            raw = data[start:nul]
            next_pos = nul + 1
        codec = "utf-8" if encoding == 3 else "latin-1"
        return _clean_tag_str(raw.decode(codec, errors="replace")), next_pos
    if encoding in (1, 2):
        i = start
        end = n
        next_pos = n
        while i + 1 < n:
            if data[i] == 0 and data[i + 1] == 0:
                end = i
                next_pos = i + 2
                break
            i += 2
        raw = data[start:end]
        return _decode_id3_text(encoding, raw), next_pos
    return "", n


def _find_id3_encoded_nul_end(encoding: int, data: bytes, start: int = 0) -> int | None:
    """Return offset immediately after NUL terminator, or None if not found in `data`."""
    n = len(data)
    if encoding in (0, 3):
        nul = data.find(b"\x00", start)
        return (nul + 1) if nul >= 0 else None
    if encoding in (1, 2):
        i = start
        while i + 1 < n:
            if data[i] == 0 and data[i + 1] == 0:
                return i + 2
            i += 2
        return None
    return None


def _is_valid_id3_frame_id(fid: bytes) -> bool:
    if len(fid) != 4:
        return False
    return all((0x41 <= b <= 0x5A) or (0x30 <= b <= 0x39) for b in fid)


def _probe_mpeg_audio(
    f: BinaryIO, start_off: int, file_size: int
) -> tuple[int, int, int]:
    """Probe first valid MPEG audio frame -> (sample_rate, bitrate_kbps, duration_ms)."""
    if start_off >= file_size:
        return 0, 0, 0
    f.seek(start_off)
    buf = f.read(min(65536, file_size - start_off))
    n = len(buf)
    has_id3v1 = False
    if file_size >= start_off + 128:
        f.seek(file_size - 128)
        has_id3v1 = f.read(3) == b"TAG"

    for i in range(n - 4):
        if buf[i] != 0xFF or (buf[i + 1] & 0xE0) != 0xE0:
            continue
        b1, b2, b3 = buf[i + 1], buf[i + 2], buf[i + 3]
        ver_bits = (b1 >> 3) & 0x03
        layer_bits = (b1 >> 1) & 0x03
        br_idx = (b2 >> 4) & 0x0F
        sr_idx = (b2 >> 2) & 0x03
        padding = (b2 >> 1) & 0x01
        channel_mode = (b3 >> 6) & 0x03

        if ver_bits == 1 or layer_bits == 0 or br_idx in (0, 15) or sr_idx == 3:
            continue
        sr_table = _MPEG_SAMPLE_RATES.get(ver_bits)
        if not sr_table:
            continue
        sample_rate = sr_table[sr_idx]
        ver_key = 1 if ver_bits == 3 else 2
        br_table = _MPEG_BITRATES.get((ver_key, layer_bits))
        if not br_table:
            continue
        bitrate_kbps = br_table[br_idx]
        if bitrate_kbps <= 0 or sample_rate <= 0:
            continue

        if layer_bits == 3:  # Layer I
            samples_per_frame = 384
            frame_len = ((12 * bitrate_kbps * 1000) // sample_rate + padding) * 4
        elif layer_bits == 2:  # Layer II
            samples_per_frame = 1152
            frame_len = (144 * bitrate_kbps * 1000) // sample_rate + padding
        else:  # Layer III
            samples_per_frame = 1152 if ver_bits == 3 else 576
            coeff = 144 if ver_bits == 3 else 72
            frame_len = (coeff * bitrate_kbps * 1000) // sample_rate + padding

        if frame_len < 4:
            continue

        # Check Xing/Info VBR header inside this frame
        if ver_bits == 3:
            side_info = 17 if channel_mode == 3 else 32
        else:
            side_info = 9 if channel_mode == 3 else 17
        xing_off = i + 4 + side_info
        duration_ms = 0
        audio_bytes = max(0, file_size - (start_off + i) - (128 if has_id3v1 else 0))

        if xing_off + 12 <= n and buf[xing_off : xing_off + 4] in (b"Xing", b"Info"):
            xflags = struct.unpack_from(">I", buf, xing_off + 4)[0]
            if xflags & 0x01:
                total_frames = struct.unpack_from(">I", buf, xing_off + 8)[0]
                if total_frames > 0:
                    duration_ms = _clamp_u32(
                        (total_frames * samples_per_frame * 1000) // sample_rate
                    )
                    if duration_ms > 0 and audio_bytes > 0:
                        bitrate_kbps = _clamp_u16((audio_bytes * 8) // duration_ms)
        elif i + 36 + 18 <= n and buf[i + 36 : i + 40] == b"VBRI":
            total_frames = struct.unpack_from(">I", buf, i + 50)[0]
            if total_frames > 0:
                duration_ms = _clamp_u32(
                    (total_frames * samples_per_frame * 1000) // sample_rate
                )
                if duration_ms > 0 and audio_bytes > 0:
                    bitrate_kbps = _clamp_u16((audio_bytes * 8) // duration_ms)

        if duration_ms == 0 and audio_bytes > 0 and bitrate_kbps > 0:
            duration_ms = _clamp_u32((audio_bytes * 8) // bitrate_kbps)

        return sample_rate, bitrate_kbps, duration_ms

    return 0, 0, 0


def parse_mp3(
    path: Path, rel_path: str = "", *, id3_start: int = 0, id3_length: int | None = None
) -> TrackInput:
    """Read an MP3, or only its ID3 tag when embedded in a different container."""
    tr = TrackInput(path=rel_path, codec=RDB_CODEC_MP3)
    try:
        file_size = path.stat().st_size
        if id3_length is not None:
            file_size = min(file_size, id3_start + id3_length)
        with path.open("rb") as f:
            f.seek(id3_start)
            hdr = f.read(10)
            audio_start = 0

            txxx_album_artist = ""
            tpe2_val = ""
            tdrc_val = ""
            tyer_val = ""
            best_art_prio = -1

            if len(hdr) == 10 and hdr[:3] == b"ID3":
                ver_major = hdr[3]
                tag_flags = hdr[5]
                tag_size = _syncsafe_to_int(hdr[6:10])
                if ver_major in (2, 3, 4) and tag_size is not None and tag_size > 0:
                    tag_end = min(id3_start + 10 + tag_size, file_size)
                    audio_start = tag_end + (
                        10 if (ver_major == 4 and (tag_flags & 0x10)) else 0
                    )
                    tag_unsync = bool(tag_flags & 0x80)
                    has_ext_hdr = bool(tag_flags & 0x40)

                    def process_frame(
                        fid: bytes,
                        payload: bytes,
                        file_off: int | None,
                        on_disk: Callable[[int], int] | None,
                    ) -> None:
                        nonlocal \
                            txxx_album_artist, \
                            tpe2_val, \
                            tdrc_val, \
                            tyer_val, \
                            best_art_prio
                        if not payload:
                            return
                        if fid in (b"APIC", b"PIC"):
                            enc = payload[0]
                            type_pos = (
                                4 if fid == b"PIC" else payload.find(b"\x00", 1) + 1
                            )
                            if not type_pos or type_pos >= len(payload):
                                return
                            mime = payload[1:type_pos].rstrip(b"\x00").decode("latin-1")
                            pic_type = payload[type_pos]
                            _, img_rel = _split_id3_encoded_nul(
                                enc, payload, type_pos + 1
                            )
                            if img_rel >= len(payload):
                                return
                            img_len = len(payload) - img_rel
                            magic_peek = payload[img_rel : img_rel + 8]
                            if not _is_supported_image(mime, magic_peek):
                                return
                            # Keep the physical slice including any ID3 escape bytes.
                            if file_off is None:
                                return
                            exact_off = file_off + img_rel
                            if on_disk is not None:
                                end = on_disk(exact_off + img_len)
                                exact_off = on_disk(exact_off)
                                img_len = end - exact_off
                            if exact_off + img_len <= file_size:
                                prio = 2 if pic_type == 3 else 1
                                if prio > best_art_prio:
                                    best_art_prio = prio
                                    tr.art_kind = RDB_ART_EMBEDDED
                                    tr.art_path = rel_path
                                    tr.art_offset = _clamp_u32(exact_off)
                                    tr.art_length = _clamp_u32(img_len)
                            return

                        enc = payload[0]
                        if fid == b"TXXX":
                            desc, val_off = _split_id3_encoded_nul(enc, payload, 1)
                            val = _decode_id3_text(enc, payload[val_off:])
                            dl = desc.strip().upper()
                            if (
                                dl in ("ALBUMARTIST", "ALBUM ARTIST")
                                and val
                                and not txxx_album_artist
                            ):
                                txxx_album_artist = val
                            elif dl == "COMPILATION" and _parse_bool_tag(val):
                                tr.flags |= RDB_TRACK_FLAG_COMPILATION
                            return

                        text = _decode_id3_text(enc, payload[1:])
                        if not text:
                            return
                        if fid == b"TIT2" and not tr.title:
                            tr.title = text
                        elif fid == b"TPE1" and not tr.artist:
                            tr.artist = text
                        elif fid == b"TPE2" and not tpe2_val:
                            tpe2_val = text
                        elif fid == b"TALB" and not tr.album:
                            tr.album = text
                        elif fid == b"TCON" and not tr.genre:
                            tr.genre = _parse_id3_genre(text)
                        elif fid == b"TRCK" and tr.track_number == 0:
                            tr.track_number = _parse_int_pair(text)
                        elif fid == b"TPOS" and tr.disc_number == 0:
                            tr.disc_number = _parse_int_pair(text)
                        elif fid == b"TDRC" and not tdrc_val:
                            tdrc_val = text
                        elif fid == b"TYER" and not tyer_val:
                            tyer_val = text
                        elif fid == b"TCMP" and _parse_bool_tag(text):
                            tr.flags |= RDB_TRACK_FLAG_COMPILATION

                    # v2.2/2.3 frame sizes precede tag-level unsynchronisation.
                    if ver_major == 2 or (ver_major == 3 and tag_unsync):
                        body_start = id3_start + 10
                        raw_body = f.read(min(tag_end - body_start, _MAX_ART_BYTES))
                        body, body_offs = (
                            _deunsync_with_offsets(raw_body, body_start)
                            if tag_unsync
                            else (raw_body, None)
                        )
                        cur = 0
                        if ver_major == 2:
                            aliases = {
                                b"TT2": b"TIT2",
                                b"TP1": b"TPE1",
                                b"TP2": b"TPE2",
                                b"TAL": b"TALB",
                                b"TRK": b"TRCK",
                                b"TYE": b"TYER",
                                b"TCO": b"TCON",
                                b"TPA": b"TPOS",
                                b"PIC": b"PIC",
                            }
                            while not has_ext_hdr and cur + 6 <= len(body):
                                old_id = body[cur : cur + 3]
                                length = int.from_bytes(body[cur + 3 : cur + 6], "big")
                                cur += 6
                                if not length or cur + length > len(body):
                                    break
                                if old_id in aliases:
                                    process_frame(
                                        aliases[old_id],
                                        body[cur : cur + length],
                                        cur if tag_unsync else body_start + cur,
                                        body_offs,
                                    )
                                cur += length
                            cur = len(body)
                        if has_ext_hdr and cur + 4 <= len(body):
                            ext_sz = struct.unpack_from(">I", body, cur)[0]
                            cur += 4 + ext_sz
                        while cur + 10 <= len(body):
                            fid = body[cur : cur + 4]
                            if fid == b"\x00\x00\x00\x00" or not _is_valid_id3_frame_id(
                                fid
                            ):
                                break
                            fsize = struct.unpack_from(">I", body, cur + 4)[0]
                            flags1 = body[cur + 9]
                            cur += 10
                            if fsize == 0 or cur + fsize > len(body):
                                break
                            fdata = body[cur : cur + fsize]
                            frame_pos = cur
                            cur += fsize
                            if flags1 & 0x40:  # encrypted
                                continue
                            skip = 0
                            compressed = bool(flags1 & 0x80)
                            if compressed:
                                skip += 4
                            if flags1 & 0x20:  # group id
                                skip += 1
                            if skip >= len(fdata):
                                continue
                            if compressed:
                                if fid == b"APIC":
                                    continue
                                try:
                                    fdata = zlib.decompress(fdata[skip:])
                                except zlib.error:
                                    continue
                            else:
                                fdata = fdata[skip:]
                            process_frame(fid, fdata, frame_pos + skip, body_offs)
                    else:
                        # Stream frames directly from file without reading megabytes of APIC pixels
                        pos = id3_start + 10
                        if has_ext_hdr and pos + 4 <= tag_end:
                            f.seek(pos)
                            eb = f.read(4)
                            if ver_major == 3:
                                ext_sz = struct.unpack(">I", eb)[0]
                                pos += 4 + ext_sz
                            else:
                                ext_sz_ss = _syncsafe_to_int(eb)
                                if ext_sz_ss is not None and ext_sz_ss >= 6:
                                    pos += ext_sz_ss
                                else:
                                    pos = tag_end

                        wanted_frames = {
                            b"TIT2",
                            b"TPE1",
                            b"TPE2",
                            b"TALB",
                            b"TCON",
                            b"TRCK",
                            b"TPOS",
                            b"TDRC",
                            b"TYER",
                            b"TCMP",
                            b"TXXX",
                            b"APIC",
                        }

                        def try_fast_apic(data_pos: int, data_len: int) -> bool:
                            nonlocal best_art_prio
                            for peek_cap in (512, 4096):
                                peek_len = min(data_len, peek_cap)
                                f.seek(data_pos)
                                peek = f.read(peek_len)
                                if len(peek) < 4:
                                    return True
                                enc = peek[0]
                                mime_nul = peek.find(b"\x00", 1)
                                if mime_nul <= 0 or mime_nul + 2 > len(peek):
                                    if peek_len < data_len:
                                        continue
                                    return True
                                mime = peek[1:mime_nul].decode(
                                    "latin-1", errors="replace"
                                )
                                pic_type = peek[mime_nul + 1]
                                img_rel = _find_id3_encoded_nul_end(
                                    enc, peek, mime_nul + 2
                                )
                                if img_rel is None:
                                    if peek_len < data_len:
                                        continue
                                    return True
                                if img_rel >= data_len:
                                    return True
                                img_off = data_pos + img_rel
                                img_len = data_len - img_rel
                                if img_rel + 8 <= len(peek):
                                    magic_peek = peek[img_rel : img_rel + 8]
                                else:
                                    f.seek(img_off)
                                    magic_peek = f.read(min(8, img_len))
                                if _is_supported_image(mime, magic_peek):
                                    prio = 2 if pic_type == 3 else 1
                                    if prio > best_art_prio:
                                        best_art_prio = prio
                                        tr.art_kind = RDB_ART_EMBEDDED
                                        tr.art_path = rel_path
                                        tr.art_offset = _clamp_u32(img_off)
                                        tr.art_length = _clamp_u32(img_len)
                                return True
                            return False

                        while pos + 10 <= tag_end:
                            f.seek(pos)
                            fh = f.read(10)
                            if len(fh) < 10:
                                break
                            fid = fh[0:4]
                            if fid == b"\x00\x00\x00\x00" or not _is_valid_id3_frame_id(
                                fid
                            ):
                                break
                            if ver_major == 3:
                                fsize = struct.unpack(">I", fh[4:8])[0]
                            else:
                                ss = _syncsafe_to_int(fh[4:8])
                                if ss is not None:
                                    fsize = ss
                                else:
                                    # Fallback for non-compliant v2.4 taggers writing raw BE size
                                    fsize = struct.unpack(">I", fh[4:8])[0]
                            flags1 = fh[9]
                            payload_pos = pos + 10
                            next_pos = payload_pos + fsize
                            if fsize == 0 or next_pos > tag_end:
                                break
                            pos = next_pos

                            if fid not in wanted_frames:
                                continue

                            if ver_major == 3:
                                compressed = bool(flags1 & 0x80)
                                encrypted = bool(flags1 & 0x40)
                                has_group = bool(flags1 & 0x20)
                                if encrypted:
                                    continue
                                extra = (4 if compressed else 0) + (
                                    1 if has_group else 0
                                )
                                if extra >= fsize:
                                    continue
                                data_pos = payload_pos + extra
                                data_len = fsize - extra
                                if fid == b"APIC" and not compressed:
                                    if try_fast_apic(data_pos, data_len):
                                        continue

                                if data_len > 1024 * 1024:
                                    continue
                                f.seek(data_pos)
                                raw = f.read(data_len)
                                if compressed:
                                    if fid == b"APIC":
                                        continue
                                    try:
                                        raw = zlib.decompress(raw)
                                    except zlib.error:
                                        continue
                                process_frame(
                                    fid, raw, data_pos if not compressed else None, None
                                )
                            else:
                                # ID3v2.4
                                has_group = bool(flags1 & 0x40)
                                compressed = bool(flags1 & 0x08)
                                encrypted = bool(flags1 & 0x04)
                                frame_unsync = bool(flags1 & 0x02) or tag_unsync
                                has_dli = bool(flags1 & 0x01)
                                if encrypted:
                                    continue
                                extra = (1 if has_group else 0) + (4 if has_dli else 0)
                                if extra >= fsize:
                                    continue
                                data_pos = payload_pos + extra
                                data_len = fsize - extra

                                if (
                                    fid == b"APIC"
                                    and not compressed
                                    and not frame_unsync
                                ):
                                    if try_fast_apic(data_pos, data_len):
                                        continue

                                max_read = (
                                    16 * 1024 * 1024 if fid == b"APIC" else 1024 * 1024
                                )
                                if data_len > max_read:
                                    continue
                                f.seek(data_pos)
                                raw = f.read(data_len)
                                orig_offs = None
                                exact_base: int | None = data_pos
                                if frame_unsync:
                                    raw, orig_offs = _deunsync_with_offsets(
                                        raw, data_pos
                                    )
                                    exact_base = 0
                                if compressed:
                                    if fid == b"APIC":
                                        continue
                                    try:
                                        raw = zlib.decompress(raw)
                                    except zlib.error:
                                        continue
                                    orig_offs = None
                                    exact_base = None
                                process_frame(fid, raw, exact_base, orig_offs)

            # Fallback to ID3v1 tag at EOF for missing fields
            if id3_length is None and file_size >= 128:
                f.seek(file_size - 128)
                v1 = f.read(128)
                if len(v1) == 128 and v1[:3] == b"TAG":
                    if not tr.title:
                        tr.title = _clean_tag_str(
                            v1[3:33].decode("latin-1", errors="replace")
                        )
                    if not tr.artist:
                        tr.artist = _clean_tag_str(
                            v1[33:63].decode("latin-1", errors="replace")
                        )
                    if not tr.album:
                        tr.album = _clean_tag_str(
                            v1[63:93].decode("latin-1", errors="replace")
                        )
                    if not tyer_val and not tdrc_val:
                        tyer_val = _clean_tag_str(
                            v1[93:97].decode("latin-1", errors="replace")
                        )
                    if tr.track_number == 0 and v1[125] == 0 and v1[126] != 0:
                        tr.track_number = v1[126]
                    if not tr.genre and v1[127] < len(_ID3V1_GENRES):
                        tr.genre = _ID3V1_GENRES[v1[127]]

            tr.album_artist = resolve_album_artist_tags(
                album_artist=txxx_album_artist,
                tpe2=tpe2_val,
                artist=tr.artist,
            )
            tr.year = _parse_year(tdrc_val) or _parse_year(tyer_val)

            if id3_length is not None:
                return tr
            sr, br, dur = _probe_mpeg_audio(f, audio_start, file_size)
            tr.sample_rate = sr
            tr.bitrate_kbps = br
            tr.duration_ms = dur
    except OSError:
        pass
    return tr


# --- M4A / MP4 / ALAC parser ---


def _iter_mp4_boxes(
    f: BinaryIO, start: int, end: int
) -> Iterator[tuple[bytes, int, int]]:
    """Yield (box_type, payload_start, box_end) safely bounded within [start, end]."""
    pos = start
    while pos + 8 <= end:
        f.seek(pos)
        hdr = f.read(8)
        if len(hdr) < 8:
            break
        size, btype = struct.unpack(">I4s", hdr)
        hdr_len = 8
        if size == 1:
            if pos + 16 > end:
                break
            ext = f.read(8)
            if len(ext) < 8:
                break
            size = struct.unpack(">Q", ext)[0]
            hdr_len = 16
        elif size == 0:
            size = end - pos
        if size < hdr_len or pos + size > end:
            break
        yield btype, pos + hdr_len, pos + size
        pos += size


def _parse_mp4_mvhd_or_mdhd(f: BinaryIO, start: int, end: int) -> tuple[int, int]:
    """Return (timescale, duration_ms) from an mvhd or mdhd box."""
    length = end - start
    if length < 20:
        return 0, 0
    f.seek(start)
    buf = f.read(min(32, length))
    version = buf[0]
    if version == 0 and len(buf) >= 20:
        timescale, duration = struct.unpack_from(">II", buf, 12)
    elif version == 1 and len(buf) >= 32:
        timescale = struct.unpack_from(">I", buf, 20)[0]
        duration = struct.unpack_from(">Q", buf, 24)[0]
    else:
        return 0, 0
    if timescale > 0 and duration > 0:
        return timescale, _clamp_u32((duration * 1000) // timescale)
    return timescale, 0


def _decode_mp4_data_text(type_ind: int, raw: bytes) -> str:
    if type_ind == 1:
        return _clean_tag_str(raw.decode("utf-8", errors="replace"))
    if type_ind == 2:
        return _clean_tag_str(raw.decode("utf-16-be", errors="replace"))
    return _clean_tag_str(raw.decode("utf-8", errors="replace"))


def _parse_mp4_ilst(
    f: BinaryIO,
    ilst_start: int,
    ilst_end: int,
    file_size: int,
    rel_path: str,
    tr: TrackInput,
) -> tuple[str, str]:
    """Parse moov/udta/meta/ilst atoms. Returns (freeform_album_artist, aart)."""
    freeform_aa = ""
    aart_val = ""
    gnre_fallback = ""

    for atom_type, a_start, a_end in _iter_mp4_boxes(f, ilst_start, ilst_end):
        if atom_type == b"----":
            name_str = ""
            data_val = ""
            for sub_type, s_start, s_end in _iter_mp4_boxes(f, a_start, a_end):
                slen = s_end - s_start
                if slen <= 0 or slen > 65536:
                    continue
                if sub_type == b"name" and slen > 4:
                    f.seek(s_start + 4)
                    name_str = _clean_tag_str(
                        f.read(slen - 4).decode("utf-8", errors="replace")
                    )
                elif sub_type == b"data" and slen > 8:
                    f.seek(s_start)
                    dbuf = f.read(slen)
                    tind = struct.unpack_from(">I", dbuf, 0)[0] & 0xFFFFFF
                    data_val = _decode_mp4_data_text(tind, dbuf[8:])
            nl = name_str.strip().upper()
            if nl in ("ALBUMARTIST", "ALBUM ARTIST") and data_val and not freeform_aa:
                freeform_aa = data_val
            elif nl == "COMPILATION" and _parse_bool_tag(data_val):
                tr.flags |= RDB_TRACK_FLAG_COMPILATION
            continue

        for sub_type, s_start, s_end in _iter_mp4_boxes(f, a_start, a_end):
            if sub_type != b"data":
                continue
            slen = s_end - s_start
            if slen <= 8:
                continue
            val_off = s_start + 8
            val_len = slen - 8
            f.seek(s_start)
            dhdr = f.read(8)
            if len(dhdr) < 8:
                continue
            type_ind = struct.unpack(">I", dhdr[:4])[0] & 0xFFFFFF

            if atom_type == b"covr":
                if (
                    tr.art_kind == RDB_ART_NONE
                    and val_len > 0
                    and val_off + val_len <= file_size
                ):
                    magic_peek = f.read(min(8, val_len))
                    mime = (
                        "image/jpeg"
                        if type_ind == 13
                        else ("image/png" if type_ind == 14 else "")
                    )
                    if _is_supported_image(mime, magic_peek):
                        tr.art_kind = RDB_ART_EMBEDDED
                        tr.art_path = rel_path
                        tr.art_offset = _clamp_u32(val_off)
                        tr.art_length = _clamp_u32(val_len)
                continue

            if val_len > 65536:
                continue
            raw = f.read(val_len)

            if atom_type == b"\xa9nam" and not tr.title:
                tr.title = _decode_mp4_data_text(type_ind, raw)
            elif atom_type == b"\xa9ART" and not tr.artist:
                tr.artist = _decode_mp4_data_text(type_ind, raw)
            elif atom_type == b"aART" and not aart_val:
                aart_val = _decode_mp4_data_text(type_ind, raw)
            elif atom_type == b"\xa9alb" and not tr.album:
                tr.album = _decode_mp4_data_text(type_ind, raw)
            elif atom_type == b"\xa9gen" and not tr.genre:
                tr.genre = _decode_mp4_data_text(type_ind, raw)
            elif atom_type == b"gnre" and not gnre_fallback and len(raw) >= 2:
                gidx = struct.unpack_from(">H", raw, 0)[0]
                if 1 <= gidx <= len(_ID3V1_GENRES):
                    gnre_fallback = _ID3V1_GENRES[gidx - 1]
            elif atom_type == b"\xa9day" and tr.year == 0:
                tr.year = _parse_year(_decode_mp4_data_text(type_ind, raw))
            elif atom_type == b"trkn" and tr.track_number == 0 and len(raw) >= 4:
                tr.track_number = struct.unpack_from(">H", raw, 2)[0]
            elif atom_type == b"disk" and tr.disc_number == 0 and len(raw) >= 4:
                tr.disc_number = struct.unpack_from(">H", raw, 2)[0]
            elif atom_type == b"cpil" and len(raw) >= 1 and raw[0] != 0:
                tr.flags |= RDB_TRACK_FLAG_COMPILATION

    if not tr.genre and gnre_fallback:
        tr.genre = gnre_fallback
    return freeform_aa, aart_val


def _parse_mp4_meta(
    f: BinaryIO,
    meta_start: int,
    meta_end: int,
    file_size: int,
    rel_path: str,
    tr: TrackInput,
) -> tuple[str, str]:
    """Handle ISO BMFF FullBox meta (4-byte version/flags) and legacy QuickTime meta."""
    if meta_end - meta_start < 8:
        return "", ""
    # Try FullBox (+4) first; if no ilst/hdlr found, try raw (+0)
    for delta in (4, 0):
        child_start = meta_start + delta
        if child_start + 8 > meta_end:
            continue
        for btype, b_start, b_end in _iter_mp4_boxes(f, child_start, meta_end):
            if btype == b"ilst":
                return _parse_mp4_ilst(f, b_start, b_end, file_size, rel_path, tr)
    return "", ""


def _parse_mp4_stsd(
    f: BinaryIO, stsd_start: int, stsd_end: int, tr: TrackInput
) -> None:
    if stsd_end - stsd_start < 16:
        return
    # Skip 4B version/flags + 4B entry_count
    for etype, e_start, e_end in _iter_mp4_boxes(f, stsd_start + 8, stsd_end):
        elen = e_end - e_start
        if etype == b"alac":
            tr.codec = RDB_CODEC_ALAC
            tr.flags |= RDB_TRACK_FLAG_LOSSLESS
            if elen >= 28:
                f.seek(e_start)
                ase = f.read(28)
                sample_size = struct.unpack_from(">H", ase, 18)[0]
                sr_fixed = struct.unpack_from(">I", ase, 24)[0] >> 16
                if sample_size > 0:
                    tr.bit_depth = _clamp_u8(sample_size)
                if sr_fixed > 0:
                    tr.sample_rate = sr_fixed
                # Check nested 'alac' magic cookie box for authoritative bit depth / sample rate
                for sub_type, s_start, s_end in _iter_mp4_boxes(f, e_start + 28, e_end):
                    if sub_type == b"alac" and (s_end - s_start) >= 28:
                        f.seek(s_start + 4)  # skip 4B FullBox version/flags
                        cookie = f.read(24)
                        if len(cookie) == 24:
                            c_bit_depth = cookie[5]
                            c_avg_br, c_sr = struct.unpack_from(">II", cookie, 16)
                            if c_bit_depth > 0:
                                tr.bit_depth = _clamp_u8(c_bit_depth)
                            if c_sr > 0:
                                tr.sample_rate = c_sr
                            if c_avg_br > 0:
                                tr.bitrate_kbps = _clamp_u16(c_avg_br // 1000)
            return
        if etype == b"mp4a":
            tr.codec = RDB_CODEC_AAC
            if elen >= 28:
                f.seek(e_start)
                ase = f.read(28)
                sample_size = struct.unpack_from(">H", ase, 18)[0]
                sr_fixed = struct.unpack_from(">I", ase, 24)[0] >> 16
                if sample_size > 0:
                    tr.bit_depth = _clamp_u8(sample_size)
                if sr_fixed > 0:
                    tr.sample_rate = sr_fixed
            return


def parse_mp4(path: Path, rel_path: str = "") -> TrackInput:
    tr = TrackInput(path=rel_path, codec=RDB_CODEC_AAC)
    try:
        file_size = path.stat().st_size
        with path.open("rb") as f:
            mvhd_dur_ms = 0
            mdhd_dur_ms = 0
            freeform_aa = ""
            aart_val = ""
            saw_ftyp_or_moov = False

            for btype, b_start, b_end in _iter_mp4_boxes(f, 0, file_size):
                if btype == b"ftyp":
                    saw_ftyp_or_moov = True
                elif btype == b"moov":
                    saw_ftyp_or_moov = True
                    for mtype, m_start, m_end in _iter_mp4_boxes(f, b_start, b_end):
                        if mtype == b"mvhd":
                            _, mvhd_dur_ms = _parse_mp4_mvhd_or_mdhd(f, m_start, m_end)
                        elif mtype == b"trak":
                            trak_dur = 0
                            trak_sr = 0
                            is_sound = True
                            stsd_range: tuple[int, int] | None = None
                            for ttype, t_start, t_end in _iter_mp4_boxes(
                                f, m_start, m_end
                            ):
                                if ttype == b"mdia":
                                    for dtype, d_start, d_end in _iter_mp4_boxes(
                                        f, t_start, t_end
                                    ):
                                        if dtype == b"mdhd":
                                            trak_sr, trak_dur = _parse_mp4_mvhd_or_mdhd(
                                                f, d_start, d_end
                                            )
                                        elif (
                                            dtype == b"hdlr" and (d_end - d_start) >= 12
                                        ):
                                            f.seek(d_start + 8)
                                            if f.read(4) != b"soun":
                                                is_sound = False
                                        elif dtype == b"minf":
                                            for (
                                                ntype,
                                                n_start,
                                                n_end,
                                            ) in _iter_mp4_boxes(f, d_start, d_end):
                                                if ntype == b"stbl":
                                                    for (
                                                        stype,
                                                        s_start,
                                                        s_end,
                                                    ) in _iter_mp4_boxes(
                                                        f, n_start, n_end
                                                    ):
                                                        if stype == b"stsd":
                                                            stsd_range = (
                                                                s_start,
                                                                s_end,
                                                            )
                            if is_sound:
                                if trak_dur > 0 and mdhd_dur_ms == 0:
                                    mdhd_dur_ms = trak_dur
                                if stsd_range is not None:
                                    _parse_mp4_stsd(f, stsd_range[0], stsd_range[1], tr)
                                if tr.sample_rate == 0 and trak_sr > 0:
                                    tr.sample_rate = trak_sr
                        elif mtype == b"udta":
                            for utype, u_start, u_end in _iter_mp4_boxes(
                                f, m_start, m_end
                            ):
                                if utype == b"meta":
                                    faa, aa = _parse_mp4_meta(
                                        f, u_start, u_end, file_size, rel_path, tr
                                    )
                                    if faa and not freeform_aa:
                                        freeform_aa = faa
                                    if aa and not aart_val:
                                        aart_val = aa
                        elif mtype == b"meta":
                            faa, aa = _parse_mp4_meta(
                                f, m_start, m_end, file_size, rel_path, tr
                            )
                            if faa and not freeform_aa:
                                freeform_aa = faa
                            if aa and not aart_val:
                                aart_val = aa

            if saw_ftyp_or_moov:
                tr.duration_ms = mdhd_dur_ms or mvhd_dur_ms
                if tr.bitrate_kbps == 0 and tr.duration_ms > 0 and file_size > 0:
                    tr.bitrate_kbps = _clamp_u16((file_size * 8) // tr.duration_ms)
            tr.album_artist = resolve_album_artist_tags(
                album_artist=freeform_aa,
                aart=aart_val,
                artist=tr.artist,
            )
    except OSError:
        pass
    return tr


def _pcm_track(path: Path, rel_path: str, wav: bool) -> TrackInput:
    """Seek past audio data to the optional ID3 chunk in RIFF/AIFF files."""
    tr = TrackInput(path=rel_path)
    try:
        size = path.stat().st_size
        with path.open("rb") as f:
            header = f.read(12)
            if header[:4] == (b"RIFF" if wav else b"FORM"):
                pos = 12
                for _ in range(128):
                    f.seek(pos)
                    chunk = f.read(8)
                    if len(chunk) < 8:
                        break
                    length = int.from_bytes(chunk[4:], "little" if wav else "big")
                    pos += 8
                    if pos + length > size:
                        break
                    if chunk[:4].lower() == b"id3 ":
                        tr = parse_mp3(path, rel_path, id3_start=pos, id3_length=length)
                        break
                    pos += length + (length & 1)
    except OSError:
        pass
    tr.codec = RDB_CODEC_WAV if wav else RDB_CODEC_AIFF
    tr.flags |= RDB_TRACK_FLAG_LOSSLESS
    return tr


def extract_track_metadata(file_path: Path, rel_path: str) -> TrackInput | None:
    ext = file_path.suffix.lower()
    if ext not in SUPPORTED_EXTENSIONS:
        return None
    if ext == ".flac":
        tr = parse_flac(file_path, rel_path)
    elif ext == ".mp3":
        tr = parse_mp3(file_path, rel_path)
    elif ext in (".m4a", ".mp4", ".m4b", ".aac"):
        tr = parse_mp4(file_path, rel_path)
        if ext == ".aac" and not tr.art_kind:
            tags = parse_mp3(file_path, rel_path, id3_length=_MAX_ART_BYTES)
            if tags.art_kind or tags.title:
                tr = tags
                tr.codec = RDB_CODEC_AAC
    elif ext in (".wav", ".aiff", ".aif"):
        tr = _pcm_track(file_path, rel_path, ext == ".wav")
    elif ext == ".ogg":
        tr = TrackInput(path=rel_path, codec=RDB_CODEC_OGG)
    elif ext == ".opus":
        tr = TrackInput(path=rel_path, codec=RDB_CODEC_OPUS)
    else:
        return None

    if _is_blank(tr.title):
        tr.title = file_path.stem or _path_basename(rel_path)
    if _is_blank(tr.album_artist):
        tr.album_artist = resolve_album_artist(tr.album_artist, tr.artist)
    return tr


# --- Rockbox config, marker discovery & folder artwork ---


def parse_rockbox_scan_paths(config_path: Path) -> list[str]:
    """Read `<volume>/.rockbox/config.cfg` for `database scan paths:`."""
    # Missing config means Rockbox defaults. An unreadable config must not
    # silently broaden a restricted scan to the entire volume.
    try:
        with config_path.open("rb") as cfg:
            raw_config = cfg.read(65537)
    except FileNotFoundError:
        return ["/"]
    if len(raw_config) > 65536:
        raise ValueError("Rockbox configuration exceeds the device's 64 KiB limit")
    text = raw_config.decode("utf-8", errors="replace")

    for line in text.splitlines():
        stripped = line.strip()
        if not stripped or stripped.startswith("#"):
            continue
        key, sep, val = stripped.partition(":")
        if not sep:
            continue
        if key.strip().lower() == "database scan paths":
            raw = val.strip()
            if not raw:
                return ["/"]
            if len(raw.encode("utf-8")) > 160:
                raise ValueError(
                    "Rockbox scan paths exceed the device's 160-byte limit"
                )
            parts = []
            for entry in raw.split(":"):
                path = entry.strip()
                if path == "/":
                    return ["/"]
                path = path.rstrip("/")
                if (
                    not path.startswith("/")
                    or "\\" in path
                    or "\ufffd" in path
                    or any(part in ("", ".", "..") for part in path[1:].split("/"))
                    or path.split("/", 2)[1].lower() in ALWAYS_SKIP_DIRS
                ):
                    continue
                parts.append(path)
                if len(parts) == 12:
                    break
            if not parts:
                raise ValueError("No valid Rockbox scan paths")
            return parts
    return ["/"]


def _normalize_rel_posix(base_dir: Path, path: Path) -> str:
    rel = path.relative_to(base_dir).as_posix()
    if not rel or rel == ".":
        return "/"
    return "/" + rel.lstrip("/")


def _dir_markers(dir_path: Path) -> tuple[bool, bool]:
    """Check whether dir_path contains ignore / unignore markers (case-insensitive)."""
    has_ignore = False
    has_unignore = False
    try:
        with os.scandir(dir_path) as it:
            for entry in it:
                nl = entry.name.lower()
                if nl in IGNORE_MARKERS:
                    has_ignore = True
                elif nl in UNIGNORE_MARKERS:
                    has_unignore = True
    except OSError:
        pass
    return has_ignore, has_unignore


def _apply_markers(inherited: bool, has_ignore: bool, has_unignore: bool) -> bool:
    # Like Rockbox and the native walker, opposing markers cancel out.
    return inherited if has_ignore == has_unignore else has_unignore


def _folder_images(dir_path: Path, base_dir: Path) -> Iterator[tuple[str, int]]:
    """Yield case-insensitive folder covers in playback priority order."""
    candidates: dict[str, Path] = {}
    try:
        with os.scandir(dir_path) as it:
            for entry in it:
                if entry.name.startswith("._"):
                    continue
                nl = entry.name.lower()
                if nl in FOLDER_ART_NAMES and entry.is_file(follow_symlinks=False):
                    candidates[nl] = Path(entry.path)
    except OSError:
        return

    for name in FOLDER_ART_NAMES:
        p = candidates.get(name)
        if p is not None:
            try:
                sz = p.stat().st_size
                if 0 < sz <= _MAX_ART_BYTES:
                    yield _normalize_rel_posix(base_dir, p), sz
            except OSError:
                continue
    if (
        dir_path.parent != base_dir
        and dir_path != base_dir
        and re.match(r"^(cd|disc|disk)[ _-]*[0-9]", dir_path.name, re.I)
    ):
        yield from _folder_images(dir_path.parent, base_dir)


def discover_audio_files(
    base_dir: Path,
    scan_paths: Sequence[str] | None = None,
) -> list[tuple[Path, str]]:
    """Discover supported audio files under `base_dir` respecting Rockbox markers."""
    base_resolved = base_dir.resolve()
    raw_paths = list(scan_paths) if scan_paths else ["/"]

    seen_files: set[str] = set()
    visited_dirs: set[tuple[int, int]] = set()
    results: list[tuple[Path, str]] = []

    def walk(dir_path: Path, inherited_include: bool) -> None:
        try:
            st = dir_path.stat()
        except OSError:
            return
        dir_key = (st.st_dev, st.st_ino)
        if dir_key in visited_dirs:
            return
        visited_dirs.add(dir_key)

        try:
            entries = sorted(os.scandir(dir_path), key=lambda e: e.name)
        except OSError:
            return

        has_ignore = False
        has_unignore = False
        subdirs: list[Path] = []
        files: list[Path] = []

        for entry in entries:
            name = entry.name
            nl = name.lower()
            if nl in IGNORE_MARKERS:
                has_ignore = True
                continue
            if nl in UNIGNORE_MARKERS:
                has_unignore = True
                continue
            if name.startswith("._"):
                continue
            try:
                if entry.is_dir(follow_symlinks=False):
                    if nl in ALWAYS_SKIP_DIRS:
                        continue
                    subdirs.append(Path(entry.path))
                elif entry.is_file(follow_symlinks=False):
                    if Path(name).suffix.lower() in SUPPORTED_EXTENSIONS:
                        files.append(Path(entry.path))
            except OSError:
                continue

        include_here = _apply_markers(inherited_include, has_ignore, has_unignore)
        if include_here:
            for fp in files:
                rel_posix = _normalize_rel_posix(base_resolved, fp)
                if rel_posix not in seen_files:
                    seen_files.add(rel_posix)
                    results.append((fp, rel_posix))

        for sd in subdirs:
            walk(sd, include_here)

    for sp in raw_paths:
        clean = sp.replace("\\", "/").strip()
        rel_part = clean.lstrip("/")
        target = (base_resolved / rel_part).resolve() if rel_part else base_resolved
        # Prevent escaping base_dir
        try:
            rel_to_base = target.relative_to(base_resolved)
        except ValueError:
            continue
        if not target.is_dir():
            continue

        # Inherit marker policy from volume root down to scan root (excluding target itself)
        include = True
        cur = base_resolved
        skip_target = False
        for part in rel_to_base.parts:
            if part.lower() in ALWAYS_SKIP_DIRS:
                skip_target = True
                break
            hi, hu = _dir_markers(cur)
            include = _apply_markers(include, hi, hu)
            cur = cur / part
        if skip_target:
            continue

        walk(target, include)

    return results


def scan_library(
    volume: Path | None = None,
    root: Path | None = None,
) -> list[TrackInput]:
    """Scan a Rockbox volume or music root directory read-only into TrackInput records."""
    if (volume is None) == (root is None):
        raise ValueError("Specify exactly one of volume or root")

    if volume is not None:
        base_dir = volume.resolve()
        scan_paths = parse_rockbox_scan_paths(base_dir / ".rockbox" / "config.cfg")
    else:
        assert root is not None
        base_dir = root.resolve()
        scan_paths = ["/"]

    discovered = discover_audio_files(base_dir, scan_paths)
    tracks: list[TrackInput] = []
    track_dirs: list[Path] = []

    for file_path, rel_path in discovered:
        tr = extract_track_metadata(file_path, rel_path)
        if tr is not None:
            tracks.append(tr)
            track_dirs.append(file_path.parent)

    # Apply Rockbox folder artwork fallback ONLY to albums that have no embedded art.
    album_has_embedded: set[tuple[tuple[int, ...], tuple[int, ...]]] = set()
    album_keys: list[tuple[tuple[int, ...], tuple[int, ...]]] = []

    for tr in tracks:
        artist_str = (
            tr.artist
            if not _is_blank(tr.artist)
            else (
                tr.album_artist if not _is_blank(tr.album_artist) else "Unknown Artist"
            )
        )
        aa_str = resolve_album_artist(tr.album_artist, artist_str)
        album_str = tr.album if not _is_blank(tr.album) else "Unknown Album"
        key = (fold_str(album_str), fold_str(aa_str))
        album_keys.append(key)
        if tr.art_kind == RDB_ART_EMBEDDED:
            album_has_embedded.add(key)

    folder_art_cache: dict[Path, tuple[str, int] | None] = {}
    for idx, tr in enumerate(tracks):
        key = album_keys[idx]
        if key in album_has_embedded or tr.art_kind != RDB_ART_NONE:
            continue
        tdir = track_dirs[idx]
        if tdir not in folder_art_cache:
            folder_art_cache[tdir] = next(_folder_images(tdir, base_dir), None)
        fart = folder_art_cache[tdir]
        if fart is not None:
            tr.art_kind = RDB_ART_FOLDER
            tr.art_path = fart[0]
            tr.art_offset = 0
            tr.art_length = fart[1]

    return tracks


# --- RDB1 binary builder (exact match to renewos/lib/renew_db.c) ---


class _StringPool:
    def __init__(self) -> None:
        self._buf = bytearray(b"\x00")
        self._map: dict[bytes, int] = {b"": 0}

    def intern(self, s: str | None) -> int:
        if not s:
            return 0
        raw = s.replace("\x00", "").encode("utf-8")
        if not raw:
            return 0
        existing = self._map.get(raw)
        if existing is not None:
            return existing
        off = len(self._buf)
        self._buf.extend(raw)
        self._buf.append(0)
        self._map[raw] = off
        return off

    def to_bytes(self) -> bytes:
        return bytes(self._buf)


def _align4(n: int) -> int:
    return (n + 3) & ~3


def rdb_compute_blob_crc(blob: bytes | bytearray) -> int:
    """IEEE 802.3 CRC32 over header (excluding crc32 field at [16:20]) + payload."""
    crc = zlib.crc32(blob[:16])
    crc = zlib.crc32(blob[20:], crc)
    return crc & 0xFFFFFFFF


def build_rdb(tracks: Sequence[TrackInput]) -> bytes:
    """Serialize TrackInput sequence into a validated RDB1 binary blob."""
    pool = _StringPool()
    track_count = len(tracks)

    # Internal record storage
    # track_rows: list of mutable dicts matching rdb_track
    track_rows: list[list[int]] = []
    track_titles: list[str] = []
    track_title_fold: list[tuple[int, ...]] = []
    track_title_utf8: list[bytes] = []
    track_art: list[tuple[int, int, int, int]] = []  # (kind, str_off, offset, length)

    # Entities: list of [name_off, name_str, fold_key, utf8_bytes, ...]
    aa_map: dict[tuple[int, ...], int] = {}
    aa_list: list[list] = []  # [name_off, fold, utf8, track_count]

    ar_map: dict[tuple[int, ...], int] = {}
    ar_list: list[list] = []  # [name_off, fold, utf8, track_count]

    gn_map: dict[tuple[int, ...], int] = {}
    gn_list: list[list] = []  # [name_off, fold, utf8, track_count]

    al_map: dict[tuple[tuple[int, ...], int], int] = {}
    al_list: list[list] = []  # [name_off, fold, utf8, raw_aa_id, track_count, flags]

    # Pass 1: intern strings and deduplicate entities (exact match to renew_db.c)
    for tr_in in tracks:
        path_str = tr_in.path or ""
        title_str = _path_basename(path_str) if _is_blank(tr_in.title) else tr_in.title
        artist_str = (
            tr_in.artist
            if not _is_blank(tr_in.artist)
            else (
                tr_in.album_artist
                if not _is_blank(tr_in.album_artist)
                else "Unknown Artist"
            )
        )
        aa_str = resolve_album_artist(tr_in.album_artist, artist_str)
        album_str = "Unknown Album" if _is_blank(tr_in.album) else tr_in.album
        genre_str = "Unknown Genre" if _is_blank(tr_in.genre) else tr_in.genre

        path_off = pool.intern(path_str)
        title_off = pool.intern(title_str)
        artist_off = pool.intern(artist_str)
        aa_off = pool.intern(aa_str)
        album_off = pool.intern(album_str)
        genre_off = pool.intern(genre_str)

        aa_fold = fold_str(aa_str)
        raw_aa = aa_map.get(aa_fold)
        if raw_aa is None:
            raw_aa = len(aa_list)
            aa_map[aa_fold] = raw_aa
            aa_list.append([aa_off, aa_fold, aa_str.encode("utf-8"), 0])

        ar_fold = fold_str(artist_str)
        raw_ar = ar_map.get(ar_fold)
        if raw_ar is None:
            raw_ar = len(ar_list)
            ar_map[ar_fold] = raw_ar
            ar_list.append([artist_off, ar_fold, artist_str.encode("utf-8"), 0])

        al_fold = fold_str(album_str)
        al_key = (al_fold, raw_aa)
        raw_al = al_map.get(al_key)
        if raw_al is None:
            raw_al = len(al_list)
            al_map[al_key] = raw_al
            al_list.append(
                [album_off, al_fold, album_str.encode("utf-8"), raw_aa, 0, 0]
            )

        gn_fold = fold_str(genre_str)
        raw_gn = gn_map.get(gn_fold)
        if raw_gn is None:
            raw_gn = len(gn_list)
            gn_map[gn_fold] = raw_gn
            gn_list.append([genre_off, gn_fold, genre_str.encode("utf-8"), 0])

        aa_list[raw_aa][3] += 1
        ar_list[raw_ar][3] += 1
        al_list[raw_al][4] += 1
        gn_list[raw_gn][3] += 1

        t_flags = _clamp_u8(tr_in.flags)
        if t_flags & RDB_TRACK_FLAG_COMPILATION:
            al_list[raw_al][5] |= RDB_ALBUM_FLAG_COMPILATION

        # Stage artwork
        art_kind = RDB_ART_NONE
        art_str_off = 0
        art_offset = 0
        art_length = 0
        if tr_in.art_kind == RDB_ART_CACHE:
            art_kind = RDB_ART_CACHE
            art_offset = _clamp_u32(tr_in.art_offset)
        elif tr_in.art_kind == RDB_ART_EMBEDDED:
            aoff = (
                path_off if _is_blank(tr_in.art_path) else pool.intern(tr_in.art_path)
            )
            if aoff != 0:
                art_kind = RDB_ART_EMBEDDED
                art_str_off = aoff
                art_offset = _clamp_u32(tr_in.art_offset)
                art_length = _clamp_u32(tr_in.art_length)
        elif tr_in.art_kind == RDB_ART_FOLDER and not _is_blank(tr_in.art_path):
            aoff = pool.intern(tr_in.art_path)
            art_kind = RDB_ART_FOLDER
            art_str_off = aoff
            art_offset = 0
            art_length = _clamp_u32(tr_in.art_length)

        track_art.append((art_kind, art_str_off, art_offset, art_length))
        track_titles.append(title_str)
        track_title_fold.append(fold_str(title_str))
        track_title_utf8.append(title_str.encode("utf-8"))

        track_rows.append(
            [
                path_off,
                title_off,
                artist_off,
                aa_off,
                album_off,
                genre_off,
                raw_al,  # [6] album_id
                raw_aa,  # [7] album_artist_id
                raw_ar,  # [8] artist_id
                raw_gn,  # [9] genre_id
                _clamp_u32(tr_in.duration_ms),
                _clamp_u32(tr_in.sample_rate),
                _clamp_u16(tr_in.disc_number),
                _clamp_u16(tr_in.track_number),
                _clamp_u16(tr_in.year),
                _clamp_u16(tr_in.bitrate_kbps),
                _clamp_u8(tr_in.bit_depth),
                _clamp_u8(tr_in.codec),
                t_flags,
                0,  # reserved
            ]
        )

    aa_count = len(aa_list)
    ar_count = len(ar_list)
    al_count = len(al_list)
    gn_count = len(gn_list)

    aa_sorted_recs: list[list[int]] = []
    ar_sorted_recs: list[list[int]] = []
    al_sorted_recs: list[list[int]] = []
    gn_sorted_recs: list[list[int]] = []

    album_tracks: list[int] = []
    artist_tracks: list[int] = []
    album_artist_albums: list[int] = []
    genre_tracks: list[int] = []
    title_order: list[int] = []

    if track_count > 0:
        # Pass 2: sort album_artists, artists, genres, then albums
        aa_order = sorted(
            range(aa_count), key=lambda i: (aa_list[i][1], aa_list[i][2], i)
        )
        aa_remap = [0] * aa_count
        for new_id, old_id in enumerate(aa_order):
            aa_remap[old_id] = new_id
            # [name_off, first_album, album_count, track_count]
            aa_sorted_recs.append([aa_list[old_id][0], 0, 0, aa_list[old_id][3]])

        ar_order = sorted(
            range(ar_count), key=lambda i: (ar_list[i][1], ar_list[i][2], i)
        )
        ar_remap = [0] * ar_count
        for new_id, old_id in enumerate(ar_order):
            ar_remap[old_id] = new_id
            # [name_off, first_track_idx, track_count]
            ar_sorted_recs.append([ar_list[old_id][0], 0, ar_list[old_id][3]])

        gn_order = sorted(
            range(gn_count), key=lambda i: (gn_list[i][1], gn_list[i][2], i)
        )
        gn_remap = [0] * gn_count
        for new_id, old_id in enumerate(gn_order):
            gn_remap[old_id] = new_id
            # [name_off, first_track_idx, track_count]
            gn_sorted_recs.append([gn_list[old_id][0], 0, gn_list[old_id][3]])

        # Remap album->album_artist_id before sorting albums
        for al in al_list:
            al[3] = aa_remap[al[3]]

        al_order = sorted(
            range(al_count),
            key=lambda i: (al_list[i][1], al_list[i][2], al_list[i][3], i),
        )
        al_remap = [0] * al_count
        for new_id, old_id in enumerate(al_order):
            al_remap[old_id] = new_id
            al = al_list[old_id]
            aa_id = al[3]
            aa_sorted_recs[aa_id][2] += 1  # album_count++
            # [name_off, album_artist_id, first_track_idx, track_count,
            #  art_str_off, art_offset, art_length, year, art_kind, flags]
            al_sorted_recs.append(
                [al[0], aa_id, 0, al[4], 0, 0, 0, 0, RDB_ART_NONE, al[5]]
            )

        # Remap track foreign keys
        for row in track_rows:
            row[6] = al_remap[row[6]]
            row[7] = aa_remap[row[7]]
            row[8] = ar_remap[row[8]]
            row[9] = gn_remap[row[9]]

        # Pass 3a: album_artist_albums[] (albums already sorted alphabetically)
        aa_buckets: list[list[int]] = [[] for _ in range(aa_count)]
        for al_id in range(al_count):
            aa_buckets[al_sorted_recs[al_id][1]].append(al_id)
        for aa_id in range(aa_count):
            aa_sorted_recs[aa_id][1] = len(album_artist_albums)
            album_artist_albums.extend(aa_buckets[aa_id])

        # Pass 3b: album_tracks[] sorted by (disc_number, track_number, title)
        def album_track_key(tid: int) -> tuple:
            r = track_rows[tid]
            return (r[12], r[13], track_title_fold[tid], track_title_utf8[tid], tid)

        al_buckets: list[list[int]] = [[] for _ in range(al_count)]
        for tid in range(track_count):
            al_buckets[track_rows[tid][6]].append(tid)
        for al_id in range(al_count):
            bucket = al_buckets[al_id]
            bucket.sort(key=album_track_key)
            al_rec = al_sorted_recs[al_id]
            al_rec[2] = len(album_tracks)
            album_tracks.extend(bucket)
            for tid in bucket:
                if al_rec[7] == 0 and track_rows[tid][14] != 0:
                    al_rec[7] = track_rows[tid][14]
                ak, aoff, afileoff, alen = track_art[tid]
                if al_rec[8] == RDB_ART_NONE and ak != RDB_ART_NONE:
                    al_rec[4] = aoff
                    al_rec[5] = afileoff
                    al_rec[6] = alen
                    al_rec[8] = ak

        # Pass 3c: artist_tracks[]
        def artist_track_key(tid: int) -> tuple:
            r = track_rows[tid]
            return (
                r[6],
                r[12],
                r[13],
                track_title_fold[tid],
                track_title_utf8[tid],
                tid,
            )

        ar_buckets: list[list[int]] = [[] for _ in range(ar_count)]
        for tid in range(track_count):
            ar_buckets[track_rows[tid][8]].append(tid)
        for ar_id in range(ar_count):
            bucket = ar_buckets[ar_id]
            bucket.sort(key=artist_track_key)
            ar_sorted_recs[ar_id][1] = len(artist_tracks)
            artist_tracks.extend(bucket)

        # Pass 3d: genre_tracks[]
        def genre_track_key(tid: int) -> tuple:
            r = track_rows[tid]
            return (
                r[7],
                r[6],
                r[12],
                r[13],
                track_title_fold[tid],
                track_title_utf8[tid],
                tid,
            )

        gn_buckets: list[list[int]] = [[] for _ in range(gn_count)]
        for tid in range(track_count):
            gn_buckets[track_rows[tid][9]].append(tid)
        for gn_id in range(gn_count):
            bucket = gn_buckets[gn_id]
            bucket.sort(key=genre_track_key)
            gn_sorted_recs[gn_id][1] = len(genre_tracks)
            genre_tracks.extend(bucket)

        # Pass 3e: title_order[]
        def title_track_key(tid: int) -> tuple:
            r = track_rows[tid]
            return (
                track_title_fold[tid],
                track_title_utf8[tid],
                r[6],
                r[12],
                r[13],
                tid,
            )

        title_order = sorted(range(track_count), key=title_track_key)

    # Pass 4: compute aligned section layout and serialize contiguous blob
    pool_bytes = pool.to_bytes()
    string_pool_size = len(pool_bytes)

    cur = _HEADER_STRUCT.size

    def place(count: int, elem_size: int) -> int:
        nonlocal cur
        cur = _align4(cur)
        off = cur
        cur += count * elem_size
        return off

    tracks_off = place(track_count, _TRACK_STRUCT.size)
    album_artists_off = place(aa_count, _ALBUM_ARTIST_STRUCT.size)
    artists_off = place(ar_count, _ARTIST_STRUCT.size)
    albums_off = place(al_count, _ALBUM_STRUCT.size)
    genres_off = place(gn_count, _GENRE_STRUCT.size)
    album_tracks_off = place(track_count, 4)
    artist_tracks_off = place(track_count, 4)
    album_artist_albums_off = place(al_count, 4)
    genre_tracks_off = place(track_count, 4)
    title_order_off = place(track_count, 4)
    string_pool_off = place(string_pool_size, 1)
    total_size = _align4(cur)

    blob = bytearray(total_size)

    _HEADER_STRUCT.pack_into(
        blob,
        0,
        RDB_MAGIC,
        RDB_VERSION,
        _HEADER_STRUCT.size,
        total_size,
        0,  # crc32 placeholder
        0,  # flags
        track_count,
        aa_count,
        ar_count,
        al_count,
        gn_count,
        string_pool_size,
        tracks_off,
        album_artists_off,
        artists_off,
        albums_off,
        genres_off,
        album_tracks_off,
        artist_tracks_off,
        album_artist_albums_off,
        genre_tracks_off,
        title_order_off,
        string_pool_off,
    )

    if track_count > 0:
        off = tracks_off
        for r in track_rows:
            _TRACK_STRUCT.pack_into(blob, off, *r)
            off += _TRACK_STRUCT.size

        off = album_artists_off
        for r in aa_sorted_recs:
            _ALBUM_ARTIST_STRUCT.pack_into(blob, off, *r)
            off += _ALBUM_ARTIST_STRUCT.size

        off = artists_off
        for r in ar_sorted_recs:
            _ARTIST_STRUCT.pack_into(blob, off, *r)
            off += _ARTIST_STRUCT.size

        off = albums_off
        for r in al_sorted_recs:
            _ALBUM_STRUCT.pack_into(blob, off, *r)
            off += _ALBUM_STRUCT.size

        off = genres_off
        for r in gn_sorted_recs:
            _GENRE_STRUCT.pack_into(blob, off, *r)
            off += _GENRE_STRUCT.size

        def pack_u32_array(start: int, arr: Sequence[int]) -> None:
            struct.pack_into(f"<{len(arr)}I", blob, start, *arr)

        pack_u32_array(album_tracks_off, album_tracks)
        pack_u32_array(artist_tracks_off, artist_tracks)
        if al_count > 0:
            pack_u32_array(album_artist_albums_off, album_artist_albums)
        pack_u32_array(genre_tracks_off, genre_tracks)
        pack_u32_array(title_order_off, title_order)

    blob[string_pool_off : string_pool_off + string_pool_size] = pool_bytes

    crc = rdb_compute_blob_crc(blob)
    _U32_STRUCT.pack_into(blob, 16, crc)
    return bytes(blob)


def write_rdb_atomic(blob: bytes, output_path: Path) -> None:
    output_path.parent.mkdir(parents=True, exist_ok=True)
    fd, tmp_name = tempfile.mkstemp(prefix=".rdb_tmp_", dir=str(output_path.parent))
    try:
        with os.fdopen(fd, "wb") as f:
            f.write(blob)
            f.flush()
            os.fsync(f.fileno())
        os.replace(tmp_name, output_path)
    except BaseException:
        try:
            os.unlink(tmp_name)
        except OSError:
            pass
        raise


def _blob_cstr(blob: bytes, pool_off: int, str_off: int) -> str:
    start = pool_off + str_off
    end = blob.find(b"\x00", start)
    if end < 0:
        end = len(blob)
    return blob[start:end].decode("utf-8", errors="replace")


def _rgb_bytes_to_rgb565_le(rgb: bytes) -> bytes:
    out = bytearray((len(rgb) // 3) * 2)
    j = 0
    for i in range(0, len(rgb), 3):
        v = ((rgb[i] & 0xF8) << 8) | ((rgb[i + 1] & 0xFC) << 3) | (rgb[i + 2] >> 3)
        out[j] = v & 0xFF
        out[j + 1] = (v >> 8) & 0xFF
        j += 2
    return bytes(out)


def _decode_pair(
    raw_img: bytes, np_size: int, thumb_size: int
) -> tuple[bytes, bytes] | None:
    try:
        from PIL import Image  # type: ignore[import-not-found]
    except ImportError:
        np = _sips_to_rgb565(raw_img, np_size)
        thumb = _sips_to_rgb565(raw_img, thumb_size) if np else None
        return (np, thumb) if np and thumb else None

    try:
        with Image.open(io.BytesIO(raw_img)) as im:
            w, h = im.size
            if w * h > 64 * 1024 * 1024:
                return None
            side = min(w, h)
            left, top = (w - side) // 2, (h - side) // 2
            box = (left, top, left + side, top + side)
            resample = getattr(Image, "Resampling", Image).LANCZOS
            rgb = im if im.mode == "RGB" else im.convert("RGB")

            def render(size: int) -> bytes:
                return _rgb_bytes_to_rgb565_le(
                    rgb.resize((size, size), resample, box=box).tobytes()
                )

            return render(np_size), render(thumb_size)
    except (OSError, ValueError, SyntaxError, Image.DecompressionBombError):
        return None


def _sips_to_rgb565(raw_img: bytes, size: int) -> bytes | None:
    # Fallback for macOS without Pillow: sips -> 24-bit BMP -> RGB565
    if sys.platform != "darwin":
        return None
    with tempfile.TemporaryDirectory(prefix="renew_art_") as td:
        src_p = Path(td) / "in.img"
        bmp_p = Path(td) / "out.bmp"
        src_p.write_bytes(raw_img)
        res = subprocess.run(
            [
                "sips",
                "-z",
                str(size),
                str(size),
                "-s",
                "format",
                "bmp",
                str(src_p),
                "--out",
                str(bmp_p),
            ],
            stdout=subprocess.DEVNULL,
            stderr=subprocess.DEVNULL,
            check=False,
        )
        if res.returncode != 0 or not bmp_p.is_file():
            return None
        bmp = bmp_p.read_bytes()
        if len(bmp) < 54 or bmp[:2] != b"BM":
            return None
        pix_off = struct.unpack_from("<I", bmp, 10)[0]
        bw, bh = struct.unpack_from("<ii", bmp, 18)
        bpp = struct.unpack_from("<H", bmp, 28)[0]
        if bw != size or abs(bh) != size or bpp not in (24, 32):
            return None
        stride = ((bw * (bpp // 8)) + 3) & ~3
        rgb = bytearray(size * size * 3)
        step = bpp // 8
        for y in range(size):
            src_y = (size - 1 - y) if bh > 0 else y
            row_off = pix_off + src_y * stride
            dst_row = y * size * 3
            for x in range(size):
                p = row_off + x * step
                rgb[dst_row + x * 3 + 0] = bmp[p + 2]
                rgb[dst_row + x * 3 + 1] = bmp[p + 1]
                rgb[dst_row + x * 3 + 2] = bmp[p + 0]
        return _rgb_bytes_to_rgb565_le(bytes(rgb))


def _art_candidates(
    blob: bytes,
    hdr: tuple[int, ...],
    album: tuple[int, ...],
    root: Path,
    tracks: Sequence[TrackInput] | None,
) -> Iterator[tuple[str, int, int]]:
    """Fast path: the RDB slice. Only inspect alternatives if it fails."""

    def text(offset: int) -> str:
        return _blob_cstr(blob, hdr[22], offset)

    preferred = (text(album[4]), album[5], album[6])
    if album[8] in (RDB_ART_EMBEDDED, RDB_ART_FOLDER) and album[4]:
        yield preferred
    dirs: dict[Path, None] = {}
    for pos in range(album[2], album[2] + album[3]):
        tid = _U32_STRUCT.unpack_from(blob, hdr[17] + pos * 4)[0]
        if tracks is not None:
            tr = tracks[tid]
            dirs[root / tr.path.lstrip("/").rpartition("/")[0]] = None
        else:
            row = _TRACK_STRUCT.unpack_from(blob, hdr[12] + tid * _TRACK_STRUCT.size)
            rel = text(row[0])
            path = (root / rel.lstrip("/")).resolve()
            if not path.is_relative_to(root):
                continue
            artist, title = text(row[3]), text(row[4])
            recovered = not path.is_file() and len(path.relative_to(root).parts) >= 3
            if recovered:
                # A stale scanner index may contain abbreviated directories.
                # Only recover by exact tags and original filename, never a
                # prefix, title-only match, or an arbitrary neighbouring album.
                if any(not s or "/" in s or s in (".", "..") for s in (artist, title)):
                    continue
                path = (path.parents[2] / artist / title / path.name).resolve()
                if not path.is_relative_to(root) or not path.is_file():
                    continue
                rel = _normalize_rel_posix(root, path)
            tr = extract_track_metadata(path, rel)
            if tr and any(
                (actual or recovered)
                and unicodedata.normalize("NFC", actual).casefold()
                != unicodedata.normalize("NFC", expected).casefold()
                for actual, expected in ((tr.album, title), (tr.album_artist, artist))
            ):
                continue
            dirs[path.parent] = None
        if tr and tr.art_kind == RDB_ART_EMBEDDED:
            candidate = (tr.art_path, tr.art_offset, tr.art_length)
            if candidate != preferred:
                yield candidate
    for directory in dirs:
        for rel, length in _folder_images(directory, root):
            if rel != preferred[0]:
                yield rel, 0, length


def _check_destination(base_dir: Path, destination: Path) -> None:
    path = destination.resolve()
    if path.is_relative_to(base_dir.resolve()) or any(
        p.lower() in (".rockbox", "ipod_control") for p in path.parts
    ):
        raise ValueError(
            "Stage database and cover output outside the source and system directories"
        )


def _cover_intact(path: Path, size: int) -> bool:
    try:
        return not path.is_symlink() and path.stat().st_size == 2 * size * size
    except FileNotFoundError:
        return False


def _export_art(
    blob: bytes,
    base_dir: Path,
    art_dir: Path,
    np_size: int,
    thumb_size: int,
    tracks: Sequence[TrackInput] | None = None,
    fill: bytearray | None = None,
) -> tuple[int, int]:
    hdr = _HEADER_STRUCT.unpack_from(blob)
    _check_destination(base_dir, art_dir)
    art_dir.mkdir(parents=True, exist_ok=True)
    exported = failed = 0
    root = base_dir.resolve()
    reserved = set()
    if fill is not None:
        for i in range(hdr[9]):
            old = _ALBUM_STRUCT.unpack_from(blob, hdr[15] + i * _ALBUM_STRUCT.size)
            if old[8] == RDB_ART_CACHE:
                reserved.add(old[5])
    extra_id = hdr[9]
    for album_id in range(hdr[9]):
        off = hdr[15] + album_id * _ALBUM_STRUCT.size
        album = _ALBUM_STRUCT.unpack_from(blob, off)
        cached = album[8] == RDB_ART_CACHE
        if cached:
            if fill is None:
                continue
            cache_id = album[5]
            if _cover_intact(art_dir / f"np_{cache_id}.565", np_size) and _cover_intact(
                art_dir / f"th_{cache_id}.565", thumb_size
            ):
                continue
        elif (album[8] == RDB_ART_NONE) != (fill is not None):
            continue
        else:
            cache_id = album_id
        if not cached and cache_id in reserved:
            while extra_id in reserved:
                extra_id += 1
            cache_id = extra_id
            extra_id += 1
        np_path, th_path = (
            art_dir / f"{prefix}_{cache_id}.565" for prefix in ("np", "th")
        )
        for rel, start, length in _art_candidates(blob, hdr, album, root, tracks):
            src = (root / rel.lstrip("/")).resolve()
            if not src.is_relative_to(root):
                continue
            try:
                if not start:
                    length = src.stat().st_size
                if length <= 0 or length > _MAX_ART_BYTES:
                    continue
                with src.open("rb") as f:
                    f.seek(start)
                    raw = f.read(length)
            except OSError:
                continue
            if len(raw) != length:
                continue
            if raw.startswith(b"\xff\x00\xd8"):
                raw = raw.replace(b"\xff\x00", b"\xff")
            images = _decode_pair(raw, np_size, thumb_size)
            if not images and start and b"\xff\x00" in raw:
                images = _decode_pair(
                    raw.replace(b"\xff\x00", b"\xff"), np_size, thumb_size
                )
            if not images:
                continue
            write_rdb_atomic(images[0], np_path)
            write_rdb_atomic(images[1], th_path)
            if fill is not None:
                # Keep track records, sort order and all old cache IDs intact.
                # RDB_ART_CACHE identifies the two verified files by ID only.
                fields = list(album)
                fields[4:7] = 0, cache_id, 0
                fields[8] = RDB_ART_CACHE
                _ALBUM_STRUCT.pack_into(fill, off, *fields)
            exported += 1
            break
        else:
            if fill is None:
                # A previous export may have assigned this number to a
                # different album. Never let those pixels mask a decode miss.
                np_path.unlink(missing_ok=True)
                th_path.unlink(missing_ok=True)
            failed += 1
    return exported, failed


def export_rgb565_art_cache(
    blob: bytes,
    base_dir: Path,
    art_dir: Path,
    np_size: int = 128,
    thumb_size: int = 40,
    *,
    tracks: Sequence[TrackInput] | None = None,
) -> tuple[int, int]:
    """Export paired RGB565 covers, falling back to other songs or folder art on failure."""
    return _export_art(blob, base_dir, art_dir, np_size, thumb_size, tracks)


def _fill_missing_art(
    blob: bytes, root: Path, art_dir: Path
) -> tuple[bytearray, int, int]:
    hdr = _HEADER_STRUCT.unpack_from(blob)
    if hdr[:4] != (RDB_MAGIC, RDB_VERSION, _HEADER_STRUCT.size, len(blob)) or hdr[
        4
    ] != rdb_compute_blob_crc(blob):
        raise ValueError("Expected an intact RDB1 seed database")
    updated = bytearray(blob)
    exp, fail = _export_art(blob, root, art_dir, 128, 40, fill=updated)
    _U32_STRUCT.pack_into(updated, 16, rdb_compute_blob_crc(updated))
    return updated, exp, fail


def main(argv: Sequence[str] | None = None) -> int:
    parser = argparse.ArgumentParser(
        description="Build RenewOS RDB1 flat binary music database (read-only scan)."
    )
    src = parser.add_mutually_exclusive_group(required=True)
    src.add_argument(
        "--volume",
        type=Path,
        help="Path to mounted iPod/Rockbox volume root (reads .rockbox/config.cfg).",
    )
    src.add_argument(
        "--root",
        type=Path,
        help="Path to music directory root to scan directly.",
    )
    parser.add_argument(
        "-o",
        "--output",
        type=Path,
        required=True,
        help="Output RDB1 database (e.g., library.db), outside the scanned tree.",
    )
    parser.add_argument(
        "--art-dir",
        type=Path,
        default=None,
        help="Dedicated RGB565 cover cache directory outside the scanned tree (np_<id>.565, th_<id>.565).",
    )
    parser.add_argument(
        "-q",
        "--quiet",
        action="store_true",
        help="Suppress summary output.",
    )

    parser.add_argument(
        "--fill-missing-art",
        type=Path,
        metavar="SEED",
        help="Preserve intact cover pairs, repair missing or truncated covers in --art-dir, "
        "and write the updated database to --output.",
    )
    args = parser.parse_args(argv)
    base_dir = args.volume if args.volume is not None else args.root
    try:
        _check_destination(base_dir, args.output)
        if args.art_dir:
            _check_destination(base_dir, args.art_dir)
    except ValueError as error:
        parser.error(str(error))
    art_msg = ""
    if args.fill_missing_art:
        if not args.art_dir or args.output.resolve() == args.fill_missing_art.resolve():
            parser.error(
                "--fill-missing-art requires --art-dir and a separate --output"
            )
        blob, exp, fail = _fill_missing_art(
            args.fill_missing_art.read_bytes(), base_dir, args.art_dir
        )
    else:
        tracks = scan_library(volume=args.volume, root=args.root)
        blob = build_rdb(tracks)
        if args.art_dir is not None:
            exp, fail = export_rgb565_art_cache(
                blob, base_dir, args.art_dir, tracks=tracks
            )
    write_rdb_atomic(blob, args.output)
    if args.art_dir is not None:
        art_msg = f"; art cache: {exp} exported, {fail} skipped"

    if not args.quiet:
        hdr = _HEADER_STRUCT.unpack_from(blob, 0)
        print(
            f"Wrote {args.output} ({len(blob)} bytes): "
            f"{hdr[6]} tracks, {hdr[7]} album artists, {hdr[8]} artists, "
            f"{hdr[9]} albums, {hdr[10]} genres (crc32=0x{hdr[4]:08x}){art_msg}"
        )
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
