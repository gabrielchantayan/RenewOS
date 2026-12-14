//! A read-only probe. Unlike the manager, don't recover interrupted game installs here.
use super::{mounts, storage, word, DeviceInfo, Installed, Mount, Result, EDIT};
use crate::install::recovery::Files;
use serde::Serialize;
use sha2::{Digest, Sha256};
use std::{
    fs,
    io::{self, Read},
    path::Path,
};
use tauri::Manager;

#[derive(Serialize)]
pub struct Diagnostics {
    token: String,
    device: DeviceInfo,
    installed: Vec<Installed>,
    unrecognized: Vec<String>,
    #[serde(flatten)]
    files: FirmwareStatus,
    library: Library,
}

#[derive(Serialize)]
struct FirmwareStatus {
    loader: String,
    osos: String,
    active: bool,
    system: Option<String>,
    theme: Option<String>,
    font: Option<String>,
}

#[derive(Default, Serialize)]
struct Library {
    seed: bool,
    snapshot: Option<Snapshot>,
    damaged: Vec<&'static str>,
}

#[derive(Serialize)]
struct Snapshot {
    generation: u32,
    tracks: u32,
    albums: u32,
    artists: u32,
    slot: &'static str,
}

// The stamp binds a generation and source count to the CRC of the embedded
// RDB1. The blob's own CRC omits its checksum word, not four zero bytes.
fn snapshot(mut input: impl Read, slot: &'static str) -> Option<Snapshot> {
    let mut stamp = [0u8; 44];
    input.read_exact(&mut stamp[..4]).ok()?;
    let size = match word(&stamp, 0)? {
        0x32434e52 => 40, // RNC2
        0x33434e52 => 44, // RNC3 adds seed size
        _ => return None,
    };
    input.read_exact(&mut stamp[4..size]).ok()?;
    if crc32fast::hash(&stamp[..size - 4]) != word(&stamp, size - 4)? {
        return None;
    }
    let mut header = [0u8; 92];
    input.read_exact(&mut header).ok()?;
    let total = word(&header, 12)? as usize;
    let tracks = word(&header, 24)?;
    if &header[..4] != b"RDB1"
        || word(&header, 4)? != 1
        || word(&header, 8)? as usize != header.len()
        || word(&header, 20)? != 0
        || !(header.len()..=16 * 1024 * 1024).contains(&total)
        || tracks > u16::MAX.into()
        || tracks != word(&stamp, 8)?
        || word(&header, 16)? != word(&stamp, size - 8)?
    {
        return None;
    }
    let mut crc = crc32fast::Hasher::new();
    crc.update(&header[..16]);
    crc.update(&header[20..]);
    let mut left = total - header.len();
    let mut chunk = [0; 32768];
    while left != 0 {
        let count = left.min(chunk.len());
        input.read_exact(&mut chunk[..count]).ok()?;
        crc.update(&chunk[..count]);
        left -= count;
    }
    if crc.finalize() != word(&header, 16)? {
        return None;
    }
    Some(Snapshot {
        slot,
        generation: word(&stamp, size - 12)?,
        tracks,
        albums: word(&header, 36)?,
        artists: word(&header, 32)?,
    })
}

fn library(root: &Path) -> Result<Library> {
    let mut result = Library::default();
    let Some(dir) = storage::checked_folder(root, "RenewOS/Data", false)? else {
        return Ok(result);
    };
    result.seed = storage::file(&dir.join("library.db"));
    for slot in ["catalog.db", "catalog.bak"] {
        let path = dir.join(slot);
        if fs::symlink_metadata(&path).is_err_and(|e| e.kind() == io::ErrorKind::NotFound) {
            continue;
        }
        if let Some(info) = storage::regular(&path)
            .ok()
            .and_then(|file| snapshot(file, slot))
        {
            if result
                .snapshot
                .as_ref()
                .is_none_or(|old| info.generation.wrapping_sub(old.generation) as i32 > 0)
            {
                result.snapshot = Some(info);
            }
        } else {
            result.damaged.push(slot);
        }
    }
    Ok(result)
}

fn read_asset(root: &Path, folder: &str, name: &str) -> Result<Option<Vec<u8>>> {
    let Some(dir) = storage::checked_folder(root, folder, false)? else {
        return Ok(None);
    };
    let path = dir.join(name);
    if !storage::file(&path) {
        return Ok(None);
    }
    let file = storage::regular(&path)?;
    let size = file.metadata().map_err(|e| e.to_string())?.len();
    if !(1..=renewos_bundle::MAX_ASSET_BYTES as u64).contains(&size) {
        return Ok(None);
    }
    let mut image = Vec::with_capacity(size as usize);
    file.take(size + 1)
        .read_to_end(&mut image)
        .map_err(|e| e.to_string())?;
    Ok((image.len() as u64 == size).then_some(image))
}

fn system_hash(root: &Path, payload: &[u8]) -> Result<Option<String>> {
    let Some(image) = read_asset(root, "RenewOS/System", "system.rsi")? else {
        return Ok(None);
    };
    let Ok(index) = renewos_device::system_index(&image) else {
        return Ok(None);
    };
    Ok(payload
        .windows(index.len())
        .any(|w| w == index)
        .then(|| renewos_bundle::sha256(&image)))
}

fn firmware_hashes(root: &Path, payload: &[u8]) -> Result<FirmwareStatus> {
    let dir = storage::checked_folder(root, storage::FIRMWARE_FOLDER, false)?
        .ok_or("No RenewOS firmware folder. Install RenewOS before creating a recovery point.")?;
    let mut expected = [0u8; 16];
    let mut hash = |name: &str, offset: usize| -> Result<String> {
        // Match the bootloader's size/CRC marker without rereading the firmware.
        let mut file = storage::regular(&dir.join(name))?;
        let mut digest = Sha256::new();
        let mut crc = crc32fast::Hasher::new();
        let mut count = 0;
        let mut buffer = [0u8; 32768];
        loop {
            let n = file.read(&mut buffer).map_err(|e| e.to_string())?;
            if n == 0 {
                break;
            }
            count += n;
            if count > renewos_bundle::MAX_ASSET_BYTES {
                return Err(format!("Invalid firmware size: {name}"));
            }
            digest.update(&buffer[..n]);
            crc.update(&buffer[..n]);
        }
        if count == 0 {
            return Err(format!("Empty firmware file: {name}"));
        }
        expected[offset..offset + 4].copy_from_slice(&(count as u32).to_le_bytes());
        expected[offset + 4..offset + 8].copy_from_slice(&crc.finalize().to_le_bytes());
        Ok(format!("{:x}", digest.finalize()))
    };
    let osos = hash("renewos.bin", 0)?;
    let loader = hash("loader.bin", 8)?;
    let mut actual = [0; 16];
    let active = storage::regular(&dir.join("active.bin")).is_ok_and(|mut file| {
        file.metadata().is_ok_and(|m| m.len() == 16)
            && file.read_exact(&mut actual).is_ok()
            && actual == expected
    });
    let asset = |folder: &str, name: &str| -> Result<Option<String>> {
        let Some(folder) = storage::checked_folder(root, folder, false)? else {
            return Ok(None);
        };
        let path = folder.join(name);
        if !storage::file(&path) {
            return Ok(None);
        }
        let mut digest = Sha256::new();
        let max = renewos_bundle::MAX_ASSET_BYTES as u64;
        let count = io::copy(&mut storage::regular(&path)?.take(max + 1), &mut digest)
            .map_err(|e| e.to_string())?;
        Ok((1..=max)
            .contains(&count)
            .then(|| format!("{:x}", digest.finalize())))
    };
    Ok(FirmwareStatus {
        loader,
        osos,
        active,
        system: system_hash(root, payload)?,
        theme: read_asset(root, "RenewOS/Themes", "renew-dark.rvt")?
            .filter(|theme| crate::install::theme::validate_pack(theme).is_ok())
            .map(|theme| renewos_bundle::sha256(&theme)),
        font: asset("RenewOS/Themes", "renew-ui.ttf")?,
    })
}

fn inspect(mount: Mount) -> Result<Diagnostics> {
    let (installed, unrecognized) = storage::scan(&mount.root)?;
    Ok(Diagnostics {
        token: mount.token,
        device: mount.device,
        installed,
        unrecognized,
        files: firmware_hashes(&mount.root, &mount.payload)?,
        library: library(&mount.root)?,
    })
}

#[tauri::command]
pub async fn inspect_renewos() -> Result<Diagnostics> {
    tauri::async_runtime::spawn_blocking(|| {
        let _guard = EDIT.lock().map_err(|e| e.to_string())?;
        let mount =
            mounts::discover(&mounts::roots()?)?.ok_or("Mount one RenewOS iPod and try again.")?;
        inspect(mount)
    })
    .await
    .map_err(|e| e.to_string())?
}

#[tauri::command]
pub async fn confirm_boot(
    app: tauri::AppHandle,
    token: String,
    loader: String,
    osos: String,
    system: String,
    theme: String,
    font: Option<String>,
) -> Result<String> {
    tauri::async_runtime::spawn_blocking(move || {
        let _guard = EDIT.lock().map_err(|e| e.to_string())?;
        let mount = mounts::selected(&token)?;
        let current = firmware_hashes(&mount.root, &mount.payload)?;
        if !current.active
            || loader != current.loader
            || osos != current.osos
            || current.system.as_ref() != Some(&system)
            || current.theme.as_ref() != Some(&theme)
            || current.font != font
        {
            return Err("The installation changed or is incomplete. Check this iPod again.".into());
        }
        let data = app.path().app_data_dir().map_err(|e| e.to_string())?;
        let mounted = Files {
            loader,
            osos,
            system,
            theme,
            font,
        };
        crate::install::recovery::confirm(&data, &mounted).map_err(|e| e.to_string())
    })
    .await
    .map_err(|e| e.to_string())?
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn incomplete_or_mixed_installation_cannot_be_confirmed() {
        let tmp = tempfile::tempdir().unwrap();
        let root = tmp.path();
        let dir = root.join("RenewOS/Firmware");
        fs::create_dir_all(&dir).unwrap();
        fs::write(dir.join("renewos.bin"), b"image").unwrap();
        fs::write(dir.join("loader.bin"), b"loader").unwrap();
        assert!(!firmware_hashes(root, &[]).unwrap().active);
        let marker = renewos_bundle::assembly::activation_marker(b"image", b"loader");
        fs::write(dir.join("active.bin"), marker).unwrap();
        let checked = firmware_hashes(root, &[]).unwrap();
        assert!(checked.active);
        assert!(checked.system.is_none() && checked.theme.is_none());
        fs::create_dir(root.join("RenewOS/System")).unwrap();
        fs::write(root.join("RenewOS/System/system.rsi"), b"system").unwrap();
        fs::create_dir(root.join("RenewOS/Themes")).unwrap();
        fs::write(root.join("RenewOS/Themes/renew-dark.rvt"), b"broken pack").unwrap();
        fs::write(dir.join("loader.bin"), b"other!").unwrap();
        let checked = firmware_hashes(root, &[]).unwrap();
        assert!(
            checked.system.is_none(),
            "A corrupt RSI must not appear as a valid system."
        );
        assert!(checked.theme.is_none());
        assert!(!checked.active);
    }

    fn catalog(generation: u32, tracks: u32) -> Vec<u8> {
        let mut body = vec![0; 128];
        for (off, value) in [(0, 0x31424452), (4, 1), (8, 92), (12, 128), (24, tracks)] {
            body[off..off + 4].copy_from_slice(&value.to_le_bytes());
        }
        let crc = crc32fast::hash(&[&body[..16], &body[20..]].concat());
        body[16..20].copy_from_slice(&crc.to_le_bytes());
        let mut stamp: Vec<_> = [0x33434e52, 0, tracks, 0, 0, 0, 0, 0, generation, crc]
            .into_iter()
            .flat_map(u32::to_le_bytes)
            .collect();
        stamp.extend(crc32fast::hash(&stamp).to_le_bytes());
        stamp.extend(body);
        stamp
    }

    #[test]
    fn read_only_probe_skips_a_torn_newest_slot_and_allows_no_seed() {
        let tmp = tempfile::tempdir().unwrap();
        let root = tmp.path();
        assert!(library(root).unwrap().snapshot.is_none());
        assert_eq!(fs::read_dir(root).unwrap().count(), 0);
        let dir = root.join("RenewOS/Data");
        fs::create_dir_all(&dir).unwrap();
        let first = catalog(u32::MAX, 24);
        let mut second = catalog(0, 29);
        fs::write(dir.join("catalog.db"), &first).unwrap();
        fs::write(dir.join("catalog.bak"), &second).unwrap();
        assert_eq!(library(root).unwrap().snapshot.unwrap().tracks, 29);
        *second.last_mut().unwrap() ^= 1;
        fs::write(dir.join("catalog.bak"), &second).unwrap();
        let checked = library(root).unwrap();
        assert_eq!(checked.snapshot.unwrap().tracks, 24);
        assert!(!checked.seed);
        assert_eq!(checked.damaged, ["catalog.bak"]);
        assert_eq!(fs::read(dir.join("catalog.db")).unwrap(), first);
        assert_eq!(fs::read(dir.join("catalog.bak")).unwrap(), second);
    }
}
