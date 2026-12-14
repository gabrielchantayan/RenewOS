use super::Result;
use serde::{de, Deserialize, Deserializer};
use std::time::{SystemTime, UNIX_EPOCH};

const HEADER: usize = 88;
const PIXELS: usize = 320 * 240;
const LANDSCAPE: u8 = 9;
const PRESETS: usize = 27;
const CATALOG: &str = include_str!("../../../src/lib/themeCatalog.json");

// RVT v6, Classic 2.0.5 bitmap catalog. The public and private releases
// share the same target, ID and two appearance packs. A valid ZIP digest is
// not enough if it names a theme for a different catalog or a damaged pack.
pub(crate) fn validate_pack(bytes: &[u8]) -> Result<()> {
    const HEADER_BYTES: usize = 416;
    const STYLE_BYTES: usize = 1068;
    const CATALOG_ID: [u8; 8] = [0x4f, 0x2e, 0x84, 0xff, 0x03, 0x16, 0x16, 0xd7];
    let invalid = "Invalid or incompatible RenewOS theme pack.";
    let header = bytes.get(..HEADER_BYTES).ok_or(invalid)?;
    let word = |b: &[u8], at: usize| u32::from_le_bytes(b[at..at + 4].try_into().unwrap());
    let mut cursor = u16::from_le_bytes([header[6], header[7]]) as usize;
    let mut crc = crc32fast::Hasher::new();
    crc.update(&header[..36]);
    crc.update(&[0; 4]);
    crc.update(&header[40..]);
    if &header[..6] != b"RVT0\x06\x00"
        || header[8..16] != CATALOG_ID
        || cursor < HEADER_BYTES
        || !cursor.is_multiple_of(4)
        || word(header, 16) != 3
        || crc.finalize() != word(header, 36)
        || &header[40..50] != b"renew-dark"
        || header[50..72].iter().any(|&byte| byte != 0)
    {
        return Err(invalid.into());
    }
    for position in [20, 28] {
        let start = word(header, position) as usize;
        let size = word(header, position + 4) as usize;
        if start != cursor || size < 16 + STYLE_BYTES || !size.is_multiple_of(4) {
            return Err(invalid.into());
        }
        cursor = start.checked_add(size).ok_or(invalid)?;
        let pack = bytes.get(start..cursor).ok_or(invalid)?;
        if word(pack, 0) as usize != size - 16
            || word(pack, 4) > 640
            || word(pack, 12) > 64
            || crc32fast::hash(&pack[16..]) != word(pack, 8)
        {
            return Err(invalid.into());
        }
    }
    if cursor != bytes.len() {
        return Err(invalid.into());
    }
    Ok(())
}

#[derive(Deserialize)]
#[serde(rename_all = "camelCase", deny_unknown_fields)]
pub(crate) struct Selection {
    base: u8,
    name: String,
    player_light: bool,
    menu_light: bool,
    poster: bool,
    blur: bool,
    fill: bool,
    compact: bool,
    dark: String,
    night: String,
    light: String,
    day: String,
    night_name: String,
    day_name: String,
    #[serde(default, deserialize_with = "pixels")]
    pixels: Option<Vec<u8>>,
}

// Decode directly into the final buffer, leaving room for the trusted header.
// Never size the allocation from an IPC array length or accept a file/path.
fn pixels<'de, D: Deserializer<'de>>(decoder: D) -> std::result::Result<Option<Vec<u8>>, D::Error> {
    struct Image;
    impl<'de> de::Visitor<'de> for Image {
        type Value = Vec<u8>;

        fn expecting(&self, fmt: &mut std::fmt::Formatter) -> std::fmt::Result {
            fmt.write_str("320 × 240 RGB565 pixels")
        }

        fn visit_seq<S: de::SeqAccess<'de>>(
            self,
            mut seq: S,
        ) -> std::result::Result<Vec<u8>, S::Error> {
            let mut data = Vec::with_capacity(HEADER + 2 * PIXELS);
            data.resize(HEADER, 0);
            for i in 0..PIXELS {
                let Some(pixel) = seq.next_element::<u16>()? else {
                    return Err(de::Error::invalid_length(i, &self));
                };
                data.extend_from_slice(&pixel.to_le_bytes());
            }
            if seq.next_element::<u16>()?.is_some() {
                return Err(de::Error::invalid_length(PIXELS + 1, &self));
            }
            Ok(data)
        }
    }
    decoder.deserialize_seq(Image).map(Some)
}

fn rgb565(color: &str) -> Result<u16> {
    let hex = color
        .strip_prefix('#')
        .filter(|s| s.len() == 6 && s.bytes().all(|c| c.is_ascii_hexdigit()))
        .ok_or("Theme colors must be in #rrggbb format.")?;
    let rgb = u32::from_str_radix(hex, 16)?;
    Ok(((rgb >> 8 & 0xf800) | (rgb >> 5 & 0x07e0) | (rgb >> 3 & 0x001f)) as u16)
}

// Match the player's 4.5:1 check after quantization, including the tinted row
// and secondary text. The integer blend happens before sRGB linearization.
fn readable(background: u16, accent: u16, light: bool) -> bool {
    let luminance = |alpha: u16| {
        let channel = |shift: u32, mask: u16| {
            let a = (background >> shift) & mask;
            let b = (accent >> shift) & mask;
            let c = f64::from((a * (32 - alpha) + b * alpha) >> 5) / f64::from(mask);
            let linear = if c <= 0.04045 {
                c / 12.92
            } else {
                ((c + 0.055) / 1.055).powf(2.4)
            };
            (linear * 10000.0).round()
        };
        5_000_000.0 + 2126.0 * channel(11, 31) + 7152.0 * channel(5, 63) + 722.0 * channel(0, 31)
    };
    let (bg, tint, secondary, text) = (luminance(0), luminance(6), luminance(27), luminance(32));
    if light {
        bg.min(tint) >= 4.5 * secondary.max(text)
    } else {
        secondary.min(text) >= 4.5 * bg.max(tint)
    }
}

impl Selection {
    fn validate_preset(&self) -> Result<()> {
        #[derive(Deserialize)]
        #[serde(rename_all = "camelCase")]
        struct Preset<'a> {
            id: u8,
            dark: &'a str,
            night: &'a str,
            light: &'a str,
            day: &'a str,
            night_name: &'a str,
            day_name: &'a str,
        }

        // The wizard and installer share one palette source, ordered for the gallery, not by ID.
        let catalog: [Preset<'_>; PRESETS] = serde_json::from_str(CATALOG)?;
        let landscape = self.base >= LANDSCAPE;
        if self.pixels.is_some()
            || self.poster != landscape
            || self.fill != landscape
            || self.blur
            || self.compact
            || !catalog.iter().any(|p| {
                p.id == self.base
                    && p.dark == self.dark
                    && p.night == self.night
                    && p.light == self.light
                    && p.day == self.day
                    && p.night_name == self.night_name
                    && p.day_name == self.day_name
            })
        {
            return Err("Create a named theme to customize a preset.".into());
        }
        Ok(())
    }

    fn encode(self, token: u32) -> Result<ThemeFile> {
        if usize::from(self.base) >= PRESETS {
            return Err("Choose a valid base theme.".into());
        }
        if self.name.len() > 31
            || self.name.trim() != self.name
            || self.name.contains(char::is_control)
        {
            return Err(
                "Theme names must fit in 31 UTF-8 bytes without control characters.".into(),
            );
        }
        for label in [&self.night_name, &self.day_name] {
            if label.is_empty()
                || label.len() > 15
                || label.trim() != label
                || !label.is_ascii()
                || label.contains(char::is_control)
                || label.contains('#')
                || (label.len() == 6 && label.bytes().all(|c| c.is_ascii_hexdigit()))
            {
                return Err("Use a color name of 1–15 printable ASCII characters.".into());
            }
        }
        let scenery = self.base >= LANDSCAPE || self.pixels.is_some();
        if (scenery && self.blur) || (!scenery && self.player_light != self.menu_light) {
            return Err("Invalid background or mode for this theme.".into());
        }
        let colors = [
            rgb565(&self.dark)?,
            rgb565(&self.night)?,
            rgb565(&self.light)?,
            rgb565(&self.day)?,
        ];
        if self.name.is_empty() {
            self.validate_preset()?;
        } else if !readable(colors[0], colors[1], false) || !readable(colors[2], colors[3], true) {
            return Err("Theme colors need at least 4.5:1 contrast in both modes.".into());
        }

        let flags = u8::from(self.player_light)
            | (u8::from(self.menu_light) << 1)
            | (u8::from(self.poster) << 2)
            | (u8::from(self.blur) << 3)
            | (u8::from(self.fill) << 4)
            | (u8::from(self.compact) << 5)
            | (u8::from(self.pixels.is_some()) << 6);
        let mut data = self.pixels.unwrap_or_else(|| vec![0; HEADER]);
        data[..4].copy_from_slice(b"RNT1");
        data[8..12].copy_from_slice(&token.max(1).to_le_bytes());
        data[12] = self.base;
        data[13] = flags;
        for (slot, color) in data[16..24].chunks_exact_mut(2).zip(colors) {
            slot.copy_from_slice(&color.to_le_bytes());
        }
        for (offset, text) in [(24, self.name), (56, self.night_name), (72, self.day_name)] {
            data[offset..offset + text.len()].copy_from_slice(text.as_bytes());
        }
        let checksum = crc32fast::hash(&data[8..]);
        data[4..8].copy_from_slice(&checksum.to_le_bytes());
        Ok(ThemeFile(data))
    }
}

pub(crate) struct ThemeFile(Vec<u8>);

impl ThemeFile {
    pub(crate) fn bytes(&self) -> &[u8] {
        &self.0
    }
}

pub(super) fn prepare(selection: Option<Selection>, recovery: bool) -> Result<Option<ThemeFile>> {
    selection.filter(|_| !recovery).map(encode).transpose()
}

pub(crate) fn encode(selection: Selection) -> Result<ThemeFile> {
    // The player remembers the last token. A later install must reapply even the same selection.
    let now = SystemTime::now().duration_since(UNIX_EPOCH)?.as_nanos();
    selection.encode(crc32fast::hash(&now.to_le_bytes()))
}

#[cfg(test)]
mod tests;
