use super::{
    mounts::{discover, inspect, read_mounts},
    package::parse,
    storage::{folder, inventory, remove, PRIMARY},
    *,
};
use std::fs;

struct WritePackage {
    data: Vec<u8>,
}

fn write(mount: &Mount, request: WritePackage) -> Result<()> {
    storage::write(mount, &parse(&request.data)?, &request.data)
}

fn image(version: &str) -> Vec<u8> {
    core(version, 0x10051)
}

fn core(version: &str, api: u32) -> Vec<u8> {
    let mut bytes =
        format!("\0Build: abc12345-dirty\0RenewOS {version}\0RenewOSRVX1\0").into_bytes();
    bytes.extend(api.to_le_bytes());
    bytes.extend(0x660eb6ffu32.to_le_bytes());
    bytes
}

fn request(id: &str, version: &str, minor: u32, dependency: Option<&str>) -> WritePackage {
    packed(id, version, minor, 0x10061, dependency)
}

/// A package whose manifest asks for API 1.`minor`, packed by SDK `sdk`.
fn packed(id: &str, version: &str, minor: u32, sdk: u32, dependency: Option<&str>) -> WritePackage {
    packed_at(id, version, 0x10000 + minor, sdk, dependency)
}

/// A package whose manifest asks for API `minimum`, a whole API word.
fn packed_at(
    id: &str,
    version: &str,
    minimum: u32,
    sdk: u32,
    dependency: Option<&str>,
) -> WritePackage {
    let mut manifest = vec![0; 64];
    let mut strings = Vec::new();
    let texts = [
        id,
        id,
        "extension",
        version,
        "author",
        "MIT",
        "https://example.org/r",
        "",
    ];
    for (index, value) in texts.into_iter().enumerate() {
        manifest[28 + index * 2..30 + index * 2]
            .copy_from_slice(&(strings.len() as u16).to_le_bytes());
        strings.extend(value.bytes().chain([0]));
    }
    if let Some(dep) = dependency {
        manifest[52] = 1;
        manifest[46..48].copy_from_slice(&(strings.len() as u16).to_le_bytes());
        strings.extend(dep.bytes().chain([0]));
    }
    manifest[48] = if id == "tone-lib" { 0 } else { 1 };
    manifest[12] = if id == "tone-lib" { 4 } else { 0 };
    for (at, value) in [
        (0, 0x464d5652u32),
        (4, 5),
        (8, minimum),
        (16, 1),
        (24, strings.len() as u32),
    ] {
        manifest[at..at + 4].copy_from_slice(&value.to_le_bytes());
    }
    manifest.extend(strings);
    let len = manifest.len() as u32;
    manifest.resize(manifest.len().next_multiple_of(4) + 20, 0);
    let hash = manifest.iter().fold(2166136261u32, |h, b| {
        (h ^ u32::from(*b)).wrapping_mul(16777619)
    });
    let mut data: Vec<_> = [0x30585652u32, 1, sdk, 0x660eb6ff, len, 1, hash]
        .into_iter()
        .flat_map(u32::to_le_bytes)
        .collect();
    data.extend(manifest);
    WritePackage { data }
}

/// Rewrites the manifest's flags and category and the body hash.
fn relabel(mut data: Vec<u8>, flags: u32, category: u16) -> Vec<u8> {
    data[28 + 12..28 + 16].copy_from_slice(&flags.to_le_bytes());
    data[28 + 48..28 + 50].copy_from_slice(&category.to_le_bytes());
    let hash = data[28..].iter().fold(2166136261u32, |h, b| {
        (h ^ u32::from(*b)).wrapping_mul(16777619)
    });
    data[24..28].copy_from_slice(&hash.to_le_bytes());
    data
}

#[test]
fn a_library_has_the_flag_or_the_old_category() {
    let data = request("tone-lib", "1.0.0", 74, None).data;
    assert!(package::parse(&data).unwrap().library);
    assert!(
        package::parse(&relabel(data.clone(), 0, 5))
            .unwrap()
            .library
    );
    assert!(
        !package::parse(&relabel(data.clone(), 0, 6))
            .unwrap()
            .library
    );
    assert!(!package::parse(&relabel(data, 0, 9)).unwrap().library);
}

#[test]
fn legacy_data_and_built_in_services_are_never_managed_as_extensions() {
    let tmp = tempfile::tempdir().unwrap();
    let root = tmp.path();
    let preserved = [
        "Reprise/Data/Extensions/renewos/Theme.rnt",
        "Revola/Data/Extensions/night-shift/.settings/0001",
        "Reprise/Themes/renew-dark.rvt",
        "themes/default/theme.bin",
        "Reprise/Firmware/loader.bin",
        "Reprise/Firmware/reprise.bin",
        "osos-cfw.bin",
        "cfw-loader.bin",
        "Reprise/Extensions/renewos.rvx",
        "Revola/Extensions/old.rvx",
        "iPod_Control/Music/F00/song.mp3",
    ];
    for name in preserved {
        let path = root.join(name);
        fs::create_dir_all(path.parent().unwrap()).unwrap();
        fs::write(path, b"original").unwrap();
    }
    fs::create_dir_all(root.join("iPod_Control/Device")).unwrap();
    assert!(inspect(root).unwrap().is_none());
    let firmware = root.join("RenewOS/Firmware");
    fs::create_dir_all(&firmware).unwrap();
    fs::write(firmware.join("renewos.bin"), image("Development")).unwrap();
    fs::write(firmware.join("loader.bin"), vec![0; 0x25220]).unwrap();
    let mount = inspect(root).unwrap().unwrap();
    let dir = folder(root, PRIMARY, true).unwrap().unwrap();
    for id in ["renewos", "dsp", "appearance", "usb-debug", "flac"] {
        assert!(write(&mount, request(id, "1.0.0", 74, None)).is_err());
        assert!(!dir.join(format!("{id}.rvx")).exists());
    }
    fs::write(
        dir.join("renamed.rvx"),
        request("renewos", "1.0", 74, None).data,
    )
    .unwrap();
    let snapshot = read_mounts(vec![root.into()], None)
        .unwrap()
        .unwrap()
        .snapshot
        .unwrap();
    assert!(snapshot.installed.is_empty());
    assert_eq!(snapshot.unrecognized, ["/RenewOS/Extensions/renamed.rvx"]);
    assert!(remove(&mount, "old", "/Revola/Extensions/").is_err());
    assert!(remove(&mount, "renewos", "/Reprise/Extensions/").is_err());
    for name in preserved {
        assert_eq!(fs::read(root.join(name)).unwrap(), b"original");
    }
    assert!(!root.join("RenewOS/Data").exists());
}

#[test]
fn incompatible_or_substituted_bundled_extensions_are_rejected_before_install() {
    const API: u32 = 0x20013;
    let check = |id, api, dependency| {
        let data = packed_at(id, "1.0.0", api, api, dependency).data;
        crate::package::optional_extension("homebrew", &data, API, 0x660eb6ff)
    };
    assert_eq!(check("homebrew", API, None).unwrap().id, "homebrew");
    assert!(check("iap-auth-bypass", API, None).is_err());
    assert!(check("homebrew", API + 1, None).is_err());
    assert!(check("homebrew", API, Some("required-library")).is_err());
    let mut data = packed_at("homebrew", "1.0.0", API, API, None).data;
    data[12] ^= 1;
    assert!(crate::package::optional_extension("homebrew", &data, API, 0x660eb6ff).is_err());
    data[12] ^= 1;
    *data.last_mut().unwrap() ^= 1;
    assert!(crate::package::optional_extension("homebrew", &data, API, 0x660eb6ff).is_err());
}

#[test]
fn mounted_install_update_and_remove() {
    let tmp = tempfile::tempdir().unwrap();
    let root = tmp.path();
    fs::create_dir_all(root.join("iPod_Control/Device")).unwrap();
    fs::create_dir_all(root.join("RenewOS/Firmware")).unwrap();
    fs::write(
        root.join("RenewOS/Firmware/renewos.bin"),
        image("Development"),
    )
    .unwrap();
    fs::write(root.join("RenewOS/Firmware/loader.bin"), vec![0; 0x25220]).unwrap();
    let mount = inspect(root).unwrap().unwrap();
    assert_eq!(mount.device.api, 0x10051);
    let ext = || request("crossfeed", "1.0.0", 78, Some("tone-lib"));
    assert!(write(&mount, ext())
        .unwrap_err()
        .contains("required library"));
    write(&mount, request("tone-lib", "1.0.0", 74, None)).unwrap();
    write(&mount, ext()).unwrap();
    assert!(remove(&mount, "tone-lib", PRIMARY)
        .unwrap_err()
        .contains("Required by"));
    let dir = folder(root, PRIMARY, false).unwrap().unwrap();
    fs::rename(dir.join("crossfeed.rvx"), dir.join("custom-name.rvx")).unwrap();
    write(&mount, request("crossfeed", "1.1.0", 81, Some("tone-lib"))).unwrap();
    let installed = inventory(root).unwrap();
    let crossfeed = installed.iter().find(|i| i.id == "crossfeed").unwrap();
    assert_eq!(crossfeed.version, "1.1.0");
    let listed = serde_json::to_value(crossfeed).unwrap();
    assert_eq!(listed["api"], "1.81");
    assert_eq!(listed["firmware_id"], "660eb6ff");
    assert_eq!(listed["sdk"], "1.97");
    assert!(write(&mount, request("crossfeed", "1.2.0", 82, Some("tone-lib"))).is_err());
    // A copy placed without the installer still reports the API it needs.
    fs::write(
        dir.join("newer.rvx"),
        request("newer", "1.0.0", 84, None).data,
    )
    .unwrap();
    let installed = inventory(root).unwrap();
    assert_eq!(
        installed.iter().find(|i| i.id == "newer").unwrap().api,
        0x10054
    );
    fs::remove_file(dir.join("newer.rvx")).unwrap();
    remove(&mount, "crossfeed", PRIMARY).unwrap();
    remove(&mount, "tone-lib", PRIMARY).unwrap();
    assert!(inventory(root).unwrap().is_empty());

    let pkg = request("sample", "1.0.0", 74, None);
    fs::write(dir.join("sample.rvx"), b"unrelated data").unwrap();
    assert!(write(&mount, pkg).is_err());
    assert_eq!(fs::read(dir.join("sample.rvx")).unwrap(), b"unrelated data");
}

#[test]
fn an_incompatible_or_cyclic_library_cannot_satisfy_an_install() {
    let tmp = tempfile::tempdir().unwrap();
    let root = tmp.path();
    fs::create_dir_all(root.join("iPod_Control/Device")).unwrap();
    fs::create_dir_all(root.join("RenewOS/Firmware")).unwrap();
    fs::write(
        root.join("RenewOS/Firmware/renewos.bin"),
        image("Development"),
    )
    .unwrap();
    fs::write(root.join("RenewOS/Firmware/loader.bin"), vec![0; 0x25220]).unwrap();
    let mount = inspect(root).unwrap().unwrap();
    let dir = folder(root, PRIMARY, true).unwrap().unwrap();
    for bad in [
        request("tone-lib", "1.0.0", 90, None),
        request("tone-lib", "1.0.0", 74, Some("tone-lib")),
        request("tone-lib", "1.0.0", 74, Some("missing")),
    ] {
        fs::write(dir.join("tone-lib.rvx"), bad.data).unwrap();
        assert!(write(&mount, request("crossfeed", "1.0.0", 78, Some("tone-lib"))).is_err());
        assert!(!dir.join("crossfeed.rvx").exists());
    }
}

#[test]
fn optional_libraries_need_not_be_installed() {
    let tmp = tempfile::tempdir().unwrap();
    let root = tmp.path();
    fs::create_dir_all(root.join("iPod_Control/Device")).unwrap();
    fs::create_dir_all(root.join("RenewOS/Firmware")).unwrap();
    fs::write(
        root.join("RenewOS/Firmware/renewos.bin"),
        image("Development"),
    )
    .unwrap();
    fs::write(root.join("RenewOS/Firmware/loader.bin"), vec![0; 0x25220]).unwrap();
    let mount = inspect(root).unwrap().unwrap();
    for library in ["codec", "dsp", "reprise"] {
        let ext = request("night-shift", "1.0.0", 81, Some(library));
        write(&mount, ext).unwrap();
        assert!(inventory(root).unwrap()[0].requires.is_empty());
        remove(&mount, "night-shift", PRIMARY).unwrap();
    }
    let optional = |count| {
        let mut ext = request("night-shift", "1.0.0", 81, Some("tone-lib"));
        ext.data[28 + 54] = count;
        let hash = ext.data[28..].iter().fold(2166136261u32, |h, b| {
            (h ^ u32::from(*b)).wrapping_mul(16777619)
        });
        ext.data[24..28].copy_from_slice(&hash.to_le_bytes());
        ext
    };
    let ext = optional(1);
    assert!(parse(&ext.data).unwrap().requires.is_empty());
    write(&mount, ext).unwrap();
    assert_eq!(inventory(root).unwrap()[0].id, "night-shift");
    // More optional libraries than listed ones.
    assert!(parse(&optional(2).data).is_err());
}

#[test]
fn repository_must_be_an_https_url() {
    let with = |repository: &[u8]| {
        let mut data = request("sample", "1.0.0", 81, None).data;
        let at = data.windows(8).position(|w| w == b"https://").unwrap();
        data[at..at + 21].copy_from_slice(repository);
        let hash = data[28..].iter().fold(2166136261u32, |h, b| {
            (h ^ u32::from(*b)).wrapping_mul(16777619)
        });
        data[24..28].copy_from_slice(&hash.to_le_bytes());
        data
    };
    assert!(parse(&with(b"https://example.org/r")).is_ok());
    assert!(parse(&with(b"http://example.org/r\0")).is_err());
    assert!(parse(&with(b"https://\0\0\0\0\0\0\0\0\0\0\0\0\0")).is_err());
}

#[test]
fn two_part_releases_keep_the_device_version_and_enforce_rvx_compatibility() {
    let ext = parse(&request("sample", "1.0.0", 81, None).data).unwrap();
    let device = firmware::identify(&image("2.10"), "iPod".into()).unwrap();
    assert_eq!(device.firmware_version, "2.10");
    assert!(device.allows(&ext));
    assert!(firmware::identify(b"RepriseOS 2.10\0", "iPod".into()).is_none());
    for invalid in ["01.0", "1.00", "1.0-rc", "1"] {
        assert!(firmware::identify(&image(invalid), "iPod".into()).is_none());
    }
}

#[test]
fn compatibility_depends_on_the_renewos_record_not_an_upstream_version_cutoff() {
    assert!(firmware::identify(b"RenewOS Development\0", "iPod".into()).is_none());
    let ext = parse(&request("sample", "1.0.0", 81, None).data).unwrap();
    assert!(firmware::identify(&image("0.3.1"), "iPod".into())
        .unwrap()
        .allows(&ext));
    assert!(!firmware::identify(&core("9.0", 0x20013), "iPod".into())
        .unwrap()
        .allows(&ext));
}

#[test]
fn layout_floor_refuses_packages_from_older_sdks() {
    let old = parse(&packed("sample", "1.0.0", 82, 0x10058, None).data).unwrap();
    let rebuilt = parse(&packed("sample", "1.0.1", 82, 0x10059, None).data).unwrap();
    let before = firmware::identify(&core("0.4.0", 0x10052), "iPod".into()).unwrap();
    assert_eq!(before.sdk_floor, None);
    assert!(before.allows(&old) && before.allows(&rebuilt));
    let pre_rows = parse(&packed("sample", "0.9.0", 82, 0x10055, None).data).unwrap();
    for api in [0x10056, 0x10058] {
        let device = firmware::identify(&core("0.5.0", api), "iPod".into()).unwrap();
        assert_eq!(device.sdk_floor.as_deref(), Some("1.86"));
        assert!(!device.allows(&pre_rows));
        assert!(device.allows(&old) && device.allows(&rebuilt));
    }
    for (version, api) in [
        ("0.5.0", 0x10059),
        ("0.5.0", 0x1005b),
        ("Development", 0x10059),
    ] {
        let device = firmware::identify(&core(version, api), "iPod".into()).unwrap();
        assert_eq!(device.sdk_floor.as_deref(), Some("1.89"));
        assert!(!device.allows(&old));
        assert!(device.allows(&rebuilt));
    }
    let extras = parse(&packed("sample", "1.0.2", 82, 0x1005c, None).data).unwrap();
    let device = firmware::identify(&core("0.5.0", 0x1005c), "iPod".into()).unwrap();
    assert_eq!(device.sdk_floor.as_deref(), Some("1.92"));
    assert!(!device.allows(&old) && !device.allows(&rebuilt));
    assert!(device.allows(&extras));
    let panes = parse(&packed("sample", "1.0.3", 82, 0x1005d, None).data).unwrap();
    for api in [0x1005d, 0x1005e] {
        let device = firmware::identify(&core("0.5.0", api), "iPod".into()).unwrap();
        assert_eq!(device.sdk_floor.as_deref(), Some("1.93"));
        assert!(!device.allows(&extras));
        assert!(device.allows(&panes));
    }
    let available = parse(&packed("sample", "1.0.4", 82, 0x1005f, None).data).unwrap();
    let device = firmware::identify(&core("0.5.0", 0x1005f), "iPod".into()).unwrap();
    assert_eq!(device.sdk_floor.as_deref(), Some("1.95"));
    assert!(!device.allows(&panes));
    assert!(device.allows(&available));
    let captions = parse(&packed("sample", "1.0.5", 82, 0x10060, None).data).unwrap();
    let device = firmware::identify(&core("0.5.0", 0x10060), "iPod".into()).unwrap();
    assert_eq!(device.sdk_floor.as_deref(), Some("1.96"));
    assert!(!device.allows(&available));
    assert!(device.allows(&captions));
    let texts = parse(&packed("sample", "1.0.6", 82, 0x10061, None).data).unwrap();
    for api in [0x10061, 0x10063] {
        let device = firmware::identify(&core("0.5.0", api), "iPod".into()).unwrap();
        assert_eq!(device.sdk_floor.as_deref(), Some("1.97"));
        assert!(!device.allows(&captions));
        assert!(device.allows(&texts));
    }
    let card = parse(&packed("sample", "1.0.7", 82, 0x10064, None).data).unwrap();
    let device = firmware::identify(&core("0.5.0", 0x10064), "iPod".into()).unwrap();
    assert_eq!(device.sdk_floor.as_deref(), Some("1.100"));
    assert!(!device.allows(&texts));
    assert!(device.allows(&card));
    let settled = parse(&packed("sample", "1.0.8", 82, 0x10065, None).data).unwrap();
    let device = firmware::identify(&core("0.5.0", 0x10065), "iPod".into()).unwrap();
    assert_eq!(device.sdk_floor.as_deref(), Some("1.101"));
    assert!(!device.allows(&card));
    assert!(device.allows(&settled));
    let imports = parse(&packed_at("sample", "2.0.0", 0x20000, 0x20000, None).data).unwrap();
    let device = firmware::identify(&core("0.5.0", 0x20000), "iPod".into()).unwrap();
    assert_eq!(device.sdk_floor.as_deref(), Some("2.0"));
    assert!(!device.allows(&settled));
    assert!(device.allows(&imports));
    let roles = parse(&packed_at("sample", "2.0.1", 0x20001, 0x20001, None).data).unwrap();
    for api in [0x20001, 0x20003] {
        let device = firmware::identify(&core("0.5.0", api), "iPod".into()).unwrap();
        assert_eq!(device.sdk_floor.as_deref(), Some("2.1"));
        assert!(!device.allows(&imports));
        assert!(device.allows(&roles));
    }
    let indicators = parse(&packed_at("sample", "2.0.2", 0x20004, 0x20004, None).data).unwrap();
    let device = firmware::identify(&core("0.5.0", 0x20004), "iPod".into()).unwrap();
    assert_eq!(device.sdk_floor.as_deref(), Some("2.4"));
    assert!(!device.allows(&roles));
    assert!(device.allows(&indicators));
    let repository = parse(&packed_at("sample", "2.0.3", 0x20005, 0x20005, None).data).unwrap();
    assert!(!device.allows(&repository));
    let device = firmware::identify(&core("0.6.0", 0x20005), "iPod".into()).unwrap();
    assert_eq!(device.sdk_floor.as_deref(), Some("2.5"));
    assert!(!device.allows(&indicators));
    assert!(device.allows(&repository));
    let text_ids = parse(&packed_at("sample", "2.0.4", 0x2000c, 0x2000c, None).data).unwrap();
    assert!(!device.allows(&text_ids));
    for api in [0x2000c, 0x2000d] {
        let device = firmware::identify(&core("0.6.0", api), "iPod".into()).unwrap();
        assert_eq!(device.sdk_floor.as_deref(), Some("2.12"));
        assert!(!device.allows(&repository));
        assert!(device.allows(&text_ids));
    }
    let next_major = firmware::identify(&core("0.5.0", 0x30000), "iPod".into()).unwrap();
    assert_eq!(next_major.sdk_floor, None);
    let tmp = tempfile::tempdir().unwrap();
    let root = tmp.path();
    fs::create_dir_all(root.join("iPod_Control/Device")).unwrap();
    fs::create_dir_all(root.join("RenewOS/Firmware")).unwrap();
    fs::write(
        root.join("RenewOS/Firmware/renewos.bin"),
        core("0.5.0", 0x10059),
    )
    .unwrap();
    fs::write(root.join("RenewOS/Firmware/loader.bin"), vec![0; 0x25220]).unwrap();
    let mount = inspect(root).unwrap().unwrap();
    assert!(write(&mount, packed("sample", "1.0.0", 82, 0x10058, None)).is_err());
    write(&mount, packed("sample", "1.0.1", 82, 0x10059, None)).unwrap();
    assert_eq!(inventory(root).unwrap()[0].sdk, 0x10059);
}

#[test]
#[ignore = "requires a mounted RenewOS iPod; reads only"]
fn read_connected_ipod() {
    let m = discover(&mounts::roots().unwrap())
        .unwrap()
        .expect("mount a RenewOS iPod");
    println!("{:?}", m.device);
    for item in inventory(&m.root).unwrap() {
        println!("{} {} {}", item.folder, item.id, item.version);
    }
}

#[test]
#[ignore = "requires a local CFW image and built RVX packages"]
fn local_artifacts() {
    let firmware = fs::read(std::env::var_os("TEST_CFW_IMAGE").unwrap()).unwrap();
    let info = firmware::identify(&firmware, "test".into()).unwrap();
    let pkgs = PathBuf::from(std::env::var_os("TEST_RVX_PACKAGES").unwrap());
    let root = tempfile::tempdir().unwrap();
    let m = Mount {
        root: root.path().into(),
        device: info,
        token: "test".into(),
        payload: firmware,
    };
    for id in ["homebrew", "iap-auth-bypass"] {
        let data = fs::read(pkgs.join(format!("{id}.rvx"))).unwrap();
        storage::write(&m, &parse(&data).unwrap(), &data).unwrap();
    }
    assert_eq!(inventory(root.path()).unwrap().len(), 2);
    remove(&m, "homebrew", PRIMARY).unwrap();
    assert_eq!(inventory(root.path()).unwrap()[0].id, "iap-auth-bypass");
}

#[test]
fn eject_request_requires_support_and_survives_only_a_successful_handoff() {
    let tmp = tempfile::tempdir().unwrap();
    let root = tmp.path();
    let dir = root.join("iPod_Control/Device");
    fs::create_dir_all(&dir).unwrap();
    fs::create_dir_all(root.join("RenewOS/Firmware")).unwrap();
    let cfw = root.join("RenewOS/Firmware/renewos.bin");
    let mut bytes = image("Development");
    fs::write(&cfw, &bytes).unwrap();
    fs::write(root.join("RenewOS/Firmware/loader.bin"), vec![0; 0x25220]).unwrap();
    let mount = || inspect(root).unwrap().unwrap();
    let request = root.join("RenewOS/RenewOSReboot1.req");
    assert!(eject::request_reboot(&mount(), |_| panic!("unsupported")).is_err());
    assert!(!request.exists());
    bytes.extend_from_slice(eject::FIRMWARE_PATH);
    fs::write(cfw, bytes).unwrap();
    assert!(eject::request_reboot(&mount(), |_| {
        assert_eq!(fs::read(&request).unwrap(), b"RBR1");
        Err("busy".into())
    })
    .is_err());
    assert!(!request.exists());
    fs::write(&request, b"unrelated").unwrap();
    assert!(eject::request_reboot(&mount(), |_| panic!("name collision")).is_err());
    assert_eq!(fs::read(&request).unwrap(), b"unrelated");
    fs::remove_file(&request).unwrap();
    eject::request_reboot(&mount(), |path| {
        assert_eq!(path, root);
        Ok(())
    })
    .unwrap();
    assert_eq!(fs::read(&request).unwrap(), b"RBR1");
}

#[test]
fn mount_probe_skips_unchanged_inventory_and_detects_removal_and_return() {
    let tmp = tempfile::tempdir().unwrap();
    let root = tmp.path();
    let probe = |key: Option<&str>| read_mounts(vec![root.into()], key).unwrap();
    let empty = probe(None).unwrap();
    assert!(empty.snapshot.is_none());
    fs::create_dir_all(root.join("iPod_Control/Device")).unwrap();
    fs::create_dir_all(root.join("RenewOS/Firmware")).unwrap();
    fs::write(
        root.join("RenewOS/Firmware/renewos.bin"),
        image("Development"),
    )
    .unwrap();
    fs::write(root.join("RenewOS/Firmware/loader.bin"), vec![0; 0x25220]).unwrap();
    let mounted = probe(Some(&empty.mounts)).unwrap();
    assert!(mounted.snapshot.is_some());
    assert!(probe(Some(&mounted.mounts)).is_none());
    fs::rename(
        root.join("RenewOS/Firmware/loader.bin"),
        root.join("offline.bin"),
    )
    .unwrap();
    assert!(probe(Some(&mounted.mounts)).unwrap().snapshot.is_none());
    fs::rename(
        root.join("offline.bin"),
        root.join("RenewOS/Firmware/loader.bin"),
    )
    .unwrap();
    assert!(probe(Some(&empty.mounts)).unwrap().snapshot.is_some());
}
