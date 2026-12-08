//! HID relay: interrupt endpoints of the imported device and `/dev/hidgN`.
//!
//! Two threads per interface: one polls interrupt IN and writes reports to
//! `/dev/hidgN`, one reads `/dev/hidgN` and sends reports to the device. Both
//! ends block in the kernel (`f_hid` transfers, libusb timeouts), so nothing
//! busy-waits. Diagnostics go to stderr; stdout is the kvmd protocol.

use rusb::{Context, DeviceHandle, Direction, Recipient, RequestType};
use std::fs::File;
use std::io::{self, ErrorKind, Read, Write};
use std::os::fd::AsRawFd;
use std::sync::atomic::{AtomicBool, Ordering};
use std::sync::{Arc, Mutex, MutexGuard};
use std::thread::{self, JoinHandle};
use std::time::Duration;

/// Interrupt IN reads wait without a timeout. Cancelling a transfer on a
/// vhci_hcd device is asynchronous: a report the remote device sends before
/// the UNLINK reaches it still completes the cancelled transfer, libusb then
/// reports a timeout and rusb drops the bytes. A 100 ms poll lost CTAPHID
/// replies that way in the QEMU smoke. The thread ends with the process.
const IN_TIMEOUT: Duration = Duration::ZERO;
/// A stalled or vanished device must not hold a thread forever.
const OUT_TIMEOUT: Duration = Duration::from_millis(2000);
const CTRL_TIMEOUT: Duration = Duration::from_millis(1000);
/// How often the relay asks the gadget whether the host configured it.
const HOST_POLL: Duration = Duration::from_millis(100);

// ch9.h and HID 1.11 §7.2: GET_DESCRIPTOR(Report), SET_REPORT(Output).
const GET_DESCRIPTOR: u8 = 0x06;
const SET_REPORT: u8 = 0x09;
// wValue high byte: 1 input, 2 output, 3 feature (usbhid uses `(rtype + 1) << 8`).
const REPORT_OUTPUT: u16 = 2;
const DT_HID: u8 = 0x21;
const DT_REPORT: u8 = 0x22;

// Short item prefix (include/linux/hid.h): type = bits 3:2 (0 main, 1 global,
// 2 local), tag = bits 7:4. Report ID is global item tag 8, so `85 <id>`.
const ITEM_TYPE_MASK: u8 = 0x0C;
const ITEM_TYPE_GLOBAL: u8 = 0x04;
const ITEM_TAG_SHIFT: u8 = 4;
// A tag nibble of 0xF marks a long item: prefix byte, data length, long tag,
// then that much data (`fetch_item` in drivers/hid/hid-core.c).
const ITEM_TAG_LONG: u8 = 0x0F;
// Short item data bytes by size nibble: `BIT(b & 3) >> 1` in fetch_item().
const ITEM_SIZES: [usize; 4] = [0, 1, 2, 4];
const TAG_REPORT_ID: u8 = 8;

/// Why the run is ending, recorded by the first thread that fails.
pub struct Halt {
    stopped: AtomicBool,
    reason: Mutex<Option<&'static str>>,
}

impl Halt {
    pub fn new() -> Self {
        Halt {
            stopped: AtomicBool::new(false),
            reason: Mutex::new(None),
        }
    }

    pub fn stopped(&self) -> bool {
        self.stopped.load(Ordering::SeqCst)
    }

    /// Asks every thread to wind down, keeping the first reason.
    pub fn stop(&self, reason: &'static str) {
        if !self.stopped.swap(true, Ordering::SeqCst) {
            *self.lock() = Some(reason);
        }
    }

    pub fn reason(&self) -> Option<&'static str> {
        *self.lock()
    }

    fn lock(&self) -> MutexGuard<'_, Option<&'static str>> {
        self.reason.lock().unwrap_or_else(|e| e.into_inner())
    }
}

/// One HID interface of the imported device, wired to its `/dev/hidgN`.
pub struct Link {
    pub interface: u8,
    pub in_ep: u8,
    pub in_size: u16,
    /// `None` when the remote interface has no OUT endpoint: reports the host
    /// sends then reach `f_hid` as SET_REPORT and are forwarded over control.
    pub out_ep: Option<u8>,
    pub report_len: u16,
    /// The report descriptor declares Report ID items, so a report delivered
    /// over control starts with its report ID (see `set_report`).
    pub report_ids: bool,
    pub hidg: File,
}

/// Fields shared by the two threads of one link.
#[derive(Clone, Copy)]
struct Endpoints {
    interface: u8,
    in_ep: u8,
    in_size: u16,
    out_ep: Option<u8>,
    report_len: u16,
    report_ids: bool,
}

impl Endpoints {
    fn of(link: &Link) -> Self {
        Endpoints {
            interface: link.interface,
            in_ep: link.in_ep,
            in_size: link.in_size,
            out_ep: link.out_ep,
            report_len: link.report_len,
            report_ids: link.report_ids,
        }
    }
}

/// One relay thread's state. Each thread has its own file on the same node,
/// because `Read` and `Write` both take `&mut self`.
struct Job {
    ep: Endpoints,
    hidg: File,
    handle: Arc<DeviceHandle<Context>>,
    halt: Arc<Halt>,
}

/// Spawns both directions of every link, or reports why the relay cannot run.
/// The caller must not announce `running` after an error, and threads end once
/// `halt` is set, at the latest when the process exits.
pub fn start(
    links: Vec<Link>,
    handle: Arc<DeviceHandle<Context>>,
    halt: Arc<Halt>,
) -> Result<Vec<JoinHandle<()>>, &'static str> {
    let mut threads = Vec::new();
    for link in links {
        // `File::try_clone` duplicates the descriptor, so the two threads each
        // own one and neither shares a mutable reference with the other.
        let for_reader = match link.hidg.try_clone() {
            Ok(file) => file,
            Err(e) => {
                eprintln!("hidg clone failed: {e}");
                halt.stop("hidg");
                return Err("hidg");
            }
        };
        let ep = Endpoints::of(&link);
        for (hidg, relay) in [
            (link.hidg, device_to_hidg as fn(&mut Job)),
            (for_reader, hidg_to_device as fn(&mut Job)),
        ] {
            let mut job = Job {
                ep,
                hidg,
                handle: Arc::clone(&handle),
                halt: Arc::clone(&halt),
            };
            // A thread we cannot start is a relay that does not run: fail here
            // rather than report `running` and die on the first report.
            match thread::Builder::new().spawn(move || relay(&mut job)) {
                Ok(joined) => threads.push(joined),
                Err(e) => {
                    eprintln!("start relay thread: {e}");
                    halt.stop("start");
                    return Err("start");
                }
            }
        }
    }
    Ok(threads)
}

/// Waits until `f_hid` can take a write on this node, and returns false when
/// the run ended first.
///
/// `f_hid_bind()` sets `write_pending` and leaves `req == NULL`; only
/// `hidg_set_alt()` queues the request and clears it, and `f_hidg_poll()`
/// reports `POLLOUT` exactly then. A write before that answers `ESHUTDOWN`
/// (`f_hidg_write`), and `composite.c` publishes `USB_STATE_CONFIGURED` before
/// it calls `set_alt()`, so an UDC that already reads `configured` is not yet
/// proof of a writable node. A target PC that is switched off must not roll the
/// session back (design 5.4), so this waits instead of failing.
fn wait_for_host(halt: &Halt, hidg: &File) -> bool {
    let mut polled = libc::pollfd {
        fd: hidg.as_raw_fd(),
        events: libc::POLLOUT,
        revents: 0,
    };
    while !halt.stopped() {
        polled.revents = 0;
        let ready = unsafe { libc::poll(&mut polled, 1, HOST_POLL.as_millis() as libc::c_int) };
        if ready > 0 {
            // Error conditions dominate readiness: `POLLERR`, `POLLHUP` or
            // `POLLNVAL` mean the node cannot carry reports any more, even
            // where the kernel also sets the `POLLOUT` bit while reporting
            // them (pipes with one opener left do exactly that).
            if polled.revents & (libc::POLLERR | libc::POLLHUP | libc::POLLNVAL) != 0 {
                eprintln!("hidg poll reported {:#x}", polled.revents);
                halt.stop("hidg");
                return false;
            }
            if polled.revents & libc::POLLOUT != 0 {
                return true;
            }
            // Wake-up we asked for but cannot act on: treat it as spurious.
            continue;
        }
        if ready == 0 {
            continue; // Nothing queued yet; the host has not configured this one.
        }
        let error = io::Error::last_os_error();
        if error.raw_os_error() == Some(libc::EINTR) {
            continue; // A signal is not a gadget failure; the halt check follows.
        }
        eprintln!("hidg poll failed: {error}");
        halt.stop("hidg");
        return false;
    }
    false
}

/// Interrupt IN of the device -> `/dev/hidgN` (f_hid forwards it to the host).
fn device_to_hidg(job: &mut Job) {
    if !wait_for_host(&job.halt, &job.hidg) {
        return;
    }
    let mut buf = vec![0u8; usize::from(job.ep.in_size.max(1))];
    while !job.halt.stopped() {
        let n = match job
            .handle
            .read_interrupt(job.ep.in_ep, &mut buf, IN_TIMEOUT)
        {
            Ok(n) => n,
            // Not expected without a timeout; read again.
            Err(rusb::Error::Timeout) => continue,
            Err(e) => {
                eprintln!("interrupt IN {:#04x} failed: {e}", job.ep.in_ep);
                job.halt.stop("libusb");
                return;
            }
        };
        if let Err(e) = write_report(&mut job.hidg, &buf[..n]) {
            eprintln!("hidg write failed: {e}");
            job.halt.stop("hidg");
            return;
        }
    }
}

/// `/dev/hidgN` (reports from the host) -> interrupt OUT, or SET_REPORT when
/// the relayed interface has no OUT endpoint.
fn hidg_to_device(job: &mut Job) {
    let mut buf = vec![0u8; usize::from(job.ep.report_len.max(1))];
    loop {
        if job.halt.stopped() {
            return;
        }
        let n = match job.hidg.read(&mut buf) {
            Ok(0) => continue,
            Ok(n) => n,
            Err(e) if e.kind() == ErrorKind::Interrupted => continue,
            Err(e) => {
                eprintln!("hidg read failed: {e}");
                job.halt.stop("hidg");
                return;
            }
        };
        let sent = match job.ep.out_ep {
            Some(ep) => job.handle.write_interrupt(ep, &buf[..n], OUT_TIMEOUT),
            None => set_report(&job.handle, job.ep.interface, &buf[..n], job.ep.report_ids),
        };
        match sent {
            Ok(sent) if full_transfer(sent, &buf[..n]) => {}
            Ok(sent) => {
                eprintln!(
                    "interface {} took {sent} of {n} report bytes",
                    job.ep.interface
                );
                job.halt.stop("libusb");
                return;
            }
            Err(e) => {
                eprintln!("report for interface {} failed: {e}", job.ep.interface);
                job.halt.stop("libusb");
                return;
            }
        }
    }
}

/// Writes one report. `f_hid` silently truncates a write to `report_length`,
/// so a short write means the report did not fit and is not relayed.
fn write_report(hidg: &mut File, report: &[u8]) -> std::io::Result<()> {
    if hidg.write(report)? != report.len() {
        return Err(ErrorKind::WriteZero.into());
    }
    Ok(())
}

/// Rebuilds the SET_REPORT the gadget's control endpoint received.
///
/// `f_hid` hands us the data stage verbatim and drops `wValue`, so the report
/// type is rebuilt here and, for numbered reports, the ID is taken back out of
/// payload byte 0: that is what usbhid sends (`hid_output_report()` prepends the
/// ID and `usbhid_set_raw_report()` keeps it in the data stage).
fn set_report(
    handle: &DeviceHandle<Context>,
    interface: u8,
    report: &[u8],
    report_ids: bool,
) -> rusb::Result<usize> {
    handle.write_control(
        rusb::request_type(Direction::Out, RequestType::Class, Recipient::Interface),
        SET_REPORT,
        set_report_value(report, report_ids),
        u16::from(interface),
        report,
        CTRL_TIMEOUT,
    )
}

/// `wValue` of a SET_REPORT: the output report type and the report ID.
fn set_report_value(report: &[u8], report_ids: bool) -> u16 {
    let id = if report_ids {
        u16::from(*report.first().unwrap_or(&0))
    } else {
        0
    };
    (REPORT_OUTPUT << 8) | id
}

/// Checks a GET_DESCRIPTOR(Report) answer against the declared length.
/// A short answer would be published as a broken report descriptor.
fn check_report_desc(got: &[u8], declared: usize) -> rusb::Result<Vec<u8>> {
    if got.len() != declared {
        eprintln!(
            "GET_DESCRIPTOR(Report) answered {} of the {declared} declared bytes",
            got.len()
        );
        return Err(rusb::Error::Io);
    }
    Ok(got.to_vec())
}

/// True when the device took the whole report. A short interrupt OUT or
/// SET_REPORT data stage means the report did not reach the device, and the
/// host's write must be treated as failed.
fn full_transfer(sent: usize, report: &[u8]) -> bool {
    sent == report.len()
}

/// `wDescriptorLength` of the interface's HID 0x21 functional descriptor.
///
/// HID 1.11 §6.4.5: bLength, bDescriptorType, bcdHID, bCountryCode,
/// bNumDescriptors, then that many (bDescriptorType, wDescriptorLength)
/// entries. `bLength` grows with the entries, so the Report descriptor is
/// found by searching them for type 0x22 instead of assuming one at byte 6.
pub fn report_desc_len(extra: &[u8]) -> Option<usize> {
    let mut pos = 0;
    while pos + 2 <= extra.len() {
        let len = usize::from(extra[pos]);
        if len < 2 || extra.len() - pos < len {
            break; // Nothing trustworthy behind a truncated descriptor.
        }
        if extra[pos + 1] == DT_HID {
            if let Some(found) = hid_report_len(&extra[pos + 2..pos + len]) {
                return Some(found);
            }
        }
        pos += len;
    }
    None
}

/// The Report descriptor length inside a HID class descriptor, given as the
/// bytes after its bLength and bDescriptorType.
fn hid_report_len(body: &[u8]) -> Option<usize> {
    // bcdHID (2), bCountryCode (1), bNumDescriptors (1), then three bytes each.
    let entries = usize::from(*body.get(3)?);
    if body.len() < 4 + entries.checked_mul(3)? {
        return None; // It promises more entries than the block actually holds.
    }
    let mut at = 4;
    for _ in 0..entries {
        let entry = &body[at..at + 3];
        if entry[0] == DT_REPORT {
            let len = u16::from_le_bytes([entry[1], entry[2]]);
            return (len > 0).then_some(usize::from(len));
        }
        at += 3;
    }
    None
}

/// Reads one interface's HID report descriptor with GET_DESCRIPTOR(Report).
/// Every interface we relay has a single report descriptor, so index 0.
pub fn read_report_desc(
    handle: &DeviceHandle<Context>,
    interface: u8,
    len: usize,
) -> rusb::Result<Vec<u8>> {
    let mut desc = vec![0u8; len];
    let n = handle.read_control(
        rusb::request_type(Direction::In, RequestType::Standard, Recipient::Interface),
        GET_DESCRIPTOR,
        u16::from(DT_REPORT) << 8,
        u16::from(interface),
        &mut desc,
        CTRL_TIMEOUT,
    )?;
    check_report_desc(&desc[..n], len)
}

/// True when the report descriptor declares a numbered report, i.e. every
/// report starts with its ID.
pub fn declares_report_ids(desc: &[u8]) -> bool {
    let mut pos = 0;
    while pos < desc.len() {
        let head = desc[pos];
        pos += 1;
        let tag = head >> ITEM_TAG_SHIFT;
        if tag == ITEM_TAG_LONG {
            // Long item: a data length, its own tag, then that much data.
            let Some(&size) = desc.get(pos) else { break };
            let skip = 2 + usize::from(size);
            if desc.len() - pos < skip {
                break; // A truncated item declares nothing.
            }
            pos += skip;
            continue;
        }
        // Short item data: 0, 1, 2 or (size nibble 3) 4 bytes.
        let size = ITEM_SIZES[usize::from(head & 0x03)];
        if desc.len() - pos < size {
            break; // A truncated item declares nothing.
        }
        // Report ID 0 means unnumbered, so a data-less item names no report.
        if size > 0
            && head & ITEM_TYPE_MASK == ITEM_TYPE_GLOBAL
            && tag == TAG_REPORT_ID
            && desc[pos] != 0
        {
            return true;
        }
        pos += size;
    }
    false
}

#[cfg(test)]
mod tests {
    use super::*;
    use std::os::fd::FromRawFd;
    use std::sync::mpsc;

    #[test]
    fn hid_descriptor_length_is_read() {
        // HID 1.11 class descriptor: bLength 9, type 0x21, wDescriptorLength 62.
        let extra = [9, DT_HID, 0x11, 1, 0, 1, 0x22, 62, 0];
        assert_eq!(report_desc_len(&extra), Some(62));
        // A CDC-style descriptor the parser kept is skipped; the HID one wins.
        let two = [
            7, 0x24, 0, 0, 0, 0, 0, 9, DT_HID, 0x11, 1, 0, 1, 0x22, 30, 0,
        ];
        assert_eq!(report_desc_len(&two), Some(30));
        // bNumDescriptors may name more than one descriptor and bLength grows
        // with them: the entries are searched for type 0x22.
        let entries = [12, DT_HID, 0x11, 0x01, 0, 2, 0x23, 0, 0, 0x22, 44, 0];
        assert_eq!(report_desc_len(&entries), Some(44));
        // A longer bLength than the entry it holds is still read.
        let padded = [10, DT_HID, 0x11, 0x01, 0, 1, 0x22, 62, 0, 0];
        assert_eq!(report_desc_len(&padded), Some(62));
        // bNumDescriptors promising more entries than bLength holds is broken.
        assert_eq!(report_desc_len(&[9, DT_HID, 0x11, 1, 0, 2, 0x22, 62]), None);
        assert_eq!(
            report_desc_len(&[12, DT_HID, 0x11, 1, 0, 3, 0x22, 62, 0, 0x23, 0, 0]),
            None
        );
        // Missing, zero-length or truncated descriptors give no length.
        assert_eq!(report_desc_len(&[]), None);
        assert_eq!(report_desc_len(&[9, DT_HID, 0, 0, 0, 0, 0, 0, 0]), None);
        assert_eq!(report_desc_len(&[9, DT_HID, 0, 0, 0]), None);
    }

    #[test]
    fn report_ids_are_detected() {
        // FIDO U2F collection: global, local and main items, no Report ID.
        let no_ids = [
            0x06, 0xD0, 0xF1, 0x09, 0x01, 0xA1, 0x01, 0x09, 0x20, 0x15, 0x00, 0x26, 0xFF, 0x00,
            0x75, 0x08, 0x95, 0x40, 0x81, 0x02, 0x09, 0x21, 0x91, 0x02, 0xC0,
        ];
        assert!(!declares_report_ids(&no_ids));
        // The same collection with Report ID 2 (`85 02`) after the collection.
        let mut with_ids = no_ids.to_vec();
        with_ids.splice(7..7, [0x85, 0x02]);
        assert!(declares_report_ids(&with_ids));
        // Empty and truncated descriptors declare nothing.
        assert!(!declares_report_ids(&[]));
        assert!(!declares_report_ids(&[0x85]));
        // A Report ID item without a data byte names nothing (fetch_item gives
        // it size 0, so the parser sees report ID 0, i.e. unnumbered).
        assert!(!declares_report_ids(&[0x84, 0x81, 0x02]));
        // A long item is a prefix byte with tag 0xF, a data length, its own tag
        // and then that much data (`fetch_item` in drivers/hid/hid-core.c). Here
        // the long item's data starts with 85 01, which is not a Report ID item.
        assert!(!declares_report_ids(&[0xFE, 0x00, 0x85, 0x01, 0x81, 0x02]));
        // The same long item with two data bytes, followed by a real Report ID.
        assert!(declares_report_ids(&[
            0xFE, 0x02, 0x85, 0xAA, 0xBB, 0x85, 0x03, 0x81, 0x02
        ]));
        // A long item whose declared data is cut short declares nothing.
        assert!(!declares_report_ids(&[0xFE, 0x04, 0x85, 0xAA]));
        // Any other long-item prefix (tag 0xF) is skipped the same way.
        assert!(!declares_report_ids(&[
            0xFF, 0x02, 0x01, 0x85, 0x02, 0x81, 0x02
        ]));
    }

    #[test]
    fn short_report_descriptor_is_rejected() {
        let full = [0x05u8; 64];
        assert_eq!(check_report_desc(&full, 64).unwrap().len(), 64);
        // GET_DESCRIPTOR answered less than the class descriptor declared, so
        // the published descriptor would be truncated: refuse it.
        assert!(check_report_desc(&[0x05; 63], 64).is_err());
        assert!(check_report_desc(&[], 64).is_err());
    }

    #[test]
    fn short_out_transfer_is_an_error() {
        let report = [0u8; 64];
        assert!(full_transfer(64, &report));
        // A short interrupt OUT or SET_REPORT data stage means the report did
        // not reach the device, which the host must learn about.
        assert!(!full_transfer(63, &report));
        assert!(!full_transfer(0, &report));
        assert!(!full_transfer(65, &report));
    }

    #[test]
    fn set_report_value_is_output_type_plus_report_id() {
        // Unnumbered reports: type 2 in the high byte, ID 0, payload untouched.
        assert_eq!(set_report_value(&[0x01, 0x02], false), 0x0200);
        // Numbered reports: usbhid repeats the ID as payload byte 0.
        assert_eq!(set_report_value(&[0x07, 0x00], true), 0x0207);
        // An empty payload cannot name an ID.
        assert_eq!(set_report_value(&[], true), 0x0200);
    }

    /// `/dev/hidgN` stand-in: a pipe, so the write end can be made ready or
    /// not-ready on demand. Returns (reader, writer).
    fn pipe_node() -> (File, File) {
        let mut fds = [0 as libc::c_int; 2];
        assert_eq!(unsafe { libc::pipe(fds.as_mut_ptr()) }, 0);
        unsafe { (File::from_raw_fd(fds[0]), File::from_raw_fd(fds[1])) }
    }

    /// Fills the write end: while the reader stays open and nothing drains,
    /// `POLLOUT` stays clear, the way `f_hid` is between bind (no request
    /// queued) and `hidg_set_alt()`.
    fn fill(writer: &mut File) -> usize {
        assert_eq!(
            unsafe { libc::fcntl(writer.as_raw_fd(), libc::F_SETFL, libc::O_NONBLOCK) },
            0
        );
        let page = [0u8; 4096];
        let mut filled = 0;
        loop {
            match writer.write(&page) {
                Ok(n) => {
                    assert_ne!(n, 0);
                    filled += n;
                }
                Err(e) if e.kind() == ErrorKind::WouldBlock => return filled,
                Err(e) => panic!("fill pipe: {e}"),
            }
        }
    }

    #[test]
    fn relay_waits_for_first_host_configuration_without_failing() {
        // The node is open but not writable yet, and the run ends: the wait
        // gives up without recording a relay failure, so the session keeps
        // its own reason.
        let (_reader, mut writer) = pipe_node();
        fill(&mut writer);
        let halt = Arc::new(Halt::new());
        let ending_halt = Arc::clone(&halt);
        let ending = thread::spawn(move || {
            thread::sleep(Duration::from_millis(20));
            ending_halt.stop("stdin");
        });
        assert!(!wait_for_host(&halt, &writer));
        ending.join().unwrap();
        assert_eq!(halt.reason(), Some("stdin"));

        // The gadget is bound, but the node only turns writable once the host
        // configures it (`hidg_set_alt` queues the request): the wait releases
        // exactly when writing would succeed, and nothing failed meanwhile.
        // A full pipe stands in for the unconfigured node.
        let (mut reader, mut writer) = pipe_node();
        let filled = fill(&mut writer);
        let halt = Arc::new(Halt::new());
        let waiting_halt = Arc::clone(&halt);
        let (send, ready) = mpsc::channel();
        let waiting = thread::spawn(move || {
            let _ = send.send(wait_for_host(&waiting_halt, &writer));
        });
        assert_eq!(
            ready.recv_timeout(Duration::from_millis(20)),
            Err(mpsc::RecvTimeoutError::Timeout)
        );
        // Draining the pipe frees complete slots. Keep the read end open
        // until the waiter observes POLLOUT.
        reader.read_exact(&mut vec![0; filled]).unwrap();
        let result = ready.recv_timeout(Duration::from_secs(2));
        if result.is_err() {
            halt.stop("test_timeout");
        }
        assert_eq!(result, Ok(true));
        waiting.join().unwrap();
        assert!(!halt.stopped());

        // A node that can never carry reports (here: no reader left, so poll
        // answers `POLLERR|POLLHUP` alongside `POLLOUT`) is a real gadget
        // failure and still ends the run.
        let (reader, writer) = pipe_node();
        drop(reader);
        let halt = Halt::new();
        assert!(!wait_for_host(&halt, &writer));
        assert_eq!(halt.reason(), Some("hidg"));
    }

    #[test]
    fn first_stop_keeps_its_reason() {
        let halt = Halt::new();
        assert!(!halt.stopped());
        halt.stop("libusb");
        halt.stop("hidg");
        assert!(halt.stopped());
        assert_eq!(halt.reason(), Some("libusb"));
    }
}
