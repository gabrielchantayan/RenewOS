# SPDX-License-Identifier: GPL-3.0-only
"""Regression checks for dependency and release output preservation."""

import hashlib
import subprocess
import sys
import tempfile
import unittest
from pathlib import Path
from unittest.mock import patch

sys.path.insert(0, str(Path(__file__).resolve().parents[1]))
import release
import setup


class BuildTests(unittest.TestCase):
    def test_release_replaces_owned_artifacts_and_preserves_device_builds(self):
        with tempfile.TemporaryDirectory() as directory:
            root = Path(directory)
            output, destination = root / "output", root / "build"
            output.mkdir()
            destination.mkdir()
            (destination / "MB565").mkdir()
            (destination / "MB565/renewos.bin").write_bytes(b"keep")
            (destination / "renewos.zip").write_bytes(b"old")
            (output / "renewos.zip").write_bytes(b"new")
            (output / "package").mkdir()
            (output / "package/manifest.json").write_bytes(b"manifest")
            (destination / "package").symlink_to(destination / "MB565")
            with self.assertRaises(ValueError):
                release.publish(output, destination)
            self.assertEqual((destination / "renewos.zip").read_bytes(), b"old")
            (destination / "package").unlink()
            rename = Path.rename

            def fail_package(source, target):
                if source.parent.name == "incoming" and source.name == "package":
                    raise OSError("publication interrupted")
                return rename(source, target)

            with patch.object(Path, "rename", fail_package), self.assertRaises(OSError):
                release.publish(output, destination)
            self.assertEqual((destination / "renewos.zip").read_bytes(), b"old")
            self.assertFalse((destination / "package").exists())
            release.publish(output, destination)
            self.assertEqual((destination / "renewos.zip").read_bytes(), b"new")
            self.assertEqual((destination / "MB565/renewos.bin").read_bytes(), b"keep")
            self.assertEqual(
                (destination / "package/manifest.json").read_bytes(), b"manifest"
            )

    def test_boot_patch_applies_and_upgrades_only_known_preimages(self):
        # Keep both the pinned checkout and any local changes out of the test.
        source = setup.ROOT / "vendor/rockbox"
        if not (source / ".git").exists():
            self.skipTest("needs pinned Rockbox objects")
        boot_patch = setup.ROOT / "patches/rockbox/0001-cfw-file-boot.patch"
        with tempfile.TemporaryDirectory() as temporary:
            repo = Path(temporary) / "rockbox"
            subprocess.run(
                ["git", "clone", "-q", "--shared", "--no-checkout", source, repo],
                check=True,
            )
            for name in (
                "bootloader/SOURCES",
                "bootloader/ipod-s5l87xx.c",
                "firmware/target/arm/s5l8702/boot.lds",
            ):
                target = repo / name
                target.parent.mkdir(parents=True, exist_ok=True)
                target.write_bytes(
                    subprocess.check_output(["git", "-C", repo, "show", f"HEAD:{name}"])
                )
            setup.git(repo, "apply", str(boot_patch))
            self.assertTrue(setup.patch_applied(repo, boot_patch))

            # A locally changed file blocks the entire transition, then
            # recovery can resume if one file was replaced before power loss.
            caller, reader = map(repo.joinpath, setup._PREVIOUS_BOOT_FILES)
            updated = caller.read_bytes()
            old = {caller: b"prior caller\n", reader: b"prior file reader\n"}
            previous = {
                str(path.relative_to(repo)): hashlib.sha256(data).hexdigest()
                for path, data in old.items()
            }
            caller.write_bytes(old[caller])
            reader.write_bytes(b"local edits\n")
            self.assertFalse(setup._upgrade_boot_patch(repo, boot_patch, previous))
            self.assertEqual(caller.read_bytes(), old[caller])
            self.assertEqual(reader.read_bytes(), b"local edits\n")
            reader.write_bytes(old[reader])
            self.assertTrue(setup._upgrade_boot_patch(repo, boot_patch, previous))
            self.assertEqual(caller.read_bytes(), updated)
            self.assertTrue(setup.patch_applied(repo, boot_patch))
            caller.write_bytes(old[caller])
            self.assertTrue(setup._upgrade_boot_patch(repo, boot_patch, previous))
            self.assertTrue(setup.patch_applied(repo, boot_patch))

    def test_dependency_check_requires_the_patch_and_prepare_can_apply_it(self):
        with (
            tempfile.TemporaryDirectory() as directory,
            patch.object(setup, "ROOT", Path(directory)),
        ):
            root = Path(directory)
            repo = root / "vendor/upstream"
            repo.mkdir(parents=True)
            subprocess.run(["git", "init", "-q", str(repo)], check=True)
            source = repo / "source.c"
            source.write_text("original\n")
            setup.git(repo, "add", "source.c")
            setup.git(
                repo,
                "-c",
                "user.name=Test",
                "-c",
                "user.email=test@example.invalid",
                "commit",
                "-qm",
                "baseline",
            )
            source.write_text("patched\n")
            (root / "change.patch").write_text(setup.git(repo, "diff"))
            source.write_text("original\n")
            spec = {
                "commit": setup.git(repo, "rev-parse", "HEAD").strip(),
                "patches": ["change.patch"],
            }
            with self.assertRaisesRegex(ValueError, "required patch"):
                setup.verify("upstream", spec)
            setup.prepare("upstream", spec)
            self.assertEqual(setup.verify("upstream", spec), repo)
            source.write_text("unrelated edit\n")
            with self.assertRaisesRegex(ValueError, "required patch"):
                setup.verify("upstream", spec)
            self.assertEqual(source.read_text(), "unrelated edit\n")
