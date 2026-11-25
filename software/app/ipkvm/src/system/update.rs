mod bulk;
mod check;
mod functionfs;
mod stc;
mod trial;
mod usb_descriptors;
use super::{bad_body, missing};
use crate::{ApiError, App};
use axum::{
    body::Body,
    extract::{Path as Param, State},
    http::{HeaderMap, StatusCode},
    routing::{get, post, put},
    Json, Router,
};
pub use bulk::receive_usb_update;
pub(super) use check::{check, check_periodically, settings, status, CheckSettings, CheckState};
use check::{client, release};
use futures_util::{Stream, StreamExt};
use serde_json::{json, Value};
use sha2::{Digest, Sha256};
pub use stc::check_system_stc;
use std::{
    fs,
    io::{self, Seek},
    os::unix::fs::PermissionsExt,
    path::{Component, Path, PathBuf},
};
use tempfile::NamedTempFile;
use tokio::io::AsyncWriteExt;
pub use trial::{prepare_update, verify_update};
use uuid::Uuid;

pub(super) fn recover_jobs(
    data: &Path,
    jobs: &mut std::collections::BTreeMap<String, Value>,
) -> io::Result<bool> {
    if let Err(e) = trial::cleanup_on_boot(data) {
        eprintln!("cleaning old app bundles: {e}");
    }
    let mut changed = trial::settle_jobs(data, jobs)?;
    let pending = trial::pending_job(data)?;
    let boot = fs::read_to_string("/proc/sys/kernel/random/boot_id").ok();
    for (id, job) in jobs.iter_mut() {
        if job["reboot_required"] == true
            && boot.is_some()
            && job["_staged_boot"].as_str() != boot.as_deref()
        {
            if let Some(fields) = job.as_object_mut() {
                fields.remove("reboot_required");
                fields.remove("_staged_boot");
                changed = true;
            }
        }
        if job["state"] == "running" && pending.as_ref() != Some(id) {
            job["state"] = json!("failed");
            changed = true;
        }
    }
    Ok(changed)
}

pub(super) fn routes() -> Router<App> {
    Router::new()
        .route("/api/update", get(status))
        .route("/api/update/settings", put(settings))
        .route("/api/update/check", post(check))
        .route("/api/update/apply", post(apply))
        .route("/api/update/offline", put(offline))
        .route("/api/update/jobs/{id}", get(job))
}
fn valid_digest(s: &str) -> bool {
    s.len() == 64 && s.bytes().all(|c| c.is_ascii_hexdigit())
}
const MAX_PACKAGE: u64 = 256 * 1024 * 1024;
const MAX_SYSTEM_PACKAGE: u64 = 1536 * 1024 * 1024;

pub fn stc_reports(data: &Path) -> io::Result<Value> {
    let mut reports = json!({});
    if let Some(report) = trial::stc_report(data)? {
        reports["app"] = serde_json::to_value(report)?;
    }
    if let Some(report) = stc::system_report(data)? {
        reports["system"] = serde_json::to_value(report)?;
    }
    Ok(reports)
}

fn is_system_bundle(file: &mut fs::File) -> io::Result<bool> {
    use std::os::unix::fs::FileExt;
    let mut name = [0u8; 19];
    Ok(file.read_at(&mut name, 0)? == name.len() && &name == b"kvmpanel-system-v1\0")
}
pub(super) async fn save_stream<S, E>(
    dir: &Path,
    mut stream: S,
    expected: &str,
) -> Result<NamedTempFile, ApiError>
where
    S: Stream<Item = Result<axum::body::Bytes, E>> + Unpin,
    E: std::fmt::Display,
{
    let mut tmp = NamedTempFile::new_in(dir)?;
    let mut f = tokio::fs::File::from_std(tmp.reopen()?);
    let mut hash = Sha256::new();
    let mut size = 0u64;
    while let Some(chunk) = stream.next().await {
        let chunk = chunk.map_err(|_| ApiError::new(400, "invalid_body"))?;
        size += chunk.len() as u64;
        if size > MAX_SYSTEM_PACKAGE {
            return Err(ApiError::new(413, "too_large"));
        }
        f.write_all(&chunk).await?;
        hash.update(&chunk);
    }
    f.flush().await?;
    if size > MAX_PACKAGE && !is_system_bundle(tmp.as_file_mut())? {
        return Err(ApiError::new(413, "too_large"));
    }
    if !hex::encode(hash.finalize()).eq_ignore_ascii_case(expected) {
        return Err(ApiError::new(422, "checksum_mismatch"));
    }
    Ok(tmp)
}

async fn offline(
    State(app): State<App>,
    h: HeaderMap,
    body: Body,
) -> Result<(StatusCode, Json<Value>), ApiError> {
    app.require(&h, "updates")?;
    let sha = h
        .get("x-sha256")
        .and_then(|v| v.to_str().ok())
        .filter(|s| valid_digest(s))
        .ok_or_else(|| bad_body("/x-sha256"))?;
    let usb = crate::usb_maintenance::NetworkUsb::begin(app.clone()).await?;
    let file = match save_stream(&app.data_dir, body.into_data_stream(), sha).await {
        Ok(file) => file,
        Err(error) => {
            // A client can retry immediately after a rejected upload.
            usb.finish().await;
            return Err(error);
        }
    };
    start(app, Some(file), usb).await
}
async fn apply(
    State(app): State<App>,
    h: HeaderMap,
) -> Result<(StatusCode, Json<Value>), ApiError> {
    app.require(&h, "updates")?;
    let usb = crate::usb_maintenance::NetworkUsb::begin(app.clone()).await?;
    start(app, None, usb).await
}
async fn job(
    State(app): State<App>,
    h: HeaderMap,
    Param(id): Param<String>,
) -> Result<Json<Value>, ApiError> {
    app.require(&h, "updates")?;
    let mut job = app
        .system
        .snapshot()
        .jobs
        .get(&id)
        .cloned()
        .ok_or_else(missing)?;
    let data = app.data_dir.clone();
    let outcome = tokio::task::spawn_blocking(move || trial::settled_job(&data, &id))
        .await
        .map_err(io::Error::other)??;
    if let Some(done) = outcome {
        job = done;
    }
    if let Some(fields) = job.as_object_mut() {
        fields.remove("_staged_boot");
    }
    Ok(Json(json!({"job":job})))
}

async fn start(
    app: App,
    file: Option<NamedTempFile>,
    usb: crate::usb_maintenance::NetworkUsb,
) -> Result<(StatusCode, Json<Value>), ApiError> {
    // If the requester disconnects while system.json is being fsynced, a
    // successfully queued job must still get its worker.
    tokio::spawn(queue_and_launch(app, file, usb))
        .await
        .map_err(io::Error::other)?
}
async fn queue_and_launch(
    app: App,
    file: Option<NamedTempFile>,
    usb: crate::usb_maintenance::NetworkUsb,
) -> Result<(StatusCode, Json<Value>), ApiError> {
    let id = Uuid::new_v4().to_string();
    let job = json!({"id":id,"state":"running","progress":0});
    let data = app.data_dir.clone();
    let queued = job.clone();
    let key = id.clone();
    app.system
        .change(move |s| {
            trial::settle_jobs(&data, &mut s.jobs)?;
            if trial::is_pending(&data) || s.jobs.values().any(|j| j["state"] == "running") {
                return Err(ApiError::new(409, "busy"));
            }
            s.jobs.insert(key, queued);
            Ok(())
        })
        .await?;
    tokio::spawn(async move {
        let result = if app.sim {
            Ok(file.is_some_and(|mut f| is_system_bundle(f.as_file_mut()).unwrap_or(false)))
        } else {
            install(&app, file, &id).await
        };
        if let Err(e) = &result {
            eprintln!("app update {id}: {e}");
        }
        let succeeded = result.is_ok();
        if matches!(result, Ok(false)) && !app.sim {
            // The immutable init helper completes the job after checking the running release.
            let _ = super::device_action(&app, "restart_kvm");
            usb.finish().await;
            return;
        }
        usb.finish().await;
        let _ = app
            .system
            .change(move |s| {
                let state = s.jobs.get_mut(&id).ok_or_else(missing)?;
                state["state"] = json!(if succeeded { "done" } else { "failed" });
                if succeeded {
                    state["progress"] = json!(100);
                    if matches!(result, Ok(true)) {
                        state["reboot_required"] = json!(true);
                        state["_staged_boot"] =
                            json!(fs::read_to_string("/proc/sys/kernel/random/boot_id").ok());
                    }
                }
                Ok(())
            })
            .await;
    });
    Ok((StatusCode::ACCEPTED, Json(json!({"job":job}))))
}
// A completed system write needs a reboot. An application trial restarts only kvmd.
async fn install(app: &App, file: Option<NamedTempFile>, id: &str) -> io::Result<bool> {
    let mut file = match file {
        Some(f) => f,
        None => {
            let (m, url) = release(app).await?;
            let r = client()?
                .get(url)
                .send()
                .await
                .map_err(io::Error::other)?
                .error_for_status()
                .map_err(io::Error::other)?;
            save_stream(&app.data_dir, r.bytes_stream(), &m.sha256)
                .await
                .map_err(|e| io::Error::other(e.code))?
        }
    };
    let apps = app.data_dir.join("apps");
    let job = id.to_owned();
    tokio::task::spawn_blocking(move || {
        let system = is_system_bundle(file.as_file_mut())?;
        let result = if system {
            std::process::Command::new("/usr/sbin/kvmpanel-system-update")
                .arg(file.path())
                .status()
                .and_then(|status| {
                    if status.success() {
                        Ok(())
                    } else {
                        Err(io::Error::other(format!(
                            "system installer exited with {status}"
                        )))
                    }
                })
        } else {
            activate(&apps, file, &job)
        };
        result.map(|()| system)
    })
    .await
    .map_err(io::Error::other)?
}

fn activate(apps: &Path, mut file: NamedTempFile, id: &str) -> io::Result<()> {
    fs::create_dir_all(apps)?;
    let directory = fs::File::open(apps)?;
    directory.try_lock()?;
    if Path::new("/etc/kvmpanel-system-id").exists()
        && !std::process::Command::new("/usr/sbin/kvmpanel-system-update")
            .arg("check-app")
            .status()?
            .success()
    {
        return Err(io::Error::other("a system update is pending"));
    }
    let stage = tempfile::Builder::new()
        .prefix(".incoming-")
        .tempdir_in(apps)?;
    file.rewind()?;
    let mut archive = tar::Archive::new(file.as_file_mut());
    let mut total = 0u64;
    for entry in archive.entries()? {
        let mut entry = entry?;
        let mut path = PathBuf::new();
        for c in entry.path()?.components() {
            match c {
                Component::CurDir => {}
                Component::Normal(c) => path.push(c),
                _ => return Err(io::Error::other("invalid bundle path")),
            }
        }
        let kind = entry.header().entry_type();
        if path.as_os_str().is_empty() && kind.is_dir() {
            continue;
        }
        let binary = path == Path::new("kvmd") || path == Path::new("panel");
        if !binary && !path.starts_with("web") {
            return Err(io::Error::other("unexpected app bundle entry"));
        }
        let dest = stage.path().join(&path);
        if kind.is_dir() && !binary {
            fs::create_dir_all(dest)?;
            continue;
        }
        if !kind.is_file() || path == Path::new("web") {
            return Err(io::Error::other("expected regular file"));
        }
        total = total
            .checked_add(entry.size())
            .ok_or_else(|| io::Error::other("oversized app bundle"))?;
        if total > MAX_PACKAGE {
            return Err(io::Error::other("oversized app bundle"));
        }
        fs::create_dir_all(dest.parent().unwrap())?;
        let mut output = fs::File::create_new(&dest)?;
        io::copy(&mut entry, &mut output)?;
        output.set_permissions(fs::Permissions::from_mode(if binary {
            0o755
        } else {
            0o644
        }))?;
        output.sync_all()?;
    }
    for required in ["kvmd", "panel", "web/index.html"] {
        if !stage.path().join(required).is_file() {
            return Err(io::Error::other(format!("missing {required}")));
        }
    }
    trial::activate(apps, stage, id)
}

#[cfg(test)]
mod tests {
    use super::*;
    use std::os::unix::fs::PermissionsExt;
    fn bundle(names: &[&str]) -> NamedTempFile {
        let mut f = NamedTempFile::new().unwrap();
        let mut tar = tar::Builder::new(f.as_file_mut());
        for name in names {
            let mut h = tar::Header::new_gnu();
            h.set_size(3);
            h.set_mode(0o777);
            h.set_cksum();
            tar.append_data(&mut h, name, &b"abc"[..]).unwrap();
        }
        tar.finish().unwrap();
        drop(tar);
        f
    }
    #[test]
    fn activates_complete_application_only() {
        let dir = tempfile::tempdir().unwrap();
        activate(
            dir.path(),
            bundle(&["kvmd", "panel", "web/index.html"]),
            "1",
        )
        .unwrap();
        let link = fs::read_link(dir.path().join("current")).unwrap();
        assert_eq!(fs::read(dir.path().join("current/kvmd")).unwrap(), b"abc");
        assert_eq!(
            fs::metadata(dir.path().join("current/kvmd"))
                .unwrap()
                .permissions()
                .mode()
                & 0o777,
            0o755
        );
        assert!(activate(dir.path(), bundle(&["kvmd", "etc/passwd"]), "2").is_err());
        assert!(activate(dir.path(), bundle(&["kvmd"]), "2").is_err());
        assert_eq!(fs::read_link(dir.path().join("current")).unwrap(), link);
    }
}
