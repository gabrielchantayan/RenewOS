use super::*;
use serde_json::{json, Value};

fn ararat() -> Value {
    json!({
        "base": 9, "name": "", "playerLight": false, "menuLight": true,
        "poster": true, "blur": false, "fill": true, "compact": false,
        "dark": "#101d2c", "night": "#a9d8ff", "light": "#f2f7fc", "day": "#163e61",
        "nightName": "Ice Blue", "dayName": "Navy"
    })
}

fn encode(value: Value) -> Result<ThemeFile> {
    serde_json::from_value::<Selection>(value)?.encode(0x12345678)
}

#[test]
fn preset_encodes_native_id_modes_rgb565_and_padded_labels() {
    let file = encode(ararat()).unwrap();
    let bytes = file.bytes();
    assert_eq!(bytes.len(), 88);
    assert_eq!(&bytes[..4], b"RNT1");
    assert_eq!(&bytes[4..8], &crc32fast::hash(&bytes[8..]).to_le_bytes());
    assert_eq!(&bytes[8..16], &[0x78, 0x56, 0x34, 0x12, 9, 0x16, 0, 0]);
    assert_eq!(
        &bytes[16..24],
        &[0xe5, 0x10, 0xdf, 0xae, 0xbf, 0xf7, 0xec, 0x11]
    );
    assert_eq!(&bytes[24..56], &[0; 32]);
    assert_eq!(&bytes[56..72], b"Ice Blue\0\0\0\0\0\0\0\0");
    assert_eq!(&bytes[72..88], b"Navy\0\0\0\0\0\0\0\0\0\0\0\0");
}

#[test]
fn custom_original_can_link_modes_and_use_blur_without_artwork() {
    let mut input = ararat();
    let name = format!("{}!", "é".repeat(15));
    input["base"] = json!(0);
    input["name"] = json!(name);
    input["nightName"] = json!("Midnight Violet");
    input["playerLight"] = json!(true);
    input["poster"] = json!(false);
    input["blur"] = json!(true);
    input["compact"] = json!(true);
    let file = serde_json::from_value::<Selection>(input)
        .unwrap()
        .encode(0)
        .unwrap();
    let bytes = file.bytes();
    assert_eq!(bytes.len(), 88);
    assert_ne!(&bytes[8..12], &[0; 4]);
    assert_eq!(&bytes[12..14], &[0, 0x3b]);
    assert_eq!(&bytes[24..55], name.as_bytes());
    assert_eq!(bytes[55], 0);
    assert_eq!(&bytes[56..72], b"Midnight Violet\0");
}

#[test]
fn artwork_overrides_an_original_and_is_covered_by_the_checksum() {
    let mut input = ararat();
    input["base"] = json!(0);
    input["name"] = json!("Seaside");
    let mut pixels = vec![0u16; 320 * 240];
    pixels[0] = 0x1234;
    pixels[1] = 0xffff;
    pixels[320] = 0x07e0;
    pixels[320 * 240 - 1] = 0xf800;
    input["pixels"] = json!(pixels);
    let file = encode(input).unwrap();
    let bytes = file.bytes();
    assert_eq!(bytes.len(), 88 + 153600);
    assert_eq!(&bytes[12..16], &[0, 0x56, 0, 0]);
    assert_eq!(&bytes[88..92], &[0x34, 0x12, 0xff, 0xff]);
    assert_eq!(&bytes[728..730], &[0xe0, 0x07]);
    assert_eq!(&bytes[bytes.len() - 2..], &[0x00, 0xf8]);
    assert_eq!(&bytes[4..8], &crc32fast::hash(&bytes[8..]).to_le_bytes());
}

#[test]
fn refuses_paths_raw_files_and_malformed_or_unnamed_artwork() {
    for (field, value) in [
        ("path", json!("../other")),
        ("destination", json!("/RenewOS/Firmware/renewos.bin")),
        ("bytes", json!([1, 2, 3])),
        ("pixels", json!([0, 1, 2])),
        ("pixels", json!(vec![0u16; 320 * 240 + 1])),
    ] {
        let mut input = ararat();
        input["name"] = json!("Custom");
        input[field] = value;
        assert!(
            serde_json::from_value::<Selection>(input).is_err(),
            "{field}"
        );
    }
    for value in [json!(-1), json!(65536), json!(1.5)] {
        let mut input = ararat();
        input["name"] = json!("Custom");
        input["pixels"] = json!(vec![0u16; 320 * 240]);
        input["pixels"][0] = value;
        assert!(serde_json::from_value::<Selection>(input).is_err());
    }
    let mut input = ararat();
    input["pixels"] = json!(vec![0u16; 320 * 240]);
    assert!(encode(input).is_err());
}

#[test]
fn enforces_name_bounds_color_format_contrast_and_background_rules() {
    for (field, value) in [
        ("base", json!(27)),
        ("base", json!(0)), // Independent modes need scenery.
        ("blur", json!(true)),
        ("name", json!("  ")),
        ("name", json!("Bad\0name")),
        ("name", json!("é".repeat(16))),
        ("dayName", json!("")),
        ("nightName", json!("a".repeat(16))),
        ("nightName", json!("ö")),
        ("dayName", json!("#005838")),
        ("dark", json!("000000")),
        ("night", json!("#+00000")),
        ("light", json!("#ffzzff")),
        ("night", json!("#101d2c")),
        ("day", json!("#ffffff")),
    ] {
        let mut input = ararat();
        input["name"] = json!("Custom");
        input[field] = value;
        assert!(encode(input).is_err(), "{field}");
    }
    for (field, value) in [("night", json!("#ffffff")), ("compact", json!(true))] {
        let mut input = ararat();
        input[field] = value;
        assert!(encode(input).is_err(), "unnamed change to {field}");
    }
}

#[test]
fn omitted_theme_and_recovery_keep_settings() {
    let selected = || Some(serde_json::from_value(ararat()).unwrap());
    assert!(prepare(None, false).unwrap().is_none());
    assert!(prepare(selected(), true).unwrap().is_none());
    assert!(prepare(selected(), false).unwrap().is_some());
}
