//! File descriptors, pipes, virtual files, and Windows console TTY handling.

use std::collections::{BTreeMap, VecDeque};
use std::ffi::c_void;
use std::fs::{File, OpenOptions};
use std::io::{Read, Seek, SeekFrom, Write};
use std::os::windows::fs::OpenOptionsExt;
use std::path::PathBuf;
use std::sync::{Arc, Condvar, Mutex, Weak};
use std::time::{Duration, Instant};

use super::fb::FbState;
use super::vfs::{io_to_errno, DirEntryItem};

const STD_INPUT_HANDLE: u32 = (-10i32) as u32;
const STD_OUTPUT_HANDLE: u32 = (-11i32) as u32;
const STD_ERROR_HANDLE: u32 = (-12i32) as u32;

const ENABLE_PROCESSED_INPUT: u32 = 0x0001;
const ENABLE_LINE_INPUT: u32 = 0x0002;
const ENABLE_ECHO_INPUT: u32 = 0x0004;
const ENABLE_VIRTUAL_TERMINAL_INPUT: u32 = 0x0200;

const FILE_FLAG_BACKUP_SEMANTICS: u32 = 0x0200_0000;
const PAGE_READWRITE: u32 = 0x04;
const FILE_MAP_ALL_ACCESS: u32 = 0x000F_001F;
const INVALID_HANDLE_VALUE: *mut c_void = (-1isize) as *mut c_void;

pub const ASHMEM_SET_NAME: u64 = 0x4100_7701;
pub const ASHMEM_GET_NAME: u64 = 0x8100_7702;
pub const ASHMEM_SET_SIZE: u64 = 0x4008_7703;
pub const ASHMEM_GET_SIZE: u64 = 0x0000_7704;
pub const ASHMEM_PIN: u64 = 0x4008_7707;
pub const ASHMEM_UNPIN: u64 = 0x4008_7708;

pub const BINDER_WRITE_READ: u64 = 0xc030_6201;
pub const BINDER_SET_MAX_THREADS: u64 = 0x4004_6205;
pub const BINDER_SET_CONTEXT_MGR: u64 = 0x4004_6207;
pub const BINDER_THREAD_EXIT: u64 = 0x4004_6208;
pub const BINDER_VERSION: u64 = 0xc004_6209;
pub const BINDER_SET_CONTEXT_MGR_EXT: u64 = 0x4018_620d;
pub const BINDER_ENABLE_ONEWAY_SPAM_DETECTION: u64 = 0x4004_6210;

pub const BC_TRANSACTION: u32 = 0x4040_6300;
pub const BC_REPLY: u32 = 0x4040_6301;
pub const BC_FREE_BUFFER: u32 = 0x4008_6303;
pub const BC_TRANSACTION_SG: u32 = 0x4048_6311;
pub const BR_REPLY: u32 = 0x8040_7203;
pub const BR_DEAD_REPLY: u32 = 0x7205;
pub const BR_TRANSACTION_COMPLETE: u32 = 0x7206;
pub const BR_NOOP: u32 = 0x720c;
pub const BR_FAILED_REPLY: u32 = 0x7211;
pub const TF_ONE_WAY: u32 = 0x1;
pub const PING_TRANSACTION: u32 = 0x5f50_4e47;
pub const BINDER_TYPE_BINDER: u32 = 0x7362_2a85;
pub const BINDER_TYPE_HANDLE: u32 = 0x7368_2a85;
/// `flat_binder_object` carrying an fd (`Parcel::writeFileDescriptor`).
pub const BINDER_TYPE_FD: u32 = 0x6664_2a85;
/// `IBinder.SHELL_COMMAND_TRANSACTION` (`"_CMD"`). `am` does not print its own
/// usage text: it writes argv into a parcel together with its stdin/stdout/stderr
/// fds and asks the service to run the command, so the text on the terminal is
/// produced by the service side.
pub const SHELL_COMMAND_TRANSACTION: u32 = 0x5f43_4d44;

// Termios flags (Linux ARM64)
pub const ICRNL: u32 = 0x0100;
pub const ICANON: u32 = 0x0002;
pub const ECHO: u32 = 0x0008;
pub const ISIG: u32 = 0x0001;

pub const TCGETS: u64 = 0x5401;
pub const TCSETS: u64 = 0x5402;
pub const TCSETSW: u64 = 0x5403;
pub const TCSETSF: u64 = 0x5404;
pub const TIOCGPGRP: u64 = 0x540F;
pub const TIOCSPGRP: u64 = 0x5410;
pub const TIOCGWINSZ: u64 = 0x5413;
pub const TIOCSWINSZ: u64 = 0x5414;
pub const FIONREAD: u64 = 0x541B;
pub const FIONBIO: u64 = 0x5421;

pub const POLLIN: i16 = 0x0001;
pub const POLLOUT: i16 = 0x0004;
pub const POLLERR: i16 = 0x0008;
pub const POLLHUP: i16 = 0x0010;

#[repr(C)]
#[derive(Default)]
struct Coord {
    x: i16,
    y: i16,
}

#[repr(C)]
#[derive(Default)]
struct SmallRect {
    left: i16,
    top: i16,
    right: i16,
    bottom: i16,
}

#[repr(C)]
#[derive(Default)]
struct ConsoleScreenBufferInfo {
    size: Coord,
    cursor: Coord,
    attrs: u16,
    window: SmallRect,
    max_window_size: Coord,
}

#[link(name = "kernel32")]
extern "system" {
    fn GetStdHandle(which: u32) -> *mut c_void;
    fn SetConsoleMode(handle: *mut c_void, mode: u32) -> i32;
    fn GetConsoleScreenBufferInfo(handle: *mut c_void, info: *mut ConsoleScreenBufferInfo) -> i32;
    fn GetNumberOfConsoleInputEvents(handle: *mut c_void, count: *mut u32) -> i32;
    fn PeekNamedPipe(
        handle: *mut c_void,
        buf: *mut u8,
        len: u32,
        read: *mut u32,
        avail: *mut u32,
        left: *mut u32,
    ) -> i32;
    fn ReadFile(
        handle: *mut c_void,
        buf: *mut u8,
        len: u32,
        read: *mut u32,
        overlapped: *mut c_void,
    ) -> i32;
    fn WriteFile(
        handle: *mut c_void,
        buf: *const u8,
        len: u32,
        written: *mut u32,
        overlapped: *mut c_void,
    ) -> i32;
    fn CreateFileMappingW(
        file: *mut c_void,
        sa: *mut c_void,
        protect: u32,
        max_high: u32,
        max_low: u32,
        name: *const u16,
    ) -> *mut c_void;
    fn MapViewOfFile(
        mapping: *mut c_void,
        access: u32,
        off_high: u32,
        off_low: u32,
        bytes: usize,
    ) -> *mut u8;
    fn UnmapViewOfFile(base: *const u8) -> i32;
    fn CloseHandle(handle: *mut c_void) -> i32;
}

#[derive(Clone)]
pub struct TtyState {
    /// Linux ARM64 kernel `struct termios` (`asm-generic/termbits.h`):
    /// c_iflag(4) + c_oflag(4) + c_cflag(4) + c_lflag(4) + c_line(1) + c_cc[19](19) = 36 bytes.
    pub termios: [u8; 36],
    pub fg_pgid: i32,
    pub is_console: bool,
    pub last_was_cr: bool,
}

impl TtyState {
    pub fn default_termios() -> [u8; 36] {
        let mut t = [0u8; 36];
        let c_iflag: u32 = 0x0500; // ICRNL | IXON
        let c_oflag: u32 = 0x0005; // OPOST | ONLCR
        let c_cflag: u32 = 0x00bf; // B38400 | CS8 | CREAD
        let c_lflag: u32 = 0x8a3b; // ISIG | ICANON | ECHO | ECHOE | ECHOK | ECHOCTL | ECHOKE | IEXTEN
        t[0..4].copy_from_slice(&c_iflag.to_le_bytes());
        t[4..8].copy_from_slice(&c_oflag.to_le_bytes());
        t[8..12].copy_from_slice(&c_cflag.to_le_bytes());
        t[12..16].copy_from_slice(&c_lflag.to_le_bytes());
        // c_cc
        t[17 + 0] = 3;   // VINTR
        t[17 + 1] = 28;  // VQUIT
        t[17 + 2] = 127; // VERASE
        t[17 + 3] = 21;  // VKILL
        t[17 + 4] = 4;   // VEOF
        t[17 + 5] = 0;   // VTIME
        t[17 + 6] = 1;   // VMIN
        t[17 + 8] = 17;  // VSTART
        t[17 + 9] = 19;  // VSTOP
        t[17 + 10] = 26; // VSUSP
        t[17 + 12] = 18; // VREPRINT
        t[17 + 14] = 23; // VWERASE
        t[17 + 15] = 22; // VLNEXT
        t
    }

    fn new(is_console: bool) -> Self {
        TtyState {
            termios: Self::default_termios(),
            fg_pgid: 100,
            is_console,
            last_was_cr: false,
        }
    }

    pub fn c_iflag(&self) -> u32 {
        u32::from_le_bytes(self.termios[0..4].try_into().unwrap())
    }

    pub fn c_lflag(&self) -> u32 {
        u32::from_le_bytes(self.termios[12..16].try_into().unwrap())
    }

    pub fn apply_console_mode(&self) {
        if !self.is_console {
            return;
        }
        let h = unsafe { GetStdHandle(STD_INPUT_HANDLE) };
        let Some(mut mode) = super::get_console_mode(h) else {
            return;
        };
        let lflag = self.c_lflag();
        mode |= ENABLE_VIRTUAL_TERMINAL_INPUT;
        if (lflag & ICANON) != 0 {
            mode |= ENABLE_LINE_INPUT;
        } else {
            mode &= !ENABLE_LINE_INPUT;
        }
        if (lflag & ECHO) != 0 {
            mode |= ENABLE_ECHO_INPUT;
        } else {
            mode &= !ENABLE_ECHO_INPUT;
        }
        if (lflag & ISIG) != 0 && (lflag & ICANON) != 0 {
            mode |= ENABLE_PROCESSED_INPUT;
        } else {
            // In raw shell editline mode let BusyBox handle Ctrl+C / Ctrl+D directly.
            mode &= !ENABLE_PROCESSED_INPUT;
        }
        unsafe {
            let _ = SetConsoleMode(h, mode);
        }
    }
}

pub struct PipeInner {
    pub buf: VecDeque<u8>,
    pub readers: usize,
    pub writers: usize,
}

pub struct PipeState {
    pub inner: Mutex<PipeInner>,
    pub cv: Condvar,
}

impl PipeState {
    pub fn new_pair() -> (PipeReadEnd, PipeWriteEnd) {
        let state = Arc::new(PipeState {
            inner: Mutex::new(PipeInner {
                buf: VecDeque::new(),
                readers: 1,
                writers: 1,
            }),
            cv: Condvar::new(),
        });
        (PipeReadEnd(state.clone()), PipeWriteEnd(state))
    }

    pub fn read_pipe(&self, nonblock: bool, buf: &mut [u8]) -> Result<usize, i64> {
        self.read_pipe_interruptible(nonblock, buf, &|| false)
    }

    pub fn read_pipe_interruptible(
        &self,
        nonblock: bool,
        buf: &mut [u8],
        should_wake: &dyn Fn() -> bool,
    ) -> Result<usize, i64> {
        let mut g = self.inner.lock().unwrap();
        while g.buf.is_empty() {
            if g.writers == 0 {
                return Ok(0);
            }
            if nonblock {
                return Err(-11);
            }
            if should_wake() {
                return Err(-4);
            }
            let (ng, _) = self.cv.wait_timeout(g, Duration::from_millis(20)).unwrap();
            g = ng;
        }
        let n = buf.len().min(g.buf.len());
        for slot in buf[..n].iter_mut() {
            *slot = g.buf.pop_front().unwrap();
        }
        self.cv.notify_all();
        Ok(n)
    }

    pub fn write_pipe(&self, data: &[u8]) -> Result<usize, i64> {
        let mut g = self.inner.lock().unwrap();
        if g.readers == 0 {
            return Err(-32);
        }
        g.buf.extend(data);
        self.cv.notify_all();
        Ok(data.len())
    }
}

pub struct PipeReadEnd(pub Arc<PipeState>);
impl Drop for PipeReadEnd {
    fn drop(&mut self) {
        let mut g = self.0.inner.lock().unwrap();
        g.readers = g.readers.saturating_sub(1);
        self.0.cv.notify_all();
    }
}

pub struct PipeWriteEnd(pub Arc<PipeState>);
impl Drop for PipeWriteEnd {
    fn drop(&mut self) {
        let mut g = self.0.inner.lock().unwrap();
        g.writers = g.writers.saturating_sub(1);
        self.0.cv.notify_all();
    }
}

/// One `socketpair(AF_UNIX, ...)`: two connected endpoints, each with its own receive
/// queue. Messages keep their boundaries; a `SOCK_STREAM` read may span several of them.
pub struct SockPairInner {
    /// `q[i]`: data waiting to be read by endpoint `i`.
    pub q: [VecDeque<Vec<u8>>; 2],
    pub open: [bool; 2],
    pub stream: bool,
}

pub struct SockPairState {
    pub inner: Mutex<SockPairInner>,
    pub cv: Condvar,
}

/// Receive queue limit per endpoint; writes beyond it return EAGAIN / block.
const SOCKPAIR_LIMIT: usize = 256 * 1024;

impl SockPairState {
    pub fn new_pair(stream: bool) -> (SockEnd, SockEnd) {
        let st = Arc::new(SockPairState {
            inner: Mutex::new(SockPairInner {
                q: [VecDeque::new(), VecDeque::new()],
                open: [true, true],
                stream,
            }),
            cv: Condvar::new(),
        });
        (SockEnd { st: st.clone(), side: 0 }, SockEnd { st, side: 1 })
    }
}

pub struct SockEnd {
    pub st: Arc<SockPairState>,
    pub side: usize,
}

impl SockEnd {
    pub fn recv(
        &self,
        nonblock: bool,
        peek: bool,
        buf: &mut [u8],
        should_wake: &dyn Fn() -> bool,
    ) -> Result<usize, i64> {
        let me = self.side;
        let mut g = self.st.inner.lock().unwrap();
        while g.q[me].is_empty() {
            if !g.open[1 - me] {
                return Ok(0);
            }
            if nonblock {
                return Err(-11);
            }
            if should_wake() {
                return Err(-4);
            }
            let (ng, _) = self.st.cv.wait_timeout(g, Duration::from_millis(20)).unwrap();
            g = ng;
        }
        let stream = g.stream;
        let mut n = 0usize;
        if stream {
            let mut i = 0usize;
            while n < buf.len() && i < g.q[me].len() {
                let m = &g.q[me][i];
                let k = (buf.len() - n).min(m.len());
                buf[n..n + k].copy_from_slice(&m[..k]);
                n += k;
                i += 1;
            }
            if !peek {
                let mut left = n;
                while left > 0 {
                    let front = g.q[me].front_mut().unwrap();
                    if front.len() <= left {
                        left -= front.len();
                        g.q[me].pop_front();
                    } else {
                        front.drain(..left);
                        left = 0;
                    }
                }
            }
        } else {
            let m = if peek { g.q[me].front().cloned().unwrap() } else { g.q[me].pop_front().unwrap() };
            n = buf.len().min(m.len());
            buf[..n].copy_from_slice(&m[..n]);
        }
        self.st.cv.notify_all();
        Ok(n)
    }

    pub fn send(&self, nonblock: bool, data: &[u8], should_wake: &dyn Fn() -> bool) -> Result<usize, i64> {
        let peer = 1 - self.side;
        let mut g = self.st.inner.lock().unwrap();
        loop {
            if !g.open[peer] {
                return Err(-32); // EPIPE
            }
            let queued: usize = g.q[peer].iter().map(|m| m.len()).sum();
            if queued + data.len() <= SOCKPAIR_LIMIT || queued == 0 {
                break;
            }
            if nonblock {
                return Err(-11);
            }
            if should_wake() {
                return Err(-4);
            }
            let (ng, _) = self.st.cv.wait_timeout(g, Duration::from_millis(20)).unwrap();
            g = ng;
        }
        if !(g.stream && data.is_empty()) {
            g.q[peer].push_back(data.to_vec());
        }
        self.st.cv.notify_all();
        Ok(data.len())
    }

    pub fn poll(&self, events: i16) -> i16 {
        let g = self.st.inner.lock().unwrap();
        let mut rev = 0i16;
        let peer_open = g.open[1 - self.side];
        if !g.q[self.side].is_empty() && (events & POLLIN) != 0 {
            rev |= POLLIN;
        }
        if !peer_open {
            rev |= POLLHUP;
            if (events & POLLIN) != 0 {
                rev |= POLLIN;
            }
        } else if (events & POLLOUT) != 0 {
            let queued: usize = g.q[1 - self.side].iter().map(|m| m.len()).sum();
            if queued < SOCKPAIR_LIMIT {
                rev |= POLLOUT;
            }
        }
        rev
    }
}

impl SockEnd {
    /// A handle to the same endpoint for blocking I/O outside the fd lock. Wrapped so that
    /// dropping it does not close the endpoint.
    pub fn share(&self) -> SockRef {
        SockRef(std::mem::ManuallyDrop::new(SockEnd { st: self.st.clone(), side: self.side }))
    }
}

/// See [`SockEnd::share`].
pub struct SockRef(std::mem::ManuallyDrop<SockEnd>);
impl std::ops::Deref for SockRef {
    type Target = SockEnd;
    fn deref(&self) -> &SockEnd {
        &self.0
    }
}
impl Drop for SockRef {
    fn drop(&mut self) {
        // Release the Arc without running SockEnd::drop.
        let st = unsafe { std::ptr::read(&self.0.st) };
        drop(st);
    }
}

impl Drop for SockEnd {
    fn drop(&mut self) {
        let mut g = self.st.inner.lock().unwrap();
        g.open[self.side] = false;
        g.q[self.side].clear();
        self.st.cv.notify_all();
    }
}

pub struct HostFileState {
    pub file: File,
    /// `O_ACCMODE` bits the file was opened with (0 = read, 1 = write, 2 = both).
    pub access: u32,
    pub host_path: PathBuf,
    pub guest_path: String,
    pub is_dir: bool,
    pub append: bool,
    pub nonblock: bool,
    pub dir_entries: Option<Vec<DirEntryItem>>,
    pub dir_pos: usize,
}

pub struct VirtualFileState {
    pub guest_path: String,
    pub data: Vec<u8>,
    pub pos: usize,
    pub is_dir: bool,
    pub dir_entries: Option<Vec<DirEntryItem>>,
    pub dir_pos: usize,
}

#[derive(Debug)]
pub struct ShmMapping {
    pub ptr: *mut u8,
    pub cap: usize,
    handle: *mut c_void,
}

unsafe impl Send for ShmMapping {}
unsafe impl Sync for ShmMapping {}

impl ShmMapping {
    pub fn new(size_bytes: usize) -> Result<Arc<Self>, i64> {
        let cap = ((size_bytes.max(4096) + 4095) & !4095) as usize;
        let hi = ((cap as u64) >> 32) as u32;
        let lo = (cap as u64 & 0xffff_ffff) as u32;
        let handle = unsafe {
            CreateFileMappingW(
                INVALID_HANDLE_VALUE,
                std::ptr::null_mut(),
                PAGE_READWRITE,
                hi,
                lo,
                std::ptr::null(),
            )
        };
        if handle.is_null() {
            return Err(-12); // ENOMEM
        }
        let ptr = unsafe { MapViewOfFile(handle, FILE_MAP_ALL_ACCESS, 0, 0, cap) };
        if ptr.is_null() {
            unsafe { CloseHandle(handle) };
            return Err(-12);
        }
        Ok(Arc::new(ShmMapping { ptr, cap, handle }))
    }
}

impl Drop for ShmMapping {
    fn drop(&mut self) {
        unsafe {
            UnmapViewOfFile(self.ptr);
            CloseHandle(self.handle);
        }
    }
}

pub struct MemfdState {
    pub name: String,
    pub len: usize,
    pub pos: usize,
    pub mapping: Option<Arc<ShmMapping>>,
    pub is_ashmem: bool,
}

impl MemfdState {
    pub fn new(name: String, is_ashmem: bool) -> Self {
        MemfdState {
            name,
            len: 0,
            pos: 0,
            mapping: None,
            is_ashmem,
        }
    }

    pub fn ensure_capacity(&mut self, min_bytes: usize) -> Result<(), i64> {
        if min_bytes == 0 {
            return Ok(());
        }
        let cur_cap = self.mapping.as_ref().map(|m| m.cap).unwrap_or(0);
        if min_bytes <= cur_cap {
            return Ok(());
        }
        let next = ShmMapping::new(min_bytes)?;
        if let Some(old) = &self.mapping {
            let copy_len = self.len.min(next.cap);
            if copy_len > 0 {
                unsafe { std::ptr::copy_nonoverlapping(old.ptr, next.ptr, copy_len) };
            }
        }
        self.mapping = Some(next);
        Ok(())
    }

    pub fn resize(&mut self, new_len: usize) -> Result<(), i64> {
        self.ensure_capacity(new_len)?;
        if new_len < self.len {
            if let Some(m) = &self.mapping {
                let clear_len = self.len.min(m.cap) - new_len;
                if clear_len > 0 {
                    unsafe { std::ptr::write_bytes(m.ptr.add(new_len), 0, clear_len) };
                }
            }
        }
        self.len = new_len;
        Ok(())
    }

    pub fn read_at(&self, off: usize, dst: &mut [u8]) -> usize {
        if off >= self.len || dst.is_empty() {
            return 0;
        }
        let n = dst.len().min(self.len - off);
        if let Some(m) = &self.mapping {
            unsafe { std::ptr::copy_nonoverlapping(m.ptr.add(off), dst.as_mut_ptr(), n) };
        }
        n
    }

    pub fn write_at(&mut self, off: usize, src: &[u8]) -> Result<usize, i64> {
        if src.is_empty() {
            return Ok(0);
        }
        let end = off.checked_add(src.len()).ok_or(-22i64)?;
        self.ensure_capacity(end)?;
        if let Some(m) = &self.mapping {
            unsafe { std::ptr::copy_nonoverlapping(src.as_ptr(), m.ptr.add(off), src.len()) };
        }
        if end > self.len {
            self.len = end;
        }
        Ok(src.len())
    }
}

pub struct EventFdInner {
    pub count: u64,
    pub semaphore: bool,
    pub nonblock: bool,
}

pub struct EventFdState {
    pub inner: Mutex<EventFdInner>,
    pub cv: Condvar,
}

impl EventFdState {
    pub fn new(initval: u64, semaphore: bool, nonblock: bool) -> Arc<Self> {
        Arc::new(Self {
            inner: Mutex::new(EventFdInner {
                count: initval,
                semaphore,
                nonblock,
            }),
            cv: Condvar::new(),
        })
    }

    pub fn read(&self, buf: &mut [u8]) -> Result<usize, i64> {
        self.read_interruptible(buf, &|| false)
    }

    pub fn read_interruptible(
        &self,
        buf: &mut [u8],
        should_wake: &dyn Fn() -> bool,
    ) -> Result<usize, i64> {
        if buf.len() < 8 {
            return Err(-22);
        }
        let mut g = self.inner.lock().unwrap();
        while g.count == 0 {
            if g.nonblock {
                return Err(-11);
            }
            if should_wake() {
                return Err(-4);
            }
            let (ng, _) = self.cv.wait_timeout(g, Duration::from_millis(20)).unwrap();
            g = ng;
        }
        let val = if g.semaphore {
            g.count -= 1;
            1
        } else {
            let v = g.count;
            g.count = 0;
            v
        };
        buf[..8].copy_from_slice(&val.to_le_bytes());
        self.cv.notify_all();
        Ok(8)
    }

    pub fn write(&self, data: &[u8]) -> Result<usize, i64> {
        self.write_interruptible(data, &|| false)
    }

    pub fn write_interruptible(
        &self,
        data: &[u8],
        should_wake: &dyn Fn() -> bool,
    ) -> Result<usize, i64> {
        if data.len() < 8 {
            return Err(-22);
        }
        let add = u64::from_le_bytes(data[..8].try_into().unwrap());
        if add == u64::MAX {
            return Err(-22);
        }
        let mut g = self.inner.lock().unwrap();
        while g.count.checked_add(add).map_or(true, |s| s == u64::MAX) {
            if g.nonblock {
                return Err(-11);
            }
            if should_wake() {
                return Err(-4);
            }
            let (ng, _) = self.cv.wait_timeout(g, Duration::from_millis(20)).unwrap();
            g = ng;
        }
        g.count += add;
        self.cv.notify_all();
        Ok(8)
    }
}

pub struct TimerFdInner {
    pub clockid: i32,
    pub next_fire: Option<Instant>,
    pub interval: Duration,
    pub nonblock: bool,
}

pub struct TimerFdState {
    pub inner: Mutex<TimerFdInner>,
    pub cv: Condvar,
}

impl TimerFdState {
    pub fn new(clockid: i32, nonblock: bool) -> Arc<Self> {
        Arc::new(Self {
            inner: Mutex::new(TimerFdInner {
                clockid,
                next_fire: None,
                interval: Duration::ZERO,
                nonblock,
            }),
            cv: Condvar::new(),
        })
    }

    pub fn check_expirations(g: &mut TimerFdInner) -> u64 {
        let Some(next) = g.next_fire else {
            return 0;
        };
        let now = Instant::now();
        if now < next {
            return 0;
        }
        if g.interval.is_zero() {
            g.next_fire = None;
            1
        } else {
            let elapsed = now.duration_since(next);
            let extra = (elapsed.as_nanos() / g.interval.as_nanos().max(1)) as u64;
            let ticks = 1 + extra;
            let advance = g.interval.saturating_mul(ticks.min(u32::MAX as u64) as u32);
            g.next_fire = Some(next + advance);
            ticks
        }
    }

    pub fn read(&self, buf: &mut [u8]) -> Result<usize, i64> {
        self.read_interruptible(buf, &|| false)
    }

    pub fn read_interruptible(
        &self,
        buf: &mut [u8],
        should_wake: &dyn Fn() -> bool,
    ) -> Result<usize, i64> {
        if buf.len() < 8 {
            return Err(-22);
        }
        let mut g = self.inner.lock().unwrap();
        loop {
            let ticks = Self::check_expirations(&mut g);
            if ticks > 0 {
                buf[..8].copy_from_slice(&ticks.to_le_bytes());
                return Ok(8);
            }
            if g.nonblock || g.next_fire.is_none() {
                return Err(-11);
            }
            if should_wake() {
                return Err(-4);
            }
            let target = g.next_fire.unwrap();
            let now = Instant::now();
            if now < target {
                let dur = (target - now).min(Duration::from_millis(20));
                let (ng, _) = self.cv.wait_timeout(g, dur).unwrap();
                g = ng;
            }
        }
    }
}

#[derive(Clone)]
pub struct EpollEntry {
    pub events: u32,
    pub data: u64,
    /// Weak: watching a file does not keep it open.
    pub fd: Weak<Mutex<OpenFd>>,
}

#[derive(Default)]
pub struct EpollState {
    pub entries: BTreeMap<i32, EpollEntry>,
}

/// Decode one `logd` write: `[...header...][prio][tag\0][message]`.
///
/// The header in front of the priority byte differs by sender (liblog writes 11
/// bytes here, Java's `Log.println_native` uses a different length), so instead of
/// hard-coding an offset we look for the first position where a valid priority is
/// followed by a printable NUL-terminated tag.
fn decode_log_msg(data: &[u8]) -> Option<(u8, String, String)> {
    for start in 0..data.len().min(40) {
        let prio = data[start];
        if !(1..=7).contains(&prio) {
            continue;
        }
        let rest = &data[start + 1..];
        let Some(tag_end) = rest.iter().position(|&b| b == 0) else {
            continue;
        };
        if tag_end == 0 || tag_end > 32 {
            continue;
        }
        let tag_bytes = &rest[..tag_end];
        if !tag_bytes.iter().all(|&b| (0x20..0x7f).contains(&b)) {
            continue;
        }
        let msg = String::from_utf8_lossy(&rest[tag_end + 1..])
            .trim_end_matches(&['\0', '\r', '\n'][..])
            .to_string();
        if msg.is_empty() {
            continue;
        }
        return Some((
            prio,
            String::from_utf8_lossy(tag_bytes).into_owned(),
            msg,
        ));
    }
    None
}

pub use super::binder::BinderState;

pub enum OpenFd {
    ConsoleIn(TtyState),
    ConsoleOut { is_err: bool },
    HostFile(HostFileState),
    VirtualFile(VirtualFileState),
    Memfd(Arc<Mutex<MemfdState>>),
    DevNull,
    DevZero,
    DevUrandom,
    PipeRead(PipeReadEnd, bool),  // nonblock
    PipeWrite(PipeWriteEnd, bool), // nonblock
    UnixSocket {
        connected_logd: bool,
        trace: bool,
    },
    /// One end of a `socketpair(AF_UNIX, ...)`.
    SockPair(SockEnd, bool), // nonblock
    EventFd(Arc<EventFdState>),
    TimerFd(Arc<TimerFdState>),
    Epoll(Arc<Mutex<EpollState>>),
    Binder(Arc<BinderState>),
    /// `/dev/wkfb`: `write` a frame (16-byte header + RGBA pixels) to show it in a
    /// Win32 window, `read` 16-byte input records back. All fds share one `FbState`.
    Wkfb {
        state: Arc<FbState>,
        nonblock: bool,
    },
    /// An AF_INET/AF_INET6 socket on a host Winsock socket (see `inet`).
    Inet(Arc<super::inet::InetSock>),
}

impl OpenFd {
    pub fn console_in() -> Self {
        let h = unsafe { GetStdHandle(STD_INPUT_HANDLE) };
        let is_console = super::get_console_mode(h).is_some();
        let tty = TtyState::new(is_console);
        OpenFd::ConsoleIn(tty)
    }

    pub fn console_out(is_err: bool) -> Self {
        OpenFd::ConsoleOut { is_err }
    }

    pub fn open_host(
        host_path: PathBuf,
        guest_path: String,
        flags: u32,
    ) -> Result<Self, i64> {
        let is_dir = host_path.is_dir();
        let acc = flags & 3;
        let o_creat = 0o100;
        let o_excl = 0o200;
        let o_trunc = 0o1000;
        let o_append = 0o2000;
        let o_nonblock = 0o4000;
        let o_dir = 0o40000;

        if (flags & o_dir) != 0 && host_path.exists() && !is_dir {
            return Err(-20); // ENOTDIR
        }
        if is_dir {
            if acc != 0 {
                return Err(-21); // EISDIR
            }
            let file = OpenOptions::new()
                .read(true)
                .custom_flags(FILE_FLAG_BACKUP_SEMANTICS)
                .open(&host_path)
                .map_err(io_to_errno)?;
            return Ok(OpenFd::HostFile(HostFileState {
                file,
                access: 0,
                host_path,
                guest_path,
                is_dir: true,
                append: false,
                nonblock: (flags & o_nonblock) != 0,
                dir_entries: None,
                dir_pos: 0,
            }));
        }

        let mut opts = OpenOptions::new();
        match acc {
            0 => {
                opts.read(true);
            }
            1 => {
                opts.write(true);
            }
            _ => {
                opts.read(true).write(true);
            }
        }
        if (flags & o_creat) != 0 {
            if (flags & o_excl) != 0 {
                opts.create_new(true);
            } else {
                opts.create(true);
            }
            // If O_RDONLY | O_CREAT (0), OpenOptions still needs write(true) to create on Windows
            if acc == 0 {
                opts.write(true);
            }
        }
        if (flags & o_trunc) != 0 && acc != 0 {
            opts.truncate(true);
        }

        let file = opts.open(&host_path).map_err(io_to_errno)?;
        Ok(OpenFd::HostFile(HostFileState {
            file,
            access: acc,
            host_path,
            guest_path,
            is_dir: false,
            append: (flags & o_append) != 0,
            nonblock: (flags & o_nonblock) != 0,
            dir_entries: None,
            dir_pos: 0,
        }))
    }

    pub fn guest_path(&self) -> &str {
        match self {
            OpenFd::ConsoleIn(_) => "/dev/tty",
            OpenFd::ConsoleOut { is_err: false } => "/dev/tty",
            OpenFd::ConsoleOut { is_err: true } => "/dev/tty",
            OpenFd::HostFile(h) => &h.guest_path,
            OpenFd::VirtualFile(v) => &v.guest_path,
            OpenFd::Memfd(_) => "/memfd:anon",
            OpenFd::DevNull => "/dev/null",
            OpenFd::DevZero => "/dev/zero",
            OpenFd::DevUrandom => "/dev/urandom",
            OpenFd::PipeRead(_, _) | OpenFd::PipeWrite(_, _) => "pipe:[0]",
            OpenFd::UnixSocket { connected_logd: true, .. } => "/dev/socket/logdw",
            OpenFd::UnixSocket { connected_logd: false, .. } => "socket:[unix]",
            OpenFd::SockPair(..) => "socket:[pair]",
            OpenFd::EventFd(_) => "anon_inode:[eventfd]",
            OpenFd::TimerFd(_) => "anon_inode:[timerfd]",
            OpenFd::Epoll(_) => "anon_inode:[eventpoll]",
            OpenFd::Binder(b) => &b.path,
            OpenFd::Wkfb { .. } => "/dev/wkfb",
            OpenFd::Inet(_) => "socket:[inet]",
        }
    }

    pub fn read(&mut self, buf: &mut [u8]) -> Result<usize, i64> {
        if buf.is_empty() {
            return Ok(0);
        }
        match self {
            OpenFd::ConsoleIn(tty) => {
                let h = unsafe { GetStdHandle(STD_INPUT_HANDLE) };
                let mut got = 0u32;
                let ok = unsafe { ReadFile(h, buf.as_mut_ptr(), buf.len() as u32, &mut got, std::ptr::null_mut()) };
                if ok == 0 {
                    return Ok(0); // EOF (broken pipe / closed stdin)
                }
                let n = got as usize;
                if tty.is_console && (tty.c_iflag() & ICRNL) != 0 {
                    let mut out = 0usize;
                    for i in 0..n {
                        let b = buf[i];
                        if b == b'\r' {
                            buf[out] = b'\n';
                            out += 1;
                            tty.last_was_cr = true;
                        } else if b == b'\n' && tty.last_was_cr {
                            tty.last_was_cr = false;
                        } else {
                            tty.last_was_cr = false;
                            buf[out] = b;
                            out += 1;
                        }
                    }
                    return Ok(out);
                }
                Ok(n)
            }
            OpenFd::ConsoleOut { .. } => Err(-9), // EBADF
            OpenFd::HostFile(h) => {
                if h.is_dir {
                    return Err(-21); // EISDIR
                }
                h.file.read(buf).map_err(io_to_errno)
            }
            OpenFd::VirtualFile(v) => {
                if v.is_dir {
                    return Err(-21);
                }
                let avail = v.data.len().saturating_sub(v.pos);
                let n = avail.min(buf.len());
                buf[..n].copy_from_slice(&v.data[v.pos..v.pos + n]);
                v.pos += n;
                Ok(n)
            }
            OpenFd::Memfd(m) => {
                let mut g = m.lock().unwrap();
                let n = g.read_at(g.pos, buf);
                g.pos += n;
                Ok(n)
            }
            OpenFd::DevNull => Ok(0),
            OpenFd::DevZero => {
                buf.fill(0);
                Ok(buf.len())
            }
            OpenFd::DevUrandom => {
                let mut x = std::time::SystemTime::now()
                    .duration_since(std::time::UNIX_EPOCH)
                    .map(|d| d.as_nanos() as u64)
                    .unwrap_or(0x1234_5678_9abc_def0);
                x ^= (buf.as_ptr() as u64).wrapping_mul(0x9e37_79b9_7f4a_7c15);
                for b in buf.iter_mut() {
                    x ^= x << 13;
                    x ^= x >> 7;
                    x ^= x << 17;
                    *b = (x >> 24) as u8;
                }
                Ok(buf.len())
            }
            OpenFd::PipeRead(end, nonblock) => end.0.read_pipe(*nonblock, buf),
            OpenFd::PipeWrite(_, _) => Err(-9), // EBADF
            OpenFd::UnixSocket { .. } => Err(-11), // EAGAIN
            OpenFd::SockPair(end, nb) => end.recv(*nb, false, buf, &|| false),
            OpenFd::Inet(s) => s.read(buf, &|| false),
            OpenFd::EventFd(ev) => ev.read(buf),
            OpenFd::TimerFd(tm) => tm.read(buf),
            OpenFd::Wkfb { state, nonblock } => state.read(*nonblock, buf),
            OpenFd::Epoll(_) | OpenFd::Binder(_) => Err(-22),
        }
    }

    pub fn read_arc(fd_arc: &Arc<Mutex<OpenFd>>, buf: &mut [u8]) -> Result<usize, i64> {
        Self::read_arc_interruptible(fd_arc, buf, &|| false)
    }

    pub fn read_arc_interruptible(
        fd_arc: &Arc<Mutex<OpenFd>>,
        buf: &mut [u8],
        should_wake: &dyn Fn() -> bool,
    ) -> Result<usize, i64> {
        enum DetachedRead {
            Pipe(Arc<PipeState>, bool),
            Sock(SockRef, bool),
            EventFd(Arc<EventFdState>),
            TimerFd(Arc<TimerFdState>),
            Console(bool, bool), // (is_console, icrnl)
            Wkfb(Arc<FbState>, bool),
            Inet(Arc<super::inet::InetSock>),
        }
        let detached = {
            let g = fd_arc.lock().unwrap();
            match &*g {
                OpenFd::PipeRead(end, nb) => Some(DetachedRead::Pipe(end.0.clone(), *nb)),
                OpenFd::SockPair(end, nb) => Some(DetachedRead::Sock(end.share(), *nb)),
                OpenFd::Inet(s) => Some(DetachedRead::Inet(s.clone())),
                OpenFd::EventFd(ev) => Some(DetachedRead::EventFd(ev.clone())),
                OpenFd::TimerFd(tm) => Some(DetachedRead::TimerFd(tm.clone())),
                OpenFd::Wkfb { state, nonblock } => {
                    Some(DetachedRead::Wkfb(state.clone(), *nonblock))
                }
                OpenFd::ConsoleIn(tty) => {
                    Some(DetachedRead::Console(tty.is_console, (tty.c_iflag() & ICRNL) != 0))
                }
                _ => None,
            }
        };
        match detached {
            Some(DetachedRead::Pipe(state, nb)) => {
                state.read_pipe_interruptible(nb, buf, should_wake)
            }
            Some(DetachedRead::Sock(end, nb)) => end.recv(nb, false, buf, should_wake),
            Some(DetachedRead::Inet(s)) => s.read(buf, should_wake),
            Some(DetachedRead::EventFd(ev)) => ev.read_interruptible(buf, should_wake),
            Some(DetachedRead::TimerFd(tm)) => tm.read_interruptible(buf, should_wake),
            Some(DetachedRead::Wkfb(state, nb)) => state.read_interruptible(nb, buf, should_wake),
            Some(DetachedRead::Console(is_console, icrnl)) => {
                if buf.is_empty() {
                    return Ok(0);
                }
                let h = unsafe { GetStdHandle(STD_INPUT_HANDLE) };
                let mut got = 0u32;
                let ok = unsafe {
                    ReadFile(
                        h,
                        buf.as_mut_ptr(),
                        buf.len() as u32,
                        &mut got,
                        std::ptr::null_mut(),
                    )
                };
                if ok == 0 {
                    return Ok(0);
                }
                let n = got as usize;
                if is_console && icrnl {
                    let mut g = fd_arc.lock().unwrap();
                    if let OpenFd::ConsoleIn(tty) = &mut *g {
                        let mut out = 0usize;
                        for i in 0..n {
                            let b = buf[i];
                            if b == b'\r' {
                                buf[out] = b'\n';
                                out += 1;
                                tty.last_was_cr = true;
                            } else if b == b'\n' && tty.last_was_cr {
                                tty.last_was_cr = false;
                            } else {
                                tty.last_was_cr = false;
                                buf[out] = b;
                                out += 1;
                            }
                        }
                        return Ok(out);
                    }
                }
                Ok(n)
            }
            None => fd_arc.lock().unwrap().read(buf),
        }
    }

    pub fn write_arc(fd_arc: &Arc<Mutex<OpenFd>>, data: &[u8]) -> Result<usize, i64> {
        Self::write_arc_interruptible(fd_arc, data, &|| false)
    }

    pub fn write_arc_interruptible(
        fd_arc: &Arc<Mutex<OpenFd>>,
        data: &[u8],
        should_wake: &dyn Fn() -> bool,
    ) -> Result<usize, i64> {
        enum DetachedWrite {
            Pipe(Arc<PipeState>),
            Sock(SockRef, bool),
            EventFd(Arc<EventFdState>),
            Wkfb(Arc<FbState>),
            Inet(Arc<super::inet::InetSock>),
        }
        let detached = {
            let g = fd_arc.lock().unwrap();
            match &*g {
                OpenFd::PipeWrite(end, _) => Some(DetachedWrite::Pipe(end.0.clone())),
                OpenFd::SockPair(end, nb) => Some(DetachedWrite::Sock(end.share(), *nb)),
                OpenFd::Inet(s) => Some(DetachedWrite::Inet(s.clone())),
                OpenFd::EventFd(ev) => Some(DetachedWrite::EventFd(ev.clone())),
                OpenFd::Wkfb { state, .. } => Some(DetachedWrite::Wkfb(state.clone())),
                _ => None,
            }
        };
        match detached {
            Some(DetachedWrite::Pipe(state)) => state.write_pipe(data),
            Some(DetachedWrite::Sock(end, nb)) => end.send(nb, data, should_wake),
            Some(DetachedWrite::Inet(s)) => s.write(data, should_wake),
            Some(DetachedWrite::EventFd(ev)) => ev.write_interruptible(data, should_wake),
            Some(DetachedWrite::Wkfb(state)) => state.write(data),
            None => fd_arc.lock().unwrap().write(data),
        }
    }

    pub fn write(&mut self, data: &[u8]) -> Result<usize, i64> {
        match self {
            OpenFd::ConsoleIn(_) => Err(-9),
            OpenFd::ConsoleOut { is_err } => {
                let h = unsafe {
                    GetStdHandle(if *is_err { STD_ERROR_HANDLE } else { STD_OUTPUT_HANDLE })
                };
                let mut written = 0u32;
                let ok = unsafe {
                    WriteFile(
                        h,
                        data.as_ptr(),
                        data.len() as u32,
                        &mut written,
                        std::ptr::null_mut(),
                    )
                };
                if ok == 0 {
                    return Err(-32); // EPIPE
                }
                Ok(written as usize)
            }
            OpenFd::HostFile(h) => {
                if h.is_dir {
                    return Err(-21);
                }
                if h.append {
                    let _ = h.file.seek(SeekFrom::End(0));
                }
                h.file.write(data).map_err(io_to_errno)
            }
            OpenFd::VirtualFile(_) => Err(-13),
            OpenFd::Memfd(m) => {
                let mut g = m.lock().unwrap();
                let off = g.pos;
                let n = g.write_at(off, data)?;
                g.pos += n;
                Ok(n)
            }
            OpenFd::DevNull | OpenFd::DevZero | OpenFd::DevUrandom => Ok(data.len()),
            OpenFd::PipeRead(_, _) => Err(-9),
            OpenFd::PipeWrite(end, _nonblock) => end.0.write_pipe(data),
            OpenFd::SockPair(end, nb) => end.send(*nb, data, &|| false),
            OpenFd::Inet(s) => s.write(data, &|| false),
            OpenFd::UnixSocket {
                connected_logd,
                trace,
            } => {
                if !*connected_logd {
                    return Err(-107); // ENOTCONN
                }
                let verbose = std::env::var_os("WKERNEL_LOGD").is_some();
                if *trace || verbose {
                    let n = data.len().min(40);
                    eprintln!("[logd raw len={} {:02x?}]", data.len(), &data[..n]);
                }
                if let Some((prio, tag, msg)) = decode_log_msg(data) {
                    let pchar = match prio {
                        2 => 'V',
                        3 => 'D',
                        4 => 'I',
                        5 => 'W',
                        6 => 'E',
                        7 => 'F',
                        _ => '?',
                    };
                    // Expected with wkernel's permissive selinuxfs (see `Vfs::read_sys_file`):
                    // every access check of an unknown class is allowed, and logged.
                    let selinux_noise = tag == "SELinux"
                        && (msg.starts_with("Unknown class") || msg.contains("netlink socket"));
                    if verbose
                        || (prio >= 6 && !selinux_noise)
                        || *trace
                        || (prio >= 4
                            && matches!(tag.as_str(), "System.out" | "System.err" | "AndroidRuntime"))
                    {
                        eprintln!("[android {pchar}/{tag}] {msg}");
                    }
                }
                Ok(data.len())
            }
            OpenFd::EventFd(ev) => ev.write(data),
            OpenFd::Wkfb { state, .. } => state.write(data),
            OpenFd::TimerFd(_) | OpenFd::Epoll(_) | OpenFd::Binder(_) => Err(-22),
        }
    }

    pub fn poll_revents(&self, events: i16) -> i16 {
        let mut rev = 0i16;
        match self {
            OpenFd::ConsoleIn(tty) => {
                if (events & POLLIN) != 0 {
                    let h = unsafe { GetStdHandle(STD_INPUT_HANDLE) };
                    if tty.is_console {
                        let mut cnt = 0u32;
                        if unsafe { GetNumberOfConsoleInputEvents(h, &mut cnt) } != 0 && cnt > 0 {
                            rev |= POLLIN;
                        }
                    } else {
                        let mut avail = 0u32;
                        if unsafe {
                            PeekNamedPipe(
                                h,
                                std::ptr::null_mut(),
                                0,
                                std::ptr::null_mut(),
                                &mut avail,
                                std::ptr::null_mut(),
                            )
                        } != 0
                        {
                            if avail > 0 {
                                rev |= POLLIN;
                            }
                        } else {
                            rev |= POLLIN | POLLHUP;
                        }
                    }
                }
            }
            OpenFd::ConsoleOut { .. } => {
                if (events & POLLOUT) != 0 {
                    rev |= POLLOUT;
                }
            }
            OpenFd::HostFile(_) | OpenFd::VirtualFile(_) | OpenFd::Memfd(_) | OpenFd::DevNull | OpenFd::DevZero | OpenFd::DevUrandom => {
                rev |= events & (POLLIN | POLLOUT);
            }
            OpenFd::PipeRead(end, _) => {
                let g = end.0.inner.lock().unwrap();
                if !g.buf.is_empty() && (events & POLLIN) != 0 {
                    rev |= POLLIN;
                }
                if g.writers == 0 {
                    rev |= POLLHUP;
                    if (events & POLLIN) != 0 {
                        rev |= POLLIN;
                    }
                }
            }
            OpenFd::PipeWrite(end, _) => {
                let g = end.0.inner.lock().unwrap();
                if g.readers == 0 {
                    rev |= POLLERR | POLLHUP;
                } else if (events & POLLOUT) != 0 {
                    rev |= POLLOUT;
                }
            }
            OpenFd::UnixSocket { .. } => {
                if (events & POLLOUT) != 0 {
                    rev |= POLLOUT;
                }
            }
            OpenFd::SockPair(end, _) => rev |= end.poll(events),
            OpenFd::Inet(s) => rev |= s.poll(events),
            OpenFd::EventFd(ev) => {
                let g = ev.inner.lock().unwrap();
                if g.count > 0 && (events & POLLIN) != 0 {
                    rev |= POLLIN;
                }
                if g.count < u64::MAX - 1 && (events & POLLOUT) != 0 {
                    rev |= POLLOUT;
                }
            }
            OpenFd::TimerFd(tm) => {
                let g = tm.inner.lock().unwrap();
                let ready = g.next_fire.map(|t| Instant::now() >= t).unwrap_or(false);
                if ready && (events & POLLIN) != 0 {
                    rev |= POLLIN;
                }
            }
            OpenFd::Wkfb { state, .. } => {
                // Readable when the window has queued an input record; always writable
                // (a frame is accepted at any time).
                if state.has_events() && (events & POLLIN) != 0 {
                    rev |= POLLIN;
                }
                if (events & POLLOUT) != 0 {
                    rev |= POLLOUT;
                }
            }
            OpenFd::Binder(b) => {
                if (events & POLLIN) != 0 && b.poll_readable() {
                    rev |= POLLIN;
                }
                if (events & POLLOUT) != 0 {
                    rev |= POLLOUT;
                }
            }
            OpenFd::Epoll(_) => {}
        }
        rev
    }
}

pub fn query_winsize() -> [u8; 8] {
    let mut rows: u16 = 24;
    let mut cols: u16 = 80;
    let h = unsafe { GetStdHandle(STD_OUTPUT_HANDLE) };
    let mut info = ConsoleScreenBufferInfo::default();
    if unsafe { GetConsoleScreenBufferInfo(h, &mut info) } != 0 {
        let c = info.window.right - info.window.left + 1;
        let r = info.window.bottom - info.window.top + 1;
        if c > 0 && r > 0 {
            cols = c as u16;
            rows = r as u16;
        }
    }
    let mut out = [0u8; 8];
    out[0..2].copy_from_slice(&rows.to_le_bytes());
    out[2..4].copy_from_slice(&cols.to_le_bytes());
    out
}

#[derive(Clone)]
pub struct FdEntry {
    pub fd: Arc<Mutex<OpenFd>>,
    pub cloexec: bool,
}

impl FdEntry {
    pub fn new(open: OpenFd, cloexec: bool) -> Self {
        FdEntry {
            fd: Arc::new(Mutex::new(open)),
            cloexec,
        }
    }
}

#[derive(Clone)]
pub struct FdTable {
    map: BTreeMap<i32, FdEntry>,
}

impl FdTable {
    pub fn new() -> Self {
        FdTable {
            map: BTreeMap::new(),
        }
    }

    pub fn insert_at(&mut self, num: i32, entry: FdEntry) {
        self.map.insert(num, entry);
    }

    pub fn alloc(&mut self, min_fd: i32, entry: FdEntry) -> i32 {
        let mut candidate = min_fd.max(0);
        while self.map.contains_key(&candidate) {
            candidate += 1;
        }
        self.map.insert(candidate, entry);
        candidate
    }

    pub fn entries(&self) -> impl Iterator<Item = (i32, &FdEntry)> {
        self.map.iter().map(|(&n, e)| (n, e))
    }

    pub fn get(&self, num: i32) -> Option<&FdEntry> {
        self.map.get(&num)
    }

    pub fn remove(&mut self, num: i32) -> Option<FdEntry> {
        let removed = self.map.remove(&num);
        if removed.is_some() {
            for e in self.map.values() {
                if let OpenFd::Epoll(ep) = &*e.fd.lock().unwrap() {
                    ep.lock().unwrap().entries.remove(&num);
                }
            }
        }
        removed
    }

    pub fn close_cloexec(&mut self) {
        self.map.retain(|_, v| !v.cloexec);
    }

    pub fn snapshot(&self) -> Vec<(i32, String)> {
        self.map
            .iter()
            .map(|(&n, e)| (n, e.fd.lock().unwrap().guest_path().to_string()))
            .collect()
    }
}

pub fn wait_poll(fds: &[(Arc<Mutex<OpenFd>>, i16)], timeout_ms: i64) -> Vec<i16> {
    wait_poll_interruptible(fds, timeout_ms, &|| false).unwrap_or_else(|_| vec![0; fds.len()])
}

pub fn wait_poll_interruptible(
    fds: &[(Arc<Mutex<OpenFd>>, i16)],
    timeout_ms: i64,
    should_wake: &dyn Fn() -> bool,
) -> Result<Vec<i16>, i64> {
    let deadline = if timeout_ms < 0 {
        None
    } else {
        Some(Instant::now() + Duration::from_millis(timeout_ms as u64))
    };
    loop {
        let mut any = false;
        let mut out = Vec::with_capacity(fds.len());
        for (arc, ev) in fds {
            let r = arc.lock().unwrap().poll_revents(*ev);
            if r != 0 {
                any = true;
            }
            out.push(r);
        }
        if any || timeout_ms == 0 {
            return Ok(out);
        }
        if should_wake() {
            return Err(-4);
        }
        if let Some(dl) = deadline {
            if Instant::now() >= dl {
                return Ok(out);
            }
        }
        std::thread::sleep(Duration::from_millis(5));
    }
}
