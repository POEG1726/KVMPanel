// Host-side check for the FunctionFS passthrough smoke: find the first
// vendor-class (0xFF) interface with a bulk IN and a bulk OUT endpoint,
// write a pattern of --size bytes and expect the same bytes back.
// --device limits the search to one VID:PID (in hex), so the imported
// remote device on vhci_hcd is not mistaken for the gadget.
// Reads ask for exactly the bytes still missing: the relay forwards
// packets, not transfers, and a full last packet carries no terminator.
//
// Usage: usb_bulk_echo [--size 512] [--device 1d6b:0104]

use std::time::Duration;

fn main() {
    let mut size = 512usize;
    let mut device = None;
    let mut args = std::env::args().skip(1);
    while let Some(a) = args.next() {
        match (a.as_str(), args.next()) {
            ("--size", Some(v)) => size = v.parse().unwrap_or_else(|_| usage()),
            ("--device", Some(v)) => device = Some(parse_device(&v).unwrap_or_else(|| usage())),
            _ => usage(),
        }
    }
    match run(size, device) {
        Ok(()) => println!("echoed {size} bytes"),
        Err(e) => {
            eprintln!("usb_bulk_echo: {e}");
            std::process::exit(1);
        }
    }
}

fn usage() -> ! {
    eprintln!("usage: usb_bulk_echo [--size <bytes>] [--device <vid>:<pid>]");
    std::process::exit(2);
}

fn parse_device(s: &str) -> Option<(u16, u16)> {
    let (vid, pid) = s.split_once(':')?;
    Some((
        u16::from_str_radix(vid, 16).ok()?,
        u16::from_str_radix(pid, 16).ok()?,
    ))
}

fn run(size: usize, device: Option<(u16, u16)>) -> Result<(), String> {
    let timeout = Duration::from_secs(5);
    for dev in rusb::devices().map_err(|e| e.to_string())?.iter() {
        if let Some(want) = device {
            let Ok(d) = dev.device_descriptor() else {
                continue;
            };
            if (d.vendor_id(), d.product_id()) != want {
                continue;
            }
        }
        let Ok(cfg) = dev.active_config_descriptor() else {
            continue;
        };
        for iface in cfg.interfaces() {
            for alt in iface.descriptors() {
                if alt.class_code() != 0xFF {
                    continue;
                }
                let bulk = |dir| {
                    alt.endpoint_descriptors()
                        .find(|e| {
                            e.transfer_type() == rusb::TransferType::Bulk && e.direction() == dir
                        })
                        .map(|e| e.address())
                };
                let (Some(ep_in), Some(ep_out)) =
                    (bulk(rusb::Direction::In), bulk(rusb::Direction::Out))
                else {
                    continue;
                };
                let h = dev.open().map_err(|e| format!("open: {e}"))?;
                let _ = h.set_auto_detach_kernel_driver(true);
                h.claim_interface(alt.interface_number())
                    .map_err(|e| format!("claim: {e}"))?;
                let sent: Vec<u8> = (0..size).map(|i| (i * 7 + 3) as u8).collect();
                let n = h
                    .write_bulk(ep_out, &sent, timeout)
                    .map_err(|e| format!("write: {e}"))?;
                if n != size {
                    return Err(format!("wrote {n} of {size} bytes"));
                }
                let mut got = Vec::new();
                let mut buf = vec![0u8; size];
                while got.len() < size {
                    let n = h
                        .read_bulk(ep_in, &mut buf[..size - got.len()], timeout)
                        .map_err(|e| format!("read after {} bytes: {e}", got.len()))?;
                    got.extend_from_slice(&buf[..n]);
                }
                return if got == sent {
                    Ok(())
                } else {
                    Err(format!("read {} bytes that differ", got.len()))
                };
            }
        }
    }
    Err("no vendor bulk interface found".into())
}
