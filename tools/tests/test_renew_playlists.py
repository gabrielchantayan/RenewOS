# SPDX-License-Identifier: GPL-3.0-only
import subprocess
import sys
import tempfile
import unittest
from pathlib import Path
from unittest.mock import patch

sys.path.insert(0, str(Path(__file__).resolve().parents[1]))
import renew_playlists as playlists

ROOT = Path(__file__).resolve().parents[2]


class PlaylistTests(unittest.TestCase):
    def setUp(self):
        temp = tempfile.TemporaryDirectory()
        self.addCleanup(temp.cleanup)
        self.host = Path(temp.name)
        self.ipod = self.host / "volume"
        self.ipod.mkdir()
        self.folder = self.ipod / playlists.DATA
        self.out = self.host / "export"
        self.seed = self.host / "Seed.m3u8"
        self.seed.write_text(
            "#EXTM3U\n/Music/A.mp3\n/Music/B-long.flac\n", encoding="utf-8"
        )

    def test_panel_import_edits_revalidation_and_torn_writes(self):
        playlists.import_files(self.ipod, [self.seed])
        fixture = Path(__file__).with_name("renew_playlists_host.c")
        exe = self.host / "sets"
        subprocess.run(
            [
                "cc",
                "-std=c11",
                "-O1",
                "-Wall",
                "-Wextra",
                "-Werror",
                "-fsanitize=undefined",
                "-fno-sanitize-recover=all",
                "-I",
                ROOT,
                "-I",
                ROOT / "rvx-sdk",
                "-I",
                ROOT / "renewos/lib",
                "-I",
                ROOT / "renewos/ui",
                ROOT / "renewos/lib/renew_db.c",
                fixture,
                "-o",
                exe,
            ],
            check=True,
        )
        subprocess.run([exe], cwd=self.folder, check=True)
        playlists.export_files(self.ipod, self.out)
        self.assertEqual(
            (self.out / "002 Z.m3u8").read_text(encoding="utf-8"),
            "#EXTM3U\n#PLAYLIST:Z\n#RENEWOS-SELECTED:1\n/Music/A.mp3\n"
            "/Music/B-long.flac\n/Music/A.mp3\n",
        )

    def test_export_import_duplicate_cursor_and_relative_paths(self):
        source = self.ipod / ".rockbox/playlists/legacy.m3u"
        source.parent.mkdir(parents=True)
        original = (
            "\ufeff#EXTM3U\r\n#PLAYLIST:../Mélange\r\n#RENEWOS-SELECTED:3\r\n"
            "../../Music/été.mp3\r\nD:\\Music\\two.mp3\r\n/Music/été.mp3\r\n"
        )
        source.write_bytes(original.encode())
        script = ROOT / "tools/renew_playlists.py"
        subprocess.run(
            [sys.executable, script, "import", self.ipod, self.seed, source], check=True
        )
        subprocess.run(
            [sys.executable, script, "export", self.ipod, self.out], check=True
        )
        self.assertEqual(source.read_bytes(), original.encode())
        migrated = self.out / "002 .._Mélange.m3u8"
        self.assertEqual(
            migrated.read_text(encoding="utf-8"),
            "#EXTM3U\n#PLAYLIST:../Mélange\n#RENEWOS-SELECTED:3\n"
            "/Music/été.mp3\n/Music/two.mp3\n/Music/été.mp3\n",
        )
        second = self.host / "second"
        second.mkdir()
        playlists.import_files(second, [migrated])
        playlists.export_files(second, self.host / "roundtrip")
        self.assertEqual(
            (self.host / "roundtrip/001 .._Mélange.m3u8").read_bytes(),
            migrated.read_bytes(),
        )

    def test_invalid_imports_and_interrupted_directory_switch_leave_old_version(self):
        playlists.import_files(self.ipod, [self.seed])
        other = self.host / "Other.m3u8"
        for text in (
            "../../outside.mp3",
            "#RENEWOS-SELECTED:2\n/a",
            "https://example.org/x",
            "#PLAYLIST:Seed\n/a",
            "#PLAYLIST:" + "a" * 64,
            "/b\0c",
        ):
            with self.subTest(text=text), self.assertRaises(ValueError):
                other.write_text(text, encoding="utf-8")
                playlists.import_files(self.ipod, [other])
        other.write_text("/new.mp3", encoding="utf-8")
        publish = playlists.publish

        def interrupt(path, data):
            if path.name in playlists.SLOTS:
                raise OSError("disk full")
            publish(path, data)

        with patch.object(playlists, "publish", interrupt), self.assertRaises(OSError):
            playlists.import_files(self.ipod, [other])
        playlists.export_files(self.ipod, self.out)
        self.assertEqual([f.name for f in self.out.iterdir()], ["001 Seed.m3u8"])

    def test_corruption_and_redirected_storage_fail_closed(self):
        playlists.import_files(self.ipod, [self.seed])
        (self.folder / playlists.stream_name(1)).write_bytes(b"bad")
        with self.assertRaises(ValueError):
            playlists.export_files(self.ipod, self.out)
        self.assertFalse(self.out.exists())
        (self.folder / playlists.SLOTS[1]).write_bytes(b"truncated")
        with self.assertRaises(ValueError):
            playlists.import_files(self.ipod, [self.seed])
        other = self.host / "redirected"
        other.mkdir()
        (other / "RenewOS").symlink_to(self.ipod / "RenewOS", target_is_directory=True)
        with self.assertRaises(ValueError):
            playlists.import_files(other, [self.seed])
