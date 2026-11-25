//! One upload per authenticated UART0 login. Installer output goes to the journal.
use super::{activate, is_system_bundle, trial, MAX_PACKAGE, MAX_SYSTEM_PACKAGE};
use flate2::Crc;
use serde_json::Value;
use sha2::{Digest, Sha256};
use std::{
    fs::{self, File, OpenOptions},
    io::{self, Read, Write},
    os::{
        fd::{AsRawFd, RawFd},
        unix::fs::{DirBuilderExt, OpenOptionsExt},
    },
    path::Path,
    process::{Command, Stdio},
    sync::atomic::{AtomicBool, Ordering},
    time::{Duration, Instant},
};
use tempfile::NamedTempFile;
use uuid::Uuid;

const UART: &str = "/dev/ttyS0";
const DATA: &str = "/data/kvmd";
const PRINTK: &str = "/proc/sys/kernel/printk";
const CONSOLE_STATE: &str = "/run/kvmpanel-serial-console";
const SESSION_LOCK: &str = "/run/kvmpanel-serial-update.lock";
const CHUNK: usize = 4096;
const ATTEMPTS: usize = 3;
const RECEIVE_TIMEOUT: Duration = Duration::from_secs(30);
const REPLY_TIMEOUT: Duration = Duration::from_secs(2);
static INTERRUPTED: AtomicBool = AtomicBool::new(false);

extern "C" fn interrupt(_: libc::c_int) {
    INTERRUPTED.store(true, Ordering::Relaxed);
}

fn check_interrupt() -> io::Result<()> {
    if INTERRUPTED.load(Ordering::Relaxed) {
        return Err(io::ErrorKind::Interrupted.into());
    }
    Ok(())
}

fn handle_interrupts() -> io::Result<()> {
    // A caught signal lets the receiver flush partial input and restore the tty.
    let mut action = unsafe { std::mem::zeroed::<libc::sigaction>() };
    action.sa_sigaction = interrupt as *const () as libc::sighandler_t;
    unsafe { libc::sigemptyset(&mut action.sa_mask) };
    for signal in [libc::SIGINT, libc::SIGQUIT, libc::SIGTERM, libc::SIGHUP] {
        if unsafe { libc::sigaction(signal, &action, std::ptr::null_mut()) } == -1 {
            return Err(io::Error::last_os_error());
        }
    }
    Ok(())
}

fn console_login() -> io::Result<()> {
    let mut name = [0; 64];
    let fd = libc::STDIN_FILENO;
    // Check the actual login terminal and foreground process group.
    if unsafe { libc::geteuid() } != 0
        || unsafe { libc::ttyname_r(fd, name.as_mut_ptr(), name.len()) } != 0
        || unsafe { std::ffi::CStr::from_ptr(name.as_ptr()) }.to_bytes() != UART.as_bytes()
        || unsafe { libc::tcgetpgrp(fd) } != unsafe { libc::getpgrp() }
    {
        return Err(io::Error::new(
            io::ErrorKind::PermissionDenied,
            "requires the foreground root login on UART0",
        ));
    }
    Ok(())
}

struct Terminal {
    file: File,
    saved: libc::termios,
    counters: Option<LineErrors>,
}

impl Terminal {
    fn claim() -> io::Result<Self> {
        let file = OpenOptions::new()
            .read(true)
            .write(true)
            .custom_flags(libc::O_NOCTTY | libc::O_NONBLOCK)
            .open(UART)?;
        Self::configure(file)
    }

    fn configure(file: File) -> io::Result<Self> {
        let fd = file.as_raw_fd();
        let mut saved = unsafe { std::mem::zeroed::<libc::termios>() };
        tty_result(unsafe { libc::tcgetattr(fd, &mut saved) })?;
        tty_result(unsafe { libc::ioctl(fd, libc::TIOCEXCL) })?;
        let terminal = Self {
            file,
            saved,
            counters: LineErrors::read(fd),
        };
        let mut raw = saved;
        unsafe { libc::cfmakeraw(&mut raw) };
        raw.c_iflag &= !(libc::IXOFF | libc::IXANY);
        raw.c_cflag &= !(libc::CRTSCTS | libc::CSTOPB | libc::PARODD);
        raw.c_cflag |= libc::CLOCAL | libc::CREAD;
        // Keep the baud selected by the boot console/login. Flush the login line
        // before allowing binary input, and wait for the last login output.
        tty_result(unsafe { libc::tcsetattr(fd, libc::TCSAFLUSH, &raw) })?;
        Ok(terminal)
    }

    fn wait(&self, events: libc::c_short, until: Instant) -> io::Result<()> {
        let mut pollfd = libc::pollfd {
            fd: self.file.as_raw_fd(),
            events,
            revents: 0,
        };
        loop {
            if events == libc::POLLIN {
                check_interrupt()?;
            }
            let left = until.saturating_duration_since(Instant::now());
            if left.is_zero() {
                return Err(io::ErrorKind::TimedOut.into());
            }
            let wait = left.as_millis().clamp(1, 250) as libc::c_int;
            let result = unsafe { libc::poll(&mut pollfd, 1, wait) };
            if result == -1 {
                let err = io::Error::last_os_error();
                if err.kind() != io::ErrorKind::Interrupted {
                    return Err(err);
                }
            } else if pollfd.revents & events != 0 {
                return Ok(());
            } else if pollfd.revents != 0 {
                return Err(io::ErrorKind::BrokenPipe.into());
            }
        }
    }
}

impl Drop for Terminal {
    fn drop(&mut self) {
        let fd = self.file.as_raw_fd();
        // Never let an unfinished binary upload become the next login line.
        unsafe {
            libc::tcflush(fd, libc::TCIFLUSH);
            // Let the final reply leave the UART before getty can reset it.
            if libc::tcsetattr(fd, libc::TCSADRAIN, &self.saved) == -1 {
                libc::tcsetattr(fd, libc::TCSANOW, &self.saved);
            }
            libc::ioctl(fd, libc::TIOCNXCL);
        }
    }
}

fn tty_result(code: libc::c_int) -> io::Result<()> {
    if code == -1 {
        return Err(io::Error::last_os_error());
    }
    Ok(())
}

#[derive(Debug, PartialEq, Eq)]
struct LineErrors {
    frame: libc::c_int,
    overrun: libc::c_int,
    parity: libc::c_int,
    breaks: libc::c_int,
    buffer_overrun: libc::c_int,
}

impl LineErrors {
    fn read(fd: RawFd) -> Option<Self> {
        // Linux UAPI struct serial_icounter_struct from <linux/serial.h>.
        let mut counters = [0 as libc::c_int; 20];
        tty_result(unsafe { libc::ioctl(fd, libc::TIOCGICOUNT, counters.as_mut_ptr()) }).ok()?;
        Some(Self {
            frame: counters[6],
            overrun: counters[7],
            parity: counters[8],
            breaks: counters[9],
            buffer_overrun: counters[10],
        })
    }
}

struct QuietConsole;

impl QuietConsole {
    fn enter() -> io::Result<Self> {
        restore_serial_console()?;
        let current = fs::read_to_string(PRINTK)?;
        let level = current
            .split_ascii_whitespace()
            .next()
            .filter(|value| value.parse::<i32>().is_ok())
            .ok_or_else(|| io::Error::other("invalid kernel console loglevel"))?;
        let mut saved = NamedTempFile::new_in("/run")?;
        writeln!(saved, "{level}")?;
        saved.persist_noclobber(CONSOLE_STATE)?;
        let quiet = Self;
        // Keep emergency messages and the journal. Suppress routine printk on UART0.
        fs::write(PRINTK, b"1\n")?;
        Ok(quiet)
    }
}

impl Drop for QuietConsole {
    fn drop(&mut self) {
        if let Err(err) = restore_serial_console() {
            journal(&format!("restoring kernel console: {err}"));
        }
    }
}

/// The getty also calls this when a login exits, including after SIGKILL.
pub fn restore_serial_console() -> io::Result<()> {
    let level = match fs::read_to_string(CONSOLE_STATE) {
        Ok(value) => value,
        Err(err) if err.kind() == io::ErrorKind::NotFound => return Ok(()),
        Err(err) => return Err(err),
    };
    let level: i32 = level.trim().parse().map_err(io::Error::other)?;
    fs::write(PRINTK, format!("{level}\n"))?;
    fs::remove_file(CONSOLE_STATE)
}

trait Wire {
    fn read_frame(&mut self, bytes: &mut [u8], deadline: Instant) -> io::Result<()>;
    fn reply(&mut self, line: &str) -> io::Result<()>;
    fn line_error(&mut self) -> bool {
        false
    }
}

impl Wire for Terminal {
    fn read_frame(&mut self, mut bytes: &mut [u8], deadline: Instant) -> io::Result<()> {
        while !bytes.is_empty() {
            self.wait(libc::POLLIN, deadline)?;
            match self.file.read(bytes) {
                Ok(0) => return Err(io::ErrorKind::UnexpectedEof.into()),
                Ok(n) => bytes = &mut bytes[n..],
                Err(err) if err.kind() == io::ErrorKind::WouldBlock => {}
                Err(err) => return Err(err),
            }
        }
        Ok(())
    }

    fn reply(&mut self, line: &str) -> io::Result<()> {
        let deadline = Instant::now() + REPLY_TIMEOUT;
        let mut bytes = line.as_bytes();
        while !bytes.is_empty() {
            self.wait(libc::POLLOUT, deadline)?;
            match self.file.write(bytes) {
                Ok(0) => return Err(io::ErrorKind::WriteZero.into()),
                Ok(n) => bytes = &bytes[n..],
                Err(err) if err.kind() == io::ErrorKind::WouldBlock => {}
                Err(err) => return Err(err),
            }
        }
        Ok(())
    }

    fn line_error(&mut self) -> bool {
        let Some(next) = LineErrors::read(self.file.as_raw_fd()) else {
            return false;
        };
        let changed = self
            .counters
            .as_ref()
            .is_some_and(|previous| previous != &next);
        if changed {
            journal(&format!(
                "UART0 error counters {:?} -> {next:?}",
                self.counters
            ));
        }
        self.counters = Some(next);
        changed
    }
}

#[derive(Debug, PartialEq, Eq)]
enum Kind {
    App,
    System,
}

#[derive(Debug, PartialEq, Eq)]
struct Header {
    kind: Kind,
    size: u64,
    sha256: [u8; 32],
}

#[derive(Debug)]
struct Failure {
    code: &'static str,
    detail: Option<io::Error>,
}

impl Failure {
    fn new(code: &'static str) -> Self {
        Self { code, detail: None }
    }

    fn from_io(code: &'static str, err: io::Error) -> Self {
        let code = match err.kind() {
            io::ErrorKind::TimedOut => "timeout",
            io::ErrorKind::Interrupted => "cancelled",
            _ => code,
        };
        Self {
            code,
            detail: Some(err),
        }
    }
}

fn read_header(wire: &mut impl Wire) -> Result<Header, Failure> {
    let deadline = Instant::now() + RECEIVE_TIMEOUT;
    let mut line = [0; 96];
    for i in 0..line.len() {
        wire.read_frame(&mut line[i..=i], deadline)
            .map_err(|err| Failure::from_io("receive", err))?;
        if line[i] == b'\n' {
            return parse_header(&line[..i]);
        }
    }
    Err(Failure::new("header"))
}

fn parse_header(line: &[u8]) -> Result<Header, Failure> {
    let line = line.strip_suffix(b"\r").unwrap_or(line);
    let line = std::str::from_utf8(line).map_err(|_| Failure::new("header"))?;
    let mut fields = line.split(' ');
    let (kind, limit) = match (fields.next(), fields.next()) {
        (Some("BEGIN"), Some("app")) => (Kind::App, MAX_PACKAGE),
        (Some("BEGIN"), Some("system")) => (Kind::System, MAX_SYSTEM_PACKAGE),
        _ => return Err(Failure::new("header")),
    };
    let size = fields.next().ok_or_else(|| Failure::new("header"))?;
    if size.is_empty() || !size.bytes().all(|byte| byte.is_ascii_digit()) {
        return Err(Failure::new("header"));
    }
    let size: u64 = size.parse().map_err(|_| Failure::new("size"))?;
    if size == 0 || size > limit {
        return Err(Failure::new("size"));
    }
    let mut sha256 = [0; 32];
    let digest = fields.next().ok_or_else(|| Failure::new("header"))?;
    hex::decode_to_slice(digest, &mut sha256).map_err(|_| Failure::new("header"))?;
    if fields.next().is_some() {
        return Err(Failure::new("header"));
    }
    Ok(Header { kind, size, sha256 })
}

fn receive_data(
    wire: &mut impl Wire,
    output: &mut impl Write,
    header: &Header,
) -> Result<(), Failure> {
    let mut offset = 0;
    let mut frame = [0; CHUNK + 4];
    let mut sha256 = Sha256::new();
    wire.line_error();
    wire.reply(&format!("SEND {CHUNK}\n"))
        .map_err(|err| Failure::from_io("receive", err))?;
    while offset < header.size {
        let count = (header.size - offset).min(CHUNK as u64) as usize;
        for attempt in 1..=ATTEMPTS {
            let result = wire.read_frame(&mut frame[..count + 4], Instant::now() + RECEIVE_TIMEOUT);
            let line_error = wire.line_error();
            result.map_err(|err| Failure::from_io("receive", err))?;
            let (data, checksum) = frame[..count + 4].split_at(count);
            let mut crc = Crc::new();
            crc.update(data);
            if !line_error && crc.sum().to_le_bytes() == checksum {
                output
                    .write_all(data)
                    .map_err(|err| Failure::from_io("storage", err))?;
                sha256.update(data);
                offset += count as u64;
                wire.reply(&format!("ACK {offset}\n"))
                    .map_err(|err| Failure::from_io("receive", err))?;
                break;
            }
            if attempt == ATTEMPTS {
                return Err(Failure::new("checksum"));
            }
            wire.reply(&format!("NAK {offset}\n"))
                .map_err(|err| Failure::from_io("receive", err))?;
        }
    }
    if sha256.finalize()[..] != header.sha256 {
        return Err(Failure::new("checksum"));
    }
    Ok(())
}

fn journal(message: &str) {
    if let Ok(message) = std::ffi::CString::new(message) {
        unsafe { libc::syslog(libc::LOG_WARNING, c"%s".as_ptr(), message.as_ptr()) }
    }
}

fn stage(data: &Path, header: &Header) -> io::Result<NamedTempFile> {
    let dir = data.join(".serial-update");
    match fs::DirBuilder::new().mode(0o700).create(&dir) {
        Ok(()) => {}
        Err(err) if err.kind() == io::ErrorKind::AlreadyExists => {}
        Err(err) => return Err(err),
    }
    // The tty lock guards its single staging directory. Clean transfers left by power loss.
    for entry in fs::read_dir(&dir)? {
        let entry = entry?;
        if entry.file_type()?.is_file()
            && entry.file_name().as_encoded_bytes().starts_with(b"upload-")
        {
            fs::remove_file(entry.path())?;
        }
    }
    let file = tempfile::Builder::new()
        .prefix("upload-")
        .suffix(match header.kind {
            Kind::App => ".tar",
            Kind::System => ".kvs",
        })
        .tempfile_in(dir)?;
    // Both package limits fit in off_t even on a 32-bit userspace.
    let result =
        unsafe { libc::posix_fallocate(file.as_file().as_raw_fd(), 0, header.size as libc::off_t) };
    if result != 0 {
        return Err(io::Error::from_raw_os_error(result));
    }
    Ok(file)
}

fn run_installer(data: &Path, kind: Kind, payload: NamedTempFile) -> io::Result<Option<Value>> {
    let quiet = |command: &mut Command| {
        command
            .stdin(Stdio::null())
            .stdout(Stdio::null())
            .stderr(Stdio::null())
            .status()
    };
    match kind {
        Kind::System => {
            let status = quiet(
                Command::new("/usr/bin/systemd-cat")
                    .arg("--identifier=kvmpanel-serial-update")
                    .arg("/usr/sbin/kvmpanel-system-update")
                    .arg(payload.path()),
            )?;
            if !status.success() {
                return Err(io::Error::other(format!("system installer: {status}")));
            }
            Ok(None)
        }
        Kind::App => {
            let job = Uuid::new_v4().to_string();
            activate(&data.join("apps"), payload, &job)?;
            let status =
                quiet(Command::new("/usr/bin/systemctl").args(["restart", "kvmd.service"]))?;
            let result = trial::settled_job(data, &job)?
                .filter(|result| status.success() && result["state"] == "done")
                .ok_or_else(|| {
                    io::Error::other(format!("application trial did not pass: {status}"))
                })?;
            Ok(result.get("stc").cloned())
        }
    }
}

fn transfer(wire: &mut impl Wire, data: &Path) -> Result<Option<Value>, Failure> {
    // Isolate the first protocol line from shell prompt and terminal escapes.
    wire.reply("\nKVMPANEL-UPDATE 1 READY\n")
        .map_err(|err| Failure::from_io("receive", err))?;
    let header = read_header(wire)?;
    let mounted = fs::read_to_string("/proc/self/mounts")
        .map_err(|err| Failure::from_io("storage", err))?
        .lines()
        .any(|line| line.split_ascii_whitespace().nth(1) == Some("/data"));
    if !mounted || !data.is_dir() {
        return Err(Failure::new("storage"));
    }
    if header.kind == Kind::App && trial::is_pending(data) {
        return Err(Failure::new("busy"));
    }
    let mut payload = stage(data, &header).map_err(|err| Failure::from_io("storage", err))?;
    receive_data(wire, payload.as_file_mut(), &header)?;
    payload
        .as_file()
        .sync_all()
        .map_err(|err| Failure::from_io("storage", err))?;
    let system =
        is_system_bundle(payload.as_file_mut()).map_err(|err| Failure::from_io("package", err))?;
    if system != (header.kind == Kind::System) {
        return Err(Failure::new("package"));
    }
    check_interrupt().map_err(|err| Failure::from_io("receive", err))?;
    wire.reply("INSTALLING\n")
        .map_err(|err| Failure::from_io("receive", err))?;
    run_installer(data, header.kind, payload).map_err(|err| Failure::from_io("install", err))
}

pub fn receive_serial_update() -> io::Result<()> {
    console_login()?;
    let lock = OpenOptions::new()
        .write(true)
        .create(true)
        .truncate(false)
        .mode(0o600)
        .open(SESSION_LOCK)?;
    lock.try_lock()?;
    unsafe {
        libc::openlog(
            c"kvmpanel-serial-update".as_ptr(),
            libc::LOG_PID,
            libc::LOG_USER,
        );
    }
    handle_interrupts()?;
    let mut terminal = Terminal::claim()?;
    let quiet = QuietConsole::enter()?;
    let terminal_result = match transfer(&mut terminal, Path::new(DATA)) {
        Ok(report) => {
            let report_result = if let Some(report) = report {
                terminal.reply(&format!(
                    "STC {} {} {}\n",
                    report["state"].as_str().unwrap_or("invalid_bundle"),
                    report["expected"].as_str().unwrap_or("-"),
                    report["device"].as_str().unwrap_or("-"),
                ))
            } else {
                Ok(())
            };
            report_result.and_then(|_| terminal.reply("OK\n"))
        }
        Err(err) => {
            if let Some(detail) = err.detail {
                journal(&format!("serial update {}: {detail}", err.code));
            }
            terminal.reply(&format!("ERR {}\n", err.code))
        }
    };
    drop(terminal);
    drop(quiet);
    terminal_result
}

#[cfg(test)]
mod tests {
    use super::*;
    use std::{io::Cursor, os::fd::FromRawFd};

    #[derive(Default)]
    struct Fixture {
        input: Cursor<Vec<u8>>,
        replies: String,
    }

    impl Wire for Fixture {
        fn read_frame(&mut self, bytes: &mut [u8], _: Instant) -> io::Result<()> {
            self.input.read_exact(bytes)
        }

        fn reply(&mut self, line: &str) -> io::Result<()> {
            self.replies.push_str(line);
            Ok(())
        }
    }

    fn frame(data: &[u8]) -> Vec<u8> {
        let mut crc = Crc::new();
        crc.update(data);
        [data, &crc.sum().to_le_bytes()].concat()
    }

    fn header(data: &[u8]) -> Header {
        Header {
            kind: Kind::App,
            size: data.len() as u64,
            sha256: Sha256::digest(data).into(),
        }
    }

    #[test]
    fn strict_header_checks_size_kind_and_hash() {
        let sha = "26".repeat(32);
        let line = format!("BEGIN system {MAX_SYSTEM_PACKAGE} {sha}\r");
        let parsed = parse_header(line.as_bytes()).unwrap();
        assert_eq!(parsed.kind, Kind::System);
        assert_eq!(parsed.size, MAX_SYSTEM_PACKAGE);
        assert_eq!(parsed.sha256, [0x26; 32]);
        for (line, code) in [
            (format!("BEGIN app {} {sha}", MAX_PACKAGE + 1), "size"),
            (
                format!("BEGIN system {} {sha}", MAX_SYSTEM_PACKAGE + 1),
                "size",
            ),
            (format!("BEGIN app 0 {sha}"), "size"),
            (format!("BEGIN app +1 {sha}"), "header"),
            (format!("BEGIN app 1 {sha} extra"), "header"),
            ("BEGIN app 1 00".into(), "header"),
            (format!("BEGIN files 1 {sha}"), "header"),
        ] {
            assert_eq!(parse_header(line.as_bytes()).unwrap_err().code, code);
        }
        let mut oversized = Fixture {
            input: Cursor::new(vec![b'x'; 128]),
            ..Default::default()
        };
        assert_eq!(read_header(&mut oversized).unwrap_err().code, "header");
        assert_eq!(oversized.input.position(), 96);
    }

    #[test]
    fn retries_the_chunk_and_acks_the_short_final_frame() {
        assert_eq!(&frame(b"123456789")[9..], &[0x26, 0x39, 0xf4, 0xcb]);
        let first = vec![0xa3; CHUNK];
        let last = b"\r\n\x00\x03\xff";
        let payload = [first.as_slice(), last].concat();
        let mut damaged = frame(&first);
        damaged[1] ^= 1;
        let mut wire = Fixture {
            input: Cursor::new([damaged, frame(&first), frame(last)].concat()),
            ..Default::default()
        };
        let mut output = Vec::new();
        receive_data(&mut wire, &mut output, &header(&payload)).unwrap();
        assert_eq!(output, payload);
        assert_eq!(wire.replies, "SEND 4096\nNAK 0\nACK 4096\nACK 4101\n");
    }

    #[test]
    fn aborts_on_three_damaged_frames_or_wrong_package_hash() {
        let payload = b"application";
        let mut damaged = frame(payload);
        damaged[0] ^= 1;
        let mut wire = Fixture {
            input: Cursor::new(damaged.repeat(ATTEMPTS)),
            ..Default::default()
        };
        let mut output = Vec::new();
        assert_eq!(
            receive_data(&mut wire, &mut output, &header(payload))
                .unwrap_err()
                .code,
            "checksum"
        );
        assert!(output.is_empty());
        assert_eq!(wire.replies, "SEND 4096\nNAK 0\nNAK 0\n");

        let mut wire = Fixture {
            input: Cursor::new(frame(payload)),
            ..Default::default()
        };
        let changed = header(b"APPLICATION");
        assert_eq!(
            receive_data(&mut wire, &mut output, &changed)
                .unwrap_err()
                .code,
            "checksum"
        );
        assert_eq!(wire.replies, "SEND 4096\nACK 11\n");
    }

    #[test]
    fn pty_preserves_binary_bytes_times_out_and_restores_login_mode() {
        let mut master = -1;
        let mut slave = -1;
        let rc = unsafe {
            libc::openpty(
                &mut master,
                &mut slave,
                std::ptr::null_mut(),
                std::ptr::null_mut(),
                std::ptr::null_mut(),
            )
        };
        tty_result(rc).unwrap();
        let mut master = unsafe { File::from_raw_fd(master) };
        let slave = unsafe { File::from_raw_fd(slave) };
        let inspector = slave.try_clone().unwrap();
        let mut before = unsafe { std::mem::zeroed::<libc::termios>() };
        tty_result(unsafe { libc::tcgetattr(inspector.as_raw_fd(), &mut before) }).unwrap();
        let mut terminal = Terminal::configure(slave).unwrap();
        let sent = b"\0\r\n\x03\x11\x13\xff";
        master.write_all(sent).unwrap();
        let mut got = [0; 7];
        terminal
            .read_frame(&mut got, Instant::now() + Duration::from_secs(1))
            .unwrap();
        assert_eq!(&got, sent);
        terminal.reply("ACK 7\n").unwrap();
        let mut got = [0; 6];
        master.read_exact(&mut got).unwrap();
        assert_eq!(&got, b"ACK 7\n");
        master.write_all(b"partial").unwrap();
        let mut partial = [0; 8];
        let error = terminal
            .read_frame(&mut partial, Instant::now() + Duration::from_millis(50))
            .unwrap_err();
        assert_eq!(error.kind(), io::ErrorKind::TimedOut);
        assert_eq!(&partial[..7], b"partial");
        drop(terminal);
        let mut after = unsafe { std::mem::zeroed::<libc::termios>() };
        tty_result(unsafe { libc::tcgetattr(inspector.as_raw_fd(), &mut after) }).unwrap();
        assert_eq!(before.c_iflag, after.c_iflag);
        assert_eq!(before.c_oflag, after.c_oflag);
        assert_eq!(before.c_cflag, after.c_cflag);
        assert_eq!(before.c_lflag, after.c_lflag);
        assert_eq!(before.c_cc, after.c_cc);
    }
}
