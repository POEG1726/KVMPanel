// Minimal USB/IP server for the QEMU host simulation: exports devices that
// are already bound to the kernel's usbip-host driver, like usbipd from the
// kernel's tools/usb/usbip, without its libudev dependency.
//
// Bind a device first (the init script does this):
//   echo "add 1-1" > /sys/bus/usb/drivers/usbip-host/match_busid
//   echo 1-1 > /sys/bus/usb/devices/1-1/driver/unbind
//   echo 1-1 > /sys/bus/usb/drivers/usbip-host/bind
// With the busid in match_busid, usbip-host takes the device again by itself
// after a disconnect, so a re-enumerated gadget can be imported again.
//
// Usage: usbip_export [--listen 0.0.0.0:3240]

use kvmd::usbip::{devlist_reply, import_reply, ExportedDevice};
use std::fs;
use std::io::{self, BufReader, Read, Write};
use std::net::{TcpListener, TcpStream};
use std::os::fd::AsRawFd;
use std::path::Path;

const OP_REQ_DEVLIST: u16 = 0x8005;
const OP_REQ_IMPORT: u16 = 0x8003;
const STUB: &str = "/sys/bus/usb/drivers/usbip-host";
/// Interface class, subclass and protocol.
type Class = (u8, u8, u8);
/// usbip_status of a bound device that no client has imported.
const SDEV_ST_AVAILABLE: u32 = 1;

fn main() {
    let mut listen = "0.0.0.0:3240".to_string();
    let mut args = std::env::args().skip(1);
    while let Some(a) = args.next() {
        match (a.as_str(), args.next()) {
            ("--listen", Some(v)) => listen = v,
            _ => {
                eprintln!("usage: usbip_export [--listen <addr:port>]");
                std::process::exit(2);
            }
        }
    }
    let listener = TcpListener::bind(&listen).unwrap_or_else(|e| panic!("bind {listen}: {e}"));
    eprintln!("usbip_export: listening on {listen}");
    for conn in listener.incoming() {
        match conn {
            Ok(c) => {
                let peer = c.peer_addr().map(|a| a.to_string()).unwrap_or_default();
                if let Err(e) = serve(c) {
                    eprintln!("usbip_export: {peer}: {e}");
                }
            }
            Err(e) => eprintln!("usbip_export: accept: {e}"),
        }
    }
}

/// One connection: answer DEVLIST requests until an IMPORT hands the socket
/// to the kernel or the client hangs up.
fn serve(w: TcpStream) -> io::Result<()> {
    let mut r = BufReader::new(w.try_clone()?);
    let mut w = w;
    loop {
        let mut hdr = [0u8; 8];
        match r.read_exact(&mut hdr) {
            Err(e) if e.kind() == io::ErrorKind::UnexpectedEof => return Ok(()),
            other => other?,
        }
        match u16::from_be_bytes([hdr[2], hdr[3]]) {
            OP_REQ_DEVLIST => {
                let devs: Vec<_> = exported()
                    .into_iter()
                    .filter(|(_, status)| *status == SDEV_ST_AVAILABLE)
                    .map(|(d, _)| d)
                    .collect();
                w.write_all(&devlist_reply(&devs)?)?;
            }
            OP_REQ_IMPORT => {
                let mut field = [0u8; 32];
                r.read_exact(&mut field)?;
                let n = field.iter().position(|&b| b == 0).unwrap_or(field.len());
                let busid = String::from_utf8_lossy(&field[..n]).into_owned();
                let dev = exported()
                    .into_iter()
                    .find(|(d, status)| d.busid == busid && *status == SDEV_ST_AVAILABLE)
                    .map(|(d, _)| d);
                let Some(dev) = dev else {
                    eprintln!("usbip_export: import {busid}: not available");
                    w.write_all(&import_reply(None))?;
                    continue;
                };
                // As usbipd does: hand the socket to usbip-host, then reply.
                let sockfd = Path::new(STUB).join(&busid).join("usbip_sockfd");
                if let Err(e) = fs::write(&sockfd, format!("{}\n", w.as_raw_fd())) {
                    eprintln!("usbip_export: import {busid}: {e}");
                    w.write_all(&import_reply(None))?;
                    continue;
                }
                w.write_all(&import_reply(Some(&dev)))?;
                eprintln!("usbip_export: exported {busid}");
                // The kernel holds its own reference to the socket now.
                return Ok(());
            }
            code => {
                return Err(io::Error::new(
                    io::ErrorKind::InvalidData,
                    format!("unknown op code {code:#06x}"),
                ))
            }
        }
    }
}

/// Devices bound to usbip-host, with their usbip_status.
fn exported() -> Vec<(ExportedDevice, u32)> {
    let Ok(dir) = fs::read_dir(STUB) else {
        return Vec::new();
    };
    let mut out = Vec::new();
    for e in dir.flatten() {
        let busid = e.file_name().to_string_lossy().into_owned();
        // Entries other than device links: bind, unbind, match_busid, module…
        if !busid.contains('-') || busid.contains(':') {
            continue;
        }
        let dev = Path::new("/sys/bus/usb/devices").join(&busid);
        match device(&dev, &busid) {
            Some(d) => out.push((d, num(&dev.join("usbip_status"), 10).unwrap_or(0))),
            None => eprintln!("usbip_export: cannot read {}", dev.display()),
        }
    }
    out.sort_by(|a, b| a.0.busid.cmp(&b.0.busid));
    out
}

fn text(p: &Path) -> Option<String> {
    fs::read_to_string(p).ok().map(|s| s.trim().to_string())
}

fn num(p: &Path, radix: u32) -> Option<u32> {
    u32::from_str_radix(&text(p)?, radix).ok()
}

/// usbip speed codes (enum usb_device_speed) from the sysfs speed in Mbit/s.
fn speed(mbps: &str) -> u32 {
    match mbps {
        "1.5" => 1,
        "12" => 2,
        "480" => 3,
        "5000" => 5,
        "10000" | "20000" => 6,
        _ => 0,
    }
}

/// The first configuration from the raw `descriptors` file (device descriptor
/// followed by the configuration descriptors): its value and the class
/// triples of its alt-0 interfaces. Binding usbip-host unconfigures the
/// device, so the interface attributes are gone from sysfs by then.
fn first_config(raw: &[u8]) -> Option<(u8, Vec<Class>)> {
    let mut rest = raw.get(raw.first().copied()? as usize..)?;
    let value = *rest.get(5)?;
    let total = u16::from_le_bytes([*rest.get(2)?, *rest.get(3)?]) as usize;
    rest = rest.get(..total.min(rest.len()))?;
    let mut interfaces = Vec::new();
    while rest.len() >= 2 && rest[0] >= 2 {
        let d = rest.get(..rest[0] as usize)?;
        if d[1] == 4 && d.len() >= 9 && d[3] == 0 {
            interfaces.push((d[5], d[6], d[7]));
        }
        rest = &rest[d.len()..];
    }
    Some((value, interfaces))
}

fn device(dev: &Path, busid: &str) -> Option<ExportedDevice> {
    let attr = |name: &str| dev.join(name);
    let (configuration_value, interfaces) = fs::read(attr("descriptors"))
        .ok()
        .and_then(|raw| first_config(&raw))
        .unwrap_or_default();
    let num_interfaces = interfaces.len() as u8;
    Some(ExportedDevice {
        path: fs::canonicalize(dev).ok()?.to_string_lossy().into_owned(),
        busid: busid.to_string(),
        busnum: num(&attr("busnum"), 10)?,
        devnum: num(&attr("devnum"), 10)?,
        speed: speed(&text(&attr("speed"))?),
        id_vendor: num(&attr("idVendor"), 16)? as u16,
        id_product: num(&attr("idProduct"), 16)? as u16,
        bcd_device: num(&attr("bcdDevice"), 16)? as u16,
        class: num(&attr("bDeviceClass"), 16)? as u8,
        subclass: num(&attr("bDeviceSubClass"), 16)? as u8,
        protocol: num(&attr("bDeviceProtocol"), 16)? as u8,
        configuration_value,
        num_configurations: num(&attr("bNumConfigurations"), 10)? as u8,
        num_interfaces,
        interfaces,
    })
}
