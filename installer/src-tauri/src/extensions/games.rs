use super::{mounts, package::valid_id, storage, Mount, EDIT};
use serde::{Deserialize, Serialize};
use std::collections::{BTreeMap, BTreeSet};
use std::fs;
use std::io::{self, Read};
use std::path::{Path, PathBuf};
use tauri_plugin_dialog::DialogExt;
use zip::ZipArchive;

type Result<T> = std::result::Result<T, Box<dyn std::error::Error + Send + Sync>>;
const MAX_ZIP: u64 = 128 << 20;
const MAX_EXPANDED: u64 = 256 << 20;
const MANIFEST: &str = "Manifest.plist";

#[derive(Deserialize)]
struct GameFile {
    #[serde(rename = "Path")]
    path: String,
    #[serde(rename = "Size")]
    size: u64,
}

#[derive(Deserialize)]
struct Manifest {
    #[serde(rename = "GUID")]
    id: String,
    #[serde(rename = "Version")]
    version: String,
    #[serde(rename = "Files")]
    files: Vec<GameFile>,
}

#[derive(Serialize)]
pub(super) struct InstalledGame {
    id: String,
    version: String,
}

const GAMES: &str = "RenewOS/Games";
const PREVIOUS: &str = "RenewOS/Data/GameManager/Previous";

fn safe_path(name: &str) -> bool {
    name.split('/').all(|part| {
        let stem = part.split('.').next().unwrap_or("").to_ascii_uppercase();
        !part.is_empty()
            && !part.ends_with(['.', ' '])
            && !part
                .bytes()
                .any(|b| b < 32 || b == 127 || b"\\:*?\"<>|".contains(&b))
            && !matches!(stem.as_str(), "CON" | "NUL" | "PRN" | "AUX")
            && !(stem.len() == 4
                && (stem.starts_with("COM") || stem.starts_with("LPT"))
                && stem.as_bytes()[3].is_ascii_digit())
    })
}

fn read_manifest(path: &Path, id: &str) -> Result<Manifest> {
    let file = storage::regular(&path.join(MANIFEST))?;
    if file.metadata()?.len() > 1024 * 1024 {
        return Err("Game manifest is too large".into());
    }
    let manifest: Manifest = plist::from_reader(file)?;
    if manifest.id != id
        || manifest.version.is_empty()
        || manifest.files.iter().any(|f| !safe_path(&f.path))
    {
        return Err("Game manifest identity or file list is invalid".into());
    }
    Ok(manifest)
}

fn exists(path: &Path) -> io::Result<bool> {
    match fs::symlink_metadata(path) {
        Ok(_) => Ok(true),
        Err(e) if e.kind() == io::ErrorKind::NotFound => Ok(false),
        Err(e) => Err(e),
    }
}

// Restore the previous installation if renaming the staged directory was interrupted.
fn recover(games: &Path, work: &Path, id: &str) -> Result<()> {
    let old = work.join(id);
    if exists(&old)? {
        if !storage::directory(&old) {
            return Err("Invalid game recovery folder".into());
        }
        if exists(&games.join(id))? {
            if !storage::directory(&games.join(id)) {
                return Err("Invalid game folder".into());
            }
            fs::remove_dir_all(old)?;
        } else {
            fs::rename(old, games.join(id))?;
        }
    }
    Ok(())
}

pub(super) fn inventory(root: &Path) -> Result<Vec<InstalledGame>> {
    let Some(games) = storage::checked_folder(root, GAMES, false)? else {
        return Ok(vec![]);
    };
    if let Some(work) = storage::checked_folder(root, PREVIOUS, false)? {
        for entry in fs::read_dir(&work)? {
            let id = entry?.file_name();
            if let Some(id) = id.to_str().filter(|id| valid_id(id)) {
                recover(&games, &work, id)?;
            }
        }
    }
    let mut installed = Vec::new();
    for entry in fs::read_dir(&games)? {
        let entry = entry?;
        let name = entry.file_name();
        let Some(id) = name.to_str().filter(|s| valid_id(s)) else {
            continue;
        };
        if storage::directory(&entry.path()) {
            if let Ok(manifest) = read_manifest(&entry.path(), id) {
                installed.push(InstalledGame {
                    id: manifest.id,
                    version: manifest.version,
                });
            }
        }
    }
    Ok(installed)
}

struct Game {
    zip: ZipArchive<fs::File>,
    prefix: String,
    id: String,
}

fn open_game(path: &Path) -> Result<Game> {
    let file = storage::regular(path)?;
    if !(1..=MAX_ZIP).contains(&file.metadata()?.len()) {
        return Err("Invalid game archive size".into());
    }
    let zip = ZipArchive::new(file)?;
    if zip.len() > 4096 {
        return Err("Game ZIP contains too many entries".into());
    }
    // Older game archives are read-only inputs. Never extract into a legacy tree.
    let mut manifests = zip.file_names().filter_map(|name| {
        let prefix = name.strip_suffix(MANIFEST)?;
        let id = prefix
            .strip_prefix("RenewOS/Games/")
            .or_else(|| prefix.strip_prefix("Reprise/Games/"))?
            .strip_suffix('/')?;
        valid_id(id).then_some((prefix, id))
    });
    let (prefix, id) = manifests.next().ok_or("Missing game manifest")?;
    if manifests.next().is_some() {
        return Err("Expected one game in this archive".into());
    }
    let (prefix, id) = (prefix.to_owned(), id.to_owned());
    drop(manifests);
    Ok(Game { zip, prefix, id })
}

fn extract(game: Game, dest: &Path) -> Result<()> {
    let Game {
        mut zip,
        prefix,
        id,
    } = game;
    let mut files = BTreeMap::new();
    let mut expanded = 0u64;
    for i in 0..zip.len() {
        let mut item = zip.by_index(i)?;
        let name = item
            .name()
            .strip_prefix(&prefix)
            .ok_or("Unexpected game ZIP path")?
            .to_owned();
        if item.is_dir() {
            if !name.is_empty() && !safe_path(name.trim_end_matches('/')) {
                return Err("Invalid game directory".into());
            }
            continue;
        }
        expanded = expanded
            .checked_add(item.size())
            .ok_or("Game ZIP is too large")?;
        if expanded > MAX_EXPANDED
            || !safe_path(&name)
            || !item.is_file()
            || item.is_symlink()
            || files
                .insert(name.to_ascii_lowercase(), item.size())
                .is_some()
        {
            return Err("Invalid game ZIP entry".into());
        }
        let target = dest.join(&name);
        fs::create_dir_all(target.parent().unwrap())?;
        let mut out = fs::File::create_new(target)?;
        let size = item.size();
        if io::copy(&mut (&mut item).take(size + 1), &mut out)? != size {
            return Err("Game ZIP size mismatch".into());
        }
        out.sync_all()?;
    }
    let manifest = read_manifest(dest, &id)?;
    files.remove("manifest.plist");
    if manifest.files.len() != files.len()
        || manifest
            .files
            .iter()
            .any(|f| files.remove(&f.path.to_ascii_lowercase()) != Some(f.size))
        || !files.is_empty()
    {
        return Err("Game ZIP contents differ from the manifest".into());
    }
    Ok(())
}

fn preserve_extra_files(
    from: &Path,
    stage: &Path,
    sub: &Path,
    managed: &BTreeSet<PathBuf>,
) -> Result<()> {
    for entry in fs::read_dir(from.join(sub))? {
        let entry = entry?;
        let path = sub.join(entry.file_name());
        let meta = fs::symlink_metadata(entry.path())?;
        if storage::link(&meta) {
            return Err("Game folder contains a link".into());
        }
        if meta.is_dir() {
            preserve_extra_files(from, stage, &path, managed)?;
        } else if !managed.contains(&path) {
            let to = stage.join(&path);
            if exists(&to)? || !meta.is_file() {
                return Err(
                    format!("User file conflicts with game package: {}", path.display()).into(),
                );
            }
            fs::create_dir_all(to.parent().unwrap())?;
            fs::copy(entry.path(), &to)?;
            fs::File::open(to)?.sync_all()?;
        }
    }
    Ok(())
}

fn replace(root: &Path, id: &str, package: Option<Game>) -> Result<()> {
    if !valid_id(id) || package.as_ref().is_some_and(|game| game.id != id) {
        return Err("Invalid game ID".into());
    }
    let games = storage::checked_folder(root, GAMES, true)?.unwrap();
    let work = storage::checked_folder(root, PREVIOUS, true)?.unwrap();
    recover(&games, &work, id)?;
    let dest = games.join(id);
    if package.is_none() && !exists(&dest.join(MANIFEST))? {
        return Ok(());
    }
    let backup = work.join(id);
    let stage = tempfile::tempdir_in(work.parent().unwrap())?;
    let removing = package.is_none();
    if let Some(game) = package {
        extract(game, stage.path())?;
    }
    let old = exists(&dest)?;
    if old {
        if !storage::directory(&dest) {
            return Err("Unsafe game folder".into());
        }
        let mut managed = BTreeSet::new();
        if exists(&dest.join(MANIFEST))? {
            for f in read_manifest(&dest, id)?.files {
                managed.insert(PathBuf::from(f.path));
            }
            managed.insert(PathBuf::from(MANIFEST));
        }
        preserve_extra_files(&dest, stage.path(), Path::new(""), &managed)?;
        fs::rename(&dest, &backup)?;
    }
    // Even an empty directory marks a completed removal during crash recovery.
    if let Err(e) = fs::rename(stage.path(), &dest) {
        if old {
            fs::rename(&backup, &dest)?;
        }
        return Err(e.into());
    }
    if old {
        fs::remove_dir_all(backup)?;
    }
    if removing && fs::read_dir(&dest)?.next().is_none() {
        fs::remove_dir(dest)?;
    }
    Ok(())
}

fn require_homebrew(mount: &Mount) -> Result<()> {
    let installed = storage::inventory(&mount.root)?;
    if installed
        .iter()
        .any(|p| p.id == "homebrew" && mount.device.accepts(p.sdk, p.api, p.firmware_id))
    {
        return Ok(());
    }
    Err("Install a compatible Homebrew extension first".into())
}

#[tauri::command]
pub async fn install_local_game(
    app: tauri::AppHandle,
    token: String,
    title: String,
    filter: String,
) -> super::Result<Option<String>> {
    tauri::async_runtime::spawn_blocking(move || -> Result<Option<String>> {
        let Some(file) = app
            .dialog()
            .file()
            .set_title(title)
            .add_filter(filter, &["zip"])
            .blocking_pick_file()
        else {
            return Ok(None);
        };
        let game = open_game(&file.into_path()?)?;
        let id = game.id.clone();
        let _guard = EDIT.lock().map_err(|_| "Device is busy")?;
        let mount = mounts::selected(&token)?;
        require_homebrew(&mount)?;
        replace(&mount.root, &id, Some(game))?;
        Ok(Some(id))
    })
    .await
    .map_err(|e| e.to_string())?
    .map_err(|e| e.to_string())
}

#[tauri::command]
pub async fn remove_game(token: String, id: String) -> super::Result<()> {
    tauri::async_runtime::spawn_blocking(move || -> Result<()> {
        let _guard = EDIT.lock().map_err(|_| "Device is busy")?;
        replace(&mounts::selected(&token)?.root, &id, None)
    })
    .await
    .map_err(|e| e.to_string())?
    .map_err(|e| e.to_string())
}

#[cfg(test)]
mod tests {
    use super::*;

    fn archive(path: &Path, prefix: &str, entry: &str) {
        use std::io::Write;
        let mut zip = zip::ZipWriter::new(fs::File::create(path).unwrap());
        let options = zip::write::SimpleFileOptions::default();
        zip.start_file(format!("{prefix}/Manifest.plist"), options)
            .unwrap();
        zip.write_all(
            br#"<plist version="1.0"><dict><key>GUID</key><string>game</string>
            <key>Version</key><string>1.0</string><key>Files</key><array><dict>
            <key>Path</key><string>game.bin</string><key>Size</key><integer>4</integer>
            </dict></array></dict></plist>"#,
        )
        .unwrap();
        zip.start_file(format!("{prefix}/{entry}"), options)
            .unwrap();
        zip.write_all(b"game").unwrap();
        zip.finish().unwrap();
    }

    #[test]
    fn local_game_preserves_saves_and_recovers_interrupted_updates() {
        let volume = tempfile::tempdir().unwrap();
        let root = volume.path();
        let path = root.join("game.zip");
        archive(&path, "Reprise/Games/game", "game.bin");
        replace(root, "game", Some(open_game(&path).unwrap())).unwrap();
        assert!(!root.join("Reprise").exists());
        let game = root.join(GAMES).join("game");
        let extra = game.join("save.dat");
        fs::write(&extra, b"user").unwrap();
        fs::rename(&game, root.join(PREVIOUS).join("game")).unwrap();
        assert_eq!(inventory(root).unwrap()[0].version, "1.0");
        for bad in ["../other", "wrong.bin"] {
            archive(&path, "RenewOS/Games/game", bad);
            assert!(replace(root, "game", Some(open_game(&path).unwrap())).is_err());
            assert_eq!(fs::read(game.join("game.bin")).unwrap(), b"game");
        }
        archive(&path, "RenewOS/Games/game", "game.bin");
        replace(root, "game", Some(open_game(&path).unwrap())).unwrap();
        assert_eq!(fs::read(&extra).unwrap(), b"user");
        replace(root, "game", None).unwrap();
        assert!(inventory(root).unwrap().is_empty());
        assert_eq!(fs::read(&extra).unwrap(), b"user");
    }
}
