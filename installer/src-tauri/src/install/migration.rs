use super::{theme::ThemeFile, Result};
use crate::extensions::{compatible, firmware::capabilities};
use renewos_bundle::VerifiedBundle;
use renewos_device::ExtensionInventory;

const PRIMARY: &str = "/RenewOS/Extensions/";

// OS installation never writes RVXs, even on a fresh iPod. The migration
// receipt belongs to the helper's copy-only legacy user data migration.
#[derive(Default)]
pub(super) struct Migration<'a> {
    pub selection: Option<&'a ThemeFile>,
    pub record: bool,
    pub check_extensions: bool,
    pub summary: Vec<String>,
}

pub(super) fn plan<'a>(
    bundle: &VerifiedBundle,
    inventory: Option<&ExtensionInventory>,
    selection: Option<&'a ThemeFile>,
) -> Result<Migration<'a>> {
    let inventory = inventory.ok_or("This installation requires an extension inventory.")?;
    let (api, firmware) = capabilities(bundle.file("osos", "data")?)
        .ok_or("Firmware lacks a RenewOS capability record.")?;
    Ok(plan_files(inventory, selection, api, firmware))
}

fn plan_files<'a>(
    inventory: &ExtensionInventory,
    selection: Option<&'a ThemeFile>,
    api: u32,
    firmware: u32,
) -> Migration<'a> {
    let mut migration = Migration {
        selection,
        record: !inventory.migrated,
        ..Default::default()
    };
    for old in &inventory.files {
        if !old.path.starts_with(PRIMARY) {
            continue; // Legacy files belong to the previous OS, even when the ID matches.
        }
        if old.id.is_empty() || !compatible(old.sdk, old.minimum, old.target, api, firmware) {
            migration.check_extensions = true;
            migration.summary.push(format!(
                "Keeping {} (unrecognized or incompatible with this firmware)",
                old.path
            ));
        }
    }
    if !inventory.migrated {
        migration.summary.push(
            "Copying missing settings and user data; keeping the previous installation intact."
                .into(),
        );
    }
    migration
}

#[cfg(test)]
mod tests {
    use super::*;
    mod renewos;
}
