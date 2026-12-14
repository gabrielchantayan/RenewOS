pub(super) mod diagnostics;
mod firmware;
mod job;
mod migration;
mod private_assets;
pub(crate) mod recovery;
pub(crate) mod theme;
mod transfer;
pub mod uninstall;

use crate::{
    device::{CheckedDevice, UsbState},
    firmware::FirmwareState,
    package::PackageState,
};
use job::Job;
pub use job::{InstallEvent, InstallFailure, InstallResult};
use renewos_bundle::{assembly, VerifiedBundle};
use renewos_device::UploadHelper;
use std::sync::Arc;
use std::sync::{
    atomic::{AtomicBool, Ordering},
    Mutex,
};
use tauri::{ipc::Channel, AppHandle, Manager};

type Result<T> = std::result::Result<T, Box<dyn std::error::Error + Send + Sync>>;

#[derive(Default)]
pub struct InstallState {
    pub running: AtomicBool,
    cancellation: Mutex<Cancellation>,
    failed_directory: Mutex<Option<std::path::PathBuf>>,
}

#[derive(Default)]
struct Cancellation {
    requested: bool,
    allowed: bool,
}

struct Running<'a>(&'a InstallState);

impl Drop for Running<'_> {
    fn drop(&mut self) {
        self.0.running.store(false, Ordering::Release);
    }
}

impl Cancellation {
    fn request(&mut self) -> bool {
        if self.allowed {
            self.requested = true;
        }
        self.allowed
    }
}

#[tauri::command]
pub fn cancel_install(app: AppHandle) -> bool {
    app.state::<InstallState>()
        .cancellation
        .lock()
        .is_ok_and(|mut state| state.request())
}

#[tauri::command]
pub async fn install(
    app: AppHandle,
    firmware_sha256: String,
    package_digest: String,
    recovery_digest: Option<String>,
    restore_previous: Option<bool>,
    theme: Option<theme::Selection>,
    on_event: Channel<InstallEvent>,
) -> std::result::Result<InstallResult, InstallFailure> {
    start(app, move |app, state| {
        run(
            app,
            state,
            firmware_sha256,
            package_digest,
            recovery_digest,
            restore_previous.unwrap_or(false),
            theme,
            on_event,
        )
    })
    .await
}

/// Run an install or uninstall job on the blocking pool while holding the USB
/// operation and the running flag, which keeps the window open.
async fn start(
    app: AppHandle,
    job: impl FnOnce(&AppHandle, &InstallState) -> Result<InstallResult> + Send + 'static,
) -> std::result::Result<InstallResult, InstallFailure> {
    let plain = |e: &dyn std::fmt::Display| InstallFailure::plain(e.to_string());
    let operation = app.state::<UsbState>().acquire().map_err(|e| plain(&e))?;
    let state = app.state::<InstallState>();
    *state.failed_directory.lock().map_err(|e| plain(&e))? = None;
    *state.cancellation.lock().map_err(|e| plain(&e))? = Cancellation {
        requested: false,
        allowed: true,
    };
    state.running.store(true, Ordering::Release);
    tauri::async_runtime::spawn_blocking(move || {
        let _operation = operation;
        let state = app.state::<InstallState>();
        let _running = Running(&state);
        job(&app, &state).map_err(|e| match e.downcast::<InstallFailure>() {
            Ok(failure) => *failure,
            Err(e) => plain(&e),
        })
    })
    .await
    .map_err(|e| plain(&e))?
}

/// The prepared package, if it is still the one the user chose.
fn selected_bundle(app: &AppHandle, package_digest: &str) -> Result<Arc<VerifiedBundle>> {
    Ok(app
        .state::<PackageState>()
        .0
        .lock()
        .map_err(|e| e.to_string())?
        .as_ref()
        .filter(|b| b.digest() == package_digest)
        .cloned()
        .ok_or("Choose the package again.")?)
}

/// The device check result, consumed so a job never runs twice on one check.
fn take_checked(app: &AppHandle, bundle: &VerifiedBundle) -> Result<CheckedDevice> {
    let checked = app
        .state::<UsbState>()
        .checked
        .lock()
        .map_err(|e| e.to_string())?
        .take()
        .ok_or("Return to the DFU guide and check your iPod again.")?;
    if !checked.report.compatible
        || checked.report.cleanup != renewos_device::Cleanup::Idle
        || checked.package_digest != bundle.digest()
    {
        return Err("Device or package changed. Run device checks again.".into());
    }
    Ok(checked)
}

fn require_storage_port(report: &renewos_device::CheckReport) -> Result<()> {
    if report
        .device
        .as_ref()
        .is_some_and(|device| !device.port_path.is_empty())
    {
        return Ok(());
    }
    Err("The operating system did not report the iPod’s physical USB port. The installer needs this location to recognize the same iPod during file transfer. Reconnect and run device checks again, or try another computer.".into())
}

// The NOR templates in packages 0.3.1 and 0.4.0 share the same installer
// program up to the embedded bootloader header. That program rejects the
// stock loader observed in installer #16, even when the host accepts it.
fn require_stock_loader_support(installed_sha256: &str, image: &[u8]) -> Result<()> {
    const AFFECTED_STOCK_LOADER: &str =
        "44e05ac49253b1d2c1b417b00aabf9e67cdee466806f5929bb4a67c9d7edebdf";
    const LEGACY_INSTALLER: &str =
        "847c19688ffe0c65875e25e8016d7650e137ad91191bb5b9adaadfc4acbdd100";

    if installed_sha256 == AFFECTED_STOCK_LOADER
        && image
            .get(..6096)
            .is_some_and(|program| renewos_bundle::sha256(program) == LEGACY_INSTALLER)
    {
        return Err("This package cannot install dual boot on the Apple bootloader detected in this iPod. Installation stopped before writing to the iPod.".into());
    }
    Ok(())
}

fn run(
    app: &AppHandle,
    state: &InstallState,
    firmware_sha256: String,
    package_digest: String,
    recovery_digest: Option<String>,
    restore_previous: bool,
    theme: Option<theme::Selection>,
    channel: Channel<InstallEvent>,
) -> Result<InstallResult> {
    let ipsw = app.state::<FirmwareState>().selected(&firmware_sha256)?;
    let bundle = selected_bundle(app, &package_digest)?;
    crate::package::require_target(&bundle.manifest().compatibility, ipsw.metadata.target()?)?;
    let helper = UploadHelper::from_bytes(
        bundle.file("usb_helper", "image")?,
        bundle.file("usb_helper", "descriptor")?,
    )?;
    if restore_previous && (recovery_digest.is_some() || theme.is_some()) {
        return Err(
            "Choose only one recovery method and leave the current theme unchanged.".into(),
        );
    }
    let theme = theme::prepare(theme, recovery_digest.is_some())?;
    let expected_bootloader = assembly::bootloader_fingerprint(&bundle)?;
    let checked = take_checked(app, &bundle)?;
    let identity = checked
        .report
        .identity
        .as_ref()
        .ok_or("Missing checked device identity.")?;
    let hardware_policy = checked.hardware_policy;
    crate::package::require_device_with_policy(
        &bundle.manifest().compatibility,
        &checked.report,
        hardware_policy,
    )?;
    let data = app.path().app_data_dir()?;
    let directory = job::backup_directory(&data, &identity.hardware_id)?;
    job::save_json(&directory.join("device.json"), &checked.report)?;
    job::save_json(
        &directory.join("inputs.json"),
        &serde_json::json!({"ipsw": ipsw.sha256, "bundle": bundle.digest()}),
    )?;
    let mut job = Job::new(state, channel, directory, "install")?;
    job.log(format!(
        "Installer {}; package {} ({}); IPSW {}",
        env!("CARGO_PKG_VERSION"),
        bundle.manifest().version,
        bundle.digest(),
        ipsw.sha256
    ));
    job.log(format!(
        "Device: {} serial={} hardware_id={:02x?}; logs={}",
        identity.model,
        identity.serial,
        identity.hardware_id,
        job.directory.display()
    ));
    if hardware_policy == renewos_device::firmware::HardwarePolicy::AllowUnknown {
        job.log(format!(
            "EXPERIMENTAL: user accepted unknown HwVr {:#010x}; original device identity preserved",
            identity.hardware_version
        ));
        job.save_json(
            "hardware-override.json",
            &serde_json::json!({
                "accepted": true, "hardware_version": identity.hardware_version,
                "package_digest": package_digest,
            }),
        )?;
    }
    let outcome = (|| {
        require_storage_port(&checked.report)?;
        let mut session = checked.session;
        job.stage("checkBootloader", "Checking installed bootloader")?;
        let bootloader = session.inspect_bootloader(|p| {
            job.progress_in(
                "Verifying installed bootloader",
                (0.0, 1.0),
                p.completed,
                p.total,
            )
        })?;
        job.save_json("bootloader.json", &bootloader)?;
        job.log(format!("Detected bootloader: apple={}; code_sha256={}; code_bytes={}; entrypoint={:#x}; NOR bytes inspected={}",
            bootloader.apple, bootloader.fingerprint.sha256, bootloader.fingerprint.bytes,
            bootloader.fingerprint.entrypoint, bootloader.read_bytes));
        if (restore_previous || recovery_digest.is_some())
            && hardware_policy == renewos_device::firmware::HardwarePolicy::AllowUnknown
        {
            return Err("Recovery requires supported hardware.".into());
        }
        if restore_previous {
            if bootloader.apple || bootloader.fingerprint != expected_bootloader {
                return Err("Repair requires the matching RenewOS bootloader. Run a full installation instead.".into());
            }
            job.plan_recovery(None)?;
            let (session, storage) = transfer::inspect_storage(session, &helper, 0, &mut job)?;
            if storage.active_exists || !storage.previous_active_exists {
                return Err("No interrupted update with a previous backup was found. No files were written.".into());
            }
            job.begin_transaction("activate", "Restoring the previous RenewOS installation")?;
            let directory = job.directory.clone();
            let (session, ()) =
                session.restore_previous(&helper, Some(&directory), |s| job.log(s))?;
            job.files_verified();
            job.begin_restart()?;
            session.restart()?;
            return Ok(job::InstallOutcome::FilesUpdated);
        }
        if let Some(digest) = recovery_digest {
            let (offer, expected, files) = recovery::load(&data, identity)?
                .ok_or("No confirmed recovery point for this iPod.")?;
            if digest != offer.digest || bootloader.apple || bootloader.fingerprint != expected {
                return Err("Recovery point or bootloader changed. No files were written.".into());
            }
            job.plan_recovery(Some(&digest))?;
            let required = u32::try_from(
                files.loader.len()
                    + files.osos.len()
                    + files.system.len()
                    + files.theme.len()
                    + files.font.as_ref().map_or(0, Vec::len)
                    + 16,
            )?;
            let (session, _) = transfer::inspect_storage(session, &helper, required, &mut job)?;
            job.check_extensions = true;
            return transfer::install(
                session,
                &helper,
                files.slices(),
                migration::Migration::default(),
                None,
                &mut job,
            );
        }
        let private = private_assets::load(app, bundle.digest())?;
        let extra_bytes = match &private {
            Some(assets) => {
                theme::validate_pack(&assets.theme)?;
                assets.extra_disk_bytes(bundle.file("renewos_assets", "theme")?.len())?
            }
            None => 0,
        };
        let theme_bytes = u32::try_from(theme.as_ref().map_or(0, |file| file.bytes().len()))?;
        let required = assembly::disk_bytes(&bundle)?
            .checked_add(extra_bytes)
            .and_then(|bytes| bytes.checked_add(theme_bytes))
            .ok_or("Disk files exceed the supported upload size")?;
        let action = assembly::BootloaderAction::for_installed(&bootloader, &expected_bootloader);
        if action == assembly::BootloaderAction::Install {
            require_stock_loader_support(
                &bootloader.fingerprint.sha256,
                bundle.file("nor", "image")?,
            )?;
        }
        if private.is_some() {
            job.log("Using private RenewOS device assets.");
        }
        job.plan(action, firmware::cached(&data))?;
        let (returned, storage) = transfer::inspect_storage(session, &helper, required, &mut job)?;
        session = returned;
        let migration = migration::plan(&bundle, storage.extensions.as_ref(), theme.as_ref())?;
        job.check_extensions = migration.check_extensions;
        for decision in &migration.summary {
            job.emit(decision, None);
        }
        job.save_json("extension-migration.json", &migration.summary)?;
        let nor = firmware::backup(&mut session, identity, action, &mut job)?;
        let artifacts = firmware::assemble(
            &mut session,
            &ipsw,
            &nor,
            &bundle,
            &data,
            hardware_policy,
            &mut job,
        )?;
        let files = recovery::Files {
            loader: artifacts.companion.as_slice(),
            osos: artifacts.osos.as_slice(),
            system: bundle.file("renewos_assets", "system")?,
            theme: match &private {
                Some(assets) => &assets.theme,
                None => bundle.file("renewos_assets", "theme")?,
            },
            font: private.as_ref().map(|assets| assets.font.as_slice()),
        };
        recovery::archive(
            &job.directory,
            identity,
            &expected_bootloader,
            &bundle.manifest().version,
            bundle.digest(),
            &artifacts,
            files,
        )?;
        let nor_installer = (action != assembly::BootloaderAction::Keep)
            .then_some(artifacts.nor_installer.as_slice());
        transfer::install(session, &helper, files, migration, nor_installer, &mut job)
    })();
    job.finish(outcome)
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    #[ignore = "set RENEWOS_LEGACY_NOR_IMAGE to the NOR image from 0.3.1 or 0.4.0"]
    fn legacy_package_rejects_only_the_affected_stock_loader() {
        let path = std::env::var_os("RENEWOS_LEGACY_NOR_IMAGE").unwrap();
        let image = std::fs::read(path).unwrap();
        let affected = "44e05ac49253b1d2c1b417b00aabf9e67cdee466806f5929bb4a67c9d7edebdf";
        let supported = "7caf3863376cf7890adc73601d24fbf11bc9ce89c7b40366fd61b45a1d6633e8";
        assert!(require_stock_loader_support(affected, &image).is_err());
        assert!(require_stock_loader_support(supported, &image).is_ok());
    }
}
