// SPDX-License-Identifier: GPL-3.0-only

use super::{
    bundle, open_session, parse_selector, print_json, print_report, read_bounded,
    write_check_event, CliResult, Progress,
};
use renewos_device::{
    DeviceSelector, UploadFile, UploadHelper, UploadOptions, ACTIVATION_PATH, FIRMWARE_PATH,
    LOADER_PATH, SYSTEM_PATH,
};
use std::{
    fs::File,
    io::{self, Cursor, Write},
    path::Path,
};

#[derive(Debug, PartialEq, Eq)]
pub(super) struct Args {
    /// Input path and device destination, in upload order.
    files: Vec<(String, String)>,
    helper: Option<String>,
    bundle: Option<String>,
    key: Option<String>,
    overwrite: bool,
    selector: Option<DeviceSelector>,
}

pub(super) fn parse(args: &[String]) -> Result<Args, String> {
    let (mut helper, mut selector, mut bundle, mut key) = (None, None, None, None);
    let mut files: Vec<(String, String)> = Vec::new();
    let mut pending_input = None;
    let mut overwrite = false;
    let mut args = args.iter();
    while let Some(arg) = args.next() {
        if arg == "--overwrite" && !overwrite {
            overwrite = true;
            continue;
        }
        let value = args
            .next()
            .filter(|s| !s.starts_with('-'))
            .ok_or_else(|| format!("{arg} needs a value"))?;
        match arg.as_str() {
            "--input" if pending_input.is_none() => pending_input = Some(value.clone()),
            "--destination" if pending_input.is_some() => {
                files.push((pending_input.take().unwrap(), value.clone()));
            }
            "--input" | "--destination" => {
                return Err("Give --input FILE --destination /PATH in pairs".into())
            }
            "--helper" if helper.is_none() => helper = Some(value.clone()),
            "--bundle" if bundle.is_none() => bundle = Some(value.clone()),
            "--key" if key.is_none() => key = Some(value.clone()),
            "--device" if selector.is_none() => selector = Some(parse_selector(value)?),
            _ => return Err(format!("Unknown or duplicate upload argument: {arg}")),
        }
    }
    if !matches!(
        (&helper, &bundle, &key),
        (Some(_), None, None) | (None, Some(_), Some(_))
    ) {
        return Err(
            "Choose --helper BUILD_DIRECTORY or --bundle DIRECTORY --key PUBLIC_KEY_FILE".into(),
        );
    }
    if pending_input.is_some() {
        return Err("Missing --destination /PATH".into());
    }
    if files.is_empty() {
        return Err("Missing --input FILE --destination /PATH".into());
    }
    let mut destinations = std::collections::BTreeSet::new();
    for (_, destination) in &files {
        UploadOptions {
            destination: destination.clone(),
            overwrite,
        }
        .validate()
        .map_err(|e| e.to_string())?;
        if !destinations.insert(destination.to_ascii_lowercase()) {
            return Err(format!("Duplicate destination: {destination}"));
        }
    }
    Ok(Args {
        files,
        helper,
        bundle,
        key,
        overwrite,
        selector,
    })
}

const THEME_PATH: &str = "/RenewOS/Themes/renew-dark.rvt";

// Do not reopen checked images between validation and publication. Unmanaged
// files continue to stream from their original file descriptors.
enum Source {
    File(File),
    Checked(Cursor<Vec<u8>>),
}

impl Source {
    fn input(&mut self) -> &mut dyn renewos_device::Input {
        match self {
            Self::File(file) => file,
            Self::Checked(data) => data,
        }
    }
}

fn activation_request(files: &[(String, String)], overwrite: bool) -> Result<bool, String> {
    let managed = [
        FIRMWARE_PATH,
        LOADER_PATH,
        SYSTEM_PATH,
        THEME_PATH,
        ACTIVATION_PATH,
    ];
    if !files.iter().any(|(_, path)| {
        ["/RenewOS/Firmware/", "/RenewOS/System/"]
            .iter()
            .any(|prefix| {
                path.get(..prefix.len())
                    .is_some_and(|s| s.eq_ignore_ascii_case(prefix))
            })
    }) {
        return Ok(false);
    }
    if !overwrite
        || files.len() != managed.len()
        || !managed
            .iter()
            .all(|target| files.iter().any(|(_, path)| path == target))
        || files.last().unwrap().1 != ACTIVATION_PATH
    {
        return Err("Firmware uploads require --overwrite and exactly renewos.bin, loader.bin, system.rsi, renew-dark.rvt and active.bin (last) at their canonical /RenewOS paths".into());
    }
    Ok(true)
}

pub(super) fn run(args: Args, json: bool) -> CliResult<u8> {
    let bundle = match (&args.bundle, &args.key) {
        (Some(directory), Some(key)) => Some(renewos_bundle::VerifiedBundle::load(
            Path::new(directory),
            &bundle::trusted_key(key)?,
            env!("CARGO_PKG_VERSION"),
        )?),
        _ => None,
    };
    let helper = match args.helper {
        Some(folder) => {
            let folder = Path::new(&folder);
            UploadHelper::from_bytes(
                &read_bounded(folder.join("upload.dfu"), 0x1f000)?,
                &read_bounded(folder.join("manifest.json"), 16384)?,
            )?
        }
        None => {
            let bundle = bundle.as_ref().ok_or("Missing helper source")?;
            UploadHelper::from_bytes(
                bundle.file("usb_helper", "image")?,
                bundle.file("usb_helper", "descriptor")?,
            )?
        }
    };
    let activate = activation_request(&args.files, args.overwrite)?;
    let mut inputs = Vec::with_capacity(args.files.len());
    let mut required = 0u32;
    for (path, destination) in &args.files {
        let extension = destination
            .get(.."/RenewOS/Extensions/".len())
            .is_some_and(|prefix| prefix.eq_ignore_ascii_case("/RenewOS/Extensions/"));
        if activate || extension {
            let data = read_bounded(path, renewos_bundle::MAX_ASSET_BYTES)?;
            if data.is_empty() {
                return Err(format!("{path}: empty install file").into());
            }
            if extension {
                renewos_device::validate_extension(destination, &data)?;
            } else {
                required += data.len() as u32;
            }
            inputs.push(Source::Checked(Cursor::new(data)));
            continue;
        }
        let input = File::open(path)?;
        let metadata = input.metadata()?;
        if !metadata.is_file() || metadata.len() > renewos_device::MAX_UPLOAD_SIZE {
            return Err(format!(
                "{path}: input must be a regular file, at most 2 GiB minus 1 byte"
            )
            .into());
        }
        inputs.push(Source::File(input));
    }
    if args.files.len() > 1 && !helper.supports_batch_upload() {
        return Err("This helper takes one file per launch; upload the files one by one".into());
    }
    let checked = |target: &str| {
        let index = args
            .files
            .iter()
            .position(|(_, path)| path == target)
            .unwrap();
        let Source::Checked(bytes) = &inputs[index] else {
            unreachable!()
        };
        bytes.get_ref().as_slice()
    };
    if activate {
        if !helper.supports_renewos_migration() {
            return Err("Firmware uploads require a current RenewOS migration helper".into());
        }
        let osos = checked(FIRMWARE_PATH);
        let loader = checked(LOADER_PATH);
        renewos_device::validate_firmware_system(osos, checked(SYSTEM_PATH))?;
        if loader.len() != 0x2b800
            || checked(ACTIVATION_PATH) != renewos_device::activation_marker(osos, loader)
        {
            return Err("Loader or active.bin does not match this firmware pair".into());
        }
    }
    let mut session = open_session(args.selector)?;
    let checks = session.check(|e| {
        let _ = write_check_event(&e, json, &mut io::stderr().lock());
    });
    if !checks.compatible {
        return print_report(&checks, json);
    }
    if let Some(bundle) = bundle {
        let identity = checks.identity.as_ref().ok_or("Missing checked identity")?;
        bundle.require_device(
            identity.hardware_version,
            checks
                .bootrom_sha256
                .as_deref()
                .ok_or("Missing checked BootROM")?,
        )?;
    }
    if activate {
        let identity = checks.identity.as_ref().ok_or("Missing checked identity")?;
        let serial = &checked(LOADER_PATH)[0x25118..0x25128];
        if serial.split(|&b| b == 0).next() != Some(identity.serial.as_bytes()) {
            return Err("Loader was not personalized for this iPod".into());
        }
        (session, ()) = session.prepare_install(&helper, required, None, |_| {})?;
    }
    let mut files: Vec<UploadFile<'_>> = inputs
        .iter_mut()
        .zip(&args.files)
        .map(|(input, (_, destination))| UploadFile {
            input: input.input(),
            options: UploadOptions {
                destination: destination.clone(),
                overwrite: args.overwrite,
            },
        })
        .collect();
    let count = files.len();
    let mut progress = Progress::default();
    let mut current = None;
    let mut emit = |p: renewos_device::UploadProgress| {
        let mut err = io::stderr().lock();
        if count > 1 && p.stage != "hash" && current != Some(p.file) && !json {
            current = Some(p.file);
            progress = Progress::default();
            let _ = writeln!(err, "File {}/{count}: {}", p.file + 1, args.files[p.file].1);
        }
        let _ = progress.write(p.stage, p.completed, p.total, json, &mut err);
        Ok(())
    };
    let (batch, activation) = files.split_at_mut(count - usize::from(activate));
    let result = session.upload_files(&helper, batch, &mut emit, |_| {});
    let result = if activate {
        result.and_then(|first| {
            let mut reports = first.reports;
            let mut result = first.session.upload_files(
                &helper,
                activation,
                |mut p| {
                    p.file += batch.len();
                    emit(p)
                },
                |_| {},
            );
            let last = match &mut result {
                Ok(upload) => &mut upload.reports,
                Err(error) => &mut error.reports,
            };
            reports.append(last);
            *last = reports;
            result
        })
    } else {
        result
    };
    match result {
        Ok(uploaded) => {
            if json {
                print_json(&serde_json::json!({
                    "schema_version": 2,
                    "files": uploaded.reports,
                    "cleanup": uploaded.cleanup,
                }))?;
            } else {
                let mut out = io::stdout().lock();
                for report in &uploaded.reports {
                    writeln!(
                        out,
                        "Uploaded and verified {} bytes to {} in {:.2}s\nSHA-256: {}",
                        report.bytes, report.destination, report.seconds, report.sha256
                    )?;
                }
                writeln!(out, "DFU: ready")?;
            }
            Ok(0)
        }
        Err(error) => {
            if json {
                print_json(&serde_json::json!({
                    "schema_version": 2,
                    "error": error.message,
                    "cleanup": error.cleanup,
                    "files": error.reports,
                }))?;
            } else {
                writeln!(
                    io::stderr().lock(),
                    "Error: {}\nFiles in place before the error: {}\nDFU cleanup: {:?}",
                    error.message,
                    error.reports.len(),
                    error.cleanup
                )?;
            }
            Ok(1)
        }
    }
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn activation_requires_an_explicit_complete_batch_with_marker_last() {
        let mut paths = [
            SYSTEM_PATH,
            LOADER_PATH,
            FIRMWARE_PATH,
            THEME_PATH,
            ACTIVATION_PATH,
        ]
        .map(|path| (String::new(), path.to_owned()));
        assert_eq!(activation_request(&paths, true), Ok(true));
        assert!(activation_request(&paths, false).is_err());
        assert!(activation_request(&paths[1..], true).is_err());
        paths.swap(0, 4);
        assert!(activation_request(&paths, true).is_err());
        paths[0].1.make_ascii_lowercase();
        assert!(activation_request(&paths[..1], true).is_err());
    }

    #[test]
    fn upload_takes_input_destination_pairs_and_overwrite_is_opt_in() {
        let parse_line =
            |s: &str| parse(&s.split_whitespace().map(String::from).collect::<Vec<_>>());
        let single = parse_line("--input os --destination /osos.bin --helper helper").unwrap();
        assert!(!single.overwrite);
        assert_eq!(single.files, vec![("os".into(), "/osos.bin".into())]);
        let pair = parse_line(
            "--input a --destination /a --input b --destination /themes/b --helper helper --overwrite",
        )
        .unwrap();
        assert!(pair.overwrite);
        assert_eq!(
            pair.files,
            vec![("a".into(), "/a".into()), ("b".into(), "/themes/b".into())]
        );
        for line in [
            "--input os --destination /os --bundle b",
            "--input os --destination /os --bundle b --key k --helper h",
            "--input os --destination /os --helper h --key k",
            "--input os --helper h",
            "--destination /os --helper h",
            "--input a --input b --destination /b --helper h",
            "--input a --destination /a --destination /b --helper h",
            "--input a --destination /a --input b --destination /A --helper h",
            "--helper h",
        ] {
            assert!(parse_line(line).is_err(), "{line}");
        }
    }
}
