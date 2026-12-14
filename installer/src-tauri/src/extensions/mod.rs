pub(crate) mod diagnostics;
pub(crate) mod eject;
pub(crate) mod firmware;
pub(crate) mod games;
mod mounts;
pub(crate) mod package;
mod storage;

use serde::Serialize;
use std::{path::PathBuf, sync::Mutex};
use tauri_plugin_dialog::DialogExt;

type Result<T> = std::result::Result<T, String>;
const MAX_PACKAGE: usize = 16 * 1024 * 1024;
static EDIT: Mutex<()> = Mutex::new(());

fn word(data: &[u8], i: usize) -> Option<u32> {
    Some(u32::from_le_bytes(data.get(i..i + 4)?.try_into().ok()?))
}

/// The catalog's "major.minor" form of an RVX API word.
fn api_text(api: u32) -> String {
    format!("{}.{}", api >> 16, api & 0xffff)
}

/// The APIs at which the core's package layout changed: rv_row and
/// rv_menu_entry grew in 1.86 and rv_pane in 1.89, rv_pane_extra changed in
/// 1.92, rv_menu_entry's caption_setting moved to rv_pane in 1.93, and
/// rv_setting grew available in 1.95, captions in 1.96 and label_text and
/// caption_text in 1.97, rv_gfx's card lost its height in 1.100, rv_screen grew
/// settled in 1.101, 2.0 calls the core's services as imports, rv_ui_set_colors
/// reads 14 colour roles in 2.1, rv_descriptor grew indicators in 2.4, the
/// manifest grew the repository in 2.5, and every descriptor text became a
/// text id in 2.12. A core loads packages an SDK at or above the last entry at
/// or below its own API packed.
const LAYOUT_APIS: [u32; 14] = [
    0x10056, 0x10059, 0x1005c, 0x1005d, 0x1005f, 0x10060, 0x10061, 0x10064, 0x10065, 0x20000,
    0x20001, 0x20004, 0x20005, 0x2000c,
];

/// The lowest header SDK a core at `api` loads, when it refuses older ones.
pub(crate) fn sdk_floor(api: u32) -> Option<u32> {
    LAYOUT_APIS
        .into_iter()
        .rev()
        .find(|&floor| api >= floor && api >> 16 == floor >> 16)
}

/// One runtime policy for package migration, local writes and dependencies.
pub(crate) fn compatible(sdk: u32, minimum: u32, target: u32, api: u32, firmware: u32) -> bool {
    target == firmware
        && sdk >> 16 == api >> 16
        && minimum >> 16 == api >> 16
        && minimum <= api
        && sdk_floor(api).is_none_or(|floor| sdk >= floor)
}

#[derive(Debug, Serialize)]
#[serde(rename_all = "camelCase")]
pub struct DeviceInfo {
    model: String,
    eject_reboot: bool,
    firmware_version: String,
    revision: Option<String>,
    #[serde(serialize_with = "serialize_api")]
    api: u32,
    #[serde(serialize_with = "serialize_target")]
    firmware_id: u32,
    /// The lowest SDK the firmware loads packages from, when it refuses older ones.
    sdk_floor: Option<String>,
}

impl DeviceInfo {
    fn allows(&self, pkg: &package::Package) -> bool {
        self.accepts(pkg.sdk, pkg.minimum, pkg.target)
    }

    fn accepts(&self, sdk: u32, minimum: u32, firmware: u32) -> bool {
        compatible(sdk, minimum, firmware, self.api, self.firmware_id)
    }
}

fn serialize_api<S: serde::Serializer>(
    word: &u32,
    serializer: S,
) -> std::result::Result<S::Ok, S::Error> {
    serializer.collect_str(&format_args!("{}.{}", word >> 16, word & 0xffff))
}

fn serialize_target<S: serde::Serializer>(
    word: &u32,
    serializer: S,
) -> std::result::Result<S::Ok, S::Error> {
    serializer.collect_str(&format_args!("{word:08x}"))
}

#[derive(Serialize, Debug)]
pub struct Installed {
    id: String,
    name: String,
    version: String,
    folder: String,
    requires: Vec<String>,
    #[serde(skip)]
    path: PathBuf,
    library: bool,
    /// Keep native words while scanning; only the UI needs catalog strings.
    #[serde(serialize_with = "serialize_api")]
    api: u32,
    #[serde(serialize_with = "serialize_target")]
    firmware_id: u32,
    #[serde(serialize_with = "serialize_api")]
    sdk: u32,
}

#[derive(Serialize)]
pub struct Snapshot {
    token: String,
    device: DeviceInfo,
    installed: Vec<Installed>,
    games: Vec<games::InstalledGame>,
    unrecognized: Vec<String>,
}

struct Mount {
    root: PathBuf,
    token: String,
    device: DeviceInfo,
    // Retain the already-read trailer for matching the system index in diagnostics.
    payload: Vec<u8>,
}

#[derive(Serialize)]
pub struct BundledExtension {
    id: String,
    name: String,
    version: String,
    #[serde(serialize_with = "serialize_api")]
    api: u32,
    #[serde(serialize_with = "serialize_target")]
    firmware_id: u32,
    #[serde(serialize_with = "serialize_api")]
    sdk: u32,
    sha256: String,
    size: usize,
}

#[derive(Serialize)]
pub struct DeviceRead {
    mounts: String,
    snapshot: Option<Snapshot>,
}

#[tauri::command]
pub async fn read_extension_device(known_mounts: Option<String>) -> Result<Option<DeviceRead>> {
    tauri::async_runtime::spawn_blocking(move || {
        let _guard = EDIT.lock().map_err(|e| e.to_string())?;
        mounts::read_mounts(mounts::roots()?, known_mounts.as_deref())
    })
    .await
    .map_err(|e| e.to_string())?
}

#[tauri::command]
pub async fn bundled_extensions(app: tauri::AppHandle) -> Result<Vec<BundledExtension>> {
    tauri::async_runtime::spawn_blocking(move || {
        let bundle = crate::package::included_extensions(&app)?;
        crate::package::OPTIONAL
            .into_iter()
            .map(|key| {
                let bytes = bundle.file("extensions", key).map_err(|e| e.to_string())?;
                let pkg = package::parse(bytes)?;
                Ok(BundledExtension {
                    id: pkg.id,
                    name: pkg.name,
                    version: pkg.version,
                    api: pkg.minimum,
                    firmware_id: pkg.target,
                    sdk: pkg.sdk,
                    sha256: bundle.manifest().components["extensions"].files[key].clone(),
                    size: bytes.len(),
                })
            })
            .collect()
    })
    .await
    .map_err(|e| e.to_string())?
}

#[tauri::command]
pub async fn install_bundled_extension(
    app: tauri::AppHandle,
    token: String,
    id: String,
    sha256: String,
) -> Result<()> {
    tauri::async_runtime::spawn_blocking(move || {
        let bundle = crate::package::included_extensions(&app)?;
        let key = id.replace('-', "_");
        let data = bundle.file("extensions", &key).map_err(|e| e.to_string())?;
        let pkg = package::parse(data)?;
        if pkg.id != id || bundle.manifest().components["extensions"].files[&key] != sha256 {
            return Err("The included extension changed. Refresh and try again.".into());
        }
        let _guard = EDIT.lock().map_err(|e| e.to_string())?;
        storage::write(&mounts::selected(&token)?, &pkg, data)
    })
    .await
    .map_err(|e| e.to_string())?
}

#[tauri::command]
pub async fn install_local_extension(
    app: tauri::AppHandle,
    token: String,
    title: String,
    filter: String,
) -> Result<Option<String>> {
    tauri::async_runtime::spawn_blocking(move || {
        use std::io::Read;
        let Some(file) = app
            .dialog()
            .file()
            .set_title(title)
            .add_filter(filter, &["rvx"])
            .blocking_pick_file()
        else {
            return Ok(None);
        };
        let path = file.into_path().map_err(|e| e.to_string())?;
        let mut bytes = Vec::new();
        storage::regular(&path)?
            .take(MAX_PACKAGE as u64 + 1)
            .read_to_end(&mut bytes)
            .map_err(|e| e.to_string())?;
        let pkg = package::parse(&bytes)?;
        let _guard = EDIT.lock().map_err(|e| e.to_string())?;
        storage::write(&mounts::selected(&token)?, &pkg, &bytes)?;
        Ok(Some(pkg.name))
    })
    .await
    .map_err(|e| e.to_string())?
}

#[tauri::command]
pub async fn apply_theme(token: String, theme: crate::install::theme::Selection) -> Result<()> {
    tauri::async_runtime::spawn_blocking(move || {
        let file = crate::install::theme::encode(theme).map_err(|e| e.to_string())?;
        let _guard = EDIT.lock().map_err(|e| e.to_string())?;
        let mount = mounts::selected(&token)?;
        let dir = storage::checked_folder(&mount.root, "RenewOS/Data", true)?.unwrap();
        storage::write_file(&dir.join("Theme.rnt"), file.bytes(), true).map_err(|e| e.to_string())
    })
    .await
    .map_err(|e| e.to_string())?
}

#[tauri::command]
pub async fn remove_extension(token: String, id: String, folder: String) -> Result<()> {
    tauri::async_runtime::spawn_blocking(move || {
        let _guard = EDIT.lock().map_err(|e| e.to_string())?;
        storage::remove(&mounts::selected(&token)?, &id, &folder)
    })
    .await
    .map_err(|e| e.to_string())?
}

#[cfg(test)]
mod tests;
