//! Coordinate kvmd's normal gadget users with the system USB maintenance service.
use crate::{ApiError, App};
use std::{
    fs::{self, File, OpenOptions},
    io::{self, Write},
    os::unix::fs::OpenOptionsExt,
    path::Path,
    process::{Command, Stdio},
    time::Duration,
};

const HELPER: &str = "/usr/sbin/kvmpanel-usb-maintenance";
const ACTIVE: &str = "/run/kvmpanel-usb-maintenance/active";
const RESTORED: &str = "/run/kvmpanel-usb-restored";
const TRIAL: &str = "/run/kvmpanel-update/usb-trial";
const START_AFTER_TRIAL: &str = "/run/kvmpanel-update/start-usb";

/// The script uses the exclusive side of this same flock before touching configfs.
pub(crate) fn normal_access(sim: bool) -> Result<Option<File>, ApiError> {
    if sim || !Path::new(HELPER).exists() {
        return Ok(None);
    }
    let fd = OpenOptions::new()
        .read(true)
        .write(true)
        .create(true)
        .truncate(false)
        .mode(0o600)
        .open("/run/kvmpanel-usb-role.lock")?;
    fd.try_lock_shared().map_err(|err| match err {
        std::fs::TryLockError::WouldBlock => ApiError::new(409, "busy"),
        std::fs::TryLockError::Error(e) => ApiError::from(e),
    })?;
    if Path::new(ACTIVE).try_exists()? || Path::new(TRIAL).try_exists()? {
        return Err(ApiError::new(409, "busy"));
    }
    Ok(Some(fd))
}

fn run(args: &[&str], ticket: Option<&str>) -> io::Result<()> {
    let mut cmd = Command::new(HELPER);
    cmd.args(args);
    if let Some(token) = ticket {
        let mut child = cmd.stdin(Stdio::piped()).spawn()?;
        let write = writeln!(child.stdin.take().expect("piped stdin"), "{token}");
        let status = child.wait()?;
        write?;
        if status.success() {
            return Ok(());
        }
        return Err(io::Error::other(format!(
            "USB maintenance exited with {status}"
        )));
    }
    let status = cmd.status()?;
    if status.success() {
        Ok(())
    } else {
        Err(io::Error::other(format!(
            "USB maintenance exited with {status}"
        )))
    }
}

impl App {
    pub(crate) fn check_update_usb(&self) -> Result<(), ApiError> {
        self.passthrough.require_idle()?;
        let _role = normal_access(self.sim)?;
        self.storage.check_update_media()
    }

    pub(crate) fn start_update_usb(&self, ticket: Option<&str>) -> Result<(), ApiError> {
        self.passthrough.require_idle()?;
        let _apply = self.cfg.apply.lock().unwrap();
        self.check_update_usb()?;
        if self.sim {
            self.emit("usb_reenumerated");
            return Ok(());
        }
        if !Path::new(HELPER).is_file() {
            // Diagnostics and older roots can still install over Ethernet with no USB gadget.
            if ticket.is_none() && !self.hw.usb_bound().map_err(ApiError::device)? {
                return Ok(());
            }
            return Err(ApiError::new(503, "device_unavailable"));
        }
        self.hw.pause_usb_io();
        let args: &[&str] = if ticket.is_some() {
            &["start"]
        } else {
            &["offline", "start"]
        };
        if let Err(error) = run(args, ticket) {
            if let Ok(_role) = normal_access(false) {
                let _ = self
                    .hw
                    .resume_usb_io(self.applied_usb()["microphone"] == true);
            }
            return Err(ApiError::device(error));
        }
        self.mcp.host.clear();
        self.companion.reset_cards();
        self.emit("usb_reenumerated");
        Ok(())
    }
}

pub(crate) struct NetworkUsb {
    restore: bool,
}

impl NetworkUsb {
    pub(crate) async fn begin(app: App) -> Result<Self, ApiError> {
        tokio::task::spawn_blocking(move || {
            app.start_update_usb(None)?;
            Ok(Self {
                restore: !app.sim && Path::new(HELPER).is_file(),
            })
        })
        .await
        .map_err(io::Error::other)?
    }

    pub(crate) async fn finish(mut self) {
        if self.restore {
            self.restore = false;
            let _ = tokio::task::spawn_blocking(stop_network_mode).await;
        }
    }
}

fn stop_network_mode() {
    if let Err(error) = run(&["offline", "stop"], None) {
        eprintln!("kvmd: cannot restore USB after network update: {error}");
    }
}

impl Drop for NetworkUsb {
    fn drop(&mut self) {
        // A client can cancel an upload before it has a job or an installer.
        if self.restore {
            std::thread::spawn(stop_network_mode);
        }
    }
}

/// A new kvmd process may already be running before the trial's USB worker exits.
pub(crate) async fn monitor(app: App) {
    let mut timer = tokio::time::interval(Duration::from_secs(1));
    loop {
        timer.tick().await;
        if Path::new(START_AFTER_TRIAL).exists() {
            let board = app.clone();
            let _ = tokio::task::spawn_blocking(move || -> Result<(), ApiError> {
                board.restore_usb()?;
                fs::remove_file(START_AFTER_TRIAL)?;
                board.emit("usb_reenumerated");
                Ok(())
            })
            .await;
            continue;
        }
        if !Path::new(RESTORED).exists() {
            continue;
        }
        let board = app.clone();
        let _ = tokio::task::spawn_blocking(move || -> Result<(), ApiError> {
            let _apply = board.cfg.apply.lock().unwrap();
            board.passthrough.require_idle()?;
            let _role = normal_access(false)?;
            board.storage.refresh_luns()?;
            board
                .hw
                .resume_usb_io(board.applied_usb()["microphone"] == true)
                .map_err(ApiError::device)?;
            fs::remove_file(RESTORED)?;
            board.emit("usb_reenumerated");
            Ok(())
        })
        .await;
    }
}
