//! Relays one USB/IP-imported device into the USB0 gadget. See the passthrough
//! design (docs/superpowers/specs/2026-12-07-usb-passthrough-design.md).
//!
//! stdout carries one JSON object per line for kvmd; diagnostics go to stderr.

mod ffs;
mod pump;
mod vhci;

use clap::{Args, Parser, Subcommand};
use kvmd::usbdesc::{self, Backend, HidAttrs, Interface, Speed};
use kvmd::usbip;
use rusb::UsbContext as _;
use serde::Deserialize;
use serde_json::{json, Value};
use std::cell::Cell;
use std::fs::{self, File, OpenOptions};
use std::io::{self, BufRead, Read, Write};
use std::mem;
use std::net::{TcpStream, ToSocketAddrs};
use std::os::unix::io::AsRawFd;
use std::path::{Path, PathBuf};
use std::process::exit;
use std::ptr;
use std::sync::mpsc::{self, channel, Receiver};
use std::sync::Arc;
use std::thread;
use std::time::{Duration, Instant};

/// kvmd waits 15 s for `running`. Every object a stage waits for shares that
/// stage's absolute deadline, so they cannot add up beyond it.
const DEVICE_BUDGET: Duration = Duration::from_secs(5);
const GADGET_BUDGET: Duration = Duration::from_secs(10);
/// Total budget for connecting and the IMPORT reply.
const HANDSHAKE_WAIT: Duration = Duration::from_secs(8);
const CONNECT_WAIT: Duration = Duration::from_secs(3);
const LIST_WAIT: Duration = Duration::from_secs(5);
/// TCP_USER_TIMEOUT in ms: notice a dead usbipd peer (design 5.1).
const TCP_USER_TIMEOUT_MS: libc::c_uint = 10_000;
/// Watch-loop period; also the worst-case reaction time to SIGTERM.
const POLL: Duration = Duration::from_millis(100);
/// Poll period while waiting for `select`; the operator confirms in a browser,
/// so that step has no deadline.
const SELECT_POLL: Duration = Duration::from_millis(500);
/// Where the gadget script creates the passthrough functions.
const GADGET_FUNCTIONS: &str = "/sys/kernel/config/usb_gadget/kvmpanel/functions";
/// `f_hid` instances one gadget configuration can host (design 5.4).
const MAX_HID: usize = 4;

/// Commands and the JSON line protocol kvmd drives.
#[derive(Parser)]
#[command(name = "kvmpanel-usbproxy", about = "USB/IP passthrough for USB0")]
struct Cli {
    #[command(subcommand)]
    command: Command,
}
#[derive(Subcommand)]
enum Command {
    /// List the devices a USB/IP server exports.
    List(ServerArgs),
    /// Import a device and relay the interfaces kvmd selects.
    Run(RunArgs),
    /// Release a vhci_hcd port left behind by an earlier session.
    Detach(DetachArgs),
}

#[derive(Args)]
struct ServerArgs {
    /// USB/IP server as host:port
    #[arg(long)]
    server: String,
}

#[derive(Args)]
struct RunArgs {
    /// USB/IP server as host:port
    #[arg(long)]
    server: String,
    /// Remote busid of the device to import, as listed by `list`
    #[arg(long)]
    busid: String,
    /// PASSTHROUGH_DIR to publish the gadget functions in
    #[arg(long)]
    dir: PathBuf,
}

#[derive(Args)]
struct DetachArgs {
    /// vhci_hcd port number, as reported by the `attached` event
    #[arg(long)]
    port: u32,
}

/// `{"select":[{"interface":1,"backend":"hid"}]}` from kvmd.
#[derive(Deserialize)]
struct Select {
    select: Vec<Choice>,
}

#[derive(Deserialize)]
struct Choice {
    interface: u8,
    backend: String,
}

/// One relayed interface and the `hid.ptN` or `ffs.ptN` instance it is
/// published as. The endpoint and report fields describe `f_hid` picks only;
/// `report_len` and `report_ids` are filled in once the report descriptor has
/// been read.
struct Pick {
    /// Position of this interface in the parsed configuration.
    index: usize,
    pt: usize,
    /// Hosted on FunctionFS instead of `f_hid`.
    ffs: bool,
    /// Gadget endpoints this pick takes, per direction.
    ins: usize,
    outs: usize,
    interface: u8,
    in_ep: u8,
    in_size: u16,
    out_ep: Option<u8>,
    desc_len: usize,
    report_len: u16,
    report_ids: bool,
}

fn main() {
    exit(match Cli::parse().command {
        Command::List(args) => list(&args.server),
        Command::Run(args) => run(&args.server, &args.busid, &args.dir),
        Command::Detach(args) => detach(args.port),
    });
}

/// Prints `{"devices":[…]}`, or `{"error":"connect"|"protocol"}` and fails.
fn list(server: &str) -> i32 {
    let mut sock = match connect(server) {
        Ok(sock) => sock,
        Err(e) => return error_line("connect", &format!("connect {server}: {e}")),
    };
    if let Err(e) = sock.set_read_timeout(Some(LIST_WAIT)) {
        eprintln!("read timeout: {e}");
    }
    let reply = sock
        .write_all(&usbip::devlist_request())
        .and_then(|_| usbip::parse_devlist_reply(&mut sock));
    match reply {
        Ok(devices) => {
            println!("{}", json!({ "devices": devices }));
            0
        }
        Err(e) => error_line("protocol", &format!("devlist: {e}")),
    }
}

/// Frees a vhci_hcd port an earlier session left attached.
fn detach(port: u32) -> i32 {
    match vhci::detach(port) {
        Ok(()) => 0,
        Err(e) => error_line("vhci", &format!("detach port {port}: {e}")),
    }
}

/// Imports one device, attaches it to vhci_hcd and relays what kvmd selects.
/// The imported socket stays open until we exit: the kernel took a reference
/// to it at attach time and drops the connection when the port detaches.
fn run(server: &str, busid: &str, dir: &Path) -> i32 {
    let session = match Session::new() {
        Ok(session) => session,
        Err(e) => return error_line("init", &format!("cannot block signals: {e}")),
    };
    // One deadline over the whole handshake: a peer that accepts the connection
    // and then stays quiet must not block kvmd's stop or a signal.
    let handshake = Instant::now() + HANDSHAKE_WAIT;
    let sock = match connect_within(
        server,
        CONNECT_WAIT.min(handshake.saturating_duration_since(Instant::now())),
    ) {
        Ok(sock) => sock,
        Err(e) => return error_line("connect", &format!("connect {server}: {e}")),
    };
    let request = match usbip::import_request(busid) {
        Ok(request) => request,
        Err(e) => return error_line("busid", &format!("import busid {busid}: {e}")),
    };
    let device = match import_reply(&sock, &request, &session.abort, handshake) {
        Waited::Reply(device) => device,
        Waited::Gone(reason) => {
            eprintln!("stopped while importing: {reason}");
            session.stop(reason, 0);
        }
        Waited::Failed(e) => return error_line("connect", &format!("import reply: {e}")),
    };
    // vhci_hcd takes over this socket at attach time: our handshake timeouts
    // must not shorten the URB traffic that follows.
    if let Err(e) = clear_import_timeouts(&sock) {
        return error_line("sockopt", &format!("clear socket timeouts: {e}"));
    }
    let speed = match usbdesc::speed_from_usbip(device.speed) {
        Some(speed) => speed,
        None => return error_line("protocol", &format!("imported speed {}", device.speed)),
    };
    if let Err(e) = keep_alive(&sock) {
        return error_line("sockopt", &format!("socket timeouts: {e}"));
    }
    // Keep local drivers off every interface until kvmd has chosen some.
    if let Err(e) = vhci::deny_interfaces_by_default() {
        return error_line("vhci", &format!("interface_authorized_default: {e}"));
    }
    let slots = match vhci::status() {
        Ok(text) => text,
        Err(e) => return error_line("vhci", &format!("vhci status: {e}")),
    };
    // Relayed devices are USB 2.0 at most, so they take a high-speed port.
    let port = match vhci::free_port(&slots, false) {
        Some(port) => port,
        None => return error_line("no_port", "every vhci_hcd high-speed port is in use"),
    };
    let devid = ((device.busnum & 0xffff) << 16) | (device.devnum & 0xffff);
    if let Err(e) = vhci::attach(port, sock.as_raw_fd(), devid, device.speed) {
        return error_line("vhci", &format!("attach port {port}: {e}"));
    }
    session.set_port(port);
    session.emit(json!({ "event": "attached", "port": port }));

    // Step 2: report what the kernel enumerated and how it classifies. The
    // device, its descriptors and the configuration it chose are all part of
    // one stage and share its deadline.
    let device_stage = Stage::new("device", DEVICE_BUDGET);
    let (local, raw, config) = session.wait(&device_stage, || {
        // Describing a configuration the kernel did not choose would authorize
        // interfaces the device is not using, so wait for the real one.
        let local = vhci::status()
            .ok()
            .and_then(|slots| vhci::local_busid(&slots, port))?;
        let sysfs = vhci::device_dir(&local);
        let raw = read_descriptors(&sysfs)?;
        let config = active_config(&sysfs)?;
        split_descriptors(&raw, config)?;
        Some((local, raw, config))
    });
    let sysfs = vhci::device_dir(&local);
    let (dev_desc, config_desc) = match split_descriptors(&raw, config) {
        Some(parts) => parts,
        None => {
            eprintln!("cannot read the configuration of {local}");
            session.stop("descriptors", 1);
        }
    };
    let interfaces = match usbdesc::parse_config(config_desc) {
        Ok(interfaces) => interfaces,
        Err(e) => {
            eprintln!("configuration of {local}: {e}");
            session.stop("descriptors", 1)
        }
    };
    session.emit(json!({
        "event": "device",
        "vendor": u16::from_le_bytes([dev_desc[8], dev_desc[9]]),
        "product": u16::from_le_bytes([dev_desc[10], dev_desc[11]]),
        "speed": speed,
        "interfaces": interfaces.iter().map(iface_json).collect::<Vec<_>>(),
    }));

    // Step 3: authorize and claim the chosen interfaces, then publish the
    // gadget functions and what they cost. Waiting for the operator's decision
    // still watches the imported device.
    let select = session.select(&sysfs);
    let mut picks = match choose(&select, &interfaces) {
        Ok(picks) => picks,
        Err((reason, why)) => {
            eprintln!("{why}");
            session.stop(reason, 1);
        }
    };
    session.clear(dir);
    let handle = Arc::new(claim(&sysfs, &local, config, &picks, &session));
    for pick in &mut picks {
        if pick.ffs {
            // The gadget script mounts the instance and waits for `ready` in here.
            if let Err(e) = fs::create_dir_all(dir.join(format!("ffs.pt{}", pick.pt))) {
                eprintln!("create ffs.pt{}: {e}", pick.pt);
                session.stop("prepare", 1);
            }
        } else {
            publish_hid(&session, dir, pick, &interfaces, speed, &handle);
        }
    }
    let used_in: usize = picks.iter().map(|p| p.ins).sum();
    let used_out: usize = picks.iter().map(|p| p.outs).sum();
    session.endpoints(dir, used_in, used_out);
    session.emit(json!({
        "event": "prepared",
        "in": used_in,
        "out": used_out,
        "hid": picks.iter().filter(|p| !p.ffs).count(),
    }));
    let halt = Arc::new(pump::Halt::new());
    // FunctionFS instances must have descriptors before the UDC binds, and the
    // `hid.ptN` nodes below only appear once it has: start them first.
    for pick in picks.iter().filter(|p| p.ffs) {
        start_ffs(dir, pick.pt, speed, &interfaces[pick.index], &handle, &halt);
    }

    // Step 4: wait for the gadget to bind, then relay until something ends it.
    // Every `hid.ptN` node is part of this one stage.
    let gadget_stage = Stage::new("gadget", GADGET_BUDGET);
    // f_fs took the descriptors once `ready` exists; a failed prepare ends the
    // wait early with its own reason.
    for pick in picks.iter().filter(|p| p.ffs) {
        let ready = dir.join(format!("ffs.pt{}", pick.pt)).join("ready");
        session.wait(&gadget_stage, || {
            (ready.exists() || halt.stopped()).then_some(())
        });
    }
    if let Some(reason) = halt.reason() {
        session.stop(reason, 1);
    }
    let links = picks
        .iter()
        .filter(|pick| !pick.ffs)
        .map(|pick| pump::Link {
            interface: pick.interface,
            in_ep: pick.in_ep,
            in_size: pick.in_size,
            out_ep: pick.out_ep,
            report_len: pick.report_len,
            report_ids: pick.report_ids,
            hidg: session.wait_hidg(&gadget_stage, pick.pt),
        })
        .collect();
    // Each relay thread waits for its `/dev/hidgN` to accept a write before it
    // forwards a report: `f_hid` only queues that request in `set_alt()`, and
    // composite publishes `configured` before calling `set_alt()`, so the
    // node itself is the gate, not the UDC state. A target PC that is switched
    // off must not roll the session back (design 5.4).
    let _relay = match pump::start(links, Arc::clone(&handle), Arc::clone(&halt)) {
        Ok(relay) => relay,
        Err(reason) => session.stop(reason, 1),
    };
    session.emit(json!({ "event": "running" }));

    // Step 5: report why the session ended, and release our port.
    let reason = session.watch_relay(&sysfs, &halt);
    eprintln!("stopping: {reason}");
    // kvmd ending the session is normal; a failing device or gadget is not.
    session.stop(
        reason,
        if matches!(reason, "stdin" | "sigterm" | "sigint") {
            0
        } else {
            1
        },
    )
}

/// Hosts one interface on `ffs.ptN`: waits for the gadget script to mount it,
/// writes the descriptors, then answers ep0 and relays the data endpoints
/// until the remote device or the gadget side fails.
fn start_ffs(
    dir: &Path,
    pt: usize,
    speed: Speed,
    iface: &Interface,
    handle: &Arc<rusb::DeviceHandle<rusb::Context>>,
    halt: &Arc<pump::Halt>,
) {
    let mount = Path::new(ffs::FFS_ROOT).join(format!("pt{pt}"));
    let marker = dir.join(format!("ffs.pt{pt}"));
    let iface = iface.clone();
    let handle = Arc::clone(handle);
    let ffs_halt = Arc::clone(halt);
    let reason = move |stop: &ffs::Stop| match stop {
        ffs::Stop::Remote(why) => {
            eprintln!("ffs.pt{pt} remote: {why}");
            "libusb"
        }
        ffs::Stop::Gadget(why) => {
            eprintln!("ffs.pt{pt} gadget: {why}");
            "ffs"
        }
    };
    let spawned = thread::Builder::new().spawn(move || {
        let ep0 = match ffs::prepare(&mount, &marker, speed, &iface) {
            Ok(ep0) => ep0,
            Err(e) => {
                eprintln!("ffs.pt{pt} prepare: {e}");
                ffs_halt.stop("ffs");
                return;
            }
        };
        let (stopped, relays) = channel();
        let watch_halt = Arc::clone(&ffs_halt);
        // The first relay thread that ends stops the session.
        let _ = thread::Builder::new().spawn(move || {
            if let Ok(stop) = relays.recv() {
                watch_halt.stop(reason(&stop));
            }
        });
        let stop = ffs::serve(ep0, &mount, &iface.alts[0], iface.number, handle, stopped);
        ffs_halt.stop(reason(&stop));
    });
    if let Err(e) = spawned {
        eprintln!("start ffs.pt{pt}: {e}");
        halt.stop("start");
    }
}

/// Reads one interface's report descriptor and writes its `hid.ptN` files.
fn publish_hid(
    session: &Session,
    dir: &Path,
    pick: &mut Pick,
    interfaces: &[Interface],
    speed: Speed,
    handle: &rusb::DeviceHandle<rusb::Context>,
) {
    let desc = match pump::read_report_desc(handle, pick.interface, pick.desc_len) {
        Ok(desc) => desc,
        Err(e) => {
            eprintln!("report descriptor of interface {}: {e}", pick.interface);
            session.stop("device", 1);
        }
    };
    let iface = &interfaces[pick.index];
    let attrs = usbdesc::hid_attrs(speed, iface, desc.clone());
    if attrs.report_length == 0 {
        eprintln!("interface {} reports no report length", iface.number);
        session.stop("device", 1);
    }
    pick.report_len = attrs.report_length;
    pick.report_ids = pump::declares_report_ids(&desc);
    if let Err(e) = write_hid(dir, pick.pt, &attrs, &desc) {
        eprintln!("write hid.pt{}: {e}", pick.pt);
        session.stop("prepare", 1);
    }
}

/// Maps kvmd's selection onto the interfaces `classify` accepted, in the order
/// kvmd listed them; `pt` numbers the `hid.ptN` and `ffs.ptN` instances.
fn choose(select: &Select, interfaces: &[Interface]) -> Result<Vec<Pick>, (&'static str, String)> {
    if select.select.is_empty() {
        return Err(("select", "the select list is empty".into()));
    }
    // Nothing is authorized or written before the whole selection is known to
    // fit: one interface at most once, and at most MAX_HID `f_hid` instances.
    let hids = select.select.iter().filter(|c| c.backend == "hid").count();
    if hids > MAX_HID {
        return Err((
            "select",
            format!("{hids} interfaces are selected for f_hid, at most {MAX_HID} fit"),
        ));
    }
    let mut picks = Vec::new();
    let mut chosen: Vec<u8> = Vec::new();
    for choice in &select.select {
        if chosen.contains(&choice.interface) {
            return Err((
                "select",
                format!("interface {} is selected twice", choice.interface),
            ));
        }
        chosen.push(choice.interface);
        if choice.backend != "hid" && choice.backend != "ffs" {
            return Err(("select", format!("backend {} is unknown", choice.backend)));
        }
        let index = match interfaces.iter().position(|i| i.number == choice.interface) {
            Some(index) => index,
            None => {
                return Err((
                    "select",
                    format!("interface {} is not on this device", choice.interface),
                ))
            }
        };
        let iface = &interfaces[index];
        let verdict = usbdesc::classify(iface);
        if choice.backend == "ffs" {
            // FunctionFS hosts anything the classifier accepted, including a
            // HID interface kvmd moved off `f_hid` because all four were taken.
            if verdict.backend.is_none() {
                return Err((
                    "select",
                    format!(
                        "interface {} cannot be relayed ({:?})",
                        iface.number, verdict.reason
                    ),
                ));
            }
            picks.push(Pick {
                index,
                pt: picks.len(),
                ffs: true,
                ins: verdict.endpoints_in as usize,
                outs: verdict.endpoints_out as usize,
                interface: iface.number,
                in_ep: 0,
                in_size: 0,
                out_ep: None,
                desc_len: 0,
                report_len: 0,
                report_ids: false,
            });
            continue;
        }
        match verdict.backend {
            Some(Backend::Hid) => {}
            other => {
                return Err((
                    "select",
                    format!(
                        "interface {} is not a HID interface ({other:?})",
                        iface.number
                    ),
                ))
            }
        }
        // `f_hid` mirrors one interrupt IN and at most one interrupt OUT.
        let Some(alt) = iface.alts.first() else {
            return Err((
                "select",
                format!("interface {} has no alt setting", iface.number),
            ));
        };
        let mut in_ep = None;
        let mut out_ep = None;
        for ep in &alt.endpoints {
            if ep.kind() != usbdesc::Transfer::Interrupt {
                return Err((
                    "select",
                    format!("interface {} has a non-interrupt endpoint", iface.number),
                ));
            }
            let slot = if ep.is_in() { &mut in_ep } else { &mut out_ep };
            if slot.replace(ep).is_some() {
                return Err((
                    "select",
                    format!("interface {} repeats an endpoint direction", iface.number),
                ));
            }
        }
        let Some(in_ep) = in_ep else {
            return Err((
                "select",
                format!("interface {} has no interrupt IN", iface.number),
            ));
        };
        let Some(desc_len) = pump::report_desc_len(&alt.extra) else {
            return Err((
                "device",
                format!("interface {} has no HID class descriptor", iface.number),
            ));
        };
        picks.push(Pick {
            index,
            pt: picks.len(),
            ffs: false,
            ins: 1,
            outs: usize::from(out_ep.is_some()),
            interface: iface.number,
            in_ep: in_ep.address,
            in_size: in_ep.max_packet,
            out_ep: out_ep.map(|ep| ep.address),
            desc_len,
            report_len: 0,
            report_ids: false,
        });
    }
    Ok(picks)
}

/// Authorizes and claims the selected interfaces, then opens the device.
fn claim(
    sysfs: &Path,
    busid: &str,
    config: u8,
    picks: &[Pick],
    session: &Session,
) -> rusb::DeviceHandle<rusb::Context> {
    let (bus, address) = match usbfs_address(sysfs) {
        Some(pair) => pair,
        None => {
            eprintln!("{busid} has no usbfs bus number or device number");
            session.stop("device", 1)
        }
    };
    for pick in picks {
        if let Err(e) = vhci::authorize_interface(busid, config, pick.interface) {
            eprintln!("authorize interface {}: {e}", pick.interface);
            session.stop("authorize", 1);
        }
    }
    let ctx = match rusb::Context::new() {
        Ok(ctx) => ctx,
        Err(e) => {
            eprintln!("libusb: {e}");
            session.stop("device", 1)
        }
    };
    let opened = ctx
        .devices()
        .and_then(|devices| {
            devices
                .iter()
                .find(|d| d.bus_number() == bus && d.address() == address)
                .ok_or(rusb::Error::NotFound)
        })
        .and_then(|device| device.open());
    let handle = match opened {
        Ok(handle) => handle,
        Err(e) => {
            eprintln!("open {busid} (bus {bus} address {address}): {e}");
            session.stop("device", 1)
        }
    };
    // An interface we just authorized may already have a kernel driver on it.
    if let Err(e) = handle.set_auto_detach_kernel_driver(true) {
        eprintln!("auto detach: {e}");
    }
    for pick in picks {
        if let Err(e) = handle.claim_interface(pick.interface) {
            eprintln!("claim interface {}: {e}", pick.interface);
            session.stop("claim", 1);
        }
    }
    handle
}

/// Connects to a USB/IP server.
fn connect(server: &str) -> io::Result<TcpStream> {
    connect_within(server, CONNECT_WAIT)
}

/// Connects to a USB/IP server within `budget`, so a stage deadline holds even
/// when the address hangs in `connect`.
fn connect_within(server: &str, budget: Duration) -> io::Result<TcpStream> {
    let addr = server
        .to_socket_addrs()?
        .next()
        .ok_or_else(|| invalid(format!("{server} resolves to nothing")))?;
    TcpStream::connect_timeout(&addr, budget)
}

/// Why a watched read stopped for good.
///
/// The kinds are all final on purpose: `read_exact` in `usbip` retries
/// `Interrupted`, so reporting that kind here would make the parser call us
/// again and again at full CPU instead of ending the wait.
#[derive(Clone, Copy)]
enum Ended {
    /// The stage's deadline passed.
    Deadline,
    /// kvmd closed stdin or a signal arrived; `Watched::gone` says which.
    Cancelled,
    /// The peer hung up.
    Eof,
}

/// Reads a socket under a deadline, checking kvmd and the signals between
/// attempts, so a silent or slow peer cannot make the proxy unkillable.
///
/// The socket must carry a read timeout: it is what paces the loop, and no
/// branch retries without sleeping.
struct Watched<'a> {
    sock: &'a TcpStream,
    deadline: Instant,
    abort: &'a Abort,
    /// Set when kvmd or a signal ended the wait: the caller stops normally.
    gone: Option<&'static str>,
    /// Once the wait has ended it stays ended, so a finished parse cannot read
    /// this socket again.
    ended: Option<Ended>,
}

impl Watched<'_> {
    /// Ends the wait: later reads report the same error without touching the
    /// socket again.
    fn end(&mut self, how: Ended, reason: Option<&'static str>) -> io::Error {
        self.ended = Some(how);
        match (how, reason) {
            (Ended::Deadline, _) => {
                io::Error::new(io::ErrorKind::TimedOut, "usbip handshake timed out")
            }
            (Ended::Cancelled, Some(reason)) => io::Error::new(
                io::ErrorKind::BrokenPipe,
                format!("stopped while importing: {reason}"),
            ),
            (Ended::Cancelled, None) => io::Error::new(io::ErrorKind::BrokenPipe, "wait cancelled"),
            (Ended::Eof, _) => io::Error::new(io::ErrorKind::UnexpectedEof, "usbip peer hung up"),
        }
    }
}

impl Read for Watched<'_> {
    fn read(&mut self, buf: &mut [u8]) -> io::Result<usize> {
        if let Some(how) = self.ended {
            let reason = self.gone;
            return Err(self.end(how, reason));
        }
        loop {
            // The deadline comes first: a closed stdin would otherwise hold the
            // wait open forever.
            if Instant::now() >= self.deadline {
                return Err(self.end(Ended::Deadline, None));
            }
            if let Some(reason) = self.abort.gone() {
                self.gone = Some(reason);
                return Err(self.end(Ended::Cancelled, Some(reason)));
            }
            match self.sock.read(buf) {
                Ok(0) => return Err(self.end(Ended::Eof, None)),
                Ok(n) => return Ok(n),
                // Both of these would otherwise retry immediately: sleep, so a
                // slow or silent peer costs no CPU between attempts.
                Err(e)
                    if e.kind() == io::ErrorKind::WouldBlock
                        || e.kind() == io::ErrorKind::Interrupted =>
                {
                    thread::sleep(POLL)
                }
                Err(e) => return Err(e),
            }
        }
    }
}

/// How the wait for the IMPORT reply ended.
enum Waited {
    Reply(usbip::ExportedDevice),
    /// kvmd closed stdin or a signal arrived: a normal stop, not a failure.
    Gone(&'static str),
    Failed(io::Error),
}

/// Sends OP_REQ_IMPORT and reads the reply under `deadline`.
fn import_reply(sock: &TcpStream, request: &[u8], abort: &Abort, deadline: Instant) -> Waited {
    // Short socket timeouts let the wait look at kvmd and at the signals
    // between reads; `clear_import_timeouts` removes them before vhci_hcd
    // takes the socket over.
    if let Err(e) = sock
        .set_read_timeout(Some(POLL))
        .and_then(|_| sock.set_write_timeout(Some(POLL)))
    {
        return Waited::Failed(e);
    }
    let mut watched = Watched {
        sock,
        deadline,
        abort,
        gone: None,
        ended: None,
    };
    // `write_all` needs a mutable handle; the clone is closed when we return and
    // leaves the socket the kernel will use untouched.
    let mut writer = match sock.try_clone() {
        Ok(writer) => writer,
        Err(e) => return Waited::Failed(e),
    };
    match writer
        .write_all(request)
        .and_then(|_| usbip::parse_import_reply(&mut watched))
    {
        Ok(device) => Waited::Reply(device),
        Err(e) => match watched.gone {
            Some(reason) => Waited::Gone(reason),
            None => Waited::Failed(e),
        },
    }
}

/// Removes the handshake timeouts: vhci_hcd owns this socket from here on, and
/// our short timeouts must not cut the URB traffic short.
fn clear_import_timeouts(sock: &TcpStream) -> io::Result<()> {
    sock.set_read_timeout(None)
        .and_then(|_| sock.set_write_timeout(None))
}

/// SO_KEEPALIVE plus TCP_USER_TIMEOUT, so a dead peer cannot hold the session.
fn keep_alive(sock: &TcpStream) -> io::Result<()> {
    set_option(sock, libc::SOL_SOCKET, libc::SO_KEEPALIVE, 1)?;
    set_option(
        sock,
        libc::IPPROTO_TCP,
        libc::TCP_USER_TIMEOUT,
        TCP_USER_TIMEOUT_MS,
    )
}

/// One `setsockopt` call on an integer option value.
fn set_option<T>(
    sock: &TcpStream,
    level: libc::c_int,
    option: libc::c_int,
    value: T,
) -> io::Result<()> {
    let rc = unsafe {
        libc::setsockopt(
            sock.as_raw_fd(),
            level,
            option,
            &value as *const T as *const libc::c_void,
            mem::size_of_val(&value) as libc::socklen_t,
        )
    };
    if rc == 0 {
        Ok(())
    } else {
        Err(io::Error::last_os_error())
    }
}

/// One `interfaces` entry of the `device` event; kvmd shows these fields.
fn iface_json(iface: &Interface) -> Value {
    let alt = iface.alts.first();
    let verdict = usbdesc::classify(iface);
    json!({
        "number": iface.number,
        "class": alt.map(|a| a.class),
        "subclass": alt.map(|a| a.subclass),
        "protocol": alt.map(|a| a.protocol),
        "backend": match verdict.backend {
            Some(Backend::Hid) => Some("hid"),
            Some(Backend::Ffs) => Some("ffs"),
            None => None,
        },
        "reason": verdict.reason,
        "in": verdict.endpoints_in,
        "out": verdict.endpoints_out,
    })
}

/// Reads `<sysfs>/descriptors`: the device descriptor and one raw descriptor
/// block per configuration (see `descriptors_read` in usb/core/sysfs.c).
fn read_descriptors(sysfs: &Path) -> Option<Vec<u8>> {
    let mut raw = Vec::new();
    File::open(sysfs.join("descriptors"))
        .and_then(|mut file| file.read_to_end(&mut raw))
        .ok()?;
    (!raw.is_empty()).then_some(raw)
}

/// The configuration the kernel selected. `bConfigurationValue` is 0 while the
/// device is unconfigured, and there is nothing to describe then.
fn active_config(sysfs: &Path) -> Option<u8> {
    sysfs_attr(sysfs, "bConfigurationValue").filter(|value| *value != 0)
}

/// Splits the `descriptors` blob into the device descriptor and the block of
/// configuration `config`. A configuration that is not in the blob has no
/// block: guessing another one would describe and authorize the wrong
/// interfaces.
fn split_descriptors(raw: &[u8], config: u8) -> Option<(&[u8], &[u8])> {
    if raw.len() < 18 + 9 {
        return None;
    }
    let (dev_desc, mut rest) = (&raw[..18], &raw[18..]);
    // Each block starts with the 9-byte configuration descriptor, type 0x02.
    while rest.len() >= 9 && rest[0] >= 9 && rest[1] == 0x02 && usize::from(rest[0]) <= rest.len() {
        let total = u16::from_le_bytes([rest[2], rest[3]]) as usize;
        if total < 9 || total > rest.len() {
            break;
        }
        let block = &rest[..total];
        if block[5] == config {
            return Some((dev_desc, block));
        }
        rest = &rest[total..];
    }
    None
}

/// The usbfs bus and device number of `<sysfs>`.
///
/// `dev` cannot be used: it holds the usbfs minor,
/// `(busnum - 1) * 128 + devnum - 1` (`usb_enumerate_device` and the `MKDEV`
/// in `hub.c`), so bus 3 / address 2 reads back as `189:257`. The independent
/// `busnum` and `devnum` attributes are the numbers libusb reports.
fn usbfs_address(sysfs: &Path) -> Option<(u8, u8)> {
    let bus = sysfs_attr(sysfs, "busnum")?;
    let address = sysfs_attr(sysfs, "devnum")?;
    (bus != 0 && address != 0).then_some((bus, address))
}

/// One decimal sysfs attribute of `<sysfs>`.
fn sysfs_attr(sysfs: &Path, name: &str) -> Option<u8> {
    fs::read_to_string(sysfs.join(name))
        .ok()?
        .trim()
        .parse()
        .ok()
}

/// `239:1` names `/dev/hidg1`: `f_hid` names the node after its minor.
fn hidg_node(text: &str) -> Option<PathBuf> {
    let (major, minor) = text.trim().split_once(':')?;
    if major.parse::<u32>().ok()? == 0 {
        return None;
    }
    let minor = minor.trim_end_matches('\n').parse::<u32>().ok()?;
    Some(Path::new("/dev").join(format!("hidg{minor}")))
}

/// Removes the previous session's functions; `session.json` belongs to kvmd.
fn clear_dir(dir: &Path) -> io::Result<()> {
    fs::create_dir_all(dir)?;
    for entry in fs::read_dir(dir)? {
        let path = entry?.path();
        let name = path.file_name().unwrap_or_default().to_string_lossy();
        if !(name.starts_with("hid.pt") || name.starts_with("ffs.pt") || name == "endpoints") {
            continue;
        }
        if path.is_dir() {
            fs::remove_dir_all(&path)?;
        } else {
            fs::remove_file(&path)?;
        }
    }
    Ok(())
}

/// Writes the `f_hid` attributes `kvmpanel-gadget` copies into configfs.
fn write_hid(dir: &Path, pt: usize, attrs: &HidAttrs, desc: &[u8]) -> io::Result<()> {
    let at = dir.join(format!("hid.pt{pt}"));
    fs::create_dir_all(&at)?;
    for (name, value) in [
        ("subclass", u64::from(attrs.subclass)),
        ("protocol", u64::from(attrs.protocol)),
        ("no_out_endpoint", u64::from(attrs.no_out_endpoint)),
        ("report_length", u64::from(attrs.report_length)),
        ("interval", u64::from(attrs.interval)),
    ] {
        fs::write(at.join(name), format!("{value}\n"))?;
    }
    // The script copies this one verbatim, so it keeps no trailing newline.
    fs::write(at.join("report_desc"), desc)
}

/// Writes the endpoint cost `kvmpanel-gadget` checks against the budget.
fn write_endpoints(dir: &Path, used_in: usize, used_out: usize) -> io::Result<()> {
    fs::write(dir.join("endpoints"), format!("{used_in} {used_out}\n"))
}

fn invalid(msg: String) -> io::Error {
    io::Error::new(io::ErrorKind::InvalidInput, msg)
}

/// Prints `{"error":kind}` for a failure that needs no cleanup.
fn error_line(kind: &'static str, why: &str) -> i32 {
    eprintln!("{why}");
    println!("{}", json!({ "error": kind }));
    1
}

/// The `stopped` reason for a termination signal.
fn signal_reason(signal: i32) -> &'static str {
    if signal == libc::SIGINT {
        "sigint"
    } else {
        "sigterm"
    }
}

/// Proof that SIGTERM and SIGINT are blocked for this process. Threads inherit
/// the mask of their creator, and a thread that did not inherit it could be
/// killed by the signal itself, skipping the VHCI detach. Watcher threads take
/// this as an argument so they cannot be started before the mask is in place.
struct Blocked;

/// Blocks SIGTERM and SIGINT for the whole process and reports them over a
/// channel, so every exit can release the VHCI port first. The caller may only
/// start watcher threads once this succeeded, because they inherit the mask.
fn block_signals() -> io::Result<(Blocked, Receiver<i32>)> {
    let (tx, rx) = channel();
    let mut set: libc::sigset_t = unsafe { mem::zeroed() };
    unsafe {
        libc::sigemptyset(&mut set);
        libc::sigaddset(&mut set, libc::SIGTERM);
        libc::sigaddset(&mut set, libc::SIGINT);
        // Threads started from here on inherit the blocked mask.
        if libc::sigprocmask(libc::SIG_BLOCK, &set, ptr::null_mut()) != 0 {
            return Err(io::Error::last_os_error());
        }
    }
    thread::spawn(move || loop {
        let signal = unsafe { libc::sigwaitinfo(&set, ptr::null_mut()) };
        if signal > 0 {
            if tx.send(signal).is_err() {
                return;
            }
        } else {
            thread::sleep(POLL);
        }
    });
    Ok((Blocked, rx))
}

/// Reads stdin lines on its own thread; an `Err` item means kvmd closed it.
fn read_stdin(_blocked: &Blocked) -> Receiver<io::Result<String>> {
    let (tx, rx) = channel();
    thread::spawn(move || {
        let mut lines = io::stdin().lock().lines();
        for line in lines.by_ref() {
            if tx.send(line).is_err() {
                return;
            }
        }
        let _ = tx.send(Err(invalid("stdin closed".into())));
    });
    rx
}

/// The two ways kvmd or the operator ends a running session.
struct Abort {
    lines: Receiver<io::Result<String>>,
    signals: Receiver<i32>,
}

impl Abort {
    /// Why kvmd or a signal ended the run, ignoring stray input.
    fn gone(&self) -> Option<&'static str> {
        if let Ok(signal) = self.signals.try_recv() {
            return Some(signal_reason(signal));
        }
        match self.lines.try_recv() {
            Ok(Err(e)) => {
                eprintln!("{e}");
                Some("stdin")
            }
            Ok(Ok(line)) => {
                eprintln!("ignoring input: {line}");
                None
            }
            Err(mpsc::TryRecvError::Empty) => None,
            Err(mpsc::TryRecvError::Disconnected) => Some("stdin"),
        }
    }
}

/// One protocol stage and the absolute deadline every wait inside it shares.
struct Stage {
    /// The `stopped` reason a timeout in this stage reports.
    step: &'static str,
    deadline: Instant,
}

impl Stage {
    fn new(step: &'static str, budget: Duration) -> Self {
        Stage {
            step,
            deadline: Instant::now() + budget,
        }
    }
}

/// Polls `probe` until it yields a value, the stage's deadline passes or the
/// operator ends the run. Several waits given one `Stage` cannot add up beyond
/// what kvmd waits for.
///
/// A stage that has ended accepts nothing. The checks run when entering the
/// wait, so a second or third wait entered on spent budget fails even if its
/// node exists by then, and the probe's answer is only taken while the
/// deadline still holds, so a probe that runs past the deadline cannot push
/// the session into `prepared` or `running` past kvmd's patience.
fn wait_for<T>(
    stage: &Stage,
    abort: &Abort,
    probe: &mut dyn FnMut() -> Option<T>,
) -> Result<T, (&'static str, i32)> {
    loop {
        if let Some(reason) = abort.gone() {
            return Err((reason, 0));
        }
        if Instant::now() >= stage.deadline {
            eprintln!("timed out waiting for {}", stage.step);
            return Err((stage.step, 1));
        }
        match probe() {
            Some(value) if Instant::now() < stage.deadline => return Ok(value),
            Some(_) => {
                eprintln!("timed out waiting for {}", stage.step);
                return Err((stage.step, 1));
            }
            None => {}
        }
        // Sleep at most what the stage has left, so the checks above run again
        // at the deadline instead of a whole poll period past it.
        let left = stage.deadline.saturating_duration_since(Instant::now());
        thread::sleep(left.min(POLL));
    }
}

/// Waits for kvmd's `select` line, checking the signals and whether the
/// imported device is still there between polls.
fn wait_for_select(
    abort: &Abort,
    poll: Duration,
    sysfs: &Path,
) -> Result<Select, (&'static str, i32)> {
    loop {
        match abort.lines.recv_timeout(poll) {
            Ok(Ok(line)) => {
                return match serde_json::from_str::<Select>(&line) {
                    Ok(select) => Ok(select),
                    Err(e) => {
                        eprintln!("bad select line {line:?}: {e}");
                        Err(("select", 1))
                    }
                };
            }
            Ok(Err(e)) => {
                eprintln!("{e}");
                return Err(("stdin", 0));
            }
            Err(mpsc::RecvTimeoutError::Disconnected) => return Err(("stdin", 0)),
            Err(mpsc::RecvTimeoutError::Timeout) => {}
        }
        if let Ok(signal) = abort.signals.try_recv() {
            return Err((signal_reason(signal), 0));
        }
        // USB/IP died: the kernel removed the imported device.
        if !sysfs.exists() {
            return Err(("device_gone", 1));
        }
    }
}

/// A device attached to a VHCI port, plus the ways kvmd can end the session.
/// Every exit after `attached` detaches the port again.
struct Session {
    abort: Abort,
    /// The port we attached to, once it is ours to release. Port 0 is a real
    /// port, so "not attached yet" needs its own value.
    port: Cell<Option<u32>>,
}

impl Session {
    /// Starts the two watchers. Fails when the signal mask cannot be installed,
    /// because a session that can be killed without releasing its VHCI port is
    /// worse than one that refuses to start.
    fn new() -> io::Result<Session> {
        // Block the signals first: a watcher thread started before that would
        // not inherit the mask and could be killed instead of letting us clean
        // up the VHCI port.
        let (blocked, signals) = block_signals()?;
        Ok(Session {
            abort: Abort {
                lines: read_stdin(&blocked),
                signals,
            },
            port: Cell::new(None),
        })
    }

    fn set_port(&self, port: u32) {
        self.port.set(Some(port));
    }

    /// Emits one protocol line; a closed pipe means kvmd is gone.
    fn emit(&self, obj: Value) {
        let mut out = io::stdout().lock();
        if writeln!(out, "{obj}").and_then(|_| out.flush()).is_err() {
            self.stop("stdout", 1);
        }
    }

    /// Reports `{"event":"stopped"}`, releases the VHCI port and exits.
    fn stop(&self, reason: &str, code: i32) -> ! {
        self.last(json!({ "event": "stopped", "reason": reason }));
        exit(code);
    }

    /// Ends the protocol with one line and releases our VHCI port.
    fn last(&self, obj: Value) {
        let _ = writeln!(io::stdout(), "{obj}");
        let _ = io::stdout().flush();
        if let Some(port) = self.port.get() {
            if let Err(e) = vhci::detach(port) {
                eprintln!("detach port {port}: {e}");
            }
        }
    }

    /// Why kvmd or a signal ended the run, ignoring stray input.
    fn gone(&self) -> Option<&'static str> {
        self.abort.gone()
    }

    /// Waits inside `stage` and ends the run when the wait does not succeed.
    fn wait<T>(&self, stage: &Stage, mut probe: impl FnMut() -> Option<T>) -> T {
        match wait_for(stage, &self.abort, &mut probe) {
            Ok(value) => value,
            Err((reason, code)) => self.stop(reason, code),
        }
    }

    /// Reads kvmd's `select` line. The operator confirms the plan in a browser,
    /// so the decision itself has no deadline; a device that was pulled out in
    /// the meantime must not leave the session looking ready.
    fn select(&self, sysfs: &Path) -> Select {
        match wait_for_select(&self.abort, SELECT_POLL, sysfs) {
            Ok(select) => select,
            Err((reason, code)) => self.stop(reason, code),
        }
    }

    /// Replaces the previous session's gadget functions in `dir`.
    fn clear(&self, dir: &Path) {
        if let Err(e) = clear_dir(dir) {
            eprintln!("clear {}: {e}", dir.display());
            self.stop("prepare", 1);
        }
    }

    /// Writes the endpoint cost of the selected interfaces.
    fn endpoints(&self, dir: &Path, used_in: usize, used_out: usize) {
        if let Err(e) = write_endpoints(dir, used_in, used_out) {
            eprintln!("write endpoints: {e}");
            self.stop("prepare", 1);
        }
    }

    /// Opens the `/dev/hidgN` node the gadget created for `hid.ptN`.
    fn wait_hidg(&self, stage: &Stage, pt: usize) -> File {
        let attr = Path::new(GADGET_FUNCTIONS)
            .join(format!("hid.pt{pt}"))
            .join("dev");
        self.wait(stage, || {
            let node = hidg_node(&fs::read_to_string(&attr).ok()?)?;
            OpenOptions::new().read(true).write(true).open(&node).ok()
        })
    }

    /// Watches the relay, kvmd and the imported device until one of them ends
    /// the session.
    fn watch_relay(&self, sysfs: &Path, halt: &pump::Halt) -> &'static str {
        loop {
            if let Some(reason) = halt.reason() {
                return reason;
            }
            if let Some(reason) = self.gone() {
                return reason;
            }
            // The kernel removes the device once the USB/IP link dies.
            if !sysfs.exists() {
                return "device_gone";
            }
            thread::sleep(POLL);
        }
    }
}

#[cfg(test)]
mod tests {
    use super::*;
    use std::net::TcpListener;

    /// A device descriptor plus one FIDO configuration per configuration value.
    fn descriptors(config_values: &[u8]) -> Vec<u8> {
        let mut raw = vec![0u8; 18];
        raw[0] = 18;
        raw[1] = 0x01;
        raw[8..10].copy_from_slice(&0x1050u16.to_le_bytes());
        raw[10..12].copy_from_slice(&0x0407u16.to_le_bytes());
        raw[17] = config_values.len() as u8;
        for value in config_values {
            let mut block = vec![9, 0x02, 0, 0, 1, *value, 0, 0xC0, 50];
            // Interface 1: HID 3/0/0, interrupt IN 0x84 and OUT 0x04, 64 B.
            block.extend_from_slice(&[9, 0x04, 1, 0, 2, 3, 0, 0, 0]);
            block.extend_from_slice(&[9, 0x21, 0x11, 1, 0, 1, 0x22, 0x40, 0]);
            block.extend_from_slice(&[7, 0x05, 0x84, 3, 0x40, 0, 1]);
            block.extend_from_slice(&[7, 0x05, 0x04, 3, 0x40, 0, 1]);
            let total = block.len() as u16;
            block[2] = total as u8;
            block[3] = (total >> 8) as u8;
            raw.extend_from_slice(&block);
        }
        raw
    }

    /// The FIDO interface of a one-configuration device.
    fn fido() -> Interface {
        hid_interfaces(&[1]).remove(0)
    }

    /// One FIDO-like HID interface per interface number, in one configuration.
    fn hid_interfaces(numbers: &[u8]) -> Vec<Interface> {
        let mut raw = descriptors(&[]);
        let mut block = vec![9, 0x02, 0, 0, numbers.len() as u8, 1, 0, 0xC0, 50];
        for number in numbers {
            // HID 3/0/0 with interrupt IN 0x84 and OUT 0x04, 64 B, 64 B report.
            block.extend_from_slice(&[9, 0x04, *number, 0, 2, 3, 0, 0, 0]);
            block.extend_from_slice(&[9, 0x21, 0x11, 1, 0, 1, 0x22, 0x40, 0]);
            block.extend_from_slice(&[7, 0x05, 0x84, 3, 0x40, 0, 1]);
            block.extend_from_slice(&[7, 0x05, 0x04, 3, 0x40, 0, 1]);
        }
        let total = block.len() as u16;
        block[2] = total as u8;
        block[3] = (total >> 8) as u8;
        raw.extend_from_slice(&block);
        let (_dev, config) = split_descriptors(&raw, 1).unwrap();
        usbdesc::parse_config(config).unwrap()
    }

    /// `{"select":[{"interface":N,"backend":"hid"}, …]}` for these numbers.
    fn select_hid(numbers: &[u8]) -> Select {
        let items: Vec<String> = numbers
            .iter()
            .map(|n| format!(r#"{{"interface":{n},"backend":"hid"}}"#))
            .collect();
        select(&format!("{{\"select\":[{}]}}", items.join(",")))
    }

    fn select(json: &str) -> Select {
        serde_json::from_str(json).unwrap()
    }

    /// A fake sysfs device directory holding these attribute values.
    fn sysfs_with(attrs: &[(&str, &str)]) -> tempfile::TempDir {
        let dir = tempfile::tempdir().unwrap();
        for (name, value) in attrs {
            fs::write(dir.path().join(name), format!("{value}\n")).unwrap();
        }
        dir
    }

    #[test]
    fn descriptors_are_split_by_configuration_value() {
        let raw = descriptors(&[1]);
        let (dev, config) = split_descriptors(&raw, 1).unwrap();
        assert_eq!(dev.len(), 18);
        assert_eq!(&dev[8..12], &[0x50, 0x10, 0x07, 0x04]);
        assert_eq!(config.len(), raw.len() - 18);
        // Only the configuration the kernel chose counts: 0 means the device is
        // not configured yet, and a missing attribute is nothing to describe.
        let chosen = sysfs_with(&[("bConfigurationValue", "2")]);
        assert_eq!(active_config(chosen.path()), Some(2));
        let unconfigured = sysfs_with(&[("bConfigurationValue", "0")]);
        assert_eq!(active_config(unconfigured.path()), None);
        assert_eq!(active_config(Path::new("/no-such-usb-device")), None);
        // Two configurations: the block with the requested value is returned.
        let two = descriptors(&[1, 2]);
        assert_eq!(split_descriptors(&two, 1).unwrap().1[5], 1);
        assert_eq!(split_descriptors(&two, 2).unwrap().1[5], 2);
        // A configuration value that is not on the device has no block: answering
        // with configuration 1 would describe and authorize the wrong interfaces.
        assert_eq!(split_descriptors(&two, 9), None);
        assert_eq!(split_descriptors(&descriptors(&[1]), 2), None);
        // A device descriptor only, and a truncated blob, have no configuration.
        assert!(split_descriptors(&descriptors(&[]), 1).is_none());
        assert!(split_descriptors(&raw[..20], 1).is_none());
        assert!(split_descriptors(&[], 1).is_none());
    }

    #[test]
    fn interfaces_are_reported_with_their_verdict() {
        assert_eq!(
            iface_json(&fido()),
            json!({
                "number": 1,
                "class": 3,
                "subclass": 0,
                "protocol": 0,
                "backend": "hid",
                "reason": null,
                "in": 1,
                "out": 1,
            })
        );
    }

    #[test]
    fn selection_becomes_one_hid_instance_per_interface() {
        let picks = choose(
            &select(r#"{"select":[{"interface":1,"backend":"hid"}]}"#),
            &[fido()],
        )
        .unwrap();
        assert_eq!(picks.len(), 1);
        assert_eq!(
            (
                picks[0].pt,
                picks[0].interface,
                picks[0].in_ep,
                picks[0].in_size,
                picks[0].out_ep,
                picks[0].desc_len,
            ),
            (0, 1, 0x84, 64, Some(0x04), 64)
        );
    }

    #[test]
    fn rejected_selections_are_refused() {
        let fido = vec![fido()];
        // An interface that is not there, and one the classifier rejected.
        for (json, why) in [
            (r#"{"select":[]}"#, "empty"),
            (r#"{"select":[{"interface":7,"backend":"hid"}]}"#, "missing"),
            (
                r#"{"select":[{"interface":1,"backend":"vendor"}]}"#,
                "backend",
            ),
        ] {
            let (reason, why) = choose(&select(json), &fido)
                .err()
                .unwrap_or_else(|| panic!("{why}"));
            assert_eq!(reason, "select", "{why}");
        }
        // A boot keyboard interface is refused even if kvmd asked for it.
        let mut raw = descriptors(&[1]);
        // Interface descriptor 1 starts after the 18-byte device descriptor and
        // the 9-byte configuration header: subclass and protocol become 1/1.
        raw[27 + 6] = 1;
        raw[27 + 7] = 1;
        let ifaces = usbdesc::parse_config(split_descriptors(&raw, 1).unwrap().1).unwrap();
        let (reason, _) = choose(
            &select(r#"{"select":[{"interface":1,"backend":"hid"}]}"#),
            &ifaces,
        )
        .err()
        .unwrap();
        assert_eq!(reason, "select");
    }

    #[test]
    fn selection_rejects_duplicates_and_more_than_four_hids() {
        let five = hid_interfaces(&[1, 2, 3, 4, 5]);
        // One interface may not be relayed twice: it would be claimed and
        // published a second time under another `f_hid` instance.
        for numbers in [[1u8, 1].as_slice(), [2, 3, 2].as_slice()] {
            let (reason, _) = choose(&select_hid(numbers), &five).err().unwrap();
            assert_eq!(reason, "select", "{numbers:?}");
        }
        // `f_hid` has four instances, so five interfaces cannot all be relayed.
        let (reason, _) = choose(&select_hid(&[1, 2, 3, 4, 5]), &five).err().unwrap();
        assert_eq!(reason, "select");
        // Four is the limit and still works, numbered hid.pt0..hid.pt3.
        let picks = choose(&select_hid(&[1, 2, 3, 4]), &five).unwrap();
        assert_eq!(
            picks
                .iter()
                .map(|p| (p.pt, p.interface))
                .collect::<Vec<_>>(),
            vec![(0, 1), (1, 2), (2, 3), (3, 4)]
        );
    }

    #[test]
    fn ffs_selection_counts_every_endpoint_and_not_f_hid() {
        // Interface 1: FIDO HID. Interface 2: vendor bulk IN 0x81, OUT 0x02.
        // Interface 3: mass storage, which no backend takes.
        let mut ifaces = hid_interfaces(&[1]);
        let vendor = |number: u8, class: u8| Interface {
            number,
            alts: vec![usbdesc::AltSetting {
                alt: 0,
                class,
                subclass: 0,
                protocol: 0,
                endpoints: vec![
                    usbdesc::Endpoint {
                        address: 0x81,
                        attributes: 2,
                        max_packet: 512,
                        interval: 0,
                    },
                    usbdesc::Endpoint {
                        address: 0x02,
                        attributes: 2,
                        max_packet: 512,
                        interval: 0,
                    },
                ],
                extra: Vec::new(),
            }],
        };
        ifaces.push(vendor(2, 0xFF));
        ifaces.push(vendor(3, 0x08));
        let picks = choose(
            &select(
                r#"{"select":[{"interface":2,"backend":"ffs"},{"interface":1,"backend":"hid"}]}"#,
            ),
            &ifaces,
        )
        .unwrap();
        assert_eq!(
            picks
                .iter()
                .map(|p| (p.pt, p.interface, p.ffs, p.ins, p.outs))
                .collect::<Vec<_>>(),
            vec![(0, 2, true, 1, 1), (1, 1, false, 1, 1)]
        );
        // kvmd moves a HID interface to FunctionFS when f_hid is full.
        let picks = choose(
            &select(r#"{"select":[{"interface":1,"backend":"ffs"}]}"#),
            &ifaces,
        )
        .unwrap();
        assert!(picks[0].ffs);
        // A vendor interface is not an f_hid candidate, and a rejected
        // interface is not hosted on FunctionFS either.
        for json in [
            r#"{"select":[{"interface":2,"backend":"hid"}]}"#,
            r#"{"select":[{"interface":3,"backend":"ffs"}]}"#,
        ] {
            let (reason, _) = choose(&select(json), &ifaces).err().unwrap();
            assert_eq!(reason, "select", "{json}");
        }
        // Only f_hid instances are limited to four.
        let five = hid_interfaces(&[1, 2, 3, 4, 5]);
        let mixed = select(
            r#"{"select":[{"interface":1,"backend":"hid"},{"interface":2,"backend":"hid"},
            {"interface":3,"backend":"hid"},{"interface":4,"backend":"hid"},
            {"interface":5,"backend":"ffs"}]}"#,
        );
        assert_eq!(choose(&mixed, &five).unwrap().len(), 5);
    }

    #[test]
    fn usbfs_address_uses_busnum_and_devnum() {
        // A real bus 3 / address 2 device: `dev` holds the usbfs minor,
        // (busnum - 1) * 128 + devnum - 1, i.e. 189:257, not the numbers.
        let bus3 = sysfs_with(&[("dev", "189:257"), ("busnum", "3"), ("devnum", "2")]);
        assert_eq!(usbfs_address(bus3.path()), Some((3, 2)));
        // A minor that fits in a byte is still not an address: 115:7 is bus 1,
        // address 8, and looking for bus 115 would find nothing.
        let bus1 = sysfs_with(&[("dev", "115:7"), ("busnum", "1"), ("devnum", "8")]);
        assert_eq!(usbfs_address(bus1.path()), Some((1, 8)));
        // A missing attribute, a zero placeholder or junk is no address at all.
        assert_eq!(
            usbfs_address(sysfs_with(&[("dev", "189:257")]).path()),
            None
        );
        assert_eq!(usbfs_address(sysfs_with(&[("busnum", "3")]).path()), None);
        assert_eq!(usbfs_address(sysfs_with(&[("devnum", "2")]).path()), None);
        assert_eq!(
            usbfs_address(sysfs_with(&[("busnum", "0"), ("devnum", "2")]).path()),
            None
        );
        assert_eq!(
            usbfs_address(sysfs_with(&[("busnum", "3"), ("devnum", "0")]).path()),
            None
        );
        assert_eq!(
            usbfs_address(sysfs_with(&[("busnum", "x"), ("devnum", "2")]).path()),
            None
        );
        assert_eq!(usbfs_address(Path::new("/no-such-usb-device")), None);
    }

    #[test]
    fn hidg_device_numbers_are_parsed() {
        assert_eq!(hidg_node("239:1\n"), Some(PathBuf::from("/dev/hidg1")));
        // Before the gadget binds, the instance has no major number yet.
        assert_eq!(hidg_node("0:1\n"), None);
        assert_eq!(hidg_node("junk"), None);
    }

    #[test]
    fn select_line_is_one_json_object() {
        let sel = select(
            r#"{"select":[{"interface":1,"backend":"hid"},{"interface":2,"backend":"ffs"}]}"#,
        );
        assert_eq!(sel.select.len(), 2);
        assert_eq!(sel.select[1].backend, "ffs");
        // kvmd sends one object per line; anything else is a protocol error.
        for bad in ["{}", "[]", r#"{"select":"x"}"#] {
            assert!(serde_json::from_str::<Select>(bad).is_err(), "{bad}");
        }
    }

    #[test]
    fn hid_instance_files_are_written() {
        let dir = tempfile::tempdir().unwrap();
        let report_desc = vec![0x06, 0xD0, 0xF1, 0x09, 0x01, 0x81, 0x02, 0x40];
        let attrs = usbdesc::hid_attrs(Speed::Full, &fido(), report_desc.clone());
        write_hid(dir.path(), 0, &attrs, &report_desc).unwrap();
        write_endpoints(dir.path(), 1, 1).unwrap();
        let at = dir.path().join("hid.pt0");
        assert_eq!(fs::read_to_string(at.join("subclass")).unwrap(), "0\n");
        assert_eq!(fs::read_to_string(at.join("protocol")).unwrap(), "0\n");
        assert_eq!(
            fs::read_to_string(at.join("report_length")).unwrap(),
            "64\n"
        );
        assert_eq!(
            fs::read_to_string(at.join("no_out_endpoint")).unwrap(),
            "0\n"
        );
        assert_eq!(fs::read_to_string(at.join("interval")).unwrap(), "4\n");
        // configfs takes the descriptor verbatim: no trailing newline.
        assert_eq!(fs::read(at.join("report_desc")).unwrap(), report_desc);
        assert_eq!(
            fs::read_to_string(dir.path().join("endpoints")).unwrap(),
            "1 1\n"
        );
    }

    #[test]
    fn stale_functions_are_removed_and_kvmd_files_kept() {
        let dir = tempfile::tempdir().unwrap();
        fs::create_dir_all(dir.path().join("hid.pt0")).unwrap();
        fs::write(dir.path().join("hid.pt0").join("interval"), "4\n").unwrap();
        fs::create_dir_all(dir.path().join("ffs.pt3")).unwrap();
        fs::write(dir.path().join("endpoints"), "3 2\n").unwrap();
        fs::write(dir.path().join("session.json"), "{}").unwrap();
        clear_dir(dir.path()).unwrap();
        assert!(!dir.path().join("hid.pt0").exists());
        assert!(!dir.path().join("ffs.pt3").exists());
        assert!(!dir.path().join("endpoints").exists());
        assert!(dir.path().join("session.json").exists());
        // The first session's directory is created on demand.
        let nested = dir.path().join("sub").join("pt");
        clear_dir(&nested).unwrap();
        assert!(nested.is_dir());
    }

    /// A USB/IP peer that reads the 40-byte IMPORT request and then keeps the
    /// connection open without ever answering, the way a half-dead usbipd does.
    /// The receiver yields what the peer saw, so a test can check the request
    /// really went out before the wait is judged.
    fn silent_peer() -> (TcpStream, Receiver<Vec<u8>>) {
        let listener = TcpListener::bind("127.0.0.1:0").unwrap();
        let client = TcpStream::connect(listener.local_addr().unwrap()).unwrap();
        let (peer, _) = listener.accept().unwrap();
        let (tx, rx) = channel();
        // The duplicate descriptor keeps the far end of the connection open
        // after `client` goes away, so our reads see no EOF and no reply.
        let mut remote = client.try_clone().unwrap();
        thread::spawn(move || {
            let mut request = vec![0u8; 40];
            if remote.read_exact(&mut request).is_ok() {
                let _ = tx.send(request);
            }
            // Stay attached and silent, as a wedged usbipd does; only the end of
            // the test closes the connection for this thread.
            let mut ignored = [0u8; 8];
            while remote.read(&mut ignored).unwrap_or(0) > 0 {}
        });
        drop(client);
        (peer, rx)
    }

    /// An Abort that never ends the run: nothing arrives and nothing closes.
    fn idle_abort() -> (Abort, mpsc::Sender<io::Result<String>>, mpsc::Sender<i32>) {
        let (lines_tx, lines) = channel();
        let (signals_tx, signals) = channel();
        (Abort { lines, signals }, lines_tx, signals_tx)
    }

    /// An Abort whose stdin is already closed.
    fn closed_stdin_abort() -> Abort {
        let (closed, lines) = channel();
        drop(closed);
        let (_signals_tx, signals) = channel();
        Abort { lines, signals }
    }

    /// Asserts the peer received exactly `request`, so a test that ends early
    /// really did get past sending the IMPORT request.
    fn assert_import_request(saw: Receiver<Vec<u8>>, request: &[u8]) {
        let seen = saw
            .recv_timeout(Duration::from_millis(900))
            .expect("the peer must see the IMPORT request");
        assert_eq!(seen, request);
    }

    #[test]
    fn import_wait_exits_when_stdin_closes() {
        let (peer, saw_request) = silent_peer();
        let request = usbip::import_request("1-1").unwrap();
        let started = Instant::now();
        match import_reply(
            &peer,
            &request,
            &closed_stdin_abort(),
            started + Duration::from_secs(30),
        ) {
            Waited::Gone(reason) => assert_eq!(reason, "stdin"),
            _ => panic!("closing stdin must end the import wait"),
        }
        assert_import_request(saw_request, &request);
        assert!(
            started.elapsed() < Duration::from_millis(900),
            "{:?}",
            started.elapsed()
        );
    }

    #[test]
    fn import_wait_exits_on_sigterm() {
        let (peer, saw_request) = silent_peer();
        let (abort, _lines, signals) = idle_abort();
        signals.send(libc::SIGTERM).unwrap();
        let request = usbip::import_request("1-1").unwrap();
        let started = Instant::now();
        match import_reply(&peer, &request, &abort, started + Duration::from_secs(30)) {
            Waited::Gone(reason) => assert_eq!(reason, "sigterm"),
            _ => panic!("SIGTERM must end the import wait"),
        }
        assert_import_request(saw_request, &request);
        assert!(
            started.elapsed() < Duration::from_millis(900),
            "{:?}",
            started.elapsed()
        );
        // SIGINT ends it the same way, under its own reason.
        assert_eq!(signal_reason(libc::SIGINT), "sigint");
    }

    #[test]
    fn import_reply_deadline_is_bounded() {
        let (peer, saw_request) = silent_peer();
        let (abort, _lines, _signals) = idle_abort();
        let request = usbip::import_request("1-1").unwrap();
        let started = Instant::now();
        let waited = import_reply(
            &peer,
            &request,
            &abort,
            started + Duration::from_millis(250),
        );
        assert!(matches!(waited, Waited::Failed(_)));
        assert_import_request(saw_request, &request);
        // The deadline holds even though the peer never answers: the handshake
        // has no unbounded read left.
        assert!(
            started.elapsed() < Duration::from_millis(1500),
            "{:?}",
            started.elapsed()
        );
    }

    /// A `Watched` over `peer`, as `import_reply` builds it.
    fn watched_over<'a>(peer: &'a TcpStream, abort: &'a Abort, deadline: Instant) -> Watched<'a> {
        Watched {
            sock: peer,
            deadline,
            abort,
            gone: None,
            ended: None,
        }
    }

    #[test]
    fn cancelled_import_read_keeps_the_parser_stopped() {
        let (peer, _saw) = silent_peer();
        let (abort, lines, signals) = idle_abort();
        signals.send(libc::SIGTERM).unwrap();
        let mut watched = watched_over(&peer, &abort, Instant::now() + Duration::from_secs(30));
        let mut buf = [0u8; 8];
        let first = watched.read(&mut buf).err().unwrap();
        // `read_exact` in `usbip::parse_import_reply` retries `Interrupted`, so
        // a cancelled wait that reports it would spin here at full CPU.
        assert_eq!(first.kind(), io::ErrorKind::BrokenPipe);
        assert_ne!(first.kind(), io::ErrorKind::Interrupted);
        assert_eq!(watched.gone, Some("sigterm"));
        let started = Instant::now();
        for _ in 0..4 {
            assert_eq!(watched.read(&mut buf).err().unwrap().kind(), first.kind());
            assert_eq!(
                watched.read_exact(&mut buf).err().unwrap().kind(),
                first.kind()
            );
        }
        assert!(
            started.elapsed() < Duration::from_millis(100),
            "a cancelled wait must not spin: {:?}",
            started.elapsed()
        );
        // The real parser over that wait: `read_exact` must hand the error back
        // instead of calling us again forever.
        let started = Instant::now();
        let parsed = usbip::parse_import_reply(&mut watched);
        assert!(parsed.is_err());
        assert!(
            started.elapsed() < Duration::from_millis(100),
            "parse_import_reply must stop at once: {:?}",
            started.elapsed()
        );
        // The first ending is the one that stands: a stdin that closes later
        // must not turn a SIGTERM stop into another reason.
        drop(lines);
        assert_eq!(watched.read(&mut buf).err().unwrap().kind(), first.kind());
        assert_eq!(watched.gone, Some("sigterm"));

        // A passed deadline ends the wait the same way, and stays ended.
        let (peer, _saw) = silent_peer();
        let (abort, _lines, _signals) = idle_abort();
        let mut expired = watched_over(&peer, &abort, Instant::now());
        for _ in 0..2 {
            assert_eq!(
                expired.read(&mut buf).err().unwrap().kind(),
                io::ErrorKind::TimedOut
            );
        }
        assert_eq!(expired.gone, None);
    }

    #[test]
    fn import_read_does_not_read_a_hung_up_peer_again() {
        // A peer that hangs up: the EOF is reported once and reused, so the
        // same EOF cannot walk back into the parser, and it stays a protocol
        // failure even if a signal arrives afterwards.
        let listener = TcpListener::bind("127.0.0.1:0").unwrap();
        let client = TcpStream::connect(listener.local_addr().unwrap()).unwrap();
        let (peer, _) = listener.accept().unwrap();
        drop(client);
        let (abort, _lines, signals) = idle_abort();
        let mut watched = watched_over(&peer, &abort, Instant::now() + Duration::from_secs(30));
        let mut buf = [0u8; 8];
        let started = Instant::now();
        assert_eq!(
            watched.read(&mut buf).err().unwrap().kind(),
            io::ErrorKind::UnexpectedEof
        );
        signals.send(libc::SIGTERM).unwrap();
        assert_eq!(
            watched.read(&mut buf).err().unwrap().kind(),
            io::ErrorKind::UnexpectedEof
        );
        assert_eq!(watched.gone, None);
        assert!(
            started.elapsed() < Duration::from_millis(100),
            "{:?}",
            started.elapsed()
        );
    }

    #[test]
    fn select_wait_stops_when_device_disappears() {
        let root = tempfile::tempdir().unwrap();
        // The imported device directory is gone: the USB/IP link died and the
        // kernel removed the device, so the session must not look ready.
        let gone = root.path().join("3-1");
        let (abort, _lines, _signals) = idle_abort();
        let started = Instant::now();
        let err = wait_for_select(&abort, Duration::from_millis(10), &gone)
            .err()
            .unwrap();
        assert_eq!(err, ("device_gone", 1));
        assert!(
            started.elapsed() < Duration::from_millis(500),
            "{:?}",
            started.elapsed()
        );
        // A device that is still there accepts kvmd's selection as usual.
        let present = root.path().join("3-2");
        fs::create_dir(&present).unwrap();
        let (lines_tx, lines) = channel();
        let (_signals_tx, signals) = channel();
        lines_tx
            .send(Ok(r#"{"select":[{"interface":1,"backend":"hid"}]}"#.into()))
            .unwrap();
        let abort = Abort { lines, signals };
        let select = wait_for_select(&abort, Duration::from_millis(10), &present).unwrap();
        assert_eq!(select.select[0].interface, 1);
    }

    #[test]
    fn device_and_gadget_waits_use_shared_deadlines() {
        let (abort, _lines, _signals) = idle_abort();
        // Three gadget objects in one stage share its 300 ms instead of each
        // starting a fresh 10 s wait, which is what would exceed kvmd's 15 s.
        let stage = Stage::new("gadget", Duration::from_millis(300));
        let started = Instant::now();
        for pt in 0..3 {
            let err = wait_for(&stage, &abort, &mut || Option::<u8>::None)
                .err()
                .unwrap_or_else(|| panic!("hid.pt{pt} must time out"));
            assert_eq!(err, ("gadget", 1));
        }
        assert!(
            started.elapsed() < Duration::from_millis(700),
            "{:?}",
            started.elapsed()
        );
        // A second stage keeps its own deadline and reports its own step, and a
        // value found before the deadline still wins.
        let device = Stage::new("device", Duration::from_millis(200));
        assert_eq!(wait_for(&device, &abort, &mut || Some(7)).unwrap(), 7);
        let err = wait_for(&device, &abort, &mut || Option::<u8>::None)
            .err()
            .unwrap();
        assert_eq!(err, ("device", 1));
        // An expired stage accepts nothing: entering the next wait on spent
        // budget must fail even though the node is there now, or the session
        // would report prepared/running past what kvmd waits for.
        let spent = Stage::new("gadget", Duration::from_millis(1));
        thread::sleep(Duration::from_millis(30));
        let err = wait_for(&spent, &abort, &mut || Some(7u8)).err().unwrap();
        assert_eq!(err, ("gadget", 1));
        // A probe that only succeeds after crossing the deadline is refused
        // the same way: the late node appeared after kvmd gave up.
        let late = Stage::new("gadget", Duration::from_millis(50));
        let err = wait_for(&late, &abort, &mut || {
            thread::sleep(Duration::from_millis(120));
            Some(7u8)
        })
        .err()
        .unwrap();
        assert_eq!(err, ("gadget", 1));
    }

    #[test]
    fn signals_are_blocked_before_watchers_start() {
        // `read_stdin` needs the proof that the mask is in place, so the stdin
        // thread cannot be started before it; check the mask of this thread,
        // which is the mask the watcher thread inherits.
        let (blocked, _signals) = block_signals().unwrap();
        let _lines = read_stdin(&blocked);
        let tid = unsafe { libc::gettid() };
        let status = fs::read_to_string(format!("/proc/self/task/{tid}/status")).unwrap();
        let mask = status
            .lines()
            .find_map(|line| line.strip_prefix("SigBlk:"))
            .and_then(|hex| u64::from_str_radix(hex.trim(), 16).ok())
            .expect("SigBlk in the thread status");
        // Signal N is bit N-1 of the mask.
        assert_ne!(mask & (1u64 << (libc::SIGINT - 1)), 0);
        assert_ne!(mask & (1u64 << (libc::SIGTERM - 1)), 0);
    }
}
