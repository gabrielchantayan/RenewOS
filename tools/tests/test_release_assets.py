# SPDX-License-Identifier: GPL-3.0-only
"""RenewOS export, signed release layout and incomplete-release rejection."""

import hashlib
import json
import os
import shutil
import struct
import subprocess
import sys
import tarfile
import tempfile
import unittest
import zipfile
from pathlib import Path
from unittest.mock import patch

sys.path.insert(0, str(Path(__file__).resolve().parents[1]))
sys.path.insert(0, str(Path(__file__).resolve().parent))

import bundle
import core_extensions
import export_bundle
import installer_ci
import release as firmware_release
import release_assets as release
from renew_acceptance import candidate_identity
from system_fixture import write_optional, write_system


def export_fixture(root, ui):
    built = root / "classic"
    built.mkdir(parents=True, exist_ok=True)
    helper = built / "helper"
    helper.mkdir(exist_ok=True)
    fixture = release.ROOT / "usb-helper/tests/fixtures"
    shutil.copyfile(fixture / "upload.dfu", helper / "upload.dfu")
    descriptor = json.loads((fixture / "manifest.json").read_text())
    descriptor.update(
        extension_inventory=True, batch_upload=True, renewos_migration=True
    )
    (helper / "manifest.json").write_text(json.dumps(descriptor))
    system = write_system(ui / "System/system.rsi")
    write_optional(ui)
    (ui / "Themes").mkdir(exist_ok=True)
    (ui / "Themes/renew-dark.rvt").write_bytes(b"public theme")
    # Recipe contents are opaque to the exporter except for the system index.
    with system.open("rb") as stream:
        table = stream.read(core_extensions.INDEX_SIZE)
    (built / "osos.data").write_bytes(b"resident" + table + b"trailer")
    for name in ("osos.json", "companion.json", "companion.data"):
        (built / name).write_text(name)
    code = b"bootloader"
    (built / "bootloader-ipod6g.ipod").write_bytes(
        struct.pack(">I", 71 + sum(code)) + b"ip6g" + code
    )
    nor = bytearray(0x310 + 0x800)
    nor[:8] = b"87021.0\x03"
    nor[0x310:0x318] = b"87021.0\x02"
    struct.pack_into("<I", nor, 0x310 + 12, 16)
    (built / "install-rockbox-cfw.dfu").write_bytes(nor + code.ljust(16, b"\0"))
    (built / "uninstall-rockbox-cfw.dfu").write_bytes(b"uninstaller")
    with patch.object(export_bundle, "PUBLIC_RENEW_UI", ui):
        export_bundle.export(
            built,
            helper,
            "1.2.0",
            bundle.MINIMUM_INSTALLER_VERSION,
            built / "package",
        )
    for name in (
        "renewos-source.tar.gz",
        "rockbox-source.tar.gz",
        f"{release.sdk_name()}.tar.gz",
    ):
        (root / name).write_bytes(b"test source archive")
    target = Path(os.environ.get("CARGO_TARGET_DIR", release.ROOT / "host/target"))
    cli = target / "debug/renewos"
    seed, key = root / "seed", root / "key"
    seed.write_text("17" * 32)
    report = release.invoke(
        cli, "sign", "--directory", built / "package", "--seed", seed
    )
    key.write_text(report["public_key"])
    (built / "package/manifest.json.sig").unlink()
    return cli, seed, key


def collect_fixture(root, ui, output, inputs, version="1.2.0", evidence=None):
    # Substitute the checkout boundary only; rehash the staged package and all
    # build inputs on every invocation, and use real signing and verification.
    def identify(built, public, package, tag):
        return candidate_identity(built, public, package, tag, "abcdef12" + "0" * 32)

    with (
        patch.object(release, "PUBLIC_RENEW_UI", ui),
        patch.object(release, "renew_candidate", identify),
    ):
        release.collect(root, output, *inputs, version, renew_device_evidence=evidence)


class SdkArchiveTests(unittest.TestCase):
    def test_local_archive_uses_worktree_sources_without_generated_files(self):
        with tempfile.TemporaryDirectory() as folder:
            root = Path(folder)
            subprocess.run(["git", "init", "-q", root], check=True)
            (root / ".gitignore").write_text("__pycache__/\n")
            sdk = root / "rvx-sdk"
            sdk.mkdir()
            (sdk / "rv_firmware.mk").write_text("RV_API := 2.20\n")
            (sdk / "rv_api.h").write_bytes(b"worktree API")
            for generated in (
                "__pycache__/rvx.pyc",
                "examples/hello/build/manifest.mk",
                "hello.rvx",
                "system.rsm",
            ):
                path = sdk / generated
                path.parent.mkdir(parents=True, exist_ok=True)
                path.write_bytes(b"generated")
            with patch.object(firmware_release, "ROOT", root):
                firmware_release.archive_sdk(root, None)
                name = firmware_release.sdk_name()
            with tarfile.open(root / f"{name}.tar.gz") as archive:
                self.assertEqual(
                    archive.getnames(), [f"{name}/rv_api.h", f"{name}/rv_firmware.mk"]
                )
                self.assertEqual(
                    archive.extractfile(f"{name}/rv_api.h").read(), b"worktree API"
                )


class ReleaseAssetsTests(unittest.TestCase):
    def setUp(self):
        self.temporary = tempfile.TemporaryDirectory()
        self.addCleanup(self.temporary.cleanup)
        self.root = Path(self.temporary.name).resolve()
        self.ui = self.root / "RenewOS"
        self.directory = self.root / "build"
        self.output = self.root / "assets"
        self.inputs = export_fixture(self.directory, self.ui)
        self.built = self.directory / "classic"
        self.receipt = self.built / "accepted.json"
        self.candidate = candidate_identity(
            self.built, self.ui, self.built / "package", "v1.2", "abcdef12" + "0" * 32
        )
        self.receipt.write_text(json.dumps({"candidate": self.candidate}))

    def collect(self, version="1.2.0"):
        collect_fixture(self.directory, self.ui, self.output, self.inputs, version)

    def test_signed_release_blobs_and_zip_manifest_match(self):
        self.collect()
        raw = (self.output / "classic-manifest.json").read_bytes()
        manifest = json.loads(raw)
        self.assertEqual(manifest["compatibility"]["target"], "classic")
        self.assertEqual(manifest["minimum_installer_version"], "0.4.0")
        components = manifest["components"]
        self.assertEqual(components["renewos_assets"]["format"], "renewos-system-v1")
        self.assertEqual(
            set(components["renewos_assets"]["files"]), {"system", "theme"}
        )
        self.assertEqual(
            set(components["extensions"]["files"]), {"homebrew", "iap_auth_bypass"}
        )
        hashes = set(manifest["assets"])
        with zipfile.ZipFile(self.output / "renewos-classic.zip") as archive:
            self.assertEqual(archive.read("manifest.json"), raw)
            self.assertEqual(
                archive.read("manifest.json.sig"),
                (self.output / "classic-manifest.json.sig").read_bytes(),
            )
            extracted = self.root / "classic"
            archive.extractall(extracted)
        cli, _, key = self.inputs
        release.invoke(cli, "inspect", "--directory", extracted, "--key", key)
        self.assertFalse((self.built / "package/manifest.json.sig").exists())
        self.assertEqual({p.stem for p in self.output.glob("*.blob")}, hashes)
        self.assertTrue((self.output / f"{release.sdk_name()}.tar.gz").is_file())
        lines = (self.output / "SHA256SUMS").read_text().splitlines()
        self.assertEqual(len(lines), len(list(self.output.iterdir())) - 1)
        for line in lines:
            digest, name = line.split("  ")
            self.assertEqual(
                hashlib.sha256((self.output / name).read_bytes()).hexdigest(), digest
            )

    def test_installer_stages_only_the_signed_public_package(self):
        self.collect()
        package = self.output / installer_ci.FIRMWARE
        for target, expected in (
            ("x86_64-unknown-linux-gnu", ["resources/renewos.zip"]),
            ("x86_64-pc-windows-msvc", []),
        ):
            source = self.root / target
            tauri = source / "src-tauri"
            tauri.mkdir(parents=True)
            for name in (
                "package.json",
                "src-tauri/Cargo.toml",
                "src-tauri/Cargo.lock",
                "src-tauri/tauri.conf.json",
            ):
                shutil.copyfile(installer_ci.SOURCE / name, source / name)
            with (
                self.subTest(target=target),
                patch.object(installer_ci, "SOURCE", source),
            ):
                digest = installer_ci.prepare(
                    package, release.sha256(package), "v1.2", "public", target
                )
                self.assertEqual(digest, self.candidate["artifacts"]["manifest"])
                self.assertEqual(
                    release.sha256(tauri / installer_ci.PUBLIC_RESOURCE),
                    release.sha256(package),
                )
                config = json.loads((tauri / "tauri.conf.json").read_text())
                self.assertEqual(config["version"], "1.2.0")
                self.assertEqual(config["bundle"]["resources"], expected)
                self.assertTrue(config["bundle"]["createUpdaterArtifacts"])

    def test_failed_collection_leaves_no_partial_release(self):
        with self.assertRaisesRegex(ValueError, "identity mismatch"):
            self.collect("1.3.0")
        self.assertFalse(self.output.exists())
        (self.built / "package/manifest.json").unlink()
        with self.assertRaises(ValueError):
            self.collect()
        self.assertFalse(self.output.exists())

    def test_receipt_is_bound_even_without_device_evidence(self):
        for change in ({"tag": None}, {"tag": "v1.2.0"}, {"commit": "0" * 40}):
            self.receipt.write_text(json.dumps({"candidate": self.candidate | change}))
            with (
                self.subTest(change=change),
                self.assertRaisesRegex(ValueError, "receipt"),
            ):
                self.collect()
        self.receipt.write_text(json.dumps({"candidate": self.candidate}))
        (self.ui / "System/system.rsi").write_bytes(b"different build")
        with self.assertRaisesRegex(ValueError, "Different bytes"):
            self.collect()
        self.assertFalse(self.output.exists())

    def test_export_rejects_mismatched_embedded_system_table(self):
        data = self.built / "osos.data"
        changed = bytearray(data.read_bytes())
        changed[len(b"resident") + core_extensions.INDEX_SIZE - 1] ^= 1
        data.write_bytes(changed)
        with (
            patch.object(export_bundle, "PUBLIC_RENEW_UI", self.ui),
            self.assertRaisesRegex(ValueError, "does not pin"),
        ):
            export_bundle.export(
                self.built,
                self.built / "helper",
                "1.2.0",
                bundle.MINIMUM_INSTALLER_VERSION,
                self.output,
            )
        self.assertFalse(self.output.exists())


if __name__ == "__main__":
    unittest.main()
