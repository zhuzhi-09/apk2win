//! Zero-virtualization user-space Linux kernel (`wkernel`) on Windows.
//!
//! Runs unmodified `aarch64` Linux ELF binaries (starting with Alpine Linux + musl + BusyBox)
//! directly on Windows user space via `DynarmicCpu`: real dynamic linking (`ld-musl`), virtual
//! symlinks, `/proc` & `/dev`, pipes, `fork`/`vfork`/`execve`/`wait4`, and Windows console TTY.

pub mod binder;
pub mod elf;
pub mod fb;
pub mod fd;
pub mod gpu;
pub mod hoststack;
pub mod inet;
pub mod process;
pub mod props;
pub mod snapshot;
pub mod syscall;
pub mod vfs;

use std::collections::HashMap;
use std::ffi::c_void;
use std::path::PathBuf;
use std::sync::atomic::{AtomicI32, Ordering};
use std::sync::{Arc, Condvar, Mutex};
use std::time::Instant;

use fd::{FdEntry, FdTable, OpenFd};
use process::{GuestThread, ProcInit};
use vfs::Vfs;

const STD_INPUT_HANDLE: u32 = (-10i32) as u32;
const STD_OUTPUT_HANDLE: u32 = (-11i32) as u32;
const STD_ERROR_HANDLE: u32 = (-12i32) as u32;
const ENABLE_PROCESSED_INPUT: u32 = 0x0001;
const ENABLE_LINE_INPUT: u32 = 0x0002;
const ENABLE_ECHO_INPUT: u32 = 0x0004;
const ENABLE_VIRTUAL_TERMINAL_INPUT: u32 = 0x0200;
const ENABLE_PROCESSED_OUTPUT: u32 = 0x0001;
const ENABLE_VIRTUAL_TERMINAL_PROCESSING: u32 = 0x0004;
const CP_UTF8: u32 = 65001;

#[link(name = "kernel32")]
extern "system" {
    fn GetStdHandle(which: u32) -> *mut c_void;
    fn GetConsoleMode(handle: *mut c_void, mode: *mut u32) -> i32;
    fn SetConsoleMode(handle: *mut c_void, mode: u32) -> i32;
    fn GetConsoleCP() -> u32;
    fn SetConsoleCP(cp: u32) -> i32;
    fn GetConsoleOutputCP() -> u32;
    fn SetConsoleOutputCP(cp: u32) -> i32;
    fn SetConsoleCtrlHandler(
        handler: Option<unsafe extern "system" fn(u32) -> i32>,
        add: i32,
    ) -> i32;
}

const CTRL_C_EVENT: u32 = 0;
const CTRL_BREAK_EVENT: u32 = 1;

unsafe extern "system" fn console_ctrl_handler(ctrl_type: u32) -> i32 {
    if ctrl_type != CTRL_C_EVENT && ctrl_type != CTRL_BREAK_EVENT {
        return 0;
    }
    let Some(kernel) = PROC_KERNEL.get() else {
        return 0;
    };
    kernel.deliver_console_sigint();
    1
}

/// Restores Windows console modes and codepages when `wkernel` exits.
struct ConsoleGuard {
    in_h: *mut c_void,
    in_mode: Option<u32>,
    out_h: *mut c_void,
    out_mode: Option<u32>,
    err_h: *mut c_void,
    err_mode: Option<u32>,
    old_in_cp: u32,
    old_out_cp: u32,
}

impl ConsoleGuard {
    fn setup() -> Self {
        unsafe {
            let old_in_cp = GetConsoleCP();
            let old_out_cp = GetConsoleOutputCP();
            let _ = SetConsoleCP(CP_UTF8);
            let _ = SetConsoleOutputCP(CP_UTF8);

            let in_h = GetStdHandle(STD_INPUT_HANDLE);
            let out_h = GetStdHandle(STD_OUTPUT_HANDLE);
            let err_h = GetStdHandle(STD_ERROR_HANDLE);

            let in_mode = get_console_mode(in_h);
            if let Some(m) = in_mode {
                let _ = SetConsoleMode(
                    in_h,
                    m | ENABLE_PROCESSED_INPUT
                        | ENABLE_LINE_INPUT
                        | ENABLE_ECHO_INPUT
                        | ENABLE_VIRTUAL_TERMINAL_INPUT,
                );
            }
            let out_mode = get_console_mode(out_h);
            if let Some(m) = out_mode {
                let _ = SetConsoleMode(
                    out_h,
                    m | ENABLE_PROCESSED_OUTPUT | ENABLE_VIRTUAL_TERMINAL_PROCESSING,
                );
            }
            let err_mode = get_console_mode(err_h);
            if let Some(m) = err_mode {
                let _ = SetConsoleMode(
                    err_h,
                    m | ENABLE_PROCESSED_OUTPUT | ENABLE_VIRTUAL_TERMINAL_PROCESSING,
                );
            }

            let _ = SetConsoleCtrlHandler(Some(console_ctrl_handler), 1);

            ConsoleGuard {
                in_h,
                in_mode,
                out_h,
                out_mode,
                err_h,
                err_mode,
                old_in_cp,
                old_out_cp,
            }
        }
    }
}

impl Drop for ConsoleGuard {
    fn drop(&mut self) {
        unsafe {
            let _ = SetConsoleCtrlHandler(Some(console_ctrl_handler), 0);
            if let Some(m) = self.in_mode {
                let _ = SetConsoleMode(self.in_h, m);
            }
            if let Some(m) = self.out_mode {
                let _ = SetConsoleMode(self.out_h, m);
            }
            if let Some(m) = self.err_mode {
                let _ = SetConsoleMode(self.err_h, m);
            }
            if self.old_in_cp != 0 {
                let _ = SetConsoleCP(self.old_in_cp);
            }
            if self.old_out_cp != 0 {
                let _ = SetConsoleOutputCP(self.old_out_cp);
            }
        }
    }
}

pub(crate) fn get_console_mode(handle: *mut c_void) -> Option<u32> {
    if handle.is_null() || handle as isize == -1 {
        return None;
    }
    let mut mode = 0u32;
    if unsafe { GetConsoleMode(handle, &mut mode) } != 0 {
        Some(mode)
    } else {
        None
    }
}

pub struct ProcRecord {
    pub pid: i32,
    pub ppid: i32,
    pub pgid: i32,
    pub comm: String,
    pub cmdline: Vec<String>,
    pub exe: String,
    pub exited: Option<i32>, // waitpid status word: (code & 0xff) << 8
    pub maps_snapshot: Arc<Mutex<String>>,
    pub fd_snapshot: Arc<Mutex<Vec<(i32, String)>>>,
    pub live_proc: Option<std::sync::Weak<process::SharedProc>>,
}

pub struct Kernel {
    pub vfs: Vfs,
    /// The one `/dev/wkfb` device of this kernel: every process opening it shares
    /// the same window, the same pending input events and the same dump path.
    pub fb: Arc<fb::FbState>,
    pub prop_area: Vec<u8>,
    pub boot_time: Instant,
    pub trace: bool,
    pub next_pid: AtomicI32,
    /// Foreground process group of the controlling console (`TIOCGPGRP`/`TIOCSPGRP`).
    pub fg_pgid: AtomicI32,
    pub procs: Mutex<HashMap<i32, ProcRecord>>,
    pub proc_cv: Condvar,
    /// Arguments handed to a process restored from a snapshot, read back by the guest
    /// from `/dev/wkargs` (one per line).
    pub restore_args: Mutex<HashMap<i32, Vec<String>>>,
    /// `--zygote <file>`: snapshot that `execve("/dev/wkzygote", ...)` restores into the
    /// calling process (mode 2: every app/system process starts from it).
    pub zygote_snap: Mutex<Option<PathBuf>>,
    /// One binder driver instance per device node, shared by all processes.
    pub binder_devs: Mutex<HashMap<String, Arc<binder::BinderDevice>>>,
}

impl Kernel {
    pub fn new(rootfs: PathBuf, trace: bool) -> Result<Arc<Self>, String> {
        Self::new_with_uptime(rootfs, trace, std::time::Duration::ZERO)
    }

    /// Like `new`, but `CLOCK_MONOTONIC` starts at `uptime` instead of 0, so a process
    /// restored from a snapshot never sees its clock go backwards.
    pub fn new_with_uptime(
        rootfs: PathBuf,
        trace: bool,
        uptime: std::time::Duration,
    ) -> Result<Arc<Self>, String> {
        let vfs = Vfs::new(rootfs)?;
        let now = Instant::now();
        Ok(Arc::new(Kernel {
            vfs,
            fb: fb::FbState::new(),
            prop_area: props::build_default_prop_area(),
            boot_time: now.checked_sub(uptime).unwrap_or(now),
            trace,
            next_pid: AtomicI32::new(100),
            fg_pgid: AtomicI32::new(100),
            procs: Mutex::new(HashMap::new()),
            proc_cv: Condvar::new(),
            restore_args: Mutex::new(HashMap::new()),
            zygote_snap: Mutex::new(None),
            binder_devs: Mutex::new(HashMap::new()),
        }))
    }

    pub fn binder_device(&self, path: &str) -> Arc<binder::BinderDevice> {
        self.binder_devs
            .lock()
            .unwrap()
            .entry(path.to_string())
            .or_insert_with(|| binder::BinderDevice::new(path))
            .clone()
    }

    /// Global pid for a pid named by process `viewer` (which may live in a pid namespace).
    pub fn pid_from_view(&self, viewer: i32, pid: i32) -> Option<i32> {
        let proc = self
            .procs
            .lock()
            .unwrap()
            .get(&viewer)
            .and_then(|r| r.live_proc.as_ref())
            .and_then(|w| w.upgrade());
        match proc {
            Some(p) => p.id_in(pid),
            None => Some(pid),
        }
    }

    pub fn alloc_pid(&self) -> i32 {
        self.next_pid.fetch_add(1, Ordering::Relaxed)
    }

    pub fn register_proc(
        &self,
        pid: i32,
        ppid: i32,
        pgid: i32,
        comm: String,
        cmdline: Vec<String>,
        exe: String,
        maps_snapshot: Arc<Mutex<String>>,
        fd_snapshot: Arc<Mutex<Vec<(i32, String)>>>,
        live_proc: Option<std::sync::Weak<process::SharedProc>>,
    ) {
        let mut procs = self.procs.lock().unwrap();
        procs.insert(
            pid,
            ProcRecord {
                pid,
                ppid,
                pgid,
                comm,
                cmdline,
                exe,
                exited: None,
                maps_snapshot,
                fd_snapshot,
                live_proc,
            },
        );
    }

    pub fn update_proc_exec(&self, pid: i32, comm: String, cmdline: Vec<String>, exe: String) {
        let mut procs = self.procs.lock().unwrap();
        if let Some(rec) = procs.get_mut(&pid) {
            rec.comm = comm;
            rec.cmdline = cmdline;
            rec.exe = exe;
        }
    }

    /// Delivers `SIGINT` (2) to the console foreground process group (called from
    /// `SetConsoleCtrlHandler` on Ctrl+C / Ctrl+Break so foreground commands like
    /// `apt install` are interrupted instead of killing `wkernel.exe`).
    pub fn deliver_console_sigint(&self) {
        let fg = self.fg_pgid.load(Ordering::Relaxed);
        let live: Vec<(i32, i32, Arc<process::SharedProc>)> = {
            let procs = self.procs.lock().unwrap();
            procs
                .iter()
                .filter_map(|(&pid, rec)| {
                    if rec.exited.is_some() {
                        return None;
                    }
                    let p = rec.live_proc.as_ref()?.upgrade()?;
                    let pgid = p.pgid.load(Ordering::Relaxed);
                    Some((pid, pgid, p))
                })
                .collect()
        };
        if live.is_empty() {
            return;
        }
        let mut targets: Vec<Arc<process::SharedProc>> = live
            .iter()
            .filter(|(_, pgid, _)| *pgid == fg)
            .map(|(_, _, p)| p.clone())
            .collect();
        if targets.is_empty() {
            // Fallback: interrupt live child processes if fg_pgid is stale, else all live procs.
            targets = live
                .iter()
                .filter(|(pid, _, _)| *pid != 100)
                .map(|(_, _, p)| p.clone())
                .collect();
            if targets.is_empty() {
                targets = live.into_iter().map(|(_, _, p)| p).collect();
            }
        }
        for p in targets {
            let tctrls: Vec<_> = {
                let threads = p.threads.lock().unwrap();
                if let Some(main_tc) = threads.get(&p.pid) {
                    vec![main_tc.clone()]
                } else {
                    threads.values().cloned().collect()
                }
            };
            for tc in tctrls {
                let mut g = tc.lock().unwrap();
                g.pending_signals.push_back(2); // SIGINT
                if let Some(w) = g.active_waiter.as_ref() {
                    w.wake();
                }
                if let Some(preempt) = g.preempter.as_ref() {
                    preempt();
                }
            }
        }
        self.proc_cv.notify_all();
    }

    pub fn mark_exited(&self, pid: i32, code: i32) {
        let live = self.procs.lock().unwrap().get(&pid).and_then(|r| r.live_proc.as_ref()?.upgrade());
        if let Some(p) = live {
            p.vm.lock().unwrap().writeback(0, u64::MAX);
        }
        self.fb.process_exited(pid);
        let devs: Vec<Arc<binder::BinderDevice>> =
            self.binder_devs.lock().unwrap().values().cloned().collect();
        for d in devs {
            d.process_exited(pid);
        }
        let parent = {
            let mut procs = self.procs.lock().unwrap();
            let ppid = if let Some(rec) = procs.get_mut(&pid) {
                rec.exited = Some((code & 0xff) << 8);
                rec.live_proc = None;
                rec.ppid
            } else {
                0
            };
            self.proc_cv.notify_all();
            if ppid > 0 {
                procs
                    .get(&ppid)
                    .and_then(|p| p.live_proc.as_ref().and_then(|w| w.upgrade()))
            } else {
                None
            }
        };
        if let Some(p) = parent {
            p.queue_signal_any(17); // SIGCHLD
        }
    }
}

pub struct CliConfig {
    pub rootfs: PathBuf,
    pub cwd: String,
    pub env: Vec<String>,
    pub cmd: Vec<String>,
    pub trace: bool,
    /// `--restore <file>`: resume a process saved by `prctl(PRCTL_WK_SNAPSHOT)`;
    /// `cmd` then becomes the argument list it reads from `/dev/wkargs`.
    pub restore: Option<PathBuf>,
    /// `--zygote <file>`: see `Kernel::zygote_snap`.
    pub zygote: Option<PathBuf>,
}

/// Environment that Android's `init` provides to every process on a device.
///
/// `AndroidRuntime::start()` refuses to continue when `ANDROID_ART_ROOT` /
/// `ANDROID_I18N_ROOT` / `ANDROID_TZDATA_ROOT` are missing: it `getenv()`s them and
/// silently returns from `start()` (the process then just exits with status 0).
/// `BOOTCLASSPATH` is what `init.environ.rc` exports on Android 11; without it ART
/// tries to recover the boot class path from the boot image oat file, which needs
/// a fully populated `/data/dalvik-cache` and an image that matches the BCP.
fn android_init_env(rootfs: &std::path::Path) -> Vec<&'static str> {
    let bin = rootfs.join("system").join("bin");
    if !bin.join("app_process64").exists() && !bin.join("app_process").exists() {
        return Vec::new();
    }
    vec![
        "ANDROID_ROOT=/system",
        "ANDROID_DATA=/data",
        "ANDROID_ART_ROOT=/apex/com.android.art",
        "ANDROID_I18N_ROOT=/apex/com.android.i18n",
        "ANDROID_TZDATA_ROOT=/apex/com.android.tzdata",
        // Boot class path matching boot.art + boot-framework.art + component boot images (Android 11).
        "BOOTCLASSPATH=/apex/com.android.art/javalib/core-oj.jar:\
/apex/com.android.art/javalib/core-libart.jar:\
/apex/com.android.art/javalib/core-icu4j.jar:\
/apex/com.android.art/javalib/okhttp.jar:\
/apex/com.android.art/javalib/bouncycastle.jar:\
/apex/com.android.art/javalib/apache-xml.jar:\
/system/framework/framework.jar:\
/system/framework/ext.jar:\
/system/framework/telephony-common.jar:\
/system/framework/voip-common.jar:\
/system/framework/ims-common.jar:\
/system/framework/framework-atb-backward-compatibility.jar",
    ]
}

/// Debug aid: per-thread (nr, pc, a0) of the syscall each guest thread is currently in.
pub static THREAD_STATE: std::sync::Mutex<
    Vec<(i32, u64, u64, u64, u64)>,
> = std::sync::Mutex::new(Vec::new());

/// Debug aid: guest backtrace of each thread blocked in futex, keyed by tid.
pub static THREAD_BT: std::sync::Mutex<Vec<(i32, String)>> = std::sync::Mutex::new(Vec::new());

static PROC_KERNEL: std::sync::OnceLock<std::sync::Arc<Kernel>> = std::sync::OnceLock::new();

pub fn run_cli(cfg: CliConfig) -> i32 {
    let _console = ConsoleGuard::setup();
    if process::sample_pc_on() {
        // Debug aid: report the syscall a thread has been sitting in for >2s, which
        // is how a hung guest (blocked handler, no output) gets located.
        std::thread::spawn(|| loop {
            std::thread::sleep(std::time::Duration::from_secs(2));
            let now = process::now_millis();
            let last = process::LAST_SYSCALL_MS.load(std::sync::atomic::Ordering::Relaxed);
            if now.saturating_sub(last) > 2000 {
                let uaddr = process::LAST_A[0].load(std::sync::atomic::Ordering::Relaxed);
                eprintln!(
                    "[stuck] tid={} nr={} pc={:#x} a={:#x},{:#x},{:#x} idle={}ms",
                    process::LAST_TID.load(std::sync::atomic::Ordering::Relaxed),
                    process::LAST_NR.load(std::sync::atomic::Ordering::Relaxed),
                    process::LAST_PC.load(std::sync::atomic::Ordering::Relaxed),
                    uaddr,
                    process::LAST_A[1].load(std::sync::atomic::Ordering::Relaxed),
                    process::LAST_A[2].load(std::sync::atomic::Ordering::Relaxed),
                    now.saturating_sub(last)
                );
                if let Some(k) = PROC_KERNEL.get() {
                    let procs = k.procs.lock().unwrap();
                    for (pid, rec) in procs.iter() {
                        let live = rec.live_proc.as_ref().and_then(|w| w.upgrade());
                        let tids: Vec<i32> = live
                            .as_ref()
                            .map(|p| p.threads.lock().unwrap().keys().copied().collect())
                            .unwrap_or_default();
                        eprintln!("[stuck] pid={pid} comm={} tids={tids:?}", rec.comm);
                        {
                            let st = THREAD_STATE.lock().unwrap();
                            let mut line = String::new();
                            for (tid, nr, pc, a0, _) in st.iter().filter(|t| tids.contains(&t.0)) {
                                line.push_str(&format!("  {tid}:nr={nr} pc={pc:#x} a0={a0:#x}"));
                            }
                            eprintln!("[stuck]  {line}");
                            if std::env::var_os("WKERNEL_DUMP_ART").is_some() {
                                // ART keeps Thread::Current() in TLS slot 7 (TPIDR_EL0+0x38) and
                                // the "daemon" flag at Thread+0x14; see
                                // ThreadList::WaitForOtherNonDaemonThreadsToExit in libart.so.
                                if let Some(p) = live.as_ref() {
                                    let rows: Vec<(i32, u64)> = st
                                        .iter()
                                        .filter(|t| tids.contains(&t.0))
                                        .map(|t| (t.0, t.4))
                                        .collect();
                                    let space = p.vm.lock().unwrap().space.clone();
                                    for (tid, tpidr) in rows {
                                        let mut s = format!("[art] tid={tid} tpidr={tpidr:#x}");
                                        match space.read_u64(tpidr + 0x38) {
                                            Ok(t) => {
                                                s.push_str(&format!(" thread={t:#x}"));
                                                if t != 0 {
                                                    if let Ok(d) = space.read_u32(t + 0x14) {
                                                        s.push_str(&format!(
                                                            " daemon={d} jni_env={:#x}",
                                                            space.read_u64(t + 0x20)
                                                                .unwrap_or(0)
                                                        ));
                                                    }
                                                }
                                            }
                                            Err(_) => s.push_str(" thread=<unreadable>"),
                                        }
                                        eprintln!("{s}");
                                    }
                                }
                            }
                            if std::env::var_os("WKERNEL_SIGQUIT").is_some()
                                && now.saturating_sub(last) > 6000
                            {
                                // Debug aid: hand SIGQUIT to the guest Signal Catcher so ART
                                // dumps every thread (state, daemon flag) into logd.
                                static SENT: std::sync::atomic::AtomicBool =
                                    std::sync::atomic::AtomicBool::new(false);
                                if !SENT.load(std::sync::atomic::Ordering::Relaxed) {
                                    let catcher = st.iter().find(|e| e.1 == 137).map(|e| e.0);
                                    if let Some(tid) = catcher {
                                        if let Some(w) = rec
                                            .live_proc
                                            .as_ref()
                                            .and_then(|w| w.upgrade())
                                        {
                                            if let Some(tc) =
                                                w.threads.lock().unwrap().get(&tid).cloned()
                                            {
                                                tc.lock().unwrap().pending_signals.push_back(3);
                                                SENT.store(
                                                    true,
                                                    std::sync::atomic::Ordering::Relaxed,
                                                );
                                                eprintln!(
                                                    "[stuck] sent SIGQUIT to tid={tid} (signal catcher)"
                                                );
                                            }
                                        }
                                    }
                                }
                            }
                            let bt = THREAD_BT.lock().unwrap();
                            for (tid, trace) in bt.iter().filter(|t| tids.contains(&t.0)) {
                                eprintln!("[stuck]  tid={tid} blocked at:{trace}");
                            }
                        }
                        let maps = rec.maps_snapshot.lock().unwrap().clone();
                        if std::env::var_os("WKERNEL_DUMP_MAPS").is_some() {
                            eprintln!("[stuck] maps:\n{maps}");
                        }
                        for line in maps.lines() {
                            let mut it = line.split_whitespace();
                            let Some(range) = it.next() else { continue };
                            let Some((s, e)) = range.split_once('-') else { continue };
                            let (Ok(s), Ok(e)) = (
                                u64::from_str_radix(s, 16),
                                u64::from_str_radix(e, 16),
                            ) else {
                                continue;
                            };
                            if s <= uaddr && uaddr < e {
                                eprintln!("[stuck]   futex is in: {line}");
                            }
                        }
                    }
                }
            }
        });
    }
    if process::pc_dump_on() {
        // Debug aid: once a second, take the process GIL and print the PC of whichever
        // guest thread is running, resolved against its latest `/proc/self/maps`. A guest
        // that spins in user space makes no syscalls, so `[stuck]` never fires for it;
        // this sampler is what locates that kind of hang.
        std::thread::spawn(|| loop {
            std::thread::sleep(std::time::Duration::from_millis(1000));
            let Some(k) = PROC_KERNEL.get() else { continue };
            let targets: Vec<(i32, Arc<process::SharedProc>, Arc<Mutex<String>>)> = {
                let procs = k.procs.lock().unwrap();
                procs
                    .iter()
                    .filter_map(|(&pid, rec)| {
                        let p = rec.live_proc.as_ref()?.upgrade()?;
                        Some((pid, p, rec.maps_snapshot.clone()))
                    })
                    .collect()
            };
            for (pid, p, maps_snapshot) in targets {
                let pc = {
                    let threads = p.threads.lock().unwrap();
                    threads
                        .get(&pid)
                        .or_else(|| threads.values().next())
                        .map(|tc| tc.lock().unwrap().last_pc)
                        .unwrap_or(0)
                };
                let maps = maps_snapshot.lock().unwrap().clone();
                let mut where_ = String::from("?");
                for line in maps.lines() {
                    let mut it = line.split_whitespace();
                    let Some(range) = it.next() else { continue };
                    let Some((s, e)) = range.split_once('-') else {
                        continue;
                    };
                    let (Ok(s), Ok(e)) = (
                        u64::from_str_radix(s, 16),
                        u64::from_str_radix(e, 16),
                    ) else {
                        continue;
                    };
                    if s <= pc && pc < e {
                        let perms = it.next().unwrap_or("");
                        let _off = it.next();
                        let _dev = it.next();
                        let _ino = it.next();
                        let path = it.next().unwrap_or("");
                        where_ = format!("{path} {perms} +{:#x}", pc - s);
                        break;
                    }
                }
                eprintln!("[pc] pid={pid} pc={pc:#x} {where_}");
            }
        });
    }
    if let Some(snap) = cfg.restore.clone() {
        return run_restored(cfg, &snap);
    }
    let android_env = android_init_env(&cfg.rootfs);
    // Processes restored from the zygote snapshot must not see CLOCK_MONOTONIC go back.
    let uptime = match &cfg.zygote {
        Some(z) => match snapshot::peek_uptime(z) {
            Ok(u) => u,
            Err(e) => {
                eprintln!("wkernel: {e}");
                return 1;
            }
        },
        None => std::time::Duration::ZERO,
    };
    let kernel = match Kernel::new_with_uptime(cfg.rootfs, cfg.trace, uptime) {
        Ok(k) => k,
        Err(e) => {
            eprintln!("wkernel: {e}");
            return 1;
        }
    };

    let _ = PROC_KERNEL.set(kernel.clone());
    *kernel.zygote_snap.lock().unwrap() = cfg.zygote.clone();
    let pid = kernel.alloc_pid();
    let mut fds = FdTable::new();
    fds.insert_at(0, FdEntry::new(OpenFd::console_in(), false));
    fds.insert_at(1, FdEntry::new(OpenFd::console_out(false), false));
    fds.insert_at(2, FdEntry::new(OpenFd::console_out(true), false));

    let mut env = vec![
        "PATH=/usr/local/sbin:/usr/local/bin:/usr/sbin:/usr/bin:/sbin:/bin".to_string(),
        "HOME=/root".to_string(),
        "USER=root".to_string(),
        "LOGNAME=root".to_string(),
        "TERM=xterm-256color".to_string(),
        "LANG=C.UTF-8".to_string(),
        "PS1=\\u@\\h:\\w# ".to_string(),
    ];
    for kv in android_env {
        env.push(kv.to_string());
    }
    for kv in cfg.env {
        if let Some((k, _)) = kv.split_once('=') {
            env.retain(|e| e.split_once('=').map(|(ek, _)| ek != k).unwrap_or(true));
        }
        env.push(kv);
    }

    let argv = if cfg.cmd.is_empty() {
        vec!["/bin/sh".to_string()]
    } else {
        cfg.cmd
    };

    let mut thread = match GuestThread::spawn_initial(ProcInit {
        kernel: kernel.clone(),
        pid,
        ppid: 1,
        pgid: pid,
        cwd: cfg.cwd,
        argv,
        env,
        fds,
    }) {
        Ok(p) => p,
        Err(e) => {
            eprintln!("wkernel: failed to start: {e}");
            return 1;
        }
    };

    let exit_code = thread.run_loop();
    if cfg.trace {
        let procs = kernel.procs.lock().unwrap();
        if let Some(rec) = procs.get(&pid) {
            let maps = rec.maps_snapshot.lock().unwrap().clone();
            eprintln!("[wkernel] final maps of pid {pid} (exit {exit_code}):\n{maps}");
        }
    }
    kernel.mark_exited(pid, exit_code);
    exit_code
}

fn run_restored(cfg: CliConfig, snap: &std::path::Path) -> i32 {
    let uptime = match snapshot::peek_uptime(snap) {
        Ok(u) => u,
        Err(e) => {
            eprintln!("wkernel: {e}");
            return 1;
        }
    };
    let kernel = match Kernel::new_with_uptime(cfg.rootfs, cfg.trace, uptime) {
        Ok(k) => k,
        Err(e) => {
            eprintln!("wkernel: {e}");
            return 1;
        }
    };
    let _ = PROC_KERNEL.set(kernel.clone());
    let mut thread = match snapshot::restore(kernel.clone(), snap) {
        Ok(t) => t,
        Err(e) => {
            eprintln!("wkernel: restore {} failed: {e}", snap.display());
            return 1;
        }
    };
    let pid = thread.proc.pid;
    kernel.restore_args.lock().unwrap().insert(pid, cfg.cmd);
    let exit_code = thread.run_loop();
    kernel.mark_exited(pid, exit_code);
    exit_code
}
