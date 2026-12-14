use super::Result;
use tauri::AppHandle;

#[cfg(any(target_os = "macos", test))]
use std::{
    fs,
    path::{Path, PathBuf},
};
#[cfg(target_os = "macos")]
use tauri::Manager;

pub(super) struct PrivateAssets {
    pub(super) theme: Vec<u8>,
    pub(super) font: Vec<u8>,
}

impl PrivateAssets {
    pub(super) fn extra_disk_bytes(&self, public_theme_bytes: usize) -> Result<u32> {
        self.theme
            .len()
            .saturating_sub(public_theme_bytes)
            .checked_add(self.font.len())
            .and_then(|bytes| u32::try_from(bytes).ok())
            .ok_or_else(|| "Private RenewOS assets exceed the supported upload size".into())
    }
}

#[cfg(target_os = "macos")]
pub(super) fn load(app: &AppHandle, bundle_digest: &str) -> Result<Option<PrivateAssets>> {
    load_matching(
        bundle_digest,
        option_env!("RENEWOS_PACKAGE_DIGEST"),
        option_env!("RENEWOS_PRIVATE_THEME_SHA256"),
        option_env!("RENEWOS_PRIVATE_FONT_SHA256"),
        || {
            app.path()
                .resource_dir()
                .map_err(|_| "Could not locate the private RenewOS resources".into())
        },
    )
}

#[cfg(not(target_os = "macos"))]
pub(super) fn load(_: &AppHandle, _: &str) -> Result<Option<PrivateAssets>> {
    Ok(None)
}

#[cfg(any(target_os = "macos", test))]
fn load_matching(
    selected: &str,
    included: Option<&str>,
    theme: Option<&str>,
    font: Option<&str>,
    resource_dir: impl FnOnce() -> Result<PathBuf>,
) -> Result<Option<PrivateAssets>> {
    if Some(selected) != included {
        return Ok(None);
    }
    let (theme, font) = match (theme, font) {
        (Some(theme), Some(font)) => (theme, font),
        (None, None) => return Ok(None),
        _ => return Err("Private RenewOS builds must declare both the theme and font".into()),
    };
    let directory = resource_dir()?.join("resources/private");
    Ok(Some(PrivateAssets {
        theme: read_verified(&directory.join("renew-dark.rvt"), "theme", theme)?,
        font: read_verified(&directory.join("renew-ui.ttf"), "font", font)?,
    }))
}

#[cfg(any(target_os = "macos", test))]
fn read_verified(path: &Path, kind: &str, expected: &str) -> Result<Vec<u8>> {
    let bytes = fs::read(path)
        .map_err(|_| format!("The private RenewOS {kind} is missing or unreadable"))?;
    if renewos_bundle::sha256(&bytes) != expected {
        return Err(format!("The private RenewOS {kind} failed SHA-256 verification").into());
    }
    Ok(bytes)
}

#[cfg(test)]
mod tests {
    use super::*;
    use renewos_bundle::sha256;

    #[test]
    fn renewos_managed_uploads_verify_private_resources() {
        let root = tempfile::tempdir().unwrap();
        let dir = root.path().join("resources/private");
        fs::create_dir_all(&dir).unwrap();
        let theme = dir.join("renew-dark.rvt");
        let font = dir.join("renew-ui.ttf");
        let theme_sha = sha256(b"private theme");
        let font_sha = sha256(b"private font");
        let load = |selected, theme, font| {
            load_matching(selected, Some("included"), theme, font, || {
                Ok(root.path().into())
            })
        };
        let private = || load("included", Some(&theme_sha), Some(&font_sha));
        assert!(load("different", Some(&theme_sha), Some(&font_sha))
            .unwrap()
            .is_none());
        assert!(load("included", None, None).unwrap().is_none());
        assert!(load("included", Some(&theme_sha), None).is_err());

        fs::write(&theme, b"corrupt theme").unwrap();
        assert_eq!(
            private().err().unwrap().to_string(),
            "The private RenewOS theme failed SHA-256 verification"
        );
        fs::write(&theme, b"private theme").unwrap();
        assert_eq!(
            private().err().unwrap().to_string(),
            "The private RenewOS font is missing or unreadable"
        );
        fs::write(&font, b"corrupt font").unwrap();
        assert_eq!(
            private().err().unwrap().to_string(),
            "The private RenewOS font failed SHA-256 verification"
        );
        fs::write(&font, b"private font").unwrap();
        let assets = private().unwrap().unwrap();
        assert_eq!(assets.theme, b"private theme");
        assert_eq!(assets.font, b"private font");
        assert_eq!(assets.extra_disk_bytes(9).unwrap(), 16);
        assert_eq!(assets.extra_disk_bytes(19).unwrap(), 12);
    }
}
