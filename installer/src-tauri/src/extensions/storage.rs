use super::{
    package::{parse, valid_id, Package},
    DeviceInfo, Installed, Mount, Result, MAX_PACKAGE,
};
use std::{
    fs::{self, File, Metadata},
    io::{self, Read, Write},
    path::{Path, PathBuf},
};

pub(super) const PRIMARY: &str = "/RenewOS/Extensions/";
pub(super) const FIRMWARE_FOLDER: &str = "RenewOS/Firmware";

pub(super) fn link(m: &Metadata) -> bool {
    #[cfg(windows)]
    {
        use std::os::windows::fs::MetadataExt;
        if m.file_attributes() & 0x400 != 0 {
            return true;
        }
    }
    m.file_type().is_symlink()
}

pub(super) fn regular(path: &Path) -> Result<File> {
    let m = fs::symlink_metadata(path).map_err(|e| e.to_string())?;
    if !m.is_file() || link(&m) {
        return Err(format!("Expected an ordinary file: {}", path.display()));
    }
    File::open(path).map_err(|e| e.to_string())
}

pub(super) fn directory(path: &Path) -> bool {
    fs::symlink_metadata(path).is_ok_and(|m| m.is_dir() && !link(&m))
}

pub(super) fn file(path: &Path) -> bool {
    fs::symlink_metadata(path).is_ok_and(|m| m.is_file() && !link(&m))
}

pub(super) fn write_file(path: &Path, bytes: &[u8], replace: bool) -> io::Result<()> {
    let dir = path.parent().ok_or(io::ErrorKind::InvalidInput)?;
    let mut tmp = tempfile::NamedTempFile::new_in(dir)?;
    tmp.write_all(bytes)?;
    tmp.as_file().sync_all()?;
    if replace {
        return tmp.persist(path).map(drop).map_err(|e| e.error);
    }
    match tmp.persist_noclobber(path) {
        Ok(_) => Ok(()),
        // Darwin's FAT driver returns ENOTSUP for an exclusive rename.
        // Reserve the name exclusively, then rename the complete file over it.
        #[cfg(target_os = "macos")]
        Err(e)
            if e.error.raw_os_error() == Some(45)
                || e.error.kind() == io::ErrorKind::Unsupported =>
        {
            let reservation = File::create_new(path)?;
            let result = e.file.persist(path);
            drop(reservation);
            if let Err(e) = result {
                fs::remove_file(path)?;
                return Err(e.error);
            }
            Ok(())
        }
        Err(e) => Err(e.error),
    }
}

pub(super) fn folder(root: &Path, which: &str, create: bool) -> Result<Option<PathBuf>> {
    if which != PRIMARY {
        return Err("Unknown extension folder".into());
    }
    checked_folder(root, which, create)
}

pub(super) fn checked_folder(root: &Path, which: &str, create: bool) -> Result<Option<PathBuf>> {
    let mut dir = root.to_path_buf();
    for part in which.trim_matches('/').split('/') {
        dir.push(part);
        match fs::symlink_metadata(&dir) {
            Ok(m) if m.is_dir() && !link(&m) => (),
            Ok(_) => return Err("Expected an ordinary folder".into()),
            Err(e) if e.kind() == std::io::ErrorKind::NotFound => {
                if !create {
                    return Ok(None);
                }
                fs::create_dir(&dir).map_err(|e| e.to_string())?;
            }
            Err(e) => return Err(e.to_string()),
        }
    }
    Ok(Some(dir))
}

pub(super) fn inventory(root: &Path) -> Result<Vec<Installed>> {
    scan(root).map(|(files, _)| files)
}

pub(super) fn scan(root: &Path) -> Result<(Vec<Installed>, Vec<String>)> {
    let mut files = Vec::new();
    let mut unrecognized = Vec::new();
    if let Some(dir) = folder(root, PRIMARY, false)? {
        for entry in fs::read_dir(dir).map_err(|e| e.to_string())? {
            let path = entry.map_err(|e| e.to_string())?.path();
            if !path
                .extension()
                .is_some_and(|s| s.eq_ignore_ascii_case("rvx"))
                || path
                    .file_name()
                    .is_some_and(|s| s.to_string_lossy().starts_with("._"))
            {
                continue;
            }
            let m = fs::symlink_metadata(&path).map_err(|e| e.to_string())?;
            let display = || format!("{PRIMARY}{}", path.file_name().unwrap().to_string_lossy());
            if !m.is_file() || link(&m) || m.len() > MAX_PACKAGE as u64 {
                unrecognized.push(display());
                continue;
            }
            let mut bytes = Vec::new();
            regular(&path)?
                .take(MAX_PACKAGE as u64 + 1)
                .read_to_end(&mut bytes)
                .map_err(|e| e.to_string())?;
            if let Ok(pkg) = parse(&bytes) {
                files.push(Installed {
                    id: pkg.id,
                    name: pkg.name,
                    version: pkg.version,
                    requires: pkg.requires,
                    library: pkg.library,
                    api: pkg.minimum,
                    firmware_id: pkg.target,
                    sdk: pkg.sdk,
                    folder: PRIMARY.into(),
                    path,
                });
            } else {
                unrecognized.push(display());
            }
        }
    }
    files.sort_by(|a, b| a.path.cmp(&b.path));
    unrecognized.sort();
    Ok((files, unrecognized))
}

/// Check the actual installed libraries, not just catalog metadata. Follow
/// path order and the first compatible copy, as the device does. The stack is
/// iterative because a volume can contain arbitrary dependency graphs.
fn require_libraries(
    device: &DeviceInfo,
    installed: &[Installed],
    package: &super::package::Package,
) -> Result<()> {
    if !package.library
        && installed
            .iter()
            .any(|file| file.requires.contains(&package.id))
    {
        return Err(format!("{} is required as a library", package.id));
    }
    if package.requires.is_empty() {
        return Ok(());
    }
    let mut stack = vec![(package.id.as_str(), package.requires.iter())];
    let mut loaded = std::collections::BTreeSet::new();
    while let Some((id, dependencies)) = stack.last_mut() {
        let Some(dep) = dependencies.next() else {
            loaded.insert(*id);
            stack.pop();
            continue;
        };
        if loaded.contains(dep.as_str()) {
            continue;
        }
        if stack.iter().any(|(active, _)| active == dep) {
            return Err(format!("Circular library dependency: {dep}"));
        }
        let library = installed
            .iter()
            .find(|file| file.id == *dep && device.accepts(file.sdk, file.api, file.firmware_id))
            .filter(|file| file.library)
            .ok_or_else(|| format!("Missing compatible required library {dep}"))?;
        stack.push((&library.id, library.requires.iter()));
    }
    Ok(())
}

pub(super) fn write(mount: &Mount, pkg: &Package, data: &[u8]) -> Result<()> {
    if !mount.device.allows(pkg) {
        return Err("RVX compatibility does not match the device".into());
    }
    let installed = inventory(&mount.root)?;
    require_libraries(&mount.device, &installed, pkg)?;
    let mut copies = installed.iter().filter(|e| e.id == pkg.id);
    let dir = folder(&mount.root, PRIMARY, true)?.unwrap();
    let existing = copies.next();
    if copies.next().is_some() {
        return Err(format!("Multiple copies of {} in {PRIMARY}", pkg.id));
    }
    let path = existing
        .map(|e| e.path.clone())
        .unwrap_or_else(|| dir.join(format!("{}.rvx", pkg.id)));
    write_file(&path, data, existing.is_some()).map_err(|e| e.to_string())
}

pub(super) fn remove(mount: &Mount, id: &str, which: &str) -> Result<()> {
    if !valid_id(id) || which != PRIMARY {
        return Err("Invalid extension".into());
    }
    let installed = inventory(&mount.root)?;
    if let Some(user) = installed
        .iter()
        .find(|e| e.requires.iter().any(|dep| dep == id))
    {
        return Err(format!("Required by {}", user.name));
    }
    for entry in installed.iter().filter(|e| e.id == id) {
        fs::remove_file(&entry.path).map_err(|e| e.to_string())?;
    }
    Ok(())
}
