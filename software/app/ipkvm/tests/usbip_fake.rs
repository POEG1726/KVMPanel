// Integration tests for the fake FIDO USB/IP server example.
//
// `cargo test` does not build examples; build the server first:
// `cargo build --example usbip_fake_fido`.

use kvmd::usbip::{
    devlist_request, import_request, parse_devlist_reply, parse_import_reply, DIR_IN, DIR_OUT,
};
use std::io::{Read, Write};
use std::net::{TcpListener, TcpStream};
use std::path::PathBuf;
use std::process::{Child, Command, Stdio};
use std::time::{Duration, Instant};

/// Examples live in an `examples` dir inside the profile directory that
/// contains this test's own executable, at whatever depth. Walking up
/// keeps this correct whatever CARGO_TARGET_DIR and layout are.
fn example_bin() -> PathBuf {
    let name = if cfg!(windows) {
        "usbip_fake_fido.exe"
    } else {
        "usbip_fake_fido"
    };
    let exe = std::env::current_exe().expect("current exe");
    for dir in exe.ancestors().skip(1) {
        let cand = dir.join("examples").join(name);
        if cand.exists() {
            return cand;
        }
    }
    panic!("example not built: run `cargo build --example usbip_fake_fido`");
}

struct Fake {
    child: Child,
    port: u16,
}

fn start_fake() -> Fake {
    // Grab a free port, then hand it to the child; connect() retries.
    let port = TcpListener::bind("127.0.0.1:0")
        .unwrap()
        .local_addr()
        .unwrap()
        .port();
    let child = Command::new(example_bin())
        .args(["--listen", &format!("127.0.0.1:{port}")])
        .stdout(Stdio::null())
        .stderr(Stdio::null())
        .spawn()
        .expect("start fake fido server");
    Fake { child, port }
}

impl Fake {
    fn connect(&self) -> TcpStream {
        let addr = format!("127.0.0.1:{}", self.port);
        let t0 = Instant::now();
        loop {
            match TcpStream::connect(&addr) {
                Ok(s) => {
                    s.set_read_timeout(Some(Duration::from_secs(10))).unwrap();
                    return s;
                }
                Err(e) => {
                    assert!(
                        t0.elapsed() < Duration::from_secs(10),
                        "connect {addr}: {e}"
                    );
                    std::thread::sleep(Duration::from_millis(50));
                }
            }
        }
    }
}

impl Drop for Fake {
    fn drop(&mut self) {
        let _ = self.child.kill();
        let _ = self.child.wait();
    }
}

/// CMD_SUBMIT as the kernel sends it: transfer_buffer_length is the
/// requested size (payload size for OUT), number_of_packets -1 for
/// non-isochronous, setup only meaningful on endpoint 0.
fn submit(dir: u32, ep: u32, seq: u32, requested: u32, setup: [u8; 8], data: &[u8]) -> Vec<u8> {
    debug_assert!(dir == DIR_IN || requested as usize == data.len());
    let mut m = vec![0u8; 48];
    m[0..4].copy_from_slice(&1u32.to_be_bytes()); // CMD_SUBMIT
    m[4..8].copy_from_slice(&seq.to_be_bytes());
    m[12..16].copy_from_slice(&dir.to_be_bytes());
    m[16..20].copy_from_slice(&ep.to_be_bytes());
    m[24..28].copy_from_slice(&requested.to_be_bytes());
    m[32..36].copy_from_slice(&(-1i32).to_be_bytes());
    m[40..48].copy_from_slice(&setup);
    m.extend_from_slice(data);
    m
}

fn unlink(seq: u32, unlink_seqnum: u32) -> Vec<u8> {
    let mut m = vec![0u8; 48];
    m[0..4].copy_from_slice(&2u32.to_be_bytes()); // CMD_UNLINK
    m[4..8].copy_from_slice(&seq.to_be_bytes());
    m[20..24].copy_from_slice(&unlink_seqnum.to_be_bytes());
    m
}

/// GET_DESCRIPTOR setup; wValue is type<<8|index, little-endian on the
/// wire. hid-core uses bmRequestType 0x81 for report descriptors.
fn get_desc(rt: u8, desc_type: u8, index: u8, wlen: u16) -> [u8; 8] {
    [
        rt,
        0x06,
        index,
        desc_type,
        0,
        0,
        wlen as u8,
        (wlen >> 8) as u8,
    ]
}

/// One CTAPHID command frame as a full 64-byte HID report.
fn frame(cid: [u8; 4], cmd: u8, bcnt: u16, payload: &[u8]) -> Vec<u8> {
    let mut f = cid.to_vec();
    f.push(cmd);
    f.extend_from_slice(&bcnt.to_be_bytes());
    f.extend_from_slice(payload);
    f.resize(64, 0);
    f
}

/// Read one RET_SUBMIT or RET_UNLINK. `in_xfer` marks a completion of an
/// IN transfer, the only case where actual_length bytes of payload are
/// appended to the 48-byte header. Returns command, seqnum, status,
/// actual_length and payload.
fn read_ret(r: &mut impl Read, in_xfer: bool) -> (u32, u32, i32, i32, Vec<u8>) {
    let mut h = [0u8; 48];
    r.read_exact(&mut h).unwrap();
    let word = |o: usize| u32::from_be_bytes(h[o..o + 4].try_into().unwrap());
    let (cmd, seq, status, actual) = (word(0), word(4), word(20) as i32, word(24) as i32);
    assert!(actual >= 0, "negative actual_length {actual}");
    let mut data = Vec::new();
    if in_xfer {
        data = vec![0u8; actual as usize];
        r.read_exact(&mut data).unwrap();
    }
    (cmd, seq, status, actual, data)
}

fn import(s: &mut TcpStream) {
    s.write_all(&import_request("1-1").unwrap()).unwrap();
    parse_import_reply(s).unwrap();
}

#[test]
fn devlist_import_enum_and_ctaphid_init() {
    let fake = start_fake();
    let mut s = fake.connect();

    // DEVLIST advertises exactly the fake FIDO key.
    s.write_all(&devlist_request()).unwrap();
    let devs = parse_devlist_reply(&mut s).unwrap();
    assert_eq!(devs.len(), 1);
    let d = &devs[0];
    assert_eq!(d.busid, "1-1");
    assert_eq!((d.id_vendor, d.id_product), (0x1050, 0x0407));
    assert_eq!(d.speed, 2); // USB_SPEED_FULL
    assert_eq!(d.interfaces, vec![(3, 0, 0), (0xFF, 0, 0)]);

    // An unknown busid is refused and the connection stays usable.
    s.write_all(&import_request("2-2").unwrap()).unwrap();
    assert!(parse_import_reply(&mut s).is_err());

    // Importing switches this connection to URB traffic.
    s.write_all(&import_request("1-1").unwrap()).unwrap();
    let dev = parse_import_reply(&mut s).unwrap();
    assert_eq!((dev.id_vendor, dev.id_product), (0x1050, 0x0407));

    // GET_DESCRIPTOR(device): idVendor lives at offset 8, little-endian.
    s.write_all(&submit(DIR_IN, 0, 1, 18, get_desc(0x80, 1, 0, 18), &[]))
        .unwrap();
    let (cmd, seq, status, _, d) = read_ret(&mut s, true);
    assert_eq!((cmd, seq, status), (3, 1, 0));
    assert_eq!(d.len(), 18);
    assert_eq!(u16::from_le_bytes([d[8], d[9]]), 0x1050);

    // GET_DESCRIPTOR(configuration): HID interface 3/0/0 with two
    // interrupt endpoints 0x81 and 0x01 of 64 bytes, bInterval 1.
    s.write_all(&submit(DIR_IN, 0, 2, 255, get_desc(0x80, 2, 0, 255), &[]))
        .unwrap();
    let (cmd, seq, status, _, c) = read_ret(&mut s, true);
    assert_eq!((cmd, seq, status), (3, 2, 0));
    assert_eq!(u16::from_le_bytes([c[2], c[3]]), c.len() as u16);
    assert_eq!((c[9], c[10], c[13], c[14]), (9, 4, 2, 3));
    assert_eq!(&c[27..34], &[0x07, 0x05, 0x81, 0x03, 0x40, 0x00, 0x01]);
    assert_eq!(&c[34..41], &[0x07, 0x05, 0x01, 0x03, 0x40, 0x00, 0x01]);

    // GET_DESCRIPTOR(string 2): UTF-16 payload behind a 2-byte header.
    s.write_all(&submit(DIR_IN, 0, 3, 255, get_desc(0x80, 3, 2, 255), &[]))
        .unwrap();
    let (cmd, seq, status, _, t) = read_ret(&mut s, true);
    assert_eq!((cmd, seq, status), (3, 3, 0));
    assert_eq!((t[0] as usize, t[1]), (t.len(), 3));
    assert_eq!(&t[2..3], b"Y");

    // GET_DESCRIPTOR(0x22 report) through the 0x81 bmRequestType. The
    // top-level usage is 1, data input 0x20 and data output 0x21, both
    // reports 64 bytes.
    s.write_all(&submit(
        DIR_IN,
        0,
        4,
        255,
        get_desc(0x81, 0x22, 0, 255),
        &[],
    ))
    .unwrap();
    let (cmd, seq, status, _, rd) = read_ret(&mut s, true);
    assert_eq!((cmd, seq, status), (3, 4, 0));
    assert_eq!(&rd[0..3], &[0x06, 0xD0, 0xF1]); // FIDO usage page
    assert_eq!(&rd[3..5], &[0x09, 0x01]); // top-level usage 1
    assert_eq!(&rd[7..9], &[0x09, 0x20]); // input usage
    assert_eq!(&rd[14..16], &[0x75, 0x08]); // report size 8
    assert_eq!(&rd[16..18], &[0x95, 0x40]); // 64 report count
    assert_eq!(&rd[20..22], &[0x09, 0x21]); // output usage

    // Unknown descriptor types stall with -EPIPE.
    s.write_all(&submit(DIR_IN, 0, 5, 18, get_desc(0x80, 6, 0, 18), &[]))
        .unwrap();
    let (cmd, seq, status, _, _) = read_ret(&mut s, true);
    assert_eq!((cmd, seq, status), (3, 5, -32));

    // SET_CONFIGURATION and SET_IDLE are accepted, SET_INTERFACE stalls.
    s.write_all(&submit(
        DIR_OUT,
        0,
        6,
        0,
        [0x00, 0x09, 0x01, 0, 0, 0, 0, 0],
        &[],
    ))
    .unwrap();
    let (cmd, seq, status, _, _) = read_ret(&mut s, false);
    assert_eq!((cmd, seq, status), (3, 6, 0));
    s.write_all(&submit(
        DIR_OUT,
        0,
        7,
        0,
        [0x21, 0x0a, 0x00, 0x00, 0x00, 0x00, 0, 0],
        &[],
    ))
    .unwrap();
    let (cmd, seq, status, _, _) = read_ret(&mut s, false);
    assert_eq!((cmd, seq, status), (3, 7, 0));
    s.write_all(&submit(
        DIR_OUT,
        0,
        8,
        0,
        [0x00, 0x0b, 0x00, 0x00, 0, 0, 0, 0],
        &[],
    ))
    .unwrap();
    let (cmd, seq, status, _, _) = read_ret(&mut s, false);
    assert_eq!((cmd, seq, status), (3, 8, -32));

    // CTAPHID INIT as real 64-byte reports: broadcast CID, BCNT 8,
    // 8-byte nonce, then an INIT on an already assigned CID.
    let nonce: Vec<u8> = (0..8).collect();
    let binit = frame([0xff, 0xff, 0xff, 0xff], 0x86, 8, &nonce);
    s.write_all(&submit(DIR_OUT, 1, 9, 64, [0; 8], &binit))
        .unwrap();
    let (cmd, seq, status, actual, _) = read_ret(&mut s, false);
    assert_eq!((cmd, seq, status, actual), (3, 9, 0, 64));

    let mut ainit = binit.clone();
    ainit[0..4].copy_from_slice(&[0x01, 0x02, 0x03, 0x04]);
    s.write_all(&submit(DIR_OUT, 1, 10, 64, [0; 8], &ainit))
        .unwrap();
    let (cmd, seq, status, actual, _) = read_ret(&mut s, false);
    assert_eq!((cmd, seq, status, actual), (3, 10, 0, 64));

    // Both INIT replies are fixed 64-byte reports and ride the CID of
    // their request: the broadcast one carries FF FF FF FF up front and
    // the new CID 01020304 only inside the 17-byte payload after the
    // echoed nonce (CTAP 2.0 8.1.9.1.3).
    s.write_all(&submit(DIR_IN, 1, 11, 64, [0; 8], &[]))
        .unwrap();
    s.write_all(&submit(DIR_IN, 1, 12, 64, [0; 8], &[]))
        .unwrap();
    let (cmd, seq, status, actual, r) = read_ret(&mut s, true);
    assert_eq!((cmd, seq, status), (3, 11, 0));
    assert_eq!((actual, r.len()), (64, 64));
    assert_eq!(&r[0..7], &[0xff, 0xff, 0xff, 0xff, 0x86, 0x00, 0x11]);
    assert_eq!(&r[7..15], &nonce[..]);
    // New CID, CTAP 2.0, version 5.4.3, capabilities 0x05.
    assert_eq!(&r[15..24], &[0x01, 0x02, 0x03, 0x04, 0x02, 5, 4, 3, 0x05]);
    assert!(r[24..].iter().all(|&b| b == 0), "padding: {r:02x?}");

    // An INIT on an assigned CID answers under that same CID.
    let (cmd, seq, status, actual, r) = read_ret(&mut s, true);
    assert_eq!((cmd, seq, status), (3, 12, 0));
    assert_eq!((actual, r.len()), (64, 64));
    assert_eq!(&r[0..4], &[0x01, 0x02, 0x03, 0x04]);
    assert_eq!(&r[4..7], &[0x86, 0x00, 0x11]);
    assert_eq!(&r[15..19], &[0x01, 0x02, 0x03, 0x04]); // reassigned CID
}

#[test]
fn ep0_stalls_unsupported_requests_and_unknown_endpoints() {
    let fake = start_fake();
    let mut s = fake.connect();
    import(&mut s);

    // One control transfer is one URB with the setup in its header, so
    // there is no OUT stage to answer and no fallback for anything the
    // specification does not list.
    let stalls: [(u32, [u8; 8]); 7] = [
        (DIR_OUT, [0x00, 0x06, 0x00, 0x01, 0, 0, 0, 0]), // GET_DESCRIPTOR from OUT
        (DIR_OUT, [0x00, 0x00, 0, 0, 0, 0, 2, 0]),       // zeroed setup
        (DIR_IN, [0x80, 0x00, 0, 0, 0, 0, 2, 0]),        // GET_STATUS
        (DIR_IN, [0x80, 0x06, 0x00, 0x06, 0, 0, 8, 0]),  // device qualifier
        (
            // HID report descriptor of interface 1, which does not exist
            DIR_IN,
            [0x81, 0x06, 0x00, 0x22, 0x01, 0, 64, 0],
        ),
        (DIR_OUT, [0x21, 0x09, 0, 0, 0, 0, 0, 0]), // SET_REPORT
        (DIR_OUT, [0x00, 0x0b, 0, 0, 0, 0, 0, 0]), // SET_INTERFACE
    ];
    for (i, (dir, setup)) in stalls.iter().enumerate() {
        let seq = 1 + i as u32;
        let req = if *dir == DIR_IN { 64 } else { 0 };
        s.write_all(&submit(*dir, 0, seq, req, *setup, &[]))
            .unwrap();
        let (cmd, sq, status, actual, data) = read_ret(&mut s, *dir == DIR_IN);
        assert_eq!(
            (cmd, sq, status, actual, data),
            (3, seq, -32, 0, Vec::new()),
            "setup {setup:02x?}"
        );
    }

    // Endpoints the descriptor does not declare stall.
    s.write_all(&submit(DIR_OUT, 3, 20, 3, [0; 8], &[1, 2, 3]))
        .unwrap();
    let (cmd, seq, status, actual, _) = read_ret(&mut s, false);
    assert_eq!((cmd, seq, status, actual), (3, 20, -32, 0));
    s.write_all(&submit(DIR_IN, 3, 21, 64, [0; 8], &[]))
        .unwrap();
    let (cmd, seq, status, actual, _) = read_ret(&mut s, true);
    assert_eq!((cmd, seq, status, actual), (3, 21, -32, 0));

    // The endpoint 3 IN stalled instead of parking: endpoint 1 traffic
    // is unaffected and still answers a PING.
    let ping = frame([0x01, 0x02, 0x03, 0x04], 0x81, 1, &[0xab]);
    s.write_all(&submit(DIR_OUT, 1, 22, 64, [0; 8], &ping))
        .unwrap();
    let (cmd, seq, status, _, _) = read_ret(&mut s, false);
    assert_eq!((cmd, seq, status), (3, 22, 0));
    s.write_all(&submit(DIR_IN, 1, 23, 64, [0; 8], &[]))
        .unwrap();
    let (cmd, seq, status, actual, r) = read_ret(&mut s, true);
    assert_eq!((cmd, seq, status, actual), (3, 23, 0, 64));
    assert_eq!(&r[0..8], &[0x01, 0x02, 0x03, 0x04, 0x81, 0x00, 0x01, 0xab]);
}

#[test]
fn malformed_bcnt_frames_are_not_answered() {
    let fake = start_fake();
    let mut s = fake.connect();
    import(&mut s);

    // An INIT whose BCNT is not 8, and a single-frame PING whose BCNT
    // exceeds one 64-byte report, must not be answered as if valid: the
    // endpoint accepts the bytes, but a following IN only gets parked.
    let bad = [
        frame([0xff, 0xff, 0xff, 0xff], 0x86, 4, &[1, 2, 3, 4]),
        frame([0x01, 0x02, 0x03, 0x04], 0x81, 58, &[7; 57]),
    ];
    let mut seq = 1u32;
    for f in bad {
        s.write_all(&submit(DIR_OUT, 1, seq, 64, [0; 8], &f))
            .unwrap();
        let (cmd, sq, status, _, _) = read_ret(&mut s, false);
        assert_eq!((cmd, sq, status), (3, seq, 0), "frame {f:02x?}");
        seq += 1;
        s.write_all(&submit(DIR_IN, 1, seq, 64, [0; 8], &[]))
            .unwrap();
        seq += 1;
        s.write_all(&unlink(seq, seq - 1)).unwrap();
        let (cmd, sq, status, _, _) = read_ret(&mut s, false);
        assert_eq!(
            (cmd, sq, status),
            (4, seq, -104),
            "no reply was queued for {f:02x?}"
        );
        seq += 1;
    }
}

#[test]
fn pending_in_is_cancelled_and_ping_echoes() {
    let fake = start_fake();
    let mut s = fake.connect();
    import(&mut s);

    // An interrupt IN with no report queued is parked; UNLINK answers
    // RET_UNLINK with the unlink request's own seqnum and -ECONNRESET,
    // and no RET_SUBMIT ever follows for seqnum 10.
    s.write_all(&submit(DIR_IN, 1, 10, 64, [0; 8], &[]))
        .unwrap();
    s.write_all(&unlink(11, 10)).unwrap();
    let (cmd, seq, status, actual, data) = read_ret(&mut s, false);
    assert_eq!((cmd, seq, status), (4, 11, -104));
    assert_eq!(actual, 0);
    assert!(data.is_empty());

    // A PING queued while an IN is already parked completes the OUT and
    // immediately answers the parked seqnum 13 with a full 64-byte
    // echo; a cancelled seqnum 10 must not receive a late completion.
    s.write_all(&submit(DIR_IN, 1, 13, 64, [0; 8], &[]))
        .unwrap();
    let ping = frame([0x01, 0x02, 0x03, 0x04], 0x81, 3, &[0xde, 0xad, 0xbe]);
    s.write_all(&submit(DIR_OUT, 1, 12, 64, [0; 8], &ping))
        .unwrap();
    let (cmd, seq, status, actual, _) = read_ret(&mut s, false);
    assert_eq!((cmd, seq, status, actual), (3, 12, 0, 64));

    let (cmd, seq, status, actual, r) = read_ret(&mut s, true);
    assert_eq!((cmd, seq, status), (3, 13, 0));
    assert_eq!((actual, r.len()), (64, 64));
    assert_eq!(&r[0..10], &ping[0..10]); // CID, command, BCNT, payload
    assert!(r[10..].iter().all(|&b| b == 0), "padding: {r:02x?}");

    // UNLINK of an already completed seqnum answers 0.
    s.write_all(&unlink(14, 13)).unwrap();
    let (cmd, seq, status, _, _) = read_ret(&mut s, false);
    assert_eq!((cmd, seq, status), (4, 14, 0));
}

#[test]
fn bulk_loopback_echoes_out_data() {
    let fake = start_fake();
    let mut s = fake.connect();
    import(&mut s);

    // Interface 1: vendor class, bulk IN 0x82 and OUT 0x02, 64 bytes.
    s.write_all(&submit(DIR_IN, 0, 1, 255, get_desc(0x80, 2, 0, 255), &[]))
        .unwrap();
    let (_, _, status, _, c) = read_ret(&mut s, true);
    assert_eq!(status, 0);
    assert_eq!(c[4], 2); // bNumInterfaces
    assert_eq!(&c[41..50], &[9, 0x04, 1, 0, 2, 0xFF, 0, 0, 0]);
    assert_eq!(&c[50..57], &[7, 0x05, 0x82, 0x02, 0x40, 0, 0]);
    assert_eq!(&c[57..64], &[7, 0x05, 0x02, 0x02, 0x40, 0, 0]);

    // An IN with nothing queued parks until OUT data arrives.
    s.write_all(&submit(DIR_IN, 2, 2, 16384, [0; 8], &[]))
        .unwrap();
    let data: Vec<u8> = (0..512u32).map(|i| i as u8).collect();
    s.write_all(&submit(DIR_OUT, 2, 3, 512, [0; 8], &data))
        .unwrap();
    let (cmd, seq, status, actual, _) = read_ret(&mut s, false);
    assert_eq!((cmd, seq, status, actual), (3, 3, 0, 512));
    let (cmd, seq, status, actual, r) = read_ret(&mut s, true);
    assert_eq!((cmd, seq, status, actual), (3, 2, 0, 512));
    assert_eq!(r, data);

    // A zero-length OUT only terminates a transfer and queues nothing;
    // queued bytes come back in pieces no larger than the request.
    s.write_all(&submit(DIR_OUT, 2, 4, 0, [0; 8], &[])).unwrap();
    let (_, seq, status, actual, _) = read_ret(&mut s, false);
    assert_eq!((seq, status, actual), (4, 0, 0));
    s.write_all(&submit(DIR_OUT, 2, 5, 100, [0; 8], &[7; 100]))
        .unwrap();
    read_ret(&mut s, false);
    s.write_all(&submit(DIR_IN, 2, 6, 64, [0; 8], &[])).unwrap();
    let (_, seq, _, actual, r) = read_ret(&mut s, true);
    assert_eq!((seq, actual, r), (6, 64, vec![7; 64]));
    s.write_all(&submit(DIR_IN, 2, 7, 64, [0; 8], &[])).unwrap();
    let (_, seq, _, actual, _) = read_ret(&mut s, true);
    assert_eq!((seq, actual), (7, 36));

    // A parked bulk IN can be unlinked.
    s.write_all(&submit(DIR_IN, 2, 8, 64, [0; 8], &[])).unwrap();
    s.write_all(&unlink(9, 8)).unwrap();
    let (cmd, seq, status, _, _) = read_ret(&mut s, false);
    assert_eq!((cmd, seq, status), (4, 9, -104));
}
