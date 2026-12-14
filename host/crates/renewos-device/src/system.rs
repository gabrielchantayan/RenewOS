// SPDX-License-Identifier: GPL-3.0-only
//! Structural checks shared by bundle ingestion and USB Debug installation.
use crate::{invalid, Result};

pub const FIRMWARE_PATH: &str = "/RenewOS/Firmware/renewos.bin";
pub const LOADER_PATH: &str = "/RenewOS/Firmware/loader.bin";
pub const ACTIVATION_PATH: &str = "/RenewOS/Firmware/active.bin";
pub const SYSTEM_PATH: &str = "/RenewOS/System/system.rsi";

// RSI1 order is part of the firmware ABI, not a discovery or dependency order.
const SERVICES: [&str; 14] = [
    "codec",
    "dsp",
    "album-artists",
    "clicker-modes",
    "equalizer",
    "eu-volume-limit",
    "file-info",
    "flac",
    "library-sorting",
    "ogg",
    "playback-log",
    "playback-queue",
    "usb-debug",
    "renewos",
];
const RECORD: usize = 44;
const INDEX: usize = 8 + SERVICES.len() * RECORD;

/// The bootloader checks both full files, including the personalized companion.
pub fn activation_marker(osos: &[u8], companion: &[u8]) -> [u8; 16] {
    let mut marker = [0; 16];
    for (slot, data) in marker.chunks_exact_mut(8).zip([osos, companion]) {
        slot[..4].copy_from_slice(&(data.len() as u32).to_le_bytes());
        slot[4..].copy_from_slice(&crc32fast::hash(data).to_le_bytes());
    }
    marker
}

pub(crate) fn fnv(bytes: &[u8]) -> u32 {
    bytes.iter().fold(2166136261, |h, &b| {
        (h ^ u32::from(b)).wrapping_mul(16777619)
    })
}

pub(crate) fn word(bytes: &[u8], at: usize) -> u32 {
    u32::from_le_bytes(bytes[at..at + 4].try_into().unwrap())
}

// RSM1 services and RVX0 extensions share the native module link layout.
fn valid_module(bytes: &[u8], magic: &[u8; 4], id: &str, firmware: u32) -> bool {
    if !(28 + 56..=16 * 1024 * 1024).contains(&bytes.len())
        || &bytes[..4] != magic
        || word(bytes, 4) != 1
        || word(bytes, 12) != firmware
        || &bytes[28..32] != b"RVMF"
        || word(bytes, 32) != 5
    {
        return false;
    }
    let manifest = word(bytes, 16) as usize;
    let entries = word(bytes, 20) as usize;
    let modules = word(bytes, 44) as usize;
    let sites = word(bytes, 48) as usize;
    let strings = word(bytes, 52) as usize;
    let offset = u16::from_le_bytes([bytes[56], bytes[57]]) as usize;
    if !(56..=1024).contains(&manifest)
        || !(1..=4096).contains(&entries)
        || 28 + manifest.next_multiple_of(4) + 20 * entries > bytes.len()
        || !(1..=15).contains(&modules)
        || modules > entries
        || !(0x20000..=0x20013).contains(&word(bytes, 36))
        || sites > 8
        || strings > manifest - 56
        || manifest != 56 + modules * 8 + sites * 12 + strings
        || offset >= strings
        || id.is_empty()
    {
        return false;
    }
    let end = 28 + manifest;
    bytes[end - strings + offset..end]
        .strip_prefix(id.as_bytes())
        .is_some_and(|s| s.first() == Some(&0))
        && fnv(&bytes[28..]) == word(bytes, 24)
}

/// A file in Extensions must be an optional RVX, not an extracted system service.
pub fn validate_extension(path: &str, bytes: &[u8]) -> Result<()> {
    let id = path
        .strip_prefix("/RenewOS/Extensions/")
        .and_then(|s| s.strip_suffix(".rvx"))
        .ok_or_else(|| invalid("Use /RenewOS/Extensions/<id>.rvx"))?;
    if !valid_extension(bytes, id, crate::firmware::firmware_id()) {
        return Err(invalid(
            "Invalid optional RVX package, firmware, manifest id or body hash",
        ));
    }
    Ok(())
}

fn valid_extension(bytes: &[u8], id: &str, firmware: u32) -> bool {
    matches!(id.as_bytes().first(), Some(b'a'..=b'z'))
        && id.len() <= 32
        && id
            .bytes()
            .all(|c| c.is_ascii_lowercase() || c.is_ascii_digit() || matches!(c, b'-' | b'_'))
        && !SERVICES.contains(&id)
        && !matches!(id, "appearance" | "core" | "reprise" | "rv")
        && valid_module(bytes, b"RVX0", id, firmware)
        && (0x2000c..=0x2ffff).contains(&word(bytes, 8))
}

/// Verify the complete, ordered RSI1 index and each service's identity and checksum.
pub fn validate_system_image(image: &[u8]) -> Result<()> {
    if !(INDEX..=32 * 1024 * 1024).contains(&image.len())
        || &image[..4] != b"RSI1"
        || word(image, 4) as usize != SERVICES.len()
    {
        return Err(invalid("Expected a complete RenewOS RSI1 system image"));
    }
    let firmware = crate::firmware::firmware_id();
    let mut end = INDEX;
    for (record, id) in image[8..INDEX].chunks_exact(RECORD).zip(SERVICES) {
        let start = word(record, 32) as usize;
        let size = word(record, 36) as usize;
        if !record.starts_with(id.as_bytes())
            || record[id.len()..32].iter().any(|&byte| byte != 0)
            || start != end.next_multiple_of(4)
            || start > image.len()
            || size > image.len() - start
            || image[end..start].iter().any(|&byte| byte != 0)
        {
            return Err(invalid(format!("Invalid system index for {id}")));
        }
        end = start + size;
        let module = &image[start..end];
        if !valid_module(module, b"RSM1", id, firmware)
            || word(module, 24) != word(record, 40)
            || word(module, 8) != 0x20013
        {
            return Err(invalid(format!("Invalid RenewOS system service: {id}")));
        }
    }
    if end != image.len() {
        return Err(invalid("Unexpected trailing system data"));
    }
    Ok(())
}

/// Borrow the exact index pinned by firmware, only after verifying all bodies.
pub fn system_index(image: &[u8]) -> Result<&[u8]> {
    validate_system_image(image)?;
    Ok(&image[..INDEX])
}

/// Validate both files before replacing either one. The runtime pins the full
/// RSI1 index, including the checksums, in the linked payload after the Apple body.
pub fn validate_firmware_system(osos: &[u8], system: &[u8]) -> Result<()> {
    check_system_index(osos, system_index(system)?)
}

pub(crate) fn firmware_payload(osos: &[u8]) -> Result<&[u8]> {
    const PAYLOAD_OFFSET: usize = 0xa24500;
    const PAYLOAD_BYTES: usize = 0xf0000;
    if !(PAYLOAD_OFFSET + 1..=PAYLOAD_OFFSET + PAYLOAD_BYTES).contains(&osos.len())
        || &osos[..8] != b"87021.0\x02"
        || word(osos, 12) as usize != osos.len() - 0x800
        || word(osos, 16) != word(osos, 12)
        || word(osos, 20) != word(osos, 12)
    {
        return Err(invalid(
            "Expected a complete Classic plaintext RenewOS IMG1",
        ));
    }
    Ok(&osos[PAYLOAD_OFFSET..])
}

pub(crate) fn check_system_index(osos: &[u8], index: &[u8]) -> Result<()> {
    if !firmware_payload(osos)?.windows(INDEX).any(|w| w == index) {
        return Err(invalid(
            "renewos.bin and system.rsi must come from the same build",
        ));
    }
    Ok(())
}

#[cfg(test)]
mod tests {
    use super::*;

    fn put(bytes: &mut [u8], offset: usize, value: u32) {
        bytes[offset..offset + 4].copy_from_slice(&value.to_le_bytes());
    }

    fn image() -> Vec<u8> {
        let mut image = vec![0; INDEX];
        image[..4].copy_from_slice(b"RSI1");
        put(&mut image, 4, SERVICES.len() as u32);
        for (i, id) in SERVICES.iter().enumerate() {
            let record = 8 + RECORD * i;
            let start = image.len().next_multiple_of(4);
            let manifest = 56 + 8 + id.len() + 1;
            let length = 28 + manifest.next_multiple_of(4) + 20 + 1;
            image[record..record + id.len()].copy_from_slice(id.as_bytes());
            put(&mut image, record + 32, start as u32);
            put(&mut image, record + 36, length as u32);
            image.resize(start + length, 0);
            let module = &mut image[start..];
            module[..4].copy_from_slice(b"RSM1");
            put(module, 4, 1);
            put(module, 8, 0x20013);
            put(module, 12, crate::firmware::firmware_id());
            put(module, 16, manifest as u32);
            put(module, 20, 1);
            module[28..32].copy_from_slice(b"RVMF");
            put(module, 32, 5);
            put(module, 36, 0x20013);
            put(module, 44, 1);
            put(module, 52, (id.len() + 1) as u32);
            module[92..92 + id.len()].copy_from_slice(id.as_bytes());
            let hash = fnv(&module[28..]);
            put(module, 24, hash);
            put(&mut image, record + 40, hash);
        }
        image
    }

    #[test]
    fn rejects_split_corrupt_truncated_and_reordered_services() {
        let mut data = image();
        assert_eq!(system_index(&data).unwrap(), &data[..INDEX]);
        for at in [
            0,
            4,
            8,
            40,
            44,
            48,
            INDEX,
            INDEX + 12,
            INDEX + 24,
            data.len() - 1,
        ] {
            data[at] ^= 1;
            assert!(system_index(&data).is_err(), "offset {at}");
            data[at] ^= 1;
        }
        assert!(validate_system_image(&data[..data.len() - 1]).is_err());
        data.push(0);
        assert!(validate_system_image(&data).is_err());
    }

    #[test]
    fn activation_requires_the_index_of_the_installed_system() {
        let data = image();
        let mut osos = vec![0; 0xa24500 + INDEX];
        osos[..8].copy_from_slice(b"87021.0\x02");
        let len = osos.len() as u32 - 0x800;
        for at in [12, 16, 20] {
            put(&mut osos, at, len);
        }
        osos[0xa24500..].copy_from_slice(&data[..INDEX]);
        validate_firmware_system(&osos, &data).unwrap();
        osos[0xa24500 + 48] ^= 1;
        assert!(validate_firmware_system(&osos, &data).is_err());
    }
}
