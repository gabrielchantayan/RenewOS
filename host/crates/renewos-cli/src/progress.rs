// SPDX-License-Identifier: GPL-3.0-only

use std::{
    io::{self, Write},
    time::{Duration, Instant},
};

#[derive(Default)]
pub(super) struct Progress {
    last: Option<(&'static str, u64, Instant)>,
}

impl Progress {
    pub fn write(
        &mut self,
        stage: &str,
        completed: u64,
        total: u64,
        json: bool,
        out: &mut impl Write,
    ) -> io::Result<()> {
        if json {
            return Ok(());
        }
        let label = match stage {
            "hash" => "Hashing input",
            "launch" => "Starting upload",
            "upload" => "Uploading",
            "write" => "Writing file",
            "verify" => "Verifying file",
            "verify-stage" => "Verifying staged file",
            "backup" => "Backing up previous file",
            "verify-backup" => "Verifying backup",
            "restore" => "Restoring previous file",
            "verify-restore" => "Verifying restored file",
            "readback" => "Comparing device readback",
            "dfu-return" => "Returning to DFU",
            "decrypt" => "Decrypting",
            "nor_read" => "Reading NOR",
            "nor_verify" => "Verifying NOR",
            _ => return Ok(()),
        };
        // USB Debug knows the new file's size but not the old file's.
        if matches!(
            stage,
            "backup" | "verify-backup" | "restore" | "verify-restore"
        ) {
            let now = Instant::now();
            if self.last.is_some_and(|(previous, bytes, printed)| {
                previous == label
                    && (bytes == completed || now.duration_since(printed) < Duration::from_secs(1))
            }) {
                return Ok(());
            }
            writeln!(out, "{label}: {completed} bytes")?;
            self.last = Some((label, completed, now));
            return Ok(());
        }
        let percent = completed
            .min(total)
            .saturating_mul(100)
            .checked_div(total)
            .unwrap_or(100);
        let now = Instant::now();
        if let Some((previous, value, printed)) = self.last {
            if previous == label
                && (percent == value
                    || (percent < 100
                        && (percent < value + 5
                            || now.duration_since(printed) < Duration::from_secs(1))))
            {
                return Ok(());
            }
        }
        if total <= 1 {
            writeln!(out, "{label}…")?;
        } else {
            writeln!(out, "{label}: {percent}%")?;
        }
        self.last = Some((label, percent, now));
        Ok(())
    }
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn backup_and_recovery_show_bytes_not_a_fictitious_percentage() {
        let mut progress = Progress::default();
        let mut output = Vec::new();
        for stage in ["backup", "verify-backup", "restore", "verify-restore"] {
            progress.write(stage, 8192, 0, true, &mut output).unwrap();
        }
        assert!(output.is_empty());
        for stage in [
            "backup",
            "backup",
            "verify-backup",
            "restore",
            "verify-restore",
        ] {
            progress.write(stage, 8192, 0, false, &mut output).unwrap();
        }
        let output = String::from_utf8(output).unwrap();
        assert!(!output.contains('%'));
        assert_eq!(output.matches("8192 bytes").count(), 4);
    }
}
