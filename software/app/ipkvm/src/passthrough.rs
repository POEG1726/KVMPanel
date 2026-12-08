pub mod budget;

use crate::{usb_budget, usb_maintenance::normal_access, ApiError, App, JsonBody};
use axum::{
    extract::State,
    http::HeaderMap,
    routing::{get, post},
    Json, Router,
};
use budget::{Need, Plan};
use serde::{Deserialize, Serialize};
use serde_json::{json, Value};
use std::{
    collections::BTreeSet,
    ffi::{OsStr, OsString},
    fs::{self, File},
    io::{self, BufRead, BufReader, Write},
    os::{
        fd::{AsRawFd, FromRawFd, OwnedFd},
        unix::{ffi::OsStrExt, fs::DirBuilderExt},
    },
    path::{Path, PathBuf},
    process::{Child, Command, Stdio},
    sync::{mpsc, Arc, Mutex},
    time::Duration,
};

const TIMEOUT: Duration = Duration::from_secs(15);
const FUNCTIONS: &str = "/sys/kernel/config/usb_gadget/kvmpanel/functions";
const VHCI_STATUS: &str = "/sys/devices/platform/vhci_hcd.0/status";
type Reply = Result<Json<Value>, ApiError>;

pub(crate) struct Passthrough {
    dir: PathBuf,
    program: OsString,
    status: Mutex<Status>,
    // Session operations also hold cfg.apply. Status reads can run during I/O.
    session: Mutex<Option<Session>>,
}

#[derive(Clone, Copy, Default, PartialEq, Eq, Serialize)]
#[serde(rename_all = "snake_case")]
enum Phase {
    #[default]
    Idle,
    Probing,
    Ready,
    Switching,
    Active,
    Restoring,
}

#[derive(Default, Serialize)]
struct Status {
    #[serde(rename = "state")]
    phase: Phase,
    server: Option<String>,
    busid: Option<String>,
    device: Option<Value>,
    plan: Option<Value>,
    error: Option<String>,
    #[serde(skip)]
    recovery: Option<Snapshot>,
    #[serde(skip)]
    storage_enabled: Option<bool>,
}

#[derive(Clone, Deserialize, Serialize)]
struct Snapshot {
    pid: u32,
    port: Option<u32>,
    usb: Value,
}

struct Session {
    proxy: Proxy,
    snapshot: Snapshot,
    switched: bool,
    _role: Option<File>,
}

struct Proxy {
    child: Child,
    events: mpsc::Receiver<Value>,
    token: Arc<()>,
}

impl Drop for Proxy {
    fn drop(&mut self) {
        let _ = self.child.kill();
        let _ = self.child.wait();
    }
}

impl Proxy {
    fn spawn(app: &App, server: &str, busid: &str) -> io::Result<Self> {
        let pt = &app.passthrough;
        fs::DirBuilder::new()
            .recursive(true)
            .mode(0o700)
            .create(&pt.dir)?;
        let mut child = Command::new(&pt.program)
            .args(["run", "--server", server, "--busid", busid, "--dir"])
            .arg(&pt.dir)
            .stdin(Stdio::piped())
            .stdout(Stdio::piped())
            .spawn()?;
        let stdout = child.stdout.take().unwrap();
        let (send, events) = mpsc::sync_channel(8);
        let weak = Arc::downgrade(&app.0);
        let token = Arc::new(());
        let monitor_token = token.clone();
        std::thread::spawn(move || {
            let mut reason = "proxy_exit".to_owned();
            for line in BufReader::new(stdout).lines() {
                let Ok(event) = line
                    .and_then(|line| serde_json::from_str::<Value>(&line).map_err(io::Error::from))
                else {
                    reason = "proxy_protocol".into();
                    break;
                };
                let terminal = matches!(event["event"].as_str(), Some("stopped" | "error"));
                if terminal {
                    reason = event["reason"].as_str().unwrap_or("proxy_exit").into();
                }
                if send.try_send(event).is_err() || terminal {
                    break;
                }
            }
            drop(send);
            if let Some(inner) = weak.upgrade() {
                App(inner).passthrough_exited(&monitor_token, reason);
            }
        });
        Ok(Self {
            child,
            events,
            token,
        })
    }

    fn event(&self, expected: &str) -> Result<Value, ApiError> {
        let event = self.events.recv_timeout(TIMEOUT).map_err(|err| {
            proxy_error(match err {
                mpsc::RecvTimeoutError::Timeout => "proxy_timeout",
                mpsc::RecvTimeoutError::Disconnected => "proxy_exit",
            })
        })?;
        match event["event"].as_str() {
            Some(name) if name == expected => Ok(event),
            Some("error" | "stopped") => Err(proxy_error(
                event["reason"].as_str().unwrap_or("proxy_exit"),
            )),
            _ => Err(proxy_error("proxy_protocol")),
        }
    }

    fn select(&mut self, selected: &[Selection]) -> Result<(), ApiError> {
        let stdin = self.child.stdin.as_mut().unwrap();
        writeln!(stdin, "{}", json!({"select":selected})).map_err(|_| proxy_error("proxy_exit"))
    }
}

impl Passthrough {
    pub(crate) fn new(data: &Path, sim: bool) -> Self {
        Self {
            dir: if sim {
                data.canonicalize()
                    .unwrap_or_else(|_| data.into())
                    .join("pt")
            } else {
                "/run/kvmpanel-pt".into()
            },
            program: std::env::var_os("KVMD_USBPROXY")
                .unwrap_or_else(|| "/usr/sbin/kvmpanel-usbproxy".into()),
            status: Mutex::default(),
            session: Mutex::default(),
        }
    }

    pub(crate) fn require_idle(&self) -> Result<(), ApiError> {
        let status = self.status.lock().unwrap();
        if status.phase != Phase::Idle || status.recovery.is_some() {
            return Err(ApiError::new(409, "passthrough_active"));
        }
        Ok(())
    }

    pub(crate) fn storage_enabled(&self) -> Option<bool> {
        self.status.lock().unwrap().storage_enabled
    }

    fn journal(&self) -> PathBuf {
        self.dir.join("session.json")
    }

    fn detach(&self, port: u32, sim: bool) -> io::Result<()> {
        let status = Command::new(&self.program)
            .args(["detach", "--port", &port.to_string()])
            .status()?;
        // The stopped proxy or the kernel may have detached the port first.
        if status.success()
            || (!sim
                && fs::read_to_string(VHCI_STATUS).is_ok_and(|rows| {
                    rows.lines().any(|line| {
                        let mut columns = line.split_whitespace();
                        matches!(columns.next(), Some("hs" | "ss"))
                            && columns.next().and_then(|n| n.parse().ok()) == Some(port)
                            && columns.next() == Some("004")
                    })
                }))
        {
            Ok(())
        } else {
            Err(io::Error::other(format!(
                "USB proxy detach exited with {status}"
            )))
        }
    }

    fn clear_files(&self) -> io::Result<()> {
        let entries = match fs::read_dir(&self.dir) {
            Ok(entries) => entries,
            Err(error) if error.kind() == io::ErrorKind::NotFound => return Ok(()),
            Err(error) => return Err(error),
        };
        for entry in entries {
            let entry = entry?;
            if entry.file_name() == "session.json" {
                continue;
            }
            if entry.file_type()?.is_dir() {
                fs::remove_dir_all(entry.path())?;
            } else {
                fs::remove_file(entry.path())?;
            }
        }
        match fs::remove_file(self.journal()) {
            Err(error) if error.kind() == io::ErrorKind::NotFound => Ok(()),
            result => result,
        }
    }

    fn stop_orphan(&self, pid: u32) -> io::Result<()> {
        let Ok(pid) = i32::try_from(pid) else {
            return Ok(());
        };
        if pid <= 1 {
            return Ok(());
        }
        // Pin the process while checking the command line to avoid PID reuse.
        let fd = unsafe { libc::syscall(libc::SYS_pidfd_open, pid, 0) };
        if fd < 0 {
            let error = io::Error::last_os_error();
            return if error.raw_os_error() == Some(libc::ESRCH) {
                Ok(())
            } else {
                Err(error)
            };
        }
        let fd = unsafe { OwnedFd::from_raw_fd(fd as i32) };
        let cmdline = match fs::read(format!("/proc/{pid}/cmdline")) {
            Ok(cmdline) => cmdline,
            Err(error) if error.kind() == io::ErrorKind::NotFound => return Ok(()),
            Err(error) => return Err(error),
        };
        let args: Vec<_> = cmdline
            .strip_suffix(&[0])
            .unwrap_or(&cmdline)
            .split(|b| *b == 0)
            .collect();
        if args.len() < 8
            || !args[..args.len() - 7].contains(&self.program.as_os_str().as_bytes())
            || args[args.len() - 7] != b"run"
            || !args.ends_with(&[b"--dir", self.dir.as_os_str().as_bytes()])
        {
            return Ok(());
        }
        let signal = unsafe {
            libc::syscall(
                libc::SYS_pidfd_send_signal,
                fd.as_raw_fd(),
                libc::SIGKILL,
                std::ptr::null::<libc::siginfo_t>(),
                0,
            )
        };
        if signal < 0 {
            let error = io::Error::last_os_error();
            if error.raw_os_error() != Some(libc::ESRCH) {
                return Err(error);
            }
        }
        let mut poll = libc::pollfd {
            fd: fd.as_raw_fd(),
            events: libc::POLLIN,
            revents: 0,
        };
        match unsafe { libc::poll(&mut poll, 1, 2000) } {
            n if n > 0 => Ok(()),
            0 => Err(io::ErrorKind::TimedOut.into()),
            _ => Err(io::Error::last_os_error()),
        }
    }
}

impl App {
    fn pt_status(&self, update: impl FnOnce(&mut Status)) {
        update(&mut self.passthrough.status.lock().unwrap());
        self.emit("usb_passthrough");
    }

    fn pt_reenumerated(&self) {
        self.mcp.host.clear();
        self.companion.reset_cards();
        self.emit("usb_reenumerated");
    }

    // Call with cfg.apply held. A valid journal is kept if restoration fails.
    pub(crate) fn recover_passthrough(&self) -> Result<bool, ApiError> {
        let pt = &self.passthrough;
        let pending = {
            let status = pt.status.lock().unwrap();
            if status.phase != Phase::Idle {
                return Ok(false);
            }
            status.recovery.clone()
        };
        let snapshot = if let Some(snapshot) = pending {
            snapshot
        } else {
            match fs::read(pt.journal()) {
                Ok(bytes) => serde_json::from_slice(&bytes).unwrap_or_else(|error| {
                    eprintln!("kvmd: invalid passthrough journal: {error}");
                    self.fallback_snapshot()
                }),
                Err(error) if error.kind() == io::ErrorKind::NotFound => {
                    if self.sim || !gadget_has_passthrough()? {
                        return Ok(false);
                    }
                    self.fallback_snapshot()
                }
                Err(error) => return Err(error.into()),
            }
        };
        self.pt_status(|status| status.phase = Phase::Restoring);
        let result = normal_access(self.sim).and_then(|_role| {
            let stopped = pt.stop_orphan(snapshot.pid).map_err(ApiError::device);
            self.pt_cleanup(&snapshot, true, stopped)
        });
        self.pt_idle(None, result.is_err().then_some(snapshot));
        result.map(|()| true)
    }

    fn fallback_snapshot(&self) -> Snapshot {
        Snapshot {
            pid: 0,
            port: None,
            usb: self.applied_usb(),
        }
    }

    fn pt_idle(&self, error: Option<String>, recovery: Option<Snapshot>) {
        self.pt_status(|status| {
            *status = Status {
                error: recovery
                    .as_ref()
                    .map(|_| "passthrough_restore_failed".into())
                    .or(error),
                recovery,
                storage_enabled: status.storage_enabled,
                ..Status::default()
            };
        });
    }

    fn pt_cleanup(
        &self,
        snapshot: &Snapshot,
        switched: bool,
        stopped: Result<(), ApiError>,
    ) -> Result<(), ApiError> {
        let pt = &self.passthrough;
        let detached = snapshot
            .port
            .map_or(Ok(()), |port| pt.detach(port, self.sim))
            .map_err(ApiError::device);
        if switched {
            self.storage
                .with_gadget_args(snapshot.usb["storage"] == true, |media| {
                    pt.status.lock().unwrap().storage_enabled = Some(false);
                    self.hw
                        .apply_usb(&snapshot.usb, &media)
                        .map_err(ApiError::device)?;
                    pt.status.lock().unwrap().storage_enabled = None;
                    Ok(())
                })?;
            self.pt_reenumerated();
        }
        stopped.and(detached)?;
        pt.clear_files()?;
        Ok(())
    }

    fn pt_end(&self, session: Session, error: Option<String>) -> Result<(), ApiError> {
        self.pt_status(|status| status.phase = Phase::Restoring);
        let Session {
            proxy,
            snapshot,
            switched,
            _role,
        } = session;
        drop(proxy);
        let result = self.pt_cleanup(&snapshot, switched, Ok(()));
        self.pt_idle(error, result.is_err().then_some(snapshot));
        result
    }

    fn passthrough_exited(&self, token: &Arc<()>, reason: String) {
        let _apply = self.cfg.apply.lock().unwrap();
        let mut stored = self.passthrough.session.lock().unwrap();
        if stored
            .as_ref()
            .is_some_and(|session| Arc::ptr_eq(&session.proxy.token, token))
        {
            let session = stored.take().unwrap();
            drop(stored);
            let _ = self.pt_end(session, Some(reason));
        }
    }

    fn pt_probe(&self, server: String, busid: String) -> Result<Value, ApiError> {
        let _apply = self.cfg.apply.lock().unwrap();
        let pt = &self.passthrough;
        let _role = normal_access(self.sim)?;
        if pt.status.lock().unwrap().phase == Phase::Ready {
            let old = pt.session.lock().unwrap().take().unwrap();
            self.pt_end(old, None)?;
        }
        pt.require_idle()?;
        self.pt_status(|status| {
            *status = Status {
                phase: Phase::Probing,
                server: Some(server.clone()),
                busid: Some(busid.clone()),
                ..Status::default()
            };
        });
        let proxy = match Proxy::spawn(self, &server, &busid) {
            Ok(proxy) => proxy,
            Err(err) => {
                eprintln!("kvmd: cannot start USB proxy: {err}");
                self.pt_idle(Some("proxy_spawn".into()), None);
                return Err(proxy_error("proxy_spawn"));
            }
        };
        let mut session = Session {
            snapshot: Snapshot {
                pid: proxy.child.id(),
                port: None,
                usb: self.applied_usb(),
            },
            proxy,
            switched: false,
            _role,
        };
        let result = (|| {
            let attached = session.proxy.event("attached")?;
            let port = attached["port"]
                .as_u64()
                .and_then(|n| u32::try_from(n).ok())
                .ok_or_else(|| proxy_error("proxy_protocol"))?;
            session.snapshot.port = Some(port);
            crate::save(&pt.journal(), &session.snapshot)?;
            let mut event = session.proxy.event("device")?;
            if let Some(device) = event.get_mut("device") {
                event = device.take();
            } else if let Some(fields) = event.as_object_mut() {
                fields.remove("event");
            }
            if !event["interfaces"].is_array() {
                return Err(proxy_error("proxy_protocol"));
            }
            Ok(event)
        })();
        match result {
            Ok(device) => {
                *pt.session.lock().unwrap() = Some(session);
                self.pt_status(|status| {
                    status.phase = Phase::Ready;
                    status.device = Some(device.clone());
                });
                Ok(device)
            }
            Err(err) => {
                let _ = self.pt_end(session, Some(error_reason(&err)));
                Err(err)
            }
        }
    }

    fn pt_connect(&self, interfaces: BTreeSet<u8>, dry_run: bool) -> Result<Value, ApiError> {
        let _apply = self.cfg.apply.lock().unwrap();
        let pt = &self.passthrough;
        let device = {
            let status = pt.status.lock().unwrap();
            if status.phase != Phase::Ready {
                return Err(
                    if status.phase == Phase::Idle && status.recovery.is_none() {
                        ApiError::new(409, "passthrough_not_ready")
                    } else {
                        ApiError::new(409, "passthrough_active")
                    },
                );
            }
            status.device.clone().unwrap()
        };
        let usb = self.applied_usb();
        let storage_free = match self.storage.with_gadget_args(false, |_| Ok(())) {
            Ok(()) => true,
            Err(error) if error.code == "in_use" => false,
            Err(error) => return Err(error),
        };
        let (mut selected, mut need) = selections(&device, interfaces)?;
        let plan = select_plan(&usb, &mut selected, &mut need, storage_free)?;
        let base = usb_budget(&plan.usb);
        let view = json!({
            "released": plan.released,
            "in": base["in"].as_u64().unwrap() + u64::from(need.r#in),
            "out": base["out"].as_u64().unwrap() + u64::from(need.out),
        });
        if dry_run {
            self.pt_status(|status| status.plan = Some(view.clone()));
            return Ok(json!({"plan":view}));
        }
        let mut session = pt.session.lock().unwrap().take().unwrap();
        self.pt_status(|status| {
            status.phase = Phase::Switching;
            status.plan = Some(view.clone());
        });
        session.switched = true;
        let result = (|| {
            session.proxy.select(&selected)?;
            let prepared = session.proxy.event("prepared")?;
            if prepared["in"] != need.r#in
                || prepared["out"] != need.out
                || prepared["hid"] != need.hid
            {
                return Err(proxy_error("proxy_protocol"));
            }
            let storage = plan.usb["storage"] == true;
            let extra = [(
                OsStr::new("PASSTHROUGH_DIR").into(),
                pt.dir.clone().into_os_string(),
            )];
            self.storage
                .with_gadget_args(storage, |media| {
                    pt.status.lock().unwrap().storage_enabled = Some(storage);
                    self.hw
                        .apply_usb_extra(&plan.usb, &media, &extra)
                        .map_err(ApiError::device)
                })
                .map_err(|err| {
                    // Media may have been mounted after planning.
                    if !storage && err.code == "in_use" {
                        if let Err(missing) = budget::plan(&usb, need, false) {
                            return endpoints_full(missing);
                        }
                    }
                    err
                })?;
            session.proxy.event("running")?;
            Ok(())
        })();
        if let Err(err) = result {
            let _ = self.pt_end(session, Some(error_reason(&err)));
            return Err(err);
        }
        *pt.session.lock().unwrap() = Some(session);
        self.pt_status(|status| status.phase = Phase::Active);
        self.pt_reenumerated();
        Ok(json!({"plan":view}))
    }

    fn pt_disconnect(&self) -> Result<Value, ApiError> {
        let _apply = self.cfg.apply.lock().unwrap();
        let session = self.passthrough.session.lock().unwrap().take();
        if let Some(session) = session {
            self.pt_end(session, None)?;
        } else {
            self.recover_passthrough()?;
        }
        Ok(json!({"state":"idle"}))
    }
}

fn gadget_has_passthrough() -> io::Result<bool> {
    let entries = match fs::read_dir(FUNCTIONS) {
        Ok(entries) => entries,
        Err(error) if error.kind() == io::ErrorKind::NotFound => return Ok(false),
        Err(error) => return Err(error),
    };
    for entry in entries {
        let name = entry?.file_name();
        let name = name.as_bytes();
        if name.starts_with(b"hid.pt") || name.starts_with(b"ffs.pt") {
            return Ok(true);
        }
    }
    Ok(false)
}

#[derive(Serialize)]
struct Selection {
    interface: u8,
    backend: &'static str,
}

fn selections(device: &Value, numbers: BTreeSet<u8>) -> Result<(Vec<Selection>, Need), ApiError> {
    let mut selected = Vec::with_capacity(numbers.len());
    let mut need = Need::default();
    for number in numbers {
        let interface = device["interfaces"]
            .as_array()
            .unwrap()
            .iter()
            .find(|interface| interface["number"] == number)
            .ok_or_else(|| ApiError::new(400, "invalid_interfaces"))?;
        let backend = match interface["backend"].as_str() {
            Some("hid") => "hid",
            Some("ffs") => "ffs",
            _ => return Err(ApiError::new(400, "unsupported_interface")),
        };
        let count = |field: &str| {
            interface[field]
                .as_u64()
                .and_then(|n| u8::try_from(n).ok())
                .ok_or_else(|| proxy_error("proxy_protocol"))
        };
        need.r#in = need.r#in.saturating_add(count("in")?);
        need.out = need.out.saturating_add(count("out")?);
        need.hid = need.hid.saturating_add(u8::from(backend == "hid"));
        selected.push(Selection {
            interface: number,
            backend,
        });
    }
    Ok((selected, need))
}

fn select_plan(
    usb: &Value,
    selected: &mut [Selection],
    need: &mut Need,
    storage_free: bool,
) -> Result<Plan, ApiError> {
    let original_gap = match budget::plan(usb, *need, storage_free) {
        Ok(plan) => return Ok(plan),
        Err(gap) => gap,
    };
    if original_gap.in_missing != 0 || original_gap.out_missing != 0 {
        return Err(endpoints_full(original_gap));
    }
    // Retain as many f_hid interfaces as the budget permits.
    for selection in selected.iter_mut().rev().filter(|s| s.backend == "hid") {
        selection.backend = "ffs";
        need.hid -= 1;
        if let Ok(plan) = budget::plan(usb, *need, storage_free) {
            return Ok(plan);
        }
    }
    Err(endpoints_full(original_gap))
}

fn endpoints_full(gap: budget::Missing) -> ApiError {
    ApiError::new(409, "endpoints_full").with_detail(json!(gap))
}

fn proxy_error(reason: &str) -> ApiError {
    ApiError::new(502, "passthrough_unreachable").with_detail(json!({"reason":reason}))
}

fn error_reason(error: &ApiError) -> String {
    error
        .detail
        .as_ref()
        .and_then(|detail| detail["reason"].as_str())
        .unwrap_or(&error.code)
        .to_owned()
}

fn server(body: &Value) -> Result<&str, ApiError> {
    let invalid = || ApiError::new(400, "invalid_server");
    let value = body["server"].as_str().ok_or_else(invalid)?;
    let (host, port) = value.rsplit_once(':').ok_or_else(invalid)?;
    let host_ok = if let Some(ipv6) = host.strip_prefix('[').and_then(|h| h.strip_suffix(']')) {
        ipv6.parse::<std::net::Ipv6Addr>().is_ok()
    } else {
        !host.is_empty()
            && host
                .bytes()
                .all(|b| b.is_ascii_alphanumeric() || b".-_".contains(&b))
    };
    if value.len() > 260 || !host_ok || !port.parse::<u16>().is_ok_and(|n| n != 0) {
        return Err(invalid());
    }
    Ok(value)
}

pub(crate) fn routes() -> Router<App> {
    Router::new()
        .route("/api/usb/passthrough", get(status))
        .route("/api/usb/passthrough/devices", post(devices))
        .route("/api/usb/passthrough/probe", post(probe))
        .route("/api/usb/passthrough/connect", post(connect))
        .route("/api/usb/passthrough/disconnect", post(disconnect))
}

async fn status(State(app): State<App>, headers: HeaderMap) -> Reply {
    app.require(&headers, "usb")?;
    Ok(Json(json!(*app.passthrough.status.lock().unwrap())))
}

async fn devices(State(app): State<App>, headers: HeaderMap, JsonBody(body): JsonBody) -> Reply {
    app.require(&headers, "usb")?;
    let server = server(&body)?;
    let result = tokio::time::timeout(
        TIMEOUT,
        tokio::process::Command::new(&app.passthrough.program)
            .args(["list", "--server", server])
            .kill_on_drop(true)
            .output(),
    )
    .await
    .map_err(|_| proxy_error("proxy_timeout"))?
    .map_err(|_| proxy_error("proxy_spawn"))?;
    let reply: Value =
        serde_json::from_slice(&result.stdout).map_err(|_| proxy_error("proxy_protocol"))?;
    if !result.status.success() || !reply["devices"].is_array() {
        return Err(proxy_error(
            reply["error"].as_str().unwrap_or("proxy_protocol"),
        ));
    }
    Ok(Json(reply))
}

async fn probe(State(app): State<App>, headers: HeaderMap, JsonBody(body): JsonBody) -> Reply {
    app.require(&headers, "usb")?;
    let server = server(&body)?.to_owned();
    let busid = body["busid"]
        .as_str()
        .filter(|s| {
            !s.is_empty()
                && s.len() <= 31
                && s.bytes()
                    .all(|b| b.is_ascii_alphanumeric() || b"._-".contains(&b))
        })
        .ok_or_else(|| ApiError::new(400, "invalid_busid"))?
        .to_owned();
    Ok(Json(
        tokio::task::spawn_blocking(move || app.pt_probe(server, busid))
            .await
            .map_err(io::Error::other)??,
    ))
}

async fn connect(State(app): State<App>, headers: HeaderMap, JsonBody(body): JsonBody) -> Reply {
    app.require(&headers, "usb")?;
    let invalid = || ApiError::new(400, "invalid_interfaces");
    let numbers = body["interfaces"]
        .as_array()
        .filter(|v| (1..=256).contains(&v.len()))
        .ok_or_else(invalid)?;
    let interfaces: BTreeSet<_> = numbers
        .iter()
        .map(|n| {
            n.as_u64()
                .and_then(|n| u8::try_from(n).ok())
                .ok_or_else(invalid)
        })
        .collect::<Result<_, _>>()?;
    if interfaces.len() != numbers.len() {
        return Err(invalid());
    }
    let dry_run = body["dry_run"]
        .as_bool()
        .ok_or_else(|| ApiError::new(400, "invalid_dry_run"))?;
    Ok(Json(
        tokio::task::spawn_blocking(move || app.pt_connect(interfaces, dry_run))
            .await
            .map_err(io::Error::other)??,
    ))
}

async fn disconnect(State(app): State<App>, headers: HeaderMap) -> Reply {
    app.require(&headers, "usb")?;
    Ok(Json(
        tokio::task::spawn_blocking(move || app.pt_disconnect())
            .await
            .map_err(io::Error::other)??,
    ))
}
