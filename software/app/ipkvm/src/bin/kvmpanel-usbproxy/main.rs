//! Relays a USB/IP-imported device into the USB0 gadget. See the passthrough design.
fn main() {
    let _ = rusb::version();
    std::process::exit(2);
}
