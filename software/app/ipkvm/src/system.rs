//! Device administration, local shells, updates and the bearer-authenticated MCP API.
mod device_settings;
pub mod listeners;
mod network;
mod tailscale;
mod terminal;
mod update;
use crate::{atomic_write, validate, ApiError, App, JsonBody};
use axum::{
    body::Body,
    extract::State,
    http::{header, HeaderMap, StatusCode},
    response::{IntoResponse, Response},
    routing::{get, post},
    Json, Router,
};
use futures_util::StreamExt;
use serde::{Deserialize, Serialize};
use serde_json::{json, Value};
use std::{
    collections::BTreeMap,
    fs, io,
    path::{Path, PathBuf},
    sync::{Arc, Mutex, RwLock},
    time::Duration,
};
pub use update::{
    check_system_stc, prepare_update, receive_usb_update, stc_reports, verify_update,
};

#[derive(Clone, Serialize, Deserialize)]
#[serde(default)]
pub(crate) struct Settings {
    scripts: BTreeMap<String, String>,
    network: Value,
    update: update::CheckSettings,
    key_hash: Option<String>,
    pub(crate) mcp_keys: Vec<crate::mcp::Key>,
    key_hint: Option<String>,
    pub(crate) mcp_enabled: bool,
    pub(crate) mcp_input_policy: crate::mcp::InputPolicy,
    jobs: BTreeMap<String, Value>,
}
impl Default for Settings {
    fn default() -> Self {
        Self {
            scripts: Default::default(),
            network: json!({"mode":"dhcp","dns":{"mode":"dhcp","servers":[]},"https":{"enabled":false,"port":443},"http_port":80,"bind":"0.0.0.0"}),
            update: Default::default(),
            key_hash: None,
            mcp_keys: Vec::new(),
            key_hint: None,
            mcp_enabled: false,
            mcp_input_policy: Default::default(),
            jobs: Default::default(),
        }
    }
}
struct Store {
    path: PathBuf,
    writer: Mutex<()>,
    current: RwLock<Arc<Settings>>,
}
pub struct System {
    store: Arc<Store>,
    tail: tokio::sync::Mutex<tailscale::Service>,
    tail_action: Mutex<tailscale::ActionResult>,
    net_apply: tokio::sync::Mutex<()>,
    check: update::CheckState,
}
impl System {
    pub fn new(data_dir: &Path) -> io::Result<Self> {
        fs::create_dir_all(data_dir)?;
        let path = data_dir.join("system.json");
        let mut settings: Settings = match fs::read(&path) {
            Ok(bytes) => serde_json::from_slice(&bytes).map_err(io::Error::other)?,
            Err(e) if e.kind() == io::ErrorKind::NotFound => Settings::default(),
            Err(e) => return Err(e),
        };
        let migrated = settings
            .key_hash
            .take()
            .map(|hash| {
                if settings.mcp_keys.is_empty() {
                    settings.mcp_keys.push(crate::mcp::Key::migrated(
                        hash,
                        settings.key_hint.take().unwrap_or_default(),
                    ));
                }
            })
            .is_some();
        let source_migrated = settings.update.migrate();
        if update::recover_jobs(data_dir, &mut settings.jobs)? || migrated || source_migrated {
            atomic_write(&path, &serde_json::to_vec(&settings)?)?;
        }
        Ok(Self {
            store: Arc::new(Store {
                path,
                writer: Mutex::new(()),
                current: RwLock::new(Arc::new(settings)),
            }),
            tail: Default::default(),
            tail_action: Default::default(),
            net_apply: Default::default(),
            check: Default::default(),
        })
    }
    pub(crate) fn snapshot(&self) -> Arc<Settings> {
        self.store.current.read().unwrap().clone()
    }
    pub(crate) async fn change<T: Send + 'static>(
        &self,
        f: impl FnOnce(&mut Settings) -> Result<T, ApiError> + Send + 'static,
    ) -> Result<T, ApiError> {
        let store = self.store.clone();
        tokio::task::spawn_blocking(move || {
            let _writer = store.writer.lock().unwrap();
            let before = store.current.read().unwrap().clone();
            let mut next = (*before).clone();
            let result = f(&mut next)?;
            atomic_write(
                &store.path,
                &serde_json::to_vec(&next).map_err(io::Error::other)?,
            )?;
            *store.current.write().unwrap() = Arc::new(next);
            Ok(result)
        })
        .await
        .map_err(io::Error::other)?
    }
    pub fn network(&self) -> Value {
        self.snapshot().network.clone()
    }
}

pub(crate) fn mcp_tail_address(app: &App) -> Vec<String> {
    app.mcp.tailscale.lock().unwrap().clone()
}

pub fn routes() -> Router<App> {
    Router::new()
        .merge(terminal::routes())
        .merge(update::routes())
        .route("/api/device", get(device))
        .route("/api/device/action", post(action))
        .route("/api/network", get(network::get).put(network::put))
        .route("/api/tailscale", get(tailscale::get))
        .route("/api/tailscale/{action}", post(tailscale::action))
        .route("/api/branding/logo", get(logo).put(put_logo))
        .route("/api/about", get(about))
}

fn bad_body(path: &str) -> ApiError {
    ApiError::new(400, "invalid_body").with_detail(json!({"path":path}))
}
fn missing() -> ApiError {
    ApiError::new(404, "not_found")
}
fn mime(h: &HeaderMap) -> &str {
    h.get(header::CONTENT_TYPE)
        .and_then(|v| v.to_str().ok())
        .and_then(|v| v.split(';').next())
        .unwrap_or("")
        .trim()
}
const VERSION: &str = env!("CARGO_PKG_VERSION");

pub fn device_info(app: &App) -> Value {
    let hostname = app.config()["device"]["hostname"].clone();
    if app.sim {
        return json!({"hostname":hostname,"version":VERSION,"kernel":"Linux 6.18.64",
        "uptime_s":273600+app.started.elapsed().as_secs(),"ip":"192.168.1.50","mac":"02:1a:7c:3e:51:9d","link_mbps":1000,
        "soc_temp_c":48,"mem":{"used":138000000,"total":512000000},"data":{"used":1200000000,"total":3400000000u64}});
    }
    let read = |path: &str| {
        fs::read_to_string(path)
            .unwrap_or_default()
            .trim()
            .to_owned()
    };
    let mem = read("/proc/meminfo");
    let mem_bytes = |key: &str| {
        mem.lines()
            .find_map(|line| {
                line.strip_prefix(key)?
                    .split_whitespace()
                    .next()?
                    .parse::<u64>()
                    .ok()
            })
            .unwrap_or(0)
            * 1024
    };
    let total = mem_bytes("MemTotal:");
    let (used, space) = network::space(&app.data_dir).unwrap_or_default();
    json!({"hostname":hostname,"version":VERSION,"kernel":format!("Linux {}",read("/proc/sys/kernel/osrelease")),
        "uptime_s":read("/proc/uptime").split('.').next().and_then(|s|s.parse::<u64>().ok()).unwrap_or_default(),
        "ip":network::eth_ip(),"mac":read("/sys/class/net/eth0/address"),
        "link_mbps":read("/sys/class/net/eth0/speed").parse::<u32>().unwrap_or_default(),
        "soc_temp_c":app.hw.temperature().ok(),
        "mem":{"used":total.saturating_sub(mem_bytes("MemAvailable:")),"total":total},"data":{"used":used,"total":space}})
}

pub(crate) fn tailscale_ip() -> Option<std::net::Ipv4Addr> {
    network::interface_ipv4(b"tailscale0")
}
async fn device(State(app): State<App>, h: HeaderMap) -> Result<Json<Value>, ApiError> {
    app.require(&h, "device")?;
    Ok(Json(
        tokio::task::spawn_blocking(move || device_info(&app))
            .await
            .map_err(io::Error::other)?,
    ))
}
pub fn device_action(app: &App, action: &str) -> Result<(), ApiError> {
    match action {
        "reset_hid" => {
            let _role = crate::usb_maintenance::normal_access(app.sim)?;
            app.hw.reset_hid().map_err(ApiError::device)?;
            app.emit("usb_reenumerated");
        }
        "disconnect_sessions" => app.emit("disconnect_sessions"),
        "restart_kvm" | "reboot" | "shutdown" => {
            if action == "restart_kvm" {
                app.emit("kvm_restarting");
            }
            if !app.sim {
                let (cmd, args): (&str, &[&str]) = match action {
                    "restart_kvm" => ("/etc/init.d/S95kvmd", &["restart"]),
                    "reboot" if Path::new("/run/systemd/system").is_dir() => (
                        "/usr/bin/systemctl",
                        &["--check-inhibitors=yes", "--no-block", "reboot"],
                    ),
                    "shutdown" if Path::new("/run/systemd/system").is_dir() => (
                        "/usr/bin/systemctl",
                        &["--check-inhibitors=yes", "--no-block", "poweroff"],
                    ),
                    "reboot" => ("/sbin/reboot", &[]),
                    _ => ("/sbin/poweroff", &[]),
                };
                tokio::spawn(async move {
                    tokio::time::sleep(Duration::from_millis(300)).await;
                    match tokio::process::Command::new(cmd).args(args).status().await {
                        Ok(s) if s.success() => {}
                        result => eprintln!("{cmd}: {result:?}"),
                    }
                });
            }
        }
        _ => return Err(ApiError::new(400, "bad_action")),
    }
    Ok(())
}
async fn action(
    State(app): State<App>,
    h: HeaderMap,
    JsonBody(body): JsonBody,
) -> Result<StatusCode, ApiError> {
    app.require(&h, "device")?;
    validate("deviceAction", &body)?;
    tokio::task::spawn_blocking(move || device_action(&app, body["action"].as_str().unwrap()))
        .await
        .map_err(io::Error::other)??;
    Ok(StatusCode::ACCEPTED)
}
async fn about() -> Json<Value> {
    Json(json!({"name":"KVMPanel","version":VERSION,"licenses_url":"/licenses.txt"}))
}

const LOGO_MAX: usize = 256 * 1024;
async fn put_logo(
    State(app): State<App>,
    h: HeaderMap,
    body: Body,
) -> Result<StatusCode, ApiError> {
    app.require(&h, "device")?;
    let kind = match mime(&h) {
        "image/png" => 0,
        "image/svg+xml" => 1,
        _ => return Err(ApiError::new(415, "unsupported_type")),
    };
    // Drain rejected uploads as well, so the HTTP/1 connection remains
    // reusable after the 413 response. Never buffer more than the logo limit.
    let mut chunks = body.into_data_stream();
    let mut record = vec![kind];
    let mut oversized = false;
    while let Some(chunk) = chunks.next().await {
        let chunk = chunk.map_err(|_| bad_body(""))?;
        if chunk.len() > LOGO_MAX - (record.len() - 1) {
            oversized = true;
        }
        if !oversized {
            record.extend_from_slice(&chunk);
        }
    }
    if oversized {
        return Err(ApiError::new(413, "too_large"));
    }
    tokio::task::spawn_blocking(move || atomic_write(&app.data_dir.join("logo"), &record))
        .await
        .map_err(io::Error::other)??;
    Ok(StatusCode::NO_CONTENT)
}
async fn logo(State(app): State<App>) -> Result<Response, ApiError> {
    let data = match tokio::fs::read(app.data_dir.join("logo")).await {
        Ok(d) => d,
        Err(e) if e.kind() == io::ErrorKind::NotFound => return Err(missing()),
        Err(e) => return Err(e.into()),
    };
    let kind = match data.first() {
        Some(0) => "image/png",
        Some(1) => "image/svg+xml",
        _ => return Err(io::Error::other("invalid logo record").into()),
    };
    Ok((
        [
            (header::CONTENT_TYPE, kind),
            (
                header::CONTENT_SECURITY_POLICY,
                "sandbox; default-src 'none'; style-src 'unsafe-inline'",
            ),
            (header::X_CONTENT_TYPE_OPTIONS, "nosniff"),
        ],
        Body::from(axum::body::Bytes::from(data).slice(1..)),
    )
        .into_response())
}

/// Resume services owned by kvmd after the board boots.
pub fn start_services(app: App) {
    tokio::spawn(update::check_periodically(app.clone()));
    if !app.sim {
        tokio::spawn(crate::usb_maintenance::monitor(app.clone()));
        device_settings::start(app.clone());
        let net = app.clone();
        tokio::spawn(async move {
            let cfg = net.system.network();
            if let Err(e) = network::apply(&net, &cfg).await {
                eprintln!("initial eth0 settings: {e}");
            }
        });
        tokio::spawn(async move {
            tailscale::restore(&app).await;
        });
    }
}

#[cfg(test)]
mod store_tests {
    use super::*;
    #[tokio::test(flavor = "current_thread")]
    async fn settings_readers_remain_responsive_until_durable_commit() {
        let data = tempfile::tempdir().unwrap();
        let system = Arc::new(System::new(data.path()).unwrap());
        let worker = system.clone();
        let (started, working) = tokio::sync::oneshot::channel();
        let (resume, held) = std::sync::mpsc::channel();
        let saving = tokio::spawn(async move {
            worker
                .change(move |s| {
                    s.network["http_port"] = json!(8181);
                    started.send(()).unwrap();
                    held.recv_timeout(Duration::from_secs(2)).unwrap();
                    Ok(())
                })
                .await
        });
        working.await.unwrap();
        assert_eq!(system.network()["http_port"], 80);
        resume.send(()).unwrap();
        saving.await.unwrap().unwrap();
        assert_eq!(system.network()["http_port"], 8181);
    }
}
