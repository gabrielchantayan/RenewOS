use super::{word, DeviceInfo};
use semver::Version;

const CAPABILITIES: &[u8] = b"RenewOSRVX1\0";

fn locate(bytes: &[u8], needle: &[u8]) -> Option<usize> {
    bytes.windows(needle.len()).position(|s| s == needle)
}

pub(crate) fn capabilities(payload: &[u8]) -> Option<(u32, u32)> {
    let pos = locate(payload, CAPABILITIES)?;
    let record = payload.get(pos + CAPABILITIES.len()..)?;
    Some((word(record, 0)?, word(record, 4)?))
}

fn firmware_version(field: &[u8]) -> Option<&str> {
    let bytes = field.strip_prefix(b"RenewOS ")?;
    let text = std::str::from_utf8(bytes).ok()?;
    if text == "Development" {
        return Some(text);
    }
    // RenewOS VERSION.HOTFIX tags use a zero patch in the bundle, not on the iPod.
    let release = if text.matches('.').count() == 1
        && text.bytes().all(|c| c.is_ascii_digit() || c == b'.')
    {
        Version::parse(&format!("{text}.0"))
    } else {
        Version::parse(text)
    };
    release.ok().map(|_| text)
}

pub(super) fn identify(payload: &[u8], model: String) -> Option<DeviceInfo> {
    let fields = payload.split(|b| *b == 0);
    let version = fields.clone().find_map(firmware_version)?;
    let revision = fields
        .filter_map(|s| s.strip_prefix(b"Build: "))
        .filter_map(|s| std::str::from_utf8(s).ok())
        .find(|s| {
            !s.is_empty()
                && s.len() <= 48
                && s.bytes().all(|b| b.is_ascii_alphanumeric() || b == b'-')
        });
    let (api, id) = capabilities(payload)?;
    Some(DeviceInfo {
        model,
        eject_reboot: locate(payload, super::eject::FIRMWARE_PATH).is_some(),
        firmware_version: version.into(),
        revision: revision.map(str::to_owned),
        api,
        firmware_id: id,
        sdk_floor: super::sdk_floor(api).map(super::api_text),
    })
}
