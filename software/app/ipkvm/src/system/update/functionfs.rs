//! USB endpoint I/O used by the separate maintenance worker.
use super::usb_descriptors::write_descriptors;
use std::{
    fs::{self, File, OpenOptions},
    io::{self, Read, Write},
    os::{fd::AsRawFd, unix::fs::OpenOptionsExt},
    path::Path,
    sync::{
        atomic::{AtomicBool, Ordering},
        Arc,
    },
    thread::{self, JoinHandle},
    time::{Duration, Instant},
};

const ENABLE: u8 = 2;
const UNBIND: u8 = 1;
const DISABLE: u8 = 3;
const SETUP: u8 = 4;
const EP_DESC: libc::Ioctl = libc::_IOR::<[u8; 9]>(b'g' as u32, 130);
// MUSB has no scatter/gather for this FunctionFS path. Avoid requesting a
// full protocol frame from the kernel as one physically contiguous buffer.
const READ_REQUEST: usize = 16 * 1024;

fn io_result(status: libc::c_int) -> io::Result<()> {
    if status < 0 {
        return Err(io::Error::last_os_error());
    }
    Ok(())
}

fn event(ep0: &mut File, wait: Duration) -> io::Result<Option<u8>> {
    let mut entry = libc::pollfd {
        fd: ep0.as_raw_fd(),
        events: libc::POLLIN,
        revents: 0,
    };
    let status = unsafe { libc::poll(&mut entry, 1, wait.as_millis().max(1) as libc::c_int) };
    io_result(status)?;
    if status == 0 {
        return Ok(None);
    }
    if entry.revents & libc::POLLIN == 0 {
        return Err(io::ErrorKind::BrokenPipe.into());
    }
    // usb_functionfs_event is a packed 8-byte setup, one type byte, 3 padding bytes.
    let mut bytes = [0; 12];
    match ep0.read(&mut bytes) {
        Ok(12) => {}
        Err(err) if err.kind() == io::ErrorKind::WouldBlock => return Ok(None),
        Ok(_) => return Err(io::ErrorKind::UnexpectedEof.into()),
        Err(err) => return Err(err),
    }
    if bytes[8] == SETUP {
        // The composite driver handles enumeration and Microsoft OS requests.
        // Stall an unimplemented interface request via the opposite data direction.
        let fd = ep0.as_raw_fd();
        unsafe {
            if bytes[0] & 0x80 == 0 {
                libc::write(fd, std::ptr::null(), 0);
            } else {
                libc::read(fd, std::ptr::null_mut(), 0);
            }
        }
    }
    Ok(Some(bytes[8]))
}

extern "C" fn wake_io(_: libc::c_int) {}

struct IoTimer(libc::timer_t);

impl IoTimer {
    fn new() -> io::Result<Self> {
        let mut action: libc::sigaction = unsafe { std::mem::zeroed() };
        action.sa_sigaction = wake_io as *const () as libc::sighandler_t;
        unsafe { libc::sigemptyset(&mut action.sa_mask) };
        io_result(unsafe { libc::sigaction(libc::SIGALRM, &action, std::ptr::null_mut()) })?;
        let mut notification: libc::sigevent = unsafe { std::mem::zeroed() };
        notification.sigev_notify = libc::SIGEV_THREAD_ID;
        notification.sigev_signo = libc::SIGALRM;
        notification.sigev_notify_thread_id = unsafe { libc::gettid() };
        let mut timer = std::ptr::null_mut();
        io_result(unsafe {
            libc::timer_create(libc::CLOCK_MONOTONIC, &mut notification, &mut timer)
        })?;
        Ok(Self(timer))
    }

    fn set(&self, delay: Duration) -> io::Result<()> {
        // A repeated wake covers the race between expiry and a blocking syscall.
        let timer = libc::itimerspec {
            it_value: libc::timespec {
                tv_sec: delay.as_secs() as _,
                tv_nsec: delay.subsec_nanos() as _,
            },
            it_interval: libc::timespec {
                tv_sec: 0,
                tv_nsec: 100_000_000,
            },
        };
        io_result(unsafe { libc::timer_settime(self.0, 0, &timer, std::ptr::null_mut()) })
    }

    fn during(
        &self,
        timeout: Duration,
        operation: impl FnOnce() -> io::Result<()>,
    ) -> io::Result<()> {
        if timeout.is_zero() {
            return Err(io::ErrorKind::TimedOut.into());
        }
        self.set(timeout)?;
        let result = operation();
        self.set(Duration::ZERO)?;
        if result
            .as_ref()
            .is_err_and(|err| err.kind() == io::ErrorKind::Interrupted)
        {
            return Err(io::ErrorKind::TimedOut.into());
        }
        result
    }
}

impl Drop for IoTimer {
    fn drop(&mut self) {
        unsafe { libc::timer_delete(self.0) };
    }
}

pub(super) struct Endpoints {
    _ep0: File,
    output: File,
    input: File,
    connected: Arc<AtomicBool>,
    monitor: Option<JoinHandle<()>>,
    timer: IoTimer,
}

impl Endpoints {
    pub(super) fn open(ffs: &Path, ready: &Path, deadline: Instant) -> io::Result<Self> {
        let mut ep0 = OpenOptions::new()
            .read(true)
            .write(true)
            .custom_flags(libc::O_NONBLOCK)
            .open(ffs.join("ep0"))?;
        write_descriptors(&mut ep0)?;
        let output = OpenOptions::new()
            .read(true)
            .custom_flags(libc::O_NONBLOCK)
            .open(ffs.join("ep1"))?;
        let input = OpenOptions::new()
            .write(true)
            .custom_flags(libc::O_NONBLOCK)
            .open(ffs.join("ep2"))?;
        let timer = IoTimer::new()?;
        fs::write(ready, b"ready\n")?;
        loop {
            let remaining = deadline.saturating_duration_since(Instant::now());
            if remaining.is_zero() {
                return Err(io::ErrorKind::TimedOut.into());
            }
            match event(&mut ep0, remaining)? {
                Some(ENABLE) => break,
                Some(UNBIND) => return Err(io::ErrorKind::BrokenPipe.into()),
                _ => {}
            }
        }
        let connected = Arc::new(AtomicBool::new(true));
        let connection = connected.clone();
        let mut event_reader = ep0.try_clone()?;
        let monitor = thread::Builder::new()
            .name("usb-update-control".into())
            .spawn(move || {
                while connection.load(Ordering::Acquire) {
                    match event(&mut event_reader, Duration::from_millis(100)) {
                        Ok(Some(DISABLE | UNBIND)) | Err(_) => break,
                        _ => {}
                    }
                }
                connection.store(false, Ordering::Release);
            })?;
        Ok(Self {
            _ep0: ep0,
            output,
            input,
            connected,
            monitor: Some(monitor),
            timer,
        })
    }

    pub(super) fn high_speed(&self) -> io::Result<bool> {
        let mut desc = [0u8; 9];
        let fd = self.output.as_raw_fd();
        io_result(unsafe { libc::ioctl(fd, EP_DESC, desc.as_mut_ptr()) })?;
        Ok(u16::from_le_bytes([desc[4], desc[5]]) == 512)
    }

    pub(super) fn receive(&mut self, bytes: &mut [u8], timeout: Duration) -> io::Result<()> {
        let output = &mut self.output;
        let connected = &self.connected;
        self.timer.during(timeout, || {
            for request in bytes.chunks_mut(READ_REQUEST) {
                if !connected.load(Ordering::Acquire) {
                    return Err(io::ErrorKind::BrokenPipe.into());
                }
                if output.read(request)? != request.len() {
                    return Err(io::Error::new(
                        io::ErrorKind::UnexpectedEof,
                        "short USB OUT request",
                    ));
                }
            }
            Ok(())
        })
    }

    pub(super) fn send(&mut self, bytes: &[u8], timeout: Duration) -> io::Result<()> {
        if !self.connected.load(Ordering::Acquire) {
            return Err(io::ErrorKind::BrokenPipe.into());
        }
        let input = &mut self.input;
        self.timer.during(timeout, || {
            if input.write(bytes)? != bytes.len() {
                return Err(io::ErrorKind::WriteZero.into());
            }
            Ok(())
        })
    }
}

impl Drop for Endpoints {
    fn drop(&mut self) {
        self.connected.store(false, Ordering::Release);
        if let Some(thread) = self.monitor.take() {
            let _ = thread.join();
        }
    }
}

#[cfg(test)]
mod tests {
    use super::*;
    use std::os::unix::net::UnixStream;

    #[test]
    fn endpoint_deadline_interrupts_a_blocking_read() {
        let (mut receive, _send) = UnixStream::pair().unwrap();
        receive
            .set_read_timeout(Some(Duration::from_secs(1)))
            .unwrap();
        let timer = IoTimer::new().unwrap();
        let error = timer
            .during(Duration::from_millis(50), || {
                receive.read(&mut [0]).map(|_| ())
            })
            .unwrap_err();
        assert_eq!(error.kind(), io::ErrorKind::TimedOut);
    }
}
