//! FunctionFS backend: hosts one remote interface on a mounted f_fs
//! instance (Linux 6.18 drivers/usb/gadget/function/f_fs.c).
//!
//! Flow: `prepare` writes descriptors and strings to ep0 and creates the
//! `ready` marker the gadget script waits for; `serve` then answers ep0
//! events and relays every data endpoint between its `epN` file and the
//! remote device.
//!
//! Kernel behaviour this relies on:
//! - Without FUNCTIONFS_VIRTUAL_ADDR, endpoint files are `ep1..epN` in
//!   descriptor order, and an endpoint-recipient SETUP carries that 1-based
//!   index in wIndex. An interface-recipient SETUP carries the function-local
//!   interface number (always 0 here, one interface per instance).
//! - f_fs never sets `req->zero`, so the relay writes zero-length packets
//!   itself to keep transfer boundaries.
//! - Blocking epfile I/O waits until the endpoint is enabled, and returns
//!   ESHUTDOWN when it is disabled mid-transfer.
//! - A SETUP must be answered before ep0 is read for events again: IN
//!   replies by write, OUT data and no-data status by read; I/O in the
//!   opposite direction stalls ep0 (EL2HLT).

use kvmd::usbdesc::{self, AltSetting, Interface, Speed, Transfer};
use std::fs::{File, OpenOptions};
use std::io::{self, Read, Write};
use std::os::fd::AsRawFd;
use std::path::{Path, PathBuf};
use std::sync::mpsc::Sender;
use std::sync::Arc;
use std::thread;
use std::time::{Duration, Instant};

/// Where the gadget script mounts `ffs.ptN` instances (as `ptN`).
pub const FFS_ROOT: &str = "/run/kvmpanel-ffs";

const EVENT_SIZE: usize = 12; // struct usb_functionfs_event
/// `_IOR('g', 130, struct usb_endpoint_descriptor)`, a 9-byte packed struct.
const FUNCTIONFS_ENDPOINT_DESC: libc::c_ulong = 0x8009_6782;
const REQ_RECIP_MASK: u8 = 0x1F;
const RECIP_INTERFACE: u8 = 1;
const RECIP_ENDPOINT: u8 = 2;

#[derive(Debug, Clone, Copy, PartialEq, Eq)]
pub struct Setup {
    pub request_type: u8,
    pub request: u8,
    pub value: u16,
    pub index: u16,
    pub length: u16,
}

impl Setup {
    fn from_bytes(b: &[u8]) -> Setup {
        Setup {
            request_type: b[0],
            request: b[1],
            value: u16::from_le_bytes([b[2], b[3]]),
            index: u16::from_le_bytes([b[4], b[5]]),
            length: u16::from_le_bytes([b[6], b[7]]),
        }
    }
    pub fn is_in(&self) -> bool {
        self.request_type & 0x80 != 0
    }
}

#[derive(Debug, Clone, Copy, PartialEq, Eq)]
pub enum Event {
    Bind,
    Unbind,
    Enable,
    Disable,
    Setup(Setup),
    Suspend,
    Resume,
}

/// Decode `struct usb_functionfs_event` records; unknown types are skipped.
pub fn parse_events(buf: &[u8]) -> Vec<Event> {
    buf.as_chunks::<EVENT_SIZE>()
        .0
        .iter()
        .filter_map(|e| {
            Some(match e[8] {
                0 => Event::Bind,
                1 => Event::Unbind,
                2 => Event::Enable,
                3 => Event::Disable,
                4 => Event::Setup(Setup::from_bytes(&e[..8])),
                5 => Event::Suspend,
                6 => Event::Resume,
                _ => return None,
            })
        })
        .collect()
}

/// One data endpoint and the `epN` file f_fs creates for it.
#[derive(Debug, Clone, PartialEq, Eq)]
pub struct EpFile {
    pub name: String,
    pub remote: u8,
    pub kind: Transfer,
    pub max_packet: u16,
}

impl EpFile {
    pub fn is_in(&self) -> bool {
        self.remote & 0x80 != 0
    }
}

/// Endpoint files in descriptor order, matching `usbdesc::ffs_descriptors`.
pub fn endpoint_files(alt: &AltSetting) -> Vec<EpFile> {
    alt.endpoints
        .iter()
        .enumerate()
        .map(|(i, e)| EpFile {
            name: format!("ep{}", i + 1),
            remote: e.address,
            kind: e.kind(),
            max_packet: e.max_packet & 0x07FF,
        })
        .collect()
}

/// Translate a SETUP delivered by f_fs into the request for the remote
/// device. None means the target does not exist and the request stalls.
pub fn remote_setup(s: Setup, remote_interface: u8, eps: &[EpFile]) -> Option<Setup> {
    let index = match s.request_type & REQ_RECIP_MASK {
        // f_fs replaced wIndex with the function-local interface number.
        RECIP_INTERFACE if s.index == 0 => remote_interface as u16,
        RECIP_INTERFACE => return None,
        RECIP_ENDPOINT => {
            let i = (s.index as usize).checked_sub(1)?;
            eps.get(i)?.remote as u16
        }
        // Device and other recipients (FUNCTIONFS_ALL_CTRL_RECIP) are
        // passed through unchanged.
        _ => s.index,
    };
    Some(Setup { index, ..s })
}

/// Control transfers on the remote device.
pub trait Control {
    fn control_in(&self, s: Setup) -> rusb::Result<Vec<u8>>;
    fn control_out(&self, s: Setup, data: &[u8]) -> rusb::Result<()>;
}

/// Data transfers on the remote device; a zero timeout waits forever.
pub trait Transfers: Send + Sync {
    fn read(&self, ep: &EpFile, buf: &mut [u8]) -> rusb::Result<usize>;
    fn write(&self, ep: &EpFile, data: &[u8]) -> rusb::Result<usize>;
    fn clear_halt(&self, ep: &EpFile) -> rusb::Result<()>;
}

const CONTROL_TIMEOUT: Duration = Duration::from_secs(5);

impl<T: rusb::UsbContext> Control for rusb::DeviceHandle<T> {
    fn control_in(&self, s: Setup) -> rusb::Result<Vec<u8>> {
        let mut buf = vec![0u8; s.length as usize];
        let n = self.read_control(
            s.request_type,
            s.request,
            s.value,
            s.index,
            &mut buf,
            CONTROL_TIMEOUT,
        )?;
        buf.truncate(n);
        Ok(buf)
    }
    fn control_out(&self, s: Setup, data: &[u8]) -> rusb::Result<()> {
        self.write_control(
            s.request_type,
            s.request,
            s.value,
            s.index,
            data,
            CONTROL_TIMEOUT,
        )
        .map(|_| ())
    }
}

impl<T: rusb::UsbContext> Transfers for rusb::DeviceHandle<T> {
    fn read(&self, ep: &EpFile, buf: &mut [u8]) -> rusb::Result<usize> {
        match ep.kind {
            Transfer::Interrupt => self.read_interrupt(ep.remote, buf, Duration::ZERO),
            _ => self.read_bulk(ep.remote, buf, Duration::ZERO),
        }
    }
    fn write(&self, ep: &EpFile, data: &[u8]) -> rusb::Result<usize> {
        match ep.kind {
            Transfer::Interrupt => self.write_interrupt(ep.remote, data, Duration::ZERO),
            _ => self.write_bulk(ep.remote, data, Duration::ZERO),
        }
    }
    fn clear_halt(&self, ep: &EpFile) -> rusb::Result<()> {
        rusb::DeviceHandle::clear_halt(self, ep.remote)
    }
}

/// ep0 as seen by `answer_setup`, so tests can stand in for the file.
pub trait Ep0 {
    fn read_ep0(&mut self, buf: &mut [u8]) -> io::Result<usize>;
    fn write_ep0(&mut self, data: &[u8]) -> io::Result<usize>;
}

impl Ep0 for File {
    fn read_ep0(&mut self, buf: &mut [u8]) -> io::Result<usize> {
        self.read(buf)
    }
    fn write_ep0(&mut self, data: &[u8]) -> io::Result<usize> {
        self.write(data)
    }
}

/// Stall the pending SETUP: f_fs halts ep0 on I/O in the wrong direction
/// and reports EL2HLT, which is the expected outcome here.
fn stall(ep0: &mut impl Ep0, s: Setup) -> io::Result<()> {
    let r = if s.is_in() {
        ep0.read_ep0(&mut [])
    } else {
        ep0.write_ep0(&[])
    };
    match r {
        Err(e) if e.raw_os_error() != Some(libc::EL2HLT) => Err(e),
        _ => Ok(()),
    }
}

/// Forward one SETUP to the remote device and complete it on ep0.
/// OUT requests with a data stage are acknowledged by f_fs as soon as the
/// data is read, so a remote failure there can no longer stall the host;
/// it is returned for logging only.
pub fn answer_setup(
    ep0: &mut impl Ep0,
    s: Setup,
    remote_interface: u8,
    eps: &[EpFile],
    dev: &impl Control,
) -> io::Result<Option<rusb::Error>> {
    let Some(r) = remote_setup(s, remote_interface, eps) else {
        return stall(ep0, s).map(|_| None);
    };
    if s.is_in() {
        match dev.control_in(r) {
            Ok(data) => {
                let n = data.len().min(s.length as usize);
                ep0.write_ep0(&data[..n])?;
                Ok(None)
            }
            Err(e) => stall(ep0, s).map(|_| Some(e)),
        }
    } else if s.length == 0 {
        match dev.control_out(r, &[]) {
            Ok(()) => ep0.read_ep0(&mut []).map(|_| None),
            Err(e) => stall(ep0, s).map(|_| Some(e)),
        }
    } else {
        let mut buf = vec![0u8; s.length as usize];
        let n = ep0.read_ep0(&mut buf)?;
        Ok(dev.control_out(r, &buf[..n]).err())
    }
}

/// Whether a transfer of `n` bytes read into a `cap`-byte buffer ended on
/// a packet boundary and must be followed by a zero-length packet on the
/// other side. A full buffer means the transfer continues.
pub fn needs_zlp(n: usize, cap: usize, max_packet: u16) -> bool {
    n < cap && max_packet != 0 && n.is_multiple_of(max_packet as usize)
}

/// Read size for one relay step. Neither side's transfer length is known,
/// only its packets, so a read must never wait for more than one packet
/// of the side it reads from: a host that sends exactly one full packet
/// without a zero-length packet would otherwise leave the read pending.
/// Gadget OUT reads take one gadget packet; remote IN reads take one
/// gadget packet too (several full-speed packets at most, ended early by
/// a short one), so a full read maps to a full gadget packet.
fn buffer_size(ep: &EpFile, gadget_max_packet: u16) -> usize {
    let gadget = if gadget_max_packet == 0 {
        ep.max_packet
    } else {
        gadget_max_packet
    };
    if ep.is_in() {
        ep.max_packet.max(gadget).max(1) as usize
    } else {
        gadget.max(1) as usize
    }
}

/// wMaxPacketSize of the gadget endpoint at the current bus speed.
fn gadget_max_packet(f: &File) -> io::Result<u16> {
    let mut d = [0u8; 9];
    // SAFETY: the ioctl writes at most 9 bytes into `d`.
    let r = unsafe { libc::ioctl(f.as_raw_fd(), FUNCTIONFS_ENDPOINT_DESC as _, d.as_mut_ptr()) };
    if r < 0 {
        return Err(io::Error::last_os_error());
    }
    Ok(u16::from_le_bytes([d[4], d[5]]) & 0x07FF)
}

/// Wait for the mounted instance, write descriptors and strings, and mark
/// it ready for the gadget script. Returns ep0, which must stay open.
pub fn prepare(mount: &Path, marker: &Path, speed: Speed, iface: &Interface) -> io::Result<File> {
    let ep0_path = mount.join("ep0");
    let deadline = Instant::now() + Duration::from_secs(10);
    while !ep0_path.exists() {
        if Instant::now() > deadline {
            return Err(io::Error::new(
                io::ErrorKind::TimedOut,
                format!("{} not mounted", mount.display()),
            ));
        }
        thread::sleep(Duration::from_millis(50));
    }
    let mut ep0 = OpenOptions::new().read(true).write(true).open(&ep0_path)?;
    ep0.write_all(&usbdesc::ffs_descriptors(speed, iface))?;
    ep0.write_all(&usbdesc::ffs_strings())?;
    File::create(marker.join("ready"))?;
    Ok(ep0)
}

/// Why the relay stopped; the caller reports it and tears the session down.
#[derive(Debug, Clone, PartialEq, Eq)]
pub enum Stop {
    Remote(String),
    Gadget(String),
}

fn remote_fatal(e: rusb::Error) -> bool {
    matches!(
        e,
        rusb::Error::NoDevice | rusb::Error::Io | rusb::Error::NotFound
    )
}

fn gadget_retry(e: &io::Error) -> bool {
    matches!(
        e.raw_os_error(),
        Some(libc::ESHUTDOWN) | Some(libc::EINTR) | Some(libc::EAGAIN)
    )
}

/// Remote IN endpoint -> gadget epfile.
fn pump_in(dev: &dyn Transfers, ep: &EpFile, mut file: File) -> Stop {
    loop {
        let mp = gadget_max_packet(&file).unwrap_or(ep.max_packet);
        let mut buf = vec![0u8; buffer_size(ep, mp)];
        let n = match dev.read(ep, &mut buf) {
            Ok(n) => n,
            Err(rusb::Error::Pipe) => {
                let _ = dev.clear_halt(ep);
                continue;
            }
            Err(e) if remote_fatal(e) => return Stop::Remote(format!("{}: {e}", ep.name)),
            Err(_) => continue,
        };
        // n == 0 is a remote zero-length packet: one empty write relays it.
        let r = file.write(&buf[..n]).and_then(|_| {
            if n > 0 && needs_zlp(n, buf.len(), mp) {
                file.write(&[])
            } else {
                Ok(0)
            }
        });
        match r {
            Ok(_) => {}
            // Disabled mid-transfer: the data is dropped, as on a bus reset.
            Err(e) if gadget_retry(&e) => {}
            Err(e) => return Stop::Gadget(format!("{}: {e}", ep.name)),
        }
    }
}

/// Gadget epfile -> remote OUT endpoint.
fn pump_out(dev: &dyn Transfers, ep: &EpFile, mut file: File) -> Stop {
    loop {
        let mp = gadget_max_packet(&file).unwrap_or(ep.max_packet);
        let mut buf = vec![0u8; buffer_size(ep, mp)];
        let n = match file.read(&mut buf) {
            Ok(n) => n,
            Err(e) if gadget_retry(&e) => continue,
            Err(e) => return Stop::Gadget(format!("{}: {e}", ep.name)),
        };
        let mut chunks = vec![&buf[..n]];
        if n > 0 && needs_zlp(n, buf.len(), ep.max_packet) {
            chunks.push(&[]);
        }
        for chunk in chunks {
            match dev.write(ep, chunk) {
                Ok(_) => {}
                Err(rusb::Error::Pipe) => {
                    let _ = dev.clear_halt(ep);
                }
                Err(e) if remote_fatal(e) => return Stop::Remote(format!("{}: {e}", ep.name)),
                Err(_) => {}
            }
        }
    }
}

/// Start one relay thread per data endpoint, then answer ep0 events on the
/// calling thread. Returns when ep0 fails or a relay thread stops; relay
/// threads blocked in I/O end with the process.
pub fn serve<D>(
    mut ep0: File,
    mount: &Path,
    alt: &AltSetting,
    remote_interface: u8,
    dev: Arc<D>,
    stopped: Sender<Stop>,
) -> Stop
where
    D: Control + Transfers + 'static,
{
    let eps = endpoint_files(alt);
    for ep in eps.clone() {
        let path: PathBuf = mount.join(&ep.name);
        let file = OpenOptions::new()
            .read(!ep.is_in())
            .write(ep.is_in())
            .open(&path);
        let file = match file {
            Ok(f) => f,
            Err(e) => return Stop::Gadget(format!("{}: {e}", path.display())),
        };
        let dev = dev.clone();
        let stopped = stopped.clone();
        thread::spawn(move || {
            let why = if ep.is_in() {
                pump_in(dev.as_ref(), &ep, file)
            } else {
                pump_out(dev.as_ref(), &ep, file)
            };
            let _ = stopped.send(why);
        });
    }
    let mut buf = [0u8; EVENT_SIZE * 4];
    loop {
        let n = match ep0.read(&mut buf) {
            Ok(n) => n,
            Err(e) if gadget_retry(&e) => continue,
            Err(e) => return Stop::Gadget(format!("ep0: {e}")),
        };
        for ev in parse_events(&buf[..n]) {
            if let Event::Setup(s) = ev {
                match answer_setup(&mut ep0, s, remote_interface, &eps, dev.as_ref()) {
                    Ok(Some(e)) if remote_fatal(e) => return Stop::Remote(format!("ep0: {e}")),
                    Ok(_) => {}
                    Err(e) if gadget_retry(&e) => {}
                    Err(e) => return Stop::Gadget(format!("ep0: {e}")),
                }
            }
        }
    }
}

#[cfg(test)]
mod tests {
    use super::*;
    use std::cell::RefCell;

    fn alt(endpoints: &[(u8, u8, u16)]) -> AltSetting {
        AltSetting {
            alt: 0,
            class: 0xFF,
            subclass: 0,
            protocol: 0,
            endpoints: endpoints
                .iter()
                .map(|&(address, attributes, max_packet)| usbdesc::Endpoint {
                    address,
                    attributes,
                    max_packet,
                    interval: 1,
                })
                .collect(),
            extra: Vec::new(),
        }
    }

    fn setup(request_type: u8, index: u16, length: u16) -> Setup {
        Setup {
            request_type,
            request: 0x01,
            value: 0x0203,
            index,
            length,
        }
    }

    #[test]
    fn endpoint_file_order_matches_descriptors() {
        let a = alt(&[(0x83, 2, 512), (0x02, 2, 512), (0x81, 3, 0x0840)]);
        let eps = endpoint_files(&a);
        let names: Vec<_> = eps.iter().map(|e| (e.name.as_str(), e.remote)).collect();
        assert_eq!(names, [("ep1", 0x83), ("ep2", 0x02), ("ep3", 0x81)]);
        assert_eq!(eps[2].kind, Transfer::Interrupt);
        assert_eq!(eps[2].max_packet, 0x40); // transaction bits masked off
        assert!(eps[0].is_in() && !eps[1].is_in());

        // the same order as the endpoint descriptors in the f_fs blob
        let iface = Interface {
            number: 4,
            alts: vec![a],
        };
        let blob = usbdesc::ffs_descriptors(Speed::High, &iface);
        let addrs: Vec<u8> = blob
            .windows(3)
            .filter(|w| w[0] == 7 && w[1] == 0x05)
            .map(|w| w[2])
            .take(3)
            .collect();
        assert_eq!(addrs, [0x83, 0x02, 0x81]);
    }

    #[test]
    fn windex_maps_back_to_remote_interface() {
        let eps = endpoint_files(&alt(&[(0x83, 2, 64), (0x02, 2, 64)]));
        // class request to interface 0 of the function -> remote interface 4
        let r = remote_setup(setup(0x21, 0, 0), 4, &eps).unwrap();
        assert_eq!(r.index, 4);
        assert_eq!((r.request, r.value), (0x01, 0x0203));
        // any other local interface number does not exist
        assert_eq!(remote_setup(setup(0x21, 1, 0), 4, &eps), None);
        // endpoint recipient: wIndex is the 1-based epfile index
        assert_eq!(
            remote_setup(setup(0x02, 1, 0), 4, &eps).unwrap().index,
            0x83
        );
        assert_eq!(
            remote_setup(setup(0x82, 2, 0), 4, &eps).unwrap().index,
            0x02
        );
        assert_eq!(remote_setup(setup(0x02, 0, 0), 4, &eps), None);
        assert_eq!(remote_setup(setup(0x02, 3, 0), 4, &eps), None);
        // device-recipient vendor request passes through unchanged
        assert_eq!(
            remote_setup(setup(0xC0, 0x1234, 8), 4, &eps).unwrap().index,
            0x1234
        );
    }

    #[test]
    fn events_decode_in_order() {
        let mut buf = Vec::new();
        let mut ev = |raw: [u8; 8], ty: u8| {
            buf.extend_from_slice(&raw);
            buf.extend_from_slice(&[ty, 0, 0, 0]);
        };
        ev([0; 8], 0);
        ev([0; 8], 2);
        ev([0xA1, 0x01, 0x00, 0x01, 0x00, 0x00, 0x40, 0x00], 4);
        ev([0; 8], 9); // unknown type
        ev([0; 8], 3);
        let got = parse_events(&buf);
        assert_eq!(
            got,
            [
                Event::Bind,
                Event::Enable,
                Event::Setup(Setup {
                    request_type: 0xA1,
                    request: 0x01,
                    value: 0x0100,
                    index: 0,
                    length: 64
                }),
                Event::Disable
            ]
        );
        // a trailing partial record is ignored
        assert_eq!(parse_events(&buf[..EVENT_SIZE + 5]), [Event::Bind]);
    }

    #[derive(Default)]
    struct FakeEp0 {
        out_data: Vec<u8>,
        ops: Vec<String>,
    }

    impl Ep0 for FakeEp0 {
        fn read_ep0(&mut self, buf: &mut [u8]) -> io::Result<usize> {
            self.ops.push(format!("read {}", buf.len()));
            let n = buf.len().min(self.out_data.len());
            buf[..n].copy_from_slice(&self.out_data[..n]);
            Ok(n)
        }
        fn write_ep0(&mut self, data: &[u8]) -> io::Result<usize> {
            self.ops.push(format!("write {data:?}"));
            Ok(data.len())
        }
    }

    #[derive(Default)]
    struct FakeDev {
        fail: Option<rusb::Error>,
        reply: Vec<u8>,
        seen: RefCell<Vec<(Setup, Vec<u8>)>>,
    }

    impl Control for FakeDev {
        fn control_in(&self, s: Setup) -> rusb::Result<Vec<u8>> {
            self.seen.borrow_mut().push((s, Vec::new()));
            self.fail.map_or(Ok(self.reply.clone()), Err)
        }
        fn control_out(&self, s: Setup, data: &[u8]) -> rusb::Result<()> {
            self.seen.borrow_mut().push((s, data.to_vec()));
            self.fail.map_or(Ok(()), Err)
        }
    }

    #[test]
    fn control_in_replies_with_remote_data_or_stalls() {
        let eps = endpoint_files(&alt(&[(0x81, 2, 64)]));
        let dev = FakeDev {
            reply: vec![1, 2, 3, 4],
            ..Default::default()
        };
        let mut ep0 = FakeEp0::default();
        // wLength 2: the reply is cut to the host's buffer
        let r = answer_setup(&mut ep0, setup(0xA1, 0, 2), 7, &eps, &dev).unwrap();
        assert_eq!(r, None);
        assert_eq!(ep0.ops, ["write [1, 2]"]);
        assert_eq!(dev.seen.borrow()[0].0.index, 7);

        let dev = FakeDev {
            fail: Some(rusb::Error::Pipe),
            ..Default::default()
        };
        let mut ep0 = FakeEp0::default();
        let r = answer_setup(&mut ep0, setup(0xA1, 0, 8), 7, &eps, &dev).unwrap();
        assert_eq!(r, Some(rusb::Error::Pipe));
        assert_eq!(ep0.ops, ["read 0"]); // wrong-direction read stalls
    }

    #[test]
    fn control_out_forwards_data_and_status() {
        let eps = endpoint_files(&alt(&[(0x81, 2, 64)]));
        // no data stage: forward first, then complete the status stage
        let dev = FakeDev::default();
        let mut ep0 = FakeEp0::default();
        answer_setup(&mut ep0, setup(0x21, 0, 0), 7, &eps, &dev).unwrap();
        assert_eq!(ep0.ops, ["read 0"]);
        assert_eq!(dev.seen.borrow().len(), 1);

        // remote refuses: stall with a wrong-direction write
        let dev = FakeDev {
            fail: Some(rusb::Error::Pipe),
            ..Default::default()
        };
        let mut ep0 = FakeEp0::default();
        answer_setup(&mut ep0, setup(0x21, 0, 0), 7, &eps, &dev).unwrap();
        assert_eq!(ep0.ops, ["write []"]);

        // data stage: read the host data, then forward it
        let dev = FakeDev::default();
        let mut ep0 = FakeEp0 {
            out_data: vec![9, 8, 7],
            ..Default::default()
        };
        answer_setup(&mut ep0, setup(0x21, 0, 3), 7, &eps, &dev).unwrap();
        assert_eq!(ep0.ops, ["read 3"]);
        assert_eq!(dev.seen.borrow()[0].1, [9, 8, 7]);

        // unknown endpoint: stalled without touching the remote device
        let dev = FakeDev::default();
        let mut ep0 = FakeEp0::default();
        answer_setup(&mut ep0, setup(0x02, 5, 0), 7, &eps, &dev).unwrap();
        assert_eq!(ep0.ops, ["write []"]);
        assert!(dev.seen.borrow().is_empty());
    }

    #[test]
    fn zero_length_packet_marks_transfer_end_on_packet_boundary() {
        // a short gadget packet that is whole remote packets: transfer ended
        assert!(needs_zlp(128, 512, 64));
        assert!(needs_zlp(64, 512, 64));
        // a short last packet already ends the transfer
        assert!(!needs_zlp(100, 512, 64));
        // a full buffer means more data may follow
        assert!(!needs_zlp(512, 512, 64));
        assert!(!needs_zlp(512, 512, 512));
        // a 64-byte full-speed transfer relayed to a 512-byte high-speed
        // endpoint is already short there
        assert!(!needs_zlp(64, 512, 512));
        // a zero-length transfer is itself the marker
        assert!(needs_zlp(0, 512, 512));
    }

    #[test]
    fn relay_reads_never_wait_past_one_packet() {
        let bulk = |remote: u8, max_packet: u16| EpFile {
            name: "ep1".into(),
            remote,
            kind: Transfer::Bulk,
            max_packet,
        };
        // gadget OUT: one gadget packet, whatever the remote packet size
        assert_eq!(buffer_size(&bulk(0x02, 64), 512), 512);
        assert_eq!(buffer_size(&bulk(0x02, 512), 64), 64);
        // remote IN: one gadget packet, or one remote packet if larger
        assert_eq!(buffer_size(&bulk(0x82, 64), 512), 512);
        assert_eq!(buffer_size(&bulk(0x82, 512), 64), 512);
        // gadget packet size unknown: fall back to the remote one
        assert_eq!(buffer_size(&bulk(0x02, 64), 0), 64);
    }
}
