// Host-side check for the FunctionFS passthrough smoke: find the first
// vendor-class (0xFF) interface with a bulk IN and a bulk OUT endpoint,
// write a pattern of --size bytes and expect the same bytes back.
//
// Usage: usb_bulk_echo [--size 512]

use std::time::Duration;

fn main() {
    let mut size = 512usize;
    let mut args = std::env::args().skip(1);
    while let Some(a) = args.next() {
        match (a.as_str(), args.next()) {
            ("--size", Some(v)) => size = v.parse().unwrap_or_else(|_| usage()),
            _ => usage(),
        }
    }
    match run(size) {
        Ok(()) => println!("echoed {size} bytes"),
        Err(e) => {
            eprintln!("usb_bulk_echo: {e}");
            std::process::exit(1);
        }
    }
}

fn usage() -> ! {
    eprintln!("usage: usb_bulk_echo [--size <bytes>]");
    std::process::exit(2);
}

fn run(size: usize) -> Result<(), String> {
    let timeout = Duration::from_secs(5);
    for dev in rusb::devices().map_err(|e| e.to_string())?.iter() {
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
                let mut buf = vec![0u8; size.max(1) + 512];
                while got.len() < size {
                    let n = h
                        .read_bulk(ep_in, &mut buf, timeout)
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
