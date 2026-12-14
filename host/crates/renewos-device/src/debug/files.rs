// SPDX-License-Identifier: GPL-3.0-only
//! Bounded EP0 transactions. See renewos/hal/usb-debug/files.h.
use super::{
    invalid, sleep, Debugger, Duration, Instant, Result, FILE_CMD, FILE_DATA, FILE_STATUS,
    VENDOR_IN, VENDOR_OUT,
};
use crate::{
    activation_marker,
    system::{check_system_index, firmware_payload, fnv, word},
    upload::protected_destination,
    validate_firmware_system, UploadProgress, ACTIVATION_PATH, FIRMWARE_PATH, LOADER_PATH,
    SYSTEM_PATH,
};

const OPEN_READ: u16 = 0;
const WRITE: u16 = 1;
const OPEN_WRITE: u16 = 2;
const COMMIT: u16 = 3;
const ABORT: u16 = 4;
const CLOSE: u16 = 8;
const READ: u16 = 0x8000;
const MAX_BLOCK: usize = 4096;
const MAX_PATH: usize = 240;
const COMMIT_IDLE: Duration = Duration::from_secs(120);
const COMMIT_LIMIT: Duration = Duration::from_secs(15 * 60);
const UPGRADE: &str =
    "USB Debug lacks readback. Install current RenewOS with the desktop installer.";

fn nonce() -> Result<u16> {
    let mut bytes = [0; 2];
    getrandom::fill(&mut bytes).map_err(|e| invalid(format!("USB Debug nonce: {e}")))?;
    Ok(u16::from_le_bytes(bytes).max(1))
}

fn validate_upload(path: &str, data: &[u8], firmware: u32) -> Result<()> {
    if data.len() > Debugger::MAX_FILE_BYTES {
        return Err(invalid("USB Debug files are limited to 32 MiB"));
    }
    let lower = path.to_ascii_lowercase();
    if lower.ends_with(".rvpart") || lower.ends_with(".rvbak") {
        return Err(invalid(".rvpart and .rvbak are reserved for USB Debug"));
    }
    if lower.starts_with("/renewos/firmware/") {
        return Err(invalid(
            "Use debug install with /RenewOS/Firmware/renewos.bin",
        ));
    }
    if lower.starts_with("/renewos/system/") && path != SYSTEM_PATH {
        return Err(invalid("Use /RenewOS/System/system.rsi"));
    }
    if lower.starts_with("/renewos/extensions/") {
        if firmware != crate::firmware::firmware_id() {
            return Err(invalid("Unsupported firmware for this extension"));
        }
        crate::validate_extension(path, data)?;
    }
    Ok(())
}

fn check_total(actual: u32, expected: usize) -> Result<()> {
    if actual as usize != expected {
        return Err(invalid(format!(
            "USB Debug reported {actual} bytes, expected {expected}"
        )));
    }
    Ok(())
}

fn progress(stage: &'static str, completed: usize, total: usize) -> UploadProgress {
    UploadProgress {
        file: 0,
        stage,
        completed: completed as u64,
        total: total as u64,
    }
}

/// INFO bit 3: while COMMIT is busy, the error and count fields carry a
/// phase and the bytes processed within it. The old file's size is unknown.
struct Commit<'a> {
    size: usize,
    last: (u32, u32),
    report: &'a mut dyn FnMut(UploadProgress),
}

impl Commit<'_> {
    fn advance(&mut self, phase: u32, bytes: u32) -> bool {
        let (stage, total) = match phase {
            1 => ("verify-stage", self.size),
            2 => ("backup", 0),
            3 => ("verify-backup", 0),
            4 => ("write", self.size),
            5 => ("verify", self.size),
            6 => ("restore", 0),
            7 => ("verify-restore", 0),
            _ => return false,
        };
        // Duplicate polls, stale phases and impossible counts never renew
        // the idle deadline. Only the final OK reply can establish success.
        if (phase, bytes) <= self.last
            || bytes as usize > Debugger::MAX_FILE_BYTES
            || (total != 0 && bytes as usize > total)
        {
            return false;
        }
        self.last = (phase, bytes);
        (self.report)(progress(stage, bytes as usize, total));
        true
    }
}

impl Debugger {
    pub const MAX_FILE_BYTES: usize = 32 * 1024 * 1024;

    fn file_block(&self, path: &str, write: bool) -> Result<usize> {
        if self.info.disk_mode {
            return Err(invalid(
                "Turn Disk Mode off before accessing files via USB Debug",
            ));
        }
        let block = MAX_BLOCK.min(self.info.max_transfer as usize);
        if !self.info.file_readback {
            return Err(invalid(UPGRADE));
        }
        let header = if write { 8 } else { 0 };
        let export_log = !write && path == "/.scrobbler.log";
        let root = path.strip_prefix("/RenewOS/").or_else(|| {
            if write {
                None
            } else {
                path.strip_prefix("/Reprise/")
                    .or_else(|| path.strip_prefix("/Revola/"))
            }
        });
        let valid = root.is_some_and(|tail| {
            tail.split('/').all(|part| {
                !part.is_empty()
                    && !part.ends_with(['.', ' '])
                    && !part.contains(['\\', ':', '*', '?', '"', '<', '>', '|', '~'])
                    && !part.chars().any(char::is_control)
            })
        });
        if path.len() > MAX_PATH
            || path.len() + header > block
            || !(valid || export_log)
            || (write && protected_destination(path))
        {
            return Err(invalid(
                "Expected a valid /RenewOS/... path up to 240 bytes; rollback trees are read-only",
            ));
        }
        Ok(block)
    }

    fn file_status(&mut self, session: u16, mut commit: Option<Commit<'_>>) -> Result<u32> {
        let start = Instant::now();
        let mut deadline = start
            + if commit.is_some() {
                COMMIT_IDLE
            } else {
                Duration::from_secs(15)
            };
        let mut reply = [0; 12];
        loop {
            let n = self
                .transport
                .read(VENDOR_IN, FILE_STATUS, 0, session, &mut reply)?;
            if n != reply.len() {
                return Err(invalid("Short FILE_STATUS reply"));
            }
            match word(&reply, 0) {
                1 if Instant::now() >= deadline => {
                    return Err(invalid(
                        "USB Debug file operation timed out; check readback before resetting",
                    ));
                }
                1 => {
                    if self.info.commit_progress
                        && commit
                            .as_mut()
                            .is_some_and(|c| c.advance(word(&reply, 4), word(&reply, 8)))
                    {
                        deadline = (Instant::now() + COMMIT_IDLE).min(start + COMMIT_LIMIT);
                    }
                    let slow_poll = commit.is_some() || session == 0;
                    sleep(Duration::from_millis(if slow_poll { 10 } else { 1 }));
                }
                2 => return Ok(word(&reply, 8)),
                3 => {
                    let code = word(&reply, 4) as i32;
                    let why = match code {
                        -1001 => "invalid or incomplete transfer",
                        -1002 => "size mismatch",
                        -1003 => "disk readback hash mismatch",
                        -1004 => "restore failed; recover the .rvbak copy before resetting",
                        -1005 => "session expired",
                        -43 => "file not found",
                        _ => "native file operation failed",
                    };
                    return Err(invalid(format!("USB Debug: {why} ({code})")));
                }
                state => return Err(invalid(format!("Unexpected FILE_STATUS state {state}"))),
            }
        }
    }

    fn file_data(&mut self, session: u16, kind: u16, bytes: &[u8]) -> Result<u32> {
        let sent = self
            .transport
            .write(VENDOR_OUT, FILE_DATA, kind, session, bytes)?;
        if sent != bytes.len() {
            return Err(invalid(format!(
                "Short USB Debug write: {sent} of {} bytes",
                bytes.len()
            )));
        }
        self.file_status(session, None)
    }

    fn file_command(&mut self, session: u16, op: u16) -> Result<u32> {
        self.out(FILE_CMD, op, session)?;
        self.file_status(session, None)
    }

    fn read_file(
        &mut self,
        path: &str,
        expected: Option<&[u8]>,
        mut report: impl FnMut(UploadProgress),
    ) -> Result<Vec<u8>> {
        let block = self.file_block(path, false)?;
        let session = nonce()?;
        let result = (|| {
            let size = self.file_data(session, OPEN_READ, path.as_bytes())?;
            if size as usize > Self::MAX_FILE_BYTES {
                return Err(invalid("USB Debug file exceeds 32 MiB"));
            }
            if let Some(data) = expected {
                check_total(size, data.len())?;
            }
            let mut output = if expected.is_some() {
                Vec::new()
            } else {
                vec![0; size as usize]
            };
            let mut scratch = [0; MAX_BLOCK];
            for offset in (0..size as usize).step_by(block) {
                let n = block.min(size as usize - offset);
                let total = self.file_command(session, READ | n as u16)?;
                check_total(total, offset + n)?;
                let buf = if expected.is_some() {
                    &mut scratch[..n]
                } else {
                    &mut output[offset..offset + n]
                };
                let got = self.transport.read(VENDOR_IN, FILE_DATA, 0, session, buf)?;
                if got != n {
                    return Err(invalid(format!(
                        "Short read at {offset}: {got} of {n} bytes"
                    )));
                }
                if expected.is_some_and(|data| data[offset..offset + n] != *buf) {
                    return Err(invalid(format!(
                        "Readback mismatch in {path} at block offset {offset}"
                    )));
                }
                report(progress("readback", offset + n, size as usize));
            }
            check_total(self.file_command(session, CLOSE)?, size as usize)?;
            Ok(output)
        })();
        if result.is_err() {
            let _ = self.file_command(session, ABORT);
        }
        result
    }

    /// Read from the mounted data volume, including the read-only legacy trees.
    pub fn get_file(&mut self, path: &str) -> Result<Vec<u8>> {
        self.read_file(path, None, drop)
    }

    /// Stage, commit, then compare every byte read back from the destination.
    /// A zero progress total during backup or recovery means unknown size.
    pub fn put_file(
        &mut self,
        path: &str,
        bytes: &[u8],
        report: impl FnMut(UploadProgress),
    ) -> Result<u32> {
        validate_upload(path, bytes, self.info.firmware_id)?;
        if path == SYSTEM_PATH {
            let index = crate::system_index(bytes)?;
            check_system_index(&self.get_file(FIRMWARE_PATH)?, index)?;
        }
        self.write_verified(path, bytes, report)
    }

    fn write_verified(
        &mut self,
        path: &str,
        bytes: &[u8],
        mut report: impl FnMut(UploadProgress),
    ) -> Result<u32> {
        let block = self.file_block(path, true)?;
        let session = nonce()?;
        let result = (|| {
            let mut start = [0; MAX_PATH + 8];
            start[..4].copy_from_slice(&(bytes.len() as u32).to_le_bytes());
            start[4..8].copy_from_slice(&fnv(bytes).to_le_bytes());
            start[8..8 + path.len()].copy_from_slice(path.as_bytes());
            check_total(
                self.file_data(session, OPEN_WRITE, &start[..8 + path.len()])?,
                0,
            )?;
            let mut offset = 0;
            for chunk in bytes.chunks(block) {
                let total = self.file_data(session, WRITE, chunk)?;
                offset += chunk.len();
                check_total(total, offset)?;
                report(progress("upload", offset, bytes.len()));
            }
            self.out(FILE_CMD, COMMIT, session)?;
            let commit = Commit {
                size: bytes.len(),
                last: (0, 0),
                report: &mut report,
            };
            check_total(self.file_status(session, Some(commit))?, bytes.len())
        })();
        if let Err(e) = result {
            let _ = self.file_command(session, ABORT);
            return Err(e);
        }
        self.read_file(path, Some(bytes), report)?;
        Ok(bytes.len() as u32)
    }

    /// Verify the system index and existing personalized loader before replacing
    /// anything. Publish the new activation record only after full readback.
    pub fn install_firmware(
        &mut self,
        osos: &[u8],
        system: Option<&[u8]>,
        mut report: impl FnMut(UploadProgress),
    ) -> Result<u32> {
        match system {
            Some(bytes) => validate_firmware_system(osos, bytes)?,
            None => {
                firmware_payload(osos)?;
                validate_firmware_system(osos, &self.get_file(SYSTEM_PATH)?)?;
            }
        }
        let active = self.get_file(ACTIVATION_PATH)?;
        let loader = self.get_file(LOADER_PATH)?;
        let marker = activation_marker(osos, &loader);
        if loader.len() != 0x2b800 || active.get(8..) != Some(&marker[8..]) {
            return Err(invalid(
                "Existing loader does not match active.bin; repair with the installer",
            ));
        }
        if let Some(bytes) = system {
            self.write_verified(SYSTEM_PATH, bytes, &mut report)?;
        }
        let written = self.write_verified(FIRMWARE_PATH, osos, &mut report)?;
        self.write_verified(ACTIVATION_PATH, &marker, report)?;
        Ok(written)
    }

    /// Firmware installation also updates its activation record.
    pub fn install_file(
        &mut self,
        path: &str,
        bytes: &[u8],
        report: impl FnMut(UploadProgress),
    ) -> Result<u32> {
        if path == FIRMWARE_PATH {
            return self.install_firmware(bytes, None, report);
        }
        self.put_file(path, bytes, report)
    }
}
