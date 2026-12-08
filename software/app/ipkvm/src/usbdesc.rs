// USB descriptor parsing, backend classification and gadget-side descriptor
// generation for USB/IP passthrough. Pure computation, no I/O.

use serde::Serialize;
use std::collections::BTreeSet;
use std::io;

// Device speed as reported in USB/IP device lists (1/2/3).
#[derive(Debug, Clone, Copy, PartialEq, Eq, Serialize)]
#[serde(rename_all = "lowercase")]
pub enum Speed {
    Low,
    Full,
    High,
}

pub fn speed_from_usbip(v: u32) -> Option<Speed> {
    match v {
        1 => Some(Speed::Low),
        2 => Some(Speed::Full),
        3 => Some(Speed::High),
        _ => None,
    }
}

#[derive(Debug, Clone, Copy, PartialEq, Eq)]
pub enum Transfer {
    Control,
    Iso,
    Bulk,
    Interrupt,
}

#[derive(Debug, Clone, Copy, PartialEq, Eq)]
pub struct Endpoint {
    pub address: u8,
    pub attributes: u8,
    pub max_packet: u16,
    pub interval: u8,
}
impl Endpoint {
    pub fn is_in(&self) -> bool {
        self.address & 0x80 != 0
    }
    pub fn kind(&self) -> Transfer {
        match self.attributes & 0x03 {
            0 => Transfer::Control,
            1 => Transfer::Iso,
            2 => Transfer::Bulk,
            _ => Transfer::Interrupt,
        }
    }
}

/// One alternate setting. `extra` holds class-specific descriptors that
/// appear between the interface descriptor and the first endpoint.
#[derive(Debug, Clone, PartialEq, Eq)]
pub struct AltSetting {
    pub alt: u8,
    pub class: u8,
    pub subclass: u8,
    pub protocol: u8,
    pub endpoints: Vec<Endpoint>,
    pub extra: Vec<u8>,
}

#[derive(Debug, Clone, PartialEq, Eq)]
pub struct Interface {
    pub number: u8,
    pub alts: Vec<AltSetting>,
}

// Descriptor types, include/uapi/linux/usb/ch9.h.
const DT_CONFIG: u8 = 0x02;
const DT_INTERFACE: u8 = 0x04;
const DT_ENDPOINT: u8 = 0x05;
const DT_IAD: u8 = 0x0B;
// HID/DFU functional descriptor type, accepted by f_fs for those classes.
const DT_CLASS_01: u8 = 0x21;

fn invalid(msg: &str) -> io::Error {
    io::Error::new(io::ErrorKind::InvalidData, msg)
}

/// Parse a complete configuration descriptor. The declared wTotalLength
/// must fit the input; input longer than wTotalLength is truncated to the
/// declared range. Interface association descriptors are ignored.
pub fn parse_config(mut raw: &[u8]) -> io::Result<Vec<Interface>> {
    if raw.len() < 9 {
        return Err(invalid("short configuration header"));
    }
    if raw[0] != 9 || raw[1] != DT_CONFIG {
        return Err(invalid("not a configuration descriptor"));
    }
    let total = u16::from_le_bytes([raw[2], raw[3]]) as usize;
    if total < 9 || total > raw.len() {
        return Err(invalid("wTotalLength does not match the input"));
    }
    raw = &raw[..total];
    let mut out: Vec<Interface> = Vec::new();
    let mut pending: Option<(usize, AltSetting)> = None;
    let mut i = 9;
    while i < raw.len() {
        let len = raw[i] as usize;
        if len < 2 || i + len > raw.len() {
            return Err(invalid("descriptor runs past wTotalLength"));
        }
        let d = &raw[i..i + len];
        match d[1] {
            DT_INTERFACE => {
                if len < 9 {
                    return Err(invalid("short interface descriptor"));
                }
                if let Some((idx, alt)) = pending.take() {
                    out[idx].alts.push(alt);
                }
                let number = d[2];
                let idx = match out.iter().position(|f| f.number == number) {
                    Some(idx) => idx,
                    None => {
                        out.push(Interface {
                            number,
                            alts: Vec::new(),
                        });
                        out.len() - 1
                    }
                };
                pending = Some((
                    idx,
                    AltSetting {
                        alt: d[3],
                        class: d[5],
                        subclass: d[6],
                        protocol: d[7],
                        endpoints: Vec::new(),
                        extra: Vec::new(),
                    },
                ));
            }
            DT_ENDPOINT => {
                if len < 7 {
                    return Err(invalid("short endpoint descriptor"));
                }
                // Endpoint 0 and reserved address bits (6:4) never describe
                // data endpoints; f_fs would reject them at bind time.
                if d[2] & 0x70 != 0 || d[2] & 0x0F == 0 {
                    return Err(invalid("invalid endpoint address"));
                }
                let Some((_, alt)) = pending.as_mut() else {
                    return Err(invalid("endpoint before interface"));
                };
                alt.endpoints.push(Endpoint {
                    address: d[2],
                    attributes: d[3],
                    max_packet: u16::from_le_bytes([d[4], d[5]]),
                    interval: d[6],
                });
            }
            DT_IAD => {}
            // Keep class-specific descriptors only before the endpoints.
            _ => {
                if let Some((_, alt)) = pending.as_mut() {
                    if alt.endpoints.is_empty() {
                        alt.extra.extend_from_slice(d);
                    }
                }
            }
        }
        i += len;
    }
    if let Some((idx, alt)) = pending {
        out[idx].alts.push(alt);
    }
    Ok(out)
}

#[derive(Debug, Clone, Copy, PartialEq, Eq)]
pub enum Backend {
    Hid,
    Ffs,
}

#[derive(Debug, Clone, PartialEq, Eq)]
pub struct Verdict {
    pub backend: Option<Backend>,
    pub reason: Option<&'static str>,
    pub endpoints_in: u8,
    pub endpoints_out: u8,
}

/// f_hid can host a plain HID interface: one interrupt IN and at most one
/// interrupt OUT, all other endpoints absent.
fn hid_backend_ok(alt: &AltSetting) -> bool {
    let n_in = alt
        .endpoints
        .iter()
        .filter(|e| e.kind() == Transfer::Interrupt && e.is_in())
        .count();
    let n_out = alt
        .endpoints
        .iter()
        .filter(|e| e.kind() == Transfer::Interrupt && !e.is_in())
        .count();
    n_in == 1 && n_out <= 1 && alt.endpoints.len() == n_in + n_out
}

/// Decide whether an interface can be passed through and on which backend.
pub fn classify(i: &Interface) -> Verdict {
    let mut ins: BTreeSet<u8> = BTreeSet::new();
    let mut outs: BTreeSet<u8> = BTreeSet::new();
    for a in &i.alts {
        for e in &a.endpoints {
            if e.address & 0x0F == 0 {
                continue;
            }
            if e.is_in() {
                ins.insert(e.address);
            } else {
                outs.insert(e.address);
            }
        }
    }
    let mut v = Verdict {
        backend: None,
        reason: None,
        endpoints_in: ins.len() as u8,
        endpoints_out: outs.len() as u8,
    };
    let all = || i.alts.iter().flat_map(|a| a.endpoints.iter());
    if all().any(|e| e.kind() == Transfer::Iso) {
        v.reason = Some("isochronous");
        return v;
    }
    if i.alts
        .iter()
        .any(|a| a.class == 0x03 && a.subclass == 1 && (a.protocol == 1 || a.protocol == 2))
    {
        v.reason = Some("boot_keyboard_or_mouse");
        return v;
    }
    if let Some(r) = i.alts.iter().find_map(|a| {
        Some(match a.class {
            0x08 => "mass_storage",
            0x0B => "smart_card",
            0x01 | 0x0E => "audio_video",
            0x09 => "hub",
            _ => return None,
        })
    }) {
        v.reason = Some(r);
        return v;
    }
    // f_fs autoconfigures data endpoints only (no control pipe besides ep0).
    if all().any(|e| e.kind() == Transfer::Control) {
        v.reason = Some("control_endpoint");
        return v;
    }
    // wMaxPacketSize bits 12:11 are HS additional-transaction counts.
    if all().any(|e| e.max_packet > 512 || (e.max_packet & 0x1800) != 0) {
        v.reason = Some("packet_too_large");
        return v;
    }
    // f_hid has no alternate settings, and f_fs enables every endpoint
    // regardless of the alt and never reports SET_INTERFACE to user space,
    // so an alt switch could not be relayed to the remote device.
    if i.alts.len() > 1 {
        v.reason = Some("too_many_alt_settings");
        return v;
    }
    if ins.is_empty() && outs.is_empty() {
        v.reason = Some("no_endpoints");
        return v;
    }
    let alt = &i.alts[0];
    // A plain HID interface with a single IN (and optional OUT) interrupt
    // endpoint fits f_hid; everything else goes through FunctionFS.
    if alt.class == 0x03 && alt.alt == 0 && hid_backend_ok(alt) {
        v.backend = Some(Backend::Hid);
    } else if class_descs(alt).all(|d| ffs_accepts_class_desc(alt, d)) {
        v.backend = Some(Backend::Ffs);
    } else {
        // f_fs refuses the whole descriptor set at bind time; dropping the
        // descriptor instead would leave the host driver without it.
        v.reason = Some("class_descriptors");
    }
    v
}

/// Map a device bInterval to the high-speed interrupt encoding, 2^(n-1)
/// microframes. Full- and low-speed bInterval is in milliseconds.
pub fn high_speed_interval(speed: Speed, ep: &Endpoint) -> u8 {
    if speed == Speed::High {
        return ep.interval;
    }
    let microframes = ep.interval as u32 * 8;
    let mut n = 1u32;
    while n < 16 && (1u32 << n) <= microframes {
        n += 1;
    }
    n as u8
}

/// Inverse of `high_speed_interval`: the interval encoding in whole
/// milliseconds, rounded up, within the full-speed range 1..=255.
fn interval_encoding_as_ms(n: u8) -> u8 {
    let n = n.clamp(1, 16) as u32;
    let micros = 125u32 << (n - 1);
    micros.div_ceil(1000).clamp(1, 255) as u8
}

#[derive(Debug, Clone, PartialEq, Eq)]
pub struct HidAttrs {
    pub subclass: u8,
    pub protocol: u8,
    pub report_length: u16,
    pub no_out_endpoint: bool,
    pub interval: u8,
    pub report_desc: Vec<u8>,
}

/// Attribute values for the `f_hid` configfs instance.
pub fn hid_attrs(speed: Speed, i: &Interface, report_desc: Vec<u8>) -> HidAttrs {
    let mut report_length = 0u16;
    let mut interval = 0u8;
    let mut no_out_endpoint = true;
    let mut in_seen = false;
    for a in &i.alts {
        for e in &a.endpoints {
            if e.address & 0x0F == 0 {
                continue;
            }
            report_length = report_length.max(e.max_packet);
            if e.is_in() {
                if !in_seen {
                    in_seen = true;
                    interval = high_speed_interval(speed, e);
                }
            } else {
                no_out_endpoint = false;
            }
        }
    }
    HidAttrs {
        subclass: i.alts.first().map_or(0, |a| a.subclass),
        protocol: i.alts.first().map_or(0, |a| a.protocol),
        report_length,
        no_out_endpoint,
        interval,
        report_desc,
    }
}

// include/uapi/linux/usb/functionfs.h
const FFS_MAGIC_DESCS_V2: u32 = 3;
const FFS_MAGIC_STRINGS: u32 = 2;
const FFS_HAS_FS_DESC: u32 = 1;
const FFS_HAS_HS_DESC: u32 = 2;
// Pass device- and other-recipient class/vendor requests to ep0 as well.
const FFS_ALL_CTRL_RECIP: u32 = 64;

/// Class-specific descriptors stored in `AltSetting::extra`, one slice each.
fn class_descs(alt: &AltSetting) -> impl Iterator<Item = &[u8]> {
    let mut pos = 0;
    std::iter::from_fn(move || {
        let len = *alt.extra.get(pos)? as usize;
        if len < 2 || pos + len > alt.extra.len() {
            return None;
        }
        let d = &alt.extra[pos..pos + len];
        pos += len;
        Some(d)
    })
}

/// Whether f_fs takes this class descriptor (f_fs.c `ffs_do_single_desc`):
/// only the 9-byte type 0x21 functional descriptor of a HID or DFU
/// interface (CCID interfaces are rejected earlier by `classify`).
fn ffs_accepts_class_desc(alt: &AltSetting, d: &[u8]) -> bool {
    let hid = alt.class == 0x03;
    let dfu = alt.class == 0xFE && alt.subclass == 0x01;
    (hid || dfu) && d.len() == 9 && d[1] == DT_CLASS_01
}

/// Class descriptors emitted into the FunctionFS blob. `classify` rejects
/// interfaces with any other kind, so this filter only guards direct callers.
fn ffs_class_extras(alt: &AltSetting) -> Vec<&[u8]> {
    class_descs(alt)
        .filter(|d| ffs_accepts_class_desc(alt, d))
        .collect()
}

/// Legal full-speed bulk/control wMaxPacketSize: the smallest of
/// 8/16/32/64 that is at least `mp` (USB 2.0 §5.8.3, §5.5.3).
fn fs_packet_size(mp: u16) -> u16 {
    [8u16, 16, 32, 64]
        .into_iter()
        .find(|s| *s >= mp)
        .unwrap_or(64)
}

/// wMaxPacketSize and bInterval for one endpoint in one descriptor set,
/// legal for that set's speed (USB 2.0 §5.5.3, §5.8.3, §9.6.6). `hs`
/// selects the high-speed set; `device` is the remote device speed.
fn ffs_ep_sizing(device: Speed, e: &Endpoint, hs: bool) -> (u16, u8) {
    match e.kind() {
        Transfer::Interrupt => {
            if hs {
                // High-speed encoding 1..=16; remote values that are
                // already valid pass through.
                let interval = if device == Speed::High {
                    e.interval.clamp(1, 16)
                } else {
                    high_speed_interval(device, e)
                };
                (e.max_packet.max(1), interval)
            } else {
                // Full-speed interval is in milliseconds, 1..=255.
                let interval = if device == Speed::High {
                    interval_encoding_as_ms(e.interval)
                } else {
                    e.interval.clamp(1, 255)
                };
                (e.max_packet.clamp(1, 64), interval)
            }
        }
        // Control and isochronous endpoints are rejected by classify before
        // generation; bulk sizing is the deterministic fallback.
        _ => {
            if hs {
                // bInterval is unused for bulk IN; for bulk OUT it is the
                // max NAK interval. Keep remote high-speed values; use a
                // 1 microframe NAK interval when converting from full speed.
                let interval = if device == Speed::High {
                    e.interval
                } else if e.is_in() {
                    0
                } else {
                    1
                };
                (512, interval)
            } else {
                (fs_packet_size(e.max_packet), 0)
            }
        }
    }
}

/// FunctionFS v2 descriptor blob (FS and HS) for one interface. Interface
/// numbers are renumbered from 0; endpoint addresses keep their values.
/// Packet sizes and intervals are generated per set speed; accepted HID/DFU
/// class descriptors are emitted verbatim in both sets (ffs_class_extras).
pub fn ffs_descriptors(speed: Speed, i: &Interface) -> Vec<u8> {
    let extras: Vec<Vec<&[u8]>> = i.alts.iter().map(ffs_class_extras).collect();
    let count: u32 = i
        .alts
        .iter()
        .zip(&extras)
        .map(|(a, extra)| 1u32 + extra.len() as u32 + a.endpoints.len() as u32)
        .sum();
    let mut out: Vec<u8> = Vec::new();
    out.extend_from_slice(&FFS_MAGIC_DESCS_V2.to_le_bytes());
    out.extend_from_slice(&0u32.to_le_bytes()); // length, patched below
    out.extend_from_slice(&(FFS_HAS_FS_DESC | FFS_HAS_HS_DESC | FFS_ALL_CTRL_RECIP).to_le_bytes());
    out.extend_from_slice(&count.to_le_bytes()); // fs_count
    out.extend_from_slice(&count.to_le_bytes()); // hs_count
    for hs in [false, true] {
        for (a, extra) in i.alts.iter().zip(&extras) {
            out.extend_from_slice(&[
                9,
                DT_INTERFACE,
                0,
                a.alt,
                a.endpoints.len() as u8,
                a.class,
                a.subclass,
                a.protocol,
                0,
            ]);
            for bytes in extra {
                out.extend_from_slice(bytes);
            }
            for e in &a.endpoints {
                let (max_packet, interval) = ffs_ep_sizing(speed, e, hs);
                out.extend_from_slice(&[
                    7,
                    DT_ENDPOINT,
                    e.address,
                    e.attributes,
                    max_packet as u8,
                    (max_packet >> 8) as u8,
                    interval,
                ]);
            }
        }
    }
    let len = out.len() as u32;
    out[4..8].copy_from_slice(&len.to_le_bytes());
    out
}

/// FunctionFS strings blob with no strings (all descriptor string indexes
/// written by `ffs_descriptors` are 0).
pub fn ffs_strings() -> Vec<u8> {
    let mut out = Vec::new();
    out.extend_from_slice(&FFS_MAGIC_STRINGS.to_le_bytes());
    out.extend_from_slice(&16u32.to_le_bytes()); // length of this blob
    out.extend_from_slice(&0u32.to_le_bytes()); // str_count
    out.extend_from_slice(&0u32.to_le_bytes()); // lang_count
    out
}

#[cfg(test)]
mod tests {
    use super::*;

    // YubiKey 5 NFC standard configuration: OTP keyboard, FIDO HID, CCID.
    // wTotalLength is patched to the real length.
    fn yubikey_config() -> Vec<u8> {
        let mut raw = vec![9, 0x02, 0, 0, 3, 1, 0, 0xC0, 50]; // configuration
                                                              // if0: OTP, boot keyboard 3/1/1, IN 0x81 interrupt 64 B every 10 ms
        raw.extend_from_slice(&[9, 0x04, 0, 0, 1, 3, 1, 1, 0]);
        raw.extend_from_slice(&[9, 0x21, 0x11, 1, 0, 1, 0x22, 0x40, 0]); // HID
        raw.extend_from_slice(&[7, 0x05, 0x81, 3, 0x40, 0, 10]);
        // if1: FIDO 3/0/0, IN 0x84 and OUT 0x04 interrupt 64 B every 1 ms
        raw.extend_from_slice(&[9, 0x04, 1, 0, 2, 3, 0, 0, 0]);
        raw.extend_from_slice(&[9, 0x21, 0x11, 1, 0, 1, 0x22, 0x40, 0]); // HID
        raw.extend_from_slice(&[7, 0x05, 0x84, 3, 0x40, 0, 1]);
        raw.extend_from_slice(&[7, 0x05, 0x04, 3, 0x40, 0, 1]);
        // if2: CCID smart card, bulk IN 0x85 and OUT 0x03, 64 B
        raw.extend_from_slice(&[9, 0x04, 2, 0, 2, 0x0B, 0, 0, 0]);
        raw.extend_from_slice(&[7, 0x05, 0x85, 2, 0x40, 0, 0]);
        raw.extend_from_slice(&[7, 0x05, 0x03, 2, 0x40, 0, 0]);
        let n = raw.len() as u16;
        raw[2] = n as u8;
        raw[3] = (n >> 8) as u8;
        raw
    }

    fn yubikey_ifaces() -> Vec<Interface> {
        parse_config(&yubikey_config()).unwrap()
    }

    fn config_with(interfaces: &[&[u8]]) -> Vec<u8> {
        let mut raw = vec![9, 0x02, 0, 0, interfaces.len() as u8, 1, 0, 0xC0, 50];
        for i in interfaces {
            raw.extend_from_slice(i);
        }
        let n = raw.len() as u16;
        raw[2] = n as u8;
        raw[3] = (n >> 8) as u8;
        raw
    }

    fn single_iface(raw: &[u8]) -> Interface {
        parse_config(raw).unwrap().remove(0)
    }

    /// Interface built from raw interface-plus-endpoint descriptor bytes.
    fn vendor_iface(descs: &[u8]) -> Interface {
        single_iface(&config_with(&[descs]))
    }

    fn le32(b: &[u8]) -> u32 {
        u32::from_le_bytes(b.try_into().unwrap())
    }

    #[test]
    fn yubikey_interfaces_classify() {
        let ifaces = yubikey_ifaces();
        assert_eq!(ifaces.len(), 3);
        assert_eq!(ifaces[0].number, 0);
        assert_eq!(ifaces[1].number, 1);
        assert_eq!(ifaces[2].number, 2);

        let v0 = classify(&ifaces[0]);
        assert_eq!(v0.reason, Some("boot_keyboard_or_mouse"));
        assert!(v0.backend.is_none());

        let v1 = classify(&ifaces[1]);
        assert_eq!(v1.backend, Some(Backend::Hid));
        assert_eq!(v1.reason, None);
        assert_eq!(v1.endpoints_in, 1);
        assert_eq!(v1.endpoints_out, 1);

        let v2 = classify(&ifaces[2]);
        assert_eq!(v2.reason, Some("smart_card"));

        // Parsing keeps endpoint fields and the class descriptor verbatim.
        let fido = &ifaces[1].alts[0];
        assert_eq!(fido.alt, 0);
        assert_eq!((fido.class, fido.subclass, fido.protocol), (3, 0, 0));
        assert_eq!(fido.extra, [9, 0x21, 0x11, 1, 0, 1, 0x22, 0x40, 0]);
        assert_eq!(
            fido.endpoints[0],
            Endpoint {
                address: 0x84,
                attributes: 0x03,
                max_packet: 64,
                interval: 1
            }
        );
        assert_eq!(fido.endpoints[1].address, 0x04);

        // wTotalLength truncates the input; trailing bytes are ignored.
        let mut raw = yubikey_config();
        raw.extend_from_slice(&[0xAA; 4]);
        raw[2] = 34;
        raw[3] = 0;
        let ifaces = parse_config(&raw).unwrap();
        assert_eq!(ifaces.len(), 1);
        assert_eq!(ifaces[0].alts[0].endpoints[0].address, 0x81);
    }

    #[test]
    fn parse_config_rejects_malformed_lengths() {
        let base = config_with(&[&[
            9, 0x04, 0, 0, 1, 0xFF, 0, 0, 0, 7, 0x05, 0x81, 0x02, 64, 0, 0,
        ]]);
        assert_eq!(base.len(), 25);
        assert_eq!(parse_config(&base).unwrap().len(), 1);

        // short configuration header
        assert!(parse_config(&base[..8]).is_err());
        // configuration bLength is not 9
        let mut bad = base.clone();
        bad[0] = 0;
        assert!(parse_config(&bad).is_err());
        let mut bad = base.clone();
        bad[0] = 255;
        assert!(parse_config(&bad).is_err());
        // wrong configuration descriptor type
        let mut bad = base.clone();
        bad[1] = 0x04;
        assert!(parse_config(&bad).is_err());
        // wTotalLength below the header size
        let mut bad = base.clone();
        bad[2] = 8;
        assert!(parse_config(&bad).is_err());
        // wTotalLength above the input length
        let mut bad = base.clone();
        bad[2] = 26;
        assert!(parse_config(&bad).is_err());
        // sub-descriptor with zero length
        let mut bad = base.clone();
        bad[9] = 0;
        assert!(parse_config(&bad).is_err());
        // sub-descriptor running past the end
        let mut bad = base.clone();
        bad[9] = 30;
        assert!(parse_config(&bad).is_err());
        // wTotalLength cutting an endpoint descriptor in half
        let mut bad = base.clone();
        bad[2] = 22;
        assert!(parse_config(&bad).is_err());
        // endpoint 0 and reserved address bits
        let mut bad = base.clone();
        bad[20] = 0x80;
        assert!(parse_config(&bad).is_err());
        let mut bad = base.clone();
        bad[20] = 0x91;
        assert!(parse_config(&bad).is_err());
    }

    #[test]
    fn full_speed_interval_maps_to_high_speed_encoding() {
        let ep = |interval| Endpoint {
            address: 0x81,
            attributes: 0x03,
            max_packet: 64,
            interval,
        };
        assert_eq!(high_speed_interval(Speed::Full, &ep(1)), 4);
        assert_eq!(high_speed_interval(Speed::Full, &ep(10)), 7);
        assert_eq!(high_speed_interval(Speed::Full, &ep(255)), 11);
        assert_eq!(high_speed_interval(Speed::Low, &ep(10)), 7);
        assert_eq!(high_speed_interval(Speed::High, &ep(4)), 4);
    }

    #[test]
    fn iso_endpoint_is_rejected() {
        // vendor interface, isochronous IN 0x81
        let raw = config_with(&[&[
            9, 0x04, 0, 0, 1, 0xFF, 0, 0, 0, 7, 0x05, 0x81, 0x01, 0xFF, 0x00, 1,
        ]]);
        let v = classify(&single_iface(&raw));
        assert_eq!(v.reason, Some("isochronous"));
        assert!(v.backend.is_none());
    }

    #[test]
    fn packet_over_512_is_rejected() {
        // vendor bulk IN 0x81 with wMaxPacketSize 1024
        let raw = config_with(&[&[
            9, 0x04, 0, 0, 1, 0xFF, 0, 0, 0, 7, 0x05, 0x81, 0x02, 0x00, 0x04, 0,
        ]]);
        let v = classify(&single_iface(&raw));
        assert_eq!(v.reason, Some("packet_too_large"));
    }

    #[test]
    fn high_bandwidth_bits_rejected() {
        // vendor interrupt IN 0x81 with wMaxPacketSize 0x0840 (bits 12:11
        // request extra transactions per microframe)
        let raw = config_with(&[&[
            9, 0x04, 0, 0, 1, 0xFF, 0, 0, 0, 7, 0x05, 0x81, 0x03, 0x40, 0x08, 4,
        ]]);
        let v = classify(&single_iface(&raw));
        assert_eq!(v.reason, Some("packet_too_large"));
    }

    #[test]
    fn vendor_bulk_interface_uses_ffs() {
        // vendor interface, bulk IN 0x81 and OUT 0x02, 512 B each
        let raw = config_with(&[&[
            9, 0x04, 0, 0, 2, 0xFF, 0, 0, 0, 7, 0x05, 0x81, 0x02, 0x00, 0x02, 0, 7, 0x05, 0x02,
            0x02, 0x00, 0x02, 0,
        ]]);
        let v = classify(&single_iface(&raw));
        assert_eq!(v.backend, Some(Backend::Ffs));
        assert_eq!(v.reason, None);
        assert_eq!(v.endpoints_in, 1);
        assert_eq!(v.endpoints_out, 1);
    }

    #[test]
    fn classify_rejects_alternate_settings() {
        // vendor interface, three alternate settings reusing addresses:
        // alt0 [0x81], alt1 [0x81, 0x02], alt2 [0x83, 0x02]. FunctionFS
        // enables every endpoint regardless of the selected alt and never
        // tells user space which alt the host picked, so SET_INTERFACE
        // cannot be relayed; endpoints are still counted once per address.
        let raw = config_with(&[&[
            9, 0x04, 0, 0, 1, 0xFF, 0, 0, 0, 7, 0x05, 0x81, 0x02, 64, 0, 0, 9, 0x04, 0, 1, 2, 0xFF,
            0, 0, 0, 7, 0x05, 0x81, 0x02, 64, 0, 0, 7, 0x05, 0x02, 0x02, 64, 0, 0, 9, 0x04, 0, 2,
            2, 0xFF, 0, 0, 0, 7, 0x05, 0x83, 0x02, 64, 0, 0, 7, 0x05, 0x02, 0x02, 64, 0, 0,
        ]]);
        let iface = single_iface(&raw);
        assert_eq!(iface.alts.len(), 3);
        let v = classify(&iface);
        assert_eq!(v.backend, None);
        assert_eq!(v.reason, Some("too_many_alt_settings"));
        assert_eq!(v.endpoints_in, 2); // 0x81 and 0x83
        assert_eq!(v.endpoints_out, 1); // 0x02

        // two alternate settings are rejected as well
        let raw = config_with(&[&[
            9, 0x04, 0, 0, 1, 0xFF, 0, 0, 0, 7, 0x05, 0x81, 0x02, 64, 0, 0, 9, 0x04, 0, 1, 1, 0xFF,
            0, 0, 0, 7, 0x05, 0x81, 0x02, 64, 0, 0,
        ]]);
        let v = classify(&single_iface(&raw));
        assert_eq!(v.reason, Some("too_many_alt_settings"));

        // an isochronous endpoint in a later alt is still rejected
        let raw = config_with(&[&[
            9, 0x04, 0, 0, 1, 0xFF, 0, 0, 0, 7, 0x05, 0x81, 0x02, 64, 0, 0, 9, 0x04, 0, 1, 1, 0xFF,
            0, 0, 0, 7, 0x05, 0x82, 0x01, 64, 0, 1,
        ]]);
        let v = classify(&single_iface(&raw));
        assert_eq!(v.reason, Some("isochronous"));

        // an interface without data endpoints is rejected
        let raw = config_with(&[&[9, 0x04, 0, 0, 0, 0xFF, 0, 0, 0]]);
        let v = classify(&single_iface(&raw));
        assert_eq!(v.reason, Some("no_endpoints"));
        assert_eq!(v.endpoints_in, 0);
        assert_eq!(v.endpoints_out, 0);
    }

    #[test]
    fn hid_attrs_for_fido() {
        let ifaces = yubikey_ifaces();
        let report_desc = vec![0x06, 0xD0, 0xF1, 0x09, 0x01, 0x81, 0x03, 0x40];
        let a = hid_attrs(Speed::Full, &ifaces[1], report_desc.clone());
        assert_eq!(a.subclass, 0);
        assert_eq!(a.protocol, 0);
        assert_eq!(a.report_length, 64);
        assert!(!a.no_out_endpoint);
        assert_eq!(a.interval, 4);
        assert_eq!(a.report_desc, report_desc);
    }

    #[test]
    fn ffs_descriptors_header() {
        let ifaces = yubikey_ifaces();
        let d = ffs_descriptors(Speed::Full, &ifaces[1]);
        assert_eq!(le32(&d[0..4]), 3); // FUNCTIONFS_DESCRIPTORS_MAGIC_V2
        assert_eq!(le32(&d[4..8]), d.len() as u32);
        assert_eq!(le32(&d[8..12]), 67); // HAS_FS_DESC | HAS_HS_DESC | ALL_CTRL_RECIP
        assert_eq!(le32(&d[12..16]), 4); // 1 interface + HID + 2 endpoints
        assert_eq!(le32(&d[16..20]), 4);
        let iface = [9, 0x04, 0, 0, 2, 3, 0, 0, 0];
        let hid = [9, 0x21, 0x11, 1, 0, 1, 0x22, 0x40, 0];
        // FS section: interface, HID class descriptor, original intervals.
        assert_eq!(&d[20..29], &iface);
        assert_eq!(&d[29..38], &hid);
        assert_eq!(&d[38..45], &[7, 0x05, 0x84, 0x03, 0x40, 0, 1]);
        assert_eq!(&d[45..52], &[7, 0x05, 0x04, 0x03, 0x40, 0, 1]);
        // HS section: same layout, bInterval converted.
        assert_eq!(&d[52..61], &iface);
        assert_eq!(&d[61..70], &hid);
        assert_eq!(&d[70..77], &[7, 0x05, 0x84, 0x03, 0x40, 0, 4]);
        assert_eq!(&d[77..84], &[7, 0x05, 0x04, 0x03, 0x40, 0, 4]);
        assert_eq!(d.len(), 84);

        // Strings blob: empty table.
        let s = ffs_strings();
        assert_eq!(s.len(), 16);
        assert_eq!(le32(&s[0..4]), 2); // FUNCTIONFS_STRINGS_MAGIC
        assert_eq!(le32(&s[4..8]), 16);
        assert_eq!(le32(&s[8..12]), 0);
        assert_eq!(le32(&s[12..16]), 0);
    }

    fn vendor_bulk(mp: u16) -> Interface {
        let raw = config_with(&[&[
            9,
            0x04,
            0,
            0,
            2,
            0xFF,
            0,
            0,
            0,
            7,
            0x05,
            0x81,
            0x02,
            mp as u8,
            (mp >> 8) as u8,
            0,
            7,
            0x05,
            0x02,
            0x02,
            mp as u8,
            (mp >> 8) as u8,
            0,
        ]]);
        single_iface(&raw)
    }

    fn vendor_interrupt(mp: u16, interval: u8) -> Interface {
        let raw = config_with(&[&[
            9,
            0x04,
            0,
            0,
            1,
            0xFF,
            0,
            0,
            0,
            7,
            0x05,
            0x81,
            0x03,
            mp as u8,
            (mp >> 8) as u8,
            interval,
        ]]);
        single_iface(&raw)
    }

    #[test]
    fn ffs_bulk_speed_descriptors_are_legal() {
        // high-speed device (bulk 512 B): the FS block must use 64 B,
        // the HS block keeps 512 B and the remote bInterval values
        let d = ffs_descriptors(Speed::High, &vendor_bulk(512));
        assert_eq!(le32(&d[12..16]), 3);
        assert_eq!(le32(&d[16..20]), 3);
        assert_eq!(&d[29..36], &[7, 0x05, 0x81, 0x02, 64, 0, 0]);
        assert_eq!(&d[36..43], &[7, 0x05, 0x02, 0x02, 64, 0, 0]);
        assert_eq!(&d[52..59], &[7, 0x05, 0x81, 0x02, 0x00, 0x02, 0]);
        assert_eq!(&d[59..66], &[7, 0x05, 0x02, 0x02, 0x00, 0x02, 0]);
        assert_eq!(le32(&d[4..8]), d.len() as u32);

        // full-speed device (bulk 64 B): the HS block uses 512 B with
        // bInterval 0 for IN and the 1 microframe max NAK interval for OUT
        let d = ffs_descriptors(Speed::Full, &vendor_bulk(64));
        assert_eq!(le32(&d[12..16]), 3);
        assert_eq!(le32(&d[16..20]), 3);
        assert_eq!(&d[29..36], &[7, 0x05, 0x81, 0x02, 64, 0, 0]);
        assert_eq!(&d[36..43], &[7, 0x05, 0x02, 0x02, 64, 0, 0]);
        assert_eq!(&d[52..59], &[7, 0x05, 0x81, 0x02, 0x00, 0x02, 0]);
        assert_eq!(&d[59..66], &[7, 0x05, 0x02, 0x02, 0x00, 0x02, 1]);
        assert_eq!(le32(&d[4..8]), d.len() as u32);

        // valid full-speed bulk sizes are preserved in the FS block
        for mp in [8u16, 16, 32, 64] {
            let d = ffs_descriptors(
                Speed::Full,
                &vendor_iface(&[
                    9, 0x04, 0, 0, 1, 0xFF, 0, 0, 0, 7, 0x05, 0x81, 0x02, mp as u8, 0, 0,
                ]),
            );
            assert_eq!(&d[29..36], &[7, 0x05, 0x81, 0x02, mp as u8, 0, 0]);
        }

        // full-speed bulk 33 B has no FS equivalent: the FS block snaps
        // to the next legal size
        let d = ffs_descriptors(
            Speed::Full,
            &vendor_iface(&[
                9, 0x04, 0, 0, 1, 0xFF, 0, 0, 0, 7, 0x05, 0x81, 0x02, 33, 0, 0,
            ]),
        );
        assert_eq!(&d[29..36], &[7, 0x05, 0x81, 0x02, 64, 0, 0]);
        assert_eq!(&d[45..52], &[7, 0x05, 0x81, 0x02, 0x00, 0x02, 0]);

        // high-speed bulk OUT with a non-zero NAK interval: kept as-is in
        // the HS block
        let d = ffs_descriptors(
            Speed::High,
            &vendor_iface(&[
                9, 0x04, 0, 0, 1, 0xFF, 0, 0, 0, 7, 0x05, 0x02, 0x02, 0, 2, 3,
            ]),
        );
        assert_eq!(&d[29..36], &[7, 0x05, 0x02, 0x02, 64, 0, 0]);
        assert_eq!(&d[45..52], &[7, 0x05, 0x02, 0x02, 0x00, 0x02, 3]);
    }

    #[test]
    fn ffs_interrupt_interval_is_valid() {
        fn interrupt_iface(interval: u8) -> Interface {
            vendor_iface(&[
                9, 0x04, 0, 0, 1, 0xFF, 0, 0, 0, 7, 0x05, 0x81, 0x03, 64, 0, interval,
            ])
        }
        // full-speed bInterval 0: both blocks use the minimum 1
        let d = ffs_descriptors(Speed::Full, &interrupt_iface(0));
        assert_eq!(&d[29..36], &[7, 0x05, 0x81, 0x03, 64, 0, 1]);
        assert_eq!(&d[45..52], &[7, 0x05, 0x81, 0x03, 64, 0, 1]);

        // high-speed bInterval 0 clamps up to the encoding minimum
        let d = ffs_descriptors(Speed::High, &interrupt_iface(0));
        assert_eq!(&d[45..52], &[7, 0x05, 0x81, 0x03, 64, 0, 1]);

        // high-speed bInterval 17 clamps to the encoding maximum, the
        // full-speed block reports whole milliseconds
        let d = ffs_descriptors(Speed::High, &interrupt_iface(17));
        assert_eq!(&d[45..52], &[7, 0x05, 0x81, 0x03, 64, 0, 16]);
        assert_eq!(&d[29..36], &[7, 0x05, 0x81, 0x03, 64, 0, 255]);

        // full-speed 255 ms stays 255 in the FS block and converts for HS
        let d = ffs_descriptors(Speed::Full, &interrupt_iface(255));
        assert_eq!(&d[29..36], &[7, 0x05, 0x81, 0x03, 64, 0, 255]);
        assert_eq!(&d[45..52], &[7, 0x05, 0x81, 0x03, 64, 0, 11]);
    }

    #[test]
    fn non_zero_control_endpoint_is_rejected() {
        // f_fs autoconfigures data endpoints only; a control pipe other
        // than ep0 cannot be hosted on the gadget
        let iface = vendor_iface(&[9, 0x04, 0, 0, 1, 0xFF, 0, 0, 0, 7, 0x05, 0x01, 0, 64, 0, 1]);
        let v = classify(&iface);
        assert_eq!(v.reason, Some("control_endpoint"));
        assert!(v.backend.is_none());
    }

    #[test]
    fn ffs_rejects_class_descriptors_it_cannot_carry() {
        // vendor interface with a vendor class descriptor (0x21 is only
        // accepted by f_fs for HID, CCID and DFU interfaces)
        let iface = vendor_iface(&[
            9, 0x04, 0, 0, 1, 0xFF, 0, 0, 0, 9, 0x21, 0x11, 1, 0, 1, 0x22, 0x40, 0, 7, 0x05, 0x81,
            0x02, 64, 0, 0,
        ]);
        let v = classify(&iface);
        assert_eq!(v.reason, Some("class_descriptors"));
        assert!(v.backend.is_none());
        assert_eq!(v.endpoints_in, 1);

        // HID interface that needs FunctionFS (two IN endpoints) but also
        // carries a CDC functional descriptor
        let iface = vendor_iface(&[
            9, 0x04, 0, 0, 2, 3, 0, 0, 0, 9, 0x21, 0x11, 1, 0, 1, 0x22, 0x40, 0, 5, 0x24, 0, 0x10,
            1, 7, 0x05, 0x81, 0x03, 64, 0, 1, 7, 0x05, 0x82, 0x03, 64, 0, 1,
        ]);
        assert_eq!(classify(&iface).reason, Some("class_descriptors"));

        // the same HID interface with only its HID descriptor is accepted
        let iface = vendor_iface(&[
            9, 0x04, 0, 0, 2, 3, 0, 0, 0, 9, 0x21, 0x11, 1, 0, 1, 0x22, 0x40, 0, 7, 0x05, 0x81,
            0x03, 64, 0, 1, 7, 0x05, 0x82, 0x03, 64, 0, 1,
        ]);
        let v = classify(&iface);
        assert_eq!(v.backend, Some(Backend::Ffs));
        assert_eq!(v.endpoints_in, 2);
    }

    #[test]
    fn ffs_descriptors_route_all_control_recipients() {
        // FUNCTIONFS_ALL_CTRL_RECIP (64) lets vendor requests addressed to
        // the device reach the proxy
        let d = ffs_descriptors(Speed::Full, &vendor_bulk(64));
        assert_eq!(le32(&d[8..12]), 1 | 2 | 64);
    }

    #[test]
    fn ffs_keeps_hid_descriptor_with_other_extras() {
        // HID interface whose extra bytes also hold a CDC descriptor that
        // FunctionFS would reject; only the 0x21 descriptor is emitted
        let raw = config_with(&[&[
            9, 0x04, 0, 0, 2, 3, 0, 0, 0, 9, 0x21, 0x11, 1, 0, 1, 0x22, 0x40, 0, 3, 0x24, 0, 7,
            0x05, 0x84, 0x03, 64, 0, 1, 7, 0x05, 0x04, 0x03, 64, 0, 1,
        ]]);
        let iface = single_iface(&raw);
        assert_eq!(iface.alts[0].extra.len(), 12);
        let d = ffs_descriptors(Speed::Full, &iface);
        assert_eq!(le32(&d[12..16]), 4);
        assert_eq!(le32(&d[16..20]), 4);
        assert_eq!(&d[29..38], &[9, 0x21, 0x11, 1, 0, 1, 0x22, 0x40, 0]);
        assert_eq!(&d[61..70], &[9, 0x21, 0x11, 1, 0, 1, 0x22, 0x40, 0]);
        assert!(!d.windows(3).any(|w| w == [3, 0x24, 0]));
        assert_eq!(d.len(), 84);
    }

    #[test]
    fn ffs_high_speed_interrupt_maps_to_full_speed() {
        // high-speed device, interrupt IN 0x81, 512 B, bInterval 4:
        // FS block must be 64 B with 1 ms, HS block keeps 512 B and 4
        let d = ffs_descriptors(Speed::High, &vendor_interrupt(512, 4));
        assert_eq!(&d[29..36], &[7, 0x05, 0x81, 0x03, 64, 0, 1]);
        assert_eq!(&d[45..52], &[7, 0x05, 0x81, 0x03, 0x00, 0x02, 4]);

        // high-speed bInterval bounds inside the full-speed range
        let d = ffs_descriptors(Speed::High, &vendor_interrupt(512, 1));
        assert_eq!(&d[29..36], &[7, 0x05, 0x81, 0x03, 64, 0, 1]);
        let d = ffs_descriptors(Speed::High, &vendor_interrupt(512, 16));
        assert_eq!(&d[29..36], &[7, 0x05, 0x81, 0x03, 64, 0, 255]);

        // full-speed device, 1 ms: FS keeps it, HS gets the encoding
        let d = ffs_descriptors(Speed::Full, &vendor_interrupt(64, 1));
        assert_eq!(&d[29..36], &[7, 0x05, 0x81, 0x03, 64, 0, 1]);
        assert_eq!(&d[45..52], &[7, 0x05, 0x81, 0x03, 64, 0, 4]);
    }
}
