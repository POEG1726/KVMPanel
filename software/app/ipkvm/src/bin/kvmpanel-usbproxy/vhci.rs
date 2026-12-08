//! vhci_hcd sysfs: pick a port, attach an imported socket, authorize interfaces.
use std::{
    fs, io,
    path::{Path, PathBuf},
};

pub const VHCI: &str = "/sys/devices/platform/vhci_hcd.0";
const USB_DEVICES: &str = "/sys/bus/usb/devices";
/// Linux `enum usbip_device_status`.
const VDEV_ST_NULL: u32 = 4;
const VDEV_ST_USED: u32 = 6;

#[derive(Debug, PartialEq)]
pub struct Port {
    pub superspeed: bool,
    pub port: u32,
    pub status: u32,
    pub local_busid: Option<String>,
}

/// Parse `vhci_hcd.0/status` (see `port_show_vhci` in vhci_sysfs.c).
pub fn parse_status(text: &str) -> Vec<Port> {
    text.lines()
        .filter_map(|line| {
            let f: Vec<&str> = line.split_whitespace().collect();
            let superspeed = match *f.first()? {
                "hs" => false,
                "ss" => true,
                _ => return None,
            };
            let port = f.get(1)?.parse().ok()?;
            let status = f.get(2)?.parse().ok()?;
            let local_busid = (status == VDEV_ST_USED)
                .then(|| f.get(6).map(|s| s.to_string()))
                .flatten();
            Some(Port {
                superspeed,
                port,
                status,
                local_busid,
            })
        })
        .collect()
}

/// Low, full and high speed devices go to the high-speed root hub.
pub fn free_port(text: &str, superspeed: bool) -> Option<u32> {
    parse_status(text)
        .into_iter()
        .find(|p| p.superspeed == superspeed && p.status == VDEV_ST_NULL)
        .map(|p| p.port)
}

pub fn local_busid(text: &str, port: u32) -> Option<String> {
    parse_status(text)
        .into_iter()
        .find(|p| p.port == port)
        .and_then(|p| p.local_busid)
}

pub fn status() -> io::Result<String> {
    fs::read_to_string(Path::new(VHCI).join("status"))
}

/// `speed` is the remote `enum usb_device_speed`; devid is `busnum << 16 | devnum`.
pub fn attach(port: u32, sockfd: i32, devid: u32, speed: u32) -> io::Result<()> {
    fs::write(
        Path::new(VHCI).join("attach"),
        format!("{port} {sockfd} {devid} {speed}"),
    )
}

pub fn detach(port: u32) -> io::Result<()> {
    fs::write(Path::new(VHCI).join("detach"), port.to_string())
}

/// Root hubs (`usbN`) that belong to vhci_hcd.0.
pub fn root_hubs() -> io::Result<Vec<PathBuf>> {
    let mut hubs = Vec::new();
    for entry in fs::read_dir(USB_DEVICES)? {
        let path = entry?.path();
        let name = path.file_name().unwrap_or_default().to_string_lossy();
        if name.starts_with("usb")
            && fs::canonicalize(&path)?
                .to_string_lossy()
                .contains("/vhci_hcd.0/")
        {
            hubs.push(path);
        }
    }
    Ok(hubs)
}

/// Keep host drivers off every interface until we authorize the selected ones.
pub fn deny_interfaces_by_default() -> io::Result<()> {
    for hub in root_hubs()? {
        fs::write(hub.join("interface_authorized_default"), "0")?;
    }
    Ok(())
}

pub fn authorize_interface(busid: &str, config: u8, number: u8) -> io::Result<()> {
    fs::write(
        Path::new(USB_DEVICES)
            .join(format!("{busid}:{config}.{number}"))
            .join("authorized"),
        "1",
    )
}

pub fn device_dir(busid: &str) -> PathBuf {
    Path::new(USB_DEVICES).join(busid)
}

#[cfg(test)]
mod tests {
    use super::*;

    const STATUS: &str = "hub port sta spd dev      sockfd local_busid
hs  0000 006 002 00010002 000003 3-1
hs  0001 004 000 00000000 000000 0-0
hs  0002 004 000 00000000 000000 0-0
ss  0008 004 000 00000000 000000 0-0
";

    #[test]
    fn free_port_picks_hs_hub_null_slot() {
        assert_eq!(free_port(STATUS, false), Some(1));
        assert_eq!(free_port(STATUS, true), Some(8));
        let full = "hs  0000 006 002 00010002 000003 3-1\n";
        assert_eq!(free_port(full, false), None);
    }

    #[test]
    fn local_busid_for_port() {
        assert_eq!(local_busid(STATUS, 0).as_deref(), Some("3-1"));
        assert_eq!(local_busid(STATUS, 1), None);
        assert_eq!(local_busid(STATUS, 9), None);
    }

    #[test]
    fn header_and_garbage_lines_are_ignored() {
        let ports = parse_status("hub port sta\nxx 1 2\n\nhs  0003 004 000 00000000 000000 0-0\n");
        assert_eq!(
            ports,
            vec![Port {
                superspeed: false,
                port: 3,
                status: 4,
                local_busid: None
            }]
        );
    }
}
