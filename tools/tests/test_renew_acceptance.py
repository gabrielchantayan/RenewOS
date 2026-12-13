# SPDX-License-Identifier: GPL-3.0-only
import json
import struct
import subprocess
import sys
import tempfile
import unittest
import zlib
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parents[1]))

import release_assets
import renew_acceptance as acceptance


def capture(shade, width=320):
    def chunk(tag, data):
        return (
            struct.pack(">I", len(data))
            + tag
            + data
            + struct.pack(">I", zlib.crc32(tag + data))
        )

    return (
        b"\x89PNG\r\n\x1a\n"
        + chunk(b"IHDR", struct.pack(">IIBBBBB", width, 240, 8, 0, 0, 0, 0))
        + chunk(b"IDAT", zlib.compress((b"\0" + bytes([shade]) * width) * 240))
        + chunk(b"IEND", b"")
    )


class RenewAcceptanceTests(unittest.TestCase):
    def test_promotion_requires_the_exact_artifact_and_each_distinct_observation(self):
        with tempfile.TemporaryDirectory() as temp:
            root = Path(temp).resolve()
            built, ui = root / "classic", root / "Reprise"
            paths = {
                "osos_recipe": built / "osos.json",
                "osos_data": built / "osos.data",
                "appearance": ui / "Extensions.disabled/appearance.rvx",
                "theme": ui / "Themes/renew-dark.rvt",
            }
            record = {"schema": 1, "artifacts": {}, "results": {}}
            for name, path in paths.items():
                path.parent.mkdir(exist_ok=True, parents=True)
                path.write_text(name)
                record["artifacts"][name] = acceptance.sha256(path)

            for i, name in enumerate((*acceptance.SCREENS, *acceptance.CHECKS)):
                path = root / (
                    name + (".png" if name in acceptance.SCREENS else ".txt")
                )
                path.write_bytes(
                    capture(i) if name in acceptance.SCREENS else name.encode()
                )
                record["results"][name] = {
                    "status": "pass",
                    "observed": name,
                    "file": path.name,
                    "sha256": acceptance.sha256(path),
                }

            record_path = root / "device.json"

            hashes = record["artifacts"]
            hashes["renewos"] = "a" * 64
            components = {
                "osos": {
                    "files": {
                        "recipe": hashes["osos_recipe"],
                        "data": hashes["osos_data"],
                    }
                },
                "extensions": {"files": {}},
                "renewos_assets": {
                    "format": "renewos-assets",
                    "files": {"theme": hashes["theme"], "renewos": hashes["renewos"]},
                },
            }

            def verify():
                record_path.write_text(json.dumps(record))
                acceptance.verify_device_evidence(
                    record_path, built, ui, {"components": components}
                )

            verify()
            results = record["results"]
            shell = results["home"]
            original = results["settings"]
            for entry, error in (
                ({**original, "status": "blocked"}, "Missing passing.*settings"),
                ({**original, "observed": " "}, "Missing observation.*settings"),
                ({**original, "file": "../outside.png"}, "out-of-tree.*settings"),
                ({**original, "sha256": "old"}, "file changed.*settings"),
                (shell, "distinct native.*settings"),
            ):
                with self.subTest(error=error):
                    results["settings"] = entry
                    with self.assertRaisesRegex(ValueError, error):
                        verify()
            results["settings"] = original
            wrong_size = root / "wrong.png"
            wrong_size.write_bytes(capture(4, 319))
            results["settings"] = {
                **original,
                "file": wrong_size.name,
                "sha256": acceptance.sha256(wrong_size),
            }
            with self.assertRaisesRegex(ValueError, "distinct native.*settings"):
                verify()
            results["settings"] = original
            for name, path in paths.items():
                with self.subTest(artifact=name):
                    path.write_text("rebuilt")
                    with self.assertRaisesRegex(ValueError, f"different bytes: {name}"):
                        verify()
                    path.write_text(name)

    def test_requires_all_device_checks_and_the_actual_packaged_extensions(self):
        with tempfile.TemporaryDirectory() as temp:
            root = Path(temp).resolve()
            built, ui = root / "classic", root / "Reprise"
            paths = {
                "osos_recipe": built / "osos.json",
                "osos_data": built / "osos.data",
                "appearance": ui / "Extensions.disabled/appearance.rvx",
                "theme": ui / "Themes/renew-dark.rvt",
            }
            for name, path in paths.items():
                path.parent.mkdir(exist_ok=True, parents=True)
                path.write_text(name)
            hashes = {name: acceptance.sha256(path) for name, path in paths.items()}
            extras = {
                name.replace("-", "_"): str(i) * 64
                for i, name in enumerate(acceptance.core_extensions.RENEW_EXTRAS)
            }
            core = {"album_artists": "f" * 64}
            manifest = {
                "components": {
                    "osos": {
                        "files": {
                            "recipe": hashes["osos_recipe"],
                            "data": hashes["osos_data"],
                        }
                    },
                    "extensions": {"files": core},
                    "renewos_assets": {
                        "format": "renewos-assets",
                        "files": {**extras, "theme": hashes["theme"]},
                    },
                }
            }
            results = {}
            for i, name in enumerate((*acceptance.SCREENS, *acceptance.CHECKS)):
                path = root / name
                path.write_bytes(
                    capture(i) if name in acceptance.SCREENS else name.encode()
                )
                results[name] = {
                    "status": "pass",
                    "observed": name,
                    "file": path.name,
                    "sha256": acceptance.sha256(path),
                }
            record = root / "device.json"

            def verify():
                record.write_text(
                    json.dumps({"schema": 1, "artifacts": hashes, "results": results})
                )
                acceptance.verify_device_evidence(record, built, ui, manifest)

            with self.assertRaisesRegex(ValueError, "different bytes: album_artists"):
                verify()
            hashes.update(core | extras)
            verify()
            files = manifest["components"]["renewos_assets"]["files"]
            shell = files.pop("renewos")
            with self.assertRaisesRegex(ValueError, "Unknown RenewOS evidence target"):
                verify()
            files["renewos"] = shell
            for key in core | extras | {"appearance": ""}:
                previous = hashes.pop(key)
                with self.assertRaisesRegex(ValueError, f"different bytes: {key}"):
                    verify()
                hashes[key] = previous
            for key in (
                "cover_flow_glide",
                "cold_boot",
                "native_flac",
                "debug_restart",
            ):
                previous = results.pop(key)
                with self.assertRaisesRegex(ValueError, f"Missing passing.*{key}"):
                    verify()
                results[key] = previous
            (ui / "Extensions").mkdir()
            (ui / "Extensions/appearance.rvx").write_text("appearance")
            with self.assertRaisesRegex(ValueError, "must be disabled"):
                verify()
            package = built / "package"
            package.mkdir()
            (package / "manifest.json").write_text(json.dumps(manifest))
            with self.assertRaisesRegex(ValueError, "Signing RenewOS requires"):
                release_assets.collect(root, root / "assets", None, None, None, "1.0.0")

    def test_tagged_fork_cannot_skip_evidence(self):
        release = Path(__file__).resolve().parents[1] / "release.py"
        for flags, error in (
            (
                ["--tag", "v0.4.0", "--renew-ui-dir", "unused"],
                "Tagged RenewOS publication requires",
            ),
            (["--renew-device-evidence", "unused.json"], "requires --renew-ui-dir"),
        ):
            result = subprocess.run(
                [sys.executable, str(release), *flags], capture_output=True, text=True
            )
            self.assertEqual(result.returncode, 2, result.stderr)
            self.assertIn(error, result.stderr)
