//! File descriptors, pipes, virtual files, and Windows console TTY handling.

use std::collections::{BTreeMap, VecDeque};
use std::ffi::c_void;
use std::fs::{File, OpenOptions};
use std::io::{Read, Seek, SeekFrom, Write};
use std::os::windows::fs::OpenOptionsExt;
use std::path::PathBuf;
use std::sync::{Arc, Condvar, Mutex};
use std::time::{Duration, Instant};

use super::vfs::{io_to_errno, DirEntryItem};

const STD_INPUT_HANDLE: u32 = (-10i32) as u32;
const STD_OUTPUT_HANDLE: u32 = (-11i32) as u32;
const STD_ERROR_HANDLE: u32 = (-12i32) as u32;

const ENABLE_PROCESSED_INPUT: u32 = 0x0001;
const ENABLE_LINE_INPUT: u32 = 0x0002;
const ENABLE_ECHO_INPUT: u32 = 0x0004;
const ENABLE_VIRTUAL_TERMINAL_INPUT: u32 = 0x0200;

const FILE_FLAG_BACKUP_SEMANTICS: u32 = 0x0200_0000;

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
}

#[derive(Clone)]
pub struct TtyState {
    pub termios: [u8; 60],
    pub fg_pgid: i32,
    pub is_console: bool,
    pub last_was_cr: bool,
}

impl TtyState {
    fn new(is_console: bool) -> Self {
        let mut t = [0u8; 60];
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
        t[52..56].copy_from_slice(&38400u32.to_le_bytes());
        t[56..60].copy_from_slice(&38400u32.to_le_bytes());
        TtyState {
            termios: t,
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

pub struct HostFileState {
    pub file: File,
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

pub enum OpenFd {
    ConsoleIn(TtyState),
    ConsoleOut { is_err: bool },
    HostFile(HostFileState),
    VirtualFile(VirtualFileState),
    DevNull,
    DevZero,
    DevUrandom,
    PipeRead(PipeReadEnd, bool),  // nonblock
    PipeWrite(PipeWriteEnd, bool), // nonblock
}

impl OpenFd {
    pub fn console_in() -> Self {
        let h = unsafe { GetStdHandle(STD_INPUT_HANDLE) };
        let is_console = super::get_console_mode(h).is_some();
        let tty = TtyState::new(is_console);
        tty.apply_console_mode();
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
            OpenFd::DevNull => "/dev/null",
            OpenFd::DevZero => "/dev/zero",
            OpenFd::DevUrandom => "/dev/urandom",
            OpenFd::PipeRead(_, _) | OpenFd::PipeWrite(_, _) => "pipe:[0]",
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
            OpenFd::PipeRead(end, nonblock) => {
                let state = end.0.clone();
                let mut g = state.inner.lock().unwrap();
                while g.buf.is_empty() {
                    if g.writers == 0 {
                        return Ok(0); // EOF
                    }
                    if *nonblock {
                        return Err(-11); // EAGAIN
                    }
                    g = state.cv.wait(g).unwrap();
                }
                let n = buf.len().min(g.buf.len());
                for slot in buf[..n].iter_mut() {
                    *slot = g.buf.pop_front().unwrap();
                }
                state.cv.notify_all();
                Ok(n)
            }
            OpenFd::PipeWrite(_, _) => Err(-9), // EBADF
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
            OpenFd::DevNull | OpenFd::DevZero | OpenFd::DevUrandom => Ok(data.len()),
            OpenFd::PipeRead(_, _) => Err(-9),
            OpenFd::PipeWrite(end, _nonblock) => {
                let state = end.0.clone();
                let mut g = state.inner.lock().unwrap();
                if g.readers == 0 {
                    return Err(-32); // EPIPE
                }
                g.buf.extend(data);
                state.cv.notify_all();
                Ok(data.len())
            }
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
            OpenFd::HostFile(_) | OpenFd::VirtualFile(_) | OpenFd::DevNull | OpenFd::DevZero | OpenFd::DevUrandom => {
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

    pub fn get(&self, num: i32) -> Option<&FdEntry> {
        self.map.get(&num)
    }

    pub fn remove(&mut self, num: i32) -> Option<FdEntry> {
        self.map.remove(&num)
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
            return out;
        }
        if let Some(dl) = deadline {
            if Instant::now() >= dl {
                return out;
            }
        }
        std::thread::sleep(Duration::from_millis(5));
    }
}
