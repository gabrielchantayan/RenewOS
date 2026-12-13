# SPDX-License-Identifier: GPL-3.0-only

import hashlib
import json
import sys
import tempfile
import unittest
import zipfile
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parents[1]))
import renew_release as release


class RenewReleaseTests(unittest.TestCase):
    def test_tag_order_and_resume(self):
        tags = ["v0.5.3", "v1.9", "v1.10", "v2.0.1", "v2.0-beta"]
        self.assertEqual(release.plan("hotfix", ["v0.5.3"], []), ("1.0", None, False))
        self.assertEqual(release.plan("hotfix", tags, []), ("1.11", "1.10", False))
        self.assertEqual(release.plan("next", tags, []), ("2.0", "1.10", False))
        self.assertEqual(release.plan("2.4", tags, []), ("2.4", "1.10", False))
        for request in ("hotfix", "1.10"):
            self.assertEqual(
                release.plan(request, tags, ["v1.10"]), ("1.10", "1.9", True)
            )
        for request in ("1.10", "1.8", "2.0.0", "2.01", "v2.0", "2", "2.0-rc"):
            with self.subTest(request=request), self.assertRaises(ValueError):
                release.plan(request, tags, [])

    def test_only_current_sections_in_notes_and_correct_compare_link(self):
        text = """# Changelog

## [Unreleased]

## [1.1] - 2026-01-08

### Added

- Album playback.

### Fixed

- Missing artwork after reboot.

## [1.0] - 2025-12-31

### Added

- Playback.

[1.1]: https://github.com/org/app/compare/v1.0...v1.1
"""
        notes = release.release_notes(text, "1.1", "1.0", "org/app")
        self.assertIn("compare/v1.0...v1.1", notes)
        self.assertIn("Album playback.", notes)
        self.assertIn("Missing artwork after reboot.", notes)
        self.assertNotIn("- Playback.", notes)
        for before, after in (
            ("### Added", "### Commits"),
            ("### Fixed", "### Added"),
            ("- Album playback.", ""),
            ("2026-01-08", "2026-02-31"),
            ("compare/v1.0", "compare/v0.9"),
        ):
            with self.subTest(before=before), self.assertRaises(ValueError):
                release.release_notes(
                    text.replace(before, after), "1.1", "1.0", "org/app"
                )

    def test_stale_or_corrupt_embedded_package_blocks_publication(self):
        with tempfile.TemporaryDirectory() as folder:
            app = Path(folder)
            archive = app / "Contents/Resources/resources/renewos.zip"
            archive.parent.mkdir(parents=True)
            digest = hashlib.sha256(b"new").hexdigest()
            manifest = json.dumps(
                {
                    "version": "1.0.0",
                    "components": {"renewos_assets": {"files": {"renewos": digest}}},
                    "assets": {digest: {"bytes": 3}},
                }
            ).encode()
            with zipfile.ZipFile(archive, "w") as package:
                package.writestr("manifest.json", manifest)
                package.writestr(f"{digest}.blob", b"old")
            with self.assertRaisesRegex(ValueError, "corrupt asset"):
                release.check_installer(app, manifest, "1.0")
            with self.assertRaisesRegex(ValueError, "different bundle"):
                release.check_installer(app, b"{}", "1.0")
            with self.assertRaisesRegex(ValueError, "tagged RenewOS"):
                release.check_installer(app, manifest, "1.1")
