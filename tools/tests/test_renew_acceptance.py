# SPDX-License-Identifier: GPL-3.0-only
import copy
import hashlib
import json
import struct
import subprocess
import sys
import tempfile
import unittest
import zlib
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parents[1]))
sys.path.insert(0, str(Path(__file__).resolve().parent))

import bundle
import release_assets
import renew_acceptance as acceptance
from test_release_assets import collect_fixture, export_fixture


def digest(text):
    return hashlib.sha256(text.encode()).hexdigest()


def capture(shade, width=320, level=1):
    def chunk(tag, data):
        return (
            struct.pack(">I", len(data))
            + tag
            + data
            + struct.pack(">I", zlib.crc32(tag + data))
        )

    scanline = b"\0" + bytes((shade, 23, 42)) * (width - 1) + b"\x86\x42\x91"
    return (
        b"\x89PNG\r\n\x1a\n"
        + chunk(b"IHDR", struct.pack(">IIBBBBB", width, 240, 8, 2, 0, 0, 0))
        + chunk(b"IDAT", zlib.compress(scanline * 240, level))
        + chunk(b"IEND", b"")
    )


def attachment(path):
    return {"file": path.name, "sha256": acceptance.sha256(path)}


def package_files(built, ui):
    return {
        "extensions": (
            "renewos-core-extensions",
            {
                "homebrew": ui / "Extensions/homebrew.rvx",
                "iap_auth_bypass": ui / "Extensions/iap-auth-bypass.rvx",
            },
        ),
        "renewos_assets": (
            "renewos-system-v1",
            {
                "system": ui / "System/system.rsi",
                "theme": ui / "Themes/renew-dark.rvt",
            },
        ),
        "osos": (
            "reprise-osos-recipe-v2",
            {"recipe": built / "osos.json", "data": built / "osos.data"},
        ),
        "companion": (
            "reprise-companion-recipe-v2",
            {"recipe": built / "companion.json", "data": built / "companion.data"},
        ),
        "nor": (
            "reprise-nor-template-v1",
            {
                "image": built / "install-rockbox-cfw.dfu",
                "descriptor": built / "nor.json",
                "uninstaller": built / "uninstall-rockbox-cfw.dfu",
            },
        ),
        "usb_helper": (
            "reprise-upload-v3",
            {
                "image": built / "helper/upload.dfu",
                "descriptor": built / "helper/manifest.json",
            },
        ),
    }


def device_facts(candidate, components):
    artifacts = candidate["artifacts"]
    assets = components["renewos_assets"]["files"]
    managed = {
        **assets,
        "osos": digest("installed"),
        "loader": digest("loader"),
        "active": digest("marker"),
    }
    prior = {key: digest("old " + key) for key in (*managed, "homebrew")}
    migrated = {key: digest(key) for key in ("settings", "playlists", "themes")}
    legacy = migrated | {"reprise": digest("reprise"), "revola": digest("revola")}
    mixed = {
        key: digest("combined " + key)
        for key in ("music", "apple_index", "rockbox", "markers", "playlists")
    }
    original = {
        "music": digest("automatic_rockbox_library"),
        "apple_index": digest(""),
        **{
            key: digest(key)
            for key in ("rockbox", "markers", "playlists", *acceptance.CODECS)
        },
    }
    transfer = {
        "bytes": 16,
        "written_sha256": digest("probe"),
        "readback_sha256": digest("probe"),
    }
    facts = {
        "cold_boot": {
            "events": ["power_off", "physical_power_on", "renewos_home"],
            "readback_osos": digest("installed"),
            "readback_system": artifacts["system"],
            "installed_extensions": [],
        },
        "zero_extensions": {
            "installed_extensions": [],
            "readback": managed.copy(),
            "events": [
                "cold_boot",
                "renewos_home",
                "browse",
                "play",
                "settings",
                "artwork",
                "cover_flow",
                "change_theme",
                "classic",
                "renewos",
            ],
        },
        "legacy_migration": {
            "before": legacy,
            "after": legacy.copy(),
            "migrated": migrated,
            "readback_system": artifacts["system"],
            "booted_home": True,
        },
        "interrupted_upgrade": {
            "staged_system": artifacts["system"],
            "recovered_readback": prior.copy(),
            "events": ["stage", "interrupt", "restart", "recover", "prior_home"],
        },
        "combined_library": {
            "before": mixed,
            "after": mixed.copy(),
            "library_sha256": mixed["music"],
            "apple_tracks": 250,
            "shared_tracks": 60,
            "visible_tracks": 310,
            "automatic": True,
            "roots_and_markers_honored": True,
            "copied_tracks": 0,
            "transcoded_tracks": 0,
        },
        "debug_restart": {"boot_sequences": [140, 141, 142]},
        "debug_put_readback": transfer,
        "usb_mass_storage": {
            **transfer,
            "events": ["host_mount_rw", "write", "readback", "eject", "renewos_home"],
        },
        "rollback": {
            "from_osos": digest("installed"),
            "backup": {key: prior[key] for key in managed},
            "restored_readback": prior.copy(),
            "prior_core": 321,
            "restored_core": 321,
            "booted_home": True,
            "events": ["restore", "readback", "eject", "restart", "prior_home"],
            "kernel_panics": 0,
        },
        "automatic_rockbox_library": {
            "apple_tracks": 0,
            "shared_tracks": 8160,
            "visible_tracks": 8160,
            "automatic": True,
            "roots_and_markers_honored": True,
            "library_sha256": original["music"],
            "copied_tracks": 0,
            "transcoded_tracks": 0,
        },
        "original_files_unchanged": {"before": original, "after": original.copy()},
        "fullscreen_and_clock": {
            "fullscreen": True,
            "start_minute": 32,
            "end_minute": 36,
        },
        "lossless_format_badge": {k: k in ("flac", "alac") for k in acceptance.CODECS},
        "seek_and_transport": {
            "before_ms": 1000,
            "seek_ms": 16000,
            "paused_ms": 17100,
            "held_ms": 17100,
            "resumed_ms": 21500,
        },
        "library_limits": {
            "0": 0,
            "10": 10,
            "20000": 20000,
            "50000": 50000,
            "65535": 65535,
            "65536": "overflow_reported",
        },
        "performance": {
            "library_sha256": original["music"],
            "device": "ipod_classic",
            "storage": "hdd",
            "filesystem": "fat32",
            "wheel_source": "usb_ack",
            "hardware_sha256": digest("hardware"),
            "settings_sha256": digest("settings"),
            "artwork_sha256": digest("artwork"),
            "profile_sha256": digest("profile"),
            "animations": True,
            "artwork": True,
            "artist_ack_us": [50000, 48000, 62000, 65000, 69000],
            "cover_flow_ack_us": [67000, 66000, 77000, 95000, 190000],
            "blocked_art_ms": 2000,
            "blocked_callbacks": 10,
            "duplicate_pointer_bytes": 0,
        },
    }
    for name, before, packages in (
        ("fresh_install", {}, {}),
        ("upgrade", prior, {"homebrew": prior["homebrew"]}),
    ):
        facts[name] = {
            "before": before,
            "readback": managed | packages,
            "activation_marker": digest("marker"),
            "assembled_osos": digest("installed"),
            "personalized_loader": digest("loader"),
            "running": dict.fromkeys(packages, 0),
            "native_hearing_protection": True,
        }
    for codec in acceptance.CODECS:
        facts[f"native_{codec}"] = {
            "player": "apple",
            "installed_extensions": [],
            "probed_codec": codec,
            "source_sha256": original[codec],
            "start_ms": 1000,
            "end_ms": 5000,
            "audio_heard": True,
        }
    for name, events in acceptance.SEQUENCES.items():
        facts[name] = {"events": events.copy()}
    for name, cases in acceptance.CASES.items():
        facts[name] = dict.fromkeys(cases, "pass")
    return facts


class RenewAcceptanceTests(unittest.TestCase):
    def setUp(self):
        temp = tempfile.TemporaryDirectory()
        self.addCleanup(temp.cleanup)
        self.root = Path(temp.name).resolve()
        self.built = self.root / "classic"
        self.ui = self.root / "RenewOS"
        self.package = self.built / "package"
        self.package.mkdir(parents=True)
        self.manifest = {
            "schema": 2,
            "version": "1.2.0",
            "purpose": "release",
            "minimum_installer_version": bundle.MINIMUM_INSTALLER_VERSION,
            "compatibility": {
                "target": "classic",
                "hardware_versions": [1245184],
                "bootrom_sha256": "0" * 64,
            },
            "components": {},
            "assets": {},
        }
        self.files = package_files(self.built, self.ui)
        for name, (fmt, paths) in self.files.items():
            files = {}
            for key, path in paths.items():
                path.parent.mkdir(parents=True, exist_ok=True)
                payload = f"{name}/{key}".encode()
                path.write_bytes(payload)
                sha = acceptance.sha256(path)
                (self.package / f"{sha}.blob").write_bytes(payload)
                self.manifest["assets"][sha] = {"bytes": len(payload)}
                files[key] = sha
            self.manifest["components"][name] = {"format": fmt, "files": files}
        self.candidate = self.identify()
        self.prepare_evidence()

    def prepare_evidence(self):
        self.record = copy.deepcopy(self.candidate)
        self.record_path = self.root / "device.json"
        self.results = self.record["results"] = {}
        self.facts = device_facts(self.candidate, self.manifest["components"])
        self.reports = {}
        phases = {
            "partial_mask": 0,
            "load_us": 2000,
            "walk_us": 50000,
            "native_us": 47000,
            "save_us": 0,
        }
        self.timing = {
            "within_budget": True,
            "imports": [
                {
                    "tracks": 8160,
                    "cache_hits": 8160,
                    "apple_tracks": 0,
                    "elapsed_us": 29000000,
                    "start_ms": 16000,
                    "metrics": phases,
                },
                {
                    "tracks": 8160,
                    "cache_hits": 8160,
                    "apple_tracks": 0,
                    "elapsed_us": 27000000,
                    "start_ms": 110000,
                    "metrics": phases,
                },
            ],
            "main_menu_us": 69000000,
        }
        for i, name in enumerate(acceptance.SCREENS):
            path = self.root / f"{name}.png"
            path.write_bytes(capture(i))
            self.results[name] = {
                "status": "pass",
                "observed": name,
                **attachment(path),
            }
        for name in acceptance.CHECKS:
            source = self.root / f"{name}.log"
            source.write_text(
                json.dumps(self.timing) if name == "performance" else name
            )
            self.reports[name] = {
                "manifest_sha256": self.candidate["artifacts"]["manifest"],
                "core_build": 0xABCDEF12,
                "source": attachment(source),
                "checks": {name: self.facts[name]},
            }
            self.write_report(name)

    def identify(self):
        (self.package / "manifest.json").write_text(json.dumps(self.manifest))
        return acceptance.candidate_identity(
            self.built, self.ui, self.package, "v1.2", "abcdef12" + "0" * 32
        )

    def write_report(self, name):
        path = self.root / f"{name}.json"
        path.write_text(json.dumps(self.reports[name]))
        self.results[name] = {"status": "pass", "observed": name, **attachment(path)}

    def verify(self, candidate=None):
        self.record_path.write_text(json.dumps(self.record))
        return acceptance.verify_device_evidence(
            self.record_path, candidate or self.candidate
        )

    def test_only_complete_tagged_candidate_can_issue_receipt(self):
        receipt = self.verify()
        self.assertEqual(receipt, acceptance.sha256(self.record_path))
        for update in ({"tag": None}, {"tag": "v1.3"}, {"commit": "0" * 40}):
            with (
                self.subTest(update=update),
                self.assertRaisesRegex(ValueError, "same clean release"),
            ):
                self.verify(self.candidate | update)
        self.record["schema"] = 1
        with self.assertRaisesRegex(ValueError, "schema 2"):
            self.verify()

    def test_manifest_and_every_input_must_match(self):
        for name in tuple(self.record["artifacts"]):
            previous = self.record["artifacts"].pop(name)
            with (
                self.subTest(name=name),
                self.assertRaisesRegex(ValueError, "different bytes"),
            ):
                self.verify()
            self.record["artifacts"][name] = previous
        self.manifest["minimum_installer_version"] = "2.3.4"
        with self.assertRaisesRegex(ValueError, "different bytes"):
            self.verify(self.identify())
        for version in ("0.3.99", "0.4.0-rc.1", "0.4", None):
            self.manifest["minimum_installer_version"] = version
            with self.subTest(version=version), self.assertRaises(ValueError):
                self.identify()

    def test_rebuilt_inputs_and_corrupt_packaged_blobs_are_rejected(self):
        for group, (_, paths) in self.files.items():
            for key, path in paths.items():
                original = path.read_bytes()
                path.write_bytes(b"changed")
                with (
                    self.subTest(path=path),
                    self.assertRaisesRegex(ValueError, "Different bytes"),
                ):
                    self.identify()
                path.write_bytes(original)
                blob = self.package / f"{acceptance.sha256(path)}.blob"
                blob.write_bytes(b"?" * len(original))
                with (
                    self.subTest(blob=blob),
                    self.assertRaisesRegex(ValueError, "Corrupt packaged"),
                ):
                    self.identify()
                blob.write_bytes(original)

    def test_cannot_omit_packaged_extensions_or_installer_components(self):
        components = self.manifest["components"]
        for group, key in (
            ("extensions", "homebrew"),
            ("extensions", "iap_auth_bypass"),
            ("renewos_assets", "system"),
            ("renewos_assets", "theme"),
            ("nor", "uninstaller"),
            ("usb_helper", "image"),
            ("companion", "data"),
        ):
            files = components[group]["files"]
            sha = files.pop(key)
            with (
                self.subTest(group=group),
                self.assertRaisesRegex(ValueError, "Unknown RenewOS"),
            ):
                self.identify()
            files[key] = sha

    def test_cannot_promote_split_system_or_legacy_extension_inventory(self):
        for group, key in (("extensions", "appearance"), ("renewos_assets", "renewos")):
            files = self.manifest["components"][group]["files"]
            files[key] = digest(key)
            with self.subTest(key=key), self.assertRaisesRegex(ValueError, "Unknown"):
                self.identify()
            del files[key]
        self.manifest["components"]["renewos_assets"]["format"] = "renewos-assets"
        with self.assertRaisesRegex(ValueError, "Unknown"):
            self.identify()

    def test_all_outcomes_and_files_must_be_reviewable(self):
        for key in (
            "cold_boot",
            "cover_flow_glide",
            "native_flac",
            "native_vorbis",
            "native_opus",
            "zero_extensions",
            "combined_library",
            "legacy_migration",
            "interrupted_upgrade",
            "debug_restart",
            "performance",
        ):
            entry = self.results.pop(key)
            with (
                self.subTest(key=key),
                self.assertRaisesRegex(ValueError, f"Missing passing.*{key}"),
            ):
                self.verify()
            self.results[key] = entry
        original = self.results["settings"]
        for update, message in (
            ({"status": "blocked"}, "blocked"),
            ({"status": "not_run"}, "not_run"),
            ({"status": "fail"}, "fail"),
            ({"status": "skipped"}, "Unknown outcome"),
            ({"observed": " "}, "Missing observation"),
            ({"file": "../outside.png"}, "out-of-tree"),
            ({"sha256": "old"}, "file changed"),
            (self.results["home"], "distinct native"),
        ):
            self.results["settings"] = original | update
            with (
                self.subTest(update=update),
                self.assertRaisesRegex(ValueError, message),
            ):
                self.verify()
        self.results["settings"] = original
        (self.root / "rollback.log").write_text("modified raw evidence")
        with self.assertRaisesRegex(ValueError, "file changed: rollback"):
            self.verify()

    def test_captures_reject_header_only_wrong_size_bad_crc_and_reencoded_duplicates(
        self,
    ):
        path = self.root / "settings.png"
        for image in (
            capture(3)[:24],
            capture(4, 319),
            capture(2)[:-1] + b"x",
            capture(0, level=9),
        ):
            path.write_bytes(image)
            self.results["settings"].update(attachment(path))
            with self.assertRaisesRegex(ValueError, "distinct native.*settings"):
                self.verify()

    def test_unrelated_logs_and_old_reports_are_not_proof(self):
        name = "cold_boot"
        report = self.reports[name]
        for change, message in (
            ({"source": self.reports["debug_restart"]["source"]}, "Independent"),
            ({"manifest_sha256": digest("other")}, "Wrong candidate"),
            ({"core_build": 0}, "Wrong candidate"),
            ({"checks": {}}, "Missing structured proof"),
        ):
            self.reports[name] = report | change
            self.write_report(name)
            with (
                self.subTest(message=message),
                self.assertRaisesRegex(ValueError, message),
            ):
                self.verify()

    def test_observation_cannot_replace_objective_proof(self):
        for name, key, value, message in (
            ("cold_boot", "events", ["debug_restart", "renewos_home"], "physical"),
            ("cold_boot", "readback_osos", digest("old"), "physical"),
            ("debug_restart", "boot_sequences", [1, 2, 2], "repeated"),
            ("automatic_rockbox_library", "apple_tracks", 3, "counts"),
            ("automatic_rockbox_library", "shared_tracks", True, "counts"),
            ("automatic_rockbox_library", "visible_tracks", 8159, "counts"),
            ("automatic_rockbox_library", "automatic", 1, "counts"),
            ("automatic_rockbox_library", "roots_and_markers_honored", False, "scope"),
            ("automatic_rockbox_library", "copied_tracks", 1, "counts"),
            ("automatic_rockbox_library", "transcoded_tracks", 1, "counts"),
            (
                "automatic_rockbox_library",
                "library_sha256",
                digest("other"),
                "Preservation",
            ),
            ("original_files_unchanged", "after", None, "before/after"),
            ("usb_mass_storage", "events", ["enumeration"], "mount"),
            ("usb_mass_storage", "readback_sha256", digest("stale"), "transfer"),
            ("debug_put_readback", "bytes", 0, "transfer"),
            ("rollback", "booted_home", False, "Rollback"),
            ("rollback", "kernel_panics", 1, "Rollback"),
            ("rollback", "kernel_panics", False, "Rollback"),
            ("rollback", "kernel_panics", None, "Rollback"),
            ("rollback", "events", ["restore", "prior_home"], "Rollback"),
            ("rollback", "from_osos", digest("different"), "Rollback"),
            ("rollback", "backup", {}, "Rollback"),
            ("rollback", "restored_readback", {}, "Rollback"),
            ("rollback", "restored_core", 0xABCDEF12, "Rollback"),
            ("language_persistence", "events", ["en", "hy", "fr"], "language"),
            ("fresh_install", "running", {"homebrew": 0}, "extensions"),
            ("zero_extensions", "installed_extensions", ["homebrew"], "zero-extension"),
            ("zero_extensions", "readback", {}, "zero-extension"),
            ("zero_extensions", "events", ["cold_boot"], "zero-extension"),
            ("cold_boot", "readback_system", digest("old"), "physical"),
            ("cold_boot", "installed_extensions", ["homebrew"], "physical"),
            ("legacy_migration", "migrated", {}, "migration"),
            ("legacy_migration", "after", {}, "migration"),
            ("interrupted_upgrade", "recovered_readback", {}, "Interrupted"),
            ("combined_library", "visible_tracks", 60, "combined"),
            ("combined_library", "apple_tracks", 0, "combined"),
            ("combined_library", "copied_tracks", 1, "combined"),
            ("combined_library", "after", {}, "combined"),
            ("native_vorbis", "installed_extensions", ["ogg"], "playback"),
            ("native_opus", "probed_codec", "vorbis", "playback"),
            ("upgrade", "native_hearing_protection", False, "Hearing protection"),
            ("native_aac", "audio_heard", False, "playback"),
            ("native_mp3", "end_ms", 1000, "playback"),
            ("native_flac", "source_sha256", digest("copy"), "playback"),
            ("native_alac", "probed_codec", "aac", "playback"),
            ("seek_and_transport", "held_ms", 20000, "transport"),
            ("lossless_format_badge", "mp3", True, "badge"),
            ("appearance_modes", "paper", "blocked", "paper"),
            ("library_limits", "65536", 0, "overflow"),
        ):
            row = self.facts[name]
            old, row[key] = row[key], value
            self.write_report(name)
            with (
                self.subTest(name=name, key=key),
                self.assertRaisesRegex(ValueError, message),
            ):
                self.verify()
            row[key] = old
            self.write_report(name)

    def test_absent_indexes_and_legacy_roots_do_not_prove_migration(self):
        for name, keys, message in (
            ("combined_library", ("apple_index",), "combined"),
            ("legacy_migration", ("reprise", "revola"), "migration"),
        ):
            item = self.facts[name]
            before = item["before"].copy()
            for key in keys:
                item["before"][key] = item["after"][key] = digest("")
            self.write_report(name)
            with self.subTest(name=name), self.assertRaisesRegex(ValueError, message):
                self.verify()
            item["before"] = before
            item["after"] = before.copy()
            self.write_report(name)

    def test_before_after_digests_and_actual_extension_inventories(self):
        name = "original_files_unchanged"
        originals = self.facts[name]
        for key in tuple(originals["before"]):
            originals["after"][key] = digest("changed")
            self.write_report(name)
            with (
                self.subTest(changed=key),
                self.assertRaisesRegex(ValueError, "before/after"),
            ):
                self.verify()
            saved = originals["before"].pop(key)
            del originals["after"][key]
            self.write_report(name)
            with (
                self.subTest(missing=key),
                self.assertRaisesRegex(ValueError, "before/after"),
            ):
                self.verify()
            originals["before"][key] = originals["after"][key] = saved
        self.write_report(name)
        for name, key, change, message in (
            ("fresh_install", "readback", {"theme": digest("private")}, "bytes differ"),
            ("fresh_install", "readback", {"active": digest("stale")}, "bytes differ"),
            ("upgrade", "running", {"homebrew": 1}, "failing"),
            ("upgrade", "running", {"appearance": 0}, "extensions"),
            (
                "upgrade",
                "readback",
                {"homebrew": digest("overwritten optional")},
                "bytes differ",
            ),
            (
                "upgrade",
                "readback",
                {"system": digest("stale managed")},
                "bytes differ",
            ),
            ("rollback", "restored_readback", {"theme": digest("stale")}, "Rollback"),
        ):
            row = self.facts[name]
            old, row[key] = row[key], row[key] | change
            self.write_report(name)
            with (
                self.subTest(name=name, key=key),
                self.assertRaisesRegex(ValueError, message),
            ):
                self.verify()
            row[key] = old
            self.write_report(name)

    def test_only_measured_matching_workloads_under_budget_pass(self):
        perf = self.facts["performance"]
        for key, value in (
            ("library_sha256", digest("other workload")),
            ("device", "simulator"),
            ("artwork", False),
            ("animations", False),
            ("artist_ack_us", [1, 2, True, 4, 5]),
            ("artist_ack_us", [50000] * 2 + [65000] * 3),
            ("cover_flow_ack_us", [50000] * 2 + [85000] * 3),
            ("cover_flow_ack_us", [50000] * 4 + [200000]),
            ("blocked_callbacks", 11),
            ("duplicate_pointer_bytes", 8),
        ):
            old, perf[key] = perf[key], value
            self.write_report("performance")
            with (
                self.subTest(key=key),
                self.assertRaisesRegex(ValueError, "workload|budget|pointer"),
            ):
                self.verify()
            perf[key] = old

    def test_timing_source_requires_both_matching_imports_and_measured_menu(self):
        source = self.root / "performance.log"
        boot, reload = self.timing["imports"]
        for change in (
            {"imports": [boot]},
            {"within_budget": False},
            {"imports": [boot, reload | {"metrics": {}}]},
            {
                "imports": [
                    boot | {"metrics": boot["metrics"] | {"partial_mask": 1}},
                    reload,
                ]
            },
            {"imports": [boot | {"tracks": 10}, reload]},
            {"imports": [boot, reload | {"cache_hits": 8159}]},
            {"imports": [boot | {"elapsed_us": 30000000}, reload]},
            {"imports": [boot, reload | {"elapsed_us": 30000000}]},
            {"imports": [boot, reload | {"start_ms": 48000}]},
            {"main_menu_us": None},
            {"main_menu_us": 70000000},
        ):
            source.write_text(json.dumps(self.timing | change))
            self.reports["performance"]["source"] = attachment(source)
            self.write_report("performance")
            with (
                self.subTest(change=change),
                self.assertRaisesRegex(ValueError, "timing|budget|partial"),
            ):
                self.verify()

    def test_untagged_candidate_cannot_be_signed(self):
        for evidence in (None, self.record_path):
            with (
                self.subTest(evidence=evidence),
                self.assertRaisesRegex(ValueError, "tagged acceptance receipt"),
            ):
                release_assets.collect(
                    self.root,
                    self.root / "assets",
                    None,
                    None,
                    None,
                    "1.2.0",
                    renew_device_evidence=evidence,
                )

    def test_tagged_receipt_signs_without_evidence_and_demands_it_when_recorded(self):
        self.package.rename(self.root / "other")
        inputs = export_fixture(self.root, self.ui)
        self.manifest = json.loads((self.package / "manifest.json").read_bytes())
        self.candidate = acceptance.candidate_identity(
            self.built, self.ui, self.package, "v1.2", "abcdef12" + "0" * 32
        )
        self.prepare_evidence()
        receipt = self.built / "accepted.json"
        receipt.write_text(json.dumps({"candidate": self.candidate}))
        output = self.root / "assets"
        collect_fixture(self.root, self.ui, output, inputs)
        self.assertTrue((output / "renewos-classic.zip").is_file())
        output = self.root / "with-evidence"
        with self.assertRaisesRegex(ValueError, "not part of the tagged build"):
            collect_fixture(
                self.root, self.ui, output, inputs, evidence=self.record_path
            )
        receipt.write_text(
            json.dumps({"candidate": self.candidate, "evidence_sha256": self.verify()})
        )
        with self.assertRaisesRegex(ValueError, "carries device evidence"):
            collect_fixture(self.root, self.ui, output, inputs)
        collect_fixture(self.root, self.ui, output, inputs, evidence=self.record_path)
        self.assertTrue((output / "renewos-classic.zip").is_file())
        self.record_path.write_bytes(self.record_path.read_bytes() + b"\n")
        with self.assertRaisesRegex(ValueError, "changed since"):
            collect_fixture(
                self.root,
                self.ui,
                self.root / "stale",
                inputs,
                evidence=self.record_path,
            )


class ReleaseArgumentsTests(unittest.TestCase):
    def test_evidence_still_needs_a_tag_and_publication(self):
        tools = Path(__file__).resolve().parents[1]
        for script, flags, error in (
            (
                "release.py",
                ["--renew-device-evidence", "unused.json"],
                "requires --tag",
            ),
            ("release.py", ["--tag", "v0.3.6"], "Expected a RenewOS"),
            (
                "release.py",
                ["--private-apple-assets", "--tag", "v1.2"],
                "require public assets",
            ),
            ("renew_release.py", ["--evidence", "unused.json"], "requires --publish"),
        ):
            result = subprocess.run(
                [sys.executable, str(tools / script), *flags],
                capture_output=True,
                text=True,
            )
            self.assertEqual(result.returncode, 2, result.stderr)
            self.assertIn(error, result.stderr)
