use super::{word, Result};

pub(crate) struct Package {
    pub id: String,
    pub name: String,
    pub version: String,
    pub requires: Vec<String>,
    pub minimum: u32,
    pub library: bool,
    pub target: u32,
    /// The header's SDK API, at or above `minimum`.
    pub sdk: u32,
}

pub(super) fn valid_id(id: &str) -> bool {
    id.len() <= 32
        && id.as_bytes().first().is_some_and(u8::is_ascii_lowercase)
        && id
            .bytes()
            .all(|b| b.is_ascii_lowercase() || b.is_ascii_digit() || matches!(b, b'-' | b'_'))
}

pub(crate) fn parse(bytes: &[u8]) -> Result<Package> {
    let bad = "Invalid RVX package";
    let w = |offset| word(bytes, offset).ok_or(bad);
    let len = w(16)? as usize;
    let entries = w(20)? as usize;
    if bytes.len() > super::MAX_PACKAGE
        || w(0)? != 0x30585652
        || w(4)? != 1
        || !(56..=1024).contains(&len)
        || !(1..=4096).contains(&entries)
        || bytes.len() < 28 + len.next_multiple_of(4) + entries * 20
    {
        return Err(bad.into());
    }
    let m = &bytes[28..28 + len];
    let short = |i| u16::from_le_bytes([m[i], m[i + 1]]) as usize;
    let minimum = word(m, 8).unwrap();
    let modules = word(m, 16).unwrap() as usize;
    let sites = word(m, 20).unwrap() as usize;
    // Listed libraries, then how many of them are optional; those come last.
    let (listed, optional) = (short(52), short(54));
    let sdk = w(8)?;
    let (libraries, category, has_repository) = match word(m, 4) {
        Some(4) if sdk < 0x20005 => (44, 46, false),
        Some(5) => (46, 48, true),
        _ => return Err(bad.into()),
    };
    if word(m, 0) != Some(0x464d5652)
        || !(1..=15).contains(&modules)
        || modules > entries
        || sites > 8
        || listed > 4
        || optional > listed
        || minimum >> 16 != sdk >> 16
        || minimum > sdk
    {
        return Err(bad.into());
    }
    let strings = m.get(56 + sites * 12 + modules * 8..).ok_or(bad)?;
    if Some(strings.len() as u32) != word(m, 24) || strings.last() != Some(&0) {
        return Err(bad.into());
    }
    let string = |offset| -> Result<&str> {
        let rest: &[u8] = strings.get(offset..).ok_or(bad)?;
        let end = rest.iter().position(|b| *b == 0).ok_or(bad)?;
        std::str::from_utf8(&rest[..end]).map_err(|_| bad.into())
    };
    let id = string(short(28))?;
    if !valid_id(id) {
        return Err(bad.into());
    }
    if matches!(
        id,
        "codec"
            | "dsp"
            | "album-artists"
            | "clicker-modes"
            | "equalizer"
            | "eu-volume-limit"
            | "file-info"
            | "flac"
            | "library-sorting"
            | "ogg"
            | "playback-log"
            | "playback-queue"
            | "usb-debug"
            | "renewos"
            | "appearance"
            | "core"
            | "reprise"
            | "rv"
    ) {
        return Err(format!(
            "{id} is built into RenewOS, not an optional extension."
        ));
    }
    if has_repository
        && string(short(40))?
            .strip_prefix("https://")
            .is_none_or(str::is_empty)
    {
        return Err(bad.into());
    }
    let mut requires = Vec::new();
    let mut offset = short(libraries);
    for index in 0..listed {
        let dep = string(offset)?;
        if !valid_id(dep) {
            return Err(bad.into());
        }
        offset += dep.len() + 1;
        // Both the installer and the UI resolve this list against optional
        // files. Firmware exports are already present before discovery.
        if index < listed - optional && !matches!(dep, "codec" | "dsp" | "reprise") {
            requires.push(dep.to_owned());
        }
    }
    let hash = bytes[28..].iter().fold(2166136261u32, |h, b| {
        (h ^ u32::from(*b)).wrapping_mul(16777619)
    });
    if hash != w(24)? {
        return Err("RVX checksum mismatch".into());
    }
    Ok(Package {
        id: id.to_owned(),
        name: string(short(30))?.to_owned(),
        version: string(short(34))?.to_owned(),
        requires,
        minimum,
        // Manifest flags bit 2; an SDK before API 2.6 packed a library as category 5.
        library: short(category) == 5 || (has_repository && word(m, 12).unwrap() & 4 != 0),
        target: w(12)?,
        sdk,
    })
}
