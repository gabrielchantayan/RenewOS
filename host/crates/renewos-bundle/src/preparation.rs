// SPDX-License-Identifier: GPL-3.0-only
//! Prepare local Apple firmware inputs for assembly.

mod efi;
pub use efi::extract_all as extract_efi_modules;

#[cfg(test)]
mod tests;

mod ipsw;
#[cfg(test)]
use ipsw::extract_image;
pub use ipsw::{unpack_ipsw, FirmwareMetadata, Ipsw, VerifiedAupd, VerifiedOsos};

use crate::{
    assembly::{AppleInputs, INPUT_FILES},
    invalid, write_directory, Result,
};
use std::{collections::BTreeMap, path::Path};

pub struct PreparedInputs {
    files: BTreeMap<String, Vec<u8>>,
}

impl PreparedInputs {
    /// Extract assembly inputs from verified OSOS and AUPD plaintext.
    pub fn from_plaintext(osos: VerifiedOsos, aupd: VerifiedAupd) -> Result<Self> {
        let target = renewos_device::firmware::current();
        let start = target.source.loader_offset;
        let loader = aupd
            .bytes()
            .get(start..start + target.inputs["apple-loader.bin"].bytes)
            .ok_or_else(|| invalid("AUPD loader outside image"))?;
        // The pinned AUPD hash already authenticates the loader and its modules.
        let mut files = efi::extract(loader)?;
        files.retain(|name, _| target.inputs.contains_key(name));
        files.insert("osos.bin".into(), osos.0);
        files.insert("apple-loader.bin".into(), loader.to_vec());
        Ok(Self { files })
    }

    pub fn into_apple_inputs(mut self) -> Result<AppleInputs> {
        let mut inputs = AppleInputs::default();
        for (key, filename) in INPUT_FILES {
            let bytes = self
                .files
                .remove(*filename)
                .ok_or_else(|| invalid(format!("Missing Apple input {filename}")))?;
            inputs.insert(key, bytes)?;
        }
        Ok(inputs)
    }

    /// Write assembly inputs to a new directory.
    pub fn write(&self, directory: &Path) -> Result<()> {
        write_directory(
            directory,
            self.files
                .iter()
                .map(|(name, bytes)| (name.as_str(), bytes.as_slice())),
        )
    }
}
