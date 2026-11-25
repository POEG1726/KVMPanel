#[cfg(not(target_os = "linux"))]
fn main() {
    eprintln!("kvmpanel-system-update requires Linux");
    std::process::exit(1);
}

#[cfg(target_os = "linux")]
fn main() {
    if let Err(error) = linux::run() {
        eprintln!("system update: {error}");
        std::process::exit(1);
    }
}

#[cfg(target_os = "linux")]
mod linux {
    use flate2::bufread::GzDecoder;
    use serde::Deserialize;
    use sha2::{Digest, Sha256};
    use std::collections::BTreeMap;
    use std::ffi::OsStr;
    use std::fs::{self, File, OpenOptions};
    use std::io::{self, BufRead, BufReader, Read, Write};
    use std::os::fd::{AsRawFd, FromRawFd, OwnedFd};
    use std::os::unix::fs::{DirBuilderExt, FileExt, FileTypeExt, MetadataExt, OpenOptionsExt};
    use std::os::unix::net::UnixStream;
    use std::path::{Path, PathBuf};
    use std::process::Command;
    use std::thread;
    use std::time::{Duration, Instant};
    use tempfile::{NamedTempFile, TempDir};
    use uuid::Uuid;

    const RUN: &str = "/run/kvmpanel-update";
    const DATA: &str = "/data";
    const DEFAULT_ENV: &str = "/etc/u-boot-initial-env";
    const SLOT_BYTES: u64 = 1536 * 1024 * 1024;
    const ENV_BYTES: usize = 0x10000;
    const ENV_OFFSETS: [u64; 2] = [0x200000, 0x220000];
    const BUFFER_BYTES: usize = 1024 * 1024;
    const MANIFEST: &[u8] = b"kvmpanel-system-v1";
    const PAYLOAD: &[u8] = b"root.ext4.gz";
    const TRIAL_WATCHDOG: &str = "watchdog.open_timeout=120";

    type Result<T> = std::result::Result<T, Box<dyn std::error::Error>>;

    fn invalid(message: &'static str) -> io::Error {
        io::Error::new(io::ErrorKind::InvalidData, message)
    }

    fn command(command: &mut Command) -> Result<()> {
        let status = command.status()?;
        if !status.success() {
            return Err(format!("{:?} exited with {status}", command.get_program()).into());
        }
        Ok(())
    }

    fn mountinfo() -> io::Result<Vec<u8>> {
        fs::read("/proc/self/mountinfo")
    }

    fn mount_field_matches(table: &[u8], index: usize, value: &[u8]) -> bool {
        table
            .split(|byte| *byte == b'\n')
            .any(|line| line.split(|byte| *byte == b' ').nth(index) == Some(value))
    }

    fn device_id(device: u64) -> String {
        format!("{}:{}", libc::major(device), libc::minor(device))
    }

    fn sys_value(path: &Path, field: &str) -> io::Result<String> {
        Ok(fs::read_to_string(path.join(field))?.trim().into())
    }

    fn block_device(sys: &Path) -> Result<PathBuf> {
        let basename = sys
            .file_name()
            .ok_or(invalid("missing block device name"))?;
        let path = Path::new("/dev").join(basename);
        let metadata = fs::metadata(&path)?;
        if !metadata.file_type().is_block_device()
            || device_id(metadata.rdev()) != sys_value(sys, "dev")?
        {
            return Err(invalid("block device does not match sysfs").into());
        }
        Ok(path)
    }

    struct Partitions {
        active: u8,
        target: PathBuf,
        disk: PathBuf,
    }

    fn partitions() -> Result<Partitions> {
        let root_id = device_id(fs::metadata("/")?.dev());
        let root = Path::new("/sys/dev/block").join(root_id).canonicalize()?;
        let active = sys_value(&root, "partition")?.parse::<u8>()?;
        if !matches!(active, 1 | 2) {
            return Err(invalid("root must be a system slot").into());
        }

        let disk = root
            .parent()
            .ok_or(invalid("root device has no parent disk"))?;
        let mut by_number = BTreeMap::new();
        for entry in fs::read_dir(disk)? {
            let path = entry?.path();
            if path.join("partition").is_file() {
                by_number.insert(sys_value(&path, "partition")?.parse::<u8>()?, path);
            }
        }
        let shared = by_number
            .get(&3)
            .ok_or(invalid("data partition is missing"))?;
        if device_id(fs::metadata(DATA)?.dev()) != sys_value(shared, "dev")? {
            return Err(invalid("shared data partition is not mounted").into());
        }
        let target = by_number
            .get(&(3 - active))
            .ok_or(invalid("inactive slot is missing"))?;
        if sys_value(target, "size")?.parse::<u64>()? != SLOT_BYTES / 512 {
            return Err(invalid("unexpected inactive slot size").into());
        }
        Ok(Partitions {
            active,
            target: block_device(target)?,
            disk: block_device(disk)?,
        })
    }

    fn env_slot(value: &str) -> Result<Option<u8>> {
        match value {
            "" => Ok(None),
            "1" => Ok(Some(1)),
            "2" => Ok(Some(2)),
            _ => Err(invalid("invalid boot slot in U-Boot environment").into()),
        }
    }

    #[derive(Debug)]
    struct Trial {
        active: u8,
        pending: Option<u8>,
        retry: Option<u8>,
    }

    #[derive(Debug, PartialEq, Eq)]
    enum BootAction {
        Keep,
        Confirm,
        ClearFailed,
    }

    impl Trial {
        fn read(env: &str) -> Result<Self> {
            let values: BTreeMap<_, _> = env
                .lines()
                .filter_map(|line| line.split_once('='))
                .collect();
            let get = |key| env_slot(values.get(key).copied().unwrap_or(""));
            let active = get("kv_active")?.ok_or(invalid("active slot is missing"))?;
            let pending = get("kv_pending")?;
            let retry = get("kv_try")?;
            if pending == Some(active) || (retry.is_some() && retry != pending) {
                return Err(invalid("inconsistent boot trial state").into());
            }
            Ok(Self {
                active,
                pending,
                retry,
            })
        }

        fn boot_action(&self, running: u8) -> BootAction {
            match (self.pending, self.retry) {
                (Some(pending), None) if running == pending => BootAction::Confirm,
                (Some(_), None) if running == self.active => BootAction::ClearFailed,
                _ => BootAction::Keep,
            }
        }
    }

    fn valid_env_copy(copy: &[u8; ENV_BYTES]) -> bool {
        let expected = u32::from_le_bytes([copy[0], copy[1], copy[2], copy[3]]);
        let mut crc = flate2::Crc::new();
        crc.update(&copy[5..]);
        crc.sum() == expected
    }

    fn validate_boot_env(disk: &File) -> Result<()> {
        let mut copy = Box::new([0; ENV_BYTES]);
        let mut valid = false;
        for offset in ENV_OFFSETS {
            disk.read_exact_at(&mut *copy, offset)?;
            valid |= valid_env_copy(&copy);
        }
        if !valid {
            return Err(invalid("both U-Boot environment copies have an invalid CRC").into());
        }
        Ok(())
    }

    struct BootState {
        disk: PathBuf,
        config: NamedTempFile,
    }

    impl BootState {
        fn new(disk: PathBuf) -> Result<Self> {
            let mut config = NamedTempFile::new_in(RUN)?;
            for offset in ENV_OFFSETS {
                writeln!(config, "{} {offset:#x} {ENV_BYTES:#x}", disk.display())?;
            }
            Ok(Self { disk, config })
        }

        fn tool(&self, program: &str) -> Command {
            let mut tool = Command::new(program);
            tool.arg("-c")
                .arg(self.config.path())
                .args(["-f", DEFAULT_ENV]);
            tool
        }

        fn read(&self) -> Result<String> {
            validate_boot_env(&File::open(&self.disk)?)?;
            let output = self.tool("fw_printenv").output()?;
            if !output.status.success() || !output.stderr.is_empty() {
                return Err(format!(
                    "cannot read U-Boot environment: {}",
                    String::from_utf8_lossy(&output.stderr).trim()
                )
                .into());
            }
            Ok(String::from_utf8(output.stdout)?)
        }

        fn write(&self, changes: &[(&str, &str)]) -> Result<()> {
            let mut script = NamedTempFile::new_in(RUN)?;
            for (name, value) in changes {
                writeln!(script, "{name}={value}")?;
            }
            script.flush()?;
            command(self.tool("fw_setenv").arg("-s").arg(script.path()))?;
            let actual = self.read()?;
            let values: BTreeMap<_, _> = actual
                .lines()
                .filter_map(|line| line.split_once('='))
                .collect();
            if changes
                .iter()
                .any(|(name, value)| values.get(name).copied().unwrap_or("") != *value)
            {
                return Err(invalid("boot state readback failed").into());
            }
            Ok(())
        }
    }

    #[derive(Deserialize)]
    #[serde(deny_unknown_fields)]
    struct Manifest {
        size: u64,
        sha256: String,
    }

    fn copy_hash(mut source: impl Read, mut dest: impl Write, size: u64) -> io::Result<[u8; 32]> {
        let mut hash = Sha256::new();
        let mut left = size;
        let mut buffer = vec![0; BUFFER_BYTES];
        while left != 0 {
            let length = left.min(buffer.len() as u64) as usize;
            source.read_exact(&mut buffer[..length])?;
            hash.update(&buffer[..length]);
            dest.write_all(&buffer[..length])?;
            left -= length as u64;
        }
        Ok(hash.finalize().into())
    }

    fn validate_slot_readback(target: &Path, size: u64, expected: [u8; 32]) -> Result<()> {
        if copy_hash(File::open(target)?, io::sink(), size)? != expected {
            return Err(invalid("SD slot readback checksum mismatch").into());
        }
        Ok(())
    }

    fn write_slot(package: &Path, target: &Path, size: u64) -> Result<()> {
        let file = File::open(package)?;
        let metadata = file.metadata()?;
        if !metadata.is_file() || metadata.len() > size {
            return Err(invalid("unexpected system package size or type").into());
        }
        let mut archive = tar::Archive::new(BufReader::new(file.take(metadata.len())));
        let mut entries = archive.entries()?.raw(true);
        let manifest = entries
            .next()
            .transpose()?
            .ok_or(invalid("missing manifest"))?;
        if manifest.path_bytes() != MANIFEST
            || !manifest.header().entry_type().is_file()
            || manifest.size() > 1024
        {
            return Err(invalid("invalid system image manifest").into());
        }
        let manifest: Manifest = serde_json::from_reader(manifest)?;
        let mut expected = [0; 32];
        if manifest.size != size
            || !manifest
                .sha256
                .bytes()
                .all(|byte| byte.is_ascii_digit() || (b'a'..=b'f').contains(&byte))
            || hex::decode_to_slice(&manifest.sha256, &mut expected).is_err()
        {
            return Err(invalid("invalid image size or SHA-256").into());
        }
        let payload = entries
            .next()
            .transpose()?
            .ok_or(invalid("missing root filesystem"))?;
        if payload.path_bytes() != PAYLOAD
            || !payload.header().entry_type().is_file()
            || payload.size() > size
        {
            return Err(invalid("invalid compressed root filesystem").into());
        }

        let mut gzip = GzDecoder::new(BufReader::new(payload));
        // For block devices O_EXCL keeps another process from mounting the slot while writing.
        let mut dest = OpenOptions::new()
            .write(true)
            .custom_flags(libc::O_EXCL | libc::O_NOFOLLOW)
            .open(target)?;
        let is_block = dest.metadata()?.file_type().is_block_device();
        if copy_hash(&mut gzip, &mut dest, size)? != expected
            || gzip.read(&mut [0])? != 0
            || !gzip.into_inner().fill_buf()?.is_empty()
        {
            return Err(invalid("system payload size or checksum mismatch").into());
        }
        if entries.next().transpose()?.is_some() {
            return Err(invalid("unexpected trailing system package entry").into());
        }
        let mut tail = archive.into_inner();
        loop {
            let bytes = tail.fill_buf()?;
            if bytes.is_empty() {
                break;
            }
            if bytes.iter().any(|byte| *byte != 0) {
                return Err(invalid("unexpected data after system package entries").into());
            }
            let length = bytes.len();
            tail.consume(length);
        }
        dest.sync_all()?;
        drop(dest);
        if is_block {
            command(Command::new("blockdev").arg("--flushbufs").arg(target))?;
        }
        validate_slot_readback(target, size, expected)
    }

    fn safe_dir(path: &Path) -> Result<()> {
        match fs::symlink_metadata(path) {
            Ok(metadata) if metadata.is_dir() => Ok(()),
            Ok(_) => Err(invalid("target directory is a symlink or special file").into()),
            Err(error) if error.kind() == io::ErrorKind::NotFound => {
                fs::DirBuilder::new().mode(0o700).create(path)?;
                Ok(())
            }
            Err(error) => Err(error.into()),
        }
    }

    fn preserved_file(
        target: &Path,
        attributes: &fs::Metadata,
        write: impl FnOnce(&mut File) -> io::Result<()>,
    ) -> Result<()> {
        match fs::symlink_metadata(target) {
            Ok(metadata) if !metadata.is_file() => {
                return Err(invalid("target credential is a symlink or special file").into());
            }
            Ok(_) => (),
            Err(error) if error.kind() == io::ErrorKind::NotFound => (),
            Err(error) => return Err(error.into()),
        }
        let parent = target
            .parent()
            .ok_or(invalid("credential target has no directory"))?;
        let mut temp = NamedTempFile::new_in(parent)?;
        let file = temp.as_file_mut();
        write(file)?;
        // Use the managed temporary descriptor so ownership changes cannot follow a symlink.
        let owner = unsafe { libc::fchown(file.as_raw_fd(), attributes.uid(), attributes.gid()) };
        if owner != 0 {
            return Err(io::Error::last_os_error().into());
        }
        file.set_permissions(attributes.permissions())?;
        file.sync_all()?;
        temp.persist(target)?;
        File::open(parent)?.sync_all()?;
        Ok(())
    }

    fn merge_root_shadow(source: &str, target: &str) -> Result<String> {
        let mut records = source.lines().filter(|line| line.starts_with("root:"));
        let root = records
            .next()
            .ok_or(invalid("root credential is missing"))?;
        if records.next().is_some()
            || target
                .lines()
                .filter(|line| line.starts_with("root:"))
                .count()
                != 1
        {
            return Err(invalid("invalid root credential in shadow file").into());
        }
        let mut merged = String::new();
        for record in target.lines() {
            merged.push_str(if record.starts_with("root:") {
                root
            } else {
                record
            });
            merged.push('\n');
        }
        Ok(merged)
    }

    fn preserve_credentials(root: &Path) -> Result<()> {
        let etc = root.join("etc");
        safe_dir(&etc)?;
        let id = File::open("/etc/machine-id")?;
        preserved_file(&etc.join("machine-id"), &id.metadata()?, |dest| {
            io::copy(&mut &id, dest).map(|_| ())
        })?;

        let source = Path::new("/etc/shadow");
        let target = etc.join("shadow");
        let target_shadow = OpenOptions::new()
            .read(true)
            .custom_flags(libc::O_NOFOLLOW | libc::O_NONBLOCK)
            .open(&target)?;
        let shadow_metadata = target_shadow.metadata()?;
        if !shadow_metadata.is_file() || shadow_metadata.len() > BUFFER_BYTES as u64 {
            return Err(invalid("target shadow is not a regular file").into());
        }
        let mut image_shadow = String::new();
        target_shadow
            .take(BUFFER_BYTES as u64)
            .read_to_string(&mut image_shadow)?;
        let merged = merge_root_shadow(&fs::read_to_string(source)?, &image_shadow)?;
        preserved_file(&target, &fs::metadata(source)?, |dest| {
            dest.write_all(merged.as_bytes())
        })?;

        let source = Path::new("/root/.ssh/authorized_keys");
        match File::open(source) {
            Ok(keys) => {
                safe_dir(&root.join("root"))?;
                let ssh = root.join("root/.ssh");
                safe_dir(&ssh)?;
                preserved_file(&ssh.join("authorized_keys"), &keys.metadata()?, |dest| {
                    io::copy(&mut &keys, dest).map(|_| ())
                })?;
            }
            Err(error) if error.kind() == io::ErrorKind::NotFound => {}
            Err(error) => return Err(error.into()),
        }
        Ok(())
    }

    fn preserve_login(target: &Path) -> Result<()> {
        let mount = TempDir::new_in(RUN)?;
        command(
            Command::new("mount")
                .args(["-t", "ext4", "-o", "nosuid,nodev,noexec"])
                .arg(target)
                .arg(mount.path()),
        )?;
        let result = preserve_credentials(mount.path());
        let unmount = command(Command::new("umount").arg(mount.path()));
        if unmount.is_err() {
            // TempDir must not recursively remove the contents of a mounted slot.
            let _ = mount.keep();
        }
        result.and(unmount)
    }

    fn prepare_apps() -> Result<()> {
        let release = Uuid::parse_str(fs::read_to_string("/etc/kvmpanel-system-id")?.trim())?;
        let data = Path::new("/data/kvmd");
        let source = data.join("app-sets");
        let apps = data.join("apps");
        safe_dir(data)?;
        safe_dir(&source)?;
        let source = source.join(release.to_string());
        safe_dir(&source)?;
        safe_dir(&apps)?;
        if mount_field_matches(&mountinfo()?, 4, apps.as_os_str().as_encoded_bytes()) {
            let actual = fs::metadata(&apps)?;
            let expected = fs::metadata(&source)?;
            if (actual.dev(), actual.ino()) != (expected.dev(), expected.ino()) {
                return Err(invalid("app directory is bound to a different release").into());
            }
            return Ok(());
        }
        command(Command::new("mount").arg("--bind").arg(source).arg(apps))
    }

    fn healthy() -> Result<()> {
        let mut check = NamedTempFile::new_in(DATA)?;
        check.write_all(b"ok")?;
        check.as_file().sync_all()?;

        let mut socket = connect_panel()?;
        socket.set_write_timeout(Some(Duration::from_secs(3)))?;
        socket.write_all(b"{\"t\":\"get_config\",\"id\":1}\n")?;
        let mut messages = BufReader::new(socket);
        let mut message = Vec::new();
        let deadline = Instant::now() + Duration::from_secs(3);
        for _ in 0..30 {
            message.clear();
            if !read_panel_line(&mut messages, &mut message, deadline)? {
                break;
            }
            let reply: serde_json::Value = serde_json::from_slice(&message)?;
            if reply["t"] == "result" && reply["id"] == 1 && reply["ok"] == true {
                return Ok(());
            }
        }
        Err(invalid("KVM service did not answer the local configuration request").into())
    }

    fn connect_panel() -> io::Result<UnixStream> {
        // Linux reports EAGAIN for a full AF_UNIX listen queue in nonblocking mode.
        let raw = unsafe {
            libc::socket(
                libc::AF_UNIX,
                libc::SOCK_STREAM | libc::SOCK_CLOEXEC | libc::SOCK_NONBLOCK,
                0,
            )
        };
        if raw < 0 {
            return Err(io::Error::last_os_error());
        }
        // Transfer ownership immediately, so every error path closes the socket.
        let fd = unsafe { OwnedFd::from_raw_fd(raw) };
        let mut address = libc::sockaddr_un {
            sun_family: libc::AF_UNIX as libc::sa_family_t,
            sun_path: [0; 108],
        };
        for (dest, byte) in address.sun_path.iter_mut().zip(b"/run/kvmd/panel.sock") {
            *dest = *byte as libc::c_char;
        }
        let result = unsafe {
            libc::connect(
                fd.as_raw_fd(),
                (&address as *const libc::sockaddr_un).cast(),
                std::mem::size_of_val(&address) as libc::socklen_t,
            )
        };
        if result != 0 {
            return Err(io::Error::last_os_error());
        }
        let stream = UnixStream::from(fd);
        stream.set_nonblocking(false)?;
        Ok(stream)
    }

    fn read_panel_line(
        reader: &mut BufReader<UnixStream>,
        line: &mut Vec<u8>,
        deadline: Instant,
    ) -> io::Result<bool> {
        loop {
            let remaining = deadline.saturating_duration_since(Instant::now());
            if remaining.is_zero() {
                return Err(io::Error::new(
                    io::ErrorKind::TimedOut,
                    "KVM health request timed out",
                ));
            }
            reader.get_ref().set_read_timeout(Some(remaining))?;
            let data = reader.fill_buf()?;
            if data.is_empty() {
                return Ok(false);
            }
            let newline = data.iter().position(|byte| *byte == b'\n');
            let length = newline.map_or(data.len(), |index| index + 1);
            if line.len() + length > BUFFER_BYTES {
                return Err(invalid("KVM health reply is too large"));
            }
            line.extend_from_slice(&data[..length]);
            reader.consume(length);
            if newline.is_some() {
                return Ok(true);
            }
        }
    }

    fn reboot_trial(error: impl std::fmt::Display) -> Result<()> {
        if let Err(reboot_error) = command(Command::new("systemctl").args(["--no-block", "reboot"]))
        {
            return Err(format!("trial failed: {error}; reboot failed: {reboot_error}").into());
        }
        Err(format!("trial failed, returning to previous slot: {error}").into())
    }

    fn release_trial_watchdog() -> io::Result<()> {
        match File::options().write(true).open("/dev/watchdog0") {
            // A running service owns it, so leave management to that service.
            Err(error) if error.raw_os_error() == Some(libc::EBUSY) => Ok(()),
            Err(error) => Err(error),
            Ok(mut watchdog) => watchdog.write_all(b"V"),
        }
    }

    fn finish_trial_watchdog(armed: bool) {
        if armed {
            if let Err(error) = release_trial_watchdog() {
                eprintln!("system update: cannot release trial watchdog: {error}");
            }
        }
    }

    fn confirm(running: u8, state: &BootState, trial: &Trial, armed: bool) -> Result<()> {
        match trial.boot_action(running) {
            BootAction::Keep if !armed => Ok(()),
            BootAction::Keep if trial.active == running && trial.pending.is_none() => {
                finish_trial_watchdog(armed);
                Ok(())
            }
            BootAction::Keep | BootAction::ClearFailed if armed => {
                reboot_trial("armed watchdog has no matching trial")
            }
            BootAction::Keep => Ok(()),
            BootAction::ClearFailed => state.write(&[("kv_pending", "")]),
            BootAction::Confirm => {
                let deadline = Instant::now() + Duration::from_secs(60);
                loop {
                    match healthy() {
                        Ok(()) => break,
                        Err(error) if Instant::now() >= deadline => {
                            return reboot_trial(error);
                        }
                        Err(_) => thread::sleep(Duration::from_secs(2)),
                    }
                }
                if let Err(error) = state.write(&[
                    ("kv_active", &running.to_string()),
                    ("kv_try", ""),
                    ("kv_pending", ""),
                ]) {
                    // If the write completed but readback did not, restore the old
                    // active slot before rebooting.
                    if let Err(restore_error) = state.write(&[
                        ("kv_active", &trial.active.to_string()),
                        ("kv_try", ""),
                        ("kv_pending", ""),
                    ]) {
                        eprintln!("system update: cannot restore boot state: {restore_error}");
                    }
                    return reboot_trial(error);
                }
                finish_trial_watchdog(armed);
                if let Err(error) =
                    command(Command::new("/usr/sbin/kvmd").arg("--check-system-stc"))
                {
                    eprintln!("system update: cannot check STC8 firmware: {error}");
                }
                Ok(())
            }
        }
    }

    fn is_trial_boot() -> io::Result<bool> {
        Ok(fs::read_to_string("/proc/cmdline")?
            .split_ascii_whitespace()
            .any(|argument| argument == TRIAL_WATCHDOG))
    }

    fn confirm_boot() -> Result<()> {
        let armed = is_trial_boot()?;
        let initial = (|| -> Result<_> {
            let slots = partitions()?;
            let state = BootState::new(slots.disk)?;
            let trial = Trial::read(&state.read()?)?;
            Ok((slots.active, state, trial))
        })();
        match initial {
            Ok((running, state, trial)) => {
                confirm(running, &state, &trial, armed)?;
                let held = Path::new(RUN).join("usb-trial");
                if armed && held.try_exists()? {
                    fs::rename(held, Path::new(RUN).join("start-usb"))?;
                }
                Ok(())
            }
            Err(error) if armed => reboot_trial(error),
            Err(error) => Err(error),
        }
    }

    pub fn run() -> Result<()> {
        let mut args = std::env::args_os().skip(1);
        let usage = "usage: kvmpanel-system-update PACKAGE | confirm | prepare-apps | check-app";
        let argument = args.next().ok_or(invalid(usage))?;
        if args.next().is_some() {
            return Err(invalid(usage).into());
        }

        safe_dir(Path::new(RUN))?;
        let lock = OpenOptions::new()
            .write(true)
            .create(true)
            .truncate(false)
            .mode(0o600)
            .custom_flags(libc::O_NOFOLLOW)
            .open(Path::new(RUN).join("system.lock"))?;
        // The lock must remain open until the inactive-slot write and boot-state commit finish.
        lock.try_lock()?;

        if argument == OsStr::new("confirm") {
            return confirm_boot();
        }
        let slots = partitions()?;
        if argument == OsStr::new("prepare-apps") {
            // This unit runs before kvmd; keep USB detached until the trial succeeds.
            if is_trial_boot()? {
                let trial = Trial::read(&BootState::new(slots.disk)?.read()?)?;
                if trial.boot_action(slots.active) == BootAction::Confirm {
                    fs::write(Path::new(RUN).join("usb-trial"), b"")?;
                }
            }
            return prepare_apps();
        }
        let state = BootState::new(slots.disk)?;
        let trial = Trial::read(&state.read()?)?;
        if trial.active != slots.active || trial.pending.is_some() || trial.retry.is_some() {
            return Err(invalid("a system trial is pending or root is not the active slot").into());
        }
        if argument == OsStr::new("check-app") {
            return Ok(());
        }
        let target_id = device_id(fs::metadata(&slots.target)?.rdev());
        if mount_field_matches(&mountinfo()?, 2, target_id.as_bytes()) {
            return Err(invalid("inactive slot is mounted").into());
        }
        // App activation uses the same flock on the bound release directory.
        let apps = Path::new("/data/kvmd/apps");
        let apps_lock = OpenOptions::new()
            .read(true)
            .custom_flags(libc::O_DIRECTORY | libc::O_NOFOLLOW)
            .open(apps)?;
        apps_lock.try_lock()?;
        if apps.join("pending.json").try_exists()? {
            return Err(invalid("an application trial is pending").into());
        }
        write_slot(Path::new(&argument), &slots.target, SLOT_BYTES)?;
        preserve_login(&slots.target)?;
        let target = (3 - slots.active).to_string();
        state.write(&[("kv_pending", &target), ("kv_try", &target)])
    }

    #[cfg(test)]
    mod tests {
        use super::*;
        use flate2::write::GzEncoder;
        use flate2::Compression;

        fn bundle(path: &Path, contents: &[u8], digest: &[u8], extra: bool) -> Result<()> {
            let mut encoder = GzEncoder::new(Vec::new(), Compression::fast());
            encoder.write_all(contents)?;
            let compressed = encoder.finish()?;
            let metadata = serde_json::to_vec(&serde_json::json!({
                "size": 65536,
                "sha256": hex::encode(digest),
            }))?;
            let mut archive = tar::Builder::new(File::create(path)?);
            for (name, bytes) in [
                (MANIFEST, metadata.as_slice()),
                (PAYLOAD, compressed.as_slice()),
            ] {
                let mut header = tar::Header::new_ustar();
                header.set_size(bytes.len() as u64);
                header.set_mode(0o600);
                archive.append_data(&mut header, std::str::from_utf8(name)?, bytes)?;
            }
            if extra {
                let mut header = tar::Header::new_ustar();
                header.set_size(0);
                archive.append_data(&mut header, "unexpected", io::empty())?;
            }
            archive.finish()?;
            Ok(())
        }

        #[test]
        fn checks_inactive_slot_readback_and_rejects_corrupt_input() -> Result<()> {
            let dir = TempDir::new()?;
            let archive = dir.path().join("bundle");
            let target = dir.path().join("target");
            let image = vec![0xab; 65536];
            let size = image.len() as u64;
            let hash = Sha256::digest(&image);
            File::create(&target)?.set_len(size)?;
            bundle(&archive, &image, &hash, false)?;
            write_slot(&archive, &target, size)?;
            assert_eq!(fs::read(&target)?, image);
            File::options()
                .write(true)
                .open(&target)?
                .write_all_at(b"bad", 25)?;
            assert!(validate_slot_readback(&target, size, hash.into()).is_err());

            bundle(&archive, &image, &[0; 32], false)?;
            assert!(write_slot(&archive, &target, size).is_err());
            bundle(&archive, &image[..image.len() - 1], &hash, false)?;
            assert!(write_slot(&archive, &target, size).is_err());
            let mut oversized = image.clone();
            oversized.push(0);
            bundle(&archive, &oversized, &hash, false)?;
            assert!(write_slot(&archive, &target, size).is_err());
            bundle(&archive, &image, &hash, true)?;
            assert!(write_slot(&archive, &target, size).is_err());
            bundle(&archive, &image, &hash, false)?;
            OpenOptions::new()
                .append(true)
                .open(archive.clone())?
                .write_all(b"bad")?;
            assert!(write_slot(&archive, &target, size).is_err());
            Ok(())
        }

        #[test]
        fn rejects_a_corrupt_gzip_crc_even_when_uncompressed_sha_matches() -> Result<()> {
            let dir = TempDir::new()?;
            let archive = dir.path().join("bundle");
            let target = dir.path().join("target");
            let image = vec![0x4b; 65536];
            let size = image.len() as u64;
            File::create(&target)?.set_len(size)?;
            bundle(&archive, &image, &Sha256::digest(&image), false)?;

            let mut entries = tar::Archive::new(File::open(&archive)?);
            let payload = entries
                .entries()?
                .nth(1)
                .ok_or(invalid("missing test payload"))??;
            // The first four bytes of the gzip trailer are the payload CRC32.
            let crc_offset = payload.raw_file_position() + payload.size() - 8;
            let archive_edit = OpenOptions::new().read(true).write(true).open(&archive)?;
            let mut crc_byte = [0];
            archive_edit.read_exact_at(&mut crc_byte, crc_offset)?;
            crc_byte[0] ^= 1;
            archive_edit.write_all_at(&crc_byte, crc_offset)?;
            assert!(write_slot(&archive, &target, size).is_err());
            assert_eq!(fs::read(&target)?, image);
            Ok(())
        }

        #[test]
        fn redundant_env_uses_other_copy_after_an_interrupted_write() -> Result<()> {
            let disk = tempfile::tempfile()?;
            disk.set_len(ENV_OFFSETS[1] + ENV_BYTES as u64)?;
            assert!(validate_boot_env(&disk).is_err());
            let mut copy = [0; ENV_BYTES];
            copy[5..17].copy_from_slice(b"kv_active=1\0");
            let mut crc = flate2::Crc::new();
            crc.update(&copy[5..]);
            copy[..4].copy_from_slice(&crc.sum().to_le_bytes());
            disk.write_all_at(&copy, ENV_OFFSETS[0])?;
            validate_boot_env(&disk)?;
            disk.write_all_at(&copy, ENV_OFFSETS[1])?;
            disk.write_all_at(b"bad", ENV_OFFSETS[0] + 5)?;
            validate_boot_env(&disk)?;
            disk.write_all_at(b"bad", ENV_OFFSETS[1] + 5)?;
            assert!(validate_boot_env(&disk).is_err());
            Ok(())
        }

        #[test]
        fn system_trial_commits_only_after_uboot_consumes_the_attempt() -> Result<()> {
            let idle = Trial::read("kv_active=1\n")?;
            assert_eq!(idle.boot_action(1), BootAction::Keep);
            let scheduled = Trial::read("kv_active=1\nkv_pending=2\nkv_try=2\n")?;
            assert_eq!(scheduled.boot_action(1), BootAction::Keep);
            assert_eq!(scheduled.boot_action(2), BootAction::Keep);
            let attempted = Trial::read("kv_active=1\nkv_pending=2\n")?;
            assert_eq!(attempted.boot_action(1), BootAction::ClearFailed);
            assert_eq!(attempted.boot_action(2), BootAction::Confirm);
            assert!(Trial::read("kv_active=1\nkv_pending=2\nkv_try=1\n").is_err());
            assert!(Trial::read("kv_active=1\nkv_pending=1\n").is_err());
            Ok(())
        }

        #[test]
        fn keeps_only_active_root_credential_and_recognizes_same_device_binds() -> Result<()> {
            let source = "root:old:1:2:3:4:5:6:7\nskipped:old:1:2:3:4:5:6:7\n";
            let target = "root:new:1:2:3:4:5:6:7\npackage:new:1:2:3:4:5:6:7\n";
            assert_eq!(
                merge_root_shadow(source, target)?,
                "root:old:1:2:3:4:5:6:7\npackage:new:1:2:3:4:5:6:7\n"
            );
            let mount = b"7 5 179:3 / /data rw - ext4 /dev/mmcblk0p3 rw\n\
                          8 7 179:3 /kvmd/app-sets/old /data/kvmd/apps rw - ext4 /dev/mmcblk0p3 rw\n";
            assert!(mount_field_matches(mount, 4, b"/data/kvmd/apps"));
            assert!(!mount_field_matches(mount, 4, b"/data/kvmd/apps/wrong"));
            Ok(())
        }
    }
}
