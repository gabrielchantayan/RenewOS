# SPDX-License-Identifier: GPL-3.0-only

import hashlib
import json
import sys
import tempfile
import unittest
import zipfile
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parents[1]))
import bundle
import export_bundle
import installer_ci
import renew_release as release


class RenewReleaseTests(unittest.TestCase):
    def test_tag_order_and_resume(self):
        tags = ["v0.5.3", "v1.9", "v1.10", "v2.0.1", "v2.0-beta"]
        self.assertEqual(release.plan("hotfix", ["v0.5.3"], []), ("1.0", None, False))
        with self.assertRaisesRegex(ValueError, "installer 0.4.0"):
            release.plan("0.3", [], [])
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

    def test_updater_selects_the_signed_installers_not_the_portable_exe(self):
        with tempfile.TemporaryDirectory() as folder:
            root = Path(folder)
            for name in installer_ci.INSTALLERS:
                (root / name).write_text(name)
            feed = installer_ci.updater_feed(root, "org/app", "v1.10", "Changes")
            self.assertEqual(feed["version"], "1.10.0")
            prefix = (
                "https://github.com/org/app/releases/download/v1.10/renewos-installer_"
            )
            for target, suffix in (
                ("darwin-aarch64", "darwin_universal.app.tar.gz"),
                ("darwin-x86_64", "darwin_universal.app.tar.gz"),
                ("windows-x86_64", "windows_x64-setup.exe"),
                ("linux-x86_64", "linux_amd64.AppImage"),
            ):
                item = feed["platforms"][target]
                self.assertEqual(item["url"], prefix + suffix)
                self.assertEqual(
                    item["signature"], "renewos-installer_" + suffix + ".sig"
                )
            (root / "renewos-installer_linux_amd64.AppImage.sig").unlink()
            with self.assertRaisesRegex(ValueError, "missing installer"):
                installer_ci.updater_feed(root, "org/app", "v1.10", "Changes")

    def test_draft_must_still_match_reviewed_release(self):
        draft = {
            "draft": True,
            "tag_name": "v1.1",
            "body": "Changes",
            "assets": [{"name": "app.dmg", "digest": "sha256:123"}],
        }
        for change in (
            {"draft": False},
            {"tag_name": "v1.0"},
            {"body": "Other"},
            {"assets": []},
            {"assets": [{"name": "app.dmg", "digest": "sha256:456"}]},
        ):
            with self.subTest(change=change), self.assertRaises(ValueError):
                release.verify_draft(
                    draft | change, "v1.1", "Changes", {"app.dmg": "123"}
                )

    def test_stale_or_corrupt_embedded_package_blocks_publication(self):
        with tempfile.TemporaryDirectory() as folder:
            app = Path(folder)
            archive = app / "Contents/Resources/resources/renewos.zip"
            archive.parent.mkdir(parents=True)
            digest = hashlib.sha256(b"new").hexdigest()
            manifest = json.dumps(
                {
                    "schema": 2,
                    "purpose": "release",
                    "compatibility": {"target": "classic"},
                    "minimum_installer_version": bundle.MINIMUM_INSTALLER_VERSION,
                    "version": "1.0.0",
                    "components": {
                        group: {"format": fmt, "files": dict.fromkeys(paths, digest)}
                        for group, (fmt, paths) in export_bundle.COMPONENTS.items()
                    },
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
