// USB/IP wire format per Documentation/usb/usbip_protocol.rst.
//
// kvmd speaks USB/IP (TCP 3240): client-side op requests for talking to an
// upstream usbipd, and the server-side URB codec used with a kernel vhci
// client. All integers on the wire are big-endian.

use serde::Serialize;
use std::io::{self, Read};

/// USB/IP protocol version 1.1.1.
pub const VERSION: u16 = 0x0111;

const OP_REQ_DEVLIST: u16 = 0x8005;
const OP_REP_DEVLIST: u16 = 0x0005;
const OP_REQ_IMPORT: u16 = 0x8003;
const OP_REP_IMPORT: u16 = 0x0003;

/// Client-to-server urb commands.
pub const CMD_SUBMIT: u32 = 1;
pub const CMD_UNLINK: u32 = 2;
/// Server-to-client urb commands.
pub const RET_SUBMIT: u32 = 3;
pub const RET_UNLINK: u32 = 4;

/// Transfer directions (USBIP_DIR_OUT / USBIP_DIR_IN).
pub const DIR_OUT: u32 = 0;
pub const DIR_IN: u32 = 1;

/// USBIP_URB_ISO_ASAP transfer flag; only ISO submissions set it.
const URB_ISO_ASAP: u32 = 0x02;

/// Size of struct usbip_usb_device.
const DEV_SIZE: usize = 312;
/// Size of struct usbip_header.
const URB_HDR_SIZE: usize = 48;
/// Guard against bogus transfer_buffer_length allocations.
const MAX_URB_DATA: usize = 8 * 1024 * 1024;

/// Device reported by OP_REP_DEVLIST / OP_REP_IMPORT. `interfaces` is only
/// filled for devlist replies.
#[derive(Debug, Clone, PartialEq, Eq, Serialize)]
pub struct ExportedDevice {
    pub path: String,
    pub busid: String,
    pub busnum: u32,
    pub devnum: u32,
    pub speed: u32,
    pub id_vendor: u16,
    pub id_product: u16,
    pub bcd_device: u16,
    pub class: u8,
    pub subclass: u8,
    pub protocol: u8,
    pub configuration_value: u8,
    pub num_configurations: u8,
    pub num_interfaces: u8,
    pub interfaces: Vec<(u8, u8, u8)>,
}

/// First 20 bytes of every usbip_header, common to requests and replies.
#[derive(Debug, Clone, Copy, PartialEq, Eq)]
pub struct UrbHeader {
    pub command: u32,
    pub seqnum: u32,
    pub devid: u32,
    pub direction: u32,
    pub ep: u32,
}

/// A SUBMIT or UNLINK request as read from a vhci client.
#[derive(Debug, Clone, PartialEq, Eq)]
pub enum Urb {
    Submit {
        h: UrbHeader,
        flags: u32,
        length: u32,
        start_frame: i32,
        packets: i32,
        interval: i32,
        setup: [u8; 8],
        data: Vec<u8>,
    },
    Unlink {
        h: UrbHeader,
        unlink_seqnum: u32,
    },
}

fn be16(b: &[u8]) -> u16 {
    u16::from_be_bytes([b[0], b[1]])
}

fn be32(b: &[u8]) -> u32 {
    u32::from_be_bytes([b[0], b[1], b[2], b[3]])
}

fn bei32(b: &[u8]) -> i32 {
    i32::from_be_bytes([b[0], b[1], b[2], b[3]])
}

fn cstr(b: &[u8]) -> String {
    let end = b.iter().position(|&c| c == 0).unwrap_or(b.len());
    String::from_utf8_lossy(&b[..end]).into_owned()
}

/// Fixed-size C string field, NUL-padded and truncated to cap - 1 bytes.
fn cstr_field(s: &str, cap: usize) -> Vec<u8> {
    let n = s.len().min(cap - 1);
    let mut v = vec![0u8; cap];
    v[..n].copy_from_slice(&s.as_bytes()[..n]);
    v
}

fn read_all(r: &mut impl Read, n: usize) -> io::Result<Vec<u8>> {
    let mut v = vec![0u8; n];
    r.read_exact(&mut v)?;
    Ok(v)
}

fn op_header(version: u16, code: u16, status: u32) -> [u8; 8] {
    let mut h = [0u8; 8];
    h[0..2].copy_from_slice(&version.to_be_bytes());
    h[2..4].copy_from_slice(&code.to_be_bytes());
    h[4..8].copy_from_slice(&status.to_be_bytes());
    h
}

/// OP_REQ_DEVLIST op header; no body.
pub fn devlist_request() -> [u8; 8] {
    op_header(VERSION, OP_REQ_DEVLIST, 0)
}

/// OP_REQ_IMPORT: op header plus a 32-byte NUL-padded busid.
pub fn import_request(busid: &str) -> io::Result<[u8; 40]> {
    if busid.len() > 31 {
        // Must keep room for the NUL terminator.
        return Err(io::Error::new(
            io::ErrorKind::InvalidInput,
            "busid too long",
        ));
    }
    let mut req = [0u8; 40];
    req[0..8].copy_from_slice(&op_header(VERSION, OP_REQ_IMPORT, 0));
    req[8..8 + busid.len()].copy_from_slice(busid.as_bytes());
    Ok(req)
}

fn check_reply(h: &[u8], expect: u16) -> io::Result<()> {
    let (version, code, status) = (be16(h), be16(&h[2..4]), be32(&h[4..8]));
    if version != VERSION {
        return Err(io::Error::new(
            io::ErrorKind::InvalidData,
            format!("unsupported usbip version {version:#06x}"),
        ));
    }
    if code != expect {
        return Err(io::Error::new(
            io::ErrorKind::InvalidData,
            format!("usbip reply code {code:#06x}, expected {expect:#06x}"),
        ));
    }
    if status != 0 {
        return Err(io::Error::new(
            io::ErrorKind::InvalidData,
            format!("usbip status {status}"),
        ));
    }
    Ok(())
}

fn parse_device(b: &[u8]) -> ExportedDevice {
    ExportedDevice {
        path: cstr(&b[0..256]),
        busid: cstr(&b[256..288]),
        busnum: be32(&b[288..292]),
        devnum: be32(&b[292..296]),
        speed: be32(&b[296..300]),
        id_vendor: be16(&b[300..302]),
        id_product: be16(&b[302..304]),
        bcd_device: be16(&b[304..306]),
        class: b[306],
        subclass: b[307],
        protocol: b[308],
        configuration_value: b[309],
        num_configurations: b[310],
        num_interfaces: b[311],
        interfaces: Vec::new(),
    }
}

fn device_bytes(d: &ExportedDevice, num_interfaces: u8) -> Vec<u8> {
    let mut b = Vec::with_capacity(DEV_SIZE);
    b.extend(cstr_field(&d.path, 256));
    b.extend(cstr_field(&d.busid, 32));
    b.extend(d.busnum.to_be_bytes());
    b.extend(d.devnum.to_be_bytes());
    b.extend(d.speed.to_be_bytes());
    b.extend(d.id_vendor.to_be_bytes());
    b.extend(d.id_product.to_be_bytes());
    b.extend(d.bcd_device.to_be_bytes());
    b.extend([
        d.class,
        d.subclass,
        d.protocol,
        d.configuration_value,
        d.num_configurations,
        num_interfaces, // bNumInterfaces
    ]);
    debug_assert_eq!(b.len(), DEV_SIZE);
    b
}

/// OP_REP_DEVLIST: 8-byte op header, 4-byte device count, then each device
/// (312 bytes) followed by its bNumInterfaces 4-byte descriptors.
pub fn parse_devlist_reply(r: &mut impl Read) -> io::Result<Vec<ExportedDevice>> {
    let hdr = read_all(r, 8)?;
    // A failed status can arrive with nothing behind it, so check it
    // before trusting any count.
    check_reply(&hdr, OP_REP_DEVLIST)?;
    let num = be32(&read_all(r, 4)?);
    if num > 256 {
        return Err(io::Error::new(
            io::ErrorKind::InvalidData,
            format!("usbip devlist lists {num} devices"),
        ));
    }
    let mut devs = Vec::new();
    for _ in 0..num {
        let raw = read_all(r, DEV_SIZE)?;
        let mut d = parse_device(&raw);
        let ifs = read_all(r, d.num_interfaces as usize * 4)?;
        for i in 0..d.num_interfaces as usize {
            d.interfaces
                .push((ifs[i * 4], ifs[i * 4 + 1], ifs[i * 4 + 2]));
        }
        devs.push(d);
    }
    Ok(devs)
}

/// OP_REP_DEVLIST reply: 12-byte header plus one 312-byte device block and
/// its 4-byte interface descriptors each; the count comes from
/// interfaces.len(). More than 255 interfaces is an InvalidInput, never a
/// silently truncated reply. Inverse of parse_devlist_reply.
pub fn devlist_reply(devs: &[ExportedDevice]) -> io::Result<Vec<u8>> {
    let mut out = op_header(VERSION, OP_REP_DEVLIST, 0).to_vec();
    out.extend((devs.len() as u32).to_be_bytes());
    for d in devs {
        let n = u8::try_from(d.interfaces.len()).map_err(|_| {
            io::Error::new(
                io::ErrorKind::InvalidInput,
                format!("usbip device has {} interfaces", d.interfaces.len()),
            )
        })?;
        out.extend(device_bytes(d, n));
        for (class, subclass, protocol) in &d.interfaces {
            out.extend([*class, *subclass, *protocol, 0]);
        }
    }
    Ok(out)
}

/// OP_REP_IMPORT: 8-byte header plus one device, without interface list.
pub fn parse_import_reply(r: &mut impl Read) -> io::Result<ExportedDevice> {
    let hdr = read_all(r, 8)?;
    check_reply(&hdr, OP_REP_IMPORT)?;
    let raw = read_all(r, DEV_SIZE)?;
    Ok(parse_device(&raw))
}

/// OP_REP_IMPORT reply: the 312-byte device (its own num_interfaces is
/// kept, no descriptors), or an 8-byte status-1 header when the device
/// cannot be imported. Inverse of parse_import_reply.
pub fn import_reply(dev: Option<&ExportedDevice>) -> Vec<u8> {
    match dev {
        Some(d) => {
            let mut out = op_header(VERSION, OP_REP_IMPORT, 0).to_vec();
            out.extend(device_bytes(d, d.num_interfaces));
            out
        }
        None => op_header(VERSION, OP_REP_IMPORT, 1).to_vec(),
    }
}

/// Read one SUBMIT or UNLINK request (server side). Submissions whose
/// number_of_packets is neither 0 nor -1, or which carry the ISO_ASAP
/// flag, are isochronous and rejected as Unsupported before the payload
/// is read; direction, endpoint and transfer_buffer_length are
/// sanity-checked.
pub fn read_urb(r: &mut impl Read) -> io::Result<Urb> {
    let h = read_all(r, URB_HDR_SIZE)?;
    let hdr = UrbHeader {
        command: be32(&h[0..4]),
        seqnum: be32(&h[4..8]),
        devid: be32(&h[8..12]),
        direction: be32(&h[12..16]),
        ep: be32(&h[16..20]),
    };
    match hdr.command {
        CMD_SUBMIT => {
            if hdr.direction > DIR_IN || hdr.ep > 15 {
                return Err(io::Error::new(
                    io::ErrorKind::InvalidData,
                    "bad urb direction or endpoint",
                ));
            }
            let flags = be32(&h[20..24]);
            // The vhci client marks non-isochronous urbs with -1, and
            // ISO_ASAP can also show up on malformed zero-packet urbs.
            let packets = bei32(&h[32..36]);
            if (packets != 0 && packets != -1) || flags & URB_ISO_ASAP != 0 {
                return Err(io::Error::new(
                    io::ErrorKind::Unsupported,
                    "isochronous urb",
                ));
            }
            let length = bei32(&h[24..28]);
            if length < 0 || length as usize > MAX_URB_DATA {
                return Err(io::Error::new(
                    io::ErrorKind::InvalidData,
                    "bad transfer_buffer_length",
                ));
            }
            let length = length as u32;
            let data = if hdr.direction == DIR_OUT && length > 0 {
                read_all(r, length as usize)?
            } else {
                Vec::new()
            };
            Ok(Urb::Submit {
                h: hdr,
                flags,
                length,
                start_frame: bei32(&h[28..32]),
                packets,
                interval: bei32(&h[36..40]),
                setup: h[40..48].try_into().unwrap(),
                data,
            })
        }
        CMD_UNLINK => Ok(Urb::Unlink {
            h: hdr,
            unlink_seqnum: be32(&h[20..24]),
        }),
        cmd => Err(io::Error::new(
            io::ErrorKind::InvalidData,
            format!("unexpected urb command {cmd}"),
        )),
    }
}

/// Like the kernel stub's setup_base_pdu, replies zero devid, direction
/// and ep and echo only the seqnum.
fn reply_header(command: u32, seqnum: u32, status: i32) -> Vec<u8> {
    let mut out = vec![0u8; URB_HDR_SIZE];
    out[0..4].copy_from_slice(&command.to_be_bytes());
    out[4..8].copy_from_slice(&seqnum.to_be_bytes());
    out[20..24].copy_from_slice(&status.to_be_bytes());
    out
}

/// RET_SUBMIT for the completion of `h`; `requested` is the length the
/// client asked for. An IN urb appends `data` truncated to it with
/// actual_length set to the appended length. An OUT urb appends nothing
/// and reports actual_length as min(actual, requested): `actual` is the
/// number of bytes actually transferred, which can be less than the
/// original OUT buffer. status is the negative URB error.
pub fn ret_submit(h: &UrbHeader, status: i32, requested: u32, actual: u32, data: &[u8]) -> Vec<u8> {
    let mut out = reply_header(RET_SUBMIT, h.seqnum, status);
    if h.direction == DIR_IN {
        // The kernel reads exactly actual_length bytes back.
        let n = data.len().min(requested as usize);
        out[24..28].copy_from_slice(&(n as i32).to_be_bytes());
        out.extend_from_slice(&data[..n]);
    } else {
        let n = actual.min(requested);
        out[24..28].copy_from_slice(&(n as i32).to_be_bytes());
    }
    // start_frame, number_of_packets, error_count and padding stay zero.
    out
}

/// RET_UNLINK for `h`: echoes only the seqnum, everything else zero.
pub fn ret_unlink(h: &UrbHeader, status: i32) -> Vec<u8> {
    reply_header(RET_UNLINK, h.seqnum, status)
}

#[cfg(test)]
mod tests {
    use super::*;

    fn yubikey_device() -> Vec<u8> {
        let mut d = Vec::new();
        d.extend(cstr_field("usb-0000:00:14.0-1", 256));
        d.extend(cstr_field("1-1", 32));
        d.extend(1u32.to_be_bytes()); // busnum
        d.extend(5u32.to_be_bytes()); // devnum
        d.extend(2u32.to_be_bytes()); // speed: high
        d.extend(0x1050u16.to_be_bytes()); // idVendor
        d.extend(0x0407u16.to_be_bytes()); // idProduct
        d.extend(0x0504u16.to_be_bytes()); // bcdDevice
        d.extend([0, 0, 0, 1, 1, 3]); // class, subclass, protocol, config, nconfigs, nifs
        assert_eq!(d.len(), DEV_SIZE);
        d.extend([3, 1, 1, 0, 3, 0, 0, 0, 11, 0, 0, 0]);
        d
    }

    fn devlist_msg() -> Vec<u8> {
        let mut msg = Vec::new();
        msg.extend([0x01, 0x11, 0x00, 0x05, 0, 0, 0, 0]);
        msg.extend(1u32.to_be_bytes()); // device count
        msg.extend(yubikey_device());
        msg
    }

    fn submit_fixture(flags: u32, packets: i32) -> Vec<u8> {
        let mut msg = vec![0u8; 48];
        msg[0..4].copy_from_slice(&CMD_SUBMIT.to_be_bytes());
        msg[12..16].copy_from_slice(&DIR_IN.to_be_bytes());
        msg[20..24].copy_from_slice(&flags.to_be_bytes());
        msg[32..36].copy_from_slice(&packets.to_be_bytes());
        msg
    }

    // Expected RET_* headers: the kernel stub's setup_base_pdu leaves
    // devid, direction and ep zero and echoes only the seqnum (42).
    const RET_SUBMIT_IN: [u8; 48] = [
        0x00, 0x00, 0x00, 0x03, // RET_SUBMIT
        0x00, 0x00, 0x00, 0x2a, // seqnum
        0x00, 0x00, 0x00, 0x00, // devid
        0x00, 0x00, 0x00, 0x00, // direction
        0x00, 0x00, 0x00, 0x00, // ep
        0x00, 0x00, 0x00, 0x00, // status
        0x00, 0x00, 0x00, 0x08, // actual_length
        0x00, 0x00, 0x00, 0x00, // start_frame
        0x00, 0x00, 0x00, 0x00, // number_of_packets
        0x00, 0x00, 0x00, 0x00, // error_count
        0x00, 0x00, 0x00, 0x00, // padding[8]
        0x00, 0x00, 0x00, 0x00,
    ];

    const RET_SUBMIT_OUT: [u8; 48] = [
        0x00, 0x00, 0x00, 0x03, // RET_SUBMIT
        0x00, 0x00, 0x00, 0x2a, // seqnum
        0x00, 0x00, 0x00, 0x00, // devid
        0x00, 0x00, 0x00, 0x00, // direction
        0x00, 0x00, 0x00, 0x00, // ep
        0xff, 0xff, 0xff, 0x98, // status (-104)
        0x00, 0x00, 0x00, 0x08, // actual_length
        0x00, 0x00, 0x00, 0x00, // start_frame
        0x00, 0x00, 0x00, 0x00, // number_of_packets
        0x00, 0x00, 0x00, 0x00, // error_count
        0x00, 0x00, 0x00, 0x00, // padding[8]
        0x00, 0x00, 0x00, 0x00,
    ];

    const RET_UNLINK_STATUS: [u8; 48] = [
        0x00, 0x00, 0x00, 0x04, // RET_UNLINK
        0x00, 0x00, 0x00, 0x2a, // seqnum
        0x00, 0x00, 0x00, 0x00, // devid
        0x00, 0x00, 0x00, 0x00, // direction
        0x00, 0x00, 0x00, 0x00, // ep
        0xff, 0xff, 0xff, 0x98, // status (-104)
        0x00, 0x00, 0x00, 0x00, // padding[24]
        0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
        0x00, 0x00, 0x00, 0x00, 0x00,
    ];

    #[test]
    fn devlist_request_bytes() {
        assert_eq!(devlist_request(), [0x01, 0x11, 0x80, 0x05, 0, 0, 0, 0]);
    }

    #[test]
    fn parse_devlist_with_one_yubikey() {
        let msg = devlist_msg();
        let devs = parse_devlist_reply(&mut &msg[..]).unwrap();
        assert_eq!(devs.len(), 1);
        let d = &devs[0];
        assert_eq!(d.path, "usb-0000:00:14.0-1");
        assert_eq!(d.busid, "1-1");
        assert_eq!((d.busnum, d.devnum, d.speed), (1, 5, 2));
        assert_eq!(
            (d.id_vendor, d.id_product, d.bcd_device),
            (0x1050, 0x0407, 0x0504)
        );
        assert_eq!((d.class, d.subclass, d.protocol), (0, 0, 0));
        assert_eq!(
            (
                d.configuration_value,
                d.num_configurations,
                d.num_interfaces
            ),
            (1, 1, 3)
        );
        assert_eq!(d.interfaces, vec![(3, 1, 1), (3, 0, 0), (11, 0, 0)]);
    }

    #[test]
    fn devlist_error_status_with_short_reply() {
        // An 8-byte header with status 1 has no count or devices behind
        // it and must not surface as UnexpectedEof.
        let msg = [0x01, 0x11, 0x00, 0x05, 0, 0, 0, 1];
        let e = parse_devlist_reply(&mut &msg[..]).unwrap_err();
        assert_eq!(e.kind(), io::ErrorKind::InvalidData);
    }

    #[test]
    fn devlist_too_many_devices() {
        for num in [257u32, 0xffff_ffff] {
            let mut msg = vec![0x01u8, 0x11, 0x00, 0x05, 0, 0, 0, 0];
            msg.extend(num.to_be_bytes());
            let e = parse_devlist_reply(&mut &msg[..]).unwrap_err();
            assert_eq!(e.kind(), io::ErrorKind::InvalidData);
        }
    }

    #[test]
    fn import_rejects_long_busid() {
        let long = "1-1.".repeat(8); // 32 bytes
        assert_eq!(long.len(), 32);
        let e = import_request(&long).unwrap_err();
        assert_eq!(e.kind(), io::ErrorKind::InvalidInput);
    }

    #[test]
    fn import_request_layout() {
        let req = import_request("1-1").unwrap();
        assert_eq!(&req[0..8], &[0x01, 0x11, 0x80, 0x03, 0, 0, 0, 0]);
        assert_eq!(&req[8..11], b"1-1");
        assert!(req[11..].iter().all(|&b| b == 0));
        // 31 bytes still fit: the field is NUL-terminated within 32.
        let b31 = "1".repeat(31);
        assert_eq!(&import_request(&b31).unwrap()[8..39], b31.as_bytes());
    }

    #[test]
    fn import_reply_with_error_status_fails() {
        let msg = [0x01, 0x11, 0x00, 0x03, 0, 0, 0, 1];
        assert!(parse_import_reply(&mut &msg[..]).is_err());
    }

    #[test]
    fn submit_out_reads_payload_and_ret_submit_round_trips() {
        let payload: Vec<u8> = (0..64u8).collect();
        let mut msg = vec![0u8; 48];
        msg[0..4].copy_from_slice(&CMD_SUBMIT.to_be_bytes());
        msg[4..8].copy_from_slice(&42u32.to_be_bytes()); // seqnum
        msg[8..12].copy_from_slice(&0x0001_0005u32.to_be_bytes()); // devid
        msg[12..16].copy_from_slice(&DIR_OUT.to_be_bytes());
        msg[16..20].copy_from_slice(&2u32.to_be_bytes()); // ep
        msg[24..28].copy_from_slice(&64u32.to_be_bytes()); // length
        msg.extend_from_slice(&payload);
        match read_urb(&mut &msg[..]).unwrap() {
            Urb::Submit {
                h, length, data, ..
            } => {
                assert_eq!(
                    (h.command, h.seqnum, h.direction, h.ep),
                    (CMD_SUBMIT, 42, DIR_OUT, 2)
                );
                assert_eq!(length, 64);
                assert_eq!(data, payload);
            }
            other => panic!("expected submit urb, got {other:?}"),
        }
        // Server-side completion for an IN urb echoes the header and appends
        // the received data after actual_length.
        let h = UrbHeader {
            command: CMD_SUBMIT,
            seqnum: 42,
            devid: 0x0001_0005,
            direction: DIR_IN,
            ep: 1,
        };
        // IN completion: data is cut to the requested 8 bytes and
        // appended; only the seqnum survives in the reply header.
        let data: Vec<u8> = (0..18u8).collect();
        let reply = ret_submit(&h, 0, 8, 18, &data);
        assert_eq!(&reply[0..48], &RET_SUBMIT_IN[..]);
        assert_eq!(&reply[48..], &(0..8u8).collect::<Vec<u8>>()[..]);
    }

    #[test]
    fn ret_submit_out_reports_explicit_actual_length() {
        // A 64-byte OUT that finished 16 bytes reports 16 with no data
        // carried: the count is explicit, not inferred from a slice.
        let h = UrbHeader {
            command: CMD_SUBMIT,
            seqnum: 42,
            devid: 0x0001_0005,
            direction: DIR_OUT,
            ep: 2,
        };
        let reply = ret_submit(&h, 0, 64, 16, &[]);
        assert_eq!(reply.len(), 48);
        assert_eq!(&reply[24..28], &(16i32).to_be_bytes()); // actual_length

        // An oversized count is still clamped to the requested length.
        let reply = ret_submit(&h, -104, 8, 16, &[]);
        assert_eq!(reply, RET_SUBMIT_OUT);
    }

    #[test]
    fn ret_unlink_echoes_seqnum_only() {
        let h = UrbHeader {
            command: CMD_UNLINK,
            seqnum: 42,
            devid: 0x0001_0005,
            direction: DIR_IN,
            ep: 1,
        };
        assert_eq!(ret_unlink(&h, -104), RET_UNLINK_STATUS);
    }

    #[test]
    fn read_urb_parses_unlink() {
        let mut msg = vec![0u8; 48];
        msg[0..4].copy_from_slice(&CMD_UNLINK.to_be_bytes());
        msg[4..8].copy_from_slice(&7u32.to_be_bytes()); // seqnum
        msg[20..24].copy_from_slice(&42u32.to_be_bytes()); // unlink_seqnum
        match read_urb(&mut &msg[..]).unwrap() {
            Urb::Unlink { h, unlink_seqnum } => {
                assert_eq!((h.command, h.seqnum), (CMD_UNLINK, 7));
                assert_eq!(unlink_seqnum, 42);
            }
            other => panic!("expected unlink urb, got {other:?}"),
        }
    }

    #[test]
    fn short_not_ok_in_is_accepted() {
        // SHORT_NOT_OK (0x01) is not an isochronous marker.
        for packets in [0i32, -1] {
            match read_urb(&mut &submit_fixture(0x201, packets)[..]).unwrap() {
                Urb::Submit {
                    flags, packets: p, ..
                } => {
                    assert_eq!(flags, 0x201);
                    assert_eq!(p, packets);
                }
                other => panic!("expected submit urb, got {other:?}"),
            }
        }
    }

    #[test]
    fn packets_positive_is_rejected() {
        // Only 0 and -1 mark a non-isochronous urb.
        for packets in [1i32, 2, -2] {
            let e = read_urb(&mut &submit_fixture(0, packets)[..]).unwrap_err();
            assert_eq!(e.kind(), io::ErrorKind::Unsupported);
        }
    }

    #[test]
    fn read_urb_rejects_iso_asap_with_zero_packets() {
        // ISO_ASAP with packets=0 is a malformed ISO request and must
        // be refused before the payload is consumed.
        let mut msg = submit_fixture(URB_ISO_ASAP, 0);
        msg[12..16].copy_from_slice(&DIR_OUT.to_be_bytes());
        msg[24..28].copy_from_slice(&64u32.to_be_bytes()); // length
        msg.extend(vec![0u8; 64]); // would-be payload
        let mut r = &msg[..];
        let e = read_urb(&mut r).unwrap_err();
        assert_eq!(e.kind(), io::ErrorKind::Unsupported);
        // Only the 48-byte header was consumed.
        assert_eq!(r.len(), 64);
    }

    #[test]
    fn bad_direction_or_endpoint_rejected() {
        // Direction is 0 or 1, endpoint is 4 bits, length is a
        // non-negative i32.
        for (dir, ep, len) in [
            (2u32, 0u32, 0i32),
            (0, 16, 0),
            (0xffff_ffff, 0, 0),
            (0, 0, -1),
        ] {
            let mut msg = vec![0u8; 48];
            msg[0..4].copy_from_slice(&CMD_SUBMIT.to_be_bytes());
            msg[12..16].copy_from_slice(&dir.to_be_bytes());
            msg[16..20].copy_from_slice(&ep.to_be_bytes());
            msg[24..28].copy_from_slice(&len.to_be_bytes());
            let e = read_urb(&mut &msg[..]).unwrap_err();
            assert_eq!(e.kind(), io::ErrorKind::InvalidData);
        }
    }

    #[test]
    fn devlist_reply_round_trips() {
        let msg = devlist_msg();
        let devs = parse_devlist_reply(&mut &msg[..]).unwrap();
        let rep = devlist_reply(&devs).unwrap();
        assert_eq!(rep, msg);
        let back = parse_devlist_reply(&mut &rep[..]).unwrap();
        assert_eq!(back, devs);
        // Overlong strings lose their tail but keep a NUL terminator.
        let mut big = devs[0].clone();
        big.path = "p".repeat(300);
        big.busid = "b".repeat(40);
        let rep = devlist_reply(&[big]).unwrap();
        let back = parse_devlist_reply(&mut &rep[..]).unwrap();
        assert_eq!(back[0].path, "p".repeat(255));
        assert_eq!(back[0].busid, "b".repeat(31));
    }

    #[test]
    fn devlist_reply_rejects_too_many_interfaces() {
        // bNumInterfaces is a u8: more than 255 entries is an input
        // error, not a silently truncated reply.
        let mut dev = ExportedDevice {
            path: "usb-0000:00:14.0-1".into(),
            busid: "1-1".into(),
            busnum: 1,
            devnum: 5,
            speed: 2,
            id_vendor: 0x1050,
            id_product: 0x0407,
            bcd_device: 0x0504,
            class: 0,
            subclass: 0,
            protocol: 0,
            configuration_value: 1,
            num_configurations: 1,
            num_interfaces: 0,
            interfaces: (0..256u16).map(|i| (3, 0, i as u8)).collect(),
        };
        let e = devlist_reply(&[dev.clone()]).unwrap_err();
        assert_eq!(e.kind(), io::ErrorKind::InvalidInput);
        // 255 entries still encode in full.
        dev.interfaces.pop(); // drops (3, 0, 255)
        let rep = devlist_reply(&[dev]).unwrap();
        assert_eq!(rep.len(), 12 + DEV_SIZE + 255 * 4);
        let back = parse_devlist_reply(&mut &rep[..]).unwrap();
        assert_eq!(back[0].interfaces.len(), 255);
        assert_eq!(back[0].interfaces[254], (3, 0, 254));
    }

    #[test]
    fn import_reply_round_trips_and_reports_missing() {
        // Import keeps the struct's own num_interfaces and carries no
        // interface descriptors.
        let mut msg = vec![0x01u8, 0x11, 0x00, 0x03, 0, 0, 0, 0];
        let mut raw = yubikey_device();
        raw.truncate(DEV_SIZE); // struct field bNumInterfaces = 3
        msg.extend(raw);
        let dev = parse_import_reply(&mut &msg[..]).unwrap();
        assert_eq!(dev.num_interfaces, 3);
        assert!(dev.interfaces.is_empty());
        let rep = import_reply(Some(&dev));
        assert_eq!(rep, msg);
        assert_eq!(rep[8 + DEV_SIZE - 1], 3); // bNumInterfaces kept
        let back = parse_import_reply(&mut &rep[..]).unwrap();
        assert_eq!(back, dev);
        // A missing device is a status-1 reply with header only.
        let miss = import_reply(None);
        assert_eq!(miss, vec![0x01, 0x11, 0x00, 0x03, 0, 0, 0, 1]);
        assert!(parse_import_reply(&mut &miss[..]).is_err());
    }
}
