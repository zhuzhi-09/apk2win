//! ARM64 Linux syscall table and implementations for `wkernel`.

use std::fs;
use std::io::{Read, Seek, SeekFrom, Write};
use std::time::{Duration, SystemTime, UNIX_EPOCH};

use crate::cpu::Cpu;

use super::fd::{
    wait_poll, FdEntry, OpenFd, PipeState, FIONBIO, FIONREAD, POLLIN, POLLOUT, TCGETS, TCSETS,
    TCSETSF, TCSETSW, TIOCGPGRP, TIOCGWINSZ, TIOCSPGRP, TIOCSWINSZ,
};
use super::process::{Process, BRK_MAX_ADDR, MMAP_MAX_ADDR, MMAP_MIN_ADDR};
use super::vfs::{fnv1a_64, io_to_errno, normalize_lexical, parent_of, ResolvedKind};

const AT_FDCWD: i32 = -100;
const AT_SYMLINK_NOFOLLOW: u32 = 0x100;
const AT_REMOVEDIR: u32 = 0x200;
const AT_EMPTY_PATH: u32 = 0x1000;

const O_CLOEXEC: u32 = 0o2000000;
const O_NONBLOCK: u32 = 0o4000;

const MAP_SHARED: u64 = 0x01;
const MAP_PRIVATE: u64 = 0x02;
const MAP_FIXED: u64 = 0x10;
const MAP_ANONYMOUS: u64 = 0x20;
const MAP_FIXED_NOREPLACE: u64 = 0x100000;

const MADV_DONTNEED: u64 = 4;

const F_DUPFD: u64 = 0;
const F_GETFD: u64 = 1;
const F_SETFD: u64 = 2;
const F_GETFL: u64 = 3;
const F_SETFL: u64 = 4;
const F_DUPFD_CLOEXEC: u64 = 1030;

pub enum SyscallOutcome {
    Continue(i64),
    Execed,
    Exit(i32),
}

fn page_down(x: u64) -> u64 {
    x & !0xfff
}

fn page_up(x: u64) -> u64 {
    (x + 0xfff) & !0xfff
}

fn trace_log(proc: &Process, msg: impl AsRef<str>) {
    if proc.kernel.trace {
        eprintln!("[wkernel pid={}] {}", proc.pid, msg.as_ref());
    }
}

fn dirfd_base(proc: &Process, dirfd: i32) -> Result<String, i64> {
    if dirfd == AT_FDCWD {
        return Ok(proc.cwd.clone());
    }
    let entry = proc.fds.get(dirfd).ok_or(-9i64)?;
    let g = entry.fd.lock().unwrap();
    Ok(g.guest_path().to_string())
}

fn read_str_array(cpu: &dyn Cpu, mut ptr_addr: u64, max: usize) -> Result<Vec<String>, i64> {
    let mut out = Vec::new();
    if ptr_addr == 0 {
        return Ok(out);
    }
    for _ in 0..max {
        let p = cpu.read_u64(ptr_addr).map_err(|_| -14i64)?;
        if p == 0 {
            return Ok(out);
        }
        let s = cpu.read_string(p).map_err(|_| -14i64)?;
        out.push(s);
        ptr_addr += 8;
    }
    Err(-7) // E2BIG
}

fn write_stat_buf(cpu: &mut dyn Cpu, addr: u64, mode: u32, size: u64, ino: u64, nlink: u32, mtime_sec: i64, mtime_nsec: i64) -> Result<(), i64> {
    let mut b = [0u8; 128];
    let put32 = |buf: &mut [u8], o: usize, v: u32| buf[o..o + 4].copy_from_slice(&v.to_le_bytes());
    let put64 = |buf: &mut [u8], o: usize, v: u64| buf[o..o + 8].copy_from_slice(&v.to_le_bytes());
    put64(&mut b, 0, 1); // st_dev
    put64(&mut b, 8, ino); // st_ino
    put32(&mut b, 16, mode); // st_mode
    put32(&mut b, 20, nlink); // st_nlink
    put32(&mut b, 24, 0); // st_uid
    put32(&mut b, 28, 0); // st_gid
    put64(&mut b, 32, 0); // st_rdev
    put64(&mut b, 48, size); // st_size
    put32(&mut b, 56, 4096); // st_blksize
    put64(&mut b, 64, (size + 511) / 512); // st_blocks
    put64(&mut b, 72, mtime_sec as u64);
    put64(&mut b, 80, mtime_nsec as u64);
    put64(&mut b, 88, mtime_sec as u64);
    put64(&mut b, 96, mtime_nsec as u64);
    put64(&mut b, 104, mtime_sec as u64);
    put64(&mut b, 112, mtime_nsec as u64);
    cpu.write(addr, &b).map_err(|_| -14)
}

fn write_statx_buf(cpu: &mut dyn Cpu, addr: u64, mode: u32, size: u64, ino: u64, nlink: u32, mtime_sec: i64, mtime_nsec: u32) -> Result<(), i64> {
    let mut b = [0u8; 256];
    let put16 = |buf: &mut [u8], o: usize, v: u16| buf[o..o + 2].copy_from_slice(&v.to_le_bytes());
    let put32 = |buf: &mut [u8], o: usize, v: u32| buf[o..o + 4].copy_from_slice(&v.to_le_bytes());
    let put64 = |buf: &mut [u8], o: usize, v: u64| buf[o..o + 8].copy_from_slice(&v.to_le_bytes());
    put32(&mut b, 0, 0x07ff); // STATX_BASIC_STATS
    put32(&mut b, 4, 4096); // stx_blksize
    put32(&mut b, 16, nlink);
    put32(&mut b, 20, 0); // uid
    put32(&mut b, 24, 0); // gid
    put16(&mut b, 28, mode as u16);
    put64(&mut b, 32, ino);
    put64(&mut b, 40, size);
    put64(&mut b, 48, (size + 511) / 512);
    for off in [64usize, 80, 96, 112] {
        put64(&mut b, off, mtime_sec as u64);
        put32(&mut b, off + 8, mtime_nsec);
    }
    put32(&mut b, 136, 0);
    put32(&mut b, 140, 1);
    cpu.write(addr, &b).map_err(|_| -14)
}

fn host_meta_fields(meta: &fs::Metadata, guest_path: &str, is_exe_hint: bool) -> (u32, u64, u64, u32, i64, i64) {
    let is_dir = meta.is_dir();
    let perm = if is_dir {
        0o040755
    } else if is_exe_hint
        || guest_path.starts_with("/bin/")
        || guest_path.starts_with("/sbin/")
        || guest_path.starts_with("/usr/bin/")
        || guest_path.starts_with("/usr/sbin/")
        || guest_path.starts_with("/lib/")
    {
        0o100755
    } else {
        0o100644
    };
    let size = if is_dir { 4096 } else { meta.len() };
    let ino = fnv1a_64(guest_path);
    let mtime = meta
        .modified()
        .ok()
        .and_then(|t| t.duration_since(UNIX_EPOCH).ok())
        .unwrap_or(Duration::from_secs(1700000000));
    (
        perm,
        size,
        ino,
        if is_dir { 2 } else { 1 },
        mtime.as_secs() as i64,
        mtime.subsec_nanos() as i64,
    )
}

fn stat_resolved(
    proc: &Process,
    resolved: &ResolvedKind,
) -> Result<(u32, u64, u64, u32, i64, i64), i64> {
    match resolved {
        ResolvedKind::Host {
            host_path,
            guest_path,
        } => {
            let meta = fs::metadata(host_path).map_err(io_to_errno)?;
            let exe_hint = if !meta.is_dir() && meta.len() >= 4 {
                let mut magic = [0u8; 4];
                if let Ok(mut f) = fs::File::open(host_path) {
                    if f.read_exact(&mut magic).is_ok() {
                        magic == *b"\x7fELF" || magic.starts_with(b"#!")
                    } else {
                        false
                    }
                } else {
                    false
                }
            } else {
                false
            };
            Ok(host_meta_fields(&meta, guest_path, exe_hint))
        }
        ResolvedKind::Symlink { guest_path, target } => {
            Ok((0o120777, target.len() as u64, fnv1a_64(guest_path), 1, 1700000000, 0))
        }
        ResolvedKind::Dev { guest_path, name } => {
            if name.is_empty() {
                Ok((0o040755, 4096, fnv1a_64("/dev"), 2, 1700000000, 0))
            } else if matches!(name.as_str(), "stdin" | "stdout" | "stderr" | "fd") {
                Ok((0o120777, 15, fnv1a_64(guest_path), 1, 1700000000, 0))
            } else if matches!(name.as_str(), "null" | "zero" | "urandom" | "random" | "tty" | "console") {
                Ok((0o020666, 0, fnv1a_64(guest_path), 1, 1700000000, 0))
            } else {
                Err(-2) // ENOENT
            }
        }
        ResolvedKind::Proc { guest_path, rel } => {
            if rel.is_empty() {
                return Ok((0o040555, 4096, fnv1a_64("/proc"), 2, 1700000000, 0));
            }
            if rel == "self" {
                return Ok((0o120777, 5, fnv1a_64("/proc/self"), 1, 1700000000, 0));
            }
            if let Some(data) = proc.kernel.vfs.read_proc_file(rel, &proc.kernel, proc.pid) {
                return Ok((0o100444, data.len() as u64, fnv1a_64(guest_path), 1, 1700000000, 0));
            }
            if rel == "self/exe" || rel.ends_with("/exe") {
                return Ok((0o120777, proc.exe.len() as u64, fnv1a_64(guest_path), 1, 1700000000, 0));
            }
            if rel == "self/fd" || rel.ends_with("/fd") {
                return Ok((0o040555, 4096, fnv1a_64(guest_path), 2, 1700000000, 0));
            }
            let target_pid = rel.parse::<i32>().ok();
            if let Some(p) = target_pid {
                if proc.kernel.procs.lock().unwrap().contains_key(&p) {
                    return Ok((0o040555, 4096, fnv1a_64(guest_path), 2, 1700000000, 0));
                }
            }
            Err(-2)
        }
        ResolvedKind::Sys { guest_path, rel } => {
            if proc.kernel.vfs.is_sys_dir(rel) {
                Ok((0o040555, 4096, fnv1a_64(guest_path), 2, 1700000000, 0))
            } else if let Some(data) = proc.kernel.vfs.read_sys_file(rel) {
                Ok((0o100444, data.len() as u64, fnv1a_64(guest_path), 1, 1700000000, 0))
            } else {
                Err(-2)
            }
        }
    }
}

fn stat_open_fd(fd_entry: &FdEntry) -> (u32, u64, u64, u32, i64, i64) {
    let g = fd_entry.fd.lock().unwrap();
    match &*g {
        OpenFd::ConsoleIn(_) | OpenFd::ConsoleOut { .. } | OpenFd::DevNull | OpenFd::DevZero | OpenFd::DevUrandom => {
            (0o020666, 0, fnv1a_64(g.guest_path()), 1, 1700000000, 0)
        }
        OpenFd::PipeRead(_, _) | OpenFd::PipeWrite(_, _) => (0o010600, 0, 9999, 1, 1700000000, 0),
        OpenFd::VirtualFile(v) => {
            let mode = if v.is_dir { 0o040555 } else { 0o100444 };
            (mode, v.data.len() as u64, fnv1a_64(&v.guest_path), 1, 1700000000, 0)
        }
        OpenFd::HostFile(h) => {
            if let Ok(meta) = h.file.metadata() {
                host_meta_fields(&meta, &h.guest_path, false)
            } else {
                (0o100644, 0, fnv1a_64(&h.guest_path), 1, 1700000000, 0)
            }
        }
    }
}

fn open_resolved(proc: &Process, resolved: ResolvedKind, flags: u32) -> Result<OpenFd, i64> {
    match resolved {
        ResolvedKind::Host {
            host_path,
            guest_path,
        } => OpenFd::open_host(host_path, guest_path, flags),
        ResolvedKind::Symlink { .. } => Err(-40), // ELOOP if O_NOFOLLOW or symlink loop
        ResolvedKind::Dev { guest_path, name } => match name.as_str() {
            "" => Ok(OpenFd::VirtualFile(super::fd::VirtualFileState {
                guest_path,
                data: Vec::new(),
                pos: 0,
                is_dir: true,
                dir_entries: None,
                dir_pos: 0,
            })),
            "null" => Ok(OpenFd::DevNull),
            "zero" => Ok(OpenFd::DevZero),
            "urandom" | "random" => Ok(OpenFd::DevUrandom),
            "tty" | "console" => Ok(OpenFd::console_in()),
            _ => Err(-2),
        },
        ResolvedKind::Proc { guest_path, rel } => {
            if rel.is_empty()
                || rel == "self"
                || rel == "self/fd"
                || rel.ends_with("/fd")
                || rel.parse::<i32>().map(|p| proc.kernel.procs.lock().unwrap().contains_key(&p)).unwrap_or(false)
            {
                return Ok(OpenFd::VirtualFile(super::fd::VirtualFileState {
                    guest_path,
                    data: Vec::new(),
                    pos: 0,
                    is_dir: true,
                    dir_entries: None,
                    dir_pos: 0,
                }));
            }
            if let Some(data) = proc.kernel.vfs.read_proc_file(&rel, &proc.kernel, proc.pid) {
                return Ok(OpenFd::VirtualFile(super::fd::VirtualFileState {
                    guest_path,
                    data,
                    pos: 0,
                    is_dir: false,
                    dir_entries: None,
                    dir_pos: 0,
                }));
            }
            Err(-2)
        }
        ResolvedKind::Sys { guest_path, rel } => {
            if proc.kernel.vfs.is_sys_dir(&rel) {
                return Ok(OpenFd::VirtualFile(super::fd::VirtualFileState {
                    guest_path,
                    data: Vec::new(),
                    pos: 0,
                    is_dir: true,
                    dir_entries: None,
                    dir_pos: 0,
                }));
            }
            if let Some(data) = proc.kernel.vfs.read_sys_file(&rel) {
                return Ok(OpenFd::VirtualFile(super::fd::VirtualFileState {
                    guest_path,
                    data,
                    pos: 0,
                    is_dir: false,
                    dir_entries: None,
                    dir_pos: 0,
                }));
            }
            Err(-2)
        }
    }
}

pub fn handle(proc: &mut Process, resume_pc: u64) -> SyscallOutcome {
    let nr = proc.cpu.x(8);
    let a = [
        proc.cpu.x(0),
        proc.cpu.x(1),
        proc.cpu.x(2),
        proc.cpu.x(3),
        proc.cpu.x(4),
        proc.cpu.x(5),
    ];

    match nr {
        // getcwd(buf, size)
        17 => {
            let (buf, size) = (a[0], a[1] as usize);
            let bytes = [proc.cwd.as_bytes(), &[0]].concat();
            if bytes.len() > size {
                return SyscallOutcome::Continue(-34); // ERANGE
            }
            if proc.cpu.write(buf, &bytes).is_err() {
                return SyscallOutcome::Continue(-14);
            }
            SyscallOutcome::Continue(bytes.len() as i64)
        }

        // dup(oldfd)
        23 => {
            let old = a[0] as i32;
            let Some(e) = proc.fds.get(old).cloned() else {
                return SyscallOutcome::Continue(-9);
            };
            let new_fd = proc.fds.alloc(0, FdEntry { fd: e.fd, cloexec: false });
            proc.refresh_proc_snapshots();
            SyscallOutcome::Continue(new_fd as i64)
        }

        // dup3(oldfd, newfd, flags)
        24 => {
            let (old, new, flags) = (a[0] as i32, a[1] as i32, a[2] as u32);
            if old == new || new < 0 {
                return SyscallOutcome::Continue(-22);
            }
            let Some(e) = proc.fds.get(old).cloned() else {
                return SyscallOutcome::Continue(-9);
            };
            let cloexec = (flags & O_CLOEXEC) != 0;
            proc.fds.insert_at(new, FdEntry { fd: e.fd, cloexec });
            proc.refresh_proc_snapshots();
            SyscallOutcome::Continue(new as i64)
        }

        // fcntl(fd, cmd, arg)
        25 => {
            let (fd, cmd, arg) = (a[0] as i32, a[1], a[2]);
            match cmd {
                F_DUPFD | F_DUPFD_CLOEXEC => {
                    let Some(e) = proc.fds.get(fd).cloned() else {
                        return SyscallOutcome::Continue(-9);
                    };
                    let cloexec = cmd == F_DUPFD_CLOEXEC;
                    let n = proc.fds.alloc(arg as i32, FdEntry { fd: e.fd, cloexec });
                    proc.refresh_proc_snapshots();
                    SyscallOutcome::Continue(n as i64)
                }
                F_GETFD => match proc.fds.get(fd) {
                    Some(e) => SyscallOutcome::Continue(if e.cloexec { 1 } else { 0 }),
                    None => SyscallOutcome::Continue(-9),
                },
                F_SETFD => {
                    let Some(mut e) = proc.fds.remove(fd) else {
                        return SyscallOutcome::Continue(-9);
                    };
                    e.cloexec = (arg & 1) != 0;
                    proc.fds.insert_at(fd, e);
                    SyscallOutcome::Continue(0)
                }
                F_GETFL => match proc.fds.get(fd) {
                    Some(e) => {
                        let g = e.fd.lock().unwrap();
                        let fl = match &*g {
                            OpenFd::HostFile(h) => {
                                (if h.append { 0o2000 } else { 0 })
                                    | (if h.nonblock { O_NONBLOCK } else { 0 })
                            }
                            OpenFd::PipeRead(_, nb) | OpenFd::PipeWrite(_, nb) => {
                                if *nb { O_NONBLOCK } else { 0 }
                            }
                            _ => 0,
                        };
                        SyscallOutcome::Continue(fl as i64)
                    }
                    None => SyscallOutcome::Continue(-9),
                },
                F_SETFL => match proc.fds.get(fd) {
                    Some(e) => {
                        let mut g = e.fd.lock().unwrap();
                        let nb = (arg as u32 & O_NONBLOCK) != 0;
                        match &mut *g {
                            OpenFd::HostFile(h) => {
                                h.append = (arg as u32 & 0o2000) != 0;
                                h.nonblock = nb;
                            }
                            OpenFd::PipeRead(_, b) | OpenFd::PipeWrite(_, b) => *b = nb,
                            _ => {}
                        }
                        SyscallOutcome::Continue(0)
                    }
                    None => SyscallOutcome::Continue(-9),
                },
                _ => SyscallOutcome::Continue(0),
            }
        }

        // ioctl(fd, req, arg)
        29 => {
            let (fd, req, arg) = (a[0] as i32, a[1], a[2]);
            let Some(e) = proc.fds.get(fd).cloned() else {
                return SyscallOutcome::Continue(-9);
            };
            let mut g = e.fd.lock().unwrap();
            match (&mut *g, req) {
                (OpenFd::ConsoleIn(tty), TCGETS) => {
                    if !tty.is_console {
                        return SyscallOutcome::Continue(-25); // ENOTTY
                    }
                    if proc.cpu.write(arg, &tty.termios).is_err() {
                        return SyscallOutcome::Continue(-14);
                    }
                    SyscallOutcome::Continue(0)
                }
                (OpenFd::ConsoleIn(tty), TCSETS | TCSETSW | TCSETSF) => {
                    if !tty.is_console {
                        return SyscallOutcome::Continue(-25);
                    }
                    let mut buf = [0u8; 60];
                    if proc.cpu.read(arg, &mut buf).is_err() {
                        return SyscallOutcome::Continue(-14);
                    }
                    tty.termios = buf;
                    tty.apply_console_mode();
                    SyscallOutcome::Continue(0)
                }
                (OpenFd::ConsoleIn(_), TIOCGWINSZ) | (OpenFd::ConsoleOut { .. }, TIOCGWINSZ) => {
                    let is_con = match &*g {
                        OpenFd::ConsoleIn(t) => t.is_console,
                        _ => true,
                    };
                    if !is_con {
                        return SyscallOutcome::Continue(-25);
                    }
                    let ws = super::fd::query_winsize();
                    if proc.cpu.write(arg, &ws).is_err() {
                        return SyscallOutcome::Continue(-14);
                    }
                    SyscallOutcome::Continue(0)
                }
                (OpenFd::ConsoleIn(tty), TIOCSWINSZ) => {
                    if !tty.is_console { -25 } else { 0 }.into_outcome()
                }
                (OpenFd::ConsoleIn(tty), TIOCGPGRP) => {
                    if !tty.is_console {
                        return SyscallOutcome::Continue(-25);
                    }
                    let _ = proc.cpu.write_u32(arg, tty.fg_pgid as u32);
                    SyscallOutcome::Continue(0)
                }
                (OpenFd::ConsoleIn(tty), TIOCSPGRP) => {
                    if !tty.is_console {
                        return SyscallOutcome::Continue(-25);
                    }
                    if let Ok(v) = proc.cpu.read_u32(arg) {
                        tty.fg_pgid = v as i32;
                    }
                    SyscallOutcome::Continue(0)
                }
                (OpenFd::ConsoleOut { .. }, TCGETS) => {
                    let h = std::io::IsTerminal::is_terminal(&std::io::stdout());
                    if !h {
                        return SyscallOutcome::Continue(-25);
                    }
                    let tty = OpenFd::console_in();
                    if let OpenFd::ConsoleIn(t) = tty {
                        let _ = proc.cpu.write(arg, &t.termios);
                    }
                    SyscallOutcome::Continue(0)
                }
                (OpenFd::PipeRead(end, _), FIONREAD) => {
                    let n = end.0.inner.lock().unwrap().buf.len() as u32;
                    let _ = proc.cpu.write_u32(arg, n);
                    SyscallOutcome::Continue(0)
                }
                (OpenFd::PipeRead(_, nb), FIONBIO) | (OpenFd::PipeWrite(_, nb), FIONBIO) => {
                    let v = proc.cpu.read_u32(arg).unwrap_or(0);
                    *nb = v != 0;
                    SyscallOutcome::Continue(0)
                }
                _ => SyscallOutcome::Continue(-25), // ENOTTY
            }
        }

        // mkdirat(dirfd, pathname, mode)
        34 => {
            let Ok(base) = dirfd_base(proc, a[0] as i32) else {
                return SyscallOutcome::Continue(-9);
            };
            let Ok(raw) = proc.cpu.read_string(a[1]) else {
                return SyscallOutcome::Continue(-14);
            };
            let parent_raw = parent_of(&raw);
            let leaf = raw.trim_end_matches('/').rsplit('/').next().unwrap_or("");
            if leaf.is_empty() {
                return SyscallOutcome::Continue(-17);
            }
            let target_parent = if raw.contains('/') {
                match proc.kernel.vfs.resolve(&base, &parent_raw, true) {
                    Ok(ResolvedKind::Host { guest_path, .. }) => guest_path,
                    Ok(_) => return SyscallOutcome::Continue(-13),
                    Err(e) => return SyscallOutcome::Continue(e),
                }
            } else {
                base
            };
            let full_guest = if target_parent == "/" {
                format!("/{leaf}")
            } else {
                format!("{target_parent}/{leaf}")
            };
            let host = proc.kernel.vfs.host_path_for(&full_guest);
            match fs::create_dir(&host) {
                Ok(()) => SyscallOutcome::Continue(0),
                Err(e) => SyscallOutcome::Continue(io_to_errno(e)),
            }
        }

        // unlinkat(dirfd, pathname, flags)
        35 => {
            let Ok(base) = dirfd_base(proc, a[0] as i32) else {
                return SyscallOutcome::Continue(-9);
            };
            let Ok(raw) = proc.cpu.read_string(a[1]) else {
                return SyscallOutcome::Continue(-14);
            };
            let flags = a[2] as u32;
            match proc.kernel.vfs.resolve(&base, &raw, false) {
                Ok(ResolvedKind::Symlink { guest_path, .. }) => {
                    if (flags & AT_REMOVEDIR) != 0 {
                        return SyscallOutcome::Continue(-20); // ENOTDIR
                    }
                    proc.kernel.vfs.remove_symlink(&guest_path);
                    SyscallOutcome::Continue(0)
                }
                Ok(ResolvedKind::Host { host_path, .. }) => {
                    let r = if (flags & AT_REMOVEDIR) != 0 {
                        fs::remove_dir(&host_path)
                    } else if host_path.is_dir() {
                        return SyscallOutcome::Continue(-21); // EISDIR
                    } else {
                        fs::remove_file(&host_path)
                    };
                    match r {
                        Ok(()) => SyscallOutcome::Continue(0),
                        Err(e) => SyscallOutcome::Continue(io_to_errno(e)),
                    }
                }
                Ok(_) => SyscallOutcome::Continue(-13),
                Err(e) => SyscallOutcome::Continue(e),
            }
        }

        // symlinkat(target, newdirfd, linkpath)
        36 => {
            let Ok(target) = proc.cpu.read_string(a[0]) else {
                return SyscallOutcome::Continue(-14);
            };
            let Ok(base) = dirfd_base(proc, a[1] as i32) else {
                return SyscallOutcome::Continue(-9);
            };
            let Ok(raw) = proc.cpu.read_string(a[2]) else {
                return SyscallOutcome::Continue(-14);
            };
            let link_guest = match proc.kernel.vfs.resolve(&base, &raw, false) {
                Ok(ResolvedKind::Symlink { .. }) => return SyscallOutcome::Continue(-17), // EEXIST
                Ok(ResolvedKind::Host {
                    host_path,
                    guest_path,
                }) => {
                    if host_path.exists() {
                        return SyscallOutcome::Continue(-17);
                    }
                    guest_path
                }
                Ok(_) => return SyscallOutcome::Continue(-13),
                Err(e) => return SyscallOutcome::Continue(e),
            };
            match proc.kernel.vfs.add_symlink(&link_guest, &target) {
                Ok(()) => SyscallOutcome::Continue(0),
                Err(e) => SyscallOutcome::Continue(e),
            }
        }

        // linkat(olddirfd, oldpath, newdirfd, newpath, flags)
        37 => {
            let Ok(old_base) = dirfd_base(proc, a[0] as i32) else {
                return SyscallOutcome::Continue(-9);
            };
            let Ok(old_raw) = proc.cpu.read_string(a[1]) else {
                return SyscallOutcome::Continue(-14);
            };
            let Ok(new_base) = dirfd_base(proc, a[2] as i32) else {
                return SyscallOutcome::Continue(-9);
            };
            let Ok(new_raw) = proc.cpu.read_string(a[3]) else {
                return SyscallOutcome::Continue(-14);
            };
            let Ok(ResolvedKind::Host {
                host_path: old_host,
                ..
            }) = proc.kernel.vfs.resolve(&old_base, &old_raw, true)
            else {
                return SyscallOutcome::Continue(-2);
            };
            let Ok(ResolvedKind::Host {
                host_path: new_host,
                ..
            }) = proc.kernel.vfs.resolve(&new_base, &new_raw, false)
            else {
                return SyscallOutcome::Continue(-2);
            };
            match fs::hard_link(&old_host, &new_host).or_else(|_| fs::copy(&old_host, &new_host).map(|_| ())) {
                Ok(()) => SyscallOutcome::Continue(0),
                Err(e) => SyscallOutcome::Continue(io_to_errno(e)),
            }
        }

        // renameat(38) / renameat2(276)
        38 | 276 => {
            let Ok(old_base) = dirfd_base(proc, a[0] as i32) else {
                return SyscallOutcome::Continue(-9);
            };
            let Ok(old_raw) = proc.cpu.read_string(a[1]) else {
                return SyscallOutcome::Continue(-14);
            };
            let Ok(new_base) = dirfd_base(proc, a[2] as i32) else {
                return SyscallOutcome::Continue(-9);
            };
            let Ok(new_raw) = proc.cpu.read_string(a[3]) else {
                return SyscallOutcome::Continue(-14);
            };
            let Ok(old_res) = proc.kernel.vfs.resolve(&old_base, &old_raw, false) else {
                return SyscallOutcome::Continue(-2);
            };
            let Ok(new_res) = proc.kernel.vfs.resolve(&new_base, &new_raw, false) else {
                return SyscallOutcome::Continue(-2);
            };
            match (old_res, new_res) {
                (
                    ResolvedKind::Symlink {
                        guest_path: old_g,
                        target,
                    },
                    ResolvedKind::Host {
                        guest_path: new_g,
                        ..
                    },
                ) => {
                    proc.kernel.vfs.remove_symlink(&old_g);
                    let _ = proc.kernel.vfs.add_symlink(&new_g, &target);
                    SyscallOutcome::Continue(0)
                }
                (
                    ResolvedKind::Host {
                        host_path: old_h,
                        ..
                    },
                    ResolvedKind::Host {
                        host_path: new_h,
                        ..
                    },
                ) => {
                    if new_h.is_file() {
                        let _ = fs::remove_file(&new_h);
                    }
                    match fs::rename(&old_h, &new_h) {
                        Ok(()) => SyscallOutcome::Continue(0),
                        Err(e) => SyscallOutcome::Continue(io_to_errno(e)),
                    }
                }
                _ => SyscallOutcome::Continue(-13),
            }
        }

        // statfs(43) / fstatfs(44)
        43 | 44 => {
            let buf_addr = a[1];
            let mut st = [0u8; 120];
            st[0..8].copy_from_slice(&0xEF53u64.to_le_bytes()); // EXT4_SUPER_MAGIC
            st[8..16].copy_from_slice(&4096u64.to_le_bytes()); // f_bsize
            st[16..24].copy_from_slice(&1_000_000u64.to_le_bytes()); // f_blocks
            st[24..32].copy_from_slice(&500_000u64.to_le_bytes()); // f_bfree
            st[32..40].copy_from_slice(&500_000u64.to_le_bytes()); // f_bavail
            st[40..48].copy_from_slice(&100_000u64.to_le_bytes()); // f_files
            st[48..56].copy_from_slice(&90_000u64.to_le_bytes()); // f_ffree
            st[64..72].copy_from_slice(&255u64.to_le_bytes()); // f_namelen
            st[72..80].copy_from_slice(&4096u64.to_le_bytes()); // f_frsize
            let _ = proc.cpu.write(buf_addr, &st);
            SyscallOutcome::Continue(0)
        }

        // truncate(45)
        45 => {
            let Ok(raw) = proc.cpu.read_string(a[0]) else {
                return SyscallOutcome::Continue(-14);
            };
            let len = a[1];
            match proc.kernel.vfs.resolve(&proc.cwd, &raw, true) {
                Ok(ResolvedKind::Host { host_path, .. }) => match fs::OpenOptions::new().write(true).open(&host_path) {
                    Ok(f) => match f.set_len(len) {
                        Ok(()) => SyscallOutcome::Continue(0),
                        Err(e) => SyscallOutcome::Continue(io_to_errno(e)),
                    },
                    Err(e) => SyscallOutcome::Continue(io_to_errno(e)),
                },
                Ok(_) => SyscallOutcome::Continue(-13),
                Err(e) => SyscallOutcome::Continue(e),
            }
        }

        // ftruncate(46)
        46 => {
            let (fd, len) = (a[0] as i32, a[1]);
            let Some(e) = proc.fds.get(fd).cloned() else {
                return SyscallOutcome::Continue(-9);
            };
            let g = e.fd.lock().unwrap();
            match &*g {
                OpenFd::HostFile(h) => match h.file.set_len(len) {
                    Ok(()) => SyscallOutcome::Continue(0),
                    Err(err) => SyscallOutcome::Continue(io_to_errno(err)),
                },
                _ => SyscallOutcome::Continue(-22),
            }
        }

        // faccessat(48) / faccessat2(439)
        48 | 439 => {
            let Ok(base) = dirfd_base(proc, a[0] as i32) else {
                return SyscallOutcome::Continue(-9);
            };
            let Ok(raw) = proc.cpu.read_string(a[1]) else {
                return SyscallOutcome::Continue(-14);
            };
            let resolved = match proc.kernel.vfs.resolve(&base, &raw, true) {
                Ok(r) => r,
                Err(e) => return SyscallOutcome::Continue(e),
            };
            match stat_resolved(proc, &resolved) {
                Ok(_) => SyscallOutcome::Continue(0),
                Err(e) => SyscallOutcome::Continue(e),
            }
        }

        // chdir(path)
        49 => {
            let Ok(raw) = proc.cpu.read_string(a[0]) else {
                return SyscallOutcome::Continue(-14);
            };
            match proc.kernel.vfs.resolve(&proc.cwd, &raw, true) {
                Ok(ResolvedKind::Host {
                    host_path,
                    guest_path,
                }) => {
                    if !host_path.exists() {
                        return SyscallOutcome::Continue(-2);
                    }
                    if !host_path.is_dir() {
                        return SyscallOutcome::Continue(-20);
                    }
                    proc.cwd = guest_path;
                    SyscallOutcome::Continue(0)
                }
                Ok(ResolvedKind::Dev { guest_path, name }) if name.is_empty() => {
                    proc.cwd = guest_path;
                    SyscallOutcome::Continue(0)
                }
                Ok(ResolvedKind::Proc { guest_path, rel }) if rel.is_empty() || rel == "self" || rel == "self/fd" => {
                    proc.cwd = guest_path;
                    SyscallOutcome::Continue(0)
                }
                Ok(_) => SyscallOutcome::Continue(-20),
                Err(e) => SyscallOutcome::Continue(e),
            }
        }

        // fchdir(fd)
        50 => {
            let fd = a[0] as i32;
            let Some(e) = proc.fds.get(fd).cloned() else {
                return SyscallOutcome::Continue(-9);
            };
            let g = e.fd.lock().unwrap();
            match &*g {
                OpenFd::HostFile(h) if h.is_dir => {
                    proc.cwd = h.guest_path.clone();
                    SyscallOutcome::Continue(0)
                }
                OpenFd::VirtualFile(v) if v.is_dir => {
                    proc.cwd = v.guest_path.clone();
                    SyscallOutcome::Continue(0)
                }
                _ => SyscallOutcome::Continue(-20),
            }
        }

        // fchmod / fchmodat / fchownat / fchown
        52 | 53 | 54 | 55 => SyscallOutcome::Continue(0),

        // openat(dirfd, pathname, flags, mode)
        56 => {
            let dirfd = a[0] as i32;
            let Ok(base) = dirfd_base(proc, dirfd) else {
                return SyscallOutcome::Continue(-9);
            };
            let Ok(raw) = proc.cpu.read_string(a[1]) else {
                return SyscallOutcome::Continue(-14);
            };
            let flags = a[2] as u32;
            let o_nofollow = 0o400000;
            let follow = (flags & o_nofollow) == 0;
            let resolved = match proc.kernel.vfs.resolve(&base, &raw, follow) {
                Ok(r) => r,
                Err(e) => return SyscallOutcome::Continue(e),
            };
            match open_resolved(proc, resolved, flags) {
                Ok(open) => {
                    let cloexec = (flags & O_CLOEXEC) != 0;
                    let fd = proc.fds.alloc(0, FdEntry::new(open, cloexec));
                    proc.refresh_proc_snapshots();
                    trace_log(proc, format!("openat({raw:?}, {flags:#o}) = {fd}"));
                    SyscallOutcome::Continue(fd as i64)
                }
                Err(e) => {
                    trace_log(proc, format!("openat({raw:?}, {flags:#o}) = {e}"));
                    SyscallOutcome::Continue(e)
                }
            }
        }

        // close(fd)
        57 => {
            let fd = a[0] as i32;
            if proc.fds.remove(fd).is_some() {
                proc.refresh_proc_snapshots();
                SyscallOutcome::Continue(0)
            } else {
                SyscallOutcome::Continue(-9)
            }
        }

        // pipe2(pipefd[2], flags)
        59 => {
            let (out_addr, flags) = (a[0], a[1] as u32);
            let cloexec = (flags & O_CLOEXEC) != 0;
            let nonblock = (flags & O_NONBLOCK) != 0;
            let (r_end, w_end) = PipeState::new_pair();
            let rfd = proc
                .fds
                .alloc(0, FdEntry::new(OpenFd::PipeRead(r_end, nonblock), cloexec));
            let wfd = proc
                .fds
                .alloc(0, FdEntry::new(OpenFd::PipeWrite(w_end, nonblock), cloexec));
            if proc.cpu.write_u32(out_addr, rfd as u32).is_err()
                || proc.cpu.write_u32(out_addr + 4, wfd as u32).is_err()
            {
                proc.fds.remove(rfd);
                proc.fds.remove(wfd);
                return SyscallOutcome::Continue(-14);
            }
            proc.refresh_proc_snapshots();
            SyscallOutcome::Continue(0)
        }

        // getdents64(fd, dirp, count)
        61 => {
            let (fd, dirp, count) = (a[0] as i32, a[1], a[2] as usize);
            let Some(e) = proc.fds.get(fd).cloned() else {
                return SyscallOutcome::Continue(-9);
            };
            let mut g = e.fd.lock().unwrap();
            let (entries, pos) = match &mut *g {
                OpenFd::HostFile(h) if h.is_dir => {
                    if h.dir_entries.is_none() {
                        match proc.kernel.vfs.list_dir(&h.guest_path, &proc.kernel, proc.pid) {
                            Ok(v) => h.dir_entries = Some(v),
                            Err(err) => return SyscallOutcome::Continue(err),
                        }
                    }
                    (h.dir_entries.as_ref().unwrap(), &mut h.dir_pos)
                }
                OpenFd::VirtualFile(v) if v.is_dir => {
                    if v.dir_entries.is_none() {
                        match proc.kernel.vfs.list_dir(&v.guest_path, &proc.kernel, proc.pid) {
                            Ok(list) => v.dir_entries = Some(list),
                            Err(err) => return SyscallOutcome::Continue(err),
                        }
                    }
                    (v.dir_entries.as_ref().unwrap(), &mut v.dir_pos)
                }
                _ => return SyscallOutcome::Continue(-20), // ENOTDIR
            };

            let mut written = 0usize;
            while *pos < entries.len() {
                let item = &entries[*pos];
                let name_bytes = item.name.as_bytes();
                let raw_len = 19 + name_bytes.len() + 1;
                let reclen = (raw_len + 7) & !7;
                if written + reclen > count {
                    if written == 0 {
                        return SyscallOutcome::Continue(-22); // EINVAL
                    }
                    break;
                }
                let mut rec = vec![0u8; reclen];
                rec[0..8].copy_from_slice(&item.ino.to_le_bytes());
                rec[8..16].copy_from_slice(&((*pos + 1) as i64).to_le_bytes());
                rec[16..18].copy_from_slice(&(reclen as u16).to_le_bytes());
                rec[18] = item.d_type;
                rec[19..19 + name_bytes.len()].copy_from_slice(name_bytes);
                if proc.cpu.write(dirp + written as u64, &rec).is_err() {
                    return SyscallOutcome::Continue(-14);
                }
                written += reclen;
                *pos += 1;
            }
            SyscallOutcome::Continue(written as i64)
        }

        // lseek(fd, offset, whence)
        62 => {
            let (fd, offset, whence) = (a[0] as i32, a[1] as i64, a[2] as u32);
            let Some(e) = proc.fds.get(fd).cloned() else {
                return SyscallOutcome::Continue(-9);
            };
            let mut g = e.fd.lock().unwrap();
            match &mut *g {
                OpenFd::HostFile(h) => {
                    if h.is_dir {
                        if whence == 0 && offset == 0 {
                            h.dir_pos = 0;
                            h.dir_entries = None;
                            return SyscallOutcome::Continue(0);
                        }
                        return SyscallOutcome::Continue(0);
                    }
                    let sf = match whence {
                        0 => SeekFrom::Start(offset as u64),
                        1 => SeekFrom::Current(offset),
                        2 => SeekFrom::End(offset),
                        _ => return SyscallOutcome::Continue(-22),
                    };
                    match h.file.seek(sf) {
                        Ok(p) => SyscallOutcome::Continue(p as i64),
                        Err(err) => SyscallOutcome::Continue(io_to_errno(err)),
                    }
                }
                OpenFd::VirtualFile(v) => {
                    let next = match whence {
                        0 => offset,
                        1 => v.pos as i64 + offset,
                        2 => v.data.len() as i64 + offset,
                        _ => return SyscallOutcome::Continue(-22),
                    };
                    if next < 0 {
                        return SyscallOutcome::Continue(-22);
                    }
                    v.pos = next as usize;
                    SyscallOutcome::Continue(next)
                }
                OpenFd::PipeRead(_, _) | OpenFd::PipeWrite(_, _) => SyscallOutcome::Continue(-29), // ESPIPE
                _ => SyscallOutcome::Continue(0),
            }
        }

        // read(fd, buf, count)
        63 => {
            let (fd, buf_addr, count) = (a[0] as i32, a[1], a[2] as usize);
            let Some(e) = proc.fds.get(fd).cloned() else {
                return SyscallOutcome::Continue(-9);
            };
            if count == 0 {
                return SyscallOutcome::Continue(0);
            }
            let mut buf = vec![0u8; count.min(4 * 1024 * 1024)];
            let res = {
                let mut g = e.fd.lock().unwrap();
                g.read(&mut buf)
            };
            match res {
                Ok(n) => {
                    if n > 0 && proc.cpu.write(buf_addr, &buf[..n]).is_err() {
                        return SyscallOutcome::Continue(-14);
                    }
                    SyscallOutcome::Continue(n as i64)
                }
                Err(err) => SyscallOutcome::Continue(err),
            }
        }

        // write(fd, buf, count)
        64 => {
            let (fd, buf_addr, count) = (a[0] as i32, a[1], a[2] as usize);
            let Some(e) = proc.fds.get(fd).cloned() else {
                return SyscallOutcome::Continue(-9);
            };
            if count == 0 {
                return SyscallOutcome::Continue(0);
            }
            let Ok(data) = proc.cpu.read_vec(buf_addr, count.min(4 * 1024 * 1024)) else {
                return SyscallOutcome::Continue(-14);
            };
            let res = {
                let mut g = e.fd.lock().unwrap();
                g.write(&data)
            };
            match res {
                Ok(n) => SyscallOutcome::Continue(n as i64),
                Err(err) => SyscallOutcome::Continue(err),
            }
        }

        // readv(fd, iov, iovcnt)
        65 => {
            let (fd, iov_addr, iovcnt) = (a[0] as i32, a[1], a[2] as usize);
            let Some(e) = proc.fds.get(fd).cloned() else {
                return SyscallOutcome::Continue(-9);
            };
            let mut total = 0usize;
            for i in 0..iovcnt.min(1024) {
                let base = proc.cpu.read_u64(iov_addr + (i as u64) * 16).unwrap_or(0);
                let len = proc.cpu.read_u64(iov_addr + (i as u64) * 16 + 8).unwrap_or(0) as usize;
                if len == 0 {
                    continue;
                }
                let mut buf = vec![0u8; len.min(4 * 1024 * 1024)];
                let n = match e.fd.lock().unwrap().read(&mut buf) {
                    Ok(n) => n,
                    Err(err) => {
                        return SyscallOutcome::Continue(if total > 0 { total as i64 } else { err });
                    }
                };
                if n > 0 && proc.cpu.write(base, &buf[..n]).is_err() {
                    return SyscallOutcome::Continue(-14);
                }
                total += n;
                if n < len {
                    break;
                }
            }
            SyscallOutcome::Continue(total as i64)
        }

        // writev(fd, iov, iovcnt)
        66 => {
            let (fd, iov_addr, iovcnt) = (a[0] as i32, a[1], a[2] as usize);
            let Some(e) = proc.fds.get(fd).cloned() else {
                return SyscallOutcome::Continue(-9);
            };
            let mut combined = Vec::new();
            for i in 0..iovcnt.min(1024) {
                let base = proc.cpu.read_u64(iov_addr + (i as u64) * 16).unwrap_or(0);
                let len = proc.cpu.read_u64(iov_addr + (i as u64) * 16 + 8).unwrap_or(0) as usize;
                if len == 0 {
                    continue;
                }
                let Ok(chunk) = proc.cpu.read_vec(base, len.min(4 * 1024 * 1024)) else {
                    return SyscallOutcome::Continue(-14);
                };
                combined.extend_from_slice(&chunk);
            }
            let res = e.fd.lock().unwrap().write(&combined);
            match res {
                Ok(n) => SyscallOutcome::Continue(n as i64),
                Err(err) => SyscallOutcome::Continue(err),
            }
        }

        // pread64(fd, buf, count, offset)
        67 => {
            let (fd, buf_addr, count, offset) = (a[0] as i32, a[1], a[2] as usize, a[3]);
            let Some(e) = proc.fds.get(fd).cloned() else {
                return SyscallOutcome::Continue(-9);
            };
            let mut g = e.fd.lock().unwrap();
            match &mut *g {
                OpenFd::HostFile(h) => {
                    let cur = h.file.stream_position().unwrap_or(0);
                    let _ = h.file.seek(SeekFrom::Start(offset));
                    let mut buf = vec![0u8; count.min(4 * 1024 * 1024)];
                    let res = h.file.read(&mut buf).map_err(io_to_errno);
                    let _ = h.file.seek(SeekFrom::Start(cur));
                    match res {
                        Ok(n) => {
                            if n > 0 && proc.cpu.write(buf_addr, &buf[..n]).is_err() {
                                return SyscallOutcome::Continue(-14);
                            }
                            SyscallOutcome::Continue(n as i64)
                        }
                        Err(err) => SyscallOutcome::Continue(err),
                    }
                }
                _ => SyscallOutcome::Continue(-29),
            }
        }

        // pwrite64(fd, buf, count, offset)
        68 => {
            let (fd, buf_addr, count, offset) = (a[0] as i32, a[1], a[2] as usize, a[3]);
            let Some(e) = proc.fds.get(fd).cloned() else {
                return SyscallOutcome::Continue(-9);
            };
            let Ok(data) = proc.cpu.read_vec(buf_addr, count.min(4 * 1024 * 1024)) else {
                return SyscallOutcome::Continue(-14);
            };
            let mut g = e.fd.lock().unwrap();
            match &mut *g {
                OpenFd::HostFile(h) => {
                    let cur = h.file.stream_position().unwrap_or(0);
                    let _ = h.file.seek(SeekFrom::Start(offset));
                    let res = h.file.write(&data).map_err(io_to_errno);
                    let _ = h.file.seek(SeekFrom::Start(cur));
                    match res {
                        Ok(n) => SyscallOutcome::Continue(n as i64),
                        Err(err) => SyscallOutcome::Continue(err),
                    }
                }
                _ => SyscallOutcome::Continue(-29),
            }
        }

        // sendfile(out_fd, in_fd, offset_ptr, count)
        71 => {
            let (out_fd, in_fd, off_ptr, count) = (a[0] as i32, a[1] as i32, a[2], a[3] as usize);
            let (Some(in_e), Some(out_e)) = (proc.fds.get(in_fd).cloned(), proc.fds.get(out_fd).cloned()) else {
                return SyscallOutcome::Continue(-9);
            };
            let mut buf = vec![0u8; count.min(256 * 1024)];
            let read_n = {
                let mut g = in_e.fd.lock().unwrap();
                if off_ptr != 0 {
                    if let OpenFd::HostFile(h) = &mut *g {
                        let off = proc.cpu.read_u64(off_ptr).unwrap_or(0);
                        let _ = h.file.seek(SeekFrom::Start(off));
                    }
                }
                match g.read(&mut buf) {
                    Ok(n) => n,
                    Err(err) => return SyscallOutcome::Continue(err),
                }
            };
            if off_ptr != 0 {
                let off = proc.cpu.read_u64(off_ptr).unwrap_or(0);
                let _ = proc.cpu.write_u64(off_ptr, off + read_n as u64);
            }
            if read_n == 0 {
                return SyscallOutcome::Continue(0);
            }
            let res = out_e.fd.lock().unwrap().write(&buf[..read_n]);
            match res {
                Ok(n) => SyscallOutcome::Continue(n as i64),
                Err(err) => SyscallOutcome::Continue(err),
            }
        }

        // pselect6(nfds, readfds, writefds, exceptfds, timeout, sigmask)
        72 => {
            let (nfds, rfds_p, wfds_p, timeout_p) = (a[0] as usize, a[1], a[2], a[4]);
            let timeout_ms = if timeout_p == 0 {
                -1i64
            } else {
                let sec = proc.cpu.read_u64(timeout_p).unwrap_or(0) as i64;
                let nsec = proc.cpu.read_u64(timeout_p + 8).unwrap_or(0) as i64;
                sec.saturating_mul(1000) + nsec / 1_000_000
            };
            let words = (nfds + 63) / 64;
            let mut rbits = if rfds_p != 0 && words > 0 {
                (0..words).map(|i| proc.cpu.read_u64(rfds_p + i as u64 * 8).unwrap_or(0)).collect()
            } else {
                vec![0u64; words]
            };
            let mut wbits = if wfds_p != 0 && words > 0 {
                (0..words).map(|i| proc.cpu.read_u64(wfds_p + i as u64 * 8).unwrap_or(0)).collect()
            } else {
                vec![0u64; words]
            };

            let mut list = Vec::new();
            let mut meta = Vec::new();
            for fd in 0..nfds {
                let want_r = rfds_p != 0 && ((rbits[fd / 64] >> (fd % 64)) & 1) != 0;
                let want_w = wfds_p != 0 && ((wbits[fd / 64] >> (fd % 64)) & 1) != 0;
                if want_r || want_w {
                    if let Some(e) = proc.fds.get(fd as i32) {
                        let ev = (if want_r { POLLIN } else { 0 }) | (if want_w { POLLOUT } else { 0 });
                        list.push((e.fd.clone(), ev));
                        meta.push(fd);
                    }
                }
            }
            let revents = wait_poll(&list, timeout_ms);
            rbits.fill(0);
            wbits.fill(0);
            let mut ready = 0i64;
            for (i, &rev) in revents.iter().enumerate() {
                let fd = meta[i];
                if (rev & (POLLIN | 0x18)) != 0 && rfds_p != 0 {
                    rbits[fd / 64] |= 1u64 << (fd % 64);
                    ready += 1;
                }
                if (rev & POLLOUT) != 0 && wfds_p != 0 {
                    wbits[fd / 64] |= 1u64 << (fd % 64);
                    ready += 1;
                }
            }
            if rfds_p != 0 {
                for (i, &w) in rbits.iter().enumerate() {
                    let _ = proc.cpu.write_u64(rfds_p + i as u64 * 8, w);
                }
            }
            if wfds_p != 0 {
                for (i, &w) in wbits.iter().enumerate() {
                    let _ = proc.cpu.write_u64(wfds_p + i as u64 * 8, w);
                }
            }
            SyscallOutcome::Continue(ready)
        }

        // ppoll(fds, nfds, tmo_p, sigmask)
        73 => {
            let (fds_addr, nfds, tmo_p) = (a[0], a[1] as usize, a[2]);
            let timeout_ms = if tmo_p == 0 {
                -1i64
            } else {
                let sec = proc.cpu.read_u64(tmo_p).unwrap_or(0) as i64;
                let nsec = proc.cpu.read_u64(tmo_p + 8).unwrap_or(0) as i64;
                sec.saturating_mul(1000) + nsec / 1_000_000
            };
            let mut items = Vec::with_capacity(nfds);
            let mut fds_raw = Vec::with_capacity(nfds);
            for i in 0..nfds.min(1024) {
                let base = fds_addr + (i as u64) * 8;
                let fd = proc.cpu.read_u32(base).unwrap_or(0) as i32;
                let ev = proc.cpu.read_u16(base + 4).unwrap_or(0) as i16;
                fds_raw.push((base, fd, ev));
                if let Some(e) = proc.fds.get(fd) {
                    items.push((e.fd.clone(), ev));
                } else {
                    items.push((std::sync::Arc::new(std::sync::Mutex::new(OpenFd::DevNull)), 0));
                }
            }
            let revents = wait_poll(&items, timeout_ms);
            let mut count = 0i64;
            for (i, &rev) in revents.iter().enumerate() {
                let (base, fd, _) = fds_raw[i];
                let r = if fd < 0 { 0 } else if proc.fds.get(fd).is_none() { 0x0020i16 } else { rev };
                if r != 0 {
                    count += 1;
                }
                let _ = proc.cpu.write(base + 6, &r.to_le_bytes());
            }
            SyscallOutcome::Continue(count)
        }

        // readlinkat(dirfd, pathname, buf, bufsiz)
        78 => {
            let Ok(base) = dirfd_base(proc, a[0] as i32) else {
                return SyscallOutcome::Continue(-9);
            };
            let Ok(raw) = proc.cpu.read_string(a[1]) else {
                return SyscallOutcome::Continue(-14);
            };
            let (buf, bufsiz) = (a[2], a[3] as usize);
            let target = match proc.kernel.vfs.resolve(&base, &raw, false) {
                Ok(ResolvedKind::Symlink { target, .. }) => target,
                Ok(ResolvedKind::Proc { rel, .. }) => {
                    if rel == "self" {
                        proc.pid.to_string()
                    } else if let Some((pid_part, leaf)) = rel.split_once('/') {
                        let target_pid = if pid_part == "self" {
                            Some(proc.pid)
                        } else {
                            pid_part.parse::<i32>().ok()
                        };
                        let Some(tpid) = target_pid else {
                            return SyscallOutcome::Continue(-22);
                        };
                        if leaf == "exe" {
                            if tpid == proc.pid {
                                proc.exe.clone()
                            } else if let Some(rec) = proc.kernel.procs.lock().unwrap().get(&tpid) {
                                rec.exe.clone()
                            } else {
                                return SyscallOutcome::Continue(-2);
                            }
                        } else if let Some(fd_str) = leaf.strip_prefix("fd/") {
                            let fd_num = fd_str.parse::<i32>().unwrap_or(-1);
                            if tpid == proc.pid {
                                if let Some(e) = proc.fds.get(fd_num) {
                                    e.fd.lock().unwrap().guest_path().to_string()
                                } else {
                                    return SyscallOutcome::Continue(-2);
                                }
                            } else if let Some(rec) = proc.kernel.procs.lock().unwrap().get(&tpid) {
                                let fds = rec.fd_snapshot.lock().unwrap();
                                if let Some((_, p)) = fds.iter().find(|(n, _)| *n == fd_num) {
                                    p.clone()
                                } else {
                                    return SyscallOutcome::Continue(-2);
                                }
                            } else {
                                return SyscallOutcome::Continue(-2);
                            }
                        } else {
                            return SyscallOutcome::Continue(-22);
                        }
                    } else {
                        return SyscallOutcome::Continue(-22);
                    }
                }
                Ok(ResolvedKind::Dev { name, .. }) => match name.as_str() {
                    "stdin" => "/proc/self/fd/0".to_string(),
                    "stdout" => "/proc/self/fd/1".to_string(),
                    "stderr" => "/proc/self/fd/2".to_string(),
                    "fd" => "/proc/self/fd".to_string(),
                    _ => return SyscallOutcome::Continue(-22),
                },
                Ok(ResolvedKind::Host { host_path, .. }) => {
                    return SyscallOutcome::Continue(if host_path.exists() { -22 } else { -2 });
                }
                Ok(ResolvedKind::Sys { .. }) => return SyscallOutcome::Continue(-22),
                Err(e) => return SyscallOutcome::Continue(e),
            };
            let tb = target.as_bytes();
            let n = tb.len().min(bufsiz);
            if proc.cpu.write(buf, &tb[..n]).is_err() {
                return SyscallOutcome::Continue(-14);
            }
            SyscallOutcome::Continue(n as i64)
        }

        // newfstatat(dirfd, pathname, statbuf, flags)
        79 => {
            let dirfd = a[0] as i32;
            let Ok(raw) = proc.cpu.read_string(a[1]) else {
                return SyscallOutcome::Continue(-14);
            };
            let (statbuf, flags) = (a[2], a[3] as u32);
            if (flags & AT_EMPTY_PATH) != 0 && raw.is_empty() {
                let Some(e) = proc.fds.get(dirfd) else {
                    return SyscallOutcome::Continue(-9);
                };
                let (mode, size, ino, nlink, msec, mnsec) = stat_open_fd(e);
                return match write_stat_buf(proc.cpu.as_mut(), statbuf, mode, size, ino, nlink, msec, mnsec) {
                    Ok(()) => SyscallOutcome::Continue(0),
                    Err(err) => SyscallOutcome::Continue(err),
                };
            }
            let Ok(base) = dirfd_base(proc, dirfd) else {
                return SyscallOutcome::Continue(-9);
            };
            let follow = (flags & AT_SYMLINK_NOFOLLOW) == 0;
            let resolved = match proc.kernel.vfs.resolve(&base, &raw, follow) {
                Ok(r) => r,
                Err(e) => return SyscallOutcome::Continue(e),
            };
            let (mode, size, ino, nlink, msec, mnsec) = match stat_resolved(proc, &resolved) {
                Ok(v) => v,
                Err(e) => return SyscallOutcome::Continue(e),
            };
            match write_stat_buf(proc.cpu.as_mut(), statbuf, mode, size, ino, nlink, msec, mnsec) {
                Ok(()) => SyscallOutcome::Continue(0),
                Err(err) => SyscallOutcome::Continue(err),
            }
        }

        // fstat(fd, statbuf)
        80 => {
            let (fd, statbuf) = (a[0] as i32, a[1]);
            let Some(e) = proc.fds.get(fd) else {
                return SyscallOutcome::Continue(-9);
            };
            let (mode, size, ino, nlink, msec, mnsec) = stat_open_fd(e);
            match write_stat_buf(proc.cpu.as_mut(), statbuf, mode, size, ino, nlink, msec, mnsec) {
                Ok(()) => SyscallOutcome::Continue(0),
                Err(err) => SyscallOutcome::Continue(err),
            }
        }

        // fsync / fdatasync
        82 | 83 => SyscallOutcome::Continue(0),

        // utimensat
        88 => SyscallOutcome::Continue(0),

        // exit(code) / exit_group(code)
        93 | 94 => {
            let code = a[0] as i32;
            if proc.clear_child_tid != 0 {
                let _ = proc.cpu.write_u32(proc.clear_child_tid, 0);
            }
            SyscallOutcome::Exit(code)
        }

        // set_tid_address(tidptr)
        96 => {
            proc.clear_child_tid = a[0];
            SyscallOutcome::Continue(proc.pid as i64)
        }

        // futex(uaddr, op, val, ...)
        98 => {
            let (uaddr, op, val) = (a[0], a[1] as u32 & 0x7f, a[2] as u32);
            match op {
                0 | 9 => {
                    let cur = proc.cpu.read_u32(uaddr).unwrap_or(0);
                    if cur != val {
                        SyscallOutcome::Continue(-11) // EAGAIN
                    } else {
                        std::thread::yield_now();
                        SyscallOutcome::Continue(-11)
                    }
                }
                1 | 10 => SyscallOutcome::Continue(0),
                _ => SyscallOutcome::Continue(0),
            }
        }

        // set_robust_list
        99 => SyscallOutcome::Continue(0),

        // nanosleep(req, rem)
        101 => {
            let req = a[0];
            if req != 0 {
                let sec = proc.cpu.read_u64(req).unwrap_or(0);
                let nsec = proc.cpu.read_u64(req + 8).unwrap_or(0);
                std::thread::sleep(Duration::new(sec, (nsec as u32).min(999_999_999)));
            }
            SyscallOutcome::Continue(0)
        }

        // clock_gettime(clk_id, tp)
        113 => {
            let (clk, tp) = (a[0] as i32, a[1]);
            let (sec, nsec) = match clk {
                1 | 4 | 6 => {
                    let d = proc.kernel.boot_time.elapsed();
                    (d.as_secs(), d.subsec_nanos() as u64)
                }
                _ => {
                    let d = SystemTime::now().duration_since(UNIX_EPOCH).unwrap_or_default();
                    (d.as_secs(), d.subsec_nanos() as u64)
                }
            };
            let _ = proc.cpu.write_u64(tp, sec);
            let _ = proc.cpu.write_u64(tp + 8, nsec);
            SyscallOutcome::Continue(0)
        }

        // clock_getres(clk_id, res)
        114 => {
            if a[1] != 0 {
                let _ = proc.cpu.write_u64(a[1], 0);
                let _ = proc.cpu.write_u64(a[1] + 8, 1);
            }
            SyscallOutcome::Continue(0)
        }

        // clock_nanosleep(clk, flags, req, rem)
        115 => {
            let req = a[2];
            if req != 0 {
                let sec = proc.cpu.read_u64(req).unwrap_or(0);
                let nsec = proc.cpu.read_u64(req + 8).unwrap_or(0);
                std::thread::sleep(Duration::new(sec, (nsec as u32).min(999_999_999)));
            }
            SyscallOutcome::Continue(0)
        }

        // sched_yield
        124 => {
            std::thread::yield_now();
            SyscallOutcome::Continue(0)
        }

        // kill / tkill / tgkill
        129 | 130 | 131 => SyscallOutcome::Continue(0),

        // sigaltstack
        132 => {
            if a[1] != 0 {
                let _ = proc.cpu.write(a[1], &proc.sigaltstack);
            }
            if a[0] != 0 {
                let _ = proc.cpu.read(a[0], &mut proc.sigaltstack);
            }
            SyscallOutcome::Continue(0)
        }

        // rt_sigaction
        134 => {
            if a[2] != 0 {
                let _ = proc.cpu.write(a[2], &[0u8; 32]);
            }
            SyscallOutcome::Continue(0)
        }

        // rt_sigprocmask(how, set, oldset, sigsetsize)
        135 => {
            if a[2] != 0 {
                let _ = proc.cpu.write_u64(a[2], proc.sigmask);
            }
            if a[1] != 0 {
                if let Ok(v) = proc.cpu.read_u64(a[1]) {
                    match a[0] {
                        0 => proc.sigmask |= v,  // SIG_BLOCK
                        1 => proc.sigmask &= !v, // SIG_UNBLOCK
                        2 => proc.sigmask = v,   // SIG_SETMASK
                        _ => {}
                    }
                }
            }
            SyscallOutcome::Continue(0)
        }

        // rt_sigpending
        136 => {
            if a[0] != 0 {
                let _ = proc.cpu.write_u64(a[0], 0);
            }
            SyscallOutcome::Continue(0)
        }

        // setpgid(154) / getpgid(155) / getsid(156) / setsid(157)
        154 => {
            let pgid = a[1] as i32;
            if pgid == 0 {
                proc.pgid = proc.pid;
            } else {
                proc.pgid = pgid;
            }
            SyscallOutcome::Continue(0)
        }
        155 => SyscallOutcome::Continue(proc.pgid as i64),
        156 => SyscallOutcome::Continue(proc.pgid as i64),
        157 => {
            proc.pgid = proc.pid;
            SyscallOutcome::Continue(proc.pgid as i64)
        }

        // getgroups(size, list) / setgroups
        158 => {
            let (size, list) = (a[0] as i32, a[1]);
            if size == 0 {
                SyscallOutcome::Continue(1)
            } else if size < 0 {
                SyscallOutcome::Continue(-22)
            } else {
                if list != 0 {
                    let _ = proc.cpu.write_u32(list, 0);
                }
                SyscallOutcome::Continue(1)
            }
        }
        159 => SyscallOutcome::Continue(0),

        // uname(buf)
        160 => {
            let mut uts = [0u8; 390];
            let put = |buf: &mut [u8], idx: usize, s: &str| {
                let off = idx * 65;
                let b = s.as_bytes();
                let n = b.len().min(64);
                buf[off..off + n].copy_from_slice(&b[..n]);
            };
            put(&mut uts, 0, "Linux");
            put(&mut uts, 1, "apk2win");
            put(&mut uts, 2, "6.6.0-wkernel");
            put(&mut uts, 3, "#1 SMP PREEMPT Mon Dec 14 2026");
            put(&mut uts, 4, "aarch64");
            put(&mut uts, 5, "(none)");
            match proc.cpu.write(a[0], &uts) {
                Ok(()) => SyscallOutcome::Continue(0),
                Err(_) => SyscallOutcome::Continue(-14),
            }
        }

        // getrusage(who, usage)
        165 => {
            let _ = proc.cpu.write(a[1], &[0u8; 144]);
            SyscallOutcome::Continue(0)
        }

        // umask(mask)
        166 => {
            let old = proc.umask;
            proc.umask = a[0] as u32 & 0o777;
            SyscallOutcome::Continue(old as i64)
        }

        // prctl(option, arg2, ...)
        167 => {
            let opt = a[0];
            if opt == 15 {
                // PR_SET_NAME
                if let Ok(name) = proc.cpu.read_string(a[1]) {
                    proc.comm = name.chars().take(15).collect();
                }
            } else if opt == 16 {
                // PR_GET_NAME
                let mut buf = [0u8; 16];
                let b = proc.comm.as_bytes();
                let n = b.len().min(15);
                buf[..n].copy_from_slice(&b[..n]);
                let _ = proc.cpu.write(a[1], &buf);
            }
            SyscallOutcome::Continue(0)
        }

        // getpid(172) / getppid(173) / getuid(174) / geteuid(175) / getgid(176) / getegid(177) / gettid(178)
        172 => SyscallOutcome::Continue(proc.pid as i64),
        173 => SyscallOutcome::Continue(proc.ppid as i64),
        174 | 175 | 176 | 177 => SyscallOutcome::Continue(0),
        178 => SyscallOutcome::Continue(proc.pid as i64),

        // sysinfo(info)
        179 => {
            let mut info = [0u8; 112];
            let up = proc.kernel.boot_time.elapsed().as_secs();
            info[0..8].copy_from_slice(&up.to_le_bytes());
            let totalram: u64 = 8 * 1024 * 1024 * 1024;
            let freeram: u64 = 6 * 1024 * 1024 * 1024;
            info[32..40].copy_from_slice(&totalram.to_le_bytes());
            info[40..48].copy_from_slice(&freeram.to_le_bytes());
            let procs = proc.kernel.procs.lock().unwrap().len() as u16;
            info[80..82].copy_from_slice(&procs.to_le_bytes());
            info[104..108].copy_from_slice(&1u32.to_le_bytes()); // mem_unit
            let _ = proc.cpu.write(a[0], &info);
            SyscallOutcome::Continue(0)
        }

        // socket(domain, type, protocol) -> EAFNOSUPPORT
        198 => SyscallOutcome::Continue(-97),

        // brk(addr)
        214 => {
            let req = a[0];
            if req == 0 || req < proc.brk_base || req > BRK_MAX_ADDR {
                return SyscallOutcome::Continue(proc.brk_cur as i64);
            }
            let old_page = page_up(proc.brk_cur);
            let new_page = page_up(req);
            if new_page > old_page {
                if proc
                    .map_range_allow_overlap(old_page, new_page - old_page, 3, "[heap]")
                    .is_err()
                {
                    return SyscallOutcome::Continue(proc.brk_cur as i64);
                }
            } else if new_page < old_page {
                let _ = proc.unmap_range(new_page, old_page - new_page);
            }
            proc.brk_cur = req;
            proc.refresh_proc_snapshots();
            SyscallOutcome::Continue(proc.brk_cur as i64)
        }

        // munmap(addr, len)
        215 => {
            let (addr, len) = (a[0], page_up(a[1]));
            if (addr & 0xfff) != 0 || len == 0 {
                return SyscallOutcome::Continue(-22);
            }
            match proc.unmap_range(addr, len) {
                Ok(()) => {
                    proc.refresh_proc_snapshots();
                    SyscallOutcome::Continue(0)
                }
                Err(_) => SyscallOutcome::Continue(-22),
            }
        }

        // mremap(old_addr, old_size, new_size, flags)
        216 => {
            let (old_addr, old_size, new_size, _flags) = (a[0], page_up(a[1]), page_up(a[2]), a[3]);
            if (old_addr & 0xfff) != 0 || new_size == 0 {
                return SyscallOutcome::Continue(-22);
            }
            if new_size <= old_size {
                if new_size < old_size {
                    let _ = proc.unmap_range(old_addr + new_size, old_size - new_size);
                }
                proc.refresh_proc_snapshots();
                return SyscallOutcome::Continue(old_addr as i64);
            }
            let Some(new_addr) = proc.vmas.find_free(new_size, MMAP_MIN_ADDR, MMAP_MAX_ADDR) else {
                return SyscallOutcome::Continue(-12);
            };
            if proc.map_range_allow_overlap(new_addr, new_size, 3, "[mremap]").is_err() {
                return SyscallOutcome::Continue(-12);
            }
            if let Ok(bytes) = proc.cpu.read_vec(old_addr, old_size as usize) {
                let _ = proc.cpu.write(new_addr, &bytes);
            }
            let _ = proc.unmap_range(old_addr, old_size);
            proc.refresh_proc_snapshots();
            SyscallOutcome::Continue(new_addr as i64)
        }

        // clone(flags, stack, ptid, tls, ctid)
        220 => {
            let (flags, stack, ptid, tls, ctid) = (a[0], a[1], a[2], a[3], a[4]);
            const CLONE_THREAD: u64 = 0x0001_0000;
            if (flags & CLONE_THREAD) != 0 {
                return SyscallOutcome::Continue(-11); // EAGAIN
            }
            match proc.fork_child(flags, stack, tls, ptid, ctid, resume_pc) {
                Ok(child_pid) => {
                    trace_log(proc, format!("clone(flags={flags:#x}) -> child {child_pid}"));
                    SyscallOutcome::Continue(child_pid as i64)
                }
                Err(e) => SyscallOutcome::Continue(e),
            }
        }

        // execve(filename, argv, envp)
        221 => {
            let Ok(path) = proc.cpu.read_string(a[0]) else {
                return SyscallOutcome::Continue(-14);
            };
            let Ok(argv) = read_str_array(proc.cpu.as_ref(), a[1], 4096) else {
                return SyscallOutcome::Continue(-14);
            };
            let Ok(env) = read_str_array(proc.cpu.as_ref(), a[2], 4096) else {
                return SyscallOutcome::Continue(-14);
            };
            trace_log(proc, format!("execve({path:?}, {argv:?})"));
            match proc.exec_program(path, argv, env) {
                Ok(()) => SyscallOutcome::Execed,
                Err(e) => SyscallOutcome::Continue(e),
            }
        }

        // mmap(addr, len, prot, flags, fd, off)
        222 => {
            let (req_addr, raw_len, prot, flags, fd, off) =
                (a[0], a[1], a[2] as u32, a[3], a[4] as i32, a[5]);
            let len = page_up(raw_len);
            if len == 0 || (off & 0xfff) != 0 {
                return SyscallOutcome::Continue(-22);
            }
            let fixed = (flags & MAP_FIXED) != 0;
            let fixed_noreplace = (flags & MAP_FIXED_NOREPLACE) != 0;
            if (fixed || fixed_noreplace) && (req_addr & 0xfff) != 0 {
                return SyscallOutcome::Continue(-22);
            }
            if fixed_noreplace && proc.vmas.is_any_mapped(req_addr, req_addr + len) {
                return SyscallOutcome::Continue(-17);
            }
            let addr = if fixed || fixed_noreplace {
                req_addr
            } else if req_addr != 0
                && (req_addr & 0xfff) == 0
                && req_addr >= 0x10000
                && !proc.vmas.is_any_mapped(req_addr, req_addr + len)
            {
                req_addr
            } else {
                let Some(a) = proc.vmas.find_free(len, MMAP_MIN_ADDR, MMAP_MAX_ADDR) else {
                    return SyscallOutcome::Continue(-12);
                };
                a
            };

            let is_anon = (flags & MAP_ANONYMOUS) != 0;
            let _ = (flags & MAP_SHARED, flags & MAP_PRIVATE);
            let label = if is_anon {
                "[anon]".to_string()
            } else if let Some(e) = proc.fds.get(fd) {
                e.fd.lock().unwrap().guest_path().to_string()
            } else {
                return SyscallOutcome::Continue(-9);
            };

            // Map RW first so we can zero/populate before applying final prot.
            if proc.map_range_allow_overlap(addr, len, 7, &label).is_err() {
                return SyscallOutcome::Continue(-12);
            }
            // Zero-fill anonymous pages (needed when MAP_FIXED overlays an existing mapping).
            if is_anon {
                let zeros = vec![0u8; (len as usize).min(64 * 1024)];
                let mut p = 0u64;
                while p < len {
                    let c = (len - p).min(zeros.len() as u64) as usize;
                    let _ = proc.cpu.write(addr + p, &zeros[..c]);
                    p += c as u64;
                }
            } else if let Some(e) = proc.fds.get(fd).cloned() {
                let mut g = e.fd.lock().unwrap();
                match &mut *g {
                    OpenFd::HostFile(h) => {
                        let cur = h.file.stream_position().unwrap_or(0);
                        let _ = h.file.seek(SeekFrom::Start(off));
                        let mut buf = vec![0u8; len as usize];
                        let n = h.file.read(&mut buf).unwrap_or(0);
                        let _ = h.file.seek(SeekFrom::Start(cur));
                        // Tail past EOF is already zeroed in `buf`.
                        if proc.cpu.write(addr, &buf).is_err() {
                            return SyscallOutcome::Continue(-14);
                        }
                        let _ = n;
                    }
                    OpenFd::VirtualFile(v) => {
                        let start = (off as usize).min(v.data.len());
                        let avail = v.data.len() - start;
                        let mut buf = vec![0u8; len as usize];
                        let n = avail.min(buf.len());
                        buf[..n].copy_from_slice(&v.data[start..start + n]);
                        let _ = proc.cpu.write(addr, &buf);
                    }
                    _ => {}
                }
            }

            let _ = proc.protect_range(addr, len, prot & 7);
            proc.refresh_proc_snapshots();
            SyscallOutcome::Continue(addr as i64)
        }

        // mprotect(addr, len, prot)
        226 => {
            let (addr, len, prot) = (a[0], page_up(a[1]), a[2] as u32 & 7);
            if (addr & 0xfff) != 0 {
                return SyscallOutcome::Continue(-22);
            }
            if len == 0 {
                return SyscallOutcome::Continue(0);
            }
            match proc.protect_range(addr, len, prot) {
                Ok(()) => {
                    proc.refresh_proc_snapshots();
                    SyscallOutcome::Continue(0)
                }
                Err(_) => SyscallOutcome::Continue(-12),
            }
        }

        // madvise(addr, len, advice)
        233 => {
            let (addr, len, advice) = (page_down(a[0]), page_up(a[1]), a[2]);
            if advice == MADV_DONTNEED && len > 0 {
                let zeros = vec![0u8; (len as usize).min(64 * 1024)];
                let mut p = 0u64;
                while p < len {
                    let c = (len - p).min(zeros.len() as u64) as usize;
                    if proc.cpu.is_mapped(addr + p, c as u64) {
                        let _ = proc.cpu.protect(addr + p, c as u64, 7);
                        let _ = proc.cpu.write(addr + p, &zeros[..c]);
                    }
                    p += c as u64;
                }
            }
            SyscallOutcome::Continue(0)
        }

        // wait4(pid, wstatus, options, rusage)
        260 => {
            let (target_pid, status_ptr, options, _rusage) =
                (a[0] as i32, a[1], a[2] as u32, a[3]);
            const WNOHANG: u32 = 1;
            let k = proc.kernel.clone();
            let mut procs = k.procs.lock().unwrap();
            loop {
                let mut has_matching_child = false;
                let mut reaped: Option<(i32, i32)> = None;
                for (&pid, rec) in procs.iter() {
                    if rec.ppid != proc.pid {
                        continue;
                    }
                    let matches = if target_pid == -1 {
                        true
                    } else if target_pid > 0 {
                        pid == target_pid
                    } else if target_pid == 0 {
                        rec.pgid == proc.pgid
                    } else {
                        rec.pgid == -target_pid
                    };
                    if !matches {
                        continue;
                    }
                    has_matching_child = true;
                    if let Some(st) = rec.exited {
                        reaped = Some((pid, st));
                        break;
                    }
                }

                if let Some((cpid, st)) = reaped {
                    procs.remove(&cpid);
                    drop(procs);
                    if status_ptr != 0 {
                        let _ = proc.cpu.write_u32(status_ptr, st as u32);
                    }
                    return SyscallOutcome::Continue(cpid as i64);
                }

                if !has_matching_child {
                    return SyscallOutcome::Continue(-10); // ECHILD
                }
                if (options & WNOHANG) != 0 {
                    return SyscallOutcome::Continue(0);
                }
                procs = k.proc_cv.wait(procs).unwrap();
            }
        }

        // prlimit64(pid, resource, new_limit, old_limit)
        261 => {
            let (resource, old_lim) = (a[1] as u32, a[3]);
            if old_lim != 0 {
                let (cur, max) = match resource {
                    3 => (8 * 1024 * 1024u64, u64::MAX), // RLIMIT_STACK
                    7 => (1024u64, 4096u64),             // RLIMIT_NOFILE
                    _ => (u64::MAX, u64::MAX),
                };
                let _ = proc.cpu.write_u64(old_lim, cur);
                let _ = proc.cpu.write_u64(old_lim + 8, max);
            }
            SyscallOutcome::Continue(0)
        }

        // getrandom(buf, buflen, flags)
        278 => {
            let (buf_addr, len) = (a[0], (a[1] as usize).min(4096));
            let mut tmp = vec![0u8; len];
            let _ = OpenFd::DevUrandom.read(&mut tmp);
            match proc.cpu.write(buf_addr, &tmp) {
                Ok(()) => SyscallOutcome::Continue(len as i64),
                Err(_) => SyscallOutcome::Continue(-14),
            }
        }

        // membarrier
        283 => SyscallOutcome::Continue(0),

        // copy_file_range -> EXDEV so userspace falls back to read/write
        285 => SyscallOutcome::Continue(-18),

        // statx(dirfd, pathname, flags, mask, statxbuf)
        291 => {
            let dirfd = a[0] as i32;
            let Ok(raw) = proc.cpu.read_string(a[1]) else {
                return SyscallOutcome::Continue(-14);
            };
            let (flags, _mask, buf) = (a[2] as u32, a[3], a[4]);
            if (flags & AT_EMPTY_PATH) != 0 && raw.is_empty() {
                let Some(e) = proc.fds.get(dirfd) else {
                    return SyscallOutcome::Continue(-9);
                };
                let (mode, size, ino, nlink, msec, mnsec) = stat_open_fd(e);
                return match write_statx_buf(proc.cpu.as_mut(), buf, mode, size, ino, nlink, msec, mnsec as u32) {
                    Ok(()) => SyscallOutcome::Continue(0),
                    Err(err) => SyscallOutcome::Continue(err),
                };
            }
            let Ok(base) = dirfd_base(proc, dirfd) else {
                return SyscallOutcome::Continue(-9);
            };
            let follow = (flags & AT_SYMLINK_NOFOLLOW) == 0;
            let resolved = match proc.kernel.vfs.resolve(&base, &raw, follow) {
                Ok(r) => r,
                Err(e) => return SyscallOutcome::Continue(e),
            };
            let (mode, size, ino, nlink, msec, mnsec) = match stat_resolved(proc, &resolved) {
                Ok(v) => v,
                Err(e) => return SyscallOutcome::Continue(e),
            };
            match write_statx_buf(proc.cpu.as_mut(), buf, mode, size, ino, nlink, msec, mnsec as u32) {
                Ok(()) => SyscallOutcome::Continue(0),
                Err(err) => SyscallOutcome::Continue(err),
            }
        }

        // rseq / clone3 -> ENOSYS (musl cleanly falls back to clone)
        293 | 435 => SyscallOutcome::Continue(-38),

        other => {
            if proc.kernel.trace && proc.unimpl_warned.insert(other) {
                eprintln!("[wkernel pid={}] unimplemented syscall {other}", proc.pid);
            }
            SyscallOutcome::Continue(-38) // ENOSYS
        }
    }
}

trait IntoOutcome {
    fn into_outcome(self) -> SyscallOutcome;
}
impl IntoOutcome for i64 {
    fn into_outcome(self) -> SyscallOutcome {
        SyscallOutcome::Continue(self)
    }
}

// Keep normalize_lexical imported cleanly for any future path normalization callers.
#[allow(dead_code)]
fn _keep_import(s: &str) -> String {
    normalize_lexical(s)
}
