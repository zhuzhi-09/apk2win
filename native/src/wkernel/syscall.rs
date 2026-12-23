//! ARM64 Linux syscall table and implementations for `wkernel`.

use std::fs;
use std::io::{Read, Seek, SeekFrom, Write};
use std::sync::atomic::Ordering;
use std::collections::HashMap;
use std::sync::{Arc, Mutex};
use std::time::{Duration, Instant, SystemTime, UNIX_EPOCH};

use crate::cpu::Cpu;
use crate::threads::FutexWaiter;

use super::fd::{
    wait_poll_interruptible, BinderState, EpollEntry, EpollState, EventFdState, FdEntry,
    MemfdState, OpenFd, PipeState, SockPairState, TimerFdState, VirtualFileState, ASHMEM_GET_NAME,
    ASHMEM_GET_SIZE, ASHMEM_PIN, ASHMEM_SET_NAME, ASHMEM_SET_SIZE, ASHMEM_UNPIN,
    BINDER_ENABLE_ONEWAY_SPAM_DETECTION,
    BINDER_SET_CONTEXT_MGR, BINDER_SET_CONTEXT_MGR_EXT, BINDER_SET_MAX_THREADS, BINDER_THREAD_EXIT,
    BINDER_TYPE_BINDER, BINDER_TYPE_FD, BINDER_TYPE_HANDLE, BINDER_VERSION, BINDER_WRITE_READ,
    BR_FAILED_REPLY, BR_REPLY, BR_TRANSACTION_COMPLETE, FIONBIO, FIONREAD, PING_TRANSACTION,
    POLLIN, POLLOUT, SHELL_COMMAND_TRANSACTION, TCGETS, TCSETS, TCSETSF, TCSETSW, TF_ONE_WAY,
    TIOCGPGRP, TIOCGWINSZ, TIOCSPGRP, TIOCSWINSZ,
};
use super::binder;
use super::gpu;
use super::process::{
    FileWriteback, GuestSigAction, GuestThread, BRK_MAX_ADDR, MMAP_MAX_ADDR, MMAP_MIN_ADDR,
};
use super::vfs::{fnv1a_64, io_to_errno, normalize_lexical, parent_of, ResolvedKind};

const AT_FDCWD: i32 = -100;
const AT_SYMLINK_NOFOLLOW: u32 = 0x100;
const AT_REMOVEDIR: u32 = 0x200;
const AT_EMPTY_PATH: u32 = 0x1000;

const O_CLOEXEC: u32 = 0o2000000;
const O_NONBLOCK: u32 = 0o4000;

const MAP_SHARED: u64 = 0x01;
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
    SignalReturned,
    ExitThread(i32),
    ExitGroup(i32),
}

fn page_down(x: u64) -> u64 {
    x & !0xfff
}

fn page_up(x: u64) -> u64 {
    (x + 0xfff) & !0xfff
}

fn trace_log(t: &GuestThread, msg: impl AsRef<str>) {
    if t.proc.kernel.trace {
        eprintln!("[wkernel pid={} tid={}] {}", t.proc.pid, t.tid, msg.as_ref());
    }
}

pub(crate) fn vma_label(t: &GuestThread, addr: u64) -> String {
    let vm = t.proc.vm.lock().unwrap();
    vm.vmas
        .list
        .iter()
        .find(|v| v.start <= addr && addr < v.end)
        .map(|v| format!("{}+{:#x}", v.label, addr - v.start))
        .unwrap_or_else(|| format!("{addr:#x}"))
}

pub(crate) fn guest_backtrace(cpu: &dyn Cpu, resume_pc: u64) -> Vec<(String, u64)> {    const TBI: u64 = 0x00ff_ffff_ffff_ffff;
    let mut out = Vec::new();
    let pc = if resume_pc >= 4 { resume_pc - 4 } else { resume_pc };
    out.push(("pc".to_string(), pc));
    let lr = cpu.x(30) & TBI;
    if lr >= 0x1000 {
        out.push(("lr".to_string(), lr));
    }
    let mut fp = cpu.x(29) & TBI;
    for _ in 0..16 {
        if fp < 0x1000 {
            break;
        }
        let Ok(prev) = cpu.read_u64(fp) else { break };
        let Ok(ret) = cpu.read_u64(fp + 8) else { break };
        let ret = ret & TBI;
        let prev = prev & TBI;
        if ret >= 0x1000 {
            out.push((format!("fp{fp:#x}"), ret));
        }
        if prev <= fp {
            break;
        }
        fp = prev;
    }
    out
}

/// Best-effort stack scan: report words on the guest stack that point into
/// executable mappings, which usually reveals callers even without frame pointers.
fn scan_stack(t: &GuestThread, cpu: &dyn Cpu) -> Vec<(String, u64)> {
    const TBI: u64 = 0x00ff_ffff_ffff_ffff;
    let mut out = Vec::new();
    let sp = cpu.sp() & TBI;
    let mut buf = [0u8; 512];
    if sp < 0x1000 || cpu.read(sp, &mut buf).is_err() {
        return out;
    }
    let vm = t.proc.vm.lock().unwrap();
    for i in (0..buf.len()).step_by(8) {
        let v = u64::from_le_bytes(buf[i..i + 8].try_into().unwrap()) & TBI;
        if v < 0x1000 {
            continue;
        }
        if let Some(vma) = vm
            .vmas
            .list
            .iter()
            .find(|m| m.start <= v && v < m.end && (m.prot & 4) != 0)
        {
            out.push((format!("{}+{:#x}", vma.label, v - vma.start), v));
        }
    }
    out
}

fn dirfd_base(t: &GuestThread, dirfd: i32) -> Result<String, i64> {
    if dirfd == AT_FDCWD {
        return Ok(t.proc.cwd.lock().unwrap().clone());
    }
    let fds = t.proc.fds.lock().unwrap();
    let entry = fds.get(dirfd).ok_or(-9i64)?;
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
    Err(-7)
}

fn path_uid_gid(guest_path: &str) -> (u32, u32) {
    if guest_path.starts_with("/data/app/") {
        (1000, 1000) // system:system on Android
    } else {
        (0, 0)
    }
}

fn resolved_uid_gid(resolved: &ResolvedKind) -> (u32, u32) {
    match resolved {
        ResolvedKind::Host { guest_path, .. }
        | ResolvedKind::Symlink { guest_path, .. }
        | ResolvedKind::Dev { guest_path, .. }
        | ResolvedKind::Proc { guest_path, .. }
        | ResolvedKind::Sys { guest_path, .. } => path_uid_gid(guest_path),
    }
}

fn write_stat_buf(
    cpu: &mut dyn Cpu,
    addr: u64,
    mode: u32,
    size: u64,
    ino: u64,
    nlink: u32,
    mtime_sec: i64,
    mtime_nsec: i64,
    uid: u32,
    gid: u32,
) -> Result<(), i64> {
    let mut b = [0u8; 128];
    let put32 = |buf: &mut [u8], o: usize, v: u32| buf[o..o + 4].copy_from_slice(&v.to_le_bytes());
    let put64 = |buf: &mut [u8], o: usize, v: u64| buf[o..o + 8].copy_from_slice(&v.to_le_bytes());
    put64(&mut b, 0, 1);
    put64(&mut b, 8, ino);
    put32(&mut b, 16, mode);
    put32(&mut b, 20, nlink);
    put32(&mut b, 24, uid);
    put32(&mut b, 28, gid);
    let rdev = if (mode & 0o170000) == 0o020000 {
        (10u64 << 8) | (ino & 0xff)
    } else {
        0
    };
    put64(&mut b, 32, rdev);
    put64(&mut b, 48, size);
    put32(&mut b, 56, 4096);
    put64(&mut b, 64, (size + 511) / 512);
    put64(&mut b, 72, mtime_sec as u64);
    put64(&mut b, 80, mtime_nsec as u64);
    put64(&mut b, 88, mtime_sec as u64);
    put64(&mut b, 96, mtime_nsec as u64);
    put64(&mut b, 104, mtime_sec as u64);
    put64(&mut b, 112, mtime_nsec as u64);
    cpu.write(addr, &b).map_err(|_| -14)
}

fn write_statx_buf(
    cpu: &mut dyn Cpu,
    addr: u64,
    mode: u32,
    size: u64,
    ino: u64,
    nlink: u32,
    mtime_sec: i64,
    mtime_nsec: u32,
    uid: u32,
    gid: u32,
) -> Result<(), i64> {
    let mut b = [0u8; 256];
    let put16 = |buf: &mut [u8], o: usize, v: u16| buf[o..o + 2].copy_from_slice(&v.to_le_bytes());
    let put32 = |buf: &mut [u8], o: usize, v: u32| buf[o..o + 4].copy_from_slice(&v.to_le_bytes());
    let put64 = |buf: &mut [u8], o: usize, v: u64| buf[o..o + 8].copy_from_slice(&v.to_le_bytes());
    put32(&mut b, 0, 0x07ff);
    put32(&mut b, 4, 4096);
    put32(&mut b, 16, nlink);
    put32(&mut b, 20, uid);
    put32(&mut b, 24, gid);
    put16(&mut b, 28, mode as u16);
    put64(&mut b, 32, ino);
    put64(&mut b, 40, size);
    put64(&mut b, 48, (size + 511) / 512);
    for off in [64usize, 80, 96, 112] {
        put64(&mut b, off, mtime_sec as u64);
        put32(&mut b, off + 8, mtime_nsec);
    }
    if (mode & 0o170000) == 0o020000 {
        put32(&mut b, 128, 10);
        put32(&mut b, 132, (ino & 0xff) as u32);
    }
    put32(&mut b, 136, 0);
    put32(&mut b, 140, 1);
    cpu.write(addr, &b).map_err(|_| -14)
}

fn host_meta_fields(
    meta: &fs::Metadata,
    guest_path: &str,
    is_exe_hint: bool,
) -> (u32, u64, u64, u32, i64, i64) {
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
    t: &GuestThread,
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
        ResolvedKind::Symlink { guest_path, target } => Ok((
            0o120777,
            target.len() as u64,
            fnv1a_64(guest_path),
            1,
            1700000000,
            0,
        )),
        ResolvedKind::Dev { guest_path, name } => {
            if name.is_empty() {
                Ok((0o040755, 4096, fnv1a_64("/dev"), 2, 1700000000, 0))
            } else if matches!(name.as_str(), "stdin" | "stdout" | "stderr" | "fd") {
                Ok((0o120777, 15, fnv1a_64(guest_path), 1, 1700000000, 0))
            } else if matches!(
                name.as_str(),
                "null"
                    | "zero"
                    | "urandom"
                    | "random"
                    | "tty"
                    | "console"
                    | "ashmem"
                    | "binder"
                    | "vndbinder"
                    | "hwbinder"
                    | "wkfb"
            ) {
                Ok((0o020666, 0, fnv1a_64(guest_path), 1, 1700000000, 0))
            } else if name == "wkzygote" {
                Ok((0o100755, 0, fnv1a_64("/dev/wkzygote"), 1, 1700000000, 0))
            } else if name == "wkargs" {
                let n = t.proc.kernel.restore_args.lock().unwrap().get(&t.proc.pid).map(|v| v.join("\n")).unwrap_or_default().len() as u64;
                Ok((0o100444, n, fnv1a_64("/dev/wkargs"), 1, 1700000000, 0))
            } else if name == "__properties__" {
                Ok((
                    0o100444,
                    t.proc.kernel.prop_area.len() as u64,
                    fnv1a_64("/dev/__properties__"),
                    1,
                    1700000000,
                    0,
                ))
            } else {
                Err(-2)
            }
        }
        ResolvedKind::Proc { guest_path, rel } => {
            if rel.is_empty() {
                return Ok((0o040555, 4096, fnv1a_64("/proc"), 2, 1700000000, 0));
            }
            if rel == "self" {
                return Ok((0o120777, 5, fnv1a_64("/proc/self"), 1, 1700000000, 0));
            }
            if let Some(data) = t.proc.kernel.vfs.read_proc_file(rel, &t.proc.kernel, t.proc.pid) {
                return Ok((0o100444, data.len() as u64, fnv1a_64(guest_path), 1, 1700000000, 0));
            }
            if rel == "self/exe" || rel.ends_with("/exe") {
                let len = t.proc.exe.lock().unwrap().len() as u64;
                return Ok((0o120777, len, fnv1a_64(guest_path), 1, 1700000000, 0));
            }
            if rel == "self/fd" || rel.ends_with("/fd") {
                return Ok((0o040555, 4096, fnv1a_64(guest_path), 2, 1700000000, 0));
            }
            if let Ok(p) = rel.parse::<i32>() {
                if p == 1 || t.proc.kernel.procs.lock().unwrap().contains_key(&p) {
                    return Ok((0o040555, 4096, fnv1a_64(guest_path), 2, 1700000000, 0));
                }
            }
            Err(-2)
        }
        ResolvedKind::Sys { guest_path, rel } => {
            if t.proc.kernel.vfs.is_sys_dir(rel) {
                Ok((0o040555, 4096, fnv1a_64(guest_path), 2, 1700000000, 0))
            } else if let Some(data) = t.proc.kernel.vfs.read_sys_file(rel) {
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
        OpenFd::ConsoleIn(_)
        | OpenFd::ConsoleOut { .. }
        | OpenFd::DevNull
        | OpenFd::DevZero
        | OpenFd::DevUrandom
        | OpenFd::Wkfb { .. }
        | OpenFd::Binder(_) => (0o020666, 0, fnv1a_64(g.guest_path()), 1, 1700000000, 0),
        OpenFd::PipeRead(_, _) | OpenFd::PipeWrite(_, _) => (0o010600, 0, 9999, 1, 1700000000, 0),
        OpenFd::UnixSocket { .. } => (0o140777, 0, 8888, 1, 1700000000, 0),
        OpenFd::SockPair(..) => (0o140777, 0, 8889, 1, 1700000000, 0),
        OpenFd::Inet(_) => (0o140777, 0, 8890, 1, 1700000000, 0),
        OpenFd::EventFd(_) | OpenFd::TimerFd(_) | OpenFd::Epoll(_) => {
            (0o100600, 0, fnv1a_64(g.guest_path()), 1, 1700000000, 0)
        }
        OpenFd::Memfd(m) => {
            let mg = m.lock().unwrap();
            let (mode, ino) = if mg.is_ashmem {
                (0o020666, fnv1a_64("/dev/ashmem"))
            } else {
                (0o100666, 7777)
            };
            (mode, mg.len as u64, ino, 1, 1700000000, 0)
        }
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

fn open_resolved(t: &GuestThread, resolved: ResolvedKind, flags: u32) -> Result<OpenFd, i64> {
    match resolved {
        ResolvedKind::Host {
            host_path,
            guest_path,
        } => OpenFd::open_host(host_path, guest_path, flags),
        ResolvedKind::Symlink { .. } => Err(-40),
        ResolvedKind::Dev { guest_path, name } => match name.as_str() {
            "" => Ok(OpenFd::VirtualFile(VirtualFileState {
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
            "ashmem" => Ok(OpenFd::Memfd(Arc::new(Mutex::new(MemfdState::new(
                "ashmem".into(),
                true,
            ))))),
            "binder" | "vndbinder" | "hwbinder" => {
                let dev = t.proc.kernel.binder_device(&guest_path);
                Ok(OpenFd::Binder(Arc::new(BinderState::open(dev, guest_path, t.proc.pid))))
            }
            "wkfb" => Ok(OpenFd::Wkfb {
                state: t.proc.kernel.fb.clone(),
                nonblock: (flags & 0o4000) != 0,
            }),
            "wkargs" => Ok(OpenFd::VirtualFile(VirtualFileState {
                guest_path,
                data: t.proc.kernel.restore_args.lock().unwrap().get(&t.proc.pid).map(|v| v.join("\n")).unwrap_or_default().into_bytes(),
                pos: 0,
                is_dir: false,
                dir_entries: None,
                dir_pos: 0,
            })),
            "__properties__" => Ok(OpenFd::VirtualFile(VirtualFileState {
                guest_path,
                data: t.proc.kernel.prop_area.clone(),
                pos: 0,
                is_dir: false,
                dir_entries: None,
                dir_pos: 0,
            })),
            _ => Err(-2),
        },
        ResolvedKind::Proc { guest_path, rel } => {
            if rel.is_empty()
                || rel == "self"
                || rel == "self/fd"
                || rel.ends_with("/fd")
                || rel
                    .parse::<i32>()
                    .map(|p| t.proc.kernel.procs.lock().unwrap().contains_key(&p))
                    .unwrap_or(false)
            {
                return Ok(OpenFd::VirtualFile(VirtualFileState {
                    guest_path,
                    data: Vec::new(),
                    pos: 0,
                    is_dir: true,
                    dir_entries: None,
                    dir_pos: 0,
                }));
            }
            if let Some(data) = t.proc.kernel.vfs.read_proc_file(&rel, &t.proc.kernel, t.proc.pid) {
                return Ok(OpenFd::VirtualFile(VirtualFileState {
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
            if t.proc.kernel.vfs.is_sys_dir(&rel) {
                return Ok(OpenFd::VirtualFile(VirtualFileState {
                    guest_path,
                    data: Vec::new(),
                    pos: 0,
                    is_dir: true,
                    dir_entries: None,
                    dir_pos: 0,
                }));
            }
            if let Some(data) = t.proc.kernel.vfs.read_sys_file(&rel) {
                return Ok(OpenFd::VirtualFile(VirtualFileState {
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

pub fn handle(t: &mut GuestThread, resume_pc: u64) -> SyscallOutcome {
    super::fb::set_current_process(t.proc.pid);
    if super::process::TRACE_AFTER_FAULT.with(|c| {
        let n = c.get();
        if n > 0 {
            c.set(n - 1);
        }
        n > 0
    }) {
        eprintln!(
            "[wkernel pid={} tid={}] after fault: nr={} ({:#x}, {:#x}, {:#x}) at {}",
            t.proc.pid,
            t.tid,
            t.cpu.x(8),
            t.cpu.x(0),
            t.cpu.x(1),
            t.cpu.x(2),
            vma_label(t, resume_pc)
        );
    }
    let (nr, a) = (
        t.cpu.x(8),
        [
            t.cpu.x(0),
            t.cpu.x(1),
            t.cpu.x(2),
            t.cpu.x(3),
            t.cpu.x(4),
            t.cpu.x(5),
        ],
    );
    let tpidr = t.cpu.tpidr();

    if super::process::sample_pc_on() {
        let prev = (
            super::process::LAST_NR.load(Ordering::Relaxed),
            super::process::LAST_PC.load(Ordering::Relaxed),
        );
        super::process::LAST_NR.store(nr, Ordering::Relaxed);
        super::process::LAST_PC.store(resume_pc.saturating_sub(4), Ordering::Relaxed);
        super::process::LAST_TID.store(t.tid as i64, Ordering::Relaxed);
        {
            let mut g = super::THREAD_STATE.lock().unwrap();
            let pc = resume_pc.saturating_sub(4);
            match g.iter_mut().find(|e| e.0 == t.tid) {
                Some(e) => *e = (t.tid, nr, pc, a[0], tpidr),
                None => g.push((t.tid, nr, pc, a[0], tpidr)),
            }
        }
        super::process::LAST_SYSCALL_MS
            .store(super::process::now_millis(), Ordering::Relaxed);
        // Debug aid: ART keeps Thread::Current() in TLS slot 7 (TPIDR_EL0+0x38). Watch every
        // thread's slot and report changes with a guest backtrace, so a JNI attach is visible.
        static ART_WATCH: std::sync::OnceLock<bool> = std::sync::OnceLock::new();
        if *ART_WATCH.get_or_init(|| std::env::var_os("WKERNEL_DUMP_ART").is_some()) {
            static LAST: std::sync::Mutex<Vec<(i32, u64, u64)>> =
                std::sync::Mutex::new(Vec::new());
            static PRINTS: std::sync::atomic::AtomicUsize =
                std::sync::atomic::AtomicUsize::new(0);
            let slot = t.cpu.read_u64(tpidr + 0x38).unwrap_or(u64::MAX);
            let mut g = LAST.lock().unwrap();
            let old = match g.iter().find(|e| e.0 == t.tid) {
                Some(&(_, tp, v)) if tp == tpidr && v == slot => None,
                Some(&(_, _, v)) => Some(v),
                None => Some(u64::MAX),
            };
            if let Some(old) = old {
                match g.iter_mut().find(|e| e.0 == t.tid) {
                    Some(e) => *e = (t.tid, tpidr, slot),
                    None => g.push((t.tid, tpidr, slot)),
                }
                // Only report the interesting direction: nothing -> a Thread*.
                if old == 0 && PRINTS.fetch_add(1, Ordering::Relaxed) < 32 {
                    let (pnr, ppc) = prev;
                    let bt = guest_backtrace(&t.cpu, resume_pc)
                        .iter()
                        .map(|(k, v)| format!("{k}{v:#x}"))
                        .collect::<Vec<_>>()
                        .join(" <- ");
                    drop(g);
                    eprintln!(
                        "[art] tid={} attached: slot38 0 -> {slot:#x} tpidr={tpidr:#x} nr={nr} pc={:#x} prev_nr={pnr} prev_pc={ppc:#x} bt: {bt}",
                        t.tid,
                        resume_pc.saturating_sub(4)
                    );
                }
            }
        }
    }

    let out = if t.proc.pid_ns().is_some() {
        handle_in_ns(t, resume_pc, nr, a)
    } else {
        handle_inner(t, resume_pc, nr, a)
    };
    if t.proc.kernel.trace {
        if let SyscallOutcome::Continue(ret) = out {
            if (ret < 0 && !matches!(nr, 56 | 57 | 98))
                || matches!(
                    nr,
                    19 | 20 | 21 | 22 | 25 | 29 | 48 | 73 | 78 | 79 | 85 | 86 | 87 | 134 | 167 | 198 | 203 | 216 | 222 | 226 | 279 | 291
                )
            {
                trace_log(
                    t,
                    format!(
                        "nr={nr}({:#x},{:#x},{:#x},{:#x}) pc={:#x} = {ret}",
                        a[0],
                        a[1],
                        a[2],
                        a[3],
                        resume_pc.wrapping_sub(4)
                    ),
                );
            }
        }
    }
    out
}

/// A syscall from a process in a pid namespace (see `PidNs`): translate the pids/tids it
/// names into global ids, run it, and translate ids it returns back.
fn handle_in_ns(t: &mut GuestThread, resume_pc: u64, nr: u64, mut a: [u64; 6]) -> SyscallOutcome {
    let idx: &[usize] = match nr {
        // kill, tkill, getpgid, getsid, wait4, prlimit, sched_*, process_vm_readv/writev
        // (ART's fault handler reads its own memory with the latter: getpid() is a
        // namespace pid)
        129 | 130 | 155 | 156 | 157 | 260 | 261 | 270 | 271 | 118..=125 => &[0],
        131 | 154 => &[0, 1],                                       // tgkill, setpgid
        30 | 31 | 140 | 141 => {
            // ioprio_set/get, setpriority/getpriority(which, who): only per-process/thread "who"
            if a[0] as i32 == if nr >= 140 { 0 } else { 1 } { &[1] } else { &[] }
        }
        _ => &[],
    };
    for &i in idx {
        let v = a[i] as i32;
        if v > 0 {
            match t.proc.id_in(v) {
                Some(g) => a[i] = g as u64,
                None => return SyscallOutcome::Continue(-3), // ESRCH
            }
        }
    }
    let out = handle_inner(t, resume_pc, nr, a);
    match out {
        SyscallOutcome::Continue(r)
            if r > 0 && matches!(nr, 172 | 173 | 178 | 96 | 155 | 156 | 220 | 260) =>
        {
            SyscallOutcome::Continue(t.proc.id_out(r as i32) as i64)
        }
        other => other,
    }
}

fn handle_inner(t: &mut GuestThread, resume_pc: u64, nr: u64, a: [u64; 6]) -> SyscallOutcome {
    // AF_INET/AF_INET6 descriptors have their own socket, read/write and ioctl handling.
    if let Some(out) = super::inet::syscall(t, nr, a) {
        return out;
    }
    match nr {
        // The xattr family (setxattr 5 .. fremovexattr 16). The host filesystem keeps no
        // extended attributes: get -> ENODATA, list -> empty, set/remove -> EOPNOTSUPP,
        // as on a Linux filesystem without them. Path variants still report a missing path.
        5..=16 => {
            if matches!(nr, 7 | 10 | 13 | 16) {
                if t.proc.fds.lock().unwrap().get(a[0] as i32).is_none() {
                    return SyscallOutcome::Continue(-9);
                }
            } else {
                let Ok(raw) = t.cpu.read_string(a[0]) else {
                    return SyscallOutcome::Continue(-14);
                };
                let Ok(base) = dirfd_base(t, AT_FDCWD) else {
                    return SyscallOutcome::Continue(-9);
                };
                let follow = matches!(nr, 5 | 8 | 11 | 14);
                let resolved = match t.proc.kernel.vfs.resolve(&base, &raw, follow) {
                    Ok(r) => r,
                    Err(e) => return SyscallOutcome::Continue(e),
                };
                if let Err(e) = stat_resolved(t, &resolved) {
                    return SyscallOutcome::Continue(e);
                }
            }
            SyscallOutcome::Continue(match nr {
                8..=10 => -61,  // ENODATA
                11..=13 => 0,   // empty list
                _ => -95,       // EOPNOTSUPP
            })
        }
        // getcwd(buf, size)
        17 => {
            let (buf, size) = (a[0], a[1] as usize);
            let cwd = t.proc.cwd.lock().unwrap().clone();
            let bytes = [cwd.as_bytes(), &[0]].concat();
            if bytes.len() > size {
                return SyscallOutcome::Continue(-34);
            }
            if t.cpu.write(buf, &bytes).is_err() {
                return SyscallOutcome::Continue(-14);
            }
            SyscallOutcome::Continue(bytes.len() as i64)
        }

        // eventfd2(initval, flags)
        19 => {
            let (initval, flags) = (a[0], a[1] as u32);
            let semaphore = (flags & 1) != 0;
            let nonblock = (flags & O_NONBLOCK) != 0;
            let cloexec = (flags & O_CLOEXEC) != 0;
            let ev = EventFdState::new(initval, semaphore, nonblock);
            let fd = t
                .proc
                .fds
                .lock()
                .unwrap()
                .alloc(0, FdEntry::new(OpenFd::EventFd(ev), cloexec));
            t.proc.refresh_proc_snapshots();
            SyscallOutcome::Continue(fd as i64)
        }

        // epoll_create1(flags)
        20 => {
            let cloexec = (a[0] as u32 & O_CLOEXEC) != 0;
            let ep = Arc::new(Mutex::new(EpollState::default()));
            let fd = t
                .proc
                .fds
                .lock()
                .unwrap()
                .alloc(0, FdEntry::new(OpenFd::Epoll(ep), cloexec));
            t.proc.refresh_proc_snapshots();
            SyscallOutcome::Continue(fd as i64)
        }

        // epoll_ctl(epfd, op, fd, event)
        21 => {
            let (epfd, op, target_fd, ev_ptr) = (a[0] as i32, a[1] as u32, a[2] as i32, a[3]);
            if epfd == target_fd {
                return SyscallOutcome::Continue(-22);
            }
            let (ep_entry, target_entry) = {
                let fds = t.proc.fds.lock().unwrap();
                (fds.get(epfd).cloned(), fds.get(target_fd).cloned())
            };
            let Some(ep_entry) = ep_entry else {
                return SyscallOutcome::Continue(-9);
            };
            let ep_arc = {
                let g = ep_entry.fd.lock().unwrap();
                match &*g {
                    OpenFd::Epoll(ep) => ep.clone(),
                    _ => return SyscallOutcome::Continue(-22),
                }
            };
            let Some(target_entry) = target_entry else {
                return SyscallOutcome::Continue(-9);
            };
            const EPOLL_CTL_ADD: u32 = 1;
            const EPOLL_CTL_DEL: u32 = 2;
            const EPOLL_CTL_MOD: u32 = 3;
            match op {
                EPOLL_CTL_ADD | EPOLL_CTL_MOD => {
                    let events = match t.cpu.read_u32(ev_ptr) {
                        Ok(v) => v,
                        Err(_) => return SyscallOutcome::Continue(-14),
                    };
                    let data = match t.cpu.read_u64(ev_ptr + 8) {
                        Ok(v) => v,
                        Err(_) => return SyscallOutcome::Continue(-14),
                    };
                    let mut ep = ep_arc.lock().unwrap();
                    // An entry goes when its last descriptor is closed; the number may be
                    // in use for another file by now.
                    let exists = ep
                        .entries
                        .get(&target_fd)
                        .and_then(|e| e.fd.upgrade())
                        .is_some_and(|f| Arc::ptr_eq(&f, &target_entry.fd));
                    if op == EPOLL_CTL_ADD && exists {
                        return SyscallOutcome::Continue(-17);
                    }
                    if op == EPOLL_CTL_MOD && !exists {
                        return SyscallOutcome::Continue(-2);
                    }
                    ep.entries.insert(
                        target_fd,
                        EpollEntry {
                            events,
                            data,
                            fd: Arc::downgrade(&target_entry.fd),
                        },
                    );
                    SyscallOutcome::Continue(0)
                }
                EPOLL_CTL_DEL => {
                    let mut ep = ep_arc.lock().unwrap();
                    if ep.entries.remove(&target_fd).is_some() {
                        SyscallOutcome::Continue(0)
                    } else {
                        SyscallOutcome::Continue(-2)
                    }
                }
                _ => SyscallOutcome::Continue(-22),
            }
        }

        // epoll_pwait(epfd, events, maxevents, timeout, sigmask)
        22 => {
            let (epfd, ev_out, maxevents, timeout_ms) =
                (a[0] as i32, a[1], a[2] as i32, a[3] as i32);
            if maxevents <= 0 {
                return SyscallOutcome::Continue(-22);
            }
            let Some(ep_entry) = t.proc.fds.lock().unwrap().get(epfd).cloned() else {
                return SyscallOutcome::Continue(-9);
            };
            let ep_arc = {
                let g = ep_entry.fd.lock().unwrap();
                match &*g {
                    OpenFd::Epoll(ep) => ep.clone(),
                    _ => return SyscallOutcome::Continue(-22),
                }
            };
            const EPOLLONESHOT: u32 = 1 << 30;
            let check = t.make_interrupt_check();
            let deadline = (timeout_ms >= 0)
                .then(|| Instant::now() + Duration::from_millis(timeout_ms as u64));
            // The set is read afresh on every round and nothing is held in between: other
            // threads may change it, and closing a watched descriptor must really close it.
            let waited = t.unlocked(|| loop {
                let (nums, list): (Vec<(i32, u64)>, Vec<_>) = {
                    let mut ep = ep_arc.lock().unwrap();
                    ep.entries.retain(|_, e| e.fd.strong_count() > 0);
                    ep.entries
                        .iter()
                        .filter(|(_, e)| e.events != EPOLLONESHOT) // reported, not re-armed
                        .filter_map(|(&n, e)| {
                            let mask = (e.events & 0x2005) as i16; // EPOLLIN | EPOLLOUT | EPOLLRDHUP
                            Some(((n, e.data), (e.fd.upgrade()?, mask)))
                        })
                        .unzip()
                };
                let revents = wait_poll_interruptible(&list, 0, &check)?;
                if revents.iter().any(|&r| r != 0) {
                    return Ok((nums, revents));
                }
                drop(list);
                if check() {
                    return Err(-4);
                }
                if deadline.is_some_and(|d| Instant::now() >= d) {
                    return Ok((nums, revents));
                }
                std::thread::sleep(Duration::from_millis(5));
            });
            let (watched, revents) = match waited {
                Ok(v) => v,
                Err(e) => return SyscallOutcome::Continue(e),
            };
            let mut ready = 0usize;
            for (i, &rev) in revents.iter().enumerate() {
                if rev == 0 {
                    continue;
                }
                if ready >= maxevents as usize {
                    break;
                }
                let base = ev_out + (ready as u64) * 16;
                let ev_u32 = (rev as u16) as u32;
                let data_u64 = watched[i].1;
                if t.cpu.write_u32(base, ev_u32).is_err()
                    || t.cpu.write_u32(base + 4, 0).is_err()
                    || t.cpu.write_u64(base + 8, data_u64).is_err()
                {
                    return SyscallOutcome::Continue(-14);
                }
                if let Some(e) = ep_arc.lock().unwrap().entries.get_mut(&watched[i].0) {
                    if e.events & EPOLLONESHOT != 0 {
                        e.events = EPOLLONESHOT;
                    }
                }
                ready += 1;
            }
            SyscallOutcome::Continue(ready as i64)
        }

        // dup(oldfd)
        23 => {
            let old = a[0] as i32;
            let new_fd = {
                let mut fds = t.proc.fds.lock().unwrap();
                let Some(e) = fds.get(old).cloned() else {
                    return SyscallOutcome::Continue(-9);
                };
                fds.alloc(0, FdEntry { fd: e.fd, cloexec: false })
            };
            t.proc.refresh_proc_snapshots();
            SyscallOutcome::Continue(new_fd as i64)
        }

        // dup3(oldfd, newfd, flags)
        24 => {
            let (old, new, flags) = (a[0] as i32, a[1] as i32, a[2] as u32);
            if old == new || new < 0 {
                return SyscallOutcome::Continue(-22);
            }
            {
                let mut fds = t.proc.fds.lock().unwrap();
                let Some(e) = fds.get(old).cloned() else {
                    return SyscallOutcome::Continue(-9);
                };
                let cloexec = (flags & O_CLOEXEC) != 0;
                fds.insert_at(new, FdEntry { fd: e.fd, cloexec });
            }
            t.proc.refresh_proc_snapshots();
            SyscallOutcome::Continue(new as i64)
        }

        // fcntl(fd, cmd, arg)
        25 => {
            let (fd, cmd, arg) = (a[0] as i32, a[1], a[2]);
            match cmd {
                F_DUPFD | F_DUPFD_CLOEXEC => {
                    let n = {
                        let mut fds = t.proc.fds.lock().unwrap();
                        let Some(e) = fds.get(fd).cloned() else {
                            return SyscallOutcome::Continue(-9);
                        };
                        let cloexec = cmd == F_DUPFD_CLOEXEC;
                        fds.alloc(arg as i32, FdEntry { fd: e.fd, cloexec })
                    };
                    t.proc.refresh_proc_snapshots();
                    SyscallOutcome::Continue(n as i64)
                }
                F_GETFD => {
                    let fds = t.proc.fds.lock().unwrap();
                    match fds.get(fd) {
                        Some(e) => SyscallOutcome::Continue(if e.cloexec { 1 } else { 0 }),
                        None => SyscallOutcome::Continue(-9),
                    }
                }
                F_SETFD => {
                    let mut fds = t.proc.fds.lock().unwrap();
                    let Some(mut e) = fds.remove(fd) else {
                        return SyscallOutcome::Continue(-9);
                    };
                    e.cloexec = (arg & 1) != 0;
                    fds.insert_at(fd, e);
                    SyscallOutcome::Continue(0)
                }
                F_GETFL => {
                    let fds = t.proc.fds.lock().unwrap();
                    match fds.get(fd) {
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
                                OpenFd::EventFd(ev) => {
                                    if ev.inner.lock().unwrap().nonblock { O_NONBLOCK } else { 0 }
                                }
                                OpenFd::TimerFd(tm) => {
                                    if tm.inner.lock().unwrap().nonblock { O_NONBLOCK } else { 0 }
                                }
                                OpenFd::Wkfb { nonblock, .. } => {
                                    if *nonblock { O_NONBLOCK } else { 0 }
                                }
                                OpenFd::SockPair(_, nb) => {
                                    0o2 | if *nb { O_NONBLOCK } else { 0 }
                                }
                                OpenFd::Inet(s) => super::inet::getfl(s) as u32,
                                _ => 0,
                            };
                            SyscallOutcome::Continue(fl as i64)
                        }
                        None => SyscallOutcome::Continue(-9),
                    }
                }
                F_SETFL => {
                    let fds = t.proc.fds.lock().unwrap();
                    match fds.get(fd) {
                        Some(e) => {
                            let mut g = e.fd.lock().unwrap();
                            let nb = (arg as u32 & O_NONBLOCK) != 0;
                            match &mut *g {
                                OpenFd::HostFile(h) => {
                                    h.append = (arg as u32 & 0o2000) != 0;
                                    h.nonblock = nb;
                                }
                                OpenFd::PipeRead(_, b) | OpenFd::PipeWrite(_, b) => *b = nb,
                                OpenFd::EventFd(ev) => ev.inner.lock().unwrap().nonblock = nb,
                                OpenFd::TimerFd(tm) => tm.inner.lock().unwrap().nonblock = nb,
                                OpenFd::Wkfb { nonblock, .. } => *nonblock = nb,
                                OpenFd::SockPair(_, b) => *b = nb,
                                OpenFd::Inet(s) => s.nonblock.store(nb, std::sync::atomic::Ordering::Relaxed),
                                _ => {}
                            }
                            SyscallOutcome::Continue(0)
                        }
                        None => SyscallOutcome::Continue(-9),
                    }
                }
                5 | 36 => {
                    // F_GETLK / F_OFD_GETLK: report no conflicting lock (F_UNLCK = 2 in flock.l_type).
                    if t.proc.fds.lock().unwrap().get(fd).is_none() {
                        return SyscallOutcome::Continue(-9);
                    }
                    if arg != 0 {
                        if t.cpu.write(arg, &2i16.to_le_bytes()).is_err() {
                            return SyscallOutcome::Continue(-14);
                        }
                    }
                    SyscallOutcome::Continue(0)
                }
                _ => SyscallOutcome::Continue(0),
            }
        }

        // ioctl(fd, req, arg)
        29 => {
            let (fd, req, arg) = (a[0] as i32, a[1], a[2]);
            let Some(e) = t.proc.fds.lock().unwrap().get(fd).cloned() else {
                return SyscallOutcome::Continue(-9);
            };
            let binder_opt = {
                let g = e.fd.lock().unwrap();
                match &*g {
                    OpenFd::Binder(b) => Some(b.clone()),
                    _ => None,
                }
            };
            if let Some(b) = binder_opt {
                return handle_binder_ioctl(t, &b, &e.fd, fd, req, arg);
            }
            let mut g = e.fd.lock().unwrap();
            match (&mut *g, req) {
                (OpenFd::ConsoleIn(tty), TCGETS) => {
                    if !tty.is_console {
                        return SyscallOutcome::Continue(-25);
                    }
                    if t.cpu.write(arg, &tty.termios).is_err() {
                        return SyscallOutcome::Continue(-14);
                    }
                    SyscallOutcome::Continue(0)
                }
                (OpenFd::ConsoleIn(tty), TCSETS | TCSETSW | TCSETSF) => {
                    if !tty.is_console {
                        return SyscallOutcome::Continue(-25);
                    }
                    let mut buf = [0u8; 36];
                    if t.cpu.read(arg, &mut buf).is_err() {
                        return SyscallOutcome::Continue(-14);
                    }
                    tty.termios = buf;
                    tty.apply_console_mode();
                    SyscallOutcome::Continue(0)
                }
                (OpenFd::ConsoleIn(tty), TIOCGWINSZ) => {
                    if !tty.is_console {
                        return SyscallOutcome::Continue(-25);
                    }
                    let ws = super::fd::query_winsize();
                    if t.cpu.write(arg, &ws).is_err() {
                        return SyscallOutcome::Continue(-14);
                    }
                    SyscallOutcome::Continue(0)
                }
                (OpenFd::ConsoleOut { .. }, TIOCGWINSZ) => {
                    let ws = super::fd::query_winsize();
                    if t.cpu.write(arg, &ws).is_err() {
                        return SyscallOutcome::Continue(-14);
                    }
                    SyscallOutcome::Continue(0)
                }
                (OpenFd::ConsoleIn(tty), TIOCSWINSZ) => {
                    SyscallOutcome::Continue(if !tty.is_console { -25 } else { 0 })
                }
                (OpenFd::ConsoleIn(tty), TIOCGPGRP) => {
                    if !tty.is_console {
                        return SyscallOutcome::Continue(-25);
                    }
                    let fg = t.proc.kernel.fg_pgid.load(Ordering::Relaxed);
                    tty.fg_pgid = fg;
                    let _ = t.cpu.write_u32(arg, fg as u32);
                    SyscallOutcome::Continue(0)
                }
                (OpenFd::ConsoleIn(tty), TIOCSPGRP) => {
                    if !tty.is_console {
                        return SyscallOutcome::Continue(-25);
                    }
                    if let Ok(v) = t.cpu.read_u32(arg) {
                        tty.fg_pgid = v as i32;
                        t.proc.kernel.fg_pgid.store(v as i32, Ordering::Relaxed);
                    }
                    SyscallOutcome::Continue(0)
                }
                (OpenFd::ConsoleOut { .. }, TCGETS) => {
                    if !std::io::IsTerminal::is_terminal(&std::io::stdout()) {
                        return SyscallOutcome::Continue(-25);
                    }
                    drop(g);
                    let mut termios = super::fd::TtyState::default_termios();
                    if let Some(in_e) = t.proc.fds.lock().unwrap().get(0).cloned() {
                        if let OpenFd::ConsoleIn(tty) = &*in_e.fd.lock().unwrap() {
                            termios = tty.termios;
                        }
                    }
                    let _ = t.cpu.write(arg, &termios);
                    SyscallOutcome::Continue(0)
                }
                (OpenFd::ConsoleOut { .. }, TCSETS | TCSETSW | TCSETSF) => {
                    if !std::io::IsTerminal::is_terminal(&std::io::stdout()) {
                        return SyscallOutcome::Continue(-25);
                    }
                    drop(g);
                    let mut buf = [0u8; 36];
                    if t.cpu.read(arg, &mut buf).is_err() {
                        return SyscallOutcome::Continue(-14);
                    }
                    if let Some(in_e) = t.proc.fds.lock().unwrap().get(0).cloned() {
                        if let OpenFd::ConsoleIn(tty) = &mut *in_e.fd.lock().unwrap() {
                            tty.termios = buf;
                            tty.apply_console_mode();
                        }
                    }
                    SyscallOutcome::Continue(0)
                }
                (OpenFd::ConsoleOut { .. }, TIOCSWINSZ) => {
                    if !std::io::IsTerminal::is_terminal(&std::io::stdout()) {
                        return SyscallOutcome::Continue(-25);
                    }
                    SyscallOutcome::Continue(0)
                }
                (OpenFd::ConsoleOut { .. }, TIOCGPGRP) => {
                    if !std::io::IsTerminal::is_terminal(&std::io::stdout()) {
                        return SyscallOutcome::Continue(-25);
                    }
                    let fg = t.proc.kernel.fg_pgid.load(Ordering::Relaxed) as u32;
                    let _ = t.cpu.write_u32(arg, fg);
                    SyscallOutcome::Continue(0)
                }
                (OpenFd::ConsoleOut { .. }, TIOCSPGRP) => {
                    if !std::io::IsTerminal::is_terminal(&std::io::stdout()) {
                        return SyscallOutcome::Continue(-25);
                    }
                    if let Ok(v) = t.cpu.read_u32(arg) {
                        t.proc.kernel.fg_pgid.store(v as i32, Ordering::Relaxed);
                    }
                    SyscallOutcome::Continue(0)
                }
                (OpenFd::PipeRead(end, _), FIONREAD) => {
                    let n = end.0.inner.lock().unwrap().buf.len() as u32;
                    let _ = t.cpu.write_u32(arg, n);
                    SyscallOutcome::Continue(0)
                }
                (OpenFd::PipeRead(_, nb), FIONBIO) | (OpenFd::PipeWrite(_, nb), FIONBIO) => {
                    let v = t.cpu.read_u32(arg).unwrap_or(0);
                    *nb = v != 0;
                    SyscallOutcome::Continue(0)
                }
                (OpenFd::EventFd(ev), FIONBIO) => {
                    let v = t.cpu.read_u32(arg).unwrap_or(0);
                    ev.inner.lock().unwrap().nonblock = v != 0;
                    SyscallOutcome::Continue(0)
                }
                (OpenFd::TimerFd(tm), FIONBIO) => {
                    let v = t.cpu.read_u32(arg).unwrap_or(0);
                    tm.inner.lock().unwrap().nonblock = v != 0;
                    SyscallOutcome::Continue(0)
                }
                (OpenFd::Wkfb { nonblock, .. }, FIONBIO) => {
                    let v = t.cpu.read_u32(arg).unwrap_or(0);
                    *nonblock = v != 0;
                    SyscallOutcome::Continue(0)
                }
                (OpenFd::Memfd(m), ASHMEM_SET_NAME) => {
                    if let Ok(name) = t.cpu.read_string(arg) {
                        m.lock().unwrap().name = name;
                    }
                    SyscallOutcome::Continue(0)
                }
                (OpenFd::Memfd(m), ASHMEM_GET_NAME) => {
                    let name = m.lock().unwrap().name.clone();
                    let mut buf = [0u8; 256];
                    let b = name.as_bytes();
                    let n = b.len().min(255);
                    buf[..n].copy_from_slice(&b[..n]);
                    let _ = t.cpu.write(arg, &buf);
                    SyscallOutcome::Continue(0)
                }
                (OpenFd::Memfd(m), ASHMEM_SET_SIZE) => {
                    match m.lock().unwrap().resize(arg as usize) {
                        Ok(()) => SyscallOutcome::Continue(0),
                        Err(err) => SyscallOutcome::Continue(err),
                    }
                }
                (OpenFd::Memfd(m), ASHMEM_GET_SIZE) => {
                    SyscallOutcome::Continue(m.lock().unwrap().len as i64)
                }
                (OpenFd::Memfd(_), ASHMEM_PIN | ASHMEM_UNPIN | 0x4008_7705) => SyscallOutcome::Continue(0),
                (OpenFd::Memfd(_), 0x0000_7706) => SyscallOutcome::Continue(7),
                _ => SyscallOutcome::Continue(-25),
            }
        }

        // flock(fd, operation)
        32 => SyscallOutcome::Continue(0),

        // mkdirat(dirfd, pathname, mode)
        34 => {
            let Ok(base) = dirfd_base(t, a[0] as i32) else {
                return SyscallOutcome::Continue(-9);
            };
            let Ok(raw) = t.cpu.read_string(a[1]) else {
                return SyscallOutcome::Continue(-14);
            };
            let parent_raw = parent_of(&raw);
            let leaf = raw.trim_end_matches('/').rsplit('/').next().unwrap_or("");
            if leaf.is_empty() {
                return SyscallOutcome::Continue(-17);
            }
            let target_parent = if raw.contains('/') {
                match t.proc.kernel.vfs.resolve(&base, &parent_raw, true) {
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
            let host = t.proc.kernel.vfs.host_path_for(&full_guest);
            match fs::create_dir(&host) {
                Ok(()) => SyscallOutcome::Continue(0),
                Err(e) => SyscallOutcome::Continue(io_to_errno(e)),
            }
        }

        // unlinkat(dirfd, pathname, flags)
        35 => {
            let Ok(base) = dirfd_base(t, a[0] as i32) else {
                return SyscallOutcome::Continue(-9);
            };
            let Ok(raw) = t.cpu.read_string(a[1]) else {
                return SyscallOutcome::Continue(-14);
            };
            let flags = a[2] as u32;
            match t.proc.kernel.vfs.resolve(&base, &raw, false) {
                Ok(ResolvedKind::Symlink { guest_path, .. }) => {
                    if (flags & AT_REMOVEDIR) != 0 {
                        return SyscallOutcome::Continue(-20);
                    }
                    t.proc.kernel.vfs.remove_symlink(&guest_path);
                    SyscallOutcome::Continue(0)
                }
                Ok(ResolvedKind::Host { host_path, .. }) => {
                    let r = if (flags & AT_REMOVEDIR) != 0 {
                        fs::remove_dir(&host_path)
                    } else if host_path.is_dir() {
                        return SyscallOutcome::Continue(-21);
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
            let Ok(target) = t.cpu.read_string(a[0]) else {
                return SyscallOutcome::Continue(-14);
            };
            let Ok(base) = dirfd_base(t, a[1] as i32) else {
                return SyscallOutcome::Continue(-9);
            };
            let Ok(raw) = t.cpu.read_string(a[2]) else {
                return SyscallOutcome::Continue(-14);
            };
            let link_guest = match t.proc.kernel.vfs.resolve(&base, &raw, false) {
                Ok(ResolvedKind::Symlink { .. }) => return SyscallOutcome::Continue(-17),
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
            match t.proc.kernel.vfs.add_symlink(&link_guest, &target) {
                Ok(()) => SyscallOutcome::Continue(0),
                Err(e) => SyscallOutcome::Continue(e),
            }
        }

        // linkat
        37 => {
            let Ok(old_base) = dirfd_base(t, a[0] as i32) else {
                return SyscallOutcome::Continue(-9);
            };
            let Ok(old_raw) = t.cpu.read_string(a[1]) else {
                return SyscallOutcome::Continue(-14);
            };
            let Ok(new_base) = dirfd_base(t, a[2] as i32) else {
                return SyscallOutcome::Continue(-9);
            };
            let Ok(new_raw) = t.cpu.read_string(a[3]) else {
                return SyscallOutcome::Continue(-14);
            };
            let Ok(ResolvedKind::Host {
                host_path: old_host,
                ..
            }) = t.proc.kernel.vfs.resolve(&old_base, &old_raw, true)
            else {
                return SyscallOutcome::Continue(-2);
            };
            let Ok(ResolvedKind::Host {
                host_path: new_host,
                ..
            }) = t.proc.kernel.vfs.resolve(&new_base, &new_raw, false)
            else {
                return SyscallOutcome::Continue(-2);
            };
            match fs::hard_link(&old_host, &new_host)
                .or_else(|_| fs::copy(&old_host, &new_host).map(|_| ()))
            {
                Ok(()) => SyscallOutcome::Continue(0),
                Err(e) => SyscallOutcome::Continue(io_to_errno(e)),
            }
        }

        // renameat(38) / renameat2(276)
        38 | 276 => {
            let Ok(old_base) = dirfd_base(t, a[0] as i32) else {
                return SyscallOutcome::Continue(-9);
            };
            let Ok(old_raw) = t.cpu.read_string(a[1]) else {
                return SyscallOutcome::Continue(-14);
            };
            let Ok(new_base) = dirfd_base(t, a[2] as i32) else {
                return SyscallOutcome::Continue(-9);
            };
            let Ok(new_raw) = t.cpu.read_string(a[3]) else {
                return SyscallOutcome::Continue(-14);
            };
            let Ok(old_res) = t.proc.kernel.vfs.resolve(&old_base, &old_raw, false) else {
                return SyscallOutcome::Continue(-2);
            };
            let Ok(new_res) = t.proc.kernel.vfs.resolve(&new_base, &new_raw, false) else {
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
                    t.proc.kernel.vfs.remove_symlink(&old_g);
                    let _ = t.proc.kernel.vfs.add_symlink(&new_g, &target);
                    SyscallOutcome::Continue(0)
                }
                (
                    ResolvedKind::Host {
                        host_path: old_h, ..
                    },
                    ResolvedKind::Host {
                        host_path: new_h, ..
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
            let target = if nr == 43 {
                t.cpu.read_string(a[0]).unwrap_or_default()
            } else {
                t.proc
                    .fds
                    .lock()
                    .unwrap()
                    .get(a[0] as i32)
                    .map(|e| e.fd.lock().unwrap().guest_path().to_string())
                    .unwrap_or_default()
            };
            let magic: u64 = if target.starts_with("/sys/fs/selinux") {
                0xf97c_ff8c // SELINUX_MAGIC
            } else {
                0xEF53
            };
            let mut st = [0u8; 120];
            st[0..8].copy_from_slice(&magic.to_le_bytes());
            st[8..16].copy_from_slice(&4096u64.to_le_bytes());
            st[16..24].copy_from_slice(&1_000_000u64.to_le_bytes());
            st[24..32].copy_from_slice(&500_000u64.to_le_bytes());
            st[32..40].copy_from_slice(&500_000u64.to_le_bytes());
            st[40..48].copy_from_slice(&100_000u64.to_le_bytes());
            st[48..56].copy_from_slice(&90_000u64.to_le_bytes());
            st[64..72].copy_from_slice(&255u64.to_le_bytes());
            st[72..80].copy_from_slice(&4096u64.to_le_bytes());
            let _ = t.cpu.write(buf_addr, &st);
            SyscallOutcome::Continue(0)
        }

        // truncate(45)
        45 => {
            let Ok(raw) = t.cpu.read_string(a[0]) else {
                return SyscallOutcome::Continue(-14);
            };
            let len = a[1];
            let cwd = t.proc.cwd.lock().unwrap().clone();
            match t.proc.kernel.vfs.resolve(&cwd, &raw, true) {
                Ok(ResolvedKind::Host { host_path, .. }) => {
                    match fs::OpenOptions::new().write(true).open(&host_path) {
                        Ok(f) => match f.set_len(len) {
                            Ok(()) => SyscallOutcome::Continue(0),
                            Err(e) => SyscallOutcome::Continue(io_to_errno(e)),
                        },
                        Err(e) => SyscallOutcome::Continue(io_to_errno(e)),
                    }
                }
                Ok(_) => SyscallOutcome::Continue(-13),
                Err(e) => SyscallOutcome::Continue(e),
            }
        }

        // ftruncate(46)
        46 => {
            let (fd, len) = (a[0] as i32, a[1]);
            let Some(e) = t.proc.fds.lock().unwrap().get(fd).cloned() else {
                return SyscallOutcome::Continue(-9);
            };
            let g = e.fd.lock().unwrap();
            match &*g {
                OpenFd::HostFile(h) => match h.file.set_len(len) {
                    Ok(()) => SyscallOutcome::Continue(0),
                    Err(err) => SyscallOutcome::Continue(io_to_errno(err)),
                },
                OpenFd::Memfd(m) => match m.lock().unwrap().resize(len as usize) {
                    Ok(()) => SyscallOutcome::Continue(0),
                    Err(err) => SyscallOutcome::Continue(err),
                },
                _ => SyscallOutcome::Continue(-22),
            }
        }

        // faccessat(48) / faccessat2(439)
        48 | 439 => {
            let Ok(base) = dirfd_base(t, a[0] as i32) else {
                return SyscallOutcome::Continue(-9);
            };
            let Ok(raw) = t.cpu.read_string(a[1]) else {
                return SyscallOutcome::Continue(-14);
            };
            let resolved = match t.proc.kernel.vfs.resolve(&base, &raw, true) {
                Ok(r) => r,
                Err(e) => {
                    trace_log(t, format!("faccessat({raw:?}) = {e}"));
                    return SyscallOutcome::Continue(e);
                }
            };
            match stat_resolved(t, &resolved) {
                Ok(_) => {
                    if (a[2] & 2) != 0 {
                        if let ResolvedKind::Host { guest_path, .. } = &resolved {
                            if guest_path.starts_with("/data/app/")
                                || guest_path.starts_with("/system/")
                                || guest_path.starts_with("/apex/")
                                || guest_path.starts_with("/vendor/")
                            {
                                trace_log(t, format!("faccessat({raw:?}, W_OK) = -13"));
                                return SyscallOutcome::Continue(-13);
                            }
                        }
                    }
                    trace_log(t, format!("faccessat({raw:?}) = 0"));
                    SyscallOutcome::Continue(0)
                }
                Err(e) => {
                    trace_log(t, format!("faccessat({raw:?}) = {e}"));
                    SyscallOutcome::Continue(e)
                }
            }
        }

        // chdir(path)
        49 => {
            let Ok(raw) = t.cpu.read_string(a[0]) else {
                return SyscallOutcome::Continue(-14);
            };
            let cwd = t.proc.cwd.lock().unwrap().clone();
            match t.proc.kernel.vfs.resolve(&cwd, &raw, true) {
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
                    *t.proc.cwd.lock().unwrap() = guest_path;
                    SyscallOutcome::Continue(0)
                }
                Ok(ResolvedKind::Dev { guest_path, name }) if name.is_empty() => {
                    *t.proc.cwd.lock().unwrap() = guest_path;
                    SyscallOutcome::Continue(0)
                }
                Ok(ResolvedKind::Proc { guest_path, rel })
                    if rel.is_empty() || rel == "self" || rel == "self/fd" =>
                {
                    *t.proc.cwd.lock().unwrap() = guest_path;
                    SyscallOutcome::Continue(0)
                }
                Ok(ResolvedKind::Sys { guest_path, rel }) if t.proc.kernel.vfs.is_sys_dir(&rel) => {
                    *t.proc.cwd.lock().unwrap() = guest_path;
                    SyscallOutcome::Continue(0)
                }
                Ok(_) => SyscallOutcome::Continue(-20),
                Err(e) => SyscallOutcome::Continue(e),
            }
        }

        // fchdir(fd)
        50 => {
            let fd = a[0] as i32;
            let Some(e) = t.proc.fds.lock().unwrap().get(fd).cloned() else {
                return SyscallOutcome::Continue(-9);
            };
            let g = e.fd.lock().unwrap();
            match &*g {
                OpenFd::HostFile(h) if h.is_dir => {
                    *t.proc.cwd.lock().unwrap() = h.guest_path.clone();
                    SyscallOutcome::Continue(0)
                }
                OpenFd::VirtualFile(v) if v.is_dir => {
                    *t.proc.cwd.lock().unwrap() = v.guest_path.clone();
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
            let Ok(base) = dirfd_base(t, dirfd) else {
                return SyscallOutcome::Continue(-9);
            };
            let Ok(raw) = t.cpu.read_string(a[1]) else {
                return SyscallOutcome::Continue(-14);
            };
            let flags = a[2] as u32;
            let o_nofollow = 0o400000;
            let follow = (flags & o_nofollow) == 0;
            let resolved = match t.proc.kernel.vfs.resolve(&base, &raw, follow) {
                Ok(r) => r,
                Err(e) => return SyscallOutcome::Continue(e),
            };
            match open_resolved(t, resolved, flags) {
                Ok(open) => {
                    let cloexec = (flags & O_CLOEXEC) != 0;
                    let fd = t.proc.fds.lock().unwrap().alloc(0, FdEntry::new(open, cloexec));
                    t.proc.refresh_proc_snapshots();
                    trace_log(t, format!("openat({raw:?}, {flags:#o}) = {fd}"));
                    SyscallOutcome::Continue(fd as i64)
                }
                Err(e) => {
                    trace_log(t, format!("openat({raw:?}, {flags:#o}) = {e}"));
                    SyscallOutcome::Continue(e)
                }
            }
        }

        // close(fd)
        57 => {
            let fd = a[0] as i32;
            let removed = t.proc.fds.lock().unwrap().remove(fd).is_some();
            if removed {
                t.proc.refresh_proc_snapshots();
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
            let (rfd, wfd) = {
                let mut fds = t.proc.fds.lock().unwrap();
                let rfd = fds.alloc(0, FdEntry::new(OpenFd::PipeRead(r_end, nonblock), cloexec));
                let wfd = fds.alloc(0, FdEntry::new(OpenFd::PipeWrite(w_end, nonblock), cloexec));
                (rfd, wfd)
            };
            if t.cpu.write_u32(out_addr, rfd as u32).is_err()
                || t.cpu.write_u32(out_addr + 4, wfd as u32).is_err()
            {
                let mut fds = t.proc.fds.lock().unwrap();
                fds.remove(rfd);
                fds.remove(wfd);
                return SyscallOutcome::Continue(-14);
            }
            t.proc.refresh_proc_snapshots();
            SyscallOutcome::Continue(0)
        }

        // getdents64(fd, dirp, count)
        61 => {
            let (fd, dirp, count) = (a[0] as i32, a[1], a[2] as usize);
            let Some(e) = t.proc.fds.lock().unwrap().get(fd).cloned() else {
                return SyscallOutcome::Continue(-9);
            };
            let mut g = e.fd.lock().unwrap();
            let (entries, pos) = match &mut *g {
                OpenFd::HostFile(h) if h.is_dir => {
                    if h.dir_entries.is_none() {
                        match t.proc.kernel.vfs.list_dir(&h.guest_path, &t.proc.kernel, t.proc.pid) {
                            Ok(v) => h.dir_entries = Some(v),
                            Err(err) => return SyscallOutcome::Continue(err),
                        }
                    }
                    (h.dir_entries.as_ref().unwrap(), &mut h.dir_pos)
                }
                OpenFd::VirtualFile(v) if v.is_dir => {
                    if v.dir_entries.is_none() {
                        match t.proc.kernel.vfs.list_dir(&v.guest_path, &t.proc.kernel, t.proc.pid) {
                            Ok(list) => v.dir_entries = Some(list),
                            Err(err) => return SyscallOutcome::Continue(err),
                        }
                    }
                    (v.dir_entries.as_ref().unwrap(), &mut v.dir_pos)
                }
                _ => return SyscallOutcome::Continue(-20),
            };

            let mut written = 0usize;
            while *pos < entries.len() {
                let item = &entries[*pos];
                let name_bytes = item.name.as_bytes();
                let raw_len = 19 + name_bytes.len() + 1;
                let reclen = (raw_len + 7) & !7;
                if written + reclen > count {
                    if written == 0 {
                        return SyscallOutcome::Continue(-22);
                    }
                    break;
                }
                let mut rec = vec![0u8; reclen];
                rec[0..8].copy_from_slice(&item.ino.to_le_bytes());
                rec[8..16].copy_from_slice(&((*pos + 1) as i64).to_le_bytes());
                rec[16..18].copy_from_slice(&(reclen as u16).to_le_bytes());
                rec[18] = item.d_type;
                rec[19..19 + name_bytes.len()].copy_from_slice(name_bytes);
                if t.cpu.write(dirp + written as u64, &rec).is_err() {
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
            let Some(e) = t.proc.fds.lock().unwrap().get(fd).cloned() else {
                return SyscallOutcome::Continue(-9);
            };
            let mut g = e.fd.lock().unwrap();
            match &mut *g {
                OpenFd::HostFile(h) => {
                    if h.is_dir {
                        if whence == 0 && offset == 0 {
                            h.dir_pos = 0;
                            h.dir_entries = None;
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
                OpenFd::Memfd(m) => {
                    let mut mg = m.lock().unwrap();
                    let next = match whence {
                        0 => offset,
                        1 => mg.pos as i64 + offset,
                        2 => mg.len as i64 + offset,
                        _ => return SyscallOutcome::Continue(-22),
                    };
                    if next < 0 {
                        return SyscallOutcome::Continue(-22);
                    }
                    mg.pos = next as usize;
                    SyscallOutcome::Continue(next)
                }
                OpenFd::PipeRead(_, _) | OpenFd::PipeWrite(_, _) => SyscallOutcome::Continue(-29),
                _ => SyscallOutcome::Continue(0),
            }
        }

        // read(fd, buf, count)
        63 => {
            let (fd, buf_addr, count) = (a[0] as i32, a[1], a[2] as usize);
            let Some(e) = t.proc.fds.lock().unwrap().get(fd).cloned() else {
                return SyscallOutcome::Continue(-9);
            };
            if count == 0 {
                return SyscallOutcome::Continue(0);
            }
            let mut buf = vec![0u8; count.min(4 * 1024 * 1024)];
            let check = t.make_interrupt_check();
            let res = t.unlocked(|| OpenFd::read_arc_interruptible(&e.fd, &mut buf, &check));
            match res {
                Ok(n) => {
                    if n > 0 && t.cpu.write(buf_addr, &buf[..n]).is_err() {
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
            let Some(e) = t.proc.fds.lock().unwrap().get(fd).cloned() else {
                return SyscallOutcome::Continue(-9);
            };
            if count == 0 {
                return SyscallOutcome::Continue(0);
            }
            let Ok(data) = t.cpu.read_vec(buf_addr, count.min(4 * 1024 * 1024)) else {
                return SyscallOutcome::Continue(-14);
            };
            let res = OpenFd::write_arc(&e.fd, &data);
            match res {
                Ok(n) => SyscallOutcome::Continue(n as i64),
                Err(err) => SyscallOutcome::Continue(err),
            }
        }

        // readv(fd, iov, iovcnt)
        65 => {
            let (fd, iov_addr, iovcnt) = (a[0] as i32, a[1], a[2] as usize);
            let Some(e) = t.proc.fds.lock().unwrap().get(fd).cloned() else {
                return SyscallOutcome::Continue(-9);
            };
            let mut total = 0usize;
            for i in 0..iovcnt.min(1024) {
                let (base, len) = (
                    t.cpu.read_u64(iov_addr + (i as u64) * 16).unwrap_or(0),
                    t.cpu.read_u64(iov_addr + (i as u64) * 16 + 8).unwrap_or(0) as usize,
                );
                if len == 0 {
                    continue;
                }
                let mut buf = vec![0u8; len.min(4 * 1024 * 1024)];
                let check = t.make_interrupt_check();
                let res = t.unlocked(|| OpenFd::read_arc_interruptible(&e.fd, &mut buf, &check));
                let n = match res {
                    Ok(n) => n,
                    Err(err) => {
                        return SyscallOutcome::Continue(if total > 0 { total as i64 } else { err });
                    }
                };
                if n > 0 && t.cpu.write(base, &buf[..n]).is_err() {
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
            let Some(e) = t.proc.fds.lock().unwrap().get(fd).cloned() else {
                return SyscallOutcome::Continue(-9);
            };
            let mut combined = Vec::new();
            for i in 0..iovcnt.min(1024) {
                let base = t.cpu.read_u64(iov_addr + (i as u64) * 16).unwrap_or(0);
                let len = t.cpu.read_u64(iov_addr + (i as u64) * 16 + 8).unwrap_or(0) as usize;
                if len == 0 {
                    continue;
                }
                let Ok(chunk) = t.cpu.read_vec(base, len.min(4 * 1024 * 1024)) else {
                    return SyscallOutcome::Continue(-14);
                };
                combined.extend_from_slice(&chunk);
            }
            let res = OpenFd::write_arc(&e.fd, &combined);
            match res {
                Ok(n) => SyscallOutcome::Continue(n as i64),
                Err(err) => SyscallOutcome::Continue(err),
            }
        }

        // pread64(fd, buf, count, offset)
        67 => {
            let (fd, buf_addr, count, offset) = (a[0] as i32, a[1], a[2] as usize, a[3]);
            let Some(e) = t.proc.fds.lock().unwrap().get(fd).cloned() else {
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
                            if n > 0 && t.cpu.write(buf_addr, &buf[..n]).is_err() {
                                return SyscallOutcome::Continue(-14);
                            }
                            SyscallOutcome::Continue(n as i64)
                        }
                        Err(err) => SyscallOutcome::Continue(err),
                    }
                }
                OpenFd::Memfd(m) => {
                    let mut buf = vec![0u8; count.min(4 * 1024 * 1024)];
                    let n = m.lock().unwrap().read_at(offset as usize, &mut buf);
                    if n > 0 && t.cpu.write(buf_addr, &buf[..n]).is_err() {
                        return SyscallOutcome::Continue(-14);
                    }
                    SyscallOutcome::Continue(n as i64)
                }
                _ => SyscallOutcome::Continue(-29),
            }
        }

        // pwrite64(fd, buf, count, offset)
        68 => {
            let (fd, buf_addr, count, offset) = (a[0] as i32, a[1], a[2] as usize, a[3]);
            let Some(e) = t.proc.fds.lock().unwrap().get(fd).cloned() else {
                return SyscallOutcome::Continue(-9);
            };
            let Ok(data) = t.cpu.read_vec(buf_addr, count.min(4 * 1024 * 1024)) else {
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
                OpenFd::Memfd(m) => match m.lock().unwrap().write_at(offset as usize, &data) {
                    Ok(n) => SyscallOutcome::Continue(n as i64),
                    Err(err) => SyscallOutcome::Continue(err),
                },
                _ => SyscallOutcome::Continue(-29),
            }
        }

        // sendfile(out_fd, in_fd, offset_ptr, count)
        71 => {
            let (out_fd, in_fd, off_ptr, count) = (a[0] as i32, a[1] as i32, a[2], a[3] as usize);
            let (in_e, out_e) = {
                let fds = t.proc.fds.lock().unwrap();
                let (Some(i), Some(o)) = (fds.get(in_fd).cloned(), fds.get(out_fd).cloned()) else {
                    return SyscallOutcome::Continue(-9);
                };
                (i, o)
            };
            let mut buf = vec![0u8; count.min(256 * 1024)];
            let read_n = {
                let mut g = in_e.fd.lock().unwrap();
                if off_ptr != 0 {
                    if let OpenFd::HostFile(h) = &mut *g {
                        let off = t.cpu.read_u64(off_ptr).unwrap_or(0);
                        let _ = h.file.seek(SeekFrom::Start(off));
                    }
                }
                match g.read(&mut buf) {
                    Ok(n) => n,
                    Err(err) => return SyscallOutcome::Continue(err),
                }
            };
            if off_ptr != 0 {
                let off = t.cpu.read_u64(off_ptr).unwrap_or(0);
                let _ = t.cpu.write_u64(off_ptr, off + read_n as u64);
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

        // pselect6
        72 => {
            let (nfds, rfds_p, wfds_p, timeout_p) = (a[0] as usize, a[1], a[2], a[4]);
            let timeout_ms = if timeout_p == 0 {
                -1i64
            } else {
                let sec = t.cpu.read_u64(timeout_p).unwrap_or(0) as i64;
                let nsec = t.cpu.read_u64(timeout_p + 8).unwrap_or(0) as i64;
                sec.saturating_mul(1000) + nsec / 1_000_000
            };
            let words = (nfds + 63) / 64;
            let mut rbits = if rfds_p != 0 && words > 0 {
                (0..words)
                    .map(|i| t.cpu.read_u64(rfds_p + i as u64 * 8).unwrap_or(0))
                    .collect()
            } else {
                vec![0u64; words]
            };
            let mut wbits = if wfds_p != 0 && words > 0 {
                (0..words)
                    .map(|i| t.cpu.read_u64(wfds_p + i as u64 * 8).unwrap_or(0))
                    .collect()
            } else {
                vec![0u64; words]
            };

            let mut list = Vec::new();
            let mut meta = Vec::new();
            {
                let fds = t.proc.fds.lock().unwrap();
                for fd in 0..nfds {
                    let want_r = rfds_p != 0 && ((rbits[fd / 64] >> (fd % 64)) & 1) != 0;
                    let want_w = wfds_p != 0 && ((wbits[fd / 64] >> (fd % 64)) & 1) != 0;
                    if want_r || want_w {
                        if let Some(e) = fds.get(fd as i32) {
                            let ev = (if want_r { POLLIN } else { 0 })
                                | (if want_w { POLLOUT } else { 0 });
                            list.push((e.fd.clone(), ev));
                            meta.push(fd);
                        }
                    }
                }
            }
            let check = t.make_interrupt_check();
            let revents = match t.unlocked(|| wait_poll_interruptible(&list, timeout_ms, &check)) {
                Ok(v) => v,
                Err(e) => return SyscallOutcome::Continue(e),
            };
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
                    let _ = t.cpu.write_u64(rfds_p + i as u64 * 8, w);
                }
            }
            if wfds_p != 0 {
                for (i, &w) in wbits.iter().enumerate() {
                    let _ = t.cpu.write_u64(wfds_p + i as u64 * 8, w);
                }
            }
            SyscallOutcome::Continue(ready)
        }

        // ppoll
        73 => {
            let (fds_addr, nfds, tmo_p) = (a[0], a[1] as usize, a[2]);
            let timeout_ms = if tmo_p == 0 {
                -1i64
            } else {
                let sec = t.cpu.read_u64(tmo_p).unwrap_or(0) as i64;
                let nsec = t.cpu.read_u64(tmo_p + 8).unwrap_or(0) as i64;
                sec.saturating_mul(1000) + nsec / 1_000_000
            };
            let mut items = Vec::with_capacity(nfds);
            let mut fds_raw = Vec::with_capacity(nfds);
            {
                let fds = t.proc.fds.lock().unwrap();
                for i in 0..nfds.min(1024) {
                    let base = fds_addr + (i as u64) * 8;
                    let fd = t.cpu.read_u32(base).unwrap_or(0) as i32;
                    let ev = t.cpu.read_u16(base + 4).unwrap_or(0) as i16;
                    let valid = fds.get(fd).is_some();
                    fds_raw.push((base, fd, valid));
                    if let Some(e) = fds.get(fd) {
                        items.push((e.fd.clone(), ev));
                    } else {
                        items.push((Arc::new(Mutex::new(OpenFd::DevNull)), 0));
                    }
                }
            }
            let check = t.make_interrupt_check();
            let revents = match t.unlocked(|| wait_poll_interruptible(&items, timeout_ms, &check)) {
                Ok(v) => v,
                Err(e) => return SyscallOutcome::Continue(e),
            };
            let mut count = 0i64;
            for (i, &rev) in revents.iter().enumerate() {
                let (base, fd, valid) = fds_raw[i];
                let r = if fd < 0 { 0 } else if !valid { 0x0020i16 } else { rev };
                if r != 0 {
                    count += 1;
                }
                let _ = t.cpu.write(base + 6, &r.to_le_bytes());
            }
            SyscallOutcome::Continue(count)
        }

        // readlinkat(dirfd, pathname, buf, bufsiz)
        78 => {
            let Ok(base) = dirfd_base(t, a[0] as i32) else {
                return SyscallOutcome::Continue(-9);
            };
            let Ok(raw) = t.cpu.read_string(a[1]) else {
                return SyscallOutcome::Continue(-14);
            };
            let (buf, bufsiz) = (a[2], a[3] as usize);
            let target = match t.proc.kernel.vfs.resolve(&base, &raw, false) {
                Ok(ResolvedKind::Symlink { target, .. }) => target,
                Ok(ResolvedKind::Proc { rel, .. }) => {
                    if rel == "self" {
                        t.proc.pid.to_string()
                    } else if let Some((pid_part, leaf)) = rel.split_once('/') {
                        let target_pid = if pid_part == "self" {
                            Some(t.proc.pid)
                        } else {
                            pid_part.parse::<i32>().ok()
                        };
                        let Some(tpid) = target_pid else {
                            return SyscallOutcome::Continue(-22);
                        };
                        if leaf == "exe" {
                            if tpid == t.proc.pid {
                                t.proc.exe.lock().unwrap().clone()
                            } else if let Some(rec) = t.proc.kernel.procs.lock().unwrap().get(&tpid) {
                                rec.exe.clone()
                            } else if tpid == 1 {
                                "/system/bin/init".to_string()
                            } else {
                                return SyscallOutcome::Continue(-2);
                            }
                        } else if let Some(fd_str) = leaf.strip_prefix("fd/") {
                            let fd_num = fd_str.parse::<i32>().unwrap_or(-1);
                            if tpid == t.proc.pid {
                                if let Some(e) = t.proc.fds.lock().unwrap().get(fd_num) {
                                    e.fd.lock().unwrap().guest_path().to_string()
                                } else {
                                    return SyscallOutcome::Continue(-2);
                                }
                            } else if let Some(rec) = t.proc.kernel.procs.lock().unwrap().get(&tpid) {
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
            if t.cpu.write(buf, &tb[..n]).is_err() {
                return SyscallOutcome::Continue(-14);
            }
            SyscallOutcome::Continue(n as i64)
        }

        // newfstatat(dirfd, pathname, statbuf, flags)
        79 => {
            let dirfd = a[0] as i32;
            let Ok(raw) = t.cpu.read_string(a[1]) else {
                return SyscallOutcome::Continue(-14);
            };
            let (statbuf, flags) = (a[2], a[3] as u32);
            if (flags & AT_EMPTY_PATH) != 0 && raw.is_empty() {
                let Some(e) = t.proc.fds.lock().unwrap().get(dirfd).cloned() else {
                    return SyscallOutcome::Continue(-9);
                };
                let (mode, size, ino, nlink, msec, mnsec) = stat_open_fd(&e);
                let (uid, gid) = path_uid_gid(e.fd.lock().unwrap().guest_path());
                return match write_stat_buf(&mut t.cpu, statbuf, mode, size, ino, nlink, msec, mnsec, uid, gid) {
                    Ok(()) => SyscallOutcome::Continue(0),
                    Err(err) => SyscallOutcome::Continue(err),
                };
            }
            let Ok(base) = dirfd_base(t, dirfd) else {
                return SyscallOutcome::Continue(-9);
            };
            let follow = (flags & AT_SYMLINK_NOFOLLOW) == 0;
            trace_log(t, format!("newfstatat({raw:?}, flags={flags:#x})"));
            let resolved = match t.proc.kernel.vfs.resolve(&base, &raw, follow) {
                Ok(r) => r,
                Err(e) => return SyscallOutcome::Continue(e),
            };
            let (mode, size, ino, nlink, msec, mnsec) = match stat_resolved(t, &resolved) {
                Ok(v) => v,
                Err(e) => return SyscallOutcome::Continue(e),
            };
            let (uid, gid) = resolved_uid_gid(&resolved);
            match write_stat_buf(&mut t.cpu, statbuf, mode, size, ino, nlink, msec, mnsec, uid, gid) {
                Ok(()) => SyscallOutcome::Continue(0),
                Err(err) => SyscallOutcome::Continue(err),
            }
        }

        // fstat(fd, statbuf)
        80 => {
            let (fd, statbuf) = (a[0] as i32, a[1]);
            let Some(e) = t.proc.fds.lock().unwrap().get(fd).cloned() else {
                return SyscallOutcome::Continue(-9);
            };
            let (mode, size, ino, nlink, msec, mnsec) = stat_open_fd(&e);
            let (uid, gid) = path_uid_gid(e.fd.lock().unwrap().guest_path());
            match write_stat_buf(&mut t.cpu, statbuf, mode, size, ino, nlink, msec, mnsec, uid, gid) {
                Ok(()) => SyscallOutcome::Continue(0),
                Err(err) => SyscallOutcome::Continue(err),
            }
        }

        // fsync / fdatasync / utimensat
        82 | 83 | 88 => SyscallOutcome::Continue(0),

        // timerfd_create(clockid, flags)
        85 => {
            let (clockid, flags) = (a[0] as i32, a[1] as u32);
            let nonblock = (flags & O_NONBLOCK) != 0;
            let cloexec = (flags & O_CLOEXEC) != 0;
            let tm = TimerFdState::new(clockid, nonblock);
            let fd = t
                .proc
                .fds
                .lock()
                .unwrap()
                .alloc(0, FdEntry::new(OpenFd::TimerFd(tm), cloexec));
            t.proc.refresh_proc_snapshots();
            SyscallOutcome::Continue(fd as i64)
        }

        // timerfd_settime(fd, flags, new_value, old_value)
        86 => {
            let (fd, flags, new_ptr, old_ptr) = (a[0] as i32, a[1] as u32, a[2], a[3]);
            let Some(e) = t.proc.fds.lock().unwrap().get(fd).cloned() else {
                return SyscallOutcome::Continue(-9);
            };
            let tm = {
                let g = e.fd.lock().unwrap();
                match &*g {
                    OpenFd::TimerFd(tm) => tm.clone(),
                    _ => return SyscallOutcome::Continue(-22),
                }
            };
            let Ok(raw) = t.cpu.read_vec(new_ptr, 32) else {
                return SyscallOutcome::Continue(-14);
            };
            let it_int_s = u64::from_le_bytes(raw[0..8].try_into().unwrap());
            let it_int_ns = u64::from_le_bytes(raw[8..16].try_into().unwrap());
            let it_val_s = u64::from_le_bytes(raw[16..24].try_into().unwrap());
            let it_val_ns = u64::from_le_bytes(raw[24..32].try_into().unwrap());

            let interval = Duration::new(it_int_s, (it_int_ns as u32).min(999_999_999));
            let val_dur = Duration::new(it_val_s, (it_val_ns as u32).min(999_999_999));

            let mut g = tm.inner.lock().unwrap();
            if old_ptr != 0 {
                let rem = g
                    .next_fire
                    .map(|nf| nf.saturating_duration_since(Instant::now()))
                    .unwrap_or(Duration::ZERO);
                let mut old = [0u8; 32];
                old[0..8].copy_from_slice(&g.interval.as_secs().to_le_bytes());
                old[8..16].copy_from_slice(&(g.interval.subsec_nanos() as u64).to_le_bytes());
                old[16..24].copy_from_slice(&rem.as_secs().to_le_bytes());
                old[24..32].copy_from_slice(&(rem.subsec_nanos() as u64).to_le_bytes());
                let _ = t.cpu.write(old_ptr, &old);
            }
            if val_dur.is_zero() {
                g.next_fire = None;
            } else if (flags & 1) != 0 {
                // TFD_TIMER_ABSTIME
                if g.clockid == 0 || g.clockid == 8 {
                    let now_wall = SystemTime::now()
                        .duration_since(UNIX_EPOCH)
                        .unwrap_or_default();
                    let rem = val_dur.saturating_sub(now_wall);
                    g.next_fire = Some(Instant::now() + rem);
                } else {
                    let now_mono = t.proc.kernel.boot_time.elapsed();
                    let rem = val_dur.saturating_sub(now_mono);
                    g.next_fire = Some(Instant::now() + rem);
                }
            } else {
                g.next_fire = Some(Instant::now() + val_dur);
            }
            g.interval = interval;
            tm.cv.notify_all();
            SyscallOutcome::Continue(0)
        }

        // timerfd_gettime(fd, curr_value)
        87 => {
            let (fd, curr_ptr) = (a[0] as i32, a[1]);
            let Some(e) = t.proc.fds.lock().unwrap().get(fd).cloned() else {
                return SyscallOutcome::Continue(-9);
            };
            let tm = {
                let g = e.fd.lock().unwrap();
                match &*g {
                    OpenFd::TimerFd(tm) => tm.clone(),
                    _ => return SyscallOutcome::Continue(-22),
                }
            };
            let g = tm.inner.lock().unwrap();
            let rem = g
                .next_fire
                .map(|nf| nf.saturating_duration_since(Instant::now()))
                .unwrap_or(Duration::ZERO);
            let mut out = [0u8; 32];
            out[0..8].copy_from_slice(&g.interval.as_secs().to_le_bytes());
            out[8..16].copy_from_slice(&(g.interval.subsec_nanos() as u64).to_le_bytes());
            out[16..24].copy_from_slice(&rem.as_secs().to_le_bytes());
            out[24..32].copy_from_slice(&(rem.subsec_nanos() as u64).to_le_bytes());
            if t.cpu.write(curr_ptr, &out).is_err() {
                return SyscallOutcome::Continue(-14);
            }
            SyscallOutcome::Continue(0)
        }

        // exit(code) / exit_group(code)
        93 => {
            if t.proc.kernel.trace {
                let bt = guest_backtrace(&t.cpu, resume_pc)
                    .into_iter()
                    .map(|(k, pc)| format!("{k}={}", vma_label(t, pc)))
                    .collect::<Vec<_>>()
                    .join(" <- ");
                trace_log(t, format!("exit({}) backtrace: {bt}", a[0] as i32));
            }
            SyscallOutcome::ExitThread(a[0] as i32)
        }
        94 => {
            if t.proc.kernel.trace {
                let bt = guest_backtrace(&t.cpu, resume_pc)
                    .into_iter()
                    .map(|(k, pc)| format!("{k}={}", vma_label(t, pc)))
                    .collect::<Vec<_>>()
                    .join(" <- ");
                trace_log(t, format!("exit_group({}) backtrace: {bt}", a[0] as i32));
            }
            if a[0] as i32 != 0 {
                // Leaving with an error right after a fault (a crash handler that exits):
                // say where the fault was.
                report_fatal_fault(t, t.tid, 11);
                if std::env::var_os("WKERNEL_FAULTS").is_some() && !t.proc.kernel.trace {
                    let bt = guest_backtrace(&t.cpu, resume_pc)
                        .into_iter()
                        .map(|(k, pc)| format!("{k}={}", vma_label(t, pc)))
                        .collect::<Vec<_>>()
                        .join(" <- ");
                    eprintln!(
                        "[wkernel pid={} tid={}] exit_group({}) at {} backtrace: {bt}",
                        t.proc.pid, t.tid, a[0] as i32, vma_label(t, resume_pc)
                    );
                }
            }
            SyscallOutcome::ExitGroup(a[0] as i32)
        }

        // set_tid_address(tidptr)
        96 => {
            t.clear_child_tid = a[0];
            SyscallOutcome::Continue(t.tid as i64)
        }

        // futex(uaddr, op, val, timeout/val2, uaddr2, val3)
        98 => {
            const TBI_MASK: u64 = 0x00ff_ffff_ffff_ffff;
            let (uaddr, raw_op, val, tmo_addr, uaddr2, val3) = (
                a[0] & TBI_MASK,
                a[1] as u32,
                a[2] as u32,
                a[3] & TBI_MASK,
                a[4] & TBI_MASK,
                a[5] as u32,
            );
            let op = raw_op & 0x7f;
            match op {
                0 | 9 => {
                    // FUTEX_WAIT / FUTEX_WAIT_BITSET
                    //
                    // Everything that can read guest memory happens before the futex
                    // table lock is taken; the value compare and the enqueue themselves
                    // happen *inside* the lock, so a peer core that bumps the word and
                    // calls FUTEX_WAKE in between cannot lose our wakeup.
                    let bitset = if op == 0 { u32::MAX } else { val3 };
                    if bitset == 0 {
                        return SyscallOutcome::Continue(-22);
                    }

                    let deadline = if tmo_addr != 0 {
                        let sec = t.cpu.read_u64(tmo_addr).unwrap_or(0);
                        let nsec = t.cpu.read_u64(tmo_addr + 8).unwrap_or(0) as u32;
                        let dur = Duration::new(sec, nsec.min(999_999_999));
                        if op == 0 {
                            Some(Instant::now() + dur)
                        } else if (raw_op & 256) != 0 {
                            // FUTEX_CLOCK_REALTIME (absolute)
                            let now_wall = SystemTime::now()
                                .duration_since(UNIX_EPOCH)
                                .unwrap_or_default();
                            let rem = dur.saturating_sub(now_wall);
                            Some(Instant::now() + rem)
                        } else {
                            // CLOCK_MONOTONIC (absolute relative to boot_time)
                            let now_mono = t.proc.kernel.boot_time.elapsed();
                            let rem = dur.saturating_sub(now_mono);
                            Some(Instant::now() + rem)
                        }
                    } else {
                        None
                    };

                    if super::process::sample_pc_on() {
                        let bt = guest_backtrace(&t.cpu, resume_pc);
                        let mut s = String::new();
                        for (what, addr) in bt.iter().take(10) {
                            s.push_str(&format!("\n        {what} {}", vma_label(t, *addr)));
                        }
                        let mut g = super::THREAD_BT.lock().unwrap();
                        match g.iter_mut().find(|e| e.0 == t.tid) {
                            Some(e) => e.1 = s,
                            None => g.push((t.tid, s)),
                        }
                    }

                    let waiter = Arc::new(FutexWaiter::new(bitset));
                    {
                        let mut map = t.proc.futexes.lock().unwrap();
                        match t.cpu.read_u32(uaddr) {
                            Ok(cur) if cur == val => {}
                            Ok(_) => return SyscallOutcome::Continue(-11), // EAGAIN
                            Err(_) => return SyscallOutcome::Continue(-14),
                        }
                        map.entry(uaddr).or_default().push(waiter.clone());
                    }

                    if let Some(tctrl) = t.proc.threads.lock().unwrap().get(&t.tid).cloned() {
                        tctrl.lock().unwrap().active_waiter = Some(waiter.clone());
                    }

                    let woken = t.unlocked(|| waiter.wait(deadline));

                    if let Some(tctrl) = t.proc.threads.lock().unwrap().get(&t.tid).cloned() {
                        tctrl.lock().unwrap().active_waiter = None;
                    }

                    // Remove waiter if still queued (e.g. timed out).
                    {
                        let mut map = t.proc.futexes.lock().unwrap();
                        if let Some(list) = map.get_mut(&uaddr) {
                            list.retain(|w| !Arc::ptr_eq(w, &waiter));
                            if list.is_empty() {
                                map.remove(&uaddr);
                            }
                        }
                    }

                    if t.proc.stop_requested() {
                        return SyscallOutcome::Continue(-4);
                    }
                    let sigmask = t.sigmask;
                    let has_pending = t
                        .proc
                        .threads
                        .lock()
                        .unwrap()
                        .get(&t.tid)
                        .map(|tc| {
                            tc.lock().unwrap().pending_signals.iter().any(|&s| {
                                (1..=64).contains(&s) && (sigmask & (1u64 << (s - 1))) == 0
                            })
                        })
                        .unwrap_or(false);
                    if has_pending {
                        return SyscallOutcome::Continue(-4); // EINTR
                    }
                    SyscallOutcome::Continue(if woken { 0 } else { -110 }) // ETIMEDOUT
                }
                1 | 10 => {
                    // FUTEX_WAKE / FUTEX_WAKE_BITSET
                    let bitset = if op == 1 { u32::MAX } else { val3 };
                    let count = (val as usize).min(i32::MAX as usize);
                    let woken = t.proc.futex_wake(uaddr, count, bitset);
                    SyscallOutcome::Continue(woken as i64)
                }
                3 | 4 => {
                    // FUTEX_REQUEUE / FUTEX_CMP_REQUEUE
                    let wake_max = val as usize;
                    let requeue_max = tmo_addr as usize;
                    let mut map = t.proc.futexes.lock().unwrap();
                    if op == 4 {
                        // Compare under the futex lock, same reason as FUTEX_WAIT.
                        match t.cpu.read_u32(uaddr) {
                            Ok(cur) if cur == val3 => {}
                            Ok(_) => return SyscallOutcome::Continue(-11),
                            Err(_) => return SyscallOutcome::Continue(-14),
                        }
                    }
                    let mut woken = 0usize;
                    let mut moved = Vec::new();
                    if let Some(list) = map.get_mut(&uaddr) {
                        while woken < wake_max && !list.is_empty() {
                            list.remove(0).wake();
                            woken += 1;
                        }
                        while moved.len() < requeue_max && !list.is_empty() {
                            moved.push(list.remove(0));
                        }
                        if list.is_empty() {
                            map.remove(&uaddr);
                        }
                    }
                    let moved_cnt = moved.len();
                    if !moved.is_empty() {
                        map.entry(uaddr2).or_default().extend(moved);
                    }
                    let ret = if op == 4 { woken + moved_cnt } else { woken };
                    SyscallOutcome::Continue(ret as i64)
                }
                _ => SyscallOutcome::Continue(0),
            }
        }

        // set_robust_list
        99 => SyscallOutcome::Continue(0),

        // nanosleep(req, rem)
        101 => sleep_interruptible(t, a[0], a[1]),

        // clock_gettime(clk_id, tp)
        113 => {
            let (clk, tp) = (a[0] as i32, a[1]);
            let (sec, nsec) = match clk {
                1 | 4 | 6 => {
                    let d = t.proc.kernel.boot_time.elapsed();
                    (d.as_secs(), d.subsec_nanos() as u64)
                }
                _ => {
                    let d = SystemTime::now().duration_since(UNIX_EPOCH).unwrap_or_default();
                    (d.as_secs(), d.subsec_nanos() as u64)
                }
            };
            let _ = t.cpu.write_u64(tp, sec);
            let _ = t.cpu.write_u64(tp + 8, nsec);
            SyscallOutcome::Continue(0)
        }

        // clock_getres
        114 => {
            if a[1] != 0 {
                let _ = t.cpu.write_u64(a[1], 0);
                let _ = t.cpu.write_u64(a[1] + 8, 1);
            }
            SyscallOutcome::Continue(0)
        }

        // clock_nanosleep(clk, flags, req, rem)
        115 => sleep_interruptible(t, a[2], a[3]),

        // sched_setparam(118), sched_setscheduler(119), sched_getscheduler(120), sched_getparam(121)
        118 | 119 | 120 => SyscallOutcome::Continue(0),
        121 => {
            if a[1] != 0 && t.cpu.write_u32(a[1], 0).is_err() {
                return SyscallOutcome::Continue(-14);
            }
            SyscallOutcome::Continue(0)
        }

        // sched_setaffinity(122) / sched_getaffinity(123)
        122 => SyscallOutcome::Continue(0),
        123 => {
            let (cpusetsize, mask_ptr) = (a[1] as usize, a[2]);
            if cpusetsize == 0 || mask_ptr == 0 {
                return SyscallOutcome::Continue(-22);
            }
            let write_len = cpusetsize.min(8);
            let mut buf = vec![0u8; write_len];
            buf[0] = 0x0f; // 4 CPUs online
            if t.cpu.write(mask_ptr, &buf).is_err() {
                return SyscallOutcome::Continue(-14);
            }
            SyscallOutcome::Continue(write_len as i64)
        }

        // sched_yield
        124 => {
            t.unlocked(|| std::thread::yield_now());
            SyscallOutcome::Continue(0)
        }

        // sched_get_priority_max(125) / sched_get_priority_min(126)
        125 => SyscallOutcome::Continue(if a[0] == 0 { 0 } else { 99 }),
        126 => SyscallOutcome::Continue(if a[0] == 0 { 0 } else { 1 }),

        // kill(pid, sig)
        129 => {
            let (pid, sig) = (a[0] as i32, a[1] as i32);
            if pid <= 0 || pid == t.proc.pid {
                if sig == 0 {
                    return SyscallOutcome::Continue(0);
                }
                return dispatch_thread_signal(t, t.tid, sig, resume_pc);
            }
            if t.proc.kernel.procs.lock().unwrap().contains_key(&pid) {
                SyscallOutcome::Continue(0)
            } else {
                SyscallOutcome::Continue(-3)
            }
        }

        // tkill(tid, sig)
        130 => {
            let (tid, sig) = (a[0] as i32, a[1] as i32);
            dispatch_thread_signal(t, tid, sig, resume_pc)
        }

        // tgkill(tgid, tid, sig)
        131 => {
            let (tgid, tid, sig) = (a[0] as i32, a[1] as i32, a[2] as i32);
            if tgid != t.proc.pid {
                return SyscallOutcome::Continue(-3);
            }
            report_fatal_fault(t, tid, sig);
            dispatch_thread_signal(t, tid, sig, resume_pc)
        }

        // sigaltstack(ss, old_ss)
        132 => {
            if a[1] != 0 {
                let _ = t.cpu.write(a[1], &t.sigaltstack);
            }
            if a[0] != 0 {
                let _ = t.cpu.read(a[0], &mut t.sigaltstack);
            }
            SyscallOutcome::Continue(0)
        }

        // rt_sigsuspend(mask, sigsetsize)
        133 => {
            let mask_ptr = a[0];
            let temp_mask = if mask_ptr != 0 {
                t.cpu.read_u64(mask_ptr).unwrap_or(t.sigmask)
            } else {
                t.sigmask
            };
            let saved_mask = t.sigmask;
            t.sigmask = temp_mask;

            loop {
                if let Some(sig) = t.take_pending_signal() {
                    t.sigmask = saved_mask;
                    t.cpu.set_x(0, (-4i64) as u64);
                    t.cpu.set_pc(resume_pc);
                    if t.deliver_signal(sig, -6, 0) {
                        return SyscallOutcome::SignalReturned;
                    }
                    if matches!(sig, 2 | 3 | 4 | 6 | 7 | 8 | 9 | 11 | 15) {
                        return SyscallOutcome::ExitGroup(128 + sig);
                    }
                    return SyscallOutcome::Continue(-4);
                }
                if t.proc.stop_requested() {
                    t.sigmask = saved_mask;
                    return SyscallOutcome::Continue(-4);
                }
                let waiter = Arc::new(FutexWaiter::new(u32::MAX));
                if let Some(tc) = t.proc.threads.lock().unwrap().get(&t.tid).cloned() {
                    tc.lock().unwrap().active_waiter = Some(waiter.clone());
                }
                t.unlocked(|| {
                    waiter.wait(Some(Instant::now() + Duration::from_millis(20)));
                });
                if let Some(tc) = t.proc.threads.lock().unwrap().get(&t.tid).cloned() {
                    tc.lock().unwrap().active_waiter = None;
                }
            }
        }

        // rt_sigaction(signum, act, oldact, sigsetsize)
        134 => {
            let (sig, act_ptr, old_ptr) = (a[0] as i32, a[1], a[2]);
            if !(1..=64).contains(&sig) || sig == 9 || sig == 19 {
                return SyscallOutcome::Continue(-22);
            }
            let mut map = t.proc.sigactions.lock().unwrap();
            if old_ptr != 0 {
                let prev = map.get(&sig).copied().unwrap_or_default();
                let mut b = [0u8; 32];
                b[0..8].copy_from_slice(&prev.handler.to_le_bytes());
                b[8..16].copy_from_slice(&prev.flags.to_le_bytes());
                b[16..24].copy_from_slice(&prev.restorer.to_le_bytes());
                b[24..32].copy_from_slice(&prev.mask.to_le_bytes());
                if t.cpu.write(old_ptr, &b).is_err() {
                    return SyscallOutcome::Continue(-14);
                }
            }
            if act_ptr != 0 {
                let Ok(b) = t.cpu.read_vec(act_ptr, 32) else {
                    return SyscallOutcome::Continue(-14);
                };
                let act = GuestSigAction {
                    handler: u64::from_le_bytes(b[0..8].try_into().unwrap()),
                    flags: u64::from_le_bytes(b[8..16].try_into().unwrap()),
                    restorer: u64::from_le_bytes(b[16..24].try_into().unwrap()),
                    mask: u64::from_le_bytes(b[24..32].try_into().unwrap()),
                };
                map.insert(sig, act);
            }
            SyscallOutcome::Continue(0)
        }

        // rt_sigprocmask(how, set, oldset, sigsetsize)
        135 => {
            if a[2] != 0 {
                let _ = t.cpu.write_u64(a[2], t.sigmask);
            }
            if a[1] != 0 {
                if let Ok(v) = t.cpu.read_u64(a[1]) {
                    match a[0] {
                        0 => t.sigmask |= v,
                        1 => t.sigmask &= !v,
                        2 => t.sigmask = v,
                        _ => {}
                    }
                }
            }
            SyscallOutcome::Continue(0)
        }

        // rt_sigpending
        136 => {
            if a[0] != 0 {
                let _ = t.cpu.write_u64(a[0], 0);
            }
            SyscallOutcome::Continue(0)
        }

        // rt_sigtimedwait(uthese, uinfo, uts, sigsetsize)
        137 => {
            let (set_ptr, info_ptr, ts_ptr) = (a[0], a[1], a[2]);
            let wait_mask = if set_ptr != 0 {
                t.cpu.read_u64(set_ptr).unwrap_or(0)
            } else {
                0
            };
            let deadline = if ts_ptr != 0 {
                let sec = t.cpu.read_u64(ts_ptr).unwrap_or(0);
                let nsec = t.cpu.read_u64(ts_ptr + 8).unwrap_or(0);
                Some(Instant::now() + Duration::new(sec, (nsec as u32).min(999_999_999)))
            } else {
                None
            };

            loop {
                if let Some(tc) = t.proc.threads.lock().unwrap().get(&t.tid).cloned() {
                    let mut g = tc.lock().unwrap();
                    let mut found = None;
                    let mut kept = std::collections::VecDeque::new();
                    while let Some(sig) = g.pending_signals.pop_front() {
                        if found.is_none()
                            && (1..=64).contains(&sig)
                            && (wait_mask & (1u64 << (sig - 1))) != 0
                        {
                            found = Some(sig);
                        } else {
                            kept.push_back(sig);
                        }
                    }
                    g.pending_signals = kept;
                    if let Some(sig) = found {
                        drop(g);
                        if info_ptr != 0 {
                            let mut info = [0u8; 128];
                            info[0..4].copy_from_slice(&sig.to_le_bytes());
                            let _ = t.cpu.write(info_ptr, &info);
                        }
                        return SyscallOutcome::Continue(sig as i64);
                    }
                }

                if t.proc.stop_requested() {
                    return SyscallOutcome::Continue(-4);
                }
                if let Some(dl) = deadline {
                    if Instant::now() >= dl {
                        return SyscallOutcome::Continue(-11); // EAGAIN
                    }
                }

                let waiter = Arc::new(FutexWaiter::new(u32::MAX));
                if let Some(tc) = t.proc.threads.lock().unwrap().get(&t.tid).cloned() {
                    tc.lock().unwrap().active_waiter = Some(waiter.clone());
                }
                let step_dl = match deadline {
                    Some(dl) => dl.min(Instant::now() + Duration::from_millis(50)),
                    None => Instant::now() + Duration::from_millis(50),
                };
                t.unlocked(|| {
                    waiter.wait(Some(step_dl));
                });
                if let Some(tc) = t.proc.threads.lock().unwrap().get(&t.tid).cloned() {
                    tc.lock().unwrap().active_waiter = None;
                }
            }
        }

        // rt_sigreturn
        139 => match t.sigreturn() {
            Ok(()) => SyscallOutcome::SignalReturned,
            Err(e) => SyscallOutcome::Continue(e),
        },

        // setpriority(140) / getpriority(141)
        140 => SyscallOutcome::Continue(0),
        141 => SyscallOutcome::Continue(20),

        // setpgid(154) / getpgid(155) / getsid(156) / setsid(157)
        154 => {
            let req_pid = a[0] as i32;
            let req_pgid = a[1] as i32;
            let target_pid = if req_pid == 0 { t.proc.pid } else { req_pid };
            let new_pgid = if req_pgid == 0 { target_pid } else { req_pgid };
            if target_pid == t.proc.pid {
                t.proc.pgid.store(new_pgid, Ordering::Relaxed);
            }
            let mut procs = t.proc.kernel.procs.lock().unwrap();
            if let Some(rec) = procs.get_mut(&target_pid) {
                rec.pgid = new_pgid;
                if let Some(p) = rec.live_proc.as_ref().and_then(|w| w.upgrade()) {
                    p.pgid.store(new_pgid, Ordering::Relaxed);
                }
                SyscallOutcome::Continue(0)
            } else if target_pid == t.proc.pid {
                SyscallOutcome::Continue(0)
            } else {
                SyscallOutcome::Continue(-3)
            }
        }
        155 | 156 => SyscallOutcome::Continue(t.proc.pgid.load(Ordering::Relaxed) as i64),
        157 => {
            t.proc.pgid.store(t.proc.pid, Ordering::Relaxed);
            SyscallOutcome::Continue(t.proc.pid as i64)
        }

        // getgroups(158) / setgroups(159)
        158 => {
            let (size, list) = (a[0] as i32, a[1]);
            if size == 0 {
                SyscallOutcome::Continue(1)
            } else if size < 0 {
                SyscallOutcome::Continue(-22)
            } else {
                if list != 0 {
                    let _ = t.cpu.write_u32(list, 0);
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
            match t.cpu.write(a[0], &uts) {
                Ok(()) => SyscallOutcome::Continue(0),
                Err(_) => SyscallOutcome::Continue(-14),
            }
        }

        // getrlimit(resource, rlim) / setrlimit(resource, rlim)
        163 => {
            let (resource, rlim) = (a[0] as u32, a[1]);
            if rlim == 0 {
                return SyscallOutcome::Continue(-14);
            }
            let (cur, max) = rlimit_pair(resource);
            if t.cpu.write_u64(rlim, cur).is_err() || t.cpu.write_u64(rlim + 8, max).is_err() {
                return SyscallOutcome::Continue(-14);
            }
            SyscallOutcome::Continue(0)
        }
        164 => SyscallOutcome::Continue(0),

        // getrusage
        165 => {
            let _ = t.cpu.write(a[1], &[0u8; 144]);
            SyscallOutcome::Continue(0)
        }

        // umask
        166 => {
            let old = t.proc.umask.swap(a[0] as u32 & 0o777, Ordering::Relaxed);
            SyscallOutcome::Continue(old as i64)
        }

        // prctl
        167 => {
            let opt = a[0];
            if opt == super::snapshot::PRCTL_WK_SNAPSHOT {
                return super::snapshot::handle_prctl(t, resume_pc);
            }
            if opt == 55 || opt == 56 {
                // PR_SET_TAGGED_ADDR_CTRL / PR_GET_TAGGED_ADDR_CTRL -> EINVAL
                return SyscallOutcome::Continue(-22);
            }
            if opt == 0x5356_4d41 && a[1] == 0 {
                // PR_SET_VMA / PR_SET_VMA_ANON_NAME
                let start = page_down(a[2]);
                let end = page_up(a[2].saturating_add(a[3]));
                let name = if a[4] == 0 {
                    None
                } else {
                    t.cpu.read_string(a[4]).ok()
                };
                if end > start {
                    t.proc
                        .vm
                        .lock()
                        .unwrap()
                        .vmas
                        .set_anon_name(start, end, name.as_deref());
                    t.proc.refresh_proc_snapshots();
                }
                return SyscallOutcome::Continue(0);
            }
            if opt == 15 {
                if let Ok(name) = t.cpu.read_string(a[1]) {
                    let short: String = name.chars().take(15).collect();
                    *t.proc.comm.lock().unwrap() = short.clone();
                    if t.tid == t.proc.pid {
                        if let Some(rec) = t.proc.kernel.procs.lock().unwrap().get_mut(&t.proc.pid) {
                            rec.comm = short;
                        }
                    }
                }
            } else if opt == 16 {
                let comm = t.proc.comm.lock().unwrap().clone();
                let mut buf = [0u8; 16];
                let b = comm.as_bytes();
                let n = b.len().min(15);
                buf[..n].copy_from_slice(&b[..n]);
                let _ = t.cpu.write(a[1], &buf);
            }
            SyscallOutcome::Continue(0)
        }

        // getcpu(cpu, node, unused)
        168 => {
            if a[0] != 0 {
                let _ = t.cpu.write_u32(a[0], 0);
            }
            if a[1] != 0 {
                let _ = t.cpu.write_u32(a[1], 0);
            }
            SyscallOutcome::Continue(0)
        }

        // gettimeofday(tv, tz)
        169 => {
            if a[0] != 0 {
                let d = SystemTime::now()
                    .duration_since(UNIX_EPOCH)
                    .unwrap_or_default();
                let _ = t.cpu.write_u64(a[0], d.as_secs());
                let _ = t.cpu.write_u64(a[0] + 8, d.subsec_micros() as u64);
            }
            if a[1] != 0 {
                let _ = t.cpu.write_u32(a[1], 0);
                let _ = t.cpu.write_u32(a[1] + 4, 0);
            }
            SyscallOutcome::Continue(0)
        }

        // getpid(172) / getppid(173) / getuid..getegid(174..177) / gettid(178)
        172 => SyscallOutcome::Continue(t.proc.pid as i64),
        173 => SyscallOutcome::Continue(t.proc.ppid as i64),
        // getuid / geteuid / getgid / getegid
        174 => SyscallOutcome::Continue(t.proc.cred.lock().unwrap().uid[0] as i64),
        175 => SyscallOutcome::Continue(t.proc.cred.lock().unwrap().uid[1] as i64),
        176 => SyscallOutcome::Continue(t.proc.cred.lock().unwrap().gid[0] as i64),
        177 => SyscallOutcome::Continue(t.proc.cred.lock().unwrap().gid[1] as i64),
        // setregid(143) setgid(144) setreuid(145) setuid(146) setresuid(147) setresgid(149)
        143..=147 | 149 => {
            let mut c = t.proc.cred.lock().unwrap();
            let is_uid = matches!(nr, 145 | 146 | 147);
            let privileged = c.uid[1] == 0;
            let cur = if is_uid { c.uid } else { c.gid };
            let arg = |v: u64| if v as u32 == u32::MAX { None } else { Some(v as u32) };
            let (r, e, s) = match nr {
                144 | 146 => {
                    let v = a[0] as u32;
                    if privileged { (Some(v), Some(v), Some(v)) } else { (None, Some(v), None) }
                }
                143 | 145 => (arg(a[0]), arg(a[1]), None),
                _ => (arg(a[0]), arg(a[1]), arg(a[2])),
            };
            if !privileged {
                for v in [r, e, s].into_iter().flatten() {
                    if !cur.contains(&v) {
                        return SyscallOutcome::Continue(-1); // EPERM
                    }
                }
            }
            let mut new = cur;
            if let Some(v) = r { new[0] = v; }
            if let Some(v) = e { new[1] = v; }
            if let Some(v) = s { new[2] = v; }
            if is_uid { c.uid = new; } else { c.gid = new; }
            SyscallOutcome::Continue(0)
        }
        // getresuid(148) / getresgid(150)
        148 | 150 => {
            let c = *t.proc.cred.lock().unwrap();
            let v = if nr == 148 { c.uid } else { c.gid };
            for (i, x) in v.iter().enumerate() {
                if t.cpu.write_u32(a[i], *x).is_err() {
                    return SyscallOutcome::Continue(-14);
                }
            }
            SyscallOutcome::Continue(0)
        }
        // setfsuid / setfsgid: report the effective id
        151 => SyscallOutcome::Continue(t.proc.cred.lock().unwrap().uid[1] as i64),
        152 => SyscallOutcome::Continue(t.proc.cred.lock().unwrap().gid[1] as i64),
        178 => SyscallOutcome::Continue(t.tid as i64),

        // sysinfo
        179 => {
            let mut info = [0u8; 112];
            let up = t.proc.kernel.boot_time.elapsed().as_secs();
            info[0..8].copy_from_slice(&up.to_le_bytes());
            let totalram: u64 = 8 * 1024 * 1024 * 1024;
            let freeram: u64 = 6 * 1024 * 1024 * 1024;
            info[32..40].copy_from_slice(&totalram.to_le_bytes());
            info[40..48].copy_from_slice(&freeram.to_le_bytes());
            let procs = t.proc.kernel.procs.lock().unwrap().len() as u16;
            info[80..82].copy_from_slice(&procs.to_le_bytes());
            info[104..108].copy_from_slice(&1u32.to_le_bytes());
            let _ = t.cpu.write(a[0], &info);
            SyscallOutcome::Continue(0)
        }

        // socket(domain, type, protocol)
        198 => {
            if let Some(out) = super::inet::create(t, a[0], a[1], a[2]) {
                return out;
            }
            let (domain, sock_type) = (a[0] as i32, a[1] as u32);
            if domain == 1 {
                let cloexec = (sock_type & 0o2000000) != 0;
                let fd = t.proc.fds.lock().unwrap().alloc(
                    0,
                    FdEntry::new(
                        OpenFd::UnixSocket {
                            connected_logd: false,
                            trace: t.proc.kernel.trace,
                        },
                        cloexec,
                    ),
                );
                t.proc.refresh_proc_snapshots();
                SyscallOutcome::Continue(fd as i64)
            } else {
                SyscallOutcome::Continue(-97) // EAFNOSUPPORT
            }
        }
        // socketpair(domain, type, protocol, sv[2]): AF_UNIX only.
        199 => {
            let (domain, ty, sv) = (a[0] as i32, a[1] as u32, a[3]);
            if domain != 1 {
                return SyscallOutcome::Continue(-97); // EAFNOSUPPORT
            }
            let base = ty & 0xf;
            if !matches!(base, 1 | 2 | 5) {
                return SyscallOutcome::Continue(-94); // ESOCKTNOSUPPORT
            }
            let cloexec = (ty & 0o2000000) != 0;
            let nonblock = (ty & O_NONBLOCK) != 0;
            let (e0, e1) = SockPairState::new_pair(base == 1);
            let (fd0, fd1) = {
                let mut fds = t.proc.fds.lock().unwrap();
                let fd0 = fds.alloc(0, FdEntry::new(OpenFd::SockPair(e0, nonblock), cloexec));
                let fd1 = fds.alloc(0, FdEntry::new(OpenFd::SockPair(e1, nonblock), cloexec));
                (fd0, fd1)
            };
            let mut out = [0u8; 8];
            out[..4].copy_from_slice(&fd0.to_le_bytes());
            out[4..].copy_from_slice(&fd1.to_le_bytes());
            if t.cpu.write(sv, &out).is_err() {
                let mut fds = t.proc.fds.lock().unwrap();
                fds.remove(fd0);
                fds.remove(fd1);
                return SyscallOutcome::Continue(-14);
            }
            t.proc.refresh_proc_snapshots();
            SyscallOutcome::Continue(0)
        }
        // sendto(fd, buf, len, flags, addr, addrlen) / sendmsg(fd, msg, flags)
        206 | 211 => {
            let fd = a[0] as i32;
            let Some(e) = t.proc.fds.lock().unwrap().get(fd).cloned() else {
                return SyscallOutcome::Continue(-9);
            };
            let Some((end, nb)) = sock_end(&e) else {
                // Not a socketpair (e.g. the logd socket): plain write semantics.
                if nr == 206 {
                    let Ok(data) = t.cpu.read_vec(a[1], (a[2] as usize).min(1 << 20)) else {
                        return SyscallOutcome::Continue(-14);
                    };
                    return match e.fd.lock().unwrap().write(&data) {
                        Ok(n) => SyscallOutcome::Continue(n as i64),
                        Err(err) => SyscallOutcome::Continue(err),
                    };
                }
                return SyscallOutcome::Continue(-88); // ENOTSOCK
            };
            let (data, flags) = if nr == 206 {
                let Ok(d) = t.cpu.read_vec(a[1], (a[2] as usize).min(4 << 20)) else {
                    return SyscallOutcome::Continue(-14);
                };
                (d, a[3] as u32)
            } else {
                let Ok(hdr) = t.cpu.read_vec(a[1], 56) else {
                    return SyscallOutcome::Continue(-14);
                };
                let iov = u64::from_le_bytes(hdr[16..24].try_into().unwrap());
                let iovlen = u64::from_le_bytes(hdr[24..32].try_into().unwrap()).min(1024);
                let controllen = u64::from_le_bytes(hdr[40..48].try_into().unwrap());
                if controllen != 0 {
                    trace_log(t, format!("sendmsg({fd}) ignores {controllen} bytes of control data"));
                }
                let mut d = Vec::new();
                for i in 0..iovlen {
                    let Ok(v) = t.cpu.read_vec(iov + i * 16, 16) else {
                        return SyscallOutcome::Continue(-14);
                    };
                    let base = u64::from_le_bytes(v[..8].try_into().unwrap());
                    let len = u64::from_le_bytes(v[8..].try_into().unwrap()) as usize;
                    if len == 0 {
                        continue;
                    }
                    let Ok(chunk) = t.cpu.read_vec(base, len.min(4 << 20)) else {
                        return SyscallOutcome::Continue(-14);
                    };
                    d.extend_from_slice(&chunk);
                }
                (d, a[2] as u32)
            };
            let nonblock = nb || (flags & 0x40) != 0; // MSG_DONTWAIT
            let check = t.make_interrupt_check();
            match t.unlocked(|| end.send(nonblock, &data, &check)) {
                Ok(n) => SyscallOutcome::Continue(n as i64),
                Err(err) => SyscallOutcome::Continue(err),
            }
        }
        // recvfrom(fd, buf, len, flags, addr, addrlen) / recvmsg(fd, msg, flags)
        207 | 212 => {
            let fd = a[0] as i32;
            let Some(e) = t.proc.fds.lock().unwrap().get(fd).cloned() else {
                return SyscallOutcome::Continue(-9);
            };
            let Some((end, nb)) = sock_end(&e) else {
                return SyscallOutcome::Continue(-11); // EAGAIN: other sockets never get data
            };
            // Destination: one buffer, or the iovec list of a msghdr.
            let (segs, flags): (Vec<(u64, usize)>, u32) = if nr == 207 {
                (vec![(a[1], a[2] as usize)], a[3] as u32)
            } else {
                let Ok(hdr) = t.cpu.read_vec(a[1], 56) else {
                    return SyscallOutcome::Continue(-14);
                };
                let iov = u64::from_le_bytes(hdr[16..24].try_into().unwrap());
                let iovlen = u64::from_le_bytes(hdr[24..32].try_into().unwrap()).min(1024);
                let mut v = Vec::new();
                for i in 0..iovlen {
                    let Ok(raw) = t.cpu.read_vec(iov + i * 16, 16) else {
                        return SyscallOutcome::Continue(-14);
                    };
                    v.push((
                        u64::from_le_bytes(raw[..8].try_into().unwrap()),
                        u64::from_le_bytes(raw[8..].try_into().unwrap()) as usize,
                    ));
                }
                (v, a[2] as u32)
            };
            let total: usize = segs.iter().map(|s| s.1).sum::<usize>().min(4 << 20);
            let mut buf = vec![0u8; total];
            let nonblock = nb || (flags & 0x40) != 0; // MSG_DONTWAIT
            let peek = (flags & 0x2) != 0; // MSG_PEEK
            let check = t.make_interrupt_check();
            let n = match t.unlocked(|| end.recv(nonblock, peek, &mut buf, &check)) {
                Ok(n) => n,
                Err(err) => return SyscallOutcome::Continue(err),
            };
            let mut off = 0usize;
            for (base, len) in segs {
                if off >= n {
                    break;
                }
                let k = len.min(n - off);
                if t.cpu.write(base, &buf[off..off + k]).is_err() {
                    return SyscallOutcome::Continue(-14);
                }
                off += k;
            }
            if nr == 212 {
                // No address, no control data, no flags.
                let _ = t.cpu.write(a[1] + 8, &0u32.to_le_bytes());
                let _ = t.cpu.write(a[1] + 40, &0u64.to_le_bytes());
                let _ = t.cpu.write(a[1] + 48, &0u32.to_le_bytes());
            } else if a[5] != 0 {
                let _ = t.cpu.write(a[5], &0u32.to_le_bytes());
            }
            SyscallOutcome::Continue(n as i64)
        }
        // setsockopt: accepted and ignored (buffer sizes etc.)
        208 => SyscallOutcome::Continue(0),
        // getsockopt(fd, level, name, val, len)
        209 => {
            let (fd, level, name, val, lenp) = (a[0] as i32, a[1] as i32, a[2] as i32, a[3], a[4]);
            let Some(e) = t.proc.fds.lock().unwrap().get(fd).cloned() else {
                return SyscallOutcome::Continue(-9);
            };
            let v: i32 = match (level, name) {
                (1, 3) => match &*e.fd.lock().unwrap() {
                    // SO_TYPE
                    OpenFd::SockPair(end, _) => {
                        if end.st.inner.lock().unwrap().stream { 1 } else { 5 }
                    }
                    _ => 2,
                },
                (1, 4) => 0,               // SO_ERROR
                (1, 7) | (1, 8) => 212992, // SO_SNDBUF / SO_RCVBUF
                _ => 0,
            };
            if t.cpu.write(val, &v.to_le_bytes()).is_err() || t.cpu.write(lenp, &4u32.to_le_bytes()).is_err() {
                return SyscallOutcome::Continue(-14);
            }
            SyscallOutcome::Continue(0)
        }
        // shutdown: accepted (peers notice close instead)
        210 => SyscallOutcome::Continue(0),
        // connect(fd, sockaddr, addrlen)
        203 => {
            let (fd, addr_ptr, addrlen) = (a[0] as i32, a[1], (a[2] as usize).min(256));
            let Some(e) = t.proc.fds.lock().unwrap().get(fd).cloned() else {
                return SyscallOutcome::Continue(-9);
            };
            if addrlen < 2 {
                return SyscallOutcome::Continue(-22);
            }
            let Ok(raw) = t.cpu.read_vec(addr_ptr, addrlen) else {
                return SyscallOutcome::Continue(-14);
            };
            let family = u16::from_le_bytes([raw[0], raw[1]]);
            if family == 1 && raw.len() > 2 {
                let sun = &raw[2..];
                let end = sun.iter().position(|&b| b == 0).unwrap_or(sun.len());
                let path = String::from_utf8_lossy(&sun[..end]).into_owned();
                trace_log(t, format!("connect({fd}, {path:?})"));
                if path == "/dev/socket/logdw" || path.ends_with("/logdw") {
                    if let OpenFd::UnixSocket { connected_logd, .. } = &mut *e.fd.lock().unwrap() {
                        *connected_logd = true;
                        return SyscallOutcome::Continue(0);
                    }
                }
            }
            SyscallOutcome::Continue(-2) // ENOENT
        }

        // brk(addr)
        214 => {
            let req = a[0];
            let mut vm = t.proc.vm.lock().unwrap();
            if req == 0 || req < vm.brk_base || req > BRK_MAX_ADDR {
                return SyscallOutcome::Continue(vm.brk_cur as i64);
            }
            let old_page = page_up(vm.brk_cur);
            let new_page = page_up(req);
            if new_page > old_page {
                if vm
                    .map_range_allow_overlap(old_page, new_page - old_page, 3, "[heap]")
                    .is_err()
                {
                    return SyscallOutcome::Continue(vm.brk_cur as i64);
                }
            } else if new_page < old_page {
                let _ = vm.unmap_range(new_page, old_page - new_page);
            }
            vm.brk_cur = req;
            let cur = vm.brk_cur;
            drop(vm);
            t.proc.refresh_proc_snapshots();
            SyscallOutcome::Continue(cur as i64)
        }

        // msync(addr, len, flags): shared file mappings are copies, written back here.
        227 => {
            let (addr, len) = (a[0], page_up(a[1]));
            if (addr & 0xfff) != 0 {
                return SyscallOutcome::Continue(-22);
            }
            t.proc.vm.lock().unwrap().writeback(addr, addr.saturating_add(len));
            SyscallOutcome::Continue(0)
        }

        // munmap(addr, len)
        215 => {
            let (addr, len) = (a[0], page_up(a[1]));
            if (addr & 0xfff) != 0 || len == 0 {
                return SyscallOutcome::Continue(-22);
            }
            let res = {
                let mut vm = t.proc.vm.lock().unwrap();
                vm.drop_writeback(addr, addr + len);
                vm.unmap_range(addr, len)
            };
            match res {
                Ok(()) => {
                    t.proc.refresh_proc_snapshots();
                    SyscallOutcome::Continue(0)
                }
                Err(_) => SyscallOutcome::Continue(-22),
            }
        }

        // mremap(old_addr, old_size, new_size, flags, new_addr)
        216 => {
            const MREMAP_MAYMOVE: u64 = 1;
            const MREMAP_FIXED: u64 = 2;
            const MREMAP_DONTUNMAP: u64 = 4;

            let (old_addr, old_size, new_size, flags, req_new_addr) =
                (a[0], page_up(a[1]), page_up(a[2]), a[3], a[4]);
            if (old_addr & 0xfff) != 0 || new_size == 0 {
                return SyscallOutcome::Continue(-22);
            }
            let mut vm = t.proc.vm.lock().unwrap();
            let orig_prot = vm
                .vmas
                .list
                .iter()
                .find(|v| v.start <= old_addr && v.end > old_addr)
                .map(|v| v.prot)
                .unwrap_or(3);

            if (flags & MREMAP_FIXED) != 0 {
                if (flags & MREMAP_MAYMOVE) == 0 || (req_new_addr & 0xfff) != 0 {
                    return SyscallOutcome::Continue(-22);
                }
                let copy_len = old_size.min(new_size);
                let saved = if copy_len > 0 {
                    match vm.space.read_vec(old_addr, copy_len as usize) {
                        Ok(b) => Some(b),
                        Err(_) => return SyscallOutcome::Continue(-14),
                    }
                } else {
                    None
                };
                vm.drop_writeback(req_new_addr, req_new_addr + new_size);
                if new_size < old_size {
                    vm.drop_writeback(old_addr + new_size, old_addr + old_size);
                }
                if vm
                    .map_range_allow_overlap(req_new_addr, new_size, 7, "[mremap]")
                    .is_err()
                {
                    return SyscallOutcome::Continue(-12);
                }
                if let Some(bytes) = saved {
                    let _ = vm.space.write(req_new_addr, &bytes);
                }
                if new_size > copy_len {
                    let tail_len = new_size - copy_len;
                    let zeros = vec![0u8; (tail_len as usize).min(64 * 1024)];
                    let mut p = 0u64;
                    while p < tail_len {
                        let c = (tail_len - p).min(zeros.len() as u64) as usize;
                        let _ = vm.space.write(req_new_addr + copy_len + p, &zeros[..c]);
                        p += c as u64;
                    }
                }
                vm.move_writeback(old_addr, old_size, req_new_addr, new_size);
                let _ = vm.protect_range(req_new_addr, new_size, orig_prot);
                if (flags & MREMAP_DONTUNMAP) == 0 && old_size > 0 {
                    let old_end = old_addr.saturating_add(old_size);
                    let new_end = req_new_addr.saturating_add(new_size);
                    if old_end <= req_new_addr || old_addr >= new_end {
                        let _ = vm.unmap_range(old_addr, old_size);
                    } else {
                        if old_addr < req_new_addr {
                            let _ = vm.unmap_range(old_addr, req_new_addr - old_addr);
                        }
                        if old_end > new_end {
                            let _ = vm.unmap_range(new_end, old_end - new_end);
                        }
                    }
                }
                drop(vm);
                t.proc.refresh_proc_snapshots();
                return SyscallOutcome::Continue(req_new_addr as i64);
            }

            if new_size <= old_size {
                if new_size < old_size {
                    vm.drop_writeback(old_addr + new_size, old_addr + old_size);
                    let _ = vm.unmap_range(old_addr + new_size, old_size - new_size);
                }
                drop(vm);
                t.proc.refresh_proc_snapshots();
                return SyscallOutcome::Continue(old_addr as i64);
            }

            let can_grow_in_place =
                !vm.vmas
                    .is_any_mapped(old_addr + old_size, old_addr + new_size);
            if can_grow_in_place {
                if vm
                    .map_range_allow_overlap(old_addr + old_size, new_size - old_size, 7, "[mremap]")
                    .is_err()
                {
                    return SyscallOutcome::Continue(-12);
                }
                let zeros = vec![0u8; ((new_size - old_size) as usize).min(64 * 1024)];
                let mut p = 0u64;
                while p < new_size - old_size {
                    let c = (new_size - old_size - p).min(zeros.len() as u64) as usize;
                    let _ = vm.space.write(old_addr + old_size + p, &zeros[..c]);
                    p += c as u64;
                }
                vm.move_writeback(old_addr, old_size, old_addr, new_size);
                let _ = vm.protect_range(old_addr + old_size, new_size - old_size, orig_prot);
                drop(vm);
                t.proc.refresh_proc_snapshots();
                return SyscallOutcome::Continue(old_addr as i64);
            }

            if (flags & MREMAP_MAYMOVE) == 0 {
                return SyscallOutcome::Continue(-12);
            }
            let Some(new_addr) = vm.vmas.find_free(new_size, MMAP_MIN_ADDR, MMAP_MAX_ADDR) else {
                return SyscallOutcome::Continue(-12);
            };
            if vm
                .map_range_allow_overlap(new_addr, new_size, 7, "[mremap]")
                .is_err()
            {
                return SyscallOutcome::Continue(-12);
            }
            if let Ok(bytes) = vm.space.read_vec(old_addr, old_size as usize) {
                let _ = vm.space.write(new_addr, &bytes);
            }
            vm.move_writeback(old_addr, old_size, new_addr, new_size);
            let _ = vm.protect_range(new_addr, new_size, orig_prot);
            if (flags & MREMAP_DONTUNMAP) == 0 {
                let _ = vm.unmap_range(old_addr, old_size);
            }
            drop(vm);
            t.proc.refresh_proc_snapshots();
            SyscallOutcome::Continue(new_addr as i64)
        }

        // clone(flags, stack, ptid, tls, ctid)
        220 => {
            let (flags, stack, ptid, tls, ctid) = (a[0], a[1], a[2], a[3], a[4]);
            const CLONE_VM: u64 = 0x0000_0100;
            const CLONE_THREAD: u64 = 0x0001_0000;
            if (flags & CLONE_THREAD) != 0 && (flags & CLONE_VM) != 0 {
                match t.spawn_thread(flags, stack, tls, ptid, ctid, resume_pc) {
                    Ok(tid) => {
                        trace_log(t, format!("clone(CLONE_THREAD, flags={flags:#x}) -> tid {tid}"));
                        SyscallOutcome::Continue(tid as i64)
                    }
                    Err(e) => SyscallOutcome::Continue(e),
                }
            } else {
                match t.fork_child(flags, stack, tls, ptid, ctid, resume_pc) {
                    Ok(child_pid) => {
                        trace_log(t, format!("clone(fork, flags={flags:#x}) -> pid {child_pid}"));
                        SyscallOutcome::Continue(child_pid as i64)
                    }
                    Err(e) => SyscallOutcome::Continue(e),
                }
            }
        }

        // execve(filename, argv, envp)
        221 => {
            let Ok(path) = t.cpu.read_string(a[0]) else {
                return SyscallOutcome::Continue(-14);
            };
            let Ok(argv) = read_str_array(&t.cpu, a[1], 4096) else {
                return SyscallOutcome::Continue(-14);
            };
            let Ok(env) = read_str_array(&t.cpu, a[2], 4096) else {
                return SyscallOutcome::Continue(-14);
            };
            trace_log(t, format!("execve({path:?}, {argv:?})"));
            if path == "/dev/wkzygote" {
                // Mode 2: become a copy of the zygote snapshot; argv[1..] is what the
                // restored process reads from /dev/wkargs.
                let Some(snap) = t.proc.kernel.zygote_snap.lock().unwrap().clone() else {
                    return SyscallOutcome::Continue(-2);
                };
                if t.proc.live_threads.load(Ordering::Acquire) > 1 {
                    return SyscallOutcome::Continue(-16); // EBUSY: only from a single thread
                }
                t.proc
                    .kernel
                    .restore_args
                    .lock()
                    .unwrap()
                    .insert(t.proc.pid, argv.into_iter().skip(1).collect());
                return match super::snapshot::exec_restore(t, &snap) {
                    Ok(()) => {
                        // Like a set-uid-root zygote: the new process decides its own uid.
                        *t.proc.cred.lock().unwrap() = Default::default();
                        SyscallOutcome::Execed
                    }
                    Err(e) => {
                        eprintln!("[wkernel] /dev/wkzygote restore failed: {e}");
                        SyscallOutcome::Continue(-8) // ENOEXEC
                    }
                };
            }
            match t.exec_program(path, argv, env) {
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
            // Phase 1: pick the destination range. Only VMA bookkeeping, no locks
            // beyond `vm` are taken here.
            let addr = {
                let vm = t.proc.vm.lock().unwrap();
                if fixed_noreplace && vm.vmas.is_any_mapped(req_addr, req_addr + len) {
                    return SyscallOutcome::Continue(-17);
                }
                if fixed || fixed_noreplace {
                    req_addr
                } else if req_addr != 0
                    && (req_addr & 0xfff) == 0
                    && req_addr >= 0x10000
                    // A hint past the guest space (Hermes asks for ~1.5 TiB) is only a hint:
                    // Linux then picks another address, it does not fail.
                    && req_addr.checked_add(len).is_some_and(|e| e <= MMAP_MAX_ADDR)
                    && !vm.vmas.is_any_mapped(req_addr, req_addr + len)
                {
                    req_addr
                } else {
                    let Some(a) = vm.vmas.find_free(len, MMAP_MIN_ADDR, MMAP_MAX_ADDR) else {
                        return SyscallOutcome::Continue(-12);
                    };
                    a
                }
            };

            let is_anon = (flags & MAP_ANONYMOUS) != 0;
            let is_shared = (flags & MAP_SHARED) != 0;
            if !is_anon {
                let Some(e) = t.proc.fds.lock().unwrap().get(fd).cloned() else {
                    return SyscallOutcome::Continue(-9);
                };
                let shm_info = {
                    let g = e.fd.lock().unwrap();
                    match &*g {
                        OpenFd::Memfd(m) if is_shared => {
                            let mut mg = m.lock().unwrap();
                            let need = match (off as usize).checked_add(len as usize) {
                                Some(n) => n,
                                None => return SyscallOutcome::Continue(-22),
                            };
                            if let Err(err) = mg.ensure_capacity(need) {
                                return SyscallOutcome::Continue(err);
                            }
                            let shm = mg.mapping.clone().unwrap();
                            let label = format!("/memfd:{}", mg.name);
                            Some((shm, label))
                        }
                        _ => None,
                    }
                };
                if let Some((shm, label)) = shm_info {
                    let res = {
                        let mut vm = t.proc.vm.lock().unwrap();
                        let r = vm.map_external_shm(addr, len, prot & 7, &label, shm, off);
                        if r.is_ok() {
                            vm.vmas.set_file_off(addr, addr + len, off);
                            vm.vmas.set_shared(addr, addr + len, true);
                        }
                        r
                    };
                    if res.is_err() {
                        return SyscallOutcome::Continue(-12);
                    }
                    t.proc.refresh_proc_snapshots();
                    return SyscallOutcome::Continue(addr as i64);
                }
            }

            let label = if is_anon {
                "[anon]".to_string()
            } else if let Some(e) = t.proc.fds.lock().unwrap().get(fd) {
                e.fd.lock().unwrap().guest_path().to_string()
            } else {
                return SyscallOutcome::Continue(-9);
            };

            if is_anon && (prot & 7) == 0 {
                let res = {
                    let mut vm = t.proc.vm.lock().unwrap();
                    vm.reserve_range(addr, len, &label)
                };
                if res.is_err() {
                    return SyscallOutcome::Continue(-12);
                }
                t.proc.refresh_proc_snapshots();
                return SyscallOutcome::Continue(addr as i64);
            }

            // Phase 2: gather the backing bytes without the `vm` lock held — file
            // reads and the fd table must never be nested inside it.
            enum Fill {
                Nothing,
                Zero,
                Bytes(Vec<u8>),
            }
            let mut wb_file: Option<fs::File> = None;
            let fill = if is_anon {
                Fill::Zero
            } else if let Some(e) = t.proc.fds.lock().unwrap().get(fd).cloned() {
                let mut g = e.fd.lock().unwrap();
                match &mut *g {
                    OpenFd::HostFile(h) => {
                        // Not only for PROT_WRITE: mprotect may add it later.
                        if is_shared && h.access == 2 {
                            wb_file = fs::OpenOptions::new().read(true).write(true).open(&h.host_path).ok();
                        }
                        let cur = h.file.stream_position().unwrap_or(0);
                        let _ = h.file.seek(SeekFrom::Start(off));
                        let mut buf = vec![0u8; len as usize];
                        let _ = h.file.read(&mut buf);
                        let _ = h.file.seek(SeekFrom::Start(cur));
                        Fill::Bytes(buf)
                    }
                    OpenFd::VirtualFile(v) => {
                        let start = (off as usize).min(v.data.len());
                        let avail = v.data.len() - start;
                        let mut buf = vec![0u8; len as usize];
                        let n = avail.min(buf.len());
                        buf[..n].copy_from_slice(&v.data[start..start + n]);
                        Fill::Bytes(buf)
                    }
                    OpenFd::Memfd(m) => {
                        let mut buf = vec![0u8; len as usize];
                        m.lock().unwrap().read_at(off as usize, &mut buf);
                        Fill::Bytes(buf)
                    }
                    OpenFd::Binder(b) => {
                        b.set_mmap(addr, len, t.cpu.space_handle());
                        Fill::Zero
                    }
                    _ => Fill::Nothing,
                }
            } else {
                Fill::Nothing
            };

            // Phase 3: map, populate and protect, then drop `vm` before refreshing
            // the /proc snapshots (the refresh takes the `vm` lock itself).
            {
                let mut vm = t.proc.vm.lock().unwrap();
                vm.drop_writeback(addr, addr + len);
                if vm.map_range_allow_overlap(addr, len, 7, &label).is_err() {
                    return SyscallOutcome::Continue(-12);
                }
                if let (Some(file), Fill::Bytes(data)) = (wb_file.take(), &fill) {
                    vm.file_wb.push(FileWriteback::new(addr, off, Arc::new(file), data));
                }
                if !is_anon {
                    vm.vmas.set_file_off(addr, addr + len, off);
                }
                if is_shared {
                    vm.vmas.set_shared(addr, addr + len, true);
                }
                match fill {
                    Fill::Nothing => {}
                    Fill::Zero => {
                        let zeros = vec![0u8; (len as usize).min(64 * 1024)];
                        let mut p = 0u64;
                        while p < len {
                            let c = (len - p).min(zeros.len() as u64) as usize;
                            let _ = vm.space.write(addr + p, &zeros[..c]);
                            p += c as u64;
                        }
                    }
                    Fill::Bytes(ref buf) => {
                        if vm.space.write(addr, buf).is_err() {
                            return SyscallOutcome::Continue(-14);
                        }
                    }
                }
                let _ = vm.protect_range(addr, len, prot & 7);
            }
            t.proc.refresh_proc_snapshots();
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
            let res = {
                let mut vm = t.proc.vm.lock().unwrap();
                vm.protect_range(addr, len, prot)
            };
            match res {
                Ok(()) => {
                    t.proc.refresh_proc_snapshots();
                    SyscallOutcome::Continue(0)
                }
                Err(_) => SyscallOutcome::Continue(-12),
            }
        }

        // mlock / munlock / mlockall / munlockall
        228..=231 => SyscallOutcome::Continue(0),

        // madvise
        233 => {
            let (addr, len, advice) = (page_down(a[0]), page_up(a[1]), a[2]);
            if advice == MADV_DONTNEED && len > 0 {
                let end = addr.saturating_add(len);
                let vm = t.proc.vm.lock().unwrap();
                let slices: Vec<(u64, u64, u32)> = vm
                    .vmas
                    .list
                    .iter()
                    .filter(|v| v.committed && v.prot != 0 && v.end > addr && v.start < end)
                    .map(|v| (v.start.max(addr), v.end.min(end), v.prot))
                    .collect();
                let zeros = vec![0u8; 64 * 1024];
                for (s, e, orig_prot) in slices {
                    let mut p = s;
                    while p < e {
                        let c = (e - p).min(zeros.len() as u64) as usize;
                        if vm.space.is_mapped(p, c as u64) {
                            let _ = vm.space.protect(p, c as u64, 7);
                            let _ = vm.space.write(p, &zeros[..c]);
                            let _ = vm.space.protect(p, c as u64, orig_prot);
                        }
                        p += c as u64;
                    }
                }
            }
            SyscallOutcome::Continue(0)
        }

        // rt_tgsigqueueinfo(tgid, tid, sig, uinfo)
        240 => {
            let (tgid, tid, sig) = (a[0] as i32, a[1] as i32, a[2] as i32);
            if tgid != t.proc.pid {
                return SyscallOutcome::Continue(-3);
            }
            report_fatal_fault(t, tid, sig);
            dispatch_thread_signal(t, tid, sig, resume_pc)
        }

        // wait4(pid, wstatus, options, rusage)
        260 => {
            let (target_pid, status_ptr, options) = (a[0] as i32, a[1], a[2] as u32);
            const WNOHANG: u32 = 1;
            let k = t.proc.kernel.clone();
            let my_pid = t.proc.pid;
            let my_pgid = t.proc.pgid.load(Ordering::Relaxed);

            let res = t.unlocked(|| {
                let mut procs = k.procs.lock().unwrap();
                loop {
                    let mut has_matching_child = false;
                    let mut reaped: Option<(i32, i32)> = None;
                    for (&pid, rec) in procs.iter() {
                        if rec.ppid != my_pid {
                            continue;
                        }
                        let matches = if target_pid == -1 {
                            true
                        } else if target_pid > 0 {
                            pid == target_pid
                        } else if target_pid == 0 {
                            rec.pgid == my_pgid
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
                        return Ok(Some((cpid, st)));
                    }
                    if !has_matching_child {
                        return Err(-10i64);
                    }
                    if (options & WNOHANG) != 0 {
                        return Ok(None);
                    }
                    procs = k.proc_cv.wait(procs).unwrap();
                }
            });

            match res {
                Ok(Some((cpid, st))) => {
                    if status_ptr != 0 {
                        let _ = t.cpu.write_u32(status_ptr, st as u32);
                    }
                    SyscallOutcome::Continue(cpid as i64)
                }
                Ok(None) => SyscallOutcome::Continue(0),
                Err(e) => SyscallOutcome::Continue(e),
            }
        }

        // prlimit64
        261 => {
            let (resource, old_lim) = (a[1] as u32, a[3]);
            if old_lim != 0 {
                let (cur, max) = rlimit_pair(resource);
                let _ = t.cpu.write_u64(old_lim, cur);
                let _ = t.cpu.write_u64(old_lim + 8, max);
            }
            SyscallOutcome::Continue(0)
        }

        // process_vm_readv(pid, local_iov, liovcnt, remote_iov, riovcnt, flags)
        270 => {
            let (pid, lvec, liovcnt, rvec, riovcnt) = (
                a[0] as i32,
                a[1],
                (a[2] as usize).min(1024),
                a[3],
                (a[4] as usize).min(1024),
            );
            if pid != t.proc.pid {
                return SyscallOutcome::Continue(-3); // ESRCH
            }
            const TBI_MASK: u64 = 0x00ff_ffff_ffff_ffff;
            let read_iovs = |addr: u64, cnt: usize| -> Result<Vec<(u64, usize)>, i64> {
                let mut out = Vec::with_capacity(cnt);
                for i in 0..cnt {
                    let b = t.cpu.read_vec((addr & TBI_MASK) + (i as u64) * 16, 16).map_err(|_| -14i64)?;
                    let base = u64::from_le_bytes(b[0..8].try_into().unwrap()) & TBI_MASK;
                    let len = u64::from_le_bytes(b[8..16].try_into().unwrap()) as usize;
                    out.push((base, len));
                }
                Ok(out)
            };
            let l_iovs = match read_iovs(lvec, liovcnt) {
                Ok(v) => v,
                Err(e) => return SyscallOutcome::Continue(e),
            };
            let r_iovs = match read_iovs(rvec, riovcnt) {
                Ok(v) => v,
                Err(e) => return SyscallOutcome::Continue(e),
            };
            let mut r_bytes = Vec::new();
            for (rbase, rlen) in r_iovs {
                if rlen == 0 {
                    continue;
                }
                let Ok(chunk) = t.cpu.read_vec(rbase, rlen.min(16 * 1024 * 1024)) else {
                    if r_bytes.is_empty() {
                        return SyscallOutcome::Continue(-14); // EFAULT
                    }
                    break;
                };
                r_bytes.extend_from_slice(&chunk);
            }
            let mut written = 0usize;
            for (lbase, llen) in l_iovs {
                if written >= r_bytes.len() {
                    break;
                }
                if llen == 0 {
                    continue;
                }
                let take = llen.min(r_bytes.len() - written);
                if t.cpu.write(lbase, &r_bytes[written..written + take]).is_err() {
                    return SyscallOutcome::Continue(if written > 0 { written as i64 } else { -14 });
                }
                written += take;
            }
            SyscallOutcome::Continue(written as i64)
        }

        // getrandom
        278 => {
            let (buf_addr, len) = (a[0], (a[1] as usize).min(4096));
            let mut tmp = vec![0u8; len];
            let _ = OpenFd::DevUrandom.read(&mut tmp);
            match t.cpu.write(buf_addr, &tmp) {
                Ok(()) => SyscallOutcome::Continue(len as i64),
                Err(_) => SyscallOutcome::Continue(-14),
            }
        }

        // memfd_create(name, flags)
        279 => {
            let Ok(name) = t.cpu.read_string(a[0]) else {
                return SyscallOutcome::Continue(-14);
            };
            let flags = a[1] as u32;
            let cloexec = (flags & 1) != 0; // MFD_CLOEXEC
            let fd = t.proc.fds.lock().unwrap().alloc(
                0,
                FdEntry::new(
                    OpenFd::Memfd(Arc::new(Mutex::new(MemfdState::new(name, false)))),
                    cloexec,
                ),
            );
            t.proc.refresh_proc_snapshots();
            SyscallOutcome::Continue(fd as i64)
        }

        // membarrier
        283 => SyscallOutcome::Continue(0),

        // copy_file_range -> EXDEV
        285 => SyscallOutcome::Continue(-18),

        // statx
        291 => {
            let dirfd = a[0] as i32;
            let Ok(raw) = t.cpu.read_string(a[1]) else {
                return SyscallOutcome::Continue(-14);
            };
            let (flags, _mask, buf) = (a[2] as u32, a[3], a[4]);
            if (flags & AT_EMPTY_PATH) != 0 && raw.is_empty() {
                let Some(e) = t.proc.fds.lock().unwrap().get(dirfd).cloned() else {
                    return SyscallOutcome::Continue(-9);
                };
                let (mode, size, ino, nlink, msec, mnsec) = stat_open_fd(&e);
                let (uid, gid) = path_uid_gid(e.fd.lock().unwrap().guest_path());
                return match write_statx_buf(&mut t.cpu, buf, mode, size, ino, nlink, msec, mnsec as u32, uid, gid) {
                    Ok(()) => SyscallOutcome::Continue(0),
                    Err(err) => SyscallOutcome::Continue(err),
                };
            }
            let Ok(base) = dirfd_base(t, dirfd) else {
                return SyscallOutcome::Continue(-9);
            };
            let follow = (flags & AT_SYMLINK_NOFOLLOW) == 0;
            let resolved = match t.proc.kernel.vfs.resolve(&base, &raw, follow) {
                Ok(r) => r,
                Err(e) => return SyscallOutcome::Continue(e),
            };
            let (mode, size, ino, nlink, msec, mnsec) = match stat_resolved(t, &resolved) {
                Ok(v) => v,
                Err(e) => return SyscallOutcome::Continue(e),
            };
            let (uid, gid) = resolved_uid_gid(&resolved);
            match write_statx_buf(&mut t.cpu, buf, mode, size, ino, nlink, msec, mnsec as u32, uid, gid) {
                Ok(()) => SyscallOutcome::Continue(0),
                Err(err) => SyscallOutcome::Continue(err),
            }
        }

        // rseq / clone3 -> ENOSYS
        293 | 435 => SyscallOutcome::Continue(-38),

        other => {
            if t.proc.kernel.trace && t.unimpl_warned.insert(other) {
                eprintln!("[wkernel pid={} tid={}] unimplemented syscall {other}", t.proc.pid, t.tid);
            }
            SyscallOutcome::Continue(-38)
        }
    }
}

fn dispatch_thread_signal(
    t: &mut GuestThread,
    target_tid: i32,
    sig: i32,
    resume_pc: u64,
) -> SyscallOutcome {
    let tctrl = {
        let map = t.proc.threads.lock().unwrap();
        map.get(&target_tid).cloned()
    };
    let Some(tctrl) = tctrl else {
        return SyscallOutcome::Continue(-3); // ESRCH
    };
    if sig == 0 {
        return SyscallOutcome::Continue(0);
    }
    if !(1..=64).contains(&sig) {
        return SyscallOutcome::Continue(-22);
    }
    if sig == 6 && t.proc.kernel.trace {
        eprintln!(
            "[wkernel pid={} tid={}] SIGABRT at pc={:#x} x30={:#x} sp={:#x} x29={:#x}",
            t.proc.pid,
            t.tid,
            resume_pc,
            t.cpu.x(30),
            t.cpu.sp(),
            t.cpu.x(29)
        );
        let mut fp = t.cpu.x(29);
        for depth in 0..10 {
            if fp == 0 || (fp & 7) != 0 {
                break;
            }
            let Ok(next_fp) = t.cpu.read_u64(fp) else { break };
            let Ok(lr) = t.cpu.read_u64(fp + 8) else { break };
            eprintln!("  bt[{depth}] lr={lr:#x} fp={next_fp:#x}");
            if next_fp <= fp {
                break;
            }
            fp = next_fp;
        }
        let maps = t.proc.maps_snapshot.lock().unwrap().clone();
        for line in maps.lines() {
            if line.contains(".so") || line.contains("dalvikvm") {
                eprintln!("  map: {line}");
            }
        }
    }
    if target_tid == t.tid {
        t.cpu.set_x(0, 0);
        t.cpu.set_pc(resume_pc);
        if t.deliver_signal(sig, -6, 0) {
            return SyscallOutcome::SignalReturned;
        }
        if matches!(sig, 2 | 3 | 4 | 6 | 7 | 8 | 9 | 11 | 15) {
            return SyscallOutcome::ExitGroup(128 + sig);
        }
        return SyscallOutcome::Continue(0);
    }
    // Other core's thread: queue the signal and preempt it out of the JIT while
    // its `ThreadControl` is still locked, so it cannot observe the queue empty.
    {
        let mut g = tctrl.lock().unwrap();
        g.pending_signals.push_back(sig);
        if let Some(w) = g.active_waiter.as_ref() {
            w.wake();
        }
        if let Some(p) = g.preempter.as_ref() {
            p();
        }
    }
    t.proc.kernel.fb.wake_all();
    SyscallOutcome::Continue(0)
}

fn sleep_interruptible(t: &mut GuestThread, req: u64, rem: u64) -> SyscallOutcome {
    if req == 0 {
        return SyscallOutcome::Continue(0);
    }
    let (sec, nsec) = (t.cpu.read_u64(req).unwrap_or(0), t.cpu.read_u64(req + 8).unwrap_or(0));
    let dur = Duration::new(sec, (nsec as u32).min(999_999_999));
    if dur.is_zero() {
        return SyscallOutcome::Continue(0);
    }
    let dl = Instant::now() + dur;
    let check = t.make_interrupt_check();
    let interrupted = t.unlocked(|| {
        loop {
            if check() {
                return true;
            }
            let now = Instant::now();
            if now >= dl {
                return false;
            }
            std::thread::sleep((dl - now).min(Duration::from_millis(20)));
        }
    });
    if interrupted {
        if rem != 0 {
            let left = dl.saturating_duration_since(Instant::now());
            let _ = t.cpu.write_u64(rem, left.as_secs());
            let _ = t.cpu.write_u64(rem + 8, left.subsec_nanos() as u64);
        }
        return SyscallOutcome::Continue(-4);
    }
    SyscallOutcome::Continue(0)
}

fn extract_binder_service_name(data: &[u8]) -> Option<String> {
    let mut best: Option<String> = None;
    let mut i = 0usize;
    while i + 4 <= data.len() {
        let len = i32::from_le_bytes(data[i..i + 4].try_into().unwrap());
        if (1..=255).contains(&len) {
            let ulen = len as usize;
            let end = i + 4 + ulen * 2 + 2;
            if end <= data.len() {
                let term = u16::from_le_bytes([data[end - 2], data[end - 1]]);
                if term == 0 {
                    let mut s = String::with_capacity(ulen);
                    let mut ok = true;
                    for j in 0..ulen {
                        let off = i + 4 + j * 2;
                        let ch = u16::from_le_bytes([data[off], data[off + 1]]);
                        if !(0x20..=0x7e).contains(&ch) {
                            ok = false;
                            break;
                        }
                        s.push(ch as u8 as char);
                    }
                    if ok && s != "android.os.IServiceManager" {
                        best = Some(s);
                    }
                }
            }
        }
        i += 4;
    }
    best
}

fn write_binder_mmap_bytes(t: &GuestThread, ptr: u64, bytes: &[u8]) -> bool {
    if bytes.is_empty() {
        return true;
    }
    // `space.write` lifts read-only protections for the duration of the copy, so
    // no VMA lock is needed here.
    let space = t.proc.vm.lock().unwrap().space.clone();
    space.write(ptr, bytes).is_ok()
}

/// Reply to a `servicemanager` `checkService()`/`getService()` call.
///
/// There is no real servicemanager behind `/dev/binder` yet, so every lookup is
/// answered with a handle to a stub proxy. Handing out `null` here makes clients
/// like `am` bail out with "Can't connect to activity manager" before they even
/// look at their own arguments; a non-null proxy lets them run until they
/// actually transact, which our binder fd then answers on a per-service basis
/// (see `handle_shell_command`).
fn build_svcmgr_reply(
    b: &BinderState,
    name: Option<&str>,
) -> (Vec<u8>, Vec<u8>, Option<u32>) {
    let handle = name.map(|n| b.service_handle(n));
    let mut data = Vec::with_capacity(32);
    data.extend_from_slice(&0i32.to_le_bytes()); // status OK
    let offsets = if let Some(h) = handle {
        // flat_binder_object (24 bytes): type=BINDER_TYPE_HANDLE, flags=0x17f, handle, cookie=0
        data.extend_from_slice(&BINDER_TYPE_HANDLE.to_le_bytes());
        data.extend_from_slice(&0x17fu32.to_le_bytes());
        data.extend_from_slice(&h.to_le_bytes());
        data.extend_from_slice(&0u32.to_le_bytes());
        data.extend_from_slice(&0u64.to_le_bytes());
        vec![4u64.to_le_bytes().to_vec()].concat()
    } else {
        // flat_binder_object (24 bytes): type=BINDER_TYPE_BINDER, binder=0, cookie=0, no offsets
        data.extend_from_slice(&BINDER_TYPE_BINDER.to_le_bytes());
        data.extend_from_slice(&0u32.to_le_bytes());
        data.extend_from_slice(&0u64.to_le_bytes());
        data.extend_from_slice(&0u64.to_le_bytes());
        Vec::new()
    };
    // `Parcel::readStrongBinder` reads the object's stability right after the flat
    // object and hands it to `Stability::set()`, which rejects anything outside
    // {3 = vendor, 12 = system, 63 = vintf}. Everything we hand out lives in the
    // system image, so report "system stability"; writing 0 makes libbinder log
    // "Can only set known stability, not 0" and leaves the proxy unusable.
    data.extend_from_slice(&12i32.to_le_bytes()); // stability = system
    (data, offsets, handle)
}

fn queue_binder_reply(
    t: &GuestThread,
    b: &BinderState,
    tid: i32,
    data: &[u8],
    offsets: &[u8],
) -> bool {
    let data_ptr = if data.is_empty() {
        b.alloc(0)
    } else {
        b.alloc(data.len() as u64)
    };
    let Some(data_ptr) = data_ptr else {
        return false;
    };
    let offsets_ptr = if offsets.is_empty() {
        0
    } else {
        match b.alloc(offsets.len() as u64) {
            Some(p) => p,
            None => return false,
        }
    };
    if !write_binder_mmap_bytes(t, data_ptr, data) || !write_binder_mmap_bytes(t, offsets_ptr, offsets)
    {
        return false;
    }
    let mut rec = [0u8; 4 + 64];
    rec[0..4].copy_from_slice(&BR_REPLY.to_le_bytes());
    let tx = &mut rec[4..68];
    tx[24..28].copy_from_slice(&t.proc.pid.to_le_bytes()); // sender_pid
    tx[32..40].copy_from_slice(&(data.len() as u64).to_le_bytes());
    tx[40..48].copy_from_slice(&(offsets.len() as u64).to_le_bytes());
    tx[48..56].copy_from_slice(&data_ptr.to_le_bytes());
    tx[56..64].copy_from_slice(&offsets_ptr.to_le_bytes());
    b.push_bytes(tid, &rec);
    true
}

fn handle_surfaceflinger_transaction(
    t: &GuestThread,
    b: &BinderState,
    tid: i32,
    code: u32,
) -> bool {
    let (w, h) = gpu::gpu_target_size();
    let mut data = Vec::new();
    let mut offsets = Vec::new();
    match code {
        35 => {
            // GET_PHYSICAL_DISPLAY_IDS: int32 count=1 + uint64 id=1
            data.extend_from_slice(&1i32.to_le_bytes());
            data.extend_from_slice(&1u64.to_le_bytes());
        }
        4 => {
            // CREATE_DISPLAY_EVENT_CONNECTION: flat_binder_object + system stability (12)
            let conn_h = b.service_handle("SurfaceFlinger:display_event");
            data.extend_from_slice(&BINDER_TYPE_HANDLE.to_le_bytes());
            data.extend_from_slice(&0x17fu32.to_le_bytes());
            data.extend_from_slice(&conn_h.to_le_bytes());
            data.extend_from_slice(&0u32.to_le_bytes());
            data.extend_from_slice(&0u64.to_le_bytes());
            data.extend_from_slice(&12i32.to_le_bytes());
            offsets.extend_from_slice(&0u64.to_le_bytes());
        }
        7 => {
            // GET_PHYSICAL_DISPLAY_TOKEN: flat_binder_object + system stability (12)
            let disp_h = b.service_handle("SurfaceFlinger:display:1");
            data.extend_from_slice(&BINDER_TYPE_HANDLE.to_le_bytes());
            data.extend_from_slice(&0x17fu32.to_le_bytes());
            data.extend_from_slice(&disp_h.to_le_bytes());
            data.extend_from_slice(&0u32.to_le_bytes());
            data.extend_from_slice(&0u64.to_le_bytes());
            data.extend_from_slice(&12i32.to_le_bytes());
            offsets.extend_from_slice(&0u64.to_le_bytes());
        }
        3 => {
            // GET_DISPLAY_INFO: int32 status=0 + 76-byte android::DisplayInfo
            data.extend_from_slice(&0i32.to_le_bytes());
            let mut info = [0u8; 76];
            info[0x00..0x04].copy_from_slice(&(w as u32).to_le_bytes());
            info[0x04..0x08].copy_from_slice(&(h as u32).to_le_bytes());
            info[0x08..0x0c].copy_from_slice(&240.0f32.to_le_bytes());
            info[0x0c..0x10].copy_from_slice(&240.0f32.to_le_bytes());
            info[0x10..0x14].copy_from_slice(&60.0f32.to_le_bytes());
            info[0x14..0x18].copy_from_slice(&1.5f32.to_le_bytes());
            info[0x18] = 0; // orientation
            info[0x19] = 0; // secure
            info[0x20..0x28].copy_from_slice(&1_000_000i64.to_le_bytes());
            info[0x28..0x30].copy_from_slice(&16_666_667i64.to_le_bytes());
            info[0x30..0x34].copy_from_slice(&(w as u32).to_le_bytes());
            info[0x34..0x38].copy_from_slice(&(h as u32).to_le_bytes());
            data.extend_from_slice(&info);
        }
        11 => {
            // GET_DISPLAY_CONFIGS: int32 status=0 + uint32 count=1 + 56-byte DisplayConfig
            data.extend_from_slice(&0i32.to_le_bytes());
            data.extend_from_slice(&1u32.to_le_bytes());
            let mut cfg = [0u8; 56];
            cfg[0x00..0x04].copy_from_slice(&w.to_le_bytes());
            cfg[0x04..0x08].copy_from_slice(&h.to_le_bytes());
            cfg[0x08..0x0c].copy_from_slice(&240.0f32.to_le_bytes());
            cfg[0x0c..0x10].copy_from_slice(&240.0f32.to_le_bytes());
            cfg[0x10..0x14].copy_from_slice(&60.0f32.to_le_bytes());
            cfg[0x18..0x20].copy_from_slice(&1_000_000i64.to_le_bytes());
            cfg[0x20..0x28].copy_from_slice(&1_000_000i64.to_le_bytes());
            cfg[0x28..0x30].copy_from_slice(&16_666_667i64.to_le_bytes());
            cfg[0x30..0x34].copy_from_slice(&0i32.to_le_bytes());
            data.extend_from_slice(&cfg);
        }
        12 => {
            // GET_ACTIVE_CONFIG: int32 activeConfigIndex=0
            data.extend_from_slice(&0i32.to_le_bytes());
        }
        27 => {
            // GET_COMPOSITION_PREFERENCE: 5 x int32
            data.extend_from_slice(&0i32.to_le_bytes());
            data.extend_from_slice(&0x0881_0000i32.to_le_bytes());
            data.extend_from_slice(&1i32.to_le_bytes());
            data.extend_from_slice(&0x0881_0000i32.to_le_bytes());
            data.extend_from_slice(&1i32.to_le_bytes());
        }
        _ => return false,
    }
    trace_log(
        t,
        format!("SurfaceFlinger binder tx code={code} tid={tid} -> reply {}B", data.len()),
    );
    queue_binder_reply(t, b, tid, &data, &offsets)
}

fn handle_display_event_conn_transaction(
    t: &GuestThread,
    b: &BinderState,
    tid: i32,
    code: u32,
) -> bool {
    let mut data = Vec::new();
    let mut offsets = Vec::new();
    match code {
        1 => {
            // STEAL_RECEIVE_CHANNEL: int32 have_parcelable=1 + flat_binder_object(FD) + int32 status=0
            let ev = EventFdState::new(0, false, true);
            let guest_fd = t
                .proc
                .fds
                .lock()
                .unwrap()
                .alloc(0, FdEntry::new(OpenFd::EventFd(ev), true));
            if guest_fd < 0 {
                return false;
            }
            t.proc.refresh_proc_snapshots();
            data.extend_from_slice(&1i32.to_le_bytes());
            data.extend_from_slice(&BINDER_TYPE_FD.to_le_bytes());
            data.extend_from_slice(&0x7fu32.to_le_bytes());
            data.extend_from_slice(&(guest_fd as u32).to_le_bytes());
            data.extend_from_slice(&0u32.to_le_bytes());
            data.extend_from_slice(&0u64.to_le_bytes());
            data.extend_from_slice(&0i32.to_le_bytes());
            offsets.extend_from_slice(&4u64.to_le_bytes());
        }
        2 => {
            // SET_VSYNC_RATE: int32 status=0
            data.extend_from_slice(&0i32.to_le_bytes());
        }
        3 | 4 => {
            // REQUEST_NEXT_VSYNC | REQUEST_LATEST_CONFIG: empty reply
        }
        _ => return false,
    }
    trace_log(
        t,
        format!("SurfaceFlinger:display_event binder tx code={code} tid={tid} -> reply {}B", data.len()),
    );
    queue_binder_reply(t, b, tid, &data, &offsets)
}

/// Write `data` to a guest fd exactly like `write(2)` would.
fn write_guest_fd(t: &GuestThread, fd: i32, data: &[u8]) -> Result<usize, i64> {
    let Some(e) = t.proc.fds.lock().unwrap().get(fd).cloned() else {
        return Err(-9);
    };
    OpenFd::write_arc(&e.fd, data)
}

/// Help text the stub `activity` service prints for `am help`.
///
/// `am` itself carries no usage string at all (verified: `am.jar`'s
/// `classes.dex` has no "usage"): `Am.onRun` always forwards argv to the
/// activity manager through `IBinder.shellCommand`, and `ActivityManagerService`
/// in `system_server` is what prints. There is no `system_server` here, so the
/// stub prints this instead - which still exercises the interesting half, the
/// real client path that builds the parcel, passes its stdio fds over binder and
/// gets text back onto the terminal.
const STUB_ACTIVITY_HELP: &str = "\
usage: am [subcommand] [options]

wkernel note: the \"activity\" binder service here is a stub. system_server does
not run under wkernel, so ActivityManagerService cannot supply its own help text;
this one is synthesized by wkernel. The path that carries it - ART, JNI,
libbinder, /dev/binder and this SHELL_COMMAND_TRANSACTION parcel with the
caller's stdio fds - is the real Android code.

Subcommands the real ActivityManagerShellCommand implements include: start,
start-activity, startservice, stopservice, broadcast, force-stop, kill, kill-all,
instrument, profile, dumpheap, monitor, screen-compat.
";

/// Answer `IBinder::SHELL_COMMAND_TRANSACTION` from a client such as `am`.
///
/// Parcel layout written by `BinderProxy.shellCommand`:
/// `writeFileDescriptor(in)`, `(out)`, `(err)` -> three `flat_binder_object`s of
/// type `BINDER_TYPE_FD` whose `handle` field is a (dup'ed) fd of the *caller*,
/// then `writeStringArray(args)`, then two strong binders. Since the caller is
/// also our "service", those fd numbers are directly usable through the guest fd
/// table - a real driver would transplant them, we can just reuse them.
///
/// Returns `true` when a reply was queued.
fn handle_shell_command(
    t: &GuestThread,
    b: &BinderState,
    tid: i32,
    service: Option<&str>,
    data: &[u8],
    offsets: &[u8],
) -> bool {
    // Collect the fd objects and remember where the object area ends.
    let mut fds: Vec<i32> = Vec::new();
    let mut obj_end = 0usize;
    let mut fds_end = 0usize;
    let mut scan = 0usize;
    while scan + 8 <= offsets.len() {
        let off = u64::from_le_bytes(offsets[scan..scan + 8].try_into().unwrap()) as usize;
        if off + 24 <= data.len() {
            let ty = u32::from_le_bytes(data[off..off + 4].try_into().unwrap());
            if ty == BINDER_TYPE_FD {
                fds.push(u32::from_le_bytes(data[off + 8..off + 12].try_into().unwrap()) as i32);
                // The string array sits between the fd objects and the trailing binder
                // objects (ShellCallback, ResultReceiver), so remember where the last fd
                // object ends instead of using the end of the whole object area.
                fds_end = fds_end.max(off + 24);
            }
            obj_end = obj_end.max(off + 24);
        }
        scan += 8;
    }

    // `writeStringArray` follows the objects: count, then len/utf16/NUL per entry,
    // each padded to 4 bytes.
    let mut args: Vec<String> = Vec::new();
    let mut p = fds_end;
    if p + 4 <= data.len() {
        let count = i32::from_le_bytes(data[p..p + 4].try_into().unwrap());
        p += 4;
        for _ in 0..count.clamp(0, 64) {
            if p + 4 > data.len() {
                break;
            }
            let len = i32::from_le_bytes(data[p..p + 4].try_into().unwrap());
            p += 4;
            if !(0..=512).contains(&len) || p + len as usize * 2 + 2 > data.len() {
                break;
            }
            let mut s = String::new();
            for j in 0..len as usize {
                let ch = u16::from_le_bytes(data[p + j * 2..p + j * 2 + 2].try_into().unwrap());
                s.push(char::from_u32(ch as u32).unwrap_or('?'));
            }
            p += len as usize * 2 + 2;
            p = (p + 3) & !3;
            args.push(s);
        }
    }

    let wants_help = args.first().map(|a| a == "help" || a == "--help").unwrap_or(true);
    let (fd, text) = if wants_help {
        // stdout, falling back to stdin if the caller passed no fd triple.
        (fds.get(1).or_else(|| fds.first()).copied(), STUB_ACTIVITY_HELP.to_string())
    } else {
        (
            fds.get(2).or_else(|| fds.get(1)).copied(),
            format!(
                "Error: wkernel has no activity manager service; \"am {}\" cannot run.\n",
                args.join(" ")
            ),
        )
    };

    let written = match fd {
        Some(fd) => write_guest_fd(t, fd, text.as_bytes()).unwrap_or(0),
        None => 0,
    };
    trace_log(
        t,
        format!(
            "binder({}) shell command on service {:?} args={:?} -> wrote {} bytes to fd {:?}",
            b.path,
            service.unwrap_or("unknown"),
            args,
            written,
            fd
        ),
    );
    // `Parcel.readException()` on the client side is happy with a zero status.
    queue_binder_reply(t, b, tid, &0i32.to_le_bytes(), &[])
}

fn handle_binder_ioctl(
    t: &mut GuestThread,
    b: &Arc<BinderState>,
    file: &Arc<Mutex<OpenFd>>,
    fd: i32,
    req: u64,
    arg: u64,
) -> SyscallOutcome {
    match req {
        BINDER_VERSION => {
            if t.cpu.write_u32(arg, 8).is_err() {
                return SyscallOutcome::Continue(-14);
            }
            SyscallOutcome::Continue(0)
        }
        BINDER_SET_MAX_THREADS => {
            if let Ok(v) = t.cpu.read_u32(arg) {
                b.set_max_threads(v);
            }
            SyscallOutcome::Continue(0)
        }
        BINDER_SET_CONTEXT_MGR | BINDER_SET_CONTEXT_MGR_EXT => {
            match b.become_context_manager() {
                Ok(()) => {
                    trace_log(t, format!("binder({}) pid {} is the context manager", b.path, t.proc.pid));
                    SyscallOutcome::Continue(0)
                }
                Err(e) => SyscallOutcome::Continue(e),
            }
        }
        BINDER_THREAD_EXIT => {
            b.thread_exit(t.tid);
            SyscallOutcome::Continue(0)
        }
        BINDER_ENABLE_ONEWAY_SPAM_DETECTION => SyscallOutcome::Continue(0),
        BINDER_WRITE_READ => {
            let Ok(bwr) = t.cpu.read_vec(arg, 48) else {
                return SyscallOutcome::Continue(-14);
            };
            let write_size = u64::from_le_bytes(bwr[0..8].try_into().unwrap());
            let mut write_consumed = u64::from_le_bytes(bwr[8..16].try_into().unwrap());
            let write_buffer = u64::from_le_bytes(bwr[16..24].try_into().unwrap());
            let read_size = u64::from_le_bytes(bwr[24..32].try_into().unwrap());
            let mut read_consumed = u64::from_le_bytes(bwr[32..40].try_into().unwrap());
            let read_buffer = u64::from_le_bytes(bwr[40..48].try_into().unwrap());
            let tid = t.tid;

            if write_size > write_consumed {
                let len = (write_size - write_consumed).min(1024 * 1024) as usize;
                let Ok(wbuf) = t.cpu.read_vec(write_buffer + write_consumed, len) else {
                    return SyscallOutcome::Continue(-14);
                };
                let mut pos = 0usize;
                while pos + 4 <= wbuf.len() {
                    let cmd = u32::from_le_bytes(wbuf[pos..pos + 4].try_into().unwrap());
                    let payload_len = ((cmd >> 16) & 0x3fff) as usize;
                    if pos + 4 + payload_len > wbuf.len() {
                        break;
                    }
                    let payload = &wbuf[pos + 4..pos + 4 + payload_len];
                    match cmd {
                        binder::BC_TRANSACTION
                        | binder::BC_TRANSACTION_SG
                        | binder::BC_REPLY
                        | binder::BC_REPLY_SG
                            if payload_len >= 64 =>
                        {
                            let is_reply = cmd == binder::BC_REPLY || cmd == binder::BC_REPLY_SG;
                            binder_transaction(t, b, tid, is_reply, &payload[..64]);
                        }
                        _ => b.simple_cmd(tid, cmd, payload),
                    }
                    pos += 4 + payload_len;
                }
                write_consumed += pos as u64;
                if t.cpu.write_u64(arg + 8, write_consumed).is_err() {
                    return SyscallOutcome::Continue(-14);
                }
            }

            if read_size > read_consumed {
                let check = t.make_interrupt_check();
                let proc = t.proc.clone();
                let file = file.clone();
                let interrupted = move || -> Option<i64> {
                    // IPCThreadState::stopProcess() closes the driver fd to end the pool
                    // threads (so that DestroyJavaVM does not wait for them forever).
                    let still_open = proc
                        .fds
                        .lock()
                        .unwrap()
                        .get(fd)
                        .is_some_and(|e| Arc::ptr_eq(&e.fd, &file));
                    if !still_open {
                        return Some(-9);
                    }
                    if check() {
                        return Some(-4);
                    }
                    None
                };
                let res = t.unlocked(|| {
                    b.read(tid, read_size as usize, read_consumed as usize, &interrupted)
                });
                match res {
                    Ok(bytes) => {
                        if !bytes.is_empty()
                            && t.cpu.write(read_buffer + read_consumed, &bytes).is_err()
                        {
                            return SyscallOutcome::Continue(-14);
                        }
                        read_consumed += bytes.len() as u64;
                    }
                    Err(e) => {
                        trace_log(t, format!("binder({}) read tid={tid} -> {e}", b.path));
                        return SyscallOutcome::Continue(e);
                    }
                }
            }

            if t.cpu.write_u64(arg + 8, write_consumed).is_err()
                || t.cpu.write_u64(arg + 32, read_consumed).is_err()
            {
                return SyscallOutcome::Continue(-14);
            }
            SyscallOutcome::Continue(0)
        }
        other => {
            trace_log(t, format!("binder({}) unknown ioctl {other:#x}", b.path));
            SyscallOutcome::Continue(-22)
        }
    }
}

/// One `BC_TRANSACTION`/`BC_REPLY` (`tr` = `binder_transaction_data`): to another
/// binder proc through the driver, or to a stub service answered right here.
fn binder_transaction(t: &mut GuestThread, b: &Arc<BinderState>, tid: i32, is_reply: bool, tr: &[u8]) {
    let handle = u32::from_le_bytes(tr[0..4].try_into().unwrap());
    let code = u32::from_le_bytes(tr[16..20].try_into().unwrap());
    let flags = u32::from_le_bytes(tr[20..24].try_into().unwrap());
    let data_size = u64::from_le_bytes(tr[32..40].try_into().unwrap()) as usize;
    let offsets_size = u64::from_le_bytes(tr[40..48].try_into().unwrap()) as usize;
    let data_ptr = u64::from_le_bytes(tr[48..56].try_into().unwrap());
    let offsets_ptr = u64::from_le_bytes(tr[56..64].try_into().unwrap());
    if data_size > 1024 * 1024 || offsets_size > 64 * 1024 {
        b.push_cmd(tid, binder::BR_FAILED_REPLY);
        return;
    }
    let data = if data_size > 0 {
        match t.cpu.read_vec(data_ptr, data_size) {
            Ok(v) => v,
            Err(_) => {
                b.push_cmd(tid, binder::BR_FAILED_REPLY);
                return;
            }
        }
    } else {
        Vec::new()
    };
    let offs_raw = if offsets_size >= 8 {
        t.cpu.read_vec(offsets_ptr, offsets_size & !7).unwrap_or_default()
    } else {
        Vec::new()
    };
    let offsets: Vec<u64> = offs_raw
        .chunks_exact(8)
        .map(|c| u64::from_le_bytes(c.try_into().unwrap()))
        .collect();

    // Where does it go?
    let target_pid = if is_reply {
        match b.reply_target(tid) {
            Some((_, pid)) => pid,
            None => {
                // A reply nobody waits for (e.g. to a stub): just complete it.
                b.push_cmd(tid, BR_TRANSACTION_COMPLETE);
                return;
            }
        }
    } else {
        // Services wkernel itself implements (SurfaceFlinger) are answered by the kernel even
        // when a real servicemanager is running: intercept IServiceManager.getService (1) /
        // checkService (2) for those names before they reach it.
        if handle == 0 && (code == 1 || code == 2) && (flags & TF_ONE_WAY) == 0 {
            if let Some(svc) = extract_binder_service_name(&data) {
                if KERNEL_SERVICES.contains(&svc.as_str()) {
                    b.push_cmd(tid, BR_TRANSACTION_COMPLETE);
                    let (rdata, roff, _) = build_svcmgr_reply(b, Some(&svc));
                    trace_log(t, format!("servicemanager lookup {svc:?} -> kernel service"));
                    if !queue_binder_reply(t, b, tid, &rdata, &roff) {
                        b.push_cmd(tid, BR_FAILED_REPLY);
                    }
                    return;
                }
            }
        }
        match b.resolve(handle) {
            Ok((_, pid)) => pid,
            Err(binder::Route::Stub(name)) => {
                let name = name.filter(|n| n != "servicemanager");
                stub_transaction(t, b, tid, handle, name, code, flags, &data, &offs_raw);
                return;
            }
            Err(binder::Route::Fail(br)) => {
                trace_log(
                    t,
                    format!("binder({}) BC_TRANSACTION handle={handle} code={code:#x} -> {br:#x}", b.path),
                );
                b.push_cmd(tid, br);
                return;
            }
            Err(binder::Route::Sent) => return,
        }
    };

    // Dup the fds the parcel carries into the target process.
    let mut fd_map: HashMap<i32, i32> = HashMap::new();
    let fd_objs: Vec<i32> = offsets
        .iter()
        .filter_map(|&o| {
            let o = o as usize;
            (o + 24 <= data.len()
                && u32::from_le_bytes(data[o..o + 4].try_into().unwrap()) == BINDER_TYPE_FD)
                .then(|| u32::from_le_bytes(data[o + 8..o + 12].try_into().unwrap()) as i32)
        })
        .collect();
    if !fd_objs.is_empty() {
        let target = if target_pid == t.proc.pid {
            Some(t.proc.clone())
        } else {
            t.proc
                .kernel
                .procs
                .lock()
                .unwrap()
                .get(&target_pid)
                .and_then(|r| r.live_proc.as_ref().and_then(|w| w.upgrade()))
        };
        let Some(target) = target else {
            b.push_cmd(tid, binder::BR_DEAD_REPLY);
            return;
        };
        for f in fd_objs {
            if fd_map.contains_key(&f) {
                continue;
            }
            let Some(src) = t.proc.fds.lock().unwrap().get(f).cloned() else {
                b.push_cmd(tid, binder::BR_FAILED_REPLY);
                return;
            };
            let nfd = target.fds.lock().unwrap().alloc(
                0,
                FdEntry {
                    fd: src.fd.clone(),
                    cloexec: true,
                },
            );
            fd_map.insert(f, nfd);
        }
        target.refresh_proc_snapshots();
    }

    let txn = binder::Txn {
        handle,
        code,
        flags,
        data,
        offsets,
    };
    let euid = t.proc.cred.lock().unwrap().uid[1];
    if let Err(br) = b.transact(tid, euid, is_reply, txn, &fd_map) {
        trace_log(
            t,
            format!(
                "binder({}) {} handle={handle} code={code:#x} -> {br:#x}",
                b.path,
                if is_reply { "BC_REPLY" } else { "BC_TRANSACTION" }
            ),
        );
        b.push_cmd(tid, br);
    }
}

/// The socketpair endpoint behind an fd, for blocking I/O outside the fd lock.
fn sock_end(e: &FdEntry) -> Option<(crate::wkernel::fd::SockRef, bool)> {
    match &*e.fd.lock().unwrap() {
        OpenFd::SockPair(end, nb) => Some((end.share(), *nb)),
        _ => None,
    }
}

/// A thread re-raising SIGSEGV/SIGBUS at itself (bionic's crash handler does that once
/// it has logged "Fatal signal"): print where the fault really was.
fn report_fatal_fault(t: &GuestThread, tid: i32, sig: i32) {
    if tid != t.tid || !(sig == 11 || sig == 7) {
        return;
    }
    if let Some(f) = super::process::LAST_FAULT.with(|f| f.borrow_mut().take()) {
        let comm = t.proc.comm.lock().unwrap().clone();
        eprintln!("[wkernel pid={} tid={} ({comm})] fatal signal {sig}: {f}", t.proc.pid, t.tid);
    }
}

/// Binder services implemented inside wkernel; always answered by the kernel. Native
/// clients of "sensorservice" (SensorManager) retry a missing service once a second for a
/// minute, so with a real servicemanager it is answered here too (a stub: no sensors).
const KERNEL_SERVICES: &[&str] = &["SurfaceFlinger", "sensorservice"];

/// A transaction on a stub handle (single-app mode, no real service behind it).
#[allow(clippy::too_many_arguments)]
fn stub_transaction(
    t: &mut GuestThread,
    b: &Arc<BinderState>,
    tid: i32,
    handle: u32,
    name: Option<String>,
    code: u32,
    flags: u32,
    tx_data: &[u8],
    tx_offs: &[u8],
) {
    b.push_cmd(tid, BR_TRANSACTION_COMPLETE);
    if (flags & TF_ONE_WAY) != 0 {
        return;
    }
    let Some(name) = name else {
        // The stub servicemanager.
        if code == PING_TRANSACTION {
            if !queue_binder_reply(t, b, tid, &[], &[]) {
                b.push_cmd(tid, BR_FAILED_REPLY);
            }
            return;
        }
        let svc = extract_binder_service_name(tx_data);
        let (rdata, roff, assigned) = build_svcmgr_reply(b, svc.as_deref());
        trace_log(
            t,
            format!(
                "servicemanager lookup {:?} -> {}",
                svc.as_deref().unwrap_or(""),
                assigned
                    .map(|h| format!("handle {h}"))
                    .unwrap_or_else(|| "null".to_string())
            ),
        );
        if !queue_binder_reply(t, b, tid, &rdata, &roff) {
            b.push_cmd(tid, BR_FAILED_REPLY);
        }
        return;
    };
    let ok = if code == SHELL_COMMAND_TRANSACTION {
        handle_shell_command(t, b, tid, Some(&name), tx_data, tx_offs)
    } else {
        match name.as_str() {
            "SurfaceFlinger" => handle_surfaceflinger_transaction(t, b, tid, code),
            "SurfaceFlinger:display_event" => handle_display_event_conn_transaction(t, b, tid, code),
            _ => false,
        }
    };
    if !ok {
        // Say once per service which system services a program needs that nothing provides.
        static MISSING: std::sync::Mutex<Option<std::collections::HashSet<String>>> =
            std::sync::Mutex::new(None);
        if MISSING.lock().unwrap().get_or_insert_with(Default::default).insert(name.clone()) {
            eprintln!("[wkernel] pid {}: no binder service {name:?} (code {code:#x})", t.proc.pid);
        }
        trace_log(
            t,
            format!(
                "binder({}) stub {name:?} handle={handle} code={code:#x} -> BR_FAILED_REPLY",
                b.path
            ),
        );
        b.push_cmd(tid, BR_FAILED_REPLY);
    }
}

fn rlimit_pair(resource: u32) -> (u64, u64) {
    match resource {
        3 => (8 * 1024 * 1024u64, u64::MAX), // RLIMIT_STACK
        7 => (1024u64, 4096u64),             // RLIMIT_NOFILE
        _ => (u64::MAX, u64::MAX),
    }
}

#[allow(dead_code)]
fn _keep_import(s: &str) -> String {
    normalize_lexical(s)
}
