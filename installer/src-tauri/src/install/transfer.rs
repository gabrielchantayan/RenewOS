use super::{
    job::{InstallOutcome, Job},
    migration::Migration,
    recovery::Files,
    Result,
};
use renewos_bundle::assembly;
use renewos_device::{Session, UploadFile, UploadHelper, UploadOptions};
use std::io::Cursor;

/// Each upload costs about three seconds of fixed work plus a second per MB,
/// so a file weighs its bytes plus this many.
const FILE_OVERHEAD_BYTES: u64 = 3 << 20;
const BYTES_PER_SECOND: u64 = 1 << 20;

/// Share of the upload phase spent hashing the files before the helper launches.
const HASH_SHARE: f64 = 0.1;

/// Where each transfer sub-stage lies within a file's share, as (start, end).
fn band(stage: &str) -> Option<(f64, f64)> {
    Some(match stage {
        "upload" => (0.0, 0.55),
        "write" => (0.55, 0.9),
        "verify" => (0.9, 1.0),
        "complete" => (1.0, 1.0),
        _ => return None,
    })
}

pub(super) fn inspect_storage(
    session: Session,
    helper: &UploadHelper,
    required: u32,
    job: &mut Job<'_>,
) -> Result<(Session, renewos_device::StorageReport)> {
    job.stage("storage", "Checking storage")?;
    let directory = job.directory.clone();
    let (returned, storage) =
        session.inspect_storage_with_diagnostics(helper, required, Some(&directory), |detail| {
            job.log(detail)
        })?;

    job.save_json("storage.json", &storage)?;
    job.emit(
        format!(
            "{} bytes free; loader: {}; firmware: {}; system: {}; activation: {}; backup: {}",
            storage.free_bytes,
            storage.companion_exists,
            storage.osos_exists,
            storage.system_exists,
            storage.active_exists,
            storage.previous_active_exists
        ),
        None,
    );

    Ok((returned, storage))
}

/// One install file: its job stage, the name shown in progress and where it goes.
struct Upload<'a> {
    stage: &'static str,
    name: &'static str,
    destination: &'static str,
    bytes: &'a [u8],
}

fn transaction<'a>(
    files: Files<&'a [u8]>,
    migration: Migration<'a>,
    activation: &'a [u8; 16],
) -> Result<(Vec<Upload<'a>>, usize)> {
    let mut uploads = vec![
        Upload {
            stage: "uploadLoader",
            name: "companion loader",
            destination: renewos_device::LOADER_PATH,
            bytes: files.loader,
        },
        Upload {
            stage: "uploadOsos",
            name: "RenewOS firmware",
            destination: renewos_device::FIRMWARE_PATH,
            bytes: files.osos,
        },
        Upload {
            stage: "uploadSystem",
            name: "RenewOS system image",
            destination: renewos_device::SYSTEM_PATH,
            bytes: files.system,
        },
        Upload {
            stage: "uploadSystem",
            name: "RenewOS theme",
            destination: "/RenewOS/Themes/renew-dark.rvt",
            bytes: files.theme,
        },
    ];
    if let Some(font) = files.font {
        uploads.push(Upload {
            stage: "uploadSystem",
            name: "RenewOS font",
            destination: "/RenewOS/Themes/renew-ui.ttf",
            bytes: font,
        });
    }
    if let Some(selection) = migration.selection {
        uploads.push(Upload {
            stage: "uploadSystem",
            name: "RenewOS theme selection",
            destination: "/RenewOS/Data/Theme.rnt",
            bytes: selection.bytes(),
        });
    }
    let first_batch = uploads.len();
    if migration.record {
        uploads.push(Upload {
            stage: "activate",
            name: "migration receipt",
            destination: "/RenewOS/Firmware/migration-v1.done",
            bytes: assembly::MIGRATION_RECEIPT,
        });
    }
    uploads.push(Upload {
        stage: "activate",
        name: "RenewOS activation",
        destination: renewos_device::ACTIVATION_PATH,
        bytes: activation,
    });
    for upload in &uploads {
        if upload.bytes.is_empty() {
            return Err(format!("Empty install file: {}", upload.destination).into());
        }
    }
    Ok((uploads, first_batch))
}

impl Upload<'_> {
    fn options(&self) -> UploadOptions {
        UploadOptions {
            destination: self.destination.into(),
            // A malformed or interrupted migration receipt is not authoritative.
            overwrite: true,
        }
    }
}

pub(super) fn install(
    mut session: Session,
    helper: &UploadHelper,
    files: Files<&[u8]>,
    migration: Migration<'_>,
    nor_installer: Option<&[u8]>,
    job: &mut Job<'_>,
) -> Result<InstallOutcome> {
    // The image's indexed service hashes must also match the linked runtime.
    renewos_device::validate_firmware_system(files.osos, files.system)?;
    let activation = assembly::activation_marker(files.osos, files.loader);
    let (uploads, first_batch) = transaction(files, migration, &activation)?;
    let required = u32::try_from(uploads.iter().map(|u| u.bytes.len()).sum::<usize>())?;
    let weights: Vec<u64> = uploads
        .iter()
        .map(|u| FILE_OVERHEAD_BYTES + u.bytes.len() as u64)
        .collect();
    job.set_weight(
        "upload",
        (weights.iter().sum::<u64>() / BYTES_PER_SECOND) as u32,
    );
    // Mode 8 snapshots the last active set, copies missing legacy data and
    // checks free space before invalidating activation. No cancellation after
    // that boundary, including during helper relaunches between batches.
    job.begin_transaction(
        "uploadLoader",
        "Backing up RenewOS and preserving user data",
    )?;
    let directory = job.directory.clone();
    (session, ()) = session.prepare_install(helper, required, Some(&directory), |s| job.log(s))?;
    session = upload_batch(session, helper, &uploads[..first_batch], &weights, 0, job)?;
    // Each publication depends on verified reports and return to DFU for the
    // prior batch. In particular no incomplete image can acquire active.bin.
    for first in first_batch..uploads.len() {
        session = upload_batch(
            session,
            helper,
            &uploads[first..=first],
            &weights,
            first,
            job,
        )?;
    }
    job.files_verified();
    let Some(nor_installer) = nor_installer else {
        job.begin_restart()?;
        session.restart()?;
        job.emit(
            "UPDATE: disk files verified; restart requested; NOR unchanged",
            None,
        );
        return Ok(InstallOutcome::FilesUpdated);
    };
    job.begin_bootloader()?;
    session.install_bootloader(nor_installer, |done, total| {
        job.emit(
            "Sending bootloader installer",
            Some((done as u64, total as u64)),
        )
    })?;
    job.emit("Bootloader installer sent", None);
    Ok(InstallOutcome::InstallerSent)
}

/// Sends `uploads` through one helper session and saves a report per file of every
/// batch whose last file was verified, also when a later batch fails. `weights`
/// covers every file of the install and `first` is the index of `uploads[0]` in it.
fn upload_batch(
    session: Session,
    helper: &UploadHelper,
    uploads: &[Upload<'_>],
    weights: &[u64],
    first: usize,
    job: &mut Job<'_>,
) -> Result<Session> {
    let report_name = |file: &Upload| {
        format!(
            "upload-{}.json",
            file.destination.rsplit('/').next().unwrap()
        )
    };
    let total_weight: u64 = weights.iter().sum();
    let mut cursors: Vec<Cursor<&[u8]>> = uploads.iter().map(|u| Cursor::new(u.bytes)).collect();
    let mut files: Vec<UploadFile<'_>> = cursors
        .iter_mut()
        .zip(uploads)
        .map(|(input, upload)| UploadFile {
            input,
            options: upload.options(),
        })
        .collect();
    job.stage(uploads[0].stage, &format!("Preparing {}", uploads[0].name))?;
    let log_job = std::cell::RefCell::new(&mut *job);
    // Hashing runs over every file before the launch and keeps the current stage.
    let mut current = 0;
    let uploaded = session.upload_files(
        helper,
        &mut files,
        |p| {
            let Upload { stage, name, .. } = &uploads[p.file];
            let mut job = log_job.borrow_mut();
            if p.stage != "hash" && current != p.file {
                current = p.file;
                job.stage(stage, &format!("Preparing {name}"))
                    .map_err(|e| renewos_device::Error::Invalid(e.to_string()))?;
            }
            if p.total > 0 {
                let file = first + p.file;
                let before: u64 = weights[..file].iter().sum();
                let through = |within: f64| {
                    (before as f64 + weights[file] as f64 * within) / total_weight as f64
                };
                let count = p.completed as f64 / p.total as f64;
                if p.stage == "hash" {
                    job.set_fraction(HASH_SHARE * through(count));
                } else if let Some((start, end)) = band(p.stage) {
                    let within = start + (end - start) * count;
                    job.set_fraction(HASH_SHARE + (1.0 - HASH_SHARE) * through(within));
                }
            }
            let detail = match p.stage {
                "hash" => format!("Checking {name}"),
                "launch" => "Starting transfer helper".into(),
                "upload" => format!("Uploading {name}"),
                "write" => format!("Writing {name}"),
                "verify" => format!("Verifying {name}"),
                "dfu-return" => "Reconnecting to iPod".into(),
                "complete" => format!("Verified {name}"),
                _ => format!("Preparing {name}"),
            };
            let progress = match p.stage {
                "hash" | "upload" | "write" | "verify" | "complete" => Some((p.completed, p.total)),
                _ => None,
            };
            job.emit(detail, progress);
            Ok(())
        },
        |detail| log_job.borrow_mut().log(detail),
    );
    let (session, reports) = match uploaded {
        Ok(uploaded) => (uploaded.session, uploaded.reports),
        Err(failure) => {
            for (upload, report) in uploads.iter().zip(&failure.reports) {
                if let Err(e) = job.save_json(&report_name(upload), report) {
                    job.log(format!("Could not save {}.json: {e}", upload.stage));
                }
            }
            return Err(failure.into());
        }
    };
    if reports.len() != uploads.len() {
        return Err("Not every staged file was verified. Activation stopped.".into());
    }
    for (upload, report) in uploads.iter().zip(&reports) {
        job.save_json(&report_name(upload), report)?;
        if report.destination != upload.destination
            || report.bytes != upload.bytes.len() as u64
            || report.sha256 != renewos_bundle::sha256(upload.bytes)
        {
            return Err(format!("Verification failed for {}", upload.destination).into());
        }
    }
    Ok(session)
}

#[cfg(test)]
mod tests {
    use super::*;

    fn release() -> Files<&'static [u8]> {
        Files {
            loader: b"personalized loader",
            osos: b"firmware",
            system: b"matching system",
            theme: b"matching theme",
            font: None,
        }
    }

    #[test]
    fn incomplete_files_never_produce_an_activation_plan() {
        let complete = release();
        let marker = assembly::activation_marker(complete.osos, complete.loader);
        for missing in [
            Files {
                system: &[][..],
                ..complete
            },
            Files {
                theme: &[][..],
                ..complete
            },
            Files {
                osos: &[][..],
                ..complete
            },
            Files {
                loader: &[][..],
                ..complete
            },
            Files {
                font: Some(&[][..]),
                ..complete
            },
        ] {
            assert!(transaction(missing, Migration::default(), &marker).is_err());
        }
    }

    #[test]
    fn every_interruption_before_the_final_batch_leaves_the_boot_gate_closed() {
        let mut files = release();
        files.font = Some(b"private font");
        let marker = assembly::activation_marker(files.osos, files.loader);
        for record in [false, true] {
            let migration = Migration {
                record,
                ..Default::default()
            };
            let (uploads, staged) = transaction(files, migration, &marker).unwrap();
            let destinations: Vec<_> = uploads[..staged].iter().map(|u| u.destination).collect();
            assert_eq!(
                destinations,
                [
                    "/RenewOS/Firmware/loader.bin",
                    "/RenewOS/Firmware/renewos.bin",
                    "/RenewOS/System/system.rsi",
                    "/RenewOS/Themes/renew-dark.rvt",
                    "/RenewOS/Themes/renew-ui.ttf",
                ]
            );
            assert_eq!(uploads[2].bytes, files.system);
            assert_eq!(uploads[4].bytes, files.font.unwrap());
            let publish = &uploads[staged..];
            if record {
                assert_eq!(
                    publish[0].destination,
                    "/RenewOS/Firmware/migration-v1.done"
                );
                assert_eq!(publish[0].bytes, assembly::MIGRATION_RECEIPT);
            }
            let activation = &publish[usize::from(record)];
            assert_eq!(activation.destination, "/RenewOS/Firmware/active.bin");
            assert_eq!(activation.bytes, marker);
            assert_eq!(publish.len(), 1 + usize::from(record));
        }
    }
}
