use axum::body::Bytes;
use serde_json::{json, Value};
use std::sync::atomic::{AtomicUsize, Ordering};
use std::{
    ffi::OsString,
    io,
    sync::{Arc, Mutex},
};

mod audio;
mod board;
pub(crate) mod hid;
pub(crate) mod layout;
mod pattern;
mod video;
pub(crate) fn key_adc_path() -> Option<std::path::PathBuf> {
    board::named(
        std::path::Path::new("/sys/bus/iio/devices"),
        "name",
        "sun20i-gpadc",
    )
    .ok()
    .map(|dev| dev.join("in_voltage0_raw"))
}

#[doc(hidden)]
pub fn usb_audio_worker(parent: u32) -> io::Result<()> {
    audio::worker(parent)
}

/// The last KVK1 reply from HiFi4.
#[derive(Clone, Copy, Debug, Default, PartialEq, Eq)]
pub struct MicrophoneReport {
    /// The firmware runs the array path.
    pub full: bool,
    /// Noise suppression strength in use, 0..100.
    pub strength: u8,
    /// Bit 0: GTCRN built in. Bit 1: GTCRN active. 0 from firmware that predates the byte.
    pub flags: u8,
}

impl MicrophoneReport {
    pub const GTCRN_SUPPORTED: u8 = 1;
    pub const GTCRN_ACTIVE: u8 = 2;

    pub fn gtcrn_supported(&self) -> bool {
        self.flags & Self::GTCRN_SUPPORTED != 0
    }

    pub fn gtcrn_active(&self) -> bool {
        self.flags & Self::GTCRN_ACTIVE != 0
    }
}

pub trait Hardware: Send + Sync {
    fn pause_usb_io(&self) {}
    fn resume_usb_io(&self, _mic: bool) -> io::Result<()> {
        Ok(())
    }
    /// Last HiFi4 report; None until the bridge has one.
    fn microphone_report(&self) -> Option<MicrophoneReport> {
        None
    }
    /// The `microphone` config section changed (or kvmd started).
    fn set_microphone(&self, _: &Value) {}
    fn microphone_status(&self) -> &'static str {
        "ready"
    }
    fn stop_video(&self) {}
    fn usb_bound(&self) -> io::Result<bool>;
    fn apply_usb(&self, usb: &Value, media: &[(OsString, OsString)]) -> io::Result<()>;
    fn apply_usb_extra(
        &self,
        usb: &Value,
        media: &[(OsString, OsString)],
        _extra: &[(OsString, OsString)],
    ) -> io::Result<()> {
        self.apply_usb(usb, media)
    }
    fn frame(&self, quality: u8) -> io::Result<Bytes>;
    fn type_key(&self, modifiers: u8, usage: u8) -> io::Result<()>;
    fn jiggle(&self) -> io::Result<()>;
    fn hid(&self, msg: &Value) -> io::Result<()>;
    fn human_hid(&self, msg: &Value) -> io::Result<()> {
        self.hid(msg)
    }
    fn human_type_key(&self, modifiers: u8, usage: u8) -> io::Result<()> {
        self.type_key(modifiers, usage)
    }
    fn press(&self, button: &str, duration_ms: u64) -> io::Result<()>;
    fn press_cancellable(
        &self,
        button: &str,
        duration_ms: u64,
        cancelled: &(dyn Fn() -> bool + Sync),
    ) -> io::Result<()> {
        let until = std::time::Instant::now() + std::time::Duration::from_millis(duration_ms);
        while std::time::Instant::now() < until {
            if cancelled() {
                return Err(io::ErrorKind::Interrupted.into());
            }
            std::thread::sleep(std::time::Duration::from_millis(10));
        }
        if cancelled() {
            return Err(io::ErrorKind::Interrupted.into());
        }
        self.press(button, duration_ms)
    }
    fn begin_mcp_input(&self, _shared: bool) -> io::Result<()> {
        Ok(())
    }
    fn finish_mcp_input(&self) -> io::Result<()> {
        Ok(())
    }
    fn mouse_buttons(&self, _: u8, _: bool) -> io::Result<()> {
        Ok(())
    }
    fn host_write(&self, _: &[u8; 64]) -> io::Result<()> {
        Err(io::ErrorKind::NotConnected.into())
    }
    fn power_buttons(&self) -> (bool, bool) {
        (true, true)
    }
    fn power(&self) -> io::Result<Value>;
    fn hdmi(&self) -> io::Result<Value>;
    fn locks(&self) -> io::Result<Value>;
    fn reset_hid(&self) -> io::Result<()>;
    fn release_hid(&self) -> io::Result<()> {
        self.reset_hid()
    }
    fn read_edid(&self) -> io::Result<Vec<u8>> {
        Err(io::ErrorKind::Unsupported.into())
    }
    fn edid(&self, data: &[u8]) -> io::Result<()>;
    fn telemetry(&self) -> io::Result<Option<Vec<u8>>>;
    /// Wait up to `timeout` for the next vendor report, then read it. Boards wake as soon as the host
    /// writes; the default just sleeps.
    fn telemetry_wait(&self, timeout: std::time::Duration) -> io::Result<Option<Vec<u8>>> {
        std::thread::sleep(timeout);
        self.telemetry()
    }
    fn temperature(&self) -> io::Result<f64>;
    fn brightness(&self, percent: u64) -> io::Result<()>;
}

struct Sim {
    #[cfg(test)]
    gadget: Option<std::path::PathBuf>,
    gadget_log: Option<std::path::PathBuf>,
    frame_index: AtomicUsize,
    power: Mutex<bool>,
    locks: Mutex<Value>,
}
impl Hardware for Sim {
    #[cfg(test)]
    fn host_write(&self, _: &[u8; 64]) -> io::Result<()> {
        Ok(())
    }
    fn usb_bound(&self) -> io::Result<bool> {
        Ok(true)
    }
    fn type_key(&self, _: u8, _: u8) -> io::Result<()> {
        Ok(())
    }
    fn jiggle(&self) -> io::Result<()> {
        Ok(())
    }
    fn apply_usb(&self, usb: &Value, media: &[(OsString, OsString)]) -> io::Result<()> {
        self.apply_usb_extra(usb, media, &[])
    }
    fn apply_usb_extra(
        &self,
        usb: &Value,
        _: &[(OsString, OsString)],
        extra: &[(OsString, OsString)],
    ) -> io::Result<()> {
        #[cfg(test)]
        if let Some(path) = &self.gadget {
            if !std::process::Command::new("sh")
                .arg(path)
                .status()?
                .success()
            {
                return Err(io::Error::other("fake gadget failed"));
            }
        }
        if let Some(path) = &self.gadget_log {
            use std::io::Write;

            let mut log = std::fs::OpenOptions::new().append(true).open(path)?;
            let extra: std::collections::BTreeMap<_, _> = extra
                .iter()
                .map(|(key, value)| (key.to_string_lossy(), value.to_string_lossy()))
                .collect();
            writeln!(log, "{}", json!({"usb":usb,"extra":extra}))?;
        }
        Ok(())
    }
    fn frame(&self, quality: u8) -> io::Result<Bytes> {
        pattern::pattern(self.frame_index.fetch_add(1, Ordering::Relaxed), quality)
    }
    fn hid(&self, msg: &Value) -> io::Result<()> {
        if msg["t"] == "key" && msg["down"] == true {
            let key = match msg["code"].as_str() {
                Some("CapsLock") => "caps",
                Some("NumLock") => "num",
                Some("ScrollLock") => "scroll",
                _ => return Ok(()),
            };
            let mut locks = self.locks.lock().unwrap();
            locks[key] = json!(locks[key] != true);
        }
        Ok(())
    }
    fn press(&self, button: &str, ms: u64) -> io::Result<()> {
        if button == "power" {
            let mut on = self.power.lock().unwrap();
            *on = ms < 4000 && !*on
        }
        Ok(())
    }
    fn power(&self) -> io::Result<Value> {
        Ok(json!({"on":*self.power.lock().unwrap()}))
    }
    fn hdmi(&self) -> io::Result<Value> {
        Ok(json!({"signal":true,"width":1920,"height":1080,"fps":60}))
    }
    fn locks(&self) -> io::Result<Value> {
        Ok(self.locks.lock().unwrap().clone())
    }
    fn reset_hid(&self) -> io::Result<()> {
        Ok(())
    }
    fn edid(&self, _: &[u8]) -> io::Result<()> {
        Ok(())
    }
    fn telemetry(&self) -> io::Result<Option<Vec<u8>>> {
        Ok(None)
    }
    fn temperature(&self) -> io::Result<f64> {
        Ok(48.)
    }
    fn brightness(&self, _: u64) -> io::Result<()> {
        Ok(())
    }
}
pub(crate) fn sim_still(quality: u8) -> io::Result<Bytes> {
    pattern::pattern(0, quality)
}

pub fn open(sim: bool) -> io::Result<Arc<dyn Hardware>> {
    if !sim {
        return Ok(Arc::new(board::Board::default()));
    }
    Ok(Arc::new(Sim::new()))
}
impl Sim {
    fn new() -> Self {
        Self {
            #[cfg(test)]
            gadget: None,
            gadget_log: None,
            frame_index: AtomicUsize::new(0),
            power: Mutex::new(true),
            locks: Mutex::new(json!({"num":false,"caps":false,"scroll":false})),
        }
    }
}
pub(crate) fn simulated_at(data: &std::path::Path) -> Arc<dyn Hardware> {
    let log = data.join("gadget.jsonl");
    Arc::new(Sim {
        gadget_log: log.is_file().then_some(log),
        ..Sim::new()
    })
}
#[cfg(test)]
pub(crate) fn simulated_gadget(path: std::path::PathBuf) -> Arc<dyn Hardware> {
    Arc::new(Sim {
        gadget: Some(path),
        ..Sim::new()
    })
}
