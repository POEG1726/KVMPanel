// Fake USB/IP server exporting one CTAPHID (FIDO) key plus a vendor bulk
// loopback interface, for testing the USB/IP passthrough (f_hid and
// FunctionFS backends) without a physical token. Speaks the wire format of
// Documentation/usb/usbip_protocol.rst through kvmd::usbip: DEVLIST and
// IMPORT, then URB traffic until the client disconnects. The kernel's
// vhci_hcd answers SET_ADDRESS and other dev-0 requests itself, so this
// emulator only serves the GET_DESCRIPTOR, SET_CONFIGURATION and SET_IDLE
// requests its own descriptor supports and stalls everything else, and
// interrupt traffic, with -EPIPE.
//
// Usage: cargo run --example usbip_fake_fido -- --listen 127.0.0.1:3240

use kvmd::usbip::{
    devlist_reply, import_reply, read_urb, ret_submit, ret_unlink, ExportedDevice, Urb, UrbHeader,
    DIR_IN, DIR_OUT,
};
use std::collections::VecDeque;
use std::io::{self, BufReader, Read, Write};
use std::net::{TcpListener, TcpStream};

/// Client op request codes.
const OP_REQ_DEVLIST: u16 = 0x8005;
const OP_REQ_IMPORT: u16 = 0x8003;

/// URB status errors.
const EPIPE: i32 = -32;
const ECONNRESET: i32 = -104;

const BUSID: &str = "1-1";

/// CTAPHID frame: CID(4) + command or sequence(1) + count(2), one per
/// 64-byte interrupt packet.
const CMD_INIT: u8 = 0x86;
const CMD_PING: u8 = 0x81;
const FRAME_HDR: usize = 7;
/// Largest single-frame payload: 64 bytes minus the frame header.
const MAX_FRAME: usize = 64 - FRAME_HDR;
/// The CID assigned to clients that INIT on the broadcast CID; it only
/// appears inside the INIT response payload, never in its frame header.
const NEW_CID: [u8; 4] = [0x01, 0x02, 0x03, 0x04];

fn device() -> ExportedDevice {
    ExportedDevice {
        path: "/devices/virtual/usbip-fake/usb1/1-1".into(),
        busid: BUSID.into(),
        busnum: 1,
        devnum: 42,
        speed: 2, // USB_SPEED_FULL
        id_vendor: 0x1050,
        id_product: 0x0407,
        bcd_device: 0x0504,
        class: 0,
        subclass: 0,
        protocol: 0,
        configuration_value: 1,
        num_configurations: 1,
        num_interfaces: 2,
        // HID (not boot protocol) and the vendor bulk loopback
        interfaces: vec![(3, 0, 0), (0xFF, 0, 0)],
    }
}

/// Device descriptor: full-speed, 64-byte EP0, iManufacturer 1, iProduct 2.
const DEV_DESC: [u8; 18] = [
    0x12, 0x01, 0x00, 0x02, 0x00, 0x00, 0x00, 0x40, 0x50, 0x10, 0x07, 0x04, 0x04, 0x05, 0x01, 0x02,
    0x00, 0x01,
];

/// Configuration header: value 1, two interfaces, bus powered, 100 mA.
const CFG_HDR: [u8; 9] = [0x09, 0x02, 64, 0x00, 0x02, 0x01, 0x00, 0xc0, 0x32];
/// Interface 0: HID class 3/0/0, two endpoints.
const IF_DESC: [u8; 9] = [0x09, 0x04, 0x00, 0x00, 0x02, 0x03, 0x00, 0x00, 0x00];
/// HID 1.11 functional descriptor, one 0x22 report descriptor.
const HID_DESC: [u8; 9] = [0x09, 0x21, 0x11, 0x01, 0x00, 0x01, 0x22, 25, 0x00];
/// Interrupt IN 0x81: 64 bytes, 1 ms.
const EP_IN: [u8; 7] = [0x07, 0x05, 0x81, 0x03, 0x40, 0x00, 0x01];
/// Interrupt OUT 0x01: 64 bytes, 1 ms.
const EP_OUT: [u8; 7] = [0x07, 0x05, 0x01, 0x03, 0x40, 0x00, 0x01];
/// Interface 1: vendor class 0xFF/0/0, two endpoints.
const IF1_DESC: [u8; 9] = [0x09, 0x04, 0x01, 0x00, 0x02, 0xFF, 0x00, 0x00, 0x00];
/// Bulk IN 0x82 and OUT 0x02: 64 bytes (full speed).
const EP_BULK_IN: [u8; 7] = [0x07, 0x05, 0x82, 0x02, 0x40, 0x00, 0x00];
const EP_BULK_OUT: [u8; 7] = [0x07, 0x05, 0x02, 0x02, 0x40, 0x00, 0x00];

fn config_desc() -> Vec<u8> {
    [
        CFG_HDR.as_slice(),
        IF_DESC.as_slice(),
        HID_DESC.as_slice(),
        EP_IN.as_slice(),
        EP_OUT.as_slice(),
        IF1_DESC.as_slice(),
        EP_BULK_IN.as_slice(),
        EP_BULK_OUT.as_slice(),
    ]
    .concat()
}

/// FIDO usage page 0xF1D0, top-level usage 1, data input usage 0x20 and
/// data output usage 0x21 per u2f_hid.h, one 64-byte report each, no
/// report ids, so interrupt packets carry raw CTAPHID frames.
const REPORT_DESC: [u8; 25] = [
    0x06, 0xD0, 0xF1, // Usage Page (0xF1D0)
    0x09, 0x01, // Usage (1)
    0xA1, 0x01, // Collection (Application)
    0x09, 0x20, // Usage (FIDO input report)
    0x15, 0x00, // Logical Minimum (0)
    0x26, 0xFF, 0x00, // Logical Maximum (255)
    0x75, 0x08, // Report Size (8)
    0x95, 0x40, // Report Count (64)
    0x81, 0x02, // Input (Data, Var, Abs)
    0x09, 0x21, // Usage (FIDO output report)
    0x91, 0x02, // Output (Data, Var, Abs)
    0xC0, // End Collection
];

const _: () = assert!(REPORT_DESC.len() == 25 && HID_DESC[7] as usize == 25);
const _: () = assert!(CFG_HDR[2] as usize == 9 + 9 + 9 + 7 + 7 + 9 + 7 + 7);

fn main() {
    let mut listen = "127.0.0.1:3240".to_string();
    let mut args = std::env::args().skip(1);
    while let Some(a) = args.next() {
        if a == "--listen" {
            listen = match args.next() {
                Some(v) => v,
                None => usage(),
            };
        } else if let Some(v) = a.strip_prefix("--listen=") {
            listen = v.to_string();
        } else {
            usage();
        }
    }
    let listener = TcpListener::bind(&listen).unwrap_or_else(|e| panic!("bind {listen}: {e}"));
    eprintln!("fake FIDO usbip server on {listen}");
    loop {
        match listener.accept() {
            Ok((conn, _)) => {
                std::thread::spawn(|| {
                    if let Err(e) = serve_conn(conn) {
                        if e.kind() != io::ErrorKind::UnexpectedEof {
                            eprintln!("client: {e}");
                        }
                    }
                });
            }
            Err(e) => eprintln!("accept: {e}"),
        }
    }
}

fn usage() -> ! {
    eprintln!("usage: usbip_fake_fido [--listen <addr:port>]");
    std::process::exit(2);
}

/// Serves op requests until an IMPORT, then URBs on the same connection.
fn serve_conn(mut w: TcpStream) -> io::Result<()> {
    let mut r = BufReader::new(w.try_clone()?);
    let dev = device();
    loop {
        let mut hdr = [0u8; 8];
        r.read_exact(&mut hdr)?;
        match u16::from_be_bytes([hdr[2], hdr[3]]) {
            OP_REQ_DEVLIST => w.write_all(&devlist_reply(std::slice::from_ref(&dev))?)?,
            OP_REQ_IMPORT => {
                let mut field = [0u8; 32];
                r.read_exact(&mut field)?;
                let n = field.iter().position(|&b| b == 0).unwrap_or(field.len());
                let want = BUSID.as_bytes();
                if &field[..n] != want {
                    w.write_all(&import_reply(None))?;
                    continue;
                }
                w.write_all(&import_reply(Some(&dev)))?;
                return urb_loop(&mut r, &mut w);
            }
            code => {
                eprintln!("unknown op code {code:#06x}");
                return Ok(());
            }
        }
    }
}

/// State of one import: interrupt IN urbs parked while no report is
/// queued, and accepted CTAPHID replies waiting for the next IN, oldest
/// first and never dropped. The loopback interface keeps OUT bytes in one
/// stream and parks bulk INs while it is empty.
struct Fido {
    waiting_in: VecDeque<(UrbHeader, u32)>,
    reports: VecDeque<Vec<u8>>,
    waiting_bulk: VecDeque<(UrbHeader, u32)>,
    loopback: VecDeque<u8>,
}

fn urb_loop(r: &mut impl Read, w: &mut impl Write) -> io::Result<()> {
    let mut fido = Fido {
        waiting_in: VecDeque::new(),
        reports: VecDeque::new(),
        waiting_bulk: VecDeque::new(),
        loopback: VecDeque::new(),
    };
    loop {
        match read_urb(r)? {
            Urb::Submit {
                h,
                length,
                setup,
                data,
                ..
            } => match h.ep {
                0 => w.write_all(&ep0_submit(&h, length, &setup))?,
                // Interrupt traffic only runs on endpoint 1; one
                // CTAPHID frame per OUT report.
                1 if h.direction == DIR_OUT => {
                    w.write_all(&ret_submit(&h, 0, length, data.len() as u32, &[]))?;
                    if let Some(rep) = ctaphid_reply(&data) {
                        fido.reports.push_back(rep);
                        flush_reports(&mut fido, w)?;
                    }
                }
                1 => match fido.reports.pop_front() {
                    Some(rep) => {
                        w.write_all(&ret_submit(&h, 0, length, rep.len() as u32, &rep))?;
                    }
                    None => fido.waiting_in.push_back((h, length)),
                },
                // Bulk loopback: OUT bytes come back on IN. A zero-length
                // OUT only ends a transfer and queues nothing.
                2 if h.direction == DIR_OUT => {
                    w.write_all(&ret_submit(&h, 0, length, data.len() as u32, &[]))?;
                    fido.loopback.extend(&data);
                    flush_loopback(&mut fido, w)?;
                }
                2 => {
                    fido.waiting_bulk.push_back((h, length));
                    flush_loopback(&mut fido, w)?;
                }
                // Endpoints the descriptor does not declare stall at
                // once instead of parking forever.
                _ => w.write_all(&ret_submit(&h, EPIPE, length, 0, &[]))?,
            },
            Urb::Unlink { h, unlink_seqnum } => {
                // A parked IN is cancelled with -ECONNRESET and never
                // gets a RET_SUBMIT; already completed urbs answer 0.
                let mut status = 0;
                for parked in [&mut fido.waiting_in, &mut fido.waiting_bulk] {
                    if let Some(i) = parked.iter().position(|(h, _)| h.seqnum == unlink_seqnum) {
                        parked.remove(i);
                        status = ECONNRESET;
                    }
                }
                w.write_all(&ret_unlink(&h, status))?;
            }
        }
    }
}

/// Hand queued reports to parked interrupt INs, oldest first.
fn flush_reports(fido: &mut Fido, w: &mut impl Write) -> io::Result<()> {
    while let Some((h, length)) = fido.waiting_in.front().cloned() {
        match fido.reports.pop_front() {
            Some(rep) => {
                fido.waiting_in.pop_front();
                w.write_all(&ret_submit(&h, 0, length, rep.len() as u32, &rep))?;
            }
            None => break,
        }
    }
    Ok(())
}

/// Hand queued loopback bytes to parked bulk INs, at most the requested
/// length each, oldest first.
fn flush_loopback(fido: &mut Fido, w: &mut impl Write) -> io::Result<()> {
    while !fido.loopback.is_empty() {
        let Some((h, length)) = fido.waiting_bulk.pop_front() else {
            break;
        };
        let n = fido.loopback.len().min(length as usize);
        let data: Vec<u8> = fido.loopback.drain(..n).collect();
        w.write_all(&ret_submit(&h, 0, length, n as u32, &data))?;
    }
    Ok(())
}

/// Complete one EP0 control URB. The kernel sends a control transfer as
/// a single URB with the setup packet in its header, so there are no
/// staged halves to complete: only the requests this descriptor backs
/// succeed - GET_DESCRIPTOR with 0x80 for device, configuration and
/// strings 0..2, GET_DESCRIPTOR with 0x81 and wIndex 0 for the HID
/// report descriptor of interface 0 (hid_get_class_descriptor),
/// SET_CONFIGURATION and HID SET_IDLE. Everything else stalls.
fn ep0_submit(h: &UrbHeader, requested: u32, setup: &[u8; 8]) -> Vec<u8> {
    let (rt, req) = (setup[0], setup[1]);
    let value = u16::from_le_bytes([setup[2], setup[3]]);
    let windex = u16::from_le_bytes([setup[4], setup[5]]);
    if h.direction == DIR_IN {
        if req != 0x06 || (rt != 0x80 && rt != 0x81) {
            return ret_submit(h, EPIPE, requested, 0, &[]);
        }
        match (rt, value >> 8, value & 0xff, windex) {
            (0x80, 1, _, 0) => ret_submit(h, 0, requested, DEV_DESC.len() as u32, &DEV_DESC),
            (0x80, 2, _, 0) => {
                let cfg = config_desc();
                ret_submit(h, 0, requested, cfg.len() as u32, &cfg)
            }
            (0x80, 3, i, _) => match string_desc(i) {
                Some(s) => ret_submit(h, 0, requested, s.len() as u32, &s),
                None => ret_submit(h, EPIPE, requested, 0, &[]),
            },
            // HID report descriptor; wIndex selects the interface.
            (0x81, 0x22, 0, 0) => {
                ret_submit(h, 0, requested, REPORT_DESC.len() as u32, &REPORT_DESC)
            }
            _ => ret_submit(h, EPIPE, requested, 0, &[]),
        }
    } else if (rt, req) == (0x00, 0x09) || (rt, req) == (0x21, 0x0a) {
        // SET_CONFIGURATION and HID SET_IDLE.
        ret_submit(h, 0, requested, 0, &[])
    } else {
        ret_submit(h, EPIPE, requested, 0, &[])
    }
}

/// Language, manufacturer and product strings; index 0 is the language
/// list. Anything else stalls.
fn string_desc(index: u16) -> Option<Vec<u8>> {
    let text: Vec<u16> = match index {
        0 => return Some(vec![0x04, 0x03, 0x09, 0x04]),
        1 => "Yubico".encode_utf16().collect(),
        2 => "YubiKey Security Key with CTAP1/CTAP2"
            .encode_utf16()
            .collect(),
        _ => return None,
    };
    let mut v = vec![2u8, 3];
    for u in text {
        v.extend_from_slice(&u.to_le_bytes());
    }
    v[0] = v.len() as u8;
    Some(v)
}

/// Reply to one single-frame CTAPHID command as a fixed 64-byte HID
/// report under the request's CID (CTAP 2.0 8.1.4). INIT requires BCNT
/// 8 and answers with the 17-byte payload of a CTAP 2.0 / U2F key
/// 5.4.3: nonce echo, new CID, protocol 2, version, capabilities 0x05.
/// PING echoes its BCNT payload bytes. Anything else, including an INIT
/// or PING whose BCNT does not fit the command, gets no reply; a PING
/// is never truncated into a smaller valid one.
fn ctaphid_reply(frame: &[u8]) -> Option<Vec<u8>> {
    let hdr = frame.get(..FRAME_HDR)?;
    let cmd = hdr[4];
    let bcnt = u16::from_be_bytes([hdr[5], hdr[6]]) as usize;
    let payload = &frame[FRAME_HDR..];
    let mut rep = match cmd {
        CMD_INIT if bcnt == 8 && payload.len() >= 8 => {
            let mut p = hdr[..4].to_vec(); // the request's own CID
            p.extend_from_slice(&[CMD_INIT, 0x00, 17]);
            p.extend_from_slice(&payload[..8]); // nonce echo
            p.extend_from_slice(&NEW_CID);
            p.extend_from_slice(&[2, 5, 4, 3, 0x05]); // proto 2, 5.4.3, caps
            p
        }
        CMD_PING if bcnt <= MAX_FRAME && payload.len() >= bcnt => {
            let mut p = hdr[..4].to_vec();
            p.extend_from_slice(&[CMD_PING, (bcnt >> 8) as u8, bcnt as u8]);
            p.extend_from_slice(&payload[..bcnt]);
            p
        }
        _ => return None,
    };
    rep.resize(64, 0);
    Some(rep)
}
