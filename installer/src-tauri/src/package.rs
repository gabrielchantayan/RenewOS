#[cfg(test)]
mod tests;

use crate::firmware::FirmwareState;
use renewos_bundle::VerifiedBundle;
use renewos_device::firmware::Firmware;
use serde::Serialize;

use std::{
    path::Path,
    sync::{Arc, Mutex},
};
#[cfg(not(windows))]
use tauri::path::BaseDirectory;
use tauri::{AppHandle, Manager};
use tauri_plugin_dialog::DialogExt;

#[derive(Default)]
pub struct PackageState(pub Mutex<Option<Arc<VerifiedBundle>>>);

#[derive(Serialize)]
pub struct PackageInfo {
    version: String,
    digest: String,
    filename: Option<String>,
}

pub(crate) const OPTIONAL: [&str; 2] = ["homebrew", "iap_auth_bypass"];

pub(crate) fn optional_extension(
    key: &str,
    bytes: &[u8],
    api: u32,
    firmware: u32,
) -> Result<crate::extensions::package::Package, String> {
    let pkg = crate::extensions::package::parse(bytes)?;
    if pkg.id != key.replace('_', "-")
        || pkg.library
        || !pkg.requires.is_empty()
        || !crate::extensions::compatible(pkg.sdk, pkg.minimum, pkg.target, api, firmware)
    {
        return Err(format!(
            "Bundled extension {key} is incompatible with the target firmware."
        ));
    }
    Ok(pkg)
}

pub(crate) fn validate_optional(bundle: &VerifiedBundle) -> Result<(), String> {
    let payload = bundle.file("osos", "data").map_err(|e| e.to_string())?;
    let (api, firmware) = crate::extensions::firmware::capabilities(payload)
        .ok_or("This package does not contain a RenewOS firmware capability record.")?;
    for key in OPTIONAL {
        let bytes = bundle.file("extensions", key).map_err(|e| e.to_string())?;
        optional_extension(key, bytes, api, firmware)?;
    }
    Ok(())
}

fn package_info(bundle: &VerifiedBundle, filename: Option<String>) -> Result<PackageInfo, String> {
    for component in [
        "usb_helper",
        "osos",
        "companion",
        "nor",
        "renewos_assets",
        "extensions",
    ] {
        if !bundle.manifest().components.contains_key(component) {
            return Err(format!("Package is missing the {component} component."));
        }
    }
    renewos_device::UploadHelper::from_bytes(
        bundle
            .file("usb_helper", "image")
            .map_err(|e| e.to_string())?,
        bundle
            .file("usb_helper", "descriptor")
            .map_err(|e| e.to_string())?,
    )
    .and_then(|helper| helper.validate_platform())
    .map_err(|e| e.to_string())?;
    validate_optional(bundle)?;
    crate::install::theme::validate_pack(
        bundle
            .file("renewos_assets", "theme")
            .map_err(|e| e.to_string())?,
    )
    .map_err(|e| e.to_string())?;
    renewos_bundle::assembly::disk_bytes(bundle).map_err(|e| e.to_string())?;
    renewos_bundle::assembly::nor_installer(bundle).map_err(|e| e.to_string())?;
    Ok(PackageInfo {
        version: bundle.manifest().version.clone(),
        digest: bundle.digest().to_owned(),
        filename,
    })
}

#[tauri::command]
pub async fn choose_local_package(
    app: AppHandle,
    title: String,
    filter: String,
) -> Result<Option<PackageInfo>, String> {
    let operation = app
        .state::<crate::device::UsbState>()
        .acquire()
        .map_err(|e| e.to_string())?;
    tauri::async_runtime::spawn_blocking(move || {
        let _operation = operation;
        let state = app.state::<PackageState>();
        let mut selected = state
            .0
            .try_lock()
            .map_err(|_| "A package is still loading.")?;
        let Some(file) = app
            .dialog()
            .file()
            .set_title(title)
            .add_filter(filter, &["zip"])
            .blocking_pick_file()
        else {
            return Ok(None);
        };
        app.state::<crate::device::UsbState>()
            .checked
            .lock()
            .map_err(|e| e.to_string())?
            .take();
        let path = file.into_path().map_err(|e| e.to_string())?;
        let bundle = VerifiedBundle::load_local_zip(&path, env!("CARGO_PKG_VERSION"))
            .map_err(|e| e.to_string())?;
        let info = package_info(
            &bundle,
            path.file_name().map(|n| n.to_string_lossy().into_owned()),
        )?;
        *selected = Some(Arc::new(bundle));
        Ok(Some(info))
    })
    .await
    .map_err(|e| e.to_string())?
}

#[cfg(any(not(windows), test))]
fn load_included_package(
    path: &Path,
    expected_digest: Option<&str>,
) -> Result<VerifiedBundle, String> {
    let expected_digest =
        expected_digest.ok_or("This installer was built without an included package checksum.")?;
    let bundle = VerifiedBundle::load_local_zip(path, env!("CARGO_PKG_VERSION"))
        .map_err(|e| format!("Could not load the included RenewOS package: {e}"))?;
    if bundle.digest() != expected_digest {
        return Err("The included RenewOS package does not match this installer.".into());
    }
    Ok(bundle)
}

pub(crate) fn included(app: &AppHandle) -> Result<VerifiedBundle, String> {
    #[cfg(not(windows))]
    {
        let path = app
            .path()
            .resolve("resources/renewos.zip", BaseDirectory::Resource)
            .map_err(|e| format!("Could not locate the included RenewOS package: {e}"))?;
        load_included_package(&path, option_env!("RENEWOS_PACKAGE_DIGEST"))
    }
    // The portable Windows executable has no installed resource directory.
    #[cfg(all(windows, not(renewos_included_package)))]
    {
        let _ = app;
        Err("This installer was built without an included package.".into())
    }
    #[cfg(all(windows, renewos_included_package))]
    {
        let _ = app;
        let bundle = VerifiedBundle::load_embedded_zip(
            include_bytes!("../resources/renewos.zip"),
            env!("CARGO_PKG_VERSION"),
        )
        .map_err(|e| e.to_string())?;
        if option_env!("RENEWOS_PACKAGE_DIGEST") != Some(bundle.digest()) {
            return Err("The included RenewOS package does not match this installer.".into());
        }
        Ok(bundle)
    }
}

pub(crate) fn included_extensions(app: &AppHandle) -> Result<VerifiedBundle, String> {
    let bundle = included(app)?;
    validate_optional(&bundle)?;
    Ok(bundle)
}

/// Prepare the chosen or included package for the selected IPSW's target, or
/// without an IPSW for the installer's own target, which an uninstall needs.
#[tauri::command]
pub async fn prepare_package(
    app: AppHandle,
    local_digest: Option<String>,
    firmware_sha256: Option<String>,
) -> Result<PackageInfo, String> {
    let operation = app
        .state::<crate::device::UsbState>()
        .acquire()
        .map_err(|e| e.to_string())?;
    tauri::async_runtime::spawn_blocking(move || {
        let _operation = operation;
        app.state::<crate::device::UsbState>()
            .checked
            .lock()
            .map_err(|e| e.to_string())?
            .take();
        let state = app.state::<PackageState>();
        let mut selected = state
            .0
            .try_lock()
            .map_err(|_| "A package is still loading.")?;
        let ipsw = firmware_sha256
            .map(|sha256| app.state::<FirmwareState>().selected(&sha256))
            .transpose()?;
        let target = match &ipsw {
            Some(ipsw) => ipsw.metadata.target().map_err(|e| e.to_string())?,
            None => renewos_device::firmware::current(),
        };
        if let Some(digest) = local_digest {
            let bundle = selected
                .as_ref()
                .filter(|b| b.digest() == digest)
                .ok_or("Choose the local package again.")?;
            require_target(&bundle.manifest().compatibility, target)?;
            return package_info(bundle, None);
        }
        let bundle = included(&app)?;
        require_target(&bundle.manifest().compatibility, target)?;
        let info = package_info(&bundle, None)?;
        *selected = Some(Arc::new(bundle));
        Ok(info)
    })
    .await
    .map_err(|e| e.to_string())?
}

pub(crate) fn require_target(
    compatibility: &renewos_bundle::Compatibility,
    target: &Firmware,
) -> Result<(), String> {
    if compatibility.target != target.target {
        return Err(format!(
            "This package is for {}. Choose the Classic package for Apple {}.",
            compatibility.target, target.ipsw.version
        ));
    }
    Ok(())
}

#[cfg(test)]
pub(crate) fn require_device(
    compatibility: &renewos_bundle::Compatibility,
    report: &renewos_device::CheckReport,
) -> Result<(), String> {
    require_device_with_policy(
        compatibility,
        report,
        renewos_device::firmware::HardwarePolicy::RequireKnown,
    )
}

pub(crate) fn require_device_with_policy(
    compatibility: &renewos_bundle::Compatibility,
    report: &renewos_device::CheckReport,
    policy: renewos_device::firmware::HardwarePolicy,
) -> Result<(), String> {
    let identity = report
        .identity
        .as_ref()
        .ok_or("Missing checked device identity.")?;
    if !policy.permits(identity.hardware_version, compatibility)
        || report.bootrom_sha256.as_deref() != Some(&compatibility.bootrom_sha256)
    {
        return Err(format!(
            "The selected firmware package does not support this {} iPod. Choose a compatible Classic package.",
            identity.model
        ));
    }
    Ok(())
}
