//! Authenticated USB0 maintenance transfer using the application and system installers.
use super::{
    activate, functionfs::Endpoints, is_system_bundle, trial, MAX_PACKAGE, MAX_SYSTEM_PACKAGE,
};
use flate2::Crc;
use serde_json::Value;
use sha2::{Digest, Sha256};
use std::{
    fs,
    io::{self, Write},
    os::{fd::AsRawFd, unix::fs::DirBuilderExt},
    path::{Path, PathBuf},
    process::{Command, Stdio},
    time::{Duration, Instant},
};
use subtle::ConstantTimeEq;
use tempfile::NamedTempFile;
use uuid::Uuid;

const DATA: &str = "/data/kvmd";
const RUNTIME: &str = "/run/kvmpanel-usb-maintenance";
const PACKET: usize = 512;
const TICKET: usize = 32;
const CHUNK: usize = 256 * 1024;
const ATTEMPTS: usize = 3;
const ENROLLMENT_TIMEOUT: Duration = Duration::from_secs(60);
const HEADER_TIMEOUT: Duration = Duration::from_secs(30);
const FRAME_TIMEOUT: Duration = Duration::from_secs(15);
const REPLY_TIMEOUT: Duration = Duration::from_secs(5);
const CLOSE_TIMEOUT: Duration = Duration::from_secs(2);

trait BulkIo {
    fn receive(&mut self, bytes: &mut [u8], timeout: Duration) -> io::Result<()>;
    fn send(&mut self, bytes: &[u8], timeout: Duration) -> io::Result<()>;
}

impl BulkIo for Endpoints {
    fn receive(&mut self, bytes: &mut [u8], timeout: Duration) -> io::Result<()> {
        self.receive(bytes, timeout)
    }

    fn send(&mut self, bytes: &[u8], timeout: Duration) -> io::Result<()> {
        self.send(bytes, timeout)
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
            _ => code,
        };
        Self {
            code,
            detail: Some(err),
        }
    }
}

fn read_control(wire: &mut impl BulkIo, timeout: Duration) -> io::Result<String> {
    let mut packet = [0; PACKET];
    wire.receive(&mut packet, timeout)?;
    let length = packet
        .iter()
        .position(|&byte| byte == b'\n')
        .ok_or_else(|| io::Error::new(io::ErrorKind::InvalidData, "missing USB control LF"))?;
    if !packet[..length].iter().all(|b| (0x20..=0x7e).contains(b))
        || packet[length + 1..].iter().any(|&byte| byte != 0)
    {
        return Err(io::Error::new(
            io::ErrorKind::InvalidData,
            "invalid USB control packet",
        ));
    }
    Ok(String::from_utf8(packet[..length].to_vec()).expect("validated ASCII"))
}

fn reply(wire: &mut impl BulkIo, line: &str) -> io::Result<()> {
    let mut packet = [0; PACKET];
    packet[..line.len()].copy_from_slice(line.as_bytes());
    packet[line.len()] = b'\n';
    wire.send(&packet, REPLY_TIMEOUT)
}

fn authenticate(
    wire: &mut impl BulkIo,
    ticket: &[u8; TICKET],
    timeout: Duration,
) -> Result<(), Failure> {
    let hello = read_control(wire, timeout).map_err(|err| Failure::from_io("auth", err))?;
    let matched = hello
        .strip_prefix("HELLO ")
        .is_some_and(|text| text.len() == TICKET && bool::from(text.as_bytes().ct_eq(ticket)));
    if !matched {
        return Err(Failure::new("auth"));
    }
    reply(wire, "KVMPANEL-BULK 1 READY").map_err(|err| Failure::from_io("receive", err))
}

fn parse_header(line: &str) -> Result<Header, Failure> {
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
    wire: &mut impl BulkIo,
    output: &mut impl Write,
    header: &Header,
) -> Result<(), Failure> {
    let mut offset = 0;
    let mut frame = vec![0; CHUNK + PACKET];
    let mut sha256 = Sha256::new();
    reply(wire, &format!("SEND {CHUNK}")).map_err(|err| Failure::from_io("receive", err))?;
    while offset < header.size {
        let count = (header.size - offset).min(CHUNK as u64) as usize;
        let frame = &mut frame[..(count + 4).next_multiple_of(PACKET)];
        for attempt in 1..=ATTEMPTS {
            wire.receive(frame, FRAME_TIMEOUT)
                .map_err(|err| Failure::from_io("receive", err))?;
            let (data, suffix) = frame.split_at(count);
            let (checksum, padding) = suffix.split_at(4);
            let mut crc = Crc::new();
            crc.update(data);
            if crc.sum().to_le_bytes() == checksum && padding.iter().all(|&b| b == 0) {
                output
                    .write_all(data)
                    .map_err(|err| Failure::from_io("storage", err))?;
                sha256.update(data);
                offset += count as u64;
                reply(wire, &format!("ACK {offset}"))
                    .map_err(|err| Failure::from_io("receive", err))?;
                break;
            }
            if attempt == ATTEMPTS {
                return Err(Failure::new("checksum"));
            }
            reply(wire, &format!("NAK {offset}"))
                .map_err(|err| Failure::from_io("receive", err))?;
        }
    }
    if sha256.finalize()[..] != header.sha256 {
        return Err(Failure::new("checksum"));
    }
    Ok(())
}

fn stage(data: &Path, header: &Header) -> io::Result<NamedTempFile> {
    let dir = data.join(".usb-update");
    match fs::DirBuilder::new().mode(0o700).create(&dir) {
        Ok(()) => {}
        Err(err) if err.kind() == io::ErrorKind::AlreadyExists => {}
        Err(err) => return Err(err),
    }
    // The maintenance supervisor serializes workers. Remove interrupted uploads.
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
    // Both limits fit in off_t on armhf. Check space before starting the USB transfer.
    let result =
        unsafe { libc::posix_fallocate(file.as_file().as_raw_fd(), 0, header.size as libc::off_t) };
    if result != 0 {
        return Err(io::Error::from_raw_os_error(result));
    }
    Ok(file)
}

fn receive_upload(
    wire: &mut impl BulkIo,
    data: &Path,
    ticket: &[u8; TICKET],
    timeout: Duration,
) -> Result<(Kind, NamedTempFile), Failure> {
    authenticate(wire, ticket, timeout)?;
    let line = read_control(wire, HEADER_TIMEOUT).map_err(|err| Failure::from_io("header", err))?;
    if line == "CANCEL" {
        return Err(Failure::new("cancelled"));
    }
    let header = parse_header(&line)?;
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
    Ok((header.kind, payload))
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
                    .arg("--identifier=kvmpanel-usb-update")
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

fn install_upload(
    wire: &mut impl BulkIo,
    data: &Path,
    ticket: &[u8; TICKET],
    timeout: Duration,
) -> Result<Option<Value>, Failure> {
    let (kind, payload) = receive_upload(wire, data, ticket, timeout)?;
    // The upload is complete and verified. USB disconnects must not cancel installation.
    if let Err(err) = reply(wire, "INSTALLING") {
        eprintln!("USB update host disconnected before installation: {err}");
    }
    run_installer(data, kind, payload).map_err(|err| Failure::from_io("install", err))
}

fn finish(wire: &mut impl BulkIo, result: Result<Option<Value>, Failure>) -> io::Result<()> {
    let response = match result {
        Ok(report) => {
            if let Some(report) = report {
                reply(
                    wire,
                    &format!(
                        "STC {} {} {}",
                        report["state"].as_str().unwrap_or("invalid_bundle"),
                        report["expected"].as_str().unwrap_or("-"),
                        report["device"].as_str().unwrap_or("-"),
                    ),
                )?;
            }
            reply(wire, "OK")
        }
        Err(err) => {
            if let Some(detail) = err.detail {
                eprintln!("USB update {}: {detail}", err.code);
            }
            reply(wire, &format!("ERR {}", err.code))
        }
    };
    if response.is_ok() {
        // An IN completion may precede the host consuming the last FIFO packet.
        // CLOSE lets the host confirm receipt before the supervisor unbinds.
        let _ = read_control(wire, CLOSE_TIMEOUT);
    }
    response
}

fn consume_ticket(runtime: &Path) -> io::Result<[u8; TICKET]> {
    let path = runtime.join("token");
    let bytes = fs::read(&path)?;
    fs::remove_file(path)?;
    let bytes = bytes.strip_suffix(b"\n").unwrap_or(&bytes);
    if bytes.len() != TICKET
        || !bytes
            .iter()
            .all(|b| b.is_ascii_digit() || (b'a'..=b'f').contains(b))
    {
        return Err(io::Error::new(
            io::ErrorKind::InvalidData,
            "invalid USB enrollment ticket",
        ));
    }
    Ok(bytes.try_into().expect("validated ticket length"))
}

pub fn receive_usb_update() -> io::Result<()> {
    let runtime = Path::new(RUNTIME);
    let data = Path::new(DATA);
    let ticket = consume_ticket(runtime)?;
    let mounted = fs::read_to_string("/proc/self/mounts")?
        .lines()
        .any(|line| line.split_ascii_whitespace().nth(1) == Some("/data"));
    if !mounted || !data.is_dir() {
        return Err(io::Error::other("persistent /data is not mounted"));
    }
    let ffs = std::env::var_os("KVMPANEL_USB_FFS")
        .map(PathBuf::from)
        .unwrap_or_else(|| runtime.join("ffs"));
    let deadline = Instant::now() + ENROLLMENT_TIMEOUT;
    let mut endpoints = Endpoints::open(&ffs, &runtime.join("ready"), deadline)?;
    let result = if endpoints.high_speed()? {
        install_upload(
            &mut endpoints,
            data,
            &ticket,
            deadline.saturating_duration_since(Instant::now()),
        )
    } else {
        Err(Failure::new("speed"))
    };
    finish(&mut endpoints, result)
}

#[cfg(test)]
mod tests {
    use super::*;
    use std::io::{Cursor, Read};

    const TEST_TICKET: &[u8; TICKET] = b"0123456789abcdef0123456789abcdef";
    const HELLO: &str = "HELLO 0123456789abcdef0123456789abcdef";

    #[derive(Default)]
    struct Fixture {
        input: Cursor<Vec<u8>>,
        output: Vec<String>,
    }

    impl BulkIo for Fixture {
        fn receive(&mut self, bytes: &mut [u8], _: Duration) -> io::Result<()> {
            assert_eq!(bytes.len() % PACKET, 0);
            self.input.read_exact(bytes)
        }

        fn send(&mut self, bytes: &[u8], _: Duration) -> io::Result<()> {
            assert_eq!(bytes.len(), PACKET);
            let (line, padding) =
                bytes.split_at(bytes.iter().position(|&byte| byte == b'\n').unwrap() + 1);
            assert!(padding.iter().all(|&byte| byte == 0));
            self.output
                .push(std::str::from_utf8(line).unwrap().trim_end().to_owned());
            Ok(())
        }
    }

    impl Fixture {
        fn control(&mut self, line: &str) {
            let mut bytes = vec![0; PACKET];
            bytes[..line.len()].copy_from_slice(line.as_bytes());
            bytes[line.len()] = b'\n';
            self.append(&bytes);
        }

        fn append(&mut self, bytes: &[u8]) {
            self.input.get_mut().extend_from_slice(bytes);
        }

        fn begin(&mut self, kind: &str, bytes: &[u8]) {
            self.control(HELLO);
            let sha = Sha256::digest(bytes);
            self.control(&format!("BEGIN {kind} {} {sha:x}", bytes.len()));
        }
    }

    fn frame(data: &[u8]) -> Vec<u8> {
        let mut crc = Crc::new();
        crc.update(data);
        let mut frame = [data, &crc.sum().to_le_bytes()].concat();
        frame.resize(frame.len().next_multiple_of(PACKET), 0);
        frame
    }

    #[test]
    fn ticket_is_consumed_once_and_wrong_hello_cannot_stage_a_package() {
        let directory = tempfile::tempdir().unwrap();
        fs::write(directory.path().join("token"), TEST_TICKET).unwrap();
        assert_eq!(&consume_ticket(directory.path()).unwrap(), TEST_TICKET);
        assert_eq!(
            consume_ticket(directory.path()).unwrap_err().kind(),
            io::ErrorKind::NotFound
        );
        let mut wire = Fixture::default();
        wire.control("HELLO 11111111111111111111111111111111");
        wire.begin("app", b"payload");
        let result = receive_upload(&mut wire, directory.path(), TEST_TICKET, ENROLLMENT_TIMEOUT);
        assert_eq!(result.unwrap_err().code, "auth");
        assert_eq!(wire.input.position(), PACKET as u64);
        assert!(!directory.path().join(".usb-update").exists());
    }

    #[test]
    fn rejects_corrupt_block_and_padding_and_accepts_retransmit() {
        assert_eq!(&frame(b"123456789")[9..13], &[0x26, 0x39, 0xf4, 0xcb]);
        let folder = tempfile::tempdir().unwrap();
        let first = vec![0xfe; CHUNK];
        let tail = b"\x00\xff\r\n\x03";
        let payload = [first.as_slice(), tail].concat();
        let mut wire = Fixture::default();
        wire.begin("app", &payload);
        let mut corrupted = frame(&first);
        corrupted[1] ^= 1;
        wire.append(&corrupted);
        wire.append(&frame(&first));
        let mut invalid_padding = frame(tail);
        invalid_padding[tail.len() + 5] = 1;
        wire.append(&invalid_padding);
        wire.append(&frame(tail));
        let (kind, stored) =
            receive_upload(&mut wire, folder.path(), TEST_TICKET, ENROLLMENT_TIMEOUT).unwrap();
        assert_eq!(kind, Kind::App);
        assert_eq!(fs::read(stored.path()).unwrap(), payload);
        assert_eq!(
            wire.output,
            [
                "KVMPANEL-BULK 1 READY",
                "SEND 262144",
                "NAK 0",
                "ACK 262144",
                "NAK 262144",
                "ACK 262149"
            ]
        );
    }

    #[test]
    fn partial_upload_and_bad_sha_do_not_leave_a_staged_package() {
        let folder = tempfile::tempdir().unwrap();
        let payload = b"immutable";
        for (bytes, expected) in [
            (&frame(payload)[..50], "receive"),
            (&frame(b"corrupted"), "checksum"),
        ] {
            let mut wire = Fixture::default();
            wire.begin("app", payload);
            wire.append(bytes);
            let error = receive_upload(&mut wire, folder.path(), TEST_TICKET, ENROLLMENT_TIMEOUT)
                .unwrap_err();
            assert_eq!(error.code, expected);
            assert_eq!(
                fs::read_dir(folder.path().join(".usb-update"))
                    .unwrap()
                    .count(),
                0
            );
        }
    }

    #[test]
    fn validates_upload_limits_and_waits_for_final_receipt() {
        let sha = "ab".repeat(32);
        assert_eq!(
            parse_header(&format!("BEGIN system {MAX_SYSTEM_PACKAGE} {sha}"))
                .unwrap()
                .kind,
            Kind::System
        );
        assert_eq!(
            parse_header(&format!("BEGIN app {} {sha}", MAX_PACKAGE + 1))
                .unwrap_err()
                .code,
            "size"
        );
        assert_eq!(
            parse_header(&format!("BEGIN app +4 {sha}"))
                .unwrap_err()
                .code,
            "header"
        );
        let mut wire = Fixture::default();
        wire.control("CLOSE");
        finish(&mut wire, Ok(None)).unwrap();
        assert_eq!(wire.output, ["OK"]);
        assert_eq!(wire.input.position(), PACKET as u64);
    }
}
