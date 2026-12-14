use super::*;
use renewos_device::DiskExtension;

const API: u32 = 0x20013;
const FIRMWARE: u32 = 0x660eb6ff;

fn existing(path: &str, id: &str) -> DiskExtension {
    DiskExtension {
        path: path.into(),
        id: id.into(),
        sdk: API,
        minimum: API,
        target: FIRMWARE,
    }
}

#[test]
fn fresh_migration_and_update_never_publish_extensions_or_override_user_choices() {
    let mut inventory = ExtensionInventory::default();
    let fresh = plan_files(&inventory, None, API, FIRMWARE);
    assert!(fresh.record && fresh.selection.is_none());
    inventory.files = vec![
        existing("/Reprise/Extensions/renewos.rvx", "renewos"),
        existing("/Revola/Extensions/homebrew.rvx", "homebrew"),
        existing("/RenewOS/Extensions/renamed.rvx", "homebrew"),
    ];
    let upgrade = plan_files(&inventory, None, API, FIRMWARE);
    assert!(!upgrade.check_extensions && upgrade.selection.is_none());
    inventory.migrated = true;
    inventory
        .files
        .push(existing("/RenewOS/Extensions/unknown.rvx", ""));
    inventory.files[2].target += 1;
    let repeat = plan_files(&inventory, None, API, FIRMWARE);
    assert!(!repeat.record && repeat.check_extensions && repeat.selection.is_none());
    assert!(repeat
        .summary
        .iter()
        .any(|decision| decision.contains("renamed.rvx")));
    assert!(repeat
        .summary
        .iter()
        .all(|decision| !decision.contains("/Reprise")));
}

#[test]
fn theme_selection_is_explicit_on_install_and_update() {
    use crate::install::theme;
    let choice = serde_json::from_value(serde_json::json!({
        "base": 0, "name": "Midnight", "playerLight": false, "menuLight": false,
        "poster": false, "blur": true, "fill": true, "compact": false,
        "dark": "#000000", "night": "#ffffff", "light": "#ffffff", "day": "#000000",
        "nightName": "White", "dayName": "Black"
    }))
    .unwrap();
    let theme = theme::encode(choice).unwrap();
    for migrated in [false, true] {
        let inventory = ExtensionInventory {
            migrated,
            ..Default::default()
        };
        let install = plan_files(&inventory, Some(&theme), API, FIRMWARE);
        assert_eq!(install.selection.unwrap().bytes(), theme.bytes());
        assert_eq!(install.record, !migrated);
    }
}

#[test]
#[ignore = "requires the release ZIP from tools/build_renew_installer.py"]
fn renewos_managed_uploads_accept_shipped_package() {
    let path = std::env::var_os("RENEWOS_TEST_PACKAGE").expect("set RENEWOS_TEST_PACKAGE");
    let bundle =
        VerifiedBundle::load_local_zip(std::path::Path::new(&path), env!("CARGO_PKG_VERSION"))
            .unwrap();
    crate::package::validate_optional(&bundle).unwrap();
    let system = bundle.file("renewos_assets", "system").unwrap();
    renewos_device::validate_system_image(system).unwrap();
    crate::install::theme::validate_pack(bundle.file("renewos_assets", "theme").unwrap()).unwrap();
    for migrated in [false, true] {
        let inventory = ExtensionInventory {
            migrated,
            ..Default::default()
        };
        let install = plan(&bundle, Some(&inventory), None).unwrap();
        assert_eq!(install.record, !migrated);
        assert!(install.selection.is_none());
    }
    assert!(plan(&bundle, None, None).is_err());
}
