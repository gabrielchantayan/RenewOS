# SPDX-License-Identifier: GPL-3.0-only
"""Migrate RenewOS playlists between a mounted iPod and UTF-8 M3U files."""

import argparse
import os
import re
import struct
import tempfile
import zlib
from contextlib import ExitStack
from pathlib import Path

# RPL1: renewos/hal/renewos/sets.c. A path is a lookup key, never a host file.
DATA = Path("Reprise/Data/Extensions/renewos")
SLOTS = ("playlists.a", "playlists.b")
HEADER = struct.Struct("<4s4I")
ENTRY = struct.Struct("<64sIIIHH")
ORDINARY = 0xFFFF
CURSOR = "#RENEWOS-SELECTED:"


def storage(root):
    if not root.is_dir():
        raise ValueError(f"Not a mounted volume: {root}")
    folder = root
    for part in DATA.parts:
        folder /= part
        if folder.is_symlink():
            raise ValueError(f"Refusing redirected storage: {folder}")
    return folder


def read_file(path, limit):
    if path.is_symlink():
        raise ValueError(f"Refusing redirected file: {path}")
    with path.open("rb") as stream:
        return stream.read(limit + 1)


def check_text(text, maximum):
    if not text or len(text.encode()) > maximum or any(ord(c) < 32 for c in text):
        raise ValueError(f"Invalid playlist text or length: {text!r}")
    return text


def directory(folder):
    versions = []
    seen = False
    for slot, name in enumerate(SLOTS):
        try:
            raw = read_file(folder / name, HEADER.size + 65535 * ENTRY.size)
        except FileNotFoundError:
            continue
        seen = True
        if len(raw) < HEADER.size:
            continue
        magic, gen, count, retired, crc = HEADER.unpack_from(raw)
        if (
            magic != b"RPL1"
            or gen % 2 != slot
            or retired >= gen
            or count > 65535
            or len(raw) != HEADER.size + count * ENTRY.size
        ):
            continue
        clean = HEADER.pack(magic, gen, count, retired, 0)
        entries = memoryview(raw)[HEADER.size :]
        if zlib.crc32(entries, zlib.crc32(clean)) != crc:
            continue
        rows = list(ENTRY.iter_unpack(entries))
        if all(
            name[0]
            and not name[-1]
            and token <= gen
            and (not token or token != retired)
            and bool(token) == bool(n)
            and 3 * n <= size <= 258 * n
            and (selected == ORDINARY or selected < n)
            for name, token, size, _, n, selected in rows
        ):
            versions.append((gen, retired, rows))
    if seen and not versions:
        raise ValueError(
            "No intact RenewOS playlist directory; refusing to overwrite it"
        )
    return max(versions, default=(0, 0, []))


def title(row):
    return check_text(row[0].split(b"\0", 1)[0].decode(), 63)


def stream_name(token):
    return f"playlist-{token:08x}.paths"


def songs(folder, row):
    _, token, size, crc, count, _ = row
    if not count:
        return []
    raw = read_file(folder / stream_name(token), size)
    if len(raw) != size or zlib.crc32(raw) != crc or not raw.endswith(b"\0"):
        raise ValueError(f"Damaged path stream: {title(row)}")
    paths = raw[:-1].decode().split("\0")
    if len(paths) != count or not all(
        check_text(s, 257).startswith("/") and len(s) > 1 for s in paths
    ):
        raise ValueError(f"Invalid playlist entries: {title(row)}")
    return paths


def export_files(root, destination):
    folder = storage(root)
    _, _, rows = directory(folder)
    if destination.resolve().is_relative_to(root.resolve()):
        raise ValueError("Choose an export folder outside the mounted volume")
    if destination.exists() or destination.is_symlink():
        raise ValueError(f"Export directory already exists: {destination}")
    with tempfile.TemporaryDirectory(dir=destination.parent) as temp:
        stage = Path(temp) / "export"
        stage.mkdir()
        for index, row in enumerate(rows, 1):
            name = title(row)
            safe = re.sub(r'[\\/:*?"<>|]', "_", name)
            path = stage / f"{index:03d} {safe}.m3u8"
            with path.open("x", encoding="utf-8", newline="\n") as out:
                out.write(f"#EXTM3U\n#PLAYLIST:{name}\n")
                if row[-1] != ORDINARY:
                    out.write(f"{CURSOR}{row[-1] + 1}\n")
                for song in songs(folder, row):
                    out.write(song + "\n")
        stage.rename(destination)
    return len(rows)


def normalize(line, base):
    path = re.sub(r"^[A-Za-z]:(?=/)", "", line.replace("\\", "/"))
    if ":" in path or path.startswith("//"):
        raise ValueError(f"Not a volume path: {line!r}")
    parts = [] if path.startswith("/") else list(base)
    for part in path.split("/"):
        if part in ("", "."):
            continue
        if part == "..":
            if not parts:
                raise ValueError(f"Path escapes volume: {line!r}")
            parts.pop()
        else:
            parts.append(part)
    if not parts:
        raise ValueError(f"Empty track path: {line!r}")
    return check_text("/" + "/".join(parts), 257)


def parse_m3u(root, path):
    name = path.stem
    selected = ORDINARY
    tracks = bytearray()
    count = 0
    parent = path.resolve().parent
    base = parent.relative_to(root).parts if parent.is_relative_to(root) else ()
    with path.open(encoding="utf-8-sig") as stream:
        for line in stream:
            line = line.rstrip("\r\n")
            if line.startswith("#PLAYLIST:"):
                name = line[len("#PLAYLIST:") :]
            elif line.startswith(CURSOR):
                selected = int(line[len(CURSOR) :]) - 1
                if not 0 <= selected < ORDINARY:
                    raise ValueError(f"Invalid queue position: {path}")
            elif line and not line.startswith("#"):
                count += 1
                if count > 65535:
                    raise ValueError(f"More than 65535 tracks: {path}")
                tracks.extend(normalize(line, base).encode())
                tracks.append(0)
    if selected != ORDINARY and selected >= count:
        raise ValueError(f"Queue position outside playlist: {path}")
    return check_text(name, 63), tracks, count, selected


def publish(path, data):
    if path.is_symlink():
        raise ValueError(f"Refusing redirected file: {path}")
    temp = tempfile.NamedTemporaryFile(dir=path.parent, delete=False)
    try:
        with temp:
            temp.write(data)
            temp.flush()
            os.fsync(temp.fileno())
        os.replace(temp.name, path)
    finally:
        Path(temp.name).unlink(missing_ok=True)


def sync_folder(folder):
    if hasattr(os, "O_DIRECTORY"):
        fd = os.open(folder, os.O_RDONLY | os.O_DIRECTORY)
        try:
            os.fsync(fd)
        finally:
            os.close(fd)


def import_files(root, inputs):
    folder = storage(root)
    generation, retired, rows = directory(folder)
    # One directory switch for the whole batch. Reserve a new stream token
    # for each input, keeping the generation parity opposite the active slot.
    next_gen = generation + (len(inputs) | 1)
    if not inputs or len(rows) + len(inputs) > 65535 or next_gen > 0xFFFFFFFF:
        raise ValueError("Invalid playlist count or generation limit reached")
    names = {title(row).casefold() for row in rows}
    folder.mkdir(parents=True, exist_ok=True)
    with ExitStack() as rollback:
        for token, path in enumerate(inputs, generation + 1):
            name, data, count, selected = parse_m3u(root.resolve(), path)
            if name.casefold() in names:
                raise ValueError(f"Playlist name already exists: {name}")
            names.add(name.casefold())
            if count:
                target = folder / stream_name(token)
                publish(target, data)
                rollback.callback(target.unlink, missing_ok=True)
            rows.append(
                (
                    name.encode(),
                    token if count else 0,
                    len(data),
                    zlib.crc32(data),
                    count,
                    selected,
                )
            )
        raw = bytearray(HEADER.pack(b"RPL1", next_gen, len(rows), 0, 0))
        for row in rows:
            raw.extend(ENTRY.pack(*row))
        struct.pack_into("<I", raw, HEADER.size - 4, zlib.crc32(raw))
        sync_folder(folder)
        publish(folder / SLOTS[next_gen & 1], raw)
        rollback.pop_all()
    sync_folder(folder)
    if retired:
        (folder / stream_name(retired)).unlink(missing_ok=True)
    return len(inputs)


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    commands = parser.add_subparsers(dest="command", required=True)
    export = commands.add_parser(
        "export", help="write a new host directory of M3U8 playlists"
    )
    export.add_argument("volume", type=Path, help="mounted iPod root")
    export.add_argument("destination", type=Path)
    load = commands.add_parser(
        "import", help="add M3U8 playlists without replacing existing names"
    )
    load.add_argument("volume", type=Path, help="mounted iPod root")
    load.add_argument(
        "files",
        type=Path,
        nargs="+",
        help="relative tracks use the on-device playlist directory, or / for off-device files",
    )
    args = parser.parse_args()
    try:
        if args.command == "export":
            count = export_files(args.volume, args.destination)
        else:
            count = import_files(args.volume, args.files)
    except (ValueError, OSError) as exc:
        parser.error(str(exc))
    print(f"{args.command}: {count} playlists")


if __name__ == "__main__":
    main()
