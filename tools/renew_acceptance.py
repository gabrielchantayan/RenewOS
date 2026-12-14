# SPDX-License-Identifier: GPL-3.0-only
"""Validate the tagged candidate and its on-device observations before promotion.

Schema 2: copy classic/candidate.json, then add results. Each result has status,
observed, file and sha256. Screens reference native PNGs; other files are JSON
reports containing manifest_sha256, core_build (the debug integer), source
({file, sha256} for the raw log/capture) and checks (check ID -> measured facts).
Related checks may share a report. Performance uses the JSON output of
`renewos debug library-timing` as its source, with a cached boot and USB reload.
Rollback must document a clean eject, restart and return to the prior home
screen, including the observed panic count even if no crash report survived.
Fresh install and native playback are measured with an empty Extensions folder.
Record separate Rockbox-only and combined-library inventories; SHA-256 of empty
input denotes an absent Apple index or legacy root. Rollback's backup covers the
firmware, personalized loader, activation marker, system and theme. Its restored
readback also covers optional packages left in place during the upgrade.
Paths are relative to device.json. Keep all supporting material private;
the verifier cannot establish the truth of a human observation.
"""

import hashlib
import json
import re
import struct
import zlib
from pathlib import Path
from statistics import median

import bundle
from export_bundle import (
    COMPONENTS,
    component_path,
    minimum_installer_version,
    release_version,
)

SCREENS = (
    "home",
    "music",
    "settings",
    "artists",
    "album_artists",
    "albums",
    "album_tracks",
    "now_playing_short",
    "now_playing_long",
    "cover_flow",
    "cover_flow_glide",
    "classic_restore",
)
# Ordered observations, not a list of features marked 'tested'.
SEQUENCES = {
    "navigation_and_scroll": ["wheel", "scroll", "select", "detail", "back"],
    "english_settings": ["en", "settings", "ui_mode", "appearance", "music_menu"],
    "language_persistence": [
        "en",
        "hy",
        "fr",
        "reboot",
        "fr",
        "classic:fr",
        "renewos:fr",
    ],
    "auto_launch": ["power_on", "renewos_home_before_input"],
    "classic_switch": ["renewos", "classic", "renewos"],
    "recovery": [
        "apple_boot",
        "rockbox_boot",
        "previous_button_recovery",
        "renewos_boot",
    ],
    "native_playback": [
        "play",
        "pause",
        "resume",
        "next",
        "previous",
        "track_complete",
    ],
    "album_order_and_queue": [
        "track_1",
        "track_2",
        "track_3",
        "queue_jump_2",
        "previous_1",
    ],
    "usb_modes": [
        "charging",
        "debug",
        "override",
        "eject",
        "reconnect",
        "saved_mode_restored",
    ],
}
# Unordered coverage in the raw trace. Every named case must have its own outcome.
CASES = {
    "queue_edits": (
        "duplicate_occurrence",
        "remove",
        "insert",
        "replace",
        "repeat",
        "shuffle",
    ),
    "audio_controls": ("eq", "cap", "mute", "locked_limit", "hearing_protection"),
    "artwork_fallback_and_blur": (
        "embedded",
        "folder",
        "missing",
        "corrupt",
        "oversized",
        "eviction",
        "blur",
    ),
    "appearance_modes": (
        "original",
        "ocean",
        "paper",
        "dusk",
        "blossom",
        "grove",
        "glacier",
        "ember",
        "lagoon",
        "light",
        "dark",
        "contrast",
    ),
    "multilingual": ("cjk", "rtl"),
    "metadata": (
        "unicode",
        "duplicate_titles",
        "compilations",
        "guest_artists",
        "multidisc",
    ),
    "storage": ("hdd", "flash", "fat32", "hfs_plus"),
    "failure_recovery": (
        "allocation_failure",
        "interrupted_write",
        "corrupt_snapshot",
        "incompatible_extension",
        "quarantined_extension",
        "missing_system",
        "corrupt_settings",
    ),
}
CODECS = ("flac", "mp3", "aac", "alac", "vorbis", "opus")
EMPTY_INVENTORY = hashlib.sha256(b"").hexdigest()
CHECKS = (
    *SEQUENCES,
    *CASES,
    "automatic_rockbox_library",
    "combined_library",
    "zero_extensions",
    "legacy_migration",
    "interrupted_upgrade",
    *(f"native_{codec}" for codec in CODECS),
    "cold_boot",
    "debug_restart",
    "debug_put_readback",
    "usb_mass_storage",
    "original_files_unchanged",
    "lossless_format_badge",
    "seek_and_transport",
    "fullscreen_and_clock",
    "fresh_install",
    "upgrade",
    "rollback",
    "library_limits",
    "performance",
)


def sha256(path: Path):
    with path.open("rb") as stream:
        return hashlib.file_digest(stream, "sha256").hexdigest()


def _require(condition, message):
    if not condition:
        raise ValueError(message)


def _unique(items):
    result = {}
    for key, value in items:
        _require(key not in result, f"Duplicate evidence field: {key}")
        result[key] = value
    return result


def _digest(value):
    return isinstance(value, str) and re.fullmatch(r"[0-9a-f]{64}", value)


def _number(value, minimum=0):
    return type(value) is int and value >= minimum


def release_artifacts(manifest, tag):
    """Require the same complete inventory for installers, evidence and signing."""
    _require(
        manifest.get("schema") == 2
        and manifest.get("purpose") == "release"
        and manifest.get("compatibility", {}).get("target") == "classic"
        and (tag is None or manifest.get("version") == release_version(tag)),
        "Expected the tagged RenewOS release manifest",
    )
    minimum_installer_version(manifest.get("minimum_installer_version"))
    components = manifest.get("components")
    _require(
        isinstance(components, dict) and components.keys() == COMPONENTS.keys(),
        "Unknown RenewOS evidence target",
    )
    artifacts = {}
    for group, (format_name, paths) in COMPONENTS.items():
        component = components[group]
        _require(
            component.get("format") == format_name
            and component.get("files", {}).keys() == paths.keys(),
            f"Unknown RenewOS evidence target: {group}",
        )
        for key, digest in component["files"].items():
            name = (
                key if group in ("extensions", "renewos_assets") else f"{group}_{key}"
            )
            _require(
                _digest(digest) and name not in artifacts, f"Invalid artifact: {name}"
            )
            artifacts[name] = digest
    _require(
        set(artifacts.values()) == manifest["assets"].keys(), "Unexpected bundle assets"
    )
    return artifacts


def candidate_identity(built, ui, package, tag, commit):
    """Identify the actual manifest and blobs, independent of ZIP metadata/signing."""
    raw = bundle.read(package / "manifest.json", 256 * 1024)
    manifest = json.loads(raw, object_pairs_hook=_unique)
    artifacts = release_artifacts(manifest, tag)
    for digest, asset in manifest["assets"].items():
        blob = package / f"{digest}.blob"
        _require(
            not blob.is_symlink()
            and blob.is_file()
            and blob.stat().st_size == asset["bytes"]
            and sha256(blob) == digest,
            f"Corrupt packaged artifact: {digest}",
        )
    for group, (_, paths) in COMPONENTS.items():
        for key, relative in paths.items():
            path = component_path(group, relative, built, built / "helper", ui)
            digest = manifest["components"][group]["files"][key]
            _require(
                not path.is_symlink() and path.is_file() and sha256(path) == digest,
                f"Different bytes: {group}.{key}",
            )
    artifacts["manifest"] = hashlib.sha256(raw).hexdigest()
    return {"schema": 2, "tag": tag, "commit": commit, "artifacts": artifacts}


def _attachment(root, entry, name, limit=None):
    filename = entry.get("file")
    _require(isinstance(filename, str) and filename, f"Missing evidence file: {name}")
    path = (root / filename).resolve()
    _require(
        not Path(filename).is_absolute()
        and path.is_relative_to(root)
        and path.is_file()
        and path.stat().st_size,
        f"Missing or out-of-tree evidence file: {name}",
    )
    if limit is None:
        digest = sha256(path)
        data = None
    else:
        data = bundle.read(path, limit)
        digest = hashlib.sha256(data).hexdigest()
    _require(digest == entry.get("sha256"), f"Device evidence file changed: {name}")
    return data


def _capture(data, name):
    # Match the debug client's RGB8, filter-zero, single-IDAT PNGs. Distinguish
    # pixels, not filenames, zlib settings or a plausible but truncated header.
    error = f"Expected a distinct native 320×240 capture: {name}"
    image = memoryview(data)
    _require(image[:8] == b"\x89PNG\r\n\x1a\n", error)
    offset = 8
    for kind in (b"IHDR", b"IDAT", b"IEND"):
        _require(offset + 12 <= len(image), error)
        size, tag = struct.unpack_from(">I4s", image, offset)
        end = offset + 8 + size
        _require(tag == kind and end + 4 <= len(image), error)
        _require(
            zlib.crc32(image[offset + 4 : end])
            == struct.unpack_from(">I", image, end)[0],
            error,
        )
        data = image[offset + 8 : end]
        if tag == b"IHDR":
            _require(data == struct.pack(">IIBBBBB", 320, 240, 8, 2, 0, 0, 0), error)
        elif tag == b"IDAT":
            decoder = zlib.decompressobj()
            try:
                rows = decoder.decompress(data, 961 * 240 + 1)
            except zlib.error as exc:
                raise ValueError(error) from exc
            _require(
                decoder.eof and not decoder.unused_data and len(rows) == 961 * 240,
                error,
            )
            _require(not any(rows[::961]) and rows.count(rows[1:4]) < 320 * 240, error)
        else:
            _require(not size and end + 4 == len(image), error)
        offset = end + 4
    return hashlib.sha256(rows).digest()


def _reports(record, root, candidate):
    results = record.get("results")
    _require(isinstance(results, dict), "Device evidence has no results")
    pixels, reports, facts, sources = set(), {}, {}, {}
    timing = None
    for name in (*SCREENS, *CHECKS):
        entry = results.get(name)
        _require(isinstance(entry, dict), f"Missing passing device evidence: {name}")
        status = entry.get("status")
        _require(
            status in ("pass", "fail", "blocked", "not_run"), f"Unknown outcome: {name}"
        )
        _require(
            status == "pass", f"Missing passing device evidence: {name} ({status})"
        )
        observed = entry.get("observed")
        _require(
            isinstance(observed, str) and observed.strip(),
            f"Missing observation: {name}",
        )
        if name in SCREENS:
            digest = _capture(_attachment(root, entry, name, 256 * 1024), name)
            _require(
                digest not in pixels,
                f"Expected a distinct native 320×240 capture: {name}",
            )
            pixels.add(digest)
            continue
        filename = entry.get("file")
        _require(isinstance(filename, str), f"Missing evidence file: {name}")
        if filename not in reports:
            raw = _attachment(root, entry, name, 1024 * 1024)
            report = json.loads(raw, object_pairs_hook=_unique)
            _require(
                isinstance(report, dict)
                and report.get("manifest_sha256") == candidate["artifacts"]["manifest"]
                and _number(report.get("core_build"))
                and report["core_build"] == int(candidate["commit"][:8], 16)
                and isinstance(report.get("checks"), dict)
                and isinstance(report.get("source"), dict),
                f"Wrong candidate or missing device report: {name}",
            )
            if "performance" in report["checks"]:
                raw = _attachment(root, report["source"], name, 1024 * 1024)
                metrics = json.loads(raw, object_pairs_hook=_unique)
            else:
                _attachment(root, report["source"], name)
                metrics = None
            reports[filename] = (entry["sha256"], report, metrics)
        digest, report, metrics = reports[filename]
        _require(entry.get("sha256") == digest, f"Device evidence file changed: {name}")
        if name == "performance":
            timing = metrics
        facts[name] = report["checks"].get(name)
        _require(isinstance(facts[name], dict), f"Missing structured proof: {name}")
        sources[name] = report["source"]["sha256"]
    for group in (
        ("fresh_install", "upgrade", "legacy_migration"),
        ("automatic_rockbox_library", "combined_library"),
        ("cold_boot", "debug_restart"),
    ):
        _require(
            len({sources[name] for name in group}) == len(group),
            f"Independent device logs required: {group}",
        )
    return facts, timing


def _paired(facts, keys, name):
    before = facts.get("before")
    _require(
        isinstance(before, dict)
        and before.keys() == keys
        and all(map(_digest, before.values()))
        and before == facts.get("after"),
        f"Missing or mismatched before/after SHA-256: {name}",
    )
    return before


def _library(facts):
    library = facts["automatic_rockbox_library"]
    _require(
        _number(library.get("shared_tracks"), 1)
        and _number(library.get("visible_tracks"))
        and library["visible_tracks"] == library["shared_tracks"]
        and library.get("automatic") is True
        and library.get("roots_and_markers_honored") is True
        and all(
            _number(library.get(key)) and library[key] == 0
            for key in ("apple_tracks", "copied_tracks", "transcoded_tracks")
        ),
        "Invalid automatic Rockbox library counts or scope",
    )
    # Hash the empty inventory when no Apple index exists, so creation fails too.
    originals = _paired(
        facts["original_files_unchanged"],
        {"music", "rockbox", "markers", "playlists", "apple_index", *CODECS},
        "originals",
    )
    _require(
        originals["apple_index"] == EMPTY_INVENTORY
        and originals["music"] == library.get("library_sha256"),
        "Preservation hash does not match tested Rockbox library",
    )
    _require(
        len({originals[key] for key in CODECS}) == len(CODECS),
        "Expected distinct original tracks",
    )
    mixed = facts["combined_library"]
    inventory = _paired(
        mixed, {"music", "apple_index", "rockbox", "markers", "playlists"}, "combined"
    )
    _require(
        inventory["apple_index"] != originals["apple_index"]
        and inventory["music"] == mixed.get("library_sha256")
        and _number(mixed.get("apple_tracks"), 1)
        and _number(mixed.get("shared_tracks"), 1)
        and _number(mixed.get("visible_tracks"))
        and mixed.get("visible_tracks")
        == mixed["apple_tracks"] + mixed["shared_tracks"]
        and mixed.get("automatic") is True
        and mixed.get("roots_and_markers_honored") is True
        and all(
            _number(mixed.get(key)) and mixed[key] == 0
            for key in ("copied_tracks", "transcoded_tracks")
        ),
        "Missing automatic combined Apple and Rockbox library or changed Apple index",
    )
    for codec in CODECS:
        data = facts[f"native_{codec}"]
        _require(
            data.get("player") == "apple"
            and data.get("installed_extensions") == []
            and data.get("probed_codec") == codec
            and data.get("source_sha256") == originals[codec]
            and data.get("audio_heard") is True
            and _number(data.get("start_ms"))
            and _number(data.get("end_ms"), data["start_ms"] + 1000),
            f"Missing live original playback: native_{codec}",
        )
    sizes = facts["library_limits"]
    # The fully cached performance run covers the 8k workload.
    for n in (0, 10, 20000, 50000, 65535):
        _require(
            _number(sizes.get(str(n))) and sizes[str(n)] == n,
            f"Incorrect visible track count: {n}",
        )
    _require(sizes.get("65536") == "overflow_reported", "Silent library overflow")


def _installations(facts, candidate):
    artifacts = candidate["artifacts"]
    optional = COMPONENTS["extensions"][1].keys()
    required = {"osos", "loader", "system", "theme", "active"}
    for name in ("fresh_install", "upgrade"):
        install = facts[name]
        before, after, running = (
            install.get("before"),
            install.get("readback"),
            install.get("running"),
        )
        _require(
            isinstance(before, dict)
            and isinstance(after, dict)
            and isinstance(running, dict),
            f"Missing inventory: {name}",
        )
        if name == "fresh_install":
            _require(not before, "Fresh install must start without RenewOS")
        else:
            _require(
                required <= before.keys() <= required | optional
                and all(map(_digest, before.values()))
                and before["osos"] != install.get("assembled_osos"),
                "Missing bootable prior upgrade inventory",
            )
        # Optional extensions are absent on a fresh install; preserve user choices.
        expected = {key: before[key] for key in optional & before.keys()}
        _require(
            running.keys() == expected.keys()
            and all(_number(code) and code == 0 for code in running.values()),
            f"Unexpected or failing optional extensions: {name}",
        )
        expected.update(
            system=artifacts["system"],
            theme=artifacts["theme"],
            osos=install.get("assembled_osos"),
            loader=install.get("personalized_loader"),
            active=install.get("activation_marker"),
        )
        _require(
            all(map(_digest, expected.values())) and after == expected,
            f"Installed bytes differ: {name}",
        )
        _require(
            install.get("native_hearing_protection") is True,
            f"Hearing protection: {name}",
        )
    empty = facts["zero_extensions"]
    _require(
        empty.get("installed_extensions") == []
        and empty.get("readback") == facts["fresh_install"]["readback"]
        and empty.get("events")
        == [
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
        "Missing zero-extension system boot and core functions",
    )
    legacy = facts["legacy_migration"]
    saved = _paired(
        legacy, {"reprise", "revola", "settings", "playlists", "themes"}, "migration"
    )
    _require(
        any(saved[root] != EMPTY_INVENTORY for root in ("reprise", "revola"))
        and legacy.get("migrated")
        == {key: saved[key] for key in ("settings", "playlists", "themes")}
        and legacy.get("readback_system") == artifacts["system"]
        and legacy.get("booted_home") is True,
        "Legacy migration did not preserve data and boot the candidate",
    )
    baseline = facts["upgrade"]["before"]
    interrupted = facts["interrupted_upgrade"]
    _require(
        interrupted.get("staged_system") == artifacts["system"]
        and interrupted.get("recovered_readback") == baseline
        and interrupted.get("events")
        == ["stage", "interrupt", "restart", "recover", "prior_home"],
        "Interrupted upgrade lost the prior installation",
    )
    rollback = facts["rollback"]
    _require(
        rollback.get("from_osos") == facts["upgrade"]["readback"]["osos"]
        and rollback.get("backup") == {key: baseline[key] for key in required}
        and rollback.get("restored_readback") == baseline
        and _number(rollback.get("prior_core"), 1)
        and _number(rollback.get("restored_core"), 1)
        and rollback["prior_core"]
        == rollback["restored_core"]
        != int(candidate["commit"][:8], 16)
        and rollback.get("booted_home") is True
        and rollback.get("events")
        == ["restore", "readback", "eject", "restart", "prior_home"]
        and _number(rollback.get("kernel_panics"))
        and rollback["kernel_panics"] == 0,
        "Rollback must restore and boot the prior installation without a panic",
    )
    cold = facts["cold_boot"]
    _require(
        cold.get("events") == ["power_off", "physical_power_on", "renewos_home"]
        and cold.get("installed_extensions") == []
        and cold.get("readback_system") == artifacts["system"]
        and cold.get("readback_osos")
        == facts["upgrade"]["readback"]["osos"]
        == facts["fresh_install"]["readback"]["osos"],
        "Expected a physical cold_boot on the installed candidate",
    )


def _performance(data, library, timing):
    """Compare device measurements only on the fully cached Rockbox workload."""
    tracks = library["shared_tracks"]
    _require(
        tracks >= 8160
        and data.get("library_sha256") == library["library_sha256"]
        and data.get("device") == "ipod_classic"
        and data.get("storage") in ("hdd", "flash")
        and data.get("filesystem") in ("fat32", "hfs_plus")
        and data.get("wheel_source") == "usb_ack"
        and all(
            _digest(data.get(key))
            for key in (
                "hardware_sha256",
                "settings_sha256",
                "artwork_sha256",
                "profile_sha256",
            )
        )
        and data.get("animations") is True
        and data.get("artwork") is True,
        "Missing or different performance workload",
    )
    # Consume the timing tool's raw measurements, not a caller-selected budget
    # or a hand-entered summary. Reject every slow or partial reload.
    _require(
        isinstance(timing, dict)
        and isinstance(timing.get("imports"), list)
        and len(timing["imports"]) >= 2,
        "Missing cached boot and post-USB timing",
    )
    _require(timing.get("within_budget") is True, "Timing report failed its budget")
    imports = timing["imports"]
    for row in imports:
        _require(
            isinstance(row, dict)
            and all(
                _number(row.get(key)) and row[key] == tracks
                for key in ("tracks", "cache_hits")
            )
            and _number(row.get("apple_tracks"))
            and row["apple_tracks"] == 0
            and _number(row.get("elapsed_us"), 1)
            and row["elapsed_us"] < 30_000_000
            and _number(row.get("start_ms")),
            "Wrong workload or shared import outside budget",
        )
        counters = row.get("metrics")
        _require(
            isinstance(counters, dict)
            and _number(counters.get("partial_mask"))
            and counters["partial_mask"] == 0
            and all(
                _number(counters.get(key))
                for key in ("load_us", "walk_us", "native_us", "save_us")
            ),
            "Missing phase counters or partial shared import",
        )
    menu = timing.get("main_menu_us")
    _require(
        _number(menu, imports[0]["start_ms"] * 1000 + imports[0]["elapsed_us"])
        and menu < 70_000_000
        and menu < imports[1]["start_ms"] * 1000,
        "Main menu outside budget or missing post-menu USB reload",
    )
    for key, limit in (("artist_ack_us", 65_000), ("cover_flow_ack_us", 85_000)):
        samples = data.get(key)
        _require(
            isinstance(samples, list)
            and len(samples) >= 5
            and all(_number(v, 1) for v in samples)
            and median(samples) < limit
            and (key != "cover_flow_ack_us" or max(samples) < 200_000),
            f"Missing samples or wheel outside budget: {key}",
        )
    _require(
        _number(data.get("blocked_art_ms"), 1000)
        and _number(data.get("blocked_callbacks"))
        and data["blocked_callbacks"] * 1000 <= 5 * data["blocked_art_ms"],
        "Blocked artwork timer outside budget",
    )
    _require(
        _number(data.get("duplicate_pointer_bytes"))
        and data["duplicate_pointer_bytes"] == 0,
        "Duplicate track pointer storage",
    )


def _verify_facts(facts, candidate, timing):
    for name, sequence in SEQUENCES.items():
        _require(
            facts[name].get("events") == sequence, f"Incomplete device sequence: {name}"
        )
    for name, keys in CASES.items():
        for key in keys:
            _require(
                facts[name].get(key) == "pass", f"Missing passing case: {name}.{key}"
            )
    _installations(facts, candidate)
    _library(facts)
    boots = facts["debug_restart"].get("boot_sequences")
    _require(
        isinstance(boots, list)
        and len(boots) >= 3
        and all(map(_number, boots))
        and all(b > a for a, b in zip(boots, boots[1:])),
        "Missing repeated debug_restart",
    )
    for name in ("debug_put_readback", "usb_mass_storage"):
        row = facts[name]
        _require(
            _number(row.get("bytes"), 1)
            and _digest(row.get("written_sha256"))
            and row["written_sha256"] == row.get("readback_sha256"),
            f"Unverified transfer: {name}",
        )
    _require(
        facts["usb_mass_storage"].get("events")
        == ["host_mount_rw", "write", "readback", "eject", "renewos_home"],
        "Missing host read/write mount and eject: usb_mass_storage",
    )
    seek = facts["seek_and_transport"]
    _require(
        _number(seek.get("before_ms"))
        and _number(seek.get("seek_ms"), seek["before_ms"] + 1)
        and _number(seek.get("paused_ms"))
        and _number(seek.get("held_ms"))
        and seek["paused_ms"] == seek["held_ms"]
        and _number(seek.get("resumed_ms"), seek["held_ms"] + 1),
        "Incomplete seek_and_transport",
    )
    _require(
        all(
            facts["lossless_format_badge"].get(k) is (k in ("flac", "alac"))
            for k in CODECS
        ),
        "Incorrect format badge",
    )
    clock = facts["fullscreen_and_clock"]
    _require(
        clock.get("fullscreen") is True
        and _number(clock.get("start_minute"))
        and _number(clock.get("end_minute"), clock["start_minute"] + 1),
        "Missing fullscreen clock advance",
    )
    _performance(facts["performance"], facts["automatic_rockbox_library"], timing)


def verify_device_evidence(record_path, candidate):
    """Return a receipt digest only after every check passes for this tag."""
    raw = bundle.read(record_path, 1024 * 1024)
    record = json.loads(raw, object_pairs_hook=_unique)
    _require(
        isinstance(record, dict)
        and type(record.get("schema")) is int
        and record["schema"] == 2,
        "Expected RenewOS device evidence schema 2",
    )
    _require(
        candidate["tag"]
        and record.get("tag") == candidate["tag"]
        and record.get("commit") == candidate["commit"],
        "Device evidence requires the same clean release tag and commit",
    )
    release_version(candidate["tag"])
    _require(
        record.get("artifacts") == candidate["artifacts"],
        "Device evidence is for different bytes or artifact set",
    )
    facts, timing = _reports(record, record_path.resolve().parent, candidate)
    _verify_facts(facts, candidate, timing)
    return hashlib.sha256(raw).hexdigest()
