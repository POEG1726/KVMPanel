//! Bridge four-channel DMIC capture through HiFi4 to USB Audio gadget playback.

use super::MicrophoneReport;
use std::{
    fs::{self, File, OpenOptions},
    io::{self, Read, Write},
    os::{
        fd::AsRawFd,
        unix::{fs::OpenOptionsExt, process::CommandExt},
    },
    path::Path,
    process::{Child, Command, Stdio},
    thread,
    time::Duration,
};

const STATE: &str = "/run/kvmpanel-microphone";
// kvmd writes the settings line here; the worker sends them to HiFi4 as KVC1.
const CONF: &str = "/run/kvmpanel-microphone.conf";
// The worker writes the last KVK1 reply here: "full=<0|1> strength=<0..100> flags=<0..255>".
const STATUS: &str = "/run/kvmpanel-microphone.status";
const TAG: &[u8; 4] = b"KVA2";
const REPLY_TAG: &[u8; 4] = b"KVO2";
const CONTROL: &[u8; 4] = b"KVC1";
const CONTROL_REPLY: &[u8; 4] = b"KVK1";
const CHANNELS: usize = 4;
// Four S24_LE channels per frame at 48 kHz. 30 frames keep the packet within
// one 496-byte RPMsg payload and become 10 frames of 16 kHz S24_3LE.
const FRAMES: usize = 30;
const INPUT: usize = FRAMES * CHANNELS * 4;
// 48 kHz to 16 kHz, 3 bytes per sample.
const OUTPUT: usize = FRAMES / 3 * 3;
// KVK1 is {full_supported, strength}, and newer firmware adds a flags byte.
const ACK_SHORT: usize = CONTROL_REPLY.len() + 2;
const ACK_FULL: usize = CONTROL_REPLY.len() + 3;
// About one second of packets: resend KVC1 so HiFi4 reports its live status.
const CONTROL_EVERY: u32 = 1600;
const CONTROL_TIMEOUT_MS: i32 = 1000;

#[derive(Clone, Debug, PartialEq)]
struct Settings {
    directional: bool,
    denoise_auto: bool,
    strength: u8,
    layout: u8,
    /// 0 Wiener, 1 GTCRN.
    postfilter: u8,
}

impl Default for Settings {
    fn default() -> Self {
        Self {
            directional: true,
            denoise_auto: true,
            strength: 40,
            layout: 0,
            postfilter: 0,
        }
    }
}

/// Parse the one-line `key=value` settings file; anything unknown or invalid keeps its default.
fn parse_settings(text: &str) -> Settings {
    let mut s = Settings::default();
    for (key, value) in text.split_whitespace().filter_map(|w| w.split_once('=')) {
        match (key, value) {
            ("directional", "0" | "1") => s.directional = value == "1",
            ("denoise_auto", "0" | "1") => s.denoise_auto = value == "1",
            ("strength", _) => {
                if let Ok(n) = value.parse::<u32>() {
                    s.strength = n.min(100) as u8;
                }
            }
            ("layout", "key4") => s.layout = 0,
            ("layout", "key3_ref") => s.layout = 1,
            ("postfilter", "wiener") => s.postfilter = 0,
            ("postfilter", "gtcrn") => s.postfilter = 1,
            _ => {}
        }
    }
    s
}

fn control_packet(s: &Settings) -> [u8; 10] {
    let mut packet = [0; 10];
    packet[..4].copy_from_slice(CONTROL);
    packet[4..].copy_from_slice(&[
        1,
        s.directional as u8,
        s.denoise_auto as u8,
        s.strength,
        s.layout,
        s.postfilter,
    ]);
    packet
}

/// A KVK1 reply of either length; firmware without the flags byte reports 0.
fn parse_ack(reply: &[u8]) -> Option<MicrophoneReport> {
    if !reply.starts_with(CONTROL_REPLY) || !(reply.len() == ACK_SHORT || reply.len() == ACK_FULL) {
        return None;
    }
    Some(MicrophoneReport {
        full: reply[4] != 0,
        strength: reply[5].min(100),
        flags: reply.get(6).copied().unwrap_or(0),
    })
}

fn status_line(report: &MicrophoneReport) -> String {
    format!(
        "full={} strength={} flags={}",
        report.full as u8, report.strength, report.flags
    )
}

fn parse_status(text: &str) -> Option<MicrophoneReport> {
    let mut full = None;
    let mut strength = None;
    let mut flags = 0;
    for (key, value) in text.split_whitespace().filter_map(|w| w.split_once('=')) {
        match key {
            "full" => full = Some(value == "1"),
            "strength" => strength = value.parse::<u8>().ok().filter(|n| *n <= 100),
            "flags" => flags = value.parse::<u8>().unwrap_or(0),
            _ => {}
        }
    }
    Some(MicrophoneReport {
        full: full?,
        strength: strength?,
        flags,
    })
}

/// Called by kvmd whenever the `microphone` config changes.
pub(super) fn write_settings(cfg: &serde_json::Value) {
    let flag = |key: &str| (cfg[key] != false) as u8;
    let line = format!(
        "directional={} denoise_auto={} strength={} layout={} postfilter={}\n",
        flag("directional"),
        flag("denoise_auto"),
        cfg["denoise_strength"].as_u64().unwrap_or(40).min(100),
        if cfg["layout"] == "key3_ref" {
            "key3_ref"
        } else {
            "key4"
        },
        if cfg["postfilter"] == "gtcrn" {
            "gtcrn"
        } else {
            "wiener"
        },
    );
    let temp = "/run/.kvmpanel-microphone-conf-next";
    if let Err(err) = fs::write(temp, line).and_then(|()| fs::rename(temp, CONF)) {
        eprintln!("kvmd: write microphone settings: {err}");
    }
}

#[derive(Default)]
pub(super) struct Audio(Option<Child>);

impl Audio {
    pub(super) fn start(&mut self) {
        match std::env::current_exe().and_then(|exe| {
            Command::new(exe)
                .arg("--usb-audio-worker")
                .arg(std::process::id().to_string())
                .process_group(0)
                .spawn()
        }) {
            Ok(child) => self.0 = Some(child),
            Err(err) => eprintln!("kvmd: start USB microphone: {err}"),
        }
    }

    pub(super) fn stop(&mut self) {
        if let Some(mut worker) = self.0.take() {
            // Stop the PCM children before removing the gadget ALSA card.
            if matches!(worker.try_wait(), Ok(None)) {
                unsafe { libc::kill(-(worker.id() as i32), libc::SIGKILL) };
                let _ = worker.wait();
            }
        }
        let _ = fs::remove_file(STATE);
        let _ = fs::remove_file(STATUS);
    }

    pub(super) fn status(&mut self) -> &'static str {
        match self.0.as_mut().map(Child::try_wait) {
            Some(Ok(None)) => match fs::read_to_string(STATE).as_deref() {
                Ok("ready") => "ready",
                Ok("unavailable") => "unavailable",
                _ => "starting",
            },
            _ => "unavailable",
        }
    }

    /// Last HiFi4 report; None until the bridge has one.
    pub(super) fn report(&mut self) -> Option<MicrophoneReport> {
        match self.0.as_mut().map(Child::try_wait) {
            Some(Ok(None)) => parse_status(&fs::read_to_string(STATUS).ok()?),
            _ => None,
        }
    }
}

impl Drop for Audio {
    fn drop(&mut self) {
        if self.0.is_some() {
            self.stop();
        }
    }
}

fn spawn_owned(command: &mut Command) -> io::Result<Child> {
    let parent = std::process::id();
    // The bridge starts both PCM children from its long-lived main thread.
    unsafe {
        command.pre_exec(move || {
            if libc::prctl(libc::PR_SET_PDEATHSIG, libc::SIGKILL, 0, 0, 0) != 0 {
                return Err(io::Error::last_os_error());
            }
            if libc::getppid() as u32 != parent {
                return Err(io::Error::from_raw_os_error(libc::ESRCH));
            }
            Ok(())
        })
    }
    .spawn()
}

struct Pcm(Child);

impl Drop for Pcm {
    fn drop(&mut self) {
        let _ = self.0.kill();
        let _ = self.0.wait();
    }
}

fn state(value: &str) {
    let temp = "/run/.kvmpanel-microphone-next";
    let _ = fs::write(temp, value).and_then(|()| fs::rename(temp, STATE));
}

fn named_entry(dir: &str, field: &str, value: &str) -> io::Result<std::path::PathBuf> {
    fs::read_dir(dir)?
        .flatten()
        .map(|e| e.path())
        .find(|p| fs::read_to_string(p.join(field)).is_ok_and(|v| v.trim() == value))
        .ok_or_else(|| io::Error::new(io::ErrorKind::NotFound, format!("{value} in {dir}")))
}

fn open_dsp() -> io::Result<File> {
    let rproc = named_entry("/sys/class/remoteproc", "name", "1700000.remoteproc")?;
    let state = rproc.join("state");
    if fs::read_to_string(&state)?.trim() == "offline" {
        fs::write(state, "start")?;
    }
    // HiFi4 uses RPMsg destination 2. The C906 echo endpoint uses 1.
    for _ in 0..50 {
        if let Ok(endpoint) = named_entry("/sys/class/rpmsg", "dst", "2") {
            let name = endpoint.file_name().unwrap();
            match OpenOptions::new()
                .read(true)
                .write(true)
                .custom_flags(libc::O_NONBLOCK)
                .open(Path::new("/dev").join(name))
            {
                Err(err) if err.kind() == io::ErrorKind::NotFound => {}
                result => return result,
            }
        }
        thread::sleep(Duration::from_millis(20));
    }
    Err(io::Error::new(
        io::ErrorKind::TimedOut,
        "HiFi4 RPMsg endpoint",
    ))
}

fn wait_pcm(fd: std::os::fd::RawFd, timeout_ms: i32, source: &'static str) -> io::Result<()> {
    let mut poll = libc::pollfd {
        fd,
        events: libc::POLLIN,
        revents: 0,
    };
    match unsafe { libc::poll(&mut poll, 1, timeout_ms) } {
        0 => Err(io::Error::new(io::ErrorKind::TimedOut, source)),
        -1 => Err(io::Error::last_os_error()),
        _ => Ok(()),
    }
}

/// Send one packet and return the reply length. `KVA2` expects `KVO2` plus
/// 30 bytes; `KVC1` expects `KVK1` plus {full_supported, effective_strength}
/// and, from newer firmware, a flags byte.
#[cfg(test)]
fn exchange(dsp: &mut File, input: &[u8], reply: &mut [u8]) -> io::Result<usize> {
    exchange_timed(dsp, input, reply, CONTROL_TIMEOUT_MS, &mut None)
}

/// `exchange` with the KVC1 reply timeout given. A KVK1 that arrives where a
/// KVO2 is expected is the late answer to an earlier timed-out KVC1: it is
/// stored in `late` and the read continues.
fn exchange_timed(
    dsp: &mut File,
    input: &[u8],
    reply: &mut [u8],
    control_timeout_ms: i32,
    late: &mut Option<MicrophoneReport>,
) -> io::Result<usize> {
    if dsp.write(input)? != input.len() {
        return Err(io::Error::new(
            io::ErrorKind::WriteZero,
            "HiFi4 RPMsg packet",
        ));
    }
    let control = input.starts_with(CONTROL);
    // A settings change may make HiFi4 reconfigure before it replies.
    let timeout = if control { control_timeout_ms } else { 100 };
    loop {
        wait_pcm(dsp.as_raw_fd(), timeout, "HiFi4 audio reply")?;
        let len = dsp.read(reply)?;
        let ack = parse_ack(&reply[..len]);
        if !control && ack.is_some() {
            *late = ack;
            continue;
        }
        let ok = if control {
            ack.is_some()
        } else {
            len == REPLY_TAG.len() + OUTPUT && &reply[..4] == REPLY_TAG
        };
        if !ok {
            return Err(io::Error::new(
                io::ErrorKind::InvalidData,
                "HiFi4 audio protocol",
            ));
        }
        return Ok(len);
    }
}

/// Write whole 3-byte samples only. A short write leaves the rest of the sample
/// it started in `pending`, which goes first next time; audio that does not fit
/// is dropped. Returns whether `data` was written completely.
fn write_whole_samples(
    out: &mut impl Write,
    data: &[u8],
    pending: &mut Vec<u8>,
) -> io::Result<bool> {
    fn push(out: &mut impl Write, data: &[u8]) -> io::Result<usize> {
        let mut done = 0;
        while done < data.len() {
            match out.write(&data[done..]) {
                Ok(0) => break,
                Ok(n) => done += n,
                Err(e) if e.kind() == io::ErrorKind::Interrupted => {}
                Err(e) if e.kind() == io::ErrorKind::WouldBlock => break,
                Err(e) => return Err(e),
            }
        }
        Ok(done)
    }
    if !pending.is_empty() {
        let sent = push(out, pending)?;
        pending.drain(..sent);
        if !pending.is_empty() {
            return Ok(false);
        }
    }
    let done = push(out, data)?;
    if done == data.len() {
        return Ok(true);
    }
    let end = done.div_ceil(3).saturating_mul(3).min(data.len());
    pending.extend_from_slice(&data[done..end]);
    Ok(false)
}

fn pcm(program: &str, device: &str, rate: u32, channels: &str, format: &str) -> Command {
    let mut cmd = Command::new(program);
    cmd.args([
        "-q",
        "-t",
        "raw",
        "-D",
        device,
        "-r",
        &rate.to_string(),
        "-f",
        format,
        "-c",
        channels,
        // 5 ms periods and a 40 ms buffer at either rate.
        &format!("--period-size={}", rate / 200),
        &format!("--buffer-size={}", rate / 25),
    ]);
    cmd
}

fn load_settings() -> Settings {
    parse_settings(&fs::read_to_string(CONF).unwrap_or_default())
}

/// Write HiFi4's status for kvmd when it changed.
fn publish_status(path: &str, report: &MicrophoneReport, last: &mut String) {
    let line = status_line(report);
    if line != *last {
        let temp = format!("{path}.next");
        let _ = fs::write(&temp, &line).and_then(|()| fs::rename(&temp, path));
        *last = line;
    }
}

/// Send the settings and publish HiFi4's answer for kvmd.
fn send_settings(
    dsp: &mut File,
    settings: &Settings,
    last: &mut String,
    timeout_ms: i32,
    path: &str,
) -> io::Result<()> {
    let mut reply = [0; 496];
    let len = exchange_timed(
        dsp,
        &control_packet(settings),
        &mut reply,
        timeout_ms,
        &mut None,
    )?;
    if let Some(report) = parse_ack(&reply[..len]) {
        publish_status(path, &report, last);
    }
    Ok(())
}

/// The periodic KVC1 only refreshes the status. A slow HiFi4 reply must not
/// tear down the audio stream: keep the last status and retry next interval.
/// The late reply itself is consumed by the next audio exchange. Protocol and I/O errors stay fatal.
fn keep_status_on_timeout(result: io::Result<()>) -> io::Result<()> {
    match result {
        Err(err) if err.kind() == io::ErrorKind::TimedOut => {
            eprintln!("kvmd: USB microphone: HiFi4 settings reply timed out, keeping audio");
            Ok(())
        }
        other => other,
    }
}

fn stream() -> io::Result<()> {
    let cards = fs::read_to_string("/proc/asound/cards")?;
    let card = cards
        .lines()
        .filter(|line| line.contains("UAC2_Gadget"))
        .filter_map(|line| line.split_whitespace().next())
        .find_map(|number| number.parse::<u32>().ok())
        .ok_or_else(|| io::Error::new(io::ErrorKind::NotFound, "UAC2 gadget ALSA card"))?;
    let mut dsp = open_dsp()?;
    let mut reply = [0; 496];
    let mut reported = String::new();
    send_settings(
        &mut dsp,
        &load_settings(),
        &mut reported,
        CONTROL_TIMEOUT_MS,
        STATUS,
    )?;

    let mut playback = Pcm(spawn_owned(
        pcm("aplay", &format!("hw:{card},0"), 16000, "1", "S24_3LE").stdin(Stdio::piped()),
    )?);
    let mut output = playback.0.stdin.take().unwrap();
    // USB and DMIC have independent clocks, and the host can close its stream.
    // Bound the queued audio and keep reading DMIC when USB backs up.
    let fd = output.as_raw_fd();
    if unsafe { libc::fcntl(fd, libc::F_SETPIPE_SZ, 4096) } < 0
        || unsafe { libc::fcntl(fd, libc::F_SETFL, libc::O_NONBLOCK) } < 0
    {
        return Err(io::Error::last_os_error());
    }
    let mut capture = Pcm(spawn_owned(
        pcm(
            "arecord",
            "hw:CARD=KVMPanelDMIC,DEV=0",
            48000,
            &CHANNELS.to_string(),
            "S24_LE",
        )
        .stdout(Stdio::piped()),
    )?);
    let mut input = capture.0.stdout.take().unwrap();
    let mut packet = [0; 4 + INPUT];
    packet[..4].copy_from_slice(TAG);
    let mut ready = false;
    let mut pending = Vec::new();
    let mut packets = 0u32;
    loop {
        wait_pcm(input.as_raw_fd(), 1000, "T113 DMIC capture")?;
        input.read_exact(&mut packet[4..])?;
        // HiFi4 skips reconfiguring when the settings repeat, so this is cheap
        // and keeps the reported status live.
        packets += 1;
        if packets >= CONTROL_EVERY {
            packets = 0;
            keep_status_on_timeout(send_settings(
                &mut dsp,
                &load_settings(),
                &mut reported,
                CONTROL_TIMEOUT_MS,
                STATUS,
            ))?;
        }
        // A late KVK1 from a timed-out periodic KVC1 is consumed here.
        let mut late = None;
        exchange_timed(&mut dsp, &packet, &mut reply, CONTROL_TIMEOUT_MS, &mut late)?;
        if let Some(report) = late {
            publish_status(STATUS, &report, &mut reported);
        }
        if write_whole_samples(&mut output, &reply[4..4 + OUTPUT], &mut pending)? && !ready {
            state("ready");
            ready = true;
        }
    }
}

pub(super) fn worker(parent: u32) -> io::Result<()> {
    let owner = || unsafe { libc::getppid() as u32 };
    if owner() != parent || parent <= 1 {
        return Err(io::Error::new(
            io::ErrorKind::InvalidInput,
            "USB audio worker parent",
        ));
    }
    thread::spawn(move || loop {
        thread::sleep(Duration::from_secs(1));
        if owner() != parent {
            std::process::exit(0);
        }
    });
    let mut previous = String::new();
    loop {
        let err = stream().unwrap_err().to_string();
        state("unavailable");
        let _ = fs::remove_file(STATUS);
        if err != previous {
            eprintln!("kvmd: USB microphone: {err}");
            previous = err;
        }
        thread::sleep(Duration::from_secs(2));
    }
}

#[cfg(test)]
mod tests {
    use super::*;
    use std::os::{fd::OwnedFd, unix::net::UnixDatagram};

    fn report(full: bool, strength: u8, flags: u8) -> MicrophoneReport {
        MicrophoneReport {
            full,
            strength,
            flags,
        }
    }

    #[test]
    fn parse_settings_reads_one_line_and_falls_back_to_defaults() {
        let d = parse_settings("");
        assert_eq!(
            (d.directional, d.denoise_auto, d.strength, d.layout),
            (true, true, 40, 0)
        );
        let s = parse_settings("directional=0 denoise_auto=0 strength=70 layout=key3_ref\n");
        assert_eq!(
            (s.directional, s.denoise_auto, s.strength, s.layout),
            (false, false, 70, 1)
        );
        let s = parse_settings("strength=250 layout=bogus junk directional=x");
        assert_eq!((s.directional, s.strength, s.layout), (true, 100, 0));
        assert_eq!(d.postfilter, 0);
        assert_eq!(parse_settings("postfilter=gtcrn").postfilter, 1);
        assert_eq!(parse_settings("postfilter=wiener").postfilter, 0);
        assert_eq!(parse_settings("postfilter=rnnoise").postfilter, 0);
    }

    #[test]
    fn control_packet_layout_is_kvc1_version_flags_strength_layout() {
        let s = Settings {
            directional: true,
            denoise_auto: false,
            strength: 55,
            layout: 1,
            postfilter: 0,
        };
        assert_eq!(control_packet(&s), *b"KVC1\x01\x01\x00\x37\x01\x00");
        // Byte 9, reserved before, selects the post-filter.
        let g = Settings { postfilter: 1, ..s };
        assert_eq!(control_packet(&g), *b"KVC1\x01\x01\x00\x37\x01\x01");
    }

    #[test]
    fn late_kvk1_after_a_periodic_timeout_is_consumed_and_audio_continues() {
        let dir = tempfile::tempdir().unwrap();
        let path = dir.path().join("status");
        let path = path.to_str().unwrap();
        let (mut dsp, peer) = pair();
        let mut last = "full=0 strength=40".to_string();
        // HiFi4 does not answer in time: the periodic ping times out, which is not fatal.
        let timed_out = send_settings(&mut dsp, &Settings::default(), &mut last, 20, path);
        assert_eq!(
            timed_out.as_ref().unwrap_err().kind(),
            io::ErrorKind::TimedOut
        );
        assert!(keep_status_on_timeout(timed_out).is_ok());
        assert_eq!(last, "full=0 strength=40");
        // The late KVK1 arrives before the next KVO2.
        let mut ko = b"KVO2".to_vec();
        ko.extend([9; OUTPUT]);
        peer.send(b"KVK1\x01\x3f").unwrap();
        peer.send(&ko).unwrap();
        let mut audio = vec![0u8; 4 + INPUT];
        audio[..4].copy_from_slice(b"KVA2");
        let mut reply = [0; 496];
        let mut late = None;
        let len = exchange_timed(&mut dsp, &audio, &mut reply, 20, &mut late).unwrap();
        assert_eq!(len, 34);
        assert_eq!(&reply[4..34], &[9; 30]);
        assert_eq!(late, Some(report(true, 63, 0)));
        publish_status(path, &late.unwrap(), &mut last);
        assert_eq!(
            parse_status(&fs::read_to_string(path).unwrap()),
            Some(report(true, 63, 0))
        );
        // A late KVK1 with the flags byte is consumed the same way.
        peer.send(b"KVK1\x01\x20\x03").unwrap();
        peer.send(&ko).unwrap();
        let mut late = None;
        let len = exchange_timed(&mut dsp, &audio, &mut reply, 20, &mut late).unwrap();
        assert_eq!(len, 34);
        assert_eq!(late, Some(report(true, 32, 3)));
        publish_status(path, &late.unwrap(), &mut last);
        let status = parse_status(&fs::read_to_string(path).unwrap()).unwrap();
        assert!(status.gtcrn_supported() && status.gtcrn_active());
        // Genuine protocol errors stay fatal.
        let bad = Err(io::Error::new(io::ErrorKind::InvalidData, "x"));
        assert!(keep_status_on_timeout(bad).is_err());
        assert!(keep_status_on_timeout(Err(io::ErrorKind::BrokenPipe.into())).is_err());
    }

    #[test]
    fn status_line_round_trips() {
        assert_eq!(
            parse_status("full=1 strength=63\n"),
            Some(report(true, 63, 0))
        );
        assert_eq!(parse_status("full=0 strength=0"), Some(report(false, 0, 0)));
        assert_eq!(parse_status("strength=3"), None);
        assert_eq!(parse_status("full=1 strength=101"), None);
        assert_eq!(
            parse_status(&status_line(&report(true, 12, 0))),
            Some(report(true, 12, 0))
        );
        assert_eq!(
            parse_status(&status_line(&report(true, 12, 3))),
            Some(report(true, 12, 3))
        );
        assert_eq!(
            parse_status("full=1 strength=5 flags=1"),
            Some(report(true, 5, 1))
        );
    }

    fn pair() -> (File, UnixDatagram) {
        let (a, b) = UnixDatagram::pair().unwrap();
        (File::from(OwnedFd::from(a)), b)
    }

    #[test]
    fn exchange_accepts_kvo2_34_and_kvk1_6_and_rejects_others() {
        let (mut dsp, peer) = pair();
        let mut reply = [0; 496];
        let mut audio = vec![0u8; 4 + INPUT];
        audio[..4].copy_from_slice(b"KVA2");
        let mut ok = b"KVO2".to_vec();
        ok.extend([7; OUTPUT]);
        assert_eq!(ok.len(), 34);
        peer.send(&ok).unwrap();
        assert_eq!(exchange(&mut dsp, &audio, &mut reply).unwrap(), 34);
        assert_eq!(&reply[4..34], &[7; 30]);

        let control = control_packet(&parse_settings(""));
        peer.send(&[b'K', b'V', b'K', b'1', 1, 63]).unwrap();
        assert_eq!(exchange(&mut dsp, &control, &mut reply).unwrap(), 6);
        assert_eq!(&reply[..6], b"KVK1\x01\x3f");
        assert_eq!(parse_ack(&reply[..6]), Some(report(true, 63, 0)));
        // Newer firmware adds the flags byte.
        peer.send(b"KVK1\x01\x3f\x01").unwrap();
        assert_eq!(exchange(&mut dsp, &control, &mut reply).unwrap(), 7);
        assert_eq!(parse_ack(&reply[..7]), Some(report(true, 63, 1)));
        for bad in [b"KVK1\x01".to_vec(), b"KVK1\x01\x3f\x01\x00".to_vec()] {
            peer.send(&bad).unwrap();
            assert!(exchange(&mut dsp, &control, &mut reply).is_err());
        }

        // Wrong tag, wrong length, and a reply of the other kind are protocol errors.
        for bad in [
            b"KVO1xxxxxxxxxxxxxxxxxxxxxxxxxxxxxx".to_vec(),
            b"KVO2short".to_vec(),
        ] {
            peer.send(&bad).unwrap();
            assert!(exchange(&mut dsp, &audio, &mut reply).is_err());
        }
        peer.send(&ok).unwrap();
        assert!(exchange(&mut dsp, &control, &mut reply).is_err());
        peer.send(b"KVK1\x01\x01").unwrap();
        assert!(exchange(&mut dsp, &audio, &mut reply).is_err());
    }

    struct Pipe {
        accept: Vec<usize>,
        wrote: Vec<u8>,
    }
    impl Write for Pipe {
        fn write(&mut self, data: &[u8]) -> io::Result<usize> {
            if self.accept.is_empty() {
                return Err(io::ErrorKind::WouldBlock.into());
            }
            let n = self.accept.remove(0).min(data.len());
            if n == 0 {
                return Err(io::ErrorKind::WouldBlock.into());
            }
            self.wrote.extend(&data[..n]);
            Ok(n)
        }
        fn flush(&mut self) -> io::Result<()> {
            Ok(())
        }
    }

    #[test]
    fn write_whole_samples_never_leaves_half_a_sample_in_the_pipe() {
        let data: Vec<u8> = (0..30).collect();
        let mut pending = Vec::new();
        // The pipe takes 4 bytes (one and a third samples) and then blocks.
        let mut pipe = Pipe {
            accept: vec![4],
            wrote: vec![],
        };
        assert!(!write_whole_samples(&mut pipe, &data, &mut pending).unwrap());
        // The rest of the started sample is held back, the later bytes are dropped.
        assert_eq!(pending, vec![4, 5]);
        // While blocked the held bytes stay and new audio is dropped.
        let mut pipe2 = Pipe {
            accept: vec![],
            wrote: vec![],
        };
        assert!(!write_whole_samples(&mut pipe2, &data, &mut pending).unwrap());
        assert_eq!(pending, vec![4, 5]);
        // When the pipe drains, the held bytes go first and the next packet follows.
        let mut pipe3 = Pipe {
            accept: vec![usize::MAX, usize::MAX],
            wrote: vec![],
        };
        assert!(write_whole_samples(&mut pipe3, &data, &mut pending).unwrap());
        assert!(pending.is_empty());
        let mut all = pipe.wrote.clone();
        all.extend(&pipe3.wrote);
        assert_eq!(all.len() % 3, 0);
        assert_eq!(&all[..6], &[0, 1, 2, 3, 4, 5]);
        assert_eq!(&all[6..], &data[..]);
    }

    #[test]
    fn write_whole_samples_drops_the_packet_when_nothing_was_written() {
        let data = [1u8; 30];
        let mut pending = Vec::new();
        let mut pipe = Pipe {
            accept: vec![],
            wrote: vec![],
        };
        assert!(!write_whole_samples(&mut pipe, &data, &mut pending).unwrap());
        assert!(pending.is_empty() && pipe.wrote.is_empty());
        // A partial write that ends on a sample boundary needs no hold-back.
        let mut pipe = Pipe {
            accept: vec![9],
            wrote: vec![],
        };
        assert!(!write_whole_samples(&mut pipe, &data, &mut pending).unwrap());
        assert!(pending.is_empty());
        assert_eq!(pipe.wrote.len(), 9);
    }
}
