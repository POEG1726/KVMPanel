use crate::atomic_write;
use serde::{Deserialize, Serialize};
use std::{
    fs::File,
    io::{self, Read},
    path::Path,
    process::{Command, Stdio},
};

const IMAGE: &str = "stc8.bin";
const VERSION: &str = "stc8.version";
// STC boot image layout defined by software/firmware/stc8/protocol.h.
const IMAGE_END: usize = 0x1f00;
const IMAGE_SIZE: usize = IMAGE_END + 6;
const SYSTEM_FIRMWARE: &str = "/usr/share/kvmpanel";
const SYSTEM_REPORT: &str = "stc-system-update.json";

#[derive(Clone, Copy, Debug, PartialEq, Eq)]
struct Bundle {
    version: u16,
    firmware_available: bool,
}

#[derive(Clone, Copy, Debug, PartialEq, Eq, Serialize, Deserialize)]
#[serde(rename_all = "snake_case")]
enum State {
    Current,
    Outdated,
    DeviceNewer,
    ReadFailed,
    NoBundledFirmware,
    InvalidBundle,
}

#[derive(Debug, PartialEq, Eq, Serialize, Deserialize)]
pub(super) struct Report {
    state: State,
    #[serde(skip_serializing_if = "Option::is_none")]
    expected: Option<String>,
    #[serde(skip_serializing_if = "Option::is_none")]
    device: Option<String>,
    #[serde(skip_serializing_if = "Option::is_none")]
    firmware_available: Option<bool>,
}

impl Report {
    fn new(state: State, bundle: Option<Bundle>, device: Option<u16>) -> Self {
        Self {
            state,
            expected: bundle.map(|bundle| format!("{:04x}", bundle.version)),
            device: device.map(|version| format!("{version:04x}")),
            firmware_available: bundle.map(|bundle| bundle.firmware_available),
        }
    }
}

fn read_entry(path: &Path, limit: usize) -> io::Result<Option<Vec<u8>>> {
    let file = match File::open(path) {
        Ok(file) => file,
        Err(err) if err.kind() == io::ErrorKind::NotFound => return Ok(None),
        Err(err) => return Err(err),
    };
    let mut bytes = Vec::new();
    file.take((limit + 1) as u64).read_to_end(&mut bytes)?;
    if bytes.len() > limit {
        return Err(io::Error::new(
            io::ErrorKind::InvalidData,
            "oversize STC8 bundle entry",
        ));
    }
    Ok(Some(bytes))
}

fn parse_version(text: &str) -> Option<u16> {
    if text.len() != 4 || !text.bytes().all(|byte| byte.is_ascii_hexdigit()) {
        return None;
    }
    u16::from_str_radix(text, 16).ok()
}

fn bundle_version(dir: &Path) -> io::Result<Option<Bundle>> {
    let image = read_entry(&dir.join(IMAGE), IMAGE_SIZE)?;
    let version = read_entry(&dir.join(VERSION), 6)?;
    let Some(version) = version else {
        return if image.is_none() {
            Ok(None)
        } else {
            Err(io::Error::new(
                io::ErrorKind::InvalidData,
                "STC8 image has no version metadata",
            ))
        };
    };
    let version = std::str::from_utf8(&version)
        .ok()
        .and_then(|text| parse_version(text.trim()))
        .ok_or_else(|| {
            io::Error::new(io::ErrorKind::InvalidData, "invalid STC8 version metadata")
        })?;
    if let Some(image) = &image {
        let [low, high] = version.to_le_bytes();
        if image.len() != IMAGE_SIZE
            || image[0] != 0x02
            || image[IMAGE_END..] != [b'K', b'V', b'S', b'8', low, high]
        {
            return Err(io::Error::new(
                io::ErrorKind::InvalidData,
                "STC8 image and version metadata do not match",
            ));
        }
    }
    Ok(Some(Bundle {
        version,
        firmware_available: image.is_some(),
    }))
}

fn device_version() -> io::Result<u16> {
    // The existing helper owns the UART2 lock and uses bounded, CRC-checked requests.
    let output = Command::new("/usr/sbin/kvmpanel-stc-power")
        .arg("status")
        .stdin(Stdio::null())
        .output()?;
    if !output.status.success() {
        return Err(io::Error::other(format!(
            "{}: {}",
            output.status,
            String::from_utf8_lossy(&output.stderr).trim()
        )));
    }
    let output = std::str::from_utf8(&output.stdout).map_err(io::Error::other)?;
    let mut words = output.split_ascii_whitespace();
    if let (Some("STC8"), Some(version)) = (words.next(), words.next()) {
        if let Some(version) = parse_version(version) {
            return Ok(version);
        }
    }
    Err(io::Error::other("unexpected STC8 status reply"))
}

fn compare(bundle: Bundle, device: u16) -> Report {
    use std::cmp::Ordering;
    let state = match device.cmp(&bundle.version) {
        Ordering::Equal => State::Current,
        Ordering::Less => State::Outdated,
        Ordering::Greater => State::DeviceNewer,
    };
    Report::new(state, Some(bundle), Some(device))
}

pub(super) fn check() -> Report {
    let bundle = match bundle_version(Path::new(SYSTEM_FIRMWARE)) {
        Ok(Some(bundle)) => bundle,
        Ok(None) => return Report::new(State::NoBundledFirmware, None, None),
        Err(err) => {
            eprintln!("STC8 firmware package: {err}");
            return Report::new(State::InvalidBundle, None, None);
        }
    };
    match device_version() {
        Ok(device) => compare(bundle, device),
        Err(err) => {
            eprintln!("STC8 version read: {err}");
            Report::new(State::ReadFailed, Some(bundle), None)
        }
    }
}

pub fn check_system_stc(data: &Path) -> io::Result<()> {
    let report = check();
    let report = serde_json::to_vec(&report)?;
    atomic_write(&data.join(SYSTEM_REPORT), &report)?;
    println!("{}", String::from_utf8_lossy(&report));
    Ok(())
}

pub(super) fn system_report(data: &Path) -> io::Result<Option<Report>> {
    let report = match std::fs::read(data.join(SYSTEM_REPORT)) {
        Ok(bytes) => Some(serde_json::from_slice(&bytes)?),
        Err(err) if err.kind() == io::ErrorKind::NotFound => None,
        Err(err) => return Err(err),
    };
    Ok(report)
}

#[cfg(test)]
mod tests {
    use super::*;
    use std::fs;

    #[test]
    fn allows_legacy_and_version_only_and_validates_any_firmware_image() {
        let dir = tempfile::tempdir().unwrap();
        assert_eq!(bundle_version(dir.path()).unwrap(), None);
        fs::write(dir.path().join(VERSION), "0103\n").unwrap();
        let expected = Bundle {
            version: 0x0103,
            firmware_available: false,
        };
        assert_eq!(bundle_version(dir.path()).unwrap(), Some(expected));
        let mut image = vec![0; IMAGE_SIZE];
        image[0] = 0x02;
        image[IMAGE_END..].copy_from_slice(b"KVS8\x03\x01");
        fs::write(dir.path().join(IMAGE), image).unwrap();
        assert_eq!(
            bundle_version(dir.path()).unwrap(),
            Some(Bundle {
                firmware_available: true,
                ..expected
            })
        );
        fs::write(dir.path().join(VERSION), "0104\n").unwrap();
        assert!(bundle_version(dir.path()).is_err());
        fs::remove_file(dir.path().join(VERSION)).unwrap();
        assert!(bundle_version(dir.path()).is_err());
    }

    #[test]
    fn compares_raw_major_minor_and_keeps_versions_in_api_format() {
        let bundle = Bundle {
            version: 0x0103,
            firmware_available: false,
        };
        assert_eq!(compare(bundle, 0x0103).state, State::Current);
        assert_eq!(compare(bundle, 0x0102).state, State::Outdated);
        let report = compare(bundle, 0x0200);
        assert_eq!(
            serde_json::to_value(report).unwrap(),
            serde_json::json!({
                "state": "device_newer", "expected": "0103", "device": "0200", "firmware_available": false
            })
        );
    }
}
