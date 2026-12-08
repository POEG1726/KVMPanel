//! Relays a USB/IP-imported device into the USB0 gadget. See the passthrough design.
#![allow(dead_code)] // Filled in by the remaining passthrough tasks.
mod vhci;

fn main() {
    let _ = rusb::version();
    std::process::exit(2);
}
