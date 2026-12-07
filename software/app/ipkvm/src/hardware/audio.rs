//! Bridge four-channel DMIC capture through HiFi4 to USB Audio gadget playback.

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
// The worker writes the last KVK1 reply here: "full=<0|1> strength=<0..100>".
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
// About one second of packets: resend KVC1 so HiFi4 reports its live status.
const CONTROL_EVERY: u32 = 1600;

#[derive(Clone, Debug, PartialEq)]
struct Settings {
    directional: bool,
    denoise_auto: bool,
    strength: u8,
    layout: u8,
}

impl Default for Settings {
    fn default() -> Self {
        Self {
            directional: true,
            denoise_auto: true,
            strength: 40,
            layout: 0,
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
            _ => {}
        }
    }
    s
}

fn control_packet(s: &Settings) -> [u8; 10] {
    let mut packet = [0; 10];
    packet[..4].copy_from_slice(CONTROL);
    packet[4..9].copy_from_slice(&[
        1,
        s.directional as u8,
        s.denoise_auto as u8,
        s.strength,
        s.layout,
    ]);
    packet
}

fn status_line(full: bool, strength: u8) -> String {
    format!("full={} strength={strength}", full as u8)
}

fn parse_status(text: &str) -> Option<(bool, u8)> {
    let mut full = None;
    let mut strength = None;
    for (key, value) in text.split_whitespace().filter_map(|w| w.split_once('=')) {
        match key {
            "full" => full = Some(value == "1"),
            "strength" => strength = value.parse::<u8>().ok().filter(|n| *n <= 100),
            _ => {}
        }
    }
    full.zip(strength)
}

/// Called by kvmd whenever the `microphone` config changes.
pub(super) fn write_settings(cfg: &serde_json::Value) {
    let flag = |key: &str| (cfg[key] != false) as u8;
    let line = format!(
        "directional={} denoise_auto={} strength={} layout={}\n",
        flag("directional"),
        flag("denoise_auto"),
        cfg["denoise_strength"].as_u64().unwrap_or(40).min(100),
        if cfg["layout"] == "key3_ref" {
            "key3_ref"
        } else {
            "key4"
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

    /// Last HiFi4 report as (full_supported, effective_strength); None until the bridge has one.
    pub(super) fn report(&mut self) -> Option<(bool, u8)> {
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
/// 30 bytes; `KVC1` expects `KVK1` plus {full_supported, effective_strength}.
fn exchange(dsp: &mut File, input: &[u8], reply: &mut [u8]) -> io::Result<usize> {
    if dsp.write(input)? != input.len() {
        return Err(io::Error::new(
            io::ErrorKind::WriteZero,
            "HiFi4 RPMsg packet",
        ));
    }
    // A settings change may make HiFi4 reconfigure before it replies.
    let timeout = if input.starts_with(CONTROL) {
        1000
    } else {
        100
    };
    wait_pcm(dsp.as_raw_fd(), timeout, "HiFi4 audio reply")?;
    let len = dsp.read(reply)?;
    let (tag, wanted) = if input.starts_with(CONTROL) {
        (CONTROL_REPLY, CONTROL_REPLY.len() + 2)
    } else {
        (REPLY_TAG, REPLY_TAG.len() + OUTPUT)
    };
    if len != wanted || &reply[..4] != tag {
        return Err(io::Error::new(
            io::ErrorKind::InvalidData,
            "HiFi4 audio protocol",
        ));
    }
    Ok(len)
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

/// Send the settings and publish HiFi4's answer for kvmd.
fn send_settings(dsp: &mut File, settings: &Settings, last: &mut String) -> io::Result<()> {
    let mut reply = [0; 496];
    exchange(dsp, &control_packet(settings), &mut reply)?;
    let line = status_line(reply[4] != 0, reply[5].min(100));
    if line != *last {
        let temp = "/run/.kvmpanel-microphone-status-next";
        let _ = fs::write(temp, &line).and_then(|()| fs::rename(temp, STATUS));
        *last = line;
    }
    Ok(())
}

/// The periodic KVC1 only refreshes the status. A slow HiFi4 reply must not
/// tear down the audio stream: keep the last status and retry next interval.
/// Protocol and I/O errors stay fatal so a late reply cannot desync the stream.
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
    send_settings(&mut dsp, &load_settings(), &mut reported)?;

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
            keep_status_on_timeout(send_settings(&mut dsp, &load_settings(), &mut reported))?;
        }
        exchange(&mut dsp, &packet, &mut reply)?;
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
    }

    #[test]
    fn control_packet_layout_is_kvc1_version_flags_strength_layout() {
        let s = Settings {
            directional: true,
            denoise_auto: false,
            strength: 55,
            layout: 1,
        };
        assert_eq!(control_packet(&s), *b"KVC1\x01\x01\x00\x37\x01\x00");
    }

    #[test]
    fn periodic_settings_timeout_is_not_fatal_but_protocol_errors_are() {
        let (mut dsp, _silent_peer) = pair();
        let mut last = "full=1 strength=40".to_string();
        let result = send_settings(&mut dsp, &Settings::default(), &mut last);
        assert_eq!(result.unwrap_err().kind(), io::ErrorKind::TimedOut);
        let (mut dsp, _peer) = pair();
        let timed_out = send_settings(&mut dsp, &Settings::default(), &mut last);
        assert!(keep_status_on_timeout(timed_out).is_ok());
        // The last known status is kept.
        assert_eq!(last, "full=1 strength=40");
        let bad = Err(io::Error::new(io::ErrorKind::InvalidData, "x"));
        assert!(keep_status_on_timeout(bad).is_err());
        assert!(keep_status_on_timeout(Err(io::ErrorKind::BrokenPipe.into())).is_err());
    }
    #[test]
    fn status_line_round_trips() {
        assert_eq!(parse_status("full=1 strength=63\n"), Some((true, 63)));
        assert_eq!(parse_status("full=0 strength=0"), Some((false, 0)));
        assert_eq!(parse_status("strength=3"), None);
        assert_eq!(parse_status("full=1 strength=101"), None);
        assert_eq!(parse_status(&status_line(true, 12)), Some((true, 12)));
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
