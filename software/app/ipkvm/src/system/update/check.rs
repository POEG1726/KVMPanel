use super::{
    super::{bad_body, VERSION},
    valid_digest,
};
use crate::{validate, ApiError, App, JsonBody};
use axum::{extract::State, http::HeaderMap, Json};
use reqwest::{Client, Url};
use semver::Version;
use serde::{Deserialize, Serialize};
use serde_json::{json, Value};
use std::{
    fs, io,
    sync::{Mutex, OnceLock},
    time::Duration,
};
use tokio::sync::Notify;

const DEFAULT_SOURCE: &str = "https://github.com/POEG1726/KVMPanel";
const OLD_SOURCE: &str = "https://updates.example.invalid/kvmpanel";
const MANIFEST_LIMIT: usize = 64 * 1024;
const MANIFEST_TIMEOUT: Duration = Duration::from_secs(15);

#[derive(Clone, Deserialize, PartialEq, Serialize)]
#[serde(default)]
pub(crate) struct CheckSettings {
    channel: String,
    server: String,
    auto_check: bool,
    check_interval_hours: u16,
}

impl Default for CheckSettings {
    fn default() -> Self {
        Self {
            channel: "stable".into(),
            server: DEFAULT_SOURCE.into(),
            auto_check: true,
            check_interval_hours: 24,
        }
    }
}

impl CheckSettings {
    pub(crate) fn migrate(&mut self) -> bool {
        let interval = self.check_interval_hours.clamp(1, 168);
        let mut changed = interval != self.check_interval_hours;
        self.check_interval_hours = interval;
        if self.server.trim_end_matches('/') == OLD_SOURCE {
            self.server = DEFAULT_SOURCE.into();
            changed = true;
        }
        changed
    }

    fn same_source(&self, other: &Self) -> bool {
        self.channel == other.channel && self.server == other.server
    }

    fn automatic(&self) -> bool {
        self.auto_check
            && source_url(&self.server)
                .and_then(|url| {
                    url.host_str()
                        .map(|host| !host.trim_end_matches('.').ends_with(".invalid"))
                })
                .unwrap_or(false)
    }

    fn interval(&self) -> Duration {
        Duration::from_secs(u64::from(self.check_interval_hours) * 3600)
    }
}

#[derive(Default)]
pub(crate) struct CheckState {
    result: Mutex<Option<(CheckSettings, Outcome)>>,
    refresh: tokio::sync::Mutex<()>,
    settings_changed: Notify,
}

#[derive(Clone, Copy, Serialize)]
#[serde(rename_all = "snake_case")]
enum CheckStatus {
    Unchecked,
    Available,
    UpToDate,
    SourceUnreachable,
    InvalidManifest,
}

#[derive(Clone, Copy, Serialize)]
#[serde(rename_all = "snake_case")]
enum Kind {
    App,
    System,
}

#[derive(Deserialize)]
pub(super) struct Release {
    version: String,
    package: String,
    pub(super) sha256: String,
}

struct Outcome {
    status: CheckStatus,
    latest: Option<(String, Kind)>,
}

impl Outcome {
    fn from_version(version: String, kind: Kind) -> Self {
        let current = match kind {
            Kind::App => VERSION,
            Kind::System => system_version(),
        };
        let available = parse_version(&version)
            .zip(parse_version(current))
            .is_some_and(|(next, current)| next.cmp_precedence(&current).is_gt());
        Self {
            status: if available {
                CheckStatus::Available
            } else {
                CheckStatus::UpToDate
            },
            latest: Some((version, kind)),
        }
    }
}

fn parse_version(value: &str) -> Option<Version> {
    Version::parse(value.strip_prefix('v').unwrap_or(value)).ok()
}

fn system_version() -> &'static str {
    static VERSION_FILE: OnceLock<String> = OnceLock::new();
    VERSION_FILE.get_or_init(|| {
        fs::read_to_string("/etc/kvmpanel-system-version")
            .map(|s| s.trim().to_owned())
            .ok()
            .filter(|s| parse_version(s).is_some())
            .unwrap_or_else(|| VERSION.to_owned())
    })
}

fn source_url(server: &str) -> Option<Url> {
    Url::parse(server).ok().filter(|url| {
        matches!(url.scheme(), "https" | "http")
            && url.has_host()
            && url.query().is_none()
            && url.fragment().is_none()
            && url.username().is_empty()
            && url.password().is_none()
    })
}

fn manifest_url(settings: &CheckSettings) -> Option<(Url, bool)> {
    let mut url = source_url(&settings.server)?;
    let repo = url.scheme() == "https"
        && url.host_str() == Some("github.com")
        && url.path().trim_matches('/').split('/').count() == 2;
    let mut path = url.path_segments_mut().ok()?;
    path.pop_if_empty();
    if repo {
        if settings.channel == "preview" {
            path.extend(["releases", "download", "preview"]);
        } else {
            path.extend(["releases", "latest", "download"]);
        }
    }
    path.push(&format!("{}.json", settings.channel));
    drop(path);
    Some((url, repo))
}

pub(super) fn client() -> io::Result<Client> {
    Client::builder()
        .connect_timeout(Duration::from_secs(10))
        .read_timeout(Duration::from_secs(30))
        .timeout(Duration::from_secs(30 * 60))
        .build()
        .map_err(io::Error::other)
}

async fn fetch(settings: &CheckSettings) -> Result<(Release, Url), CheckStatus> {
    let (manifest, github) = manifest_url(settings).ok_or(CheckStatus::InvalidManifest)?;
    let mut response = client()
        .map_err(|_| CheckStatus::SourceUnreachable)?
        .get(manifest.clone())
        .timeout(MANIFEST_TIMEOUT)
        .send()
        .await
        .and_then(reqwest::Response::error_for_status)
        .map_err(|_| CheckStatus::SourceUnreachable)?;
    // GitHub asset redirects use a CDN URL signed only for the manifest itself.
    let base = if github {
        manifest
    } else {
        response.url().clone()
    };
    let mut bytes = Vec::new();
    while let Some(chunk) = response
        .chunk()
        .await
        .map_err(|_| CheckStatus::SourceUnreachable)?
    {
        if bytes.len() + chunk.len() > MANIFEST_LIMIT {
            return Err(CheckStatus::InvalidManifest);
        }
        bytes.extend_from_slice(&chunk);
    }
    let release: Release =
        serde_json::from_slice(&bytes).map_err(|_| CheckStatus::InvalidManifest)?;
    let url = base
        .join(&release.package)
        .map_err(|_| CheckStatus::InvalidManifest)?;
    if release.package.is_empty()
        || !valid_digest(&release.sha256)
        || parse_version(&release.version).is_none()
        || !matches!(url.scheme(), "https" | "http")
    {
        return Err(CheckStatus::InvalidManifest);
    }
    Ok((release, url))
}

pub(super) async fn release(app: &App) -> io::Result<(Release, Url)> {
    fetch(&app.system.snapshot().update)
        .await
        .map_err(|status| match status {
            CheckStatus::SourceUnreachable => io::Error::other("update source unreachable"),
            _ => io::Error::other("invalid update manifest"),
        })
}

fn package_kind(url: &Url) -> Kind {
    if url.path().to_ascii_lowercase().ends_with(".kvs") {
        Kind::System
    } else {
        Kind::App
    }
}

fn versions(app: &App, source: &CheckSettings) -> Value {
    let state = app.system.check.result.lock().unwrap();
    let mut result = json!({"current":VERSION,"current_system":system_version(),"check_status":CheckStatus::Unchecked});
    if let Some((_, outcome)) = state
        .as_ref()
        .filter(|(saved, _)| saved.same_source(source))
    {
        result["check_status"] = json!(outcome.status);
        if let Some((version, kind)) = &outcome.latest {
            result["latest"] = json!(version);
            result["latest_kind"] = json!(kind);
        }
    }
    result
}

pub(crate) async fn status(State(app): State<App>, h: HeaderMap) -> Result<Json<Value>, ApiError> {
    app.require(&h, "updates")?;
    let snapshot = app.system.snapshot();
    let mut result = serde_json::to_value(&snapshot.update).map_err(io::Error::other)?;
    if let (Value::Object(settings), Value::Object(versions)) =
        (&mut result, versions(&app, &snapshot.update))
    {
        settings.extend(versions);
    }
    if let Ok(reports) = super::stc_reports(&app.data_dir) {
        if reports
            .as_object()
            .is_some_and(|reports| !reports.is_empty())
        {
            result["stc"] = reports;
        }
    }
    Ok(Json(result))
}

pub(crate) async fn settings(
    State(app): State<App>,
    h: HeaderMap,
    JsonBody(body): JsonBody,
) -> Result<Json<CheckSettings>, ApiError> {
    app.require(&h, "updates")?;
    validate("putUpdateSettings", &body)?;
    let server = body["server"].as_str().unwrap().to_owned();
    if source_url(&server).is_none() {
        return Err(bad_body("/server"));
    }
    let channel = body["channel"].as_str().unwrap().to_owned();
    let (saved, changed) = app
        .system
        .change(move |settings| {
            let next = CheckSettings {
                channel,
                server,
                auto_check: body["auto_check"]
                    .as_bool()
                    .unwrap_or(settings.update.auto_check),
                check_interval_hours: body["check_interval_hours"]
                    .as_u64()
                    .map(|hours| hours as u16)
                    .unwrap_or(settings.update.check_interval_hours),
            };
            let changed = next != settings.update;
            settings.update = next.clone();
            Ok((next, changed))
        })
        .await?;
    if changed {
        app.system.check.settings_changed.notify_one();
    }
    Ok(Json(saved))
}

async fn refresh(app: &App, automatic: bool) {
    let _active = app.system.check.refresh.lock().await;
    let source = app.system.snapshot().update.clone();
    if automatic && !source.automatic() {
        return;
    }
    let outcome = if app.sim && source.server.trim_end_matches('/') == DEFAULT_SOURCE {
        Outcome::from_version("0.1.1".into(), Kind::App)
    } else {
        match fetch(&source).await {
            Ok((release, url)) => Outcome::from_version(release.version, package_kind(&url)),
            Err(status) => Outcome {
                status,
                latest: None,
            },
        }
    };
    // A superseded request may finish after an admin switches channels or servers.
    if source.same_source(&app.system.snapshot().update) {
        *app.system.check.result.lock().unwrap() = Some((source, outcome));
    }
}

pub(crate) async fn check(State(app): State<App>, h: HeaderMap) -> Result<Json<Value>, ApiError> {
    app.require(&h, "updates")?;
    refresh(&app, false).await;
    Ok(Json(versions(&app, &app.system.snapshot().update)))
}

pub(crate) async fn check_periodically(app: App) {
    loop {
        refresh(&app, true).await;
        let settings = app.system.snapshot();
        if settings.update.automatic() {
            tokio::select! {
                _ = tokio::time::sleep(settings.update.interval()) => {},
                _ = app.system.check.settings_changed.notified() => {},
            }
        } else {
            app.system.check.settings_changed.notified().await;
        }
    }
}

#[cfg(test)]
mod tests {
    use super::*;
    use axum::{http::StatusCode, response::IntoResponse, routing::get, Router};
    use std::sync::{
        atomic::{AtomicU8, Ordering},
        Arc,
    };

    #[test]
    fn migrates_placeholder_and_resolves_github_release_manifests() {
        let mut settings: CheckSettings = serde_json::from_value(
            json!({"channel":"preview","server":OLD_SOURCE,"auto_check":false}),
        )
        .unwrap();
        assert!(settings.migrate());
        assert_eq!(settings.check_interval_hours, 24);
        assert!(!settings.automatic());
        let (preview, github) = manifest_url(&settings).unwrap();
        assert!(github);
        assert_eq!(
            preview.as_str(),
            format!("{DEFAULT_SOURCE}/releases/download/preview/preview.json")
        );
        settings.channel = "stable".to_owned();
        let (stable, github) = manifest_url(&settings).unwrap();
        assert!(github);
        assert_eq!(
            stable.as_str(),
            format!("{DEFAULT_SOURCE}/releases/latest/download/stable.json")
        );
        settings.server = "http://192.168.0.1/releases/".to_owned();
        let (custom, github) = manifest_url(&settings).unwrap();
        assert!(!github);
        assert_eq!(custom.as_str(), "http://192.168.0.1/releases/stable.json");
    }

    #[tokio::test(start_paused = true)]
    async fn checks_at_the_configured_interval_without_an_http_client() {
        let data = tempfile::tempdir().unwrap();
        fs::write(
            data.path().join("system.json"),
            br#"{"update":{"check_interval_hours":2}}"#,
        )
        .unwrap();
        let app = App::new(data.path(), true).unwrap();
        let worker = tokio::spawn(check_periodically(app.clone()));
        tokio::task::yield_now().await;
        let settings = app.system.snapshot();
        assert_eq!(
            versions(&app, &settings.update)["check_status"],
            "available"
        );
        *app.system.check.result.lock().unwrap() = None;
        tokio::time::advance(Duration::from_secs(7199)).await;
        assert_eq!(
            versions(&app, &settings.update)["check_status"],
            "unchecked"
        );
        tokio::time::advance(Duration::from_secs(1)).await;
        tokio::task::yield_now().await;
        assert_eq!(
            versions(&app, &settings.update)["check_status"],
            "available"
        );
        worker.abort();
    }

    #[tokio::test]
    async fn manual_check_distinguishes_current_new_invalid_and_unreachable() {
        let mode = Arc::new(AtomicU8::new(0));
        let fixture = mode.clone();
        let router = Router::new().route(
            "/stable.json",
            get(move || {
                let fixture = fixture.clone();
                async move {
                    let sha = "0".repeat(64);
                    match fixture.load(Ordering::Relaxed) {
                        0 => Json(json!({"version":VERSION,"package":"app.tar","sha256":sha}))
                            .into_response(),
                        1 => Json(json!({"version":"999.0.0","package":"system.kvs","sha256":sha}))
                            .into_response(),
                        2 => Json(json!({"version":"invalid","package":"app.tar","sha256":sha}))
                            .into_response(),
                        _ => StatusCode::SERVICE_UNAVAILABLE.into_response(),
                    }
                }
            }),
        );
        let listener = tokio::net::TcpListener::bind("127.0.0.1:0").await.unwrap();
        let server = format!("http://{}", listener.local_addr().unwrap());
        let fixture = tokio::spawn(async move { axum::serve(listener, router).await.unwrap() });
        let data = tempfile::tempdir().unwrap();
        fs::write(
            data.path().join("system.json"),
            serde_json::to_vec(&json!({"update":{"server":server,"auto_check":false}})).unwrap(),
        )
        .unwrap();
        let app = App::new(data.path(), true).unwrap();
        let source = &app.system.snapshot().update;
        refresh(&app, true).await;
        assert_eq!(versions(&app, source)["check_status"], "unchecked");
        for (i, status) in [
            "up_to_date",
            "available",
            "invalid_manifest",
            "source_unreachable",
        ]
        .iter()
        .enumerate()
        {
            mode.store(i as u8, Ordering::Relaxed);
            refresh(&app, false).await;
            let outcome = versions(&app, source);
            assert_eq!(outcome["check_status"], *status);
            match i {
                0 => assert_eq!(outcome["latest_kind"], "app"),
                1 => assert_eq!(outcome["latest_kind"], "system"),
                _ => assert!(outcome.get("latest").is_none()),
            }
            if i == 1 {
                let other = CheckSettings {
                    channel: "preview".to_owned(),
                    ..source.clone()
                };
                assert_eq!(versions(&app, &other)["check_status"], "unchecked");
            }
        }
        fixture.abort();
    }
}
