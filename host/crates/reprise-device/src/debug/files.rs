// SPDX-License-Identifier: GPL-3.0-only
//! Bounded EP0 transactions. See renewos/hal/usb-debug/files.h.
use super::{
    invalid, sleep, Debugger, Duration, Instant, Result, FILE_CMD, FILE_DATA, FILE_STATUS,
    VENDOR_IN, VENDOR_OUT,
};

const OPEN_READ: u16 = 0;
const LEGACY_OPEN: u16 = 1;
const WRITE: u16 = 1;
const OPEN_WRITE: u16 = 2;
const COMMIT: u16 = 3;
const ABORT: u16 = 4;
const CLOSE: u16 = 8;
const RETIRE: u16 = 9;
const READ: u16 = 0x8000;
const MAX_BLOCK: usize = 4096;
const MAX_PATH: usize = 240;
const BOOTSTRAP: &str = "/Reprise/Extensions/000-usb-debug.rvx";
const DEBUG: &str = "/Reprise/Extensions/usb-debug.rvx";
const FIRMWARE: &str = "/Reprise/Firmware/reprise.bin";
const UPGRADE: &str = "USB Debug lacks readback. Bootstrap with debug put usb-debug.rvx /Reprise/Extensions/000-usb-debug.rvx, then debug reset";

fn nonce() -> Result<u16> {
    let mut bytes = [0; 2];
    getrandom::fill(&mut bytes).map_err(|e| invalid(format!("USB Debug nonce: {e}")))?;
    Ok(u16::from_le_bytes(bytes).max(1))
}

fn fnv(bytes: &[u8]) -> u32 {
    bytes.iter().fold(2166136261, |h, &b| {
        (h ^ u32::from(b)).wrapping_mul(16777619)
    })
}

fn word(bytes: &[u8], at: usize) -> u32 {
    u32::from_le_bytes(bytes[at..at + 4].try_into().unwrap())
}

// Match the loader's RVX0/RVMF format, firmware, body hash and manifest id.
// In particular, never let an arbitrary package shadow the working USB Debug.
fn valid_extension(bytes: &[u8], id: &str, firmware: u32) -> bool {
    if bytes.len() < 28 + 56
        || &bytes[..4] != b"RVX0"
        || word(bytes, 4) != 1
        || word(bytes, 12) != firmware
        || &bytes[28..32] != b"RVMF"
        || word(bytes, 32) != 5
    {
        return false;
    }
    let manifest = word(bytes, 16) as usize;
    let entries = word(bytes, 20) as usize;
    let strings = word(bytes, 28 + 24) as usize;
    let offset = u16::from_le_bytes([bytes[56], bytes[57]]) as usize;
    if !(56..=1024).contains(&manifest)
        || !(1..=4096).contains(&entries)
        || 28 + manifest.next_multiple_of(4) + 20 * entries > bytes.len()
        || strings > manifest - 56
        || offset >= strings
        || id.is_empty()
    {
        return false;
    }
    let end = 28 + manifest;
    let text = &bytes[end - strings + offset..end];
    text.strip_prefix(id.as_bytes())
        .is_some_and(|s| s.first() == Some(&0))
        && fnv(&bytes[28..]) == word(bytes, 24)
}

fn validate_upload(path: &str, data: &[u8], firmware: u32) -> Result<()> {
    if data.len() > Debugger::MAX_FILE_BYTES {
        return Err(invalid("USB Debug files are limited to 32 MiB"));
    }
    let lower = path.to_ascii_lowercase();
    if lower.ends_with(".rvpart") || lower.ends_with(".rvbak") {
        return Err(invalid(".rvpart and .rvbak are reserved for USB Debug"));
    }
    if lower.starts_with("/reprise/firmware/") {
        // loader/apple/handoff/osos.h accepts only an expanded OSOS with
        // payload bytes inside the linked reservation (payload/native/layout.h).
        const PAYLOAD_OFFSET: usize = 0xa24500;
        const PAYLOAD_BYTES: usize = 0xf0000;
        if path != FIRMWARE
            || !(PAYLOAD_OFFSET + 1..=PAYLOAD_OFFSET + PAYLOAD_BYTES).contains(&data.len())
            || &data[..8] != b"87021.0\x02"
            || word(data, 12) as usize != data.len() - 0x800
            || word(data, 16) != word(data, 12)
            || word(data, 20) != word(data, 12)
        {
            return Err(invalid(
                "Expected a complete Classic plaintext IMG1 for /Reprise/Firmware/reprise.bin",
            ));
        }
    } else if lower.starts_with("/reprise/extensions/") {
        let id = if path == BOOTSTRAP {
            "usb-debug"
        } else {
            path.strip_prefix("/Reprise/Extensions/")
                .and_then(|s| s.strip_suffix(".rvx"))
                .ok_or_else(|| invalid("Use /Reprise/Extensions/<id>.rvx"))?
        };
        if !valid_extension(data, id, firmware) {
            return Err(invalid(
                "Invalid RVX package, firmware, manifest id or body hash",
            ));
        }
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

impl Debugger {
    pub const MAX_FILE_BYTES: usize = 32 * 1024 * 1024;

    fn file_block(&self, path: &str, write: bool) -> Result<usize> {
        if self.info.disk_mode {
            return Err(invalid(
                "Turn Disk Mode off before accessing files via USB Debug",
            ));
        }
        let block = MAX_BLOCK.min(self.info.max_transfer as usize);
        let header = if write && self.info.file_readback {
            8
        } else {
            0
        };
        let export_log = !write && path == "/.scrobbler.log";
        let in_reprise = path.strip_prefix("/Reprise/").is_some_and(|tail| {
            tail.split('/').all(|part| {
                !part.is_empty()
                    && !part.ends_with(['.', ' '])
                    && !part.contains(['\\', ':', '*', '?', '"', '<', '>', '|', '~'])
                    && !part.chars().any(char::is_control)
            })
        });
        if path.len() > MAX_PATH || path.len() + header > block || !(in_reprise || export_log) {
            return Err(invalid(
                "Expected a valid /Reprise/... file path up to 240 bytes fitting one transfer",
            ));
        }
        Ok(block)
    }

    fn file_status(&mut self, session: u16, commit: bool) -> Result<u32> {
        // Each UI operation has its own deadline; a 10 MiB firmware image is
        // thousands of transfers. Commit also backs up and rereads both files.
        let deadline = Instant::now() + Duration::from_secs(if commit { 120 } else { 15 });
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
                1 => sleep(Duration::from_millis(if commit || session == 0 {
                    10
                } else {
                    1
                })),
                2 => return Ok(word(&reply, 8)),
                3 => {
                    let code = word(&reply, 4) as i32;
                    let why = match code {
                        -1001 => "invalid or incomplete transfer",
                        -1002 => "size mismatch",
                        -1003 => "disk readback hash mismatch",
                        -1004 => "restore failed; recover the .rvbak copy before resetting",
                        -1005 => "session expired",
                        -1006 => "bootstrap differs; install that exact build before upgrading",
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
        self.file_status(session, false)
    }

    fn file_command(&mut self, session: u16, op: u16) -> Result<u32> {
        self.out(FILE_CMD, op, session)?;
        self.file_status(session, op == COMMIT)
    }

    fn read_file(&mut self, path: &str, expected: Option<&[u8]>) -> Result<Vec<u8>> {
        if !self.info.file_readback {
            return Err(invalid(UPGRADE));
        }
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
            }
            check_total(self.file_command(session, CLOSE)?, size as usize)?;
            Ok(output)
        })();
        if result.is_err() {
            let _ = self.file_command(session, ABORT);
        }
        result
    }

    /// Read from the mounted Reprise volume, never from a raw disk interface.
    pub fn get_file(&mut self, path: &str) -> Result<Vec<u8>> {
        self.read_file(path, None)
    }

    /// Stage, commit, then compare every byte read back from the destination.
    /// Legacy devices allow only an explicitly named bootstrap or scratch file;
    /// they confirm counts, not contents. See `info().file_readback`.
    pub fn put_file(&mut self, path: &str, bytes: &[u8]) -> Result<u32> {
        let legacy = !self.info.file_readback;
        let block = self.file_block(path, true)?;
        validate_upload(path, bytes, self.info.firmware_id)?;
        let session = if legacy {
            if path != BOOTSTRAP && path[9..].contains('/') {
                return Err(invalid(UPGRADE));
            }
            self.file_data(0, 0, path.as_bytes())?;
            check_total(self.file_command(0, LEGACY_OPEN)?, 0)?;
            0
        } else {
            nonce()?
        };
        let mut committing = false;
        let result = (|| {
            if !legacy {
                let mut start = [0; MAX_PATH + 8];
                start[..4].copy_from_slice(&(bytes.len() as u32).to_le_bytes());
                start[4..8].copy_from_slice(&fnv(bytes).to_le_bytes());
                start[8..8 + path.len()].copy_from_slice(path.as_bytes());
                check_total(
                    self.file_data(session, OPEN_WRITE, &start[..8 + path.len()])?,
                    0,
                )?;
            }
            let mut offset = 0;
            for chunk in bytes.chunks(block) {
                let total = self.file_data(session, WRITE, chunk)?;
                offset += chunk.len();
                check_total(total, offset)?;
            }
            committing = true;
            check_total(self.file_command(session, COMMIT)?, bytes.len())
        })();
        if let Err(e) = result {
            // Legacy ABORT deletes its destination. Never send it after a
            // lost commit reply; the bootstrap may already be complete.
            if !legacy || !committing {
                let _ = self.file_command(session, ABORT);
            }
            return Err(e);
        }
        if !legacy {
            self.read_file(path, Some(bytes))?;
            if path == DEBUG {
                check_total(self.file_command(nonce()?, RETIRE)?, 0)?;
            }
        }
        Ok(bytes.len() as u32)
    }

    /// An install may be followed by a reset, so it must never fall back to
    /// the legacy write-only protocol.
    pub fn install_file(&mut self, path: &str, bytes: &[u8]) -> Result<u32> {
        if !self.info.file_readback {
            return Err(invalid(UPGRADE));
        }
        self.put_file(path, bytes)
    }
}
