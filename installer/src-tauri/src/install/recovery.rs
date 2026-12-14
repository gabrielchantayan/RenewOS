//! A USB transfer is not proof of boot. A recovery point needs both a successful
//! install receipt and a later, user-confirmed boot with matching mounted bytes.
use super::{job, Result};
use renewos_bundle::{
    assembly::{activation_marker, Artifacts},
    sha256,
};
use renewos_device::{BootloaderFingerprint, Identity};
use serde::{Deserialize, Serialize};
use std::{
    fs,
    io::Write,
    path::{Path, PathBuf},
};

#[derive(Serialize, Deserialize)]
#[serde(deny_unknown_fields)]
struct Candidate {
    identity: serde_json::Value,
    bootloader: BootloaderFingerprint,
    version: String,
    bundle: String,
    files: Files<String>,
}

#[derive(Serialize, Deserialize)]
#[serde(deny_unknown_fields)]
struct Confirmation {
    run: u128,
    digest: String,
}

#[derive(Serialize)]
pub(crate) struct Offer {
    pub digest: String,
    version: String,
    osos: String,
}

// A recovery point always binds the system to its personalized firmware.
// Legacy pair-only records are left untouched and cannot be offered as complete installs.
#[derive(Clone, Copy, Serialize, Deserialize, PartialEq)]
#[serde(deny_unknown_fields)]
pub(crate) struct Files<T> {
    pub loader: T,
    pub osos: T,
    pub system: T,
    pub theme: T,
    pub font: Option<T>,
}

impl Files<Vec<u8>> {
    pub(super) fn slices(&self) -> Files<&[u8]> {
        Files {
            loader: &self.loader,
            osos: &self.osos,
            system: &self.system,
            theme: &self.theme,
            font: self.font.as_deref(),
        }
    }
}

const CANDIDATE: &str = "candidate-v2.json";
const CONFIRMED: &str = "confirmed-v2.json";

pub(super) fn archive(
    run: &Path,
    identity: &Identity,
    bootloader: &BootloaderFingerprint,
    version: &str,
    bundle: &str,
    artifacts: &Artifacts,
    files: Files<&[u8]>,
) -> Result<()> {
    // Never replace the previous assembly, including when a new run fails.
    let report = artifacts.write(&run.join("firmware"))?;
    job::save_json(&run.join("assembly.json"), &report)?;
    let save_asset = |name: &str, data: &[u8]| -> Result<String> {
        job::save(&run.join("firmware").join(name), data)?;
        Ok(sha256(data))
    };
    let candidate = Candidate {
        identity: serde_json::to_value(identity)?,
        bootloader: bootloader.clone(),
        version: version.into(),
        bundle: bundle.into(),
        files: Files {
            loader: report.files["loader.bin"].sha256.clone(),
            osos: report.files["renewos.bin"].sha256.clone(),
            system: save_asset("system.rsi", files.system)?,
            theme: save_asset("renew-dark.rvt", files.theme)?,
            font: files
                .font
                .map(|font| save_asset("renew-ui.ttf", font))
                .transpose()?,
        },
    };
    job::save_json(&run.join(CANDIDATE), &candidate)
}

fn read_json(path: &Path) -> Result<serde_json::Value> {
    Ok(serde_json::from_slice(&fs::read(path)?)?)
}

fn verify_receipts(run: &Path, candidate: &Candidate) -> Result<()> {
    let result = read_json(&run.join("result.json"))?;
    if !matches!(
        result["state"].as_str(),
        Some("installer_sent" | "files_updated")
    ) || read_json(&run.join("inputs.json"))?["bundle"] != candidate.bundle
        || read_json(&run.join("device.json"))?["identity"] != candidate.identity
    {
        return Err("No matching successful install for this iPod.".into());
    }
    Ok(())
}

fn verify_upload(run: &Path, folder: &str, name: &str, digest: &str) -> Result<()> {
    let report = read_json(&run.join(format!("upload-{name}.json")))?;
    if report["destination"] != format!("/RenewOS/{folder}/{name}") || report["sha256"] != digest {
        return Err(
            format!("Transfer report for {name} does not match this recovery point.").into(),
        );
    }
    Ok(())
}

fn read_verified(path: &Path, digest: &str) -> Result<Vec<u8>> {
    let meta = fs::symlink_metadata(path)?;
    if !meta.is_file() || meta.len() == 0 || meta.len() > 32 * 1024 * 1024 {
        return Err("Invalid recovery image.".into());
    }
    let bytes = fs::read(path)?;
    if sha256(&bytes) != digest {
        return Err("Saved firmware failed its SHA-256 check.".into());
    }
    Ok(bytes)
}

fn read_files(run: &Path, candidate: &Candidate) -> Result<Files<Vec<u8>>> {
    verify_receipts(run, candidate)?;
    let load = |folder: &str, name: &str, digest: &str| {
        verify_upload(run, folder, name, digest)?;
        read_verified(&run.join("firmware").join(name), digest)
    };
    let hashes = &candidate.files;
    let files = Files {
        loader: load("Firmware", "loader.bin", &hashes.loader)?,
        osos: load("Firmware", "renewos.bin", &hashes.osos)?,
        system: load("System", "system.rsi", &hashes.system)?,
        theme: load("Themes", "renew-dark.rvt", &hashes.theme)?,
        font: hashes
            .font
            .as_deref()
            .map(|hash| load("Themes", "renew-ui.ttf", hash))
            .transpose()?,
    };
    let activation = activation_marker(&files.osos, &files.loader);
    verify_upload(run, "Firmware", "active.bin", &sha256(&activation))?;
    Ok(files)
}

/// Only use local run names. Neither the mounted volume nor IPC supplies a path.
fn candidates(data: &Path) -> Result<Vec<(u128, PathBuf)>> {
    let mut runs = Vec::new();
    let backups = data.join("backups");
    if !backups.try_exists()? {
        return Ok(runs);
    }
    for device in fs::read_dir(backups)? {
        let device = device?;
        if !device.file_type()?.is_dir() {
            continue;
        }
        for run in fs::read_dir(device.path())? {
            let run = run?;
            if let Ok(number) = run.file_name().to_string_lossy().parse::<u128>() {
                if run.file_type()?.is_dir() && run.path().join(CANDIDATE).is_file() {
                    runs.push((number, run.path()));
                }
            }
        }
    }
    runs.sort_unstable_by_key(|(number, _)| std::cmp::Reverse(*number));
    Ok(runs)
}

pub(crate) fn confirm(data: &Path, mounted: &Files<String>) -> Result<String> {
    for (number, run) in candidates(data)? {
        if !run.join("result.json").is_file()
            || read_json(&run.join("result.json"))?["state"] == "failed"
        {
            continue;
        }
        let bytes = fs::read(run.join(CANDIDATE))?;
        let candidate: Candidate = serde_json::from_slice(&bytes)?;
        let saved = &candidate.files;
        // Public releases do not manage a user's independently installed font.
        if saved.loader != mounted.loader
            || saved.osos != mounted.osos
            || saved.system != mounted.system
            || saved.theme != mounted.theme
            || (saved.font.is_some() && saved.font != mounted.font)
        {
            continue;
        }
        read_files(&run, &candidate)?;
        let confirmed = Confirmation {
            run: number,
            digest: sha256(&bytes),
        };
        let device = run.parent().unwrap();
        let mut tmp = tempfile::NamedTempFile::new_in(device)?;
        tmp.write_all(&serde_json::to_vec(&confirmed)?)?;
        tmp.as_file().sync_all()?;
        tmp.persist(device.join(CONFIRMED))?;
        return Ok(candidate.version);
    }
    Err(
        "These firmware files do not match a successful installation saved on this computer."
            .into(),
    )
}

pub(crate) fn load(
    data: &Path,
    identity: &Identity,
) -> Result<Option<(Offer, BootloaderFingerprint, Files<Vec<u8>>)>> {
    let device = job::device_directory(data, &identity.hardware_id);
    let path = device.join(CONFIRMED);
    if !path.try_exists()? {
        return Ok(None);
    }
    let confirmed: Confirmation = serde_json::from_slice(&fs::read(path)?)?;
    let run = device.join(confirmed.run.to_string());
    let bytes = fs::read(run.join(CANDIDATE))?;
    if sha256(&bytes) != confirmed.digest {
        return Err("The confirmed recovery record changed.".into());
    }
    let candidate: Candidate = serde_json::from_slice(&bytes)?;
    if candidate.identity != serde_json::to_value(identity)? {
        return Err("Recovery point belongs to another iPod.".into());
    }
    candidate.bootloader.validate()?;
    let files = read_files(&run, &candidate)?;
    Ok(Some((
        Offer {
            digest: confirmed.digest,
            version: candidate.version,
            osos: candidate.files.osos,
        },
        candidate.bootloader,
        files,
    )))
}

#[cfg(test)]
mod tests {
    use super::*;
    use serde_json::json;

    #[test]
    fn a_confirmed_boot_survives_other_runs_but_not_corruption_or_a_device_change() {
        let temp = tempfile::tempdir().unwrap();
        let data = temp.path();
        let identity = Identity {
            model: "MC293".into(),
            serial: "TEST".into(),
            hardware_id: [12; 16],
            hardware_version: 0x130300,
            recorded_firmware: "2.0.5".into(),
        };
        let fingerprint = BootloaderFingerprint::from_code(&[1; 64], 0);
        let save_run =
            |image: &[u8], state| {
                let run = job::backup_directory(data, &identity.hardware_id).unwrap();
                let artifacts = Artifacts {
                    companion: b"device-specific".to_vec(),
                    osos: image.to_vec(),
                    nor_installer: vec![1],
                };
                let files = Files {
                    loader: artifacts.companion.as_slice(),
                    osos: image,
                    system: b"matching system",
                    theme: b"matching theme",
                    font: Some(b"private font".as_slice()),
                };
                archive(
                    &run,
                    &identity,
                    &fingerprint,
                    "2.1",
                    "bundle",
                    &artifacts,
                    files,
                )
                .unwrap();
                job::save_json(&run.join("device.json"), &json!({"identity": identity})).unwrap();
                job::save_json(&run.join("inputs.json"), &json!({"bundle": "bundle"})).unwrap();
                job::save_json(&run.join("result.json"), &json!({"state": state})).unwrap();
                let marker = activation_marker(image, files.loader);
                for (folder, name, bytes) in [
                    ("Firmware", "loader.bin", files.loader),
                    ("Firmware", "renewos.bin", image),
                    ("Firmware", "active.bin", marker.as_slice()),
                    ("System", "system.rsi", files.system),
                    ("Themes", "renew-dark.rvt", files.theme),
                    ("Themes", "renew-ui.ttf", files.font.unwrap()),
                ] {
                    job::save_json(&run.join(format!("upload-{name}.json")), &json!({
                        "sha256": sha256(bytes), "destination": format!("/RenewOS/{folder}/{name}")
                    })).unwrap();
                }
                run
            };
        let mounted = Files {
            loader: sha256(b"device-specific"),
            osos: sha256(b"first"),
            system: sha256(b"matching system"),
            theme: sha256(b"matching theme"),
            font: Some(sha256(b"private font")),
        };
        let run = save_run(b"first", "files_updated");
        assert!(load(data, &identity).unwrap().is_none());
        for wrong in [
            Files {
                loader: sha256(b"different"),
                ..mounted.clone()
            },
            Files {
                system: sha256(b"other release"),
                ..mounted.clone()
            },
            Files {
                theme: sha256(b"other theme"),
                ..mounted.clone()
            },
            Files {
                font: None,
                ..mounted.clone()
            },
        ] {
            assert!(confirm(data, &wrong).is_err());
        }
        confirm(data, &mounted).unwrap();
        save_run(b"second", "failed");
        assert!(confirm(
            data,
            &Files {
                osos: sha256(b"second"),
                ..mounted.clone()
            }
        )
        .is_err());
        save_run(b"third", "installer_sent");
        let (_, bootloader, files) = load(data, &identity).unwrap().unwrap();
        assert_eq!(bootloader, fingerprint);
        assert_eq!(files.osos, b"first");
        assert_eq!(files.loader, b"device-specific");
        assert_eq!(files.system, b"matching system");
        assert_eq!(files.theme, b"matching theme");
        assert_eq!(files.font.unwrap(), b"private font");
        let mut other = identity.clone();
        other.serial = "OTHER".into();
        assert!(load(data, &other).is_err());
        fs::write(run.join("firmware/system.rsi"), b"corrupt").unwrap();
        assert!(load(data, &identity).is_err());
        assert!(confirm(data, &mounted).is_err());
        fs::write(run.join("firmware/system.rsi"), b"matching system").unwrap();
        fs::remove_file(run.join("upload-active.bin.json")).unwrap();
        assert!(load(data, &identity).is_err());
        assert!(confirm(data, &mounted).is_err());
    }
}
