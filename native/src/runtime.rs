//! The native runtime: guest memory layout, HLE function stubs, the dynamic linker and guest
//! function calls.

use crate::cpu::{err, Cpu, Result, Traps, SVC_HLE};
use crate::elf::{self, Lib};
use crate::heap::Heap;
use crate::jni::JniState;
use std::collections::{HashMap, HashSet};
use std::fs::{File, Metadata, OpenOptions};
use std::io::{Read, Seek, SeekFrom, Write};
use std::path::{Path, PathBuf};
use std::sync::Arc;
use std::time::Duration;
use crate::threads::{FutexWaiter, Gil, GuestThread};

// Guest address space layout.
pub const STUB_BASE: u64 = 0x1000_0000;
const STUB_SIZE: u64 = 0x10_0000; // 8-byte stubs: up to 128K host functions
pub const DATA_BASE: u64 = 0x1010_0000;
const DATA_SIZE: u64 = 0x10_0000; // JNI tables, TLS, libc data symbols
pub const HEAP_BASE: u64 = 0x2000_0000;
pub const HEAP_LIMIT: u64 = 0x4000_0000;
pub const LIB_BASE: u64 = 0x4000_0000;
pub const STACK_TOP: u64 = 0x8000_0000;
const STACK_SIZE: u64 = 0x20_0000;
const SYSCALL_BRK_BASE: u64 = 0x8100_0000;
const SYSCALL_BRK_LIMIT: u64 = 0x9000_0000;
const SYSCALL_MMAP_BASE: u64 = 0x9000_0000;
/// Large PROT_NONE reservations go above 4 GiB (see `reserve`).
const RESERVE_BASE: u64 = 0x1_0000_0000;
/// Anonymous PROT_NONE mappings at least this big are reserved, not committed.
const RESERVE_MIN: u64 = 256 << 20;
const GUEST_PAGE: u64 = 0x1000;

thread_local! {
    /// Guest stack pointers of this host thread's guest calls paused in `unlocked` (calling into
    /// Java), innermost last. Non-empty means a call from Java now is nested inside one of them.
    static PAUSED_SP: std::cell::RefCell<Vec<u64>> = const { std::cell::RefCell::new(Vec::new()) };
}

/// How many of this host thread's guest calls are paused inside Java (see PAUSED_SP).
pub fn paused_calls() -> usize {
    PAUSED_SP.with(|s| s.borrow().len())
}
/// The pid getppid reports: the app's zygote64 parent.
const ZYGOTE_PID: u64 = 600;
/// Guest functions return here (stub 0, a nop the CPU never executes: `until` stops first).
pub const RET_ADDR: u64 = STUB_BASE;

/// System libraries that are provided by HLE functions rather than loaded from files.
const SYSTEM_LIBS: &[&str] = &[
    "libdl.so", "liblog.so", "libandroid.so",
    "libjnigraphics.so", "libEGL.so", "libGLESv1_CM.so", "libGLESv2.so", "libGLESv3.so", "libOpenSLES.so",
    "libmediandk.so", "libvulkan.so", "libnativewindow.so", "libaaudio.so", "libsync.so",
];

pub type HleFn = fn(&mut Runtime, &mut dyn Cpu) -> Result<u64>;

pub struct Hle {
    pub name: String,
    pub f: HleFn,
}

pub struct Runtime {
    pub hle: Vec<Hle>,
    hle_by_name: HashMap<String, u64>,
    /// Host functions that win over the loaded libraries' own (bionic's getaddrinfo asks netd).
    overrides: std::collections::HashSet<String>,
    /// Index of the HLE function being executed (lets one handler serve many stubs).
    pub current: usize,
    pub data_syms: HashMap<String, u64>,
    data_top: u64,
    pub heap: Heap,
    pub libs: Vec<Lib>,
    next_lib: u64,
    pub jni: JniState,
    pub errno_addr: u64,
    warned: HashSet<String>,
    /// Depth of guest calls in progress (0 = not inside the guest).
    depth: usize,
    pub verbose: bool,
    /// Tests only: load libraries without calling JNI_OnLoad (which needs a real JVM).
    pub skip_jni_onload: bool,
    /// Guest break and anonymous mmap cursor used by the Linux syscall shim.
    syscall_brk: u64,
    syscall_brk_mapped: u64,
    syscall_mmap_next: u64,
    /// Address ranges reserved by big PROT_NONE mmaps, [start, end): pages in them are
    /// committed only by MAP_FIXED or mprotect, as the Dart VM does for its compressed heap.
    reserved: Vec<(u64, u64)>,
    reserve_next: u64,
    /// Memory the guest mapped itself (mmap/munmap/mprotect), for /proc/self/maps.
    vmas: Vmas,
    fs_root: PathBuf,
    files: HashMap<i32, File>,
    /// Guest path of each open file, for the *at syscalls given a directory descriptor.
    fd_paths: HashMap<i32, String>,
    /// getdents64 on a directory descriptor: its entries (name, is_dir) and how many were read.
    dir_reads: HashMap<i32, (Vec<(String, bool)>, usize)>,
    /// Guest mappings that share their pages with a host file (`mmap(MAP_SHARED, fd)`).
    shared_maps: Vec<SharedMapping>,
    /// Pids handed to `clone`; each one names a child this runtime does not actually run.
    forked: u64,
    next_fd: i32,
    signal_actions: HashMap<u64, [u8; 32]>,
    signal_mask: u64,
    /// Traffic report for the syscall shim; inert unless `APK2WIN_SYSCALL_LOG` is set.
    syscall_log: crate::syscall_log::Log,
    /// Taken by whichever host thread runs guest code; see `threads`.
    pub gil: Arc<Gil>,
    /// The guest thread running now. Saved and restored with the CPU registers by `unlocked`.
    pub cur: GuestThread,
    /// Guest identities of host threads that call into the guest (the first gets the main one).
    host_threads: HashMap<std::thread::ThreadId, GuestThread>,
    main_thread: Option<GuestThread>,
    /// The host thread inside the guest as the main thread (possibly blocked, lock released).
    main_holder: Option<std::thread::ThreadId>,
    /// Per host thread: is it the Java main thread (asked once, see `enter`).
    host_kind: HashMap<std::thread::ThreadId, Option<bool>>,
    futexes: HashMap<u64, Vec<Arc<FutexWaiter>>>,
    next_tid: u32,
    /// Threads started by the guest's `clone` that have not exited yet.
    pub live_threads: Arc<std::sync::atomic::AtomicUsize>,
    /// timerfd / eventfd / epoll descriptors and ALooper state, shared without the guest lock.
    pub io: Arc<crate::io::Io>,
    pub gl: crate::gl::GlState,
    pub assets: crate::asset::AssetState,
    /// Host address of guest address 0 when guest memory is one mapping (dynarmic), else 0.
    pub host_base: u64,
    /// Folders of the libraries loaded so far: where dlopen looks for a bare library name.
    lib_dirs: Vec<PathBuf>,
    dlerror_buf: u64,
    dlerror_set: bool,
    /// Set by `exit` in a spawned thread: the error that unwinds it is the thread's normal end.
    thread_exiting: bool,
}

// Only used under the global runtime lock.
unsafe impl Send for Runtime {}

/// One `mmap(MAP_SHARED, fd)` window. The guest edits the pages in place; the runtime copies
/// them back when the guest asks (`msync`) or when it unmaps. A real kernel would never need the
/// copy, but here the guest memory is a host buffer that the file knows nothing about, and
/// readers that go through the descriptor instead of the mapping have to see the same bytes.
#[derive(Clone)]
struct SharedMapping {
    addr: u64,
    size: u64,
    fd: i32,
    offset: u64,
    writable: bool,
}

fn stub_code() -> [u8; 8] {
    let mut b = [0u8; 8];
    b[..4].copy_from_slice(&(0xd400_0001u32 | (SVC_HLE << 5)).to_le_bytes()); // svc #1
    b[4..].copy_from_slice(&0xd65f_03c0u32.to_le_bytes()); // ret
    b
}

/// A library mapped and relocated by `link_library`, waiting for its initializers.
struct Linked {
    name: String,
    init: Option<u64>,
    init_array: (u64, usize),
    jni_onload: Option<u64>,
    bias: u64,
}

impl Runtime {
    pub fn new(cpu: &mut dyn Cpu) -> Result<Self> {
        Self::new_with_fs_root(cpu, std::env::current_dir().unwrap_or_default())
    }

    /// Creates a runtime with an explicit Android filesystem root (also used by integration tests).
    pub fn new_with_fs_root(cpu: &mut dyn Cpu, fs_root: impl Into<PathBuf>) -> Result<Self> {
        cpu.map(STUB_BASE, STUB_SIZE)?;
        cpu.map(DATA_BASE, DATA_SIZE)?;
        cpu.map(STACK_TOP - STACK_SIZE, STACK_SIZE)?;
        cpu.write_u32(RET_ADDR, 0xd400_0001 | (crate::cpu::SVC_RETURN << 5))?; // svc #2: end of run
        let mut rt = Runtime {
            hle: vec![Hle { name: "<return>".into(), f: |_, _| err("executed the return stub") }],
            hle_by_name: HashMap::new(),
            overrides: Default::default(),
            current: 0,
            data_syms: HashMap::new(),
            data_top: DATA_BASE,
            heap: Heap::new(HEAP_BASE, HEAP_LIMIT),
            libs: Vec::new(),
            next_lib: LIB_BASE,
            jni: JniState::default(),
            errno_addr: 0,
            warned: HashSet::new(),
            depth: 0,
            verbose: std::env::var_os("APK2WIN_NATIVE_TRACE").is_some(),
            skip_jni_onload: false,
            syscall_brk: SYSCALL_BRK_BASE,
            syscall_brk_mapped: SYSCALL_BRK_BASE,
            syscall_mmap_next: SYSCALL_MMAP_BASE,
            reserved: Vec::new(),
            reserve_next: RESERVE_BASE,
            vmas: Vmas::default(),
            fs_root: fs_root.into().canonicalize().unwrap_or_default(),
            files: HashMap::new(),
            fd_paths: HashMap::new(),
            dir_reads: HashMap::new(),
            shared_maps: Vec::new(),
            forked: 0,
            next_fd: 512,
            signal_actions: HashMap::new(),
            signal_mask: 0,
            syscall_log: crate::syscall_log::Log::from_env(),
            gil: Arc::new(Gil::default()),
            cur: GuestThread { tid: std::process::id(), tls: 0, stack_top: STACK_TOP, clear_tid: 0, spawned: false },
            host_threads: HashMap::new(),
            main_thread: None,
            main_holder: None,
            host_kind: HashMap::new(),
            futexes: HashMap::new(),
            next_tid: std::process::id() + 1,
            live_threads: Arc::new(std::sync::atomic::AtomicUsize::new(0)),
            thread_exiting: false,
            io: Arc::new(crate::io::Io::default()),
            gl: Default::default(),
            assets: Default::default(),
            host_base: cpu.host_base().map_or(0, |b| b as u64),
            lib_dirs: Vec::new(),
            dlerror_buf: 0,
            dlerror_set: false,
        };
        rt.gil.set_preempter(cpu.preempter());
        // Bionic (API 23) keeps one `pthread_internal_t` per guest thread and TPIDR_EL0 points
        // at its embedded TLS slot array (`&thread->tls[0]`, offset 0xb0):
        //   tls[0] = self, tls[1] = thread, tls[2] = errno, tls[3] = kernel args (preinit),
        //   tls[5] = stack guard; `key_data[]` follows at 0xe8.
        // libc's own `__init_tls` would fill these in, but the main thread never runs through it
        // here, so the runtime builds the structure itself. Getting it wrong is fatal: libc's
        // `__pthread_internal_add` writes `thread->prev` at +0x8, so a self-referential slot 1
        // ends up zeroing the thread pointer that pthread_getspecific/setspecific read.
        // Not the pid: bionic treats the thread whose tid equals the pid as the process's
        // initial thread and finds its stack through /proc/self/maps, which does not exist
        // here. Any other tid reads the stack bounds recorded below (pthread_getattr_np, used
        // by the Dart VM).
        let tid = rt.new_tid();
        rt.cur.tid = tid;
        let tls = rt.new_bionic_thread(cpu, STACK_TOP - STACK_SIZE, STACK_SIZE, tid)?;
        let program = rt.alloc_data(32, 8);
        cpu.write(program, b"/system/bin/apk2win\0")?;
        let argv = rt.alloc_data(16, 8);
        cpu.write_u64(argv, program)?;
        cpu.write_u64(argv + 8, 0)?;
        // What zygote leaves in every app's environment. Skia's Android font manager finds the
        // fonts at $ANDROID_ROOT/fonts; bionic's tzdata lookup wants both.
        let env_vars: [&[u8]; 2] = [b"ANDROID_ROOT=/system\0", b"ANDROID_DATA=/data\0"];
        let envp = rt.alloc_data(8 * (env_vars.len() as u64 + 1), 8);
        for (i, v) in env_vars.iter().enumerate() {
            let s = rt.alloc_data(v.len() as u64, 8);
            cpu.write(s, v)?;
            cpu.write_u64(envp + 8 * i as u64, s)?;
        }
        cpu.write_u64(envp + 8 * env_vars.len() as u64, 0)?;
        let random = rt.alloc_data(16, 16);
        cpu.write(random, &[0x91, 0x2d, 0x73, 0xa4, 0x5c, 0xe8, 0x16, 0xbf,
            0x30, 0xc7, 0x4a, 0x02, 0xd9, 0x65, 0x81, 0x3e])?;
        let auxv = rt.alloc_data(11 * 16, 16);
        let entries = [
            (3u64, 0), (4, 56), (5, 0), (6, GUEST_PAGE), (7, 0),
            (23, 0), (25, random), (31, program), (0, 0),
        ];
        for (i, (kind, value)) in entries.iter().enumerate() {
            cpu.write_u64(auxv + i as u64 * 16, *kind)?;
            cpu.write_u64(auxv + i as u64 * 16 + 8, *value)?;
        }
        // Bionic's KernelArgumentBlock layout is argc followed by argv, envp, and auxv pointers.
        let kernel_args = rt.alloc_data(32, 8);
        cpu.write_u32(kernel_args, 1)?;
        cpu.write_u64(kernel_args + 8, argv)?;
        cpu.write_u64(kernel_args + 16, envp)?;
        cpu.write_u64(kernel_args + 24, auxv)?;
        // TLS_SLOT_BIONIC_PREINIT: the dynamic linker hands libc its argument block here and
        // `__libc_preinit` clears the slot before running the libc constructors.
        cpu.write_u64(tls + 24, kernel_args)?;
        cpu.set_tpidr(tls);
        rt.cur.tls = tls;
        rt.main_thread = Some(rt.cur.clone());
        rt.errno_addr = rt.alloc_data(8, 8);
        crate::hle::register(&mut rt, cpu)?;
        crate::looper::register(&mut rt, cpu)?;
        crate::threads::start_hang_dump();
        crate::window::register(&mut rt, cpu)?;
        crate::gl::register(&mut rt, cpu)?;
        crate::asset::register(&mut rt, cpu)?;
        crate::net::register(&mut rt, cpu)?;
        crate::jni::setup(&mut rt, cpu)?;
        Ok(rt)
    }

    /// Builds bionic's per-thread structure for a thread the guest's libc did not create itself
    /// (the main thread, and host threads that call in), and returns its TPIDR_EL0 value.
    fn new_bionic_thread(&mut self, cpu: &mut dyn Cpu, stack_base: u64, stack_size: u64, tid: u32) -> Result<u64> {
        const BIONIC_THREAD_TLS_OFFSET: u64 = 0xb0;
        const BIONIC_TLS_SLOTS: u64 = 7;
        const BIONIC_PTHREAD_KEY_COUNT: u64 = 141; // 12 libc keys + jemalloc + PTHREAD_KEYS_MAX
        const BIONIC_THREAD_SIZE: u64 =
            BIONIC_THREAD_TLS_OFFSET + BIONIC_TLS_SLOTS * 8 + BIONIC_PTHREAD_KEY_COUNT * 16 + 512;
        let thread = self.alloc_data(BIONIC_THREAD_SIZE, 16);
        let tls = thread + BIONIC_THREAD_TLS_OFFSET;
        cpu.write_u32(thread + 0x10, tid)?; // tid (gettid reads this, not the syscall)
        cpu.write_u32(thread + 0x14, std::process::id())?; // cached_pid (getpid falls back to the syscall if 0)
        // pthread_attr_t: flags, stack_base, stack_size, guard_size, sched_policy, priority.
        cpu.write_u64(thread + 0x20, stack_base)?;
        cpu.write_u64(thread + 0x28, stack_size)?;
        cpu.write_u64(thread + 0x30, GUEST_PAGE)?;
        cpu.write_u64(thread + 0xa8, 0)?; // mmap_size: the main thread struct is not mmap-owned
        cpu.write_u64(tls, tls)?; // TLS_SLOT_SELF
        cpu.write_u64(tls + 8, thread)?; // TLS_SLOT_THREAD_ID
        Ok(tls)
    }

    /// Prepares the runtime for a call from a host (Java) thread, which holds the lock and is
    /// about to call into the guest at depth 0.
    /// Host threads enter as the guest's main thread, the one bionic knows (its thread list backs
    /// pthread_kill, so abort() needs it). Only while that identity is taken by a thread inside
    /// the guest does another host thread get one of its own (stack, TLS, tid), kept for its
    /// later calls of that kind. The Java main thread waits instead: Flutter keeps the platform
    /// thread's MessageLoop in a thread-local, and running it as a stranger while Flutter's worker
    /// was prefetching fonts made it abort in MessageLoop::GetCurrent.
    pub fn enter(&mut self, cpu: &mut dyn Cpu, env: crate::jni::JEnv) -> Result<()> {
        let main = self.main_thread.clone().expect("main thread");
        let me = std::thread::current().id();
        // Is this the Java main thread? Asked once per host thread; None without NativeBridge.
        let java_main = match self.host_kind.get(&me) {
            Some(&k) => k,
            None => {
                let k = crate::window::is_java_main(env);
                if k.is_some() {
                    self.host_kind.insert(me, k);
                }
                k
            }
        };
        if java_main == Some(true) {
            // It must never run as a stranger, so it waits (without the lock) for a thread that
            // holds the identity to come out; bounded, in case that thread waits for this one.
            let deadline = std::time::Instant::now() + std::time::Duration::from_secs(5);
            while self.main_holder.is_some_and(|h| h != me) && std::time::Instant::now() < deadline {
                let gil = self.gil.clone();
                gil.release();
                std::thread::sleep(std::time::Duration::from_millis(1));
                gil.acquire();
            }
            if self.main_holder.is_some_and(|h| h != me) {
                eprintln!("[native] the Java main thread runs as a stranger: the main guest thread is still busy");
            }
        }
        let use_main = self.main_holder.map_or(true, |h| h == me);
        let t = if use_main {
            self.main_holder = Some(me);
            main
        } else {
            match self.host_threads.get(&me) {
                Some(t) => t.clone(),
                None => {
                    const HOST_STACK: u64 = 0x10_0000;
                    let base = self.map_anywhere(cpu, HOST_STACK + GUEST_PAGE)? + GUEST_PAGE;
                    let tid = self.new_tid();
                    let tls = self.new_bionic_thread(cpu, base, HOST_STACK, tid)?;
                    let t = GuestThread { tid, tls, stack_top: base + HOST_STACK, clear_tid: 0, spawned: false };
                    if self.verbose {
                        eprintln!("[native] host thread {me:?} ({:?}) runs as guest thread {tid} (main held by {:?}, java main: {java_main:?})",
                            std::thread::current().name(), self.main_holder);
                    }
                    self.host_threads.insert(me, t.clone());
                    t
                }
            }
        };
        // A call from Java that a guest call on this thread led to (native -> Java -> native,
        // as NetEase Yidun's MyJni.ra does through Application.attach). The outer guest frames
        // are still live on this stack, so the inner call starts below them; `unlocked` puts
        // `cur` back when the outer call resumes.
        let mut t = t;
        if let Some(sp) = PAUSED_SP.with(|s| s.borrow().last().copied()) {
            t.stack_top = (sp - 0x400) & !15;
        }
        self.cur = t;
        self.depth = 0;
        self.current = 0;
        self.jni.env = env;
        self.jni.locals.clear();
        Ok(())
    }

    /// The end of a call that `enter` began.
    pub fn leave(&mut self) {
        if PAUSED_SP.with(|s| !s.borrow().is_empty()) {
            // Nested (see `enter`): the outer call still owns the main identity and its pending
            // array copies; they end with it.
            self.jni.locals.clear();
            return;
        }
        if self.main_holder == Some(std::thread::current().id()) {
            self.main_holder = None;
        }
        self.jni.locals.clear();
        for (guest, host, len) in std::mem::take(&mut self.jni.direct_copies) {
            if self.host_base != 0 {
                unsafe { std::ptr::copy_nonoverlapping((self.host_base + guest) as *const u8, host as *mut u8, len as usize) };
            }
            let _ = self.heap.free(guest);
        }
    }

    /// dlopen(name): a library already loaded, one the runtime implements, or a file found by
    /// absolute guest path or, for a bare name, beside the libraries loaded so far.
    pub fn dlopen(&mut self, cpu: &mut dyn Cpu, name: &str) -> Result<u64> {
        let file = name.rsplit('/').next().unwrap_or(name).to_string();
        if let Some(l) = self.lib_by_name(&file) {
            return Ok(l.base);
        }
        if SYSTEM_LIBS.contains(&file.as_str()) || file == "libc.so" || file == "libm.so" {
            return Ok(crate::hle::GLOBAL_HANDLE);
        }
        let mut candidates = Vec::new();
        if name.starts_with('/') {
            candidates.push(self.fs_root.join(name.trim_start_matches('/')));
        } else {
            candidates.extend(self.lib_dirs.iter().map(|d| d.join(name)));
            candidates.push(self.fs_root.join("system/lib64").join(name));
        }
        let Some(path) = candidates.into_iter().find(|p| p.is_file()) else {
            return err(format!("library \"{name}\" not found"));
        };
        self.load_library(cpu, &path)?;
        self.lib_by_name(&file).map(|l| l.base).ok_or_else(|| crate::cpu::CpuError(format!("{name} did not load")))
    }

    pub fn set_dlerror(&mut self, cpu: &mut dyn Cpu, msg: &str) -> Result<()> {
        if self.dlerror_buf == 0 {
            self.dlerror_buf = self.alloc_data(512, 8);
        }
        let mut b = msg.as_bytes()[..msg.len().min(510)].to_vec();
        b.push(0);
        cpu.write(self.dlerror_buf, &b)?;
        self.dlerror_set = true;
        Ok(())
    }

    pub fn take_dlerror(&mut self) -> u64 {
        if std::mem::take(&mut self.dlerror_set) { self.dlerror_buf } else { 0 }
    }

    fn new_tid(&mut self) -> u32 {
        let t = self.next_tid;
        self.next_tid += 1;
        t
    }

    /// Maps fresh anonymous memory from the mmap area.
    fn map_anywhere(&mut self, cpu: &mut dyn Cpu, size: u64) -> Result<u64> {
        let base = self.syscall_mmap_next;
        cpu.map(base, size)?;
        self.syscall_mmap_next = base + size;
        Ok(base)
    }

    /// Return addresses up the frame-pointer chain (x29), for diagnostics.
    pub fn backtrace(&self, cpu: &dyn Cpu) -> String {
        let mut out = String::new();
        let mut fp = cpu.x(29);
        for _ in 0..12 {
            let (Ok(next), Ok(lr)) = (cpu.read_u64(fp), cpu.read_u64(fp + 8)) else { break };
            if lr == 0 {
                break;
            }
            out.push_str(" <- ");
            out.push_str(&self.describe(lr));
            if next <= fp {
                break;
            }
            fp = next;
        }
        out
    }

    fn in_reservation(&self, start: u64, end: u64) -> bool {
        self.reserved.iter().any(|&(s, e)| s <= start && end <= e)
    }

    fn overlaps_reservation(&self, start: u64, end: u64) -> bool {
        self.reserved.iter().any(|&(s, e)| s < end && start < e)
    }

    /// Takes [start, end) out of the reservations.
    fn unreserve(&mut self, start: u64, end: u64) {
        let mut out = Vec::with_capacity(self.reserved.len() + 1);
        for &(s, e) in &self.reserved {
            if e <= start || end <= s {
                out.push((s, e));
                continue;
            }
            if s < start {
                out.push((s, start));
            }
            if end < e {
                out.push((end, e));
            }
        }
        self.reserved = out;
    }

    /// Unmaps whatever pages of [start, end) are mapped.
    fn unmap_committed(&mut self, cpu: &mut dyn Cpu, start: u64, end: u64) -> Result<()> {
        let mut p = start;
        while p < end {
            if !cpu.is_mapped(p, GUEST_PAGE) {
                p += GUEST_PAGE;
                continue;
            }
            let run = p;
            while p < end && cpu.is_mapped(p, GUEST_PAGE) {
                p += GUEST_PAGE;
            }
            cpu.unmap(run, p - run)?;
        }
        Ok(())
    }

    /// Maps whatever pages of [start, end) are not mapped yet.
    fn commit_missing(&mut self, cpu: &mut dyn Cpu, start: u64, end: u64) -> Result<()> {
        let mut p = start;
        while p < end {
            if cpu.is_mapped(p, GUEST_PAGE) {
                p += GUEST_PAGE;
                continue;
            }
            let run = p;
            while p < end && !cpu.is_mapped(p, GUEST_PAGE) {
                p += GUEST_PAGE;
            }
            cpu.map(run, p - run)?;
        }
        Ok(())
    }

    /// Runs `f` without the lock, so other guest threads (and host threads calling in) can run
    /// meanwhile; this thread's registers and runtime state are put back afterwards. `f` must
    /// not touch the runtime or guest memory. Without the lock held (tests that never start
    /// threads), `f` simply runs.
    pub fn unlocked<T>(&mut self, cpu: &mut dyn Cpu, f: impl FnOnce() -> T) -> T {
        unsafe { Self::unlocked_raw(self, cpu, f) }
    }

    /// The body of `unlocked`. It takes a raw pointer on purpose: other threads change the
    /// runtime while the lock is released, and a `&mut self` here would let the compiler assume
    /// they cannot (it then dropped the restore of `cur` as a store of an unchanged value).
    #[inline(never)]
    unsafe fn unlocked_raw<T>(this: *mut Runtime, cpu: &mut dyn Cpu, f: impl FnOnce() -> T) -> T {
        let gil = (*this).gil.clone();
        if !gil.held_by_me() {
            return f();
        }
        let ctx = cpu.save_context();
        PAUSED_SP.with(|s| s.borrow_mut().push(ctx.sp));
        struct Pop;
        impl Drop for Pop {
            fn drop(&mut self) {
                PAUSED_SP.with(|s| s.borrow_mut().pop());
            }
        }
        let _pop = Pop;
        let saved = (
            (*this).cur.clone(),
            (*this).depth,
            (*this).current,
            (*this).jni.env,
            std::mem::take(&mut (*this).jni.locals),
        );
        gil.release();
        let r = f();
        gil.acquire();
        let this = std::hint::black_box(this);
        (*this).cur = saved.0;
        (*this).depth = saved.1;
        (*this).current = saved.2;
        (*this).jni.env = saved.3;
        (*this).jni.locals = saved.4;
        cpu.load_context(&ctx);
        r
    }

    /// `clone(CLONE_VM | CLONE_THREAD, ...)`: starts a guest thread on a new host thread. It
    /// begins just past the `svc` with the parent's registers, x0 = 0 and the given stack/TLS.
    fn spawn_thread(&mut self, cpu: &mut dyn Cpu, a: [u64; 6], pc: u64) -> Result<u64> {
        const CLONE_SETTLS: u64 = 0x0008_0000;
        const CLONE_PARENT_SETTID: u64 = 0x0010_0000;
        const CLONE_CHILD_CLEARTID: u64 = 0x0020_0000;
        const CLONE_CHILD_SETTID: u64 = 0x0100_0000;
        let (flags, stack, ptid, tls, ctid) = (a[0], a[1], a[2], a[3], a[4]);
        if !cpu.supports_threads() {
            self.warn_once("clone-thread", || "this CPU backend cannot run guest threads; clone fails with EAGAIN".into());
            return Ok((0u64).wrapping_sub(11));
        }
        let tid = self.new_tid();
        if flags & CLONE_PARENT_SETTID != 0 {
            cpu.write_u32(ptid, tid)?;
        }
        if flags & CLONE_CHILD_SETTID != 0 {
            cpu.write_u32(ctid, tid)?;
        }
        let mut ctx = cpu.save_context();
        ctx.x[0] = 0;
        ctx.pc = pc + 4;
        if stack != 0 {
            ctx.sp = stack;
        }
        if flags & CLONE_SETTLS != 0 {
            ctx.tpidr = tls;
        }
        let thread = GuestThread {
            tid,
            tls: ctx.tpidr,
            stack_top: ctx.sp,
            clear_tid: if flags & CLONE_CHILD_CLEARTID != 0 { ctid } else { 0 },
            spawned: true,
        };
        if self.verbose {
            eprintln!("[native] thread {tid} starts at {} (sp {:#x})", self.describe(ctx.pc), ctx.sp);
        }
        let task = SpawnedThread {
            rt: self as *mut Runtime,
            cpu: unsafe { std::mem::transmute::<*mut dyn Cpu, *mut (dyn Cpu + 'static)>(cpu as *mut dyn Cpu) },
            ctx,
            thread,
        };
        self.live_threads.fetch_add(1, std::sync::atomic::Ordering::SeqCst);
        std::thread::Builder::new()
            .name(format!("guest-{tid}"))
            .stack_size(8 << 20)
            .spawn(move || task.run())
            .map_err(|e| crate::cpu::CpuError(format!("cannot start a host thread: {e}")))?;
        Ok(tid as u64)
    }

    /// futex(2) for guest threads. Waiting gives up the lock; the check of the futex word and
    /// the registration as a waiter happen under it, so no wake can slip in between.
    fn futex(&mut self, cpu: &mut dyn Cpu, a: [u64; 6]) -> Result<u64> {
        const FUTEX_WAIT: u64 = 0;
        const FUTEX_WAKE: u64 = 1;
        const FUTEX_REQUEUE: u64 = 3;
        const FUTEX_CMP_REQUEUE: u64 = 4;
        const FUTEX_WAIT_BITSET: u64 = 9;
        const FUTEX_WAKE_BITSET: u64 = 10;
        const FUTEX_CLOCK_REALTIME: u64 = 256;
        let fail = |errno: u64| Ok((0u64).wrapping_sub(errno));
        let addr = a[0];
        let op = a[1] & 127;
        if self.verbose {
            let word = cpu.read_u32(addr).unwrap_or(0);
            eprintln!("[native] t{} ({:?}) futex({addr:#x}={word:#x}, op {op}, {:#x}, {:#x})", self.cur.tid, std::thread::current().name(), a[2], a[3]);
        }
        match op {
            FUTEX_WAIT | FUTEX_WAIT_BITSET => {
                if cpu.read_u32(addr)? != a[2] as u32 {
                    return fail(11); // EAGAIN
                }
                let bitset = if op == FUTEX_WAIT_BITSET { a[5] as u32 } else { u32::MAX };
                let deadline = if a[3] == 0 {
                    None
                } else {
                    let secs = cpu.read_u64(a[3])?;
                    let nanos = cpu.read_u64(a[3] + 8)?.min(999_999_999);
                    let t = std::time::Duration::new(secs, nanos as u32);
                    let now = std::time::Instant::now();
                    if op == FUTEX_WAIT {
                        Some(now + t)
                    } else {
                        // Absolute, on CLOCK_REALTIME or CLOCK_MONOTONIC as clock_gettime reports them.
                        let clock = if a[1] & FUTEX_CLOCK_REALTIME != 0 {
                            std::time::SystemTime::now().duration_since(std::time::UNIX_EPOCH).unwrap_or_default()
                        } else {
                            monotonic()
                        };
                        Some(now + t.saturating_sub(clock))
                    }
                };
                if deadline.is_none() && self.live_threads.load(std::sync::atomic::Ordering::SeqCst) == 0 && !self.cur.spawned {
                    // Nobody else runs guest code that could wake this thread; waiting would
                    // hang the caller for good. Report an interrupted wait, as before threads.
                    return fail(4);
                }
                let w = Arc::new(FutexWaiter::new(bitset));
                self.futexes.entry(addr).or_default().push(w.clone());
                let woken = self.unlocked(cpu, || w.wait(deadline));
                if woken {
                    Ok(0)
                } else {
                    if let Some(list) = self.futexes.get_mut(&addr) {
                        list.retain(|x| !Arc::ptr_eq(x, &w));
                    }
                    fail(110) // ETIMEDOUT
                }
            }
            FUTEX_WAKE | FUTEX_WAKE_BITSET => {
                let bitset = if op == FUTEX_WAKE_BITSET { a[5] as u32 } else { u32::MAX };
                Ok(self.futex_wake(addr, a[2] as u32 as usize, bitset) as u64)
            }
            FUTEX_REQUEUE | FUTEX_CMP_REQUEUE => {
                if op == FUTEX_CMP_REQUEUE && cpu.read_u32(addr)? != a[5] as u32 {
                    return fail(11);
                }
                let woken = self.futex_wake(addr, a[2] as u32 as usize, u32::MAX);
                let limit = a[3] as u32 as usize;
                let moved: Vec<_> = match self.futexes.get_mut(&addr) {
                    Some(list) => {
                        let n = limit.min(list.len());
                        list.drain(..n).collect()
                    }
                    None => Vec::new(),
                };
                let n = moved.len();
                self.futexes.entry(a[4]).or_default().extend(moved);
                Ok((woken + n) as u64)
            }
            _ => fail(38),
        }
    }

    fn futex_wake(&mut self, addr: u64, max: usize, bitset: u32) -> usize {
        let Some(list) = self.futexes.get_mut(&addr) else { return 0 };
        let mut n = 0;
        list.retain(|w| {
            if n < max && w.bitset & bitset != 0 {
                w.wake();
                n += 1;
                false
            } else {
                true
            }
        });
        if list.is_empty() {
            self.futexes.remove(&addr);
        }
        n
    }

    /// The end of a spawned thread: CLONE_CHILD_CLEARTID wakes whoever joins it.
    fn finish_thread(&mut self, cpu: &mut dyn Cpu) {
        let ctid = self.cur.clear_tid;
        if ctid != 0 && cpu.write_u32(ctid, 0).is_ok() {
            self.futex_wake(ctid, usize::MAX, u32::MAX);
        }
        self.live_threads.fetch_sub(1, std::sync::atomic::Ordering::SeqCst);
    }

    /// Sleeps without holding the lock.
    pub fn sleep(&mut self, cpu: &mut dyn Cpu, d: std::time::Duration) {
        self.unlocked(cpu, || std::thread::sleep(d));
    }

    /// Bump-allocates static guest data (never freed).
    pub fn alloc_data(&mut self, size: u64, align: u64) -> u64 {
        let a = (self.data_top + align - 1) & !(align - 1);
        self.data_top = a + size;
        assert!(self.data_top <= DATA_BASE + DATA_SIZE, "guest data area full");
        a
    }

    /// Adds a host function and returns the guest address of its stub.
    pub fn add_stub(&mut self, cpu: &mut dyn Cpu, name: &str, f: HleFn) -> Result<u64> {
        let idx = self.hle.len();
        let addr = STUB_BASE + idx as u64 * 8;
        if addr + 8 > STUB_BASE + STUB_SIZE {
            return err("too many host functions");
        }
        cpu.write(addr, &stub_code())?;
        self.hle.push(Hle { name: name.to_string(), f });
        Ok(addr)
    }

    /// Adds an exported libc-style function.
    pub fn export(&mut self, cpu: &mut dyn Cpu, name: &str, f: HleFn) -> Result<u64> {
        let addr = self.add_stub(cpu, name, f)?;
        self.hle_by_name.insert(name.to_string(), addr);
        Ok(addr)
    }

    /// Like `export`, and it also takes the place of a loaded library's function of that name.
    pub fn export_override(&mut self, cpu: &mut dyn Cpu, name: &str, f: HleFn) -> Result<u64> {
        self.overrides.insert(name.to_string());
        self.export(cpu, name, f)
    }

    pub fn warn_once(&mut self, key: &str, msg: impl FnOnce() -> String) {
        if self.warned.insert(key.to_string()) {
            eprintln!("[native] {}", msg());
        }
    }

    /// Resolves an imported symbol: loaded libraries first, then host functions and data.
    pub fn resolve(&mut self, cpu: &mut dyn Cpu, name: &str, weak: bool) -> Result<u64> {
        if self.verbose && name == "__cxa_pure_virtual" {
            return self.export(cpu, name, pure_virtual_called);
        }
        if self.overrides.contains(name) {
            if let Some(&a) = self.hle_by_name.get(name) {
                return Ok(a);
            }
        }
        for lib in &self.libs {
            if let Some(&a) = lib.exports.get(name) {
                return Ok(a);
            }
        }
        if let Some(&a) = self.hle_by_name.get(name) {
            return Ok(a);
        }
        if let Some(&a) = self.data_syms.get(name) {
            return Ok(a);
        }
        if let Some(a) = crate::gl::resolve(self, cpu, name)? {
            return Ok(a);
        }
        if weak {
            return Ok(0);
        }
        // Unknown function: a stub that reports the call, so missing pieces show up by name.
        self.export(cpu, name, missing)
    }

    pub fn lib_by_name(&self, name: &str) -> Option<&Lib> {
        self.libs.iter().find(|l| l.name == name)
    }

    /// "libfoo.so+0x1234" for a guest address, for error messages.
    pub fn describe(&self, addr: u64) -> String {
        if addr >= STUB_BASE && addr < STUB_BASE + STUB_SIZE {
            let i = ((addr - STUB_BASE) / 8) as usize;
            if let Some(h) = self.hle.get(i) {
                return format!("<{}>", h.name);
            }
        }
        for l in &self.libs {
            if addr >= l.base && addr < l.base + l.size {
                return format!("{}+{:#x}", l.name, addr - l.bias);
            }
        }
        format!("{addr:#x}")
    }

    /// Loads a library file (and the non-system libraries it needs from the same folder), runs
    /// its initializers and JNI_OnLoad.
    ///
    /// Like Android's linker, the whole group is mapped and relocated before any constructor
    /// runs: a dependency's constructor can call into a symbol the library itself exports
    /// (libmmkv's libc++ does), and that code must already be relocated.
    pub fn load_library(&mut self, cpu: &mut dyn Cpu, path: &Path) -> Result<()> {
        let mut linked = Vec::new();
        self.link_library(cpu, path, &mut linked)?;
        for l in linked {
            self.initialize_library(cpu, l)?;
        }
        Ok(())
    }

    /// Maps and relocates a library and its dependencies; `linked` gets them dependencies first.
    fn link_library(&mut self, cpu: &mut dyn Cpu, path: &Path, linked: &mut Vec<Linked>) -> Result<()> {
        let name = path.file_name().map(|n| n.to_string_lossy().into_owned()).unwrap_or_default();
        if self.lib_by_name(&name).is_some() {
            return Ok(());
        }
        let bytes = std::fs::read(path).or_else(|e| err(format!("cannot read {}: {e}", path.display())))?;
        let dir: PathBuf = path.parent().map(Path::to_path_buf).unwrap_or_default();
        if !self.lib_dirs.contains(&dir) {
            self.lib_dirs.push(dir.clone());
        }

        let size = elf::image_size(&bytes)?;
        let base = self.next_lib;
        self.next_lib = elf::page_up(base + size + 0x10000);
        let (mut lib, relocs) = elf::load(cpu, &bytes, &name, base)?;
        let shown = path.to_string_lossy().replace('\\', "/");
        let root = self.fs_root.canonicalize().ok();
        let host = path.canonicalize().ok();
        if let Some(rel) = root.as_ref().zip(host.as_ref()).and_then(|(r, h)| h.strip_prefix(r).ok()) {
            lib.path = format!("/{}", rel.to_string_lossy().replace('\\', "/"));
        } else if shown.starts_with('/') {
            lib.path = shown; // already a guest path ("\data\app\<pkg>\lib\arm64\libfoo.so")
        }
        let needed = lib.needed.clone();
        let (init, init_array, jni_onload) = (lib.init, lib.init_array, lib.exports.get("JNI_OnLoad").copied());
        let bias = lib.bias;
        // Publish exports before descending into dependencies. Android's core libraries can
        // refer to each other's symbols, and the library image is already mapped at this point.
        self.libs.push(lib);
        if self.verbose {
            eprintln!("[native] {name} at {base:#x} (+{size:#x}), needs {needed:?}");
        }
        for dep in &needed {
            if SYSTEM_LIBS.contains(&dep.as_str()) || self.lib_by_name(dep).is_some() {
                continue;
            }
            let local = dir.join(dep);
            let system = self.fs_root.join("system/lib64").join(dep);
            let p = if local.is_file() { local } else { system };
            if !p.is_file() { return err(format!("{name} needs {dep}, not found beside the library or in /system/lib64")); }
            self.link_library(cpu, &p, linked)?;
        }
        for r in relocs {
            self.relocate(cpu, &name, bias, &r)?;
        }
        linked.push(Linked { name, init, init_array, jni_onload, bias });
        Ok(())
    }

    /// Runs a linked library's initializers, then its JNI_OnLoad.
    fn initialize_library(&mut self, cpu: &mut dyn Cpu, l: Linked) -> Result<()> {
        let Linked { name, init, init_array, jni_onload, bias } = l;

        // libc's constructors take their argument block from the main thread's TLS (see `new`)
        // and set libc up for that thread, so they run as it whichever host thread loads the
        // first library (Flutter's worker, which has an identity of its own).
        let own_tls = self.cur.tls;
        let main_tls = self.main_thread.as_ref().map_or(own_tls, |m| m.tls);
        if name == "libc.so" {
            self.cur.tls = main_tls;
            cpu.set_tpidr(main_tls);
        }
        let r = self.run_initializers(cpu, &name, init, init_array);
        if self.cur.tls != own_tls {
            self.cur.tls = own_tls;
            cpu.set_tpidr(own_tls);
        }
        r?;
        // A library that decrypted its own symbol names during its initializers: read them
        // again, the way Android's dlsym would find them now.
        let mut jni_onload = jni_onload;
        if let Some(i) = self.libs.iter().position(|l| l.name == name) {
            if let Some((symtab, count, strtab, strsz)) = self.libs[i].rescan {
                let exports = read_exports(cpu, symtab, count, strtab, strsz, bias)?;
                if self.verbose {
                    eprintln!("[native] {name}: {} export(s) after its initializers", exports.len());
                }
                jni_onload = exports.get("JNI_OnLoad").copied().or(jni_onload);
                self.libs[i].exports = exports;
            }
        }
        if let Some(f) = jni_onload.filter(|_| !self.skip_jni_onload) {
            let vm = self.jni.vm_addr;
            let version = self.call(cpu, f, &[vm, 0])? as i32;
            if self.verbose {
                eprintln!("[native] {name}: JNI_OnLoad returned {version:#x}");
            }
        }
        Ok(())
    }

    /// DT_INIT, then DT_INIT_ARRAY.
    fn run_initializers(&mut self, cpu: &mut dyn Cpu, name: &str, init: Option<u64>, init_array: (u64, usize)) -> Result<()> {
        if let Some(f) = init {
            if self.verbose { eprintln!("[native] DT_INIT {name} at {}", self.describe(f)); }
            self.call(cpu, f, &[0, 0, 0])?;
        }
        for i in 0..init_array.1 {
            let f = cpu.read_u64(init_array.0 + i as u64 * 8)?;
            if f != 0 && f != u64::MAX {
                if self.verbose { eprintln!("[native] DT_INIT_ARRAY {name}[{i}] = {f:#x} ({})", self.describe(f)); }
                self.call(cpu, f, &[0, 0, 0])?;
            }
        }
        Ok(())
    }

    fn relocate(&mut self, cpu: &mut dyn Cpu, lib: &str, bias: u64, r: &elf::Reloc) -> Result<()> {
        let sym = |rt: &mut Runtime, cpu: &mut dyn Cpu| rt.resolve(cpu, &r.sym, r.weak);
        let value = match r.kind {
            elf::RELR_IMPLICIT => cpu.read_u64(r.offset)?.wrapping_add(bias),
            elf::R_AARCH64_RELATIVE => bias.wrapping_add(r.addend as u64),
            elf::R_AARCH64_ABS64 | elf::R_AARCH64_GLOB_DAT | elf::R_AARCH64_JUMP_SLOT => {
                let s = sym(self, cpu)?;
                if s == 0 { 0 } else { s.wrapping_add(r.addend as u64) }
            }
            0 => return Ok(()),
            k => {
                self.warn_once(&format!("reloc{k}"), || format!("{lib}: relocation type {k} not supported ({})", r.sym));
                return Ok(());
            }
        };
        if self.verbose {
            if let Some(l) = self.lib_by_name(lib) {
                let (start, count) = l.init_array;
                if r.offset >= start && r.offset < start + count as u64 * 8 {
                    eprintln!("[native] relocation {lib}+{:#x}: kind={} addend={:#x} sym={} -> {value:#x}", r.offset - l.bias, r.kind, r.addend, r.sym);
                }
            }
        }
        cpu.write_u64(r.offset, value)
    }

    /// Calls a guest function with integer/pointer arguments; returns x0.
    pub fn call(&mut self, cpu: &mut dyn Cpu, f: u64, args: &[u64]) -> Result<u64> {
        let (gr, stack): (Vec<u64>, Vec<u64>) =
            (args.iter().take(8).copied().collect(), args.iter().skip(8).copied().collect());
        Ok(self.call_full(cpu, f, &gr, &[], &stack)?.0)
    }

    /// Calls a guest function: `gr` go to x0.., `vr` to d0.., `stack` are 8-byte stack slots.
    /// Returns (x0, d0). Registers are restored afterwards, so this works from inside traps.
    pub fn call_full(&mut self, cpu: &mut dyn Cpu, f: u64, gr: &[u64], vr: &[u64], stack: &[u64]) -> Result<(u64, u64)> {
        let saved_x: Vec<u64> = if self.depth > 0 { (0..31).map(|i| cpu.x(i)).collect() } else { Vec::new() };
        let saved_d: Vec<u64> = if self.depth > 0 { (0..32).map(|i| cpu.d(i)).collect() } else { Vec::new() };
        let saved_sp = cpu.sp();
        if self.depth == 0 {
            cpu.set_tpidr(self.cur.tls);
        }
        let top = if self.depth > 0 { (saved_sp - 128) & !15 } else { self.cur.stack_top - 64 };
        let sp = (top - stack.len() as u64 * 8) & !15;
        for (i, v) in stack.iter().enumerate() {
            cpu.write_u64(sp + i as u64 * 8, *v)?;
        }
        cpu.set_sp(sp);
        for (i, v) in gr.iter().enumerate() {
            cpu.set_x(i, *v);
        }
        for (i, v) in vr.iter().enumerate() {
            cpu.set_d(i, *v);
        }
        cpu.set_x(29, 0);
        cpu.set_x(30, RET_ADDR);
        self.depth += 1;
        let r = cpu.run(f, RET_ADDR, self);
        self.depth -= 1;
        let result = (cpu.x(0), cpu.d(0));
        if !saved_x.is_empty() {
            for (i, v) in saved_x.iter().enumerate() {
                cpu.set_x(i, *v);
            }
            for (i, v) in saved_d.iter().enumerate() {
                cpu.set_d(i, *v);
            }
        }
        cpu.set_sp(saved_sp);
        r.map_err(|e| {
            let pc = cpu.pc();
            let lr = cpu.x(30);
            let regs = if self.verbose {
                (0..31).map(|i| format!("{}x{i}={:#x}", if i % 4 == 0 { "\n   " } else { " " }, cpu.x(i))).collect::<String>()
            } else {
                String::new()
            };
            crate::cpu::CpuError(format!("{e}\n  in {} (lr {}){}{regs}", self.describe(pc), self.describe(lr), self.backtrace(cpu)))
        })?;
        Ok(result)
    }

    /// Handles the Linux AArch64 syscall ABI (number in x8, arguments in x0..x5).
    /// This wrapper exists only to feed the traffic report; the bodies live in `dispatch`.
    fn syscall(&mut self, cpu: &mut dyn Cpu, pc: u64) -> Result<u64> {
        let a = [cpu.x(0), cpu.x(1), cpu.x(2), cpu.x(3), cpu.x(4), cpu.x(5)];
        let nr = cpu.x(8) as u32;
        let result = self.dispatch(nr, a, cpu, pc)?;
        // Mappings for /proc/self/maps (see write_proc_maps).
        if result < (-4095i64) as u64 {
            let rounded = |len: u64| len.saturating_add(GUEST_PAGE - 1) & !(GUEST_PAGE - 1);
            match nr {
                222 => self.vmas.set(result, result.saturating_add(rounded(a[1])), Some(a[2] as u32), true),
                215 => self.vmas.set(a[0], a[0].saturating_add(rounded(a[1])), None, true),
                226 => self.vmas.set(a[0], a[0].saturating_add(rounded(a[1])), Some(a[2] as u32), false),
                _ => {}
            }
        }
        if self.syscall_log.enabled() {
            let caller = self.describe(cpu.x(30));
            self.syscall_log.record(nr, a, result as i64, &caller);
        }
        Ok(result)
    }

    /// The syscall bodies. The current shim supports anonymous memory, files under the guest
    /// root, and basic process/time queries.
    pub(crate) fn dispatch(&mut self, nr: u32, a: [u64; 6], cpu: &mut dyn Cpu, pc: u64) -> Result<u64> {
        if let Some(r) = self.special_syscall(nr, a, cpu)? {
            return Ok(r);
        }
        let fail = |errno: u64| (0u64).wrapping_sub(errno);
        Ok(match nr {
            113 => { // clock_gettime(clockid, timespec*)
                let d = if a[0] == 0 {
                    std::time::SystemTime::now().duration_since(std::time::UNIX_EPOCH).unwrap_or_default()
                } else {
                    monotonic()
                };
                cpu.write_u64(a[1], d.as_secs())?;
                cpu.write_u64(a[1] + 8, d.subsec_nanos() as u64)?;
                0
            }
            160 => fail(38), // uname: utsname is not populated yet
            169 => { // gettimeofday(timeval*, timezone*)
                // struct timeval on arm64 is two 64-bit longs, unlike the 32-bit-userland layout
                // the name suggests. libsqlite3x stalled inside PRAGMA journal_mode without it.
                if a[0] != 0 {
                    let d = std::time::SystemTime::now()
                        .duration_since(std::time::UNIX_EPOCH)
                        .unwrap_or_default();
                    cpu.write_u64(a[0], d.as_secs())?;
                    cpu.write_u64(a[0] + 8, d.subsec_micros() as u64)?;
                }
                // The timezone argument is obsolete and always passed as NULL.
                0
            }
            25 => { // fcntl(fd, cmd, arg) -- POSIX record locks
                // SQLite locks its database file through fcntl. There is one guest process writing
                // to one host file, so no lock can ever conflict and the lock calls report success.
                let fd = a[0] as i32;
                let cmd = a[1] as i32;
                if !self.files.contains_key(&fd) {
                    fail(9)
                } else {
                    match cmd {
                        1 | 2 | 4 => 0,   // F_GETFD / F_SETFD / F_SETFL
                        3 => 2,           // F_GETFL: O_RDWR
                        5 => {            // F_GETLK
                            // struct flock64 on arm64: short l_type, short l_whence, then l_start
                            // at 8, l_len at 16, l_pid at 24. Only l_type matters to the caller:
                            // F_UNLCK (2) says nobody holds the region. Leaving it untouched made
                            // SQLite read whatever the guest stack held, conclude a write lock was
                            // held, and back off 89 times before failing with SQLITE_PROTOCOL.
                            if a[2] != 0 {
                                cpu.write(a[2], &2u16.to_le_bytes())?; // l_type = F_UNLCK
                                cpu.write(a[2] + 24, &0i32.to_le_bytes())?; // l_pid = 0
                            }
                            0
                        }
                        // F_SETLK / F_SETLKW and their open-file-description variants
                        6 | 7 | 37 | 38 => 0,
                        _ => fail(22),
                    }
                }
            }
            32 => { // flock(fd, operation)
                // Every guest descriptor is one host handle in one process, so a lock can only
                // ever conflict with its own owner: report success, like a single-process device.
                // MMKV's InterProcessLock takes ENOSYS as "no locking available" and logs an
                // error on every open (40 times per start of NetEase Cloud Music).
                let fd = a[0] as i32;
                if a[1] as u32 & 8 != 0 { // LOCK_UN
                    0
                } else if self.files.contains_key(&fd) || self.io.lock().fds.contains_key(&fd) {
                    0
                } else {
                    fail(9) // EBADF
                }
            }

            29 => { // ioctl(fd, request, arg)
                // A database probing for sector size or a terminal asking for its geometry has
                // to see ENOTTY when there is no answer, which is what a real device does. The
                // pty requests are the exception: they are the contract Termux's libtermux.so
                // uses to name and size the terminal it just opened at /dev/ptmx.
                let request = a[1] as u32;
                match request {
                    0x8004_5430 => { // TIOCGPTN: the pty index behind a /dev/ptmx descriptor
                        if a[2] != 0 { cpu.write_u32(a[2], 0)?; }
                        0
                    }
                    0x4004_5431 => 0, // TIOCSPTLCK: unlock a pty that was never locked
                    0x5413 => {       // TIOCGWINSZ: struct winsize { rows, cols, xpixel, ypixel }
                        if a[2] != 0 {
                            cpu.write(a[2], &[24, 0, 80, 0, 0, 0, 0, 0])?;
                        }
                        0
                    }
                    0x5414 => 0, // TIOCSWINSZ: the terminal model does not resize
                    0x540e => 0, // TIOCSCTTY: there is no session to steal
                    _ => fail(25),
                }
            }
            220 if a[0] & 0x1_0100 == 0x1_0100 => self.spawn_thread(cpu, a, pc)?, // clone(CLONE_VM | CLONE_THREAD)
            220 => { // clone: Termux forks to run its shell
                // A forked child would need its own execution context, which the runtime does
                // not have yet. Reporting a pid keeps the parent on its path and leaves the
                // child branch unentered, which is exactly the branch that would exec a shell.
                self.forked += 1;
                std::process::id() as u64 * 100 + self.forked
            }
            260 => { // wait4(pid, status, options, rusage)
                // Every pid clone handed out names a child that never exits, so a non-blocking
                // wait reports that something is still running instead of "no such child".
                if a[2] & 1 != 0 { 0 } else { fail(10) } // WNOHANG / ECHILD
            }
            129 => 0, // kill: the pids are bookkeeping only, nothing to signal
            131 => { // tgkill(tgid, tid, sig): bionic's abort() signals its own thread
                let ours = std::process::id() as u64;
                if a[0] == ours && (a[1] == ours || a[1] == self.cur.tid as u64) && matches!(a[2], 6 | 9 | 11) {
                    // SIGABRT / SIGKILL / SIGSEGV to ourselves would end the process. Unwind
                    // the native call instead, so the app crashes as a Java exception rather
                    // than spinning on in a library that already gave up (Flutter's FATAL).
                    return err(format!("native code raised signal {} at {}", a[2], self.describe(pc)));
                }
                // A thread signalling itself with a handler installed: run the handler now, as
                // the kernel would on the way back from this syscall. Hardened libraries test for
                // a debugger this way (libnesec.so: SIGTRAP handler, then tgkill(self, SIGTRAP);
                // under a debugger the handler never runs).
                if a[0] == ours && a[1] == self.cur.tid as u64 {
                    if let Some(r) = self.deliver_to_self(cpu, a[2])? {
                        return Ok(r);
                    }
                }
                let me = self.cur.tid;
                self.warn_once(&format!("tgkill{}", a[2]), || format!("tgkill({}, {}, {}) from thread {me} ignored", a[0], a[1], a[2]));
                0
            }
            // getppid: an app's parent is zygote64. Hardened libraries read /proc/<ppid>/cmdline
            // to make sure (open_guest_file answers for that pid).
            173 => ZYGOTE_PID,
            93 if self.cur.spawned => { // exit: ends only this thread
                self.thread_exiting = true;
                return err("thread exit");
            }
            93 | 94 => { // exit / exit_group: the guest wants to terminate the process
                return err(format!("native code called exit({}) at {} (lr {}){}", a[0] as i32, self.describe(pc), self.describe(cpu.x(30)), self.backtrace(cpu)));
            }
            172 => std::process::id() as u64, // getpid
            178 => self.cur.tid as u64,       // gettid
            96 => { // set_tid_address(tidptr)
                self.cur.clear_tid = a[0];
                self.cur.tid as u64
            }
            132 => { // sigaltstack(ss, old_ss): signals are never delivered, so no stack is used
                if a[1] != 0 {
                    cpu.write(a[1], &[0u8; 24])?;
                    cpu.write_u32(a[1] + 8, 2)?; // SS_DISABLE
                }
                0
            }
            278 => { // getrandom(buf, len, flags)
                let len = (a[1] as usize).min(1 << 20);
                let mut out = Vec::with_capacity(len + 8);
                use std::hash::{BuildHasher, Hasher};
                let mut h = std::collections::hash_map::RandomState::new().build_hasher();
                while out.len() < len {
                    h.write_usize(out.len());
                    out.extend_from_slice(&h.finish().to_le_bytes());
                }
                cpu.write(a[0], &out[..len])?;
                len as u64
            }
            140 | 141 => 0, // setpriority / getpriority: scheduling hints only
            163 | 261 => { // getrlimit(resource, rlim) / prlimit64(pid, resource, new, old)
                let (resource, out) = if nr == 163 { (a[0], a[1]) } else { (a[1], a[3]) };
                let (cur, max) = match resource {
                    3 => (8 << 20, u64::MAX),  // RLIMIT_STACK
                    7 => (4096, 4096),         // RLIMIT_NOFILE
                    _ => (u64::MAX, u64::MAX), // RLIM_INFINITY
                };
                if out != 0 {
                    cpu.write_u64(out, cur)?;
                    cpu.write_u64(out + 8, max)?;
                }
                0
            }
            99 => 0, // set_robust_list: robust futexes only matter when a thread dies holding a lock
            174 | 175 => 10000, // getuid / geteuid
            176 | 177 => 10000, // getgid / getegid
            214 => { // brk
                let requested = a[0];
                if requested >= SYSCALL_BRK_BASE && requested < SYSCALL_BRK_LIMIT {
                    let end = (requested + GUEST_PAGE - 1) & !(GUEST_PAGE - 1);
                    if end > self.syscall_brk_mapped {
                        let size = end - self.syscall_brk_mapped;
                        if cpu.map(self.syscall_brk_mapped, size).is_ok() {
                            self.syscall_brk_mapped = end;
                            self.syscall_brk = requested;
                        }
                    } else {
                        self.syscall_brk = requested;
                    }
                }
                self.syscall_brk
            }
            215 => { // munmap(addr, length)
                let len = a[1];
                if len == 0 || a[0] & (GUEST_PAGE - 1) != 0 {
                    fail(22)
                } else {
                    let size = len.checked_add(GUEST_PAGE - 1).map(|n| n & !(GUEST_PAGE - 1));
                    match size.filter(|&n| n != 0) {
                        None => fail(22),
                        Some(size) => {
                            // Shared pages go back to the file before the memory disappears.
                            let end = a[0] + size;
                            if let Err(e) = self.flush_shared(cpu, a[0], end) {
                                return Ok(fail(io_errno(&e)));
                            }
                            self.shared_maps.retain(|m| !(m.addr >= a[0] && m.addr + m.size <= end));
                            if self.overlaps_reservation(a[0], end) {
                                self.unreserve(a[0], end);
                                match self.unmap_committed(cpu, a[0], end) {
                                    Ok(()) => 0,
                                    Err(_) => fail(22),
                                }
                            } else {
                                match cpu.unmap(a[0], size) {
                                    Ok(()) => 0,
                                    Err(_) => fail(22),
                                }
                            }
                        }
                    }
                }
            }
            222 => { // mmap(addr, length, prot, flags, fd, offset)
                let len = a[1];
                let flags = a[3];
                let anonymous = flags & 0x20 != 0;
                let map_type = flags & 3;
                let prot = a[2] as u32;
                let rounded = len.checked_add(GUEST_PAGE - 1).map(|n| n & !(GUEST_PAGE - 1)).unwrap_or(0);
                if len == 0 || !matches!(map_type, 1 | 2) || a[5] & (GUEST_PAGE - 1) != 0 || a[2] & !7 != 0 {
                    fail(22)
                } else if flags & 0x10 != 0 {
                    // MAP_FIXED: only inside a reservation (commit or decommit pages of it) or over
                    // pages already mapped, never where the allocator may later put something else.
                    let (start, end) = (a[0], a[0].saturating_add(rounded));
                    // A file may be mapped this way too: libnesec.so reserves a range, then maps
                    // its own .so file over it piece by piece (MAP_PRIVATE|MAP_FIXED, RWX).
                    let contents = if anonymous || start & (GUEST_PAGE - 1) != 0 {
                        Ok(Vec::new())
                    } else {
                        self.read_mapping_file(a[4] as i32, a[5], rounded as usize)
                    };
                    if start & (GUEST_PAGE - 1) != 0 || end > crate::cpu::GUEST_SPACE {
                        fail(22)
                    } else if !self.in_reservation(start, end) && !cpu.is_mapped(start, rounded) {
                        fail(12)
                    } else if let Err(e) = &contents {
                        fail(io_errno(e))
                    } else {
                        let contents = contents.unwrap_or_default();
                        let done = self.unmap_committed(cpu, start, end).and_then(|_| {
                            if prot != 0 || !anonymous {
                                cpu.map(start, rounded)?;
                                if !contents.is_empty() {
                                    cpu.write(start, &contents)?;
                                }
                                cpu.protect(start, rounded, prot)?;
                            }
                            Ok(())
                        });
                        if done.is_ok() && !anonymous && map_type == 1 {
                            self.shared_maps.push(SharedMapping {
                                addr: start,
                                size: rounded,
                                fd: a[4] as i32,
                                offset: a[5],
                                writable: prot & 2 != 0,
                            });
                        }
                        if done.is_ok() { start } else { fail(12) }
                    }
                } else if anonymous && prot == 0 && rounded >= RESERVE_MIN {
                    let start = self.reserve_next;
                    match start.checked_add(rounded).filter(|&e| e <= crate::cpu::GUEST_SPACE) {
                        Some(end) => {
                            self.reserved.push((start, end));
                            self.reserve_next = end;
                            if self.verbose {
                                eprintln!("[native] mmap: reserved {start:#x}..{end:#x}");
                            }
                            start
                        }
                        None => fail(12),
                    }
                } else {
                    let size = len.checked_add(GUEST_PAGE - 1).map(|n| n & !(GUEST_PAGE - 1));
                    if let Some(size) = size.filter(|&n| n <= (256 << 20)) {
                        let hint = a[0];
                        let candidate = if hint >= SYSCALL_MMAP_BASE && hint & (GUEST_PAGE - 1) == 0 {
                            hint.max(self.syscall_mmap_next)
                        } else {
                            self.syscall_mmap_next
                        };
                        let end = candidate.checked_add(size);
                        if let Some(end) = end.filter(|end| *end <= (u32::MAX as u64 + 1)) {
                            let contents = if anonymous {
                                Ok(Vec::new())
                            } else {
                                self.read_mapping_file(a[4] as i32, a[5], size as usize)
                            };
                            match contents {
                                Err(e) => fail(io_errno(&e)),
                                Ok(contents) => match cpu.map(candidate, size) {
                                    Ok(()) => {
                                        let write_result = if contents.is_empty() { Ok(()) } else { cpu.write(candidate, &contents) };
                                        let protect_result = if write_result.is_ok() { cpu.protect(candidate, size, prot) } else { write_result };
                                        if protect_result.is_ok() {
                                            if !anonymous && map_type == 1 {
                                                self.shared_maps.push(SharedMapping {
                                                    addr: candidate,
                                                    size,
                                                    fd: a[4] as i32,
                                                    offset: a[5],
                                                    writable: prot & 2 != 0,
                                                });
                                            }
                                            self.syscall_mmap_next = end;
                                            candidate
                                        } else {
                                            let _ = cpu.unmap(candidate, size);
                                            fail(12)
                                        }
                                    }
                                    Err(_) => fail(12), // ENOMEM
                                }
                            }
                        } else {
                            fail(12)
                        }
                    } else {
                        fail(12)
                    }
                }
            }
            226 => { // mprotect(addr, length, prot)
                let len = a[1];
                let prot = a[2] as u32;
                if self.verbose {
                    eprintln!("[native] mprotect({:#x}, {len:#x}, {prot}) from {}", a[0], self.describe(cpu.save_context().x[30]));
                }
                if len == 0 || a[0] & (GUEST_PAGE - 1) != 0 || a[2] & !7 != 0 {
                    fail(22)
                } else {
                    let size = len.checked_add(GUEST_PAGE - 1).map(|n| n & !(GUEST_PAGE - 1));
                    match size.filter(|&n| n != 0) {
                        None => fail(22),
                        Some(n) => {
                            // Pages of a reservation come into being when they become accessible.
                            let end = a[0] + n;
                            if prot != 0 && self.in_reservation(a[0], end) && self.commit_missing(cpu, a[0], end).is_err() {
                                fail(12)
                            } else if self.in_reservation(a[0], end) && prot == 0 {
                                // Only the committed pages carry a protection.
                                let mut p = a[0];
                                while p < end {
                                    if cpu.is_mapped(p, GUEST_PAGE) {
                                        let _ = cpu.protect(p, GUEST_PAGE, 0);
                                    }
                                    p += GUEST_PAGE;
                                }
                                0
                            } else {
                                match cpu.protect(a[0], n, prot) {
                                    Ok(()) => 0,
                                    Err(_) => fail(22),
                                }
                            }
                        }
                    }
                }
            }
            227 => { // msync(addr, length, flags)
                // Only the shared file windows have anything to write back; the flags are
                // MS_ASYNC / MS_INVALIDATE / MS_SYNC and all of them end up in the same copy.
                if a[1] == 0 || a[0] & (GUEST_PAGE - 1) != 0 || a[2] & !7 != 0 {
                    fail(22)
                } else {
                    match a[0].checked_add(a[1]) {
                        Some(end) => match self.flush_shared(cpu, a[0], end) {
                            Ok(()) => 0,
                            Err(e) => fail(io_errno(&e)),
                        },
                        None => fail(22),
                    }
                }
            }
            233 => { // madvise(addr, length, advice)
                // MADV_DONTNEED is not advice for private anonymous memory: the pages read back
                // as zeros afterwards, and jemalloc counts on that (it purges freed runs this way
                // and hands them out again as calloc memory). Ignoring it once left font data in
                // a Dart class table. Everything else stays advisory.
                const MADV_DONTNEED: u64 = 4;
                if a[2] == MADV_DONTNEED && a[0] & (GUEST_PAGE - 1) == 0 {
                    let end = a[0].saturating_add(a[1].saturating_add(GUEST_PAGE - 1) & !(GUEST_PAGE - 1));
                    let zero = vec![0u8; GUEST_PAGE as usize];
                    let mut p = a[0];
                    while p < end {
                        let shared = self.shared_maps.iter().any(|m| m.addr <= p && p < m.addr + m.size);
                        if !shared && cpu.is_mapped(p, GUEST_PAGE) {
                            cpu.write(p, &zero)?;
                        }
                        p += GUEST_PAGE;
                    }
                }
                0
            }
            61 => { // getdents64(fd, dirp, count)
                let fd = a[0] as i32;
                if !self.dir_reads.contains_key(&fd) {
                    let listing = self.fd_paths.get(&fd).cloned()
                        .and_then(|g| self.guest_path(&g).ok())
                        .and_then(|p| std::fs::read_dir(p).ok());
                    match listing {
                        None => return Ok(fail(20)), // ENOTDIR
                        Some(rd) => {
                            let mut v = vec![(".".to_string(), true), ("..".to_string(), true)];
                            for e in rd.flatten() {
                                let is_dir = e.file_type().is_ok_and(|t| t.is_dir());
                                v.push((e.file_name().to_string_lossy().into_owned(), is_dir));
                            }
                            self.dir_reads.insert(fd, (v, 0));
                        }
                    }
                }
                let (entries, pos) = self.dir_reads.get_mut(&fd).unwrap();
                let mut out = Vec::new();
                while *pos < entries.len() {
                    let (name, is_dir) = &entries[*pos];
                    let reclen = (19 + name.len() + 1 + 7) & !7;
                    if out.len() + reclen > a[2] as usize {
                        break;
                    }
                    let mut rec = vec![0u8; reclen];
                    rec[0..8].copy_from_slice(&(*pos as u64 + 1).to_le_bytes()); // d_ino
                    rec[8..16].copy_from_slice(&(*pos as u64 + 1).to_le_bytes()); // d_off
                    rec[16..18].copy_from_slice(&(reclen as u16).to_le_bytes());
                    rec[18] = if *is_dir { 4 } else { 8 }; // DT_DIR / DT_REG
                    rec[19..19 + name.len()].copy_from_slice(name.as_bytes());
                    out.extend_from_slice(&rec);
                    *pos += 1;
                }
                if out.is_empty() && *pos < entries.len() {
                    fail(22)
                } else {
                    cpu.write(a[1], &out)?;
                    out.len() as u64
                }
            }
            23 | 24 => { // dup(fd) / dup3(fd, newfd, flags): files only
                let fd = a[0] as i32;
                match self.files.get(&fd).map(|f| f.try_clone()) {
                    None => fail(9),
                    Some(Err(e)) => fail(io_errno(&e)),
                    Some(Ok(copy)) => {
                        let new = if nr == 23 { self.alloc_fd() } else { a[1] as i32 };
                        if nr == 24 && new == fd {
                            fail(22)
                        } else {
                            let path = self.fd_paths.get(&fd).cloned();
                            self.files.insert(new, copy);
                            match path {
                                Some(p) => { self.fd_paths.insert(new, p); }
                                None => { self.fd_paths.remove(&new); }
                            }
                            new as u64
                        }
                    }
                }
            }
            124 => { // sched_yield: let another guest thread have the CPU
                if self.gil.contended() {
                    self.unlocked(cpu, std::thread::yield_now);
                }
                0
            }
            98 => self.futex(cpu, a)?,
            134 => { // rt_sigaction: retain dispositions; signal delivery is not emulated.
                if self.verbose && a[1] != 0 {
                    let handler = cpu.read_u64(a[1]).unwrap_or(0);
                    eprintln!("[native] rt_sigaction({}) handler {} from {}", a[0], self.describe(handler),
                        self.describe(cpu.save_context().x[30]));
                }
                const SIGKILL: u64 = 9;
                const SIGSTOP: u64 = 19;
                if !(1..=64).contains(&a[0]) || a[3] != 8 || matches!(a[0], SIGKILL | SIGSTOP) && a[1] != 0 {
                    fail(22)
                } else {
                    let old = self.signal_actions.get(&a[0]).copied().unwrap_or([0; 32]);
                    if a[2] != 0 { cpu.write(a[2], &old)?; }
                    if a[1] != 0 {
                        let mut action = [0; 32];
                        cpu.read(a[1], &mut action)?;
                        self.signal_actions.insert(a[0], action);
                    }
                    0
                }
            }
            135 => { // rt_sigprocmask: store the guest's single-thread signal mask.
                if a[3] != 8 || a[0] > 2 {
                    fail(22)
                } else {
                    if a[2] != 0 { cpu.write_u64(a[2], self.signal_mask)?; }
                    if a[1] != 0 {
                        let requested = cpu.read_u64(a[1])?;
                        self.signal_mask = match a[0] {
                            0 => self.signal_mask | requested,
                            1 => self.signal_mask & !requested,
                            2 => requested,
                            _ => unreachable!(),
                        };
                        self.signal_mask &= !(1 << (9 - 1)) & !(1 << (19 - 1));
                    }
                    0
                }
            }
            167 => { // PR_SET_VMA / PR_SET_VMA_ANON_NAME only changes diagnostic metadata.
                if a[0] == 0x5356_4d41 && a[1] == 0 { 0 } else { fail(22) }
            }
            66 => { // writev(fd, iovec*, count): bionic's logging and abort paths use it.
                let fd = a[0] as i32;
                let count = a[2];
                if count > 1024 {
                    fail(22)
                } else {
                    let mut total = 0u64;
                    let mut error = None;
                    for i in 0..count {
                        let base = cpu.read_u64(a[1] + i * 16)?;
                        let len = cpu.read_u64(a[1] + i * 16 + 8)?;
                        if len > 16 * 1024 * 1024 {
                            error = Some(22);
                            break;
                        }
                        let bytes = cpu.read_vec(base, len as usize)?;
                        if fd == 1 || fd == 2 {
                            print!("{}", String::from_utf8_lossy(&bytes));
                        } else if let Some(file) = self.files.get_mut(&fd) {
                            if let Err(e) = file.write_all(&bytes) {
                                error = Some(io_errno(&e));
                                break;
                            }
                        } else {
                            error = Some(9);
                            break;
                        }
                        total += len;
                    }
                    match error {
                        Some(errno) => fail(errno),
                        None => total,
                    }
                }
            }
            56 => { // openat(dirfd, pathname, flags, mode)
                let flags = a[2] as u32;
                let access = flags & 3;
                // AT_FDCWD is -100, and bionic's fortify wrappers pass it as a 32-bit immediate
                // (`mov w0, #-100`), which zero-extends to 0x0000_0000_ffff_ff9c. Comparing the
                // full 64-bit register rejects every such call as EBADF, which is what made
                // Termux's open("/dev/ptmx") fail.
                let path = cpu.read_string(a[1])?;
                let at = self.at_path(a[0], &path);
                if at.is_none() || access == 3 {
                    fail(if access == 3 { 22 } else { 9 }) // EINVAL / EBADF
                } else {
                    let guest = at.unwrap();
                    if self.verbose {
                        eprintln!("[native] openat {guest:?} flags={flags:#x}");
                    }
                    match self.open_guest_file(&guest, flags) {
                        Ok(fd) => fd as u64,
                        Err(e) => fail(io_errno(&e)),
                    }
                }
            }
            101 => { // nanosleep(req, rem)
                // SQLite backs off and retries when its locking protocol sees contention; without
                // this the retry loop cannot run and journal_mode reports SQLITE_PROTOCOL.
                let secs = cpu.read_u64(a[0])?;
                let nanos = cpu.read_u64(a[0] + 8)?;
                self.sleep(cpu, std::time::Duration::new(secs, nanos.min(999_999_999) as u32));
                if a[1] != 0 {
                    cpu.write_u64(a[1], 0)?;
                    cpu.write_u64(a[1] + 8, 0)?;
                }
                0
            }
            115 => { // clock_nanosleep(clock, flags, req, rem)
                let secs = cpu.read_u64(a[2])?;
                let nanos = cpu.read_u64(a[2] + 8)?.min(999_999_999);
                let t = std::time::Duration::new(secs, nanos as u32);
                let d = if a[1] & 1 != 0 { // TIMER_ABSTIME
                    let now = if a[0] == 0 {
                        std::time::SystemTime::now().duration_since(std::time::UNIX_EPOCH).unwrap_or_default()
                    } else {
                        monotonic()
                    };
                    t.saturating_sub(now)
                } else {
                    t
                };
                self.sleep(cpu, d);
                0
            }
            34 => { // mkdirat(dirfd, pathname, mode)
                let at = self.at_path(a[0], &cpu.read_string(a[1])?);
                if let Some(guest) = at {
                    match self.guest_path(&guest) {
                        Ok(path) => match std::fs::create_dir(&path) {
                            Ok(()) => 0,
                            Err(e) => fail(io_errno(&e)),
                        },
                        Err(e) => fail(io_errno(&e)),
                    }
                } else {
                    fail(9)
                }
            }
            35 => { // unlinkat(dirfd, pathname, flags)
                // SQLite removes its journal and its -wal/-shm companions this way; leaving it
                // unimplemented turned every commit into "disk I/O error".
                let flags = a[2] as u32;
                let at = self.at_path(a[0], &cpu.read_string(a[1])?);
                if at.is_none() {
                    fail(9)
                } else {
                    let guest = at.unwrap();
                    match self.guest_path(&guest) {
                        Ok(path) => {
                            let removed = if flags & 0x200 != 0 { // AT_REMOVEDIR
                                std::fs::remove_dir(&path)
                            } else {
                                std::fs::remove_file(&path)
                            };
                            match removed {
                                Ok(()) => 0,
                                Err(e) => fail(io_errno(&e)),
                            }
                        }
                        Err(e) => fail(io_errno(&e)),
                    }
                }
            }
            38 => { // renameat(olddirfd, oldname, newdirfd, newname)
                let from = self.at_path(a[0], &cpu.read_string(a[1])?);
                let to = self.at_path(a[2], &cpu.read_string(a[3])?);
                if from.is_none() || to.is_none() {
                    fail(9)
                } else {
                    let (from, to) = (from.unwrap(), to.unwrap());
                    match (self.guest_path(&from), self.guest_path(&to)) {
                        (Ok(from), Ok(to)) => match std::fs::rename(&from, &to) {
                            Ok(()) => 0,
                            Err(e) => fail(io_errno(&e)),
                        },
                        (Err(e), _) | (_, Err(e)) => fail(io_errno(&e)),
                    }
                }
            }
            81 | 82 => { // fsync / fdatasync(fd)
                // SQLite flushes this way after a schema change; without it the locale pragma
                // reports "Failed to change locale" and the connection never finishes opening.
                match self.files.get(&(a[0] as i32)) {
                    Some(file) => {
                        let flushed = if nr == 82 { file.sync_data() } else { file.sync_all() };
                        match flushed {
                            Ok(()) => 0,
                            Err(e) => fail(io_errno(&e)),
                        }
                    }
                    None => fail(9),
                }
            }
            57 => { // close(fd)
                let fd = a[0] as i32;
                self.fd_paths.remove(&fd);
                self.dir_reads.remove(&fd);
                if self.files.remove(&fd).is_some() { 0 } else { fail(9) }
            }
            62 => { // lseek(fd, offset, whence)
                let fd = a[0] as i32;
                let offset = a[1] as i64;
                let from = match a[2] {
                    0 => Some(SeekFrom::Start(offset as u64)),
                    1 => Some(SeekFrom::Current(offset)),
                    2 => Some(SeekFrom::End(offset)),
                    _ => None,
                };
                match (self.files.get_mut(&fd), from) {
                    (Some(file), Some(from)) => match file.seek(from) {
                        Ok(p) => p,
                        Err(e) => fail(io_errno(&e)),
                    },
                    (None, _) => fail(9),
                    (_, None) => fail(22),
                }
            }
            63 => { // read(fd, buf, count)
                let fd = a[0] as i32;
                let count = a[2];
                if count > 16 * 1024 * 1024 {
                    fail(22)
                } else if let Some(file) = self.files.get_mut(&fd) {
                    let mut buf = vec![0u8; count as usize];
                    match file.read(&mut buf) {
                        Ok(n) => {
                            cpu.write(a[1], &buf[..n])?;
                            n as u64
                        }
                        Err(e) => fail(io_errno(&e)),
                    }
                } else {
                    fail(9)
                }
            }
            64 => { // write(fd, buf, count)
                let fd = a[0] as i32;
                let count = a[2];
                if count > 16 * 1024 * 1024 {
                    fail(22)
                } else if fd == 1 || fd == 2 {
                    let buf = cpu.read_vec(a[1], count as usize)?;
                    print!("{}", String::from_utf8_lossy(&buf));
                    count
                } else if let Some(file) = self.files.get_mut(&fd) {
                    let buf = cpu.read_vec(a[1], count as usize)?;
                    match file.write(&buf) {
                        Ok(n) => n as u64,
                        Err(e) => fail(io_errno(&e)),
                    }
                } else {
                    fail(9)
                }
            }
            67 => { // pread64(fd, buf, count, offset)
                let fd = a[0] as i32;
                let count = a[2];
                let offset = a[3];
                if count > 16 * 1024 * 1024 {
                    fail(22)
                } else if let Some(file) = self.files.get_mut(&fd) {
                    // Plain File has no positional read on both platforms, and the callers of
                    // pread64 depend on the file offset not moving (libsqlite3x reads the database
                    // header this way while it is still building the connection).
                    let here = file.stream_position().unwrap_or(0);
                    let mut buf = vec![0u8; count as usize];
                    let result = file
                        .seek(SeekFrom::Start(offset))
                        .and_then(|_| file.read(&mut buf));
                    let _ = file.seek(SeekFrom::Start(here));
                    match result {
                        Ok(n) => {
                            if self.verbose {
                                eprintln!("[native] pread64 fd={fd} off={offset} want={count} got={n}");
                            }
                            cpu.write(a[1], &buf[..n])?;
                            n as u64
                        }
                        Err(e) => fail(io_errno(&e)),
                    }
                } else {
                    fail(9)
                }
            }
            68 => { // pwrite64(fd, buf, count, offset)
                let fd = a[0] as i32;
                let count = a[2];
                let offset = a[3];
                if count > 16 * 1024 * 1024 {
                    fail(22)
                } else if let Some(file) = self.files.get_mut(&fd) {
                    let buf = cpu.read_vec(a[1], count as usize)?;
                    let here = file.stream_position().unwrap_or(0);
                    let result = file
                        .seek(SeekFrom::Start(offset))
                        .and_then(|_| file.write(&buf));
                    let _ = file.seek(SeekFrom::Start(here));
                    match result {
                        Ok(n) => {
                            if self.verbose {
                                eprintln!("[native] pwrite64 fd={fd} off={offset} want={count} put={n}");
                            }
                            n as u64
                        }
                        Err(e) => fail(io_errno(&e)),
                    }
                } else {
                    fail(9)
                }
            }
            46 => { // ftruncate(fd, length)
                if self.verbose {
                    eprintln!("[native] ftruncate fd={} len={}", a[0] as i32, a[1]);
                }
                match self.files.get(&(a[0] as i32)) {
                    Some(file) => match file.set_len(a[1]) {
                        Ok(()) => 0,
                        Err(e) => fail(io_errno(&e)),
                    },
                    None => fail(9),
                }
            }
            79 => { // newfstatat(dirfd, pathname, statbuf, flags)
                let flags = a[3] as u32;
                // Same 32-bit AT_FDCWD as openat above.
                let at = self.at_path(a[0], &cpu.read_string(a[1])?);
                if self.verbose {
                    eprintln!("[native] newfstatat {at:?}");
                }
                if flags & !0x100 != 0 {
                    fail(22)
                } else if let Some(guest) = at {
                    let result = self.guest_path_for_stat(&guest, flags & 0x100 != 0)
                        .and_then(|p| if flags & 0x100 != 0 { std::fs::symlink_metadata(p) } else { std::fs::metadata(p) });
                    match result {
                        Ok(meta) => { write_guest_stat(cpu, a[2], &meta)?; 0 }
                        Err(e) => fail(io_errno(&e)),
                    }
                } else {
                    fail(9)
                }
            }
            17 => { // getcwd(buf, size): the process runs in "/", as Android apps do
                if a[1] < 2 { fail(34) } else { cpu.write(a[0], b"/\0")?; 2 }
            }
            48 => { // faccessat(dirfd, pathname, mode, flags)
                match self.at_path(a[0], &cpu.read_string(a[1])?) {
                    None => fail(9),
                    Some(guest) => match self.guest_path_for_stat(&guest, false).and_then(std::fs::metadata) {
                        Ok(meta) if a[2] & 2 != 0 && meta.permissions().readonly() => fail(13),
                        Ok(_) => 0,
                        Err(e) => fail(io_errno(&e)),
                    },
                }
            }
            80 => { // fstat(fd, statbuf)
                match self.files.get(&(a[0] as i32)).and_then(|f| f.metadata().ok()) {
                    Some(meta) => { write_guest_stat(cpu, a[1], &meta)?; 0 }
                    None => fail(9),
                }
            }
            n => {
                let lr = cpu.x(30);
                let at = self.describe(pc);
                let from = self.describe(lr);
                self.warn_once(&format!("syscall{n}"), || {
                    format!("unsupported Linux syscall {n} at {at} (lr {from}), args={a:#x?}")
                });
                fail(38) // ENOSYS
            }
        })
    }

    /// Syscalls on descriptors that live in `io` (timerfd, eventfd, epoll), and ppoll. Returns
    /// None for everything else.
    fn special_syscall(&mut self, nr: u32, a: [u64; 6], cpu: &mut dyn Cpu) -> Result<Option<u64>> {
        use crate::io::{Special, EPOLLIN, EPOLLOUT};
        use std::time::Instant;
        if let Some(r) = crate::net::syscall(self, nr, a, cpu)? {
            return Ok(Some(r));
        }
        let fail = |errno: u64| Ok(Some((0u64).wrapping_sub(errno)));
        let fd = a[0] as i32;
        let is_special = matches!(nr, 25 | 57 | 63 | 64) && self.io.lock().fds.contains_key(&fd);
        match nr {
            59 => { // pipe2(fds[2], flags)
                let (r, w) = (self.alloc_fd(), self.alloc_fd());
                let mut st = self.io.lock();
                let id = st.next_pipe;
                st.next_pipe += 1;
                st.pipes.insert(id, (Default::default(), true));
                st.fds.insert(r, Special::PipeRead { id });
                st.fds.insert(w, Special::PipeWrite { id });
                if a[1] & 0x800 != 0 {
                    st.nonblock.insert(r);
                    st.nonblock.insert(w);
                }
                drop(st);
                cpu.write_u32(a[0], r as u32)?;
                cpu.write_u32(a[0] + 4, w as u32)?;
                Ok(Some(0))
            }
            25 if is_special => { // fcntl
                let mut st = self.io.lock();
                Ok(Some(match a[1] {
                    1 | 2 => 0, // F_GETFD / F_SETFD
                    3 => 2 | if st.nonblock.contains(&fd) { 0x800 } else { 0 }, // F_GETFL
                    4 => { // F_SETFL
                        if a[2] & 0x800 != 0 { st.nonblock.insert(fd); } else { st.nonblock.remove(&fd); }
                        0
                    }
                    _ => (0u64).wrapping_sub(22),
                }))
            }
            19 => { // eventfd2(initval, flags)
                let fd = self.alloc_fd();
                let sp = Special::Event { count: a[0] & 0xffff_ffff, semaphore: a[1] & 1 != 0 };
                let mut st = self.io.lock();
                st.fds.insert(fd, sp);
                if a[1] & 0x800 != 0 { st.nonblock.insert(fd); }
                Ok(Some(fd as u64))
            }
            85 => { // timerfd_create(clockid, flags)
                let fd = self.alloc_fd();
                let sp = Special::Timer { deadline: None, interval: Duration::ZERO, realtime: a[0] == 0 };
                let mut st = self.io.lock();
                st.fds.insert(fd, sp);
                if a[1] & 0x800 != 0 { st.nonblock.insert(fd); }
                Ok(Some(fd as u64))
            }
            86 | 87 => { // timerfd_settime(fd, flags, new, old) / timerfd_gettime(fd, cur)
                let old_addr = if nr == 86 { a[3] } else { a[1] };
                let mut st = self.io.lock();
                let Some(Special::Timer { deadline, interval, realtime, .. }) = st.fds.get_mut(&fd) else {
                    return fail(22);
                };
                let now = Instant::now();
                if old_addr != 0 {
                    let left = deadline.map_or(Duration::ZERO, |d| d.saturating_duration_since(now));
                    let mut b = [0u8; 32];
                    b[0..8].copy_from_slice(&interval.as_secs().to_le_bytes());
                    b[8..16].copy_from_slice(&(interval.subsec_nanos() as u64).to_le_bytes());
                    b[16..24].copy_from_slice(&left.as_secs().to_le_bytes());
                    b[24..32].copy_from_slice(&(left.subsec_nanos() as u64).to_le_bytes());
                    cpu.write(old_addr, &b)?;
                }
                if nr == 86 {
                    let spec = cpu.read_vec(a[2], 32)?;
                    let word = |i: usize| u64::from_le_bytes(spec[i * 8..i * 8 + 8].try_into().unwrap());
                    let ts = |s: u64, ns: u64| Duration::new(s, ns.min(999_999_999) as u32);
                    *interval = ts(word(0), word(1));
                    let value = ts(word(2), word(3));
                    *deadline = if value.is_zero() {
                        None
                    } else if a[1] & 1 != 0 { // TFD_TIMER_ABSTIME
                        let clock = if *realtime {
                            std::time::SystemTime::now().duration_since(std::time::UNIX_EPOCH).unwrap_or_default()
                        } else {
                            monotonic()
                        };
                        Some(now + value.saturating_sub(clock))
                    } else {
                        Some(now + value)
                    };
                    drop(st);
                    self.io.notify();
                }
                Ok(Some(0))
            }
            20 => { // epoll_create1(flags)
                let fd = self.alloc_fd();
                self.io.lock().fds.insert(fd, Special::Epoll { interest: HashMap::new() });
                Ok(Some(fd as u64))
            }
            21 => { // epoll_ctl(epfd, op, fd, event)
                let (op, target) = (a[1], a[2] as i32);
                let ev = if a[3] != 0 { (cpu.read_u32(a[3])?, cpu.read_u64(a[3] + 8)?) } else { (0, 0) };
                let mut st = self.io.lock();
                let Some(Special::Epoll { interest }) = st.fds.get_mut(&fd) else { return fail(9) };
                match op {
                    1 => { if interest.insert(target, ev).is_some() { return fail(17) } }
                    2 => { if interest.remove(&target).is_none() { return fail(2) } }
                    3 => { if interest.insert(target, ev).is_none() { return fail(2) } }
                    _ => return fail(22),
                }
                // A new or changed registration reports what already holds, as on Linux.
                st.edges.remove(&(fd, target));
                if self.verbose && matches!(st.fds.get(&target), Some(Special::Socket { .. })) {
                    eprintln!("[native] epoll_ctl(epfd {fd}, op {op}, fd {target}, events {:#x})", ev.0);
                }
                drop(st);
                self.io.notify();
                Ok(Some(0))
            }
            22 => { // epoll_pwait(epfd, events, maxevents, timeout_ms, sigmask)
                let (out, max, timeout) = (a[1], a[2] as usize, a[3] as i32);
                let deadline = (timeout >= 0).then(|| Instant::now() + Duration::from_millis(timeout as u64));
                let collect = |st: &crate::io::IoState, now: Instant| -> (Vec<(i32, u32, u32, u64)>, Option<Instant>) {
                    let Some(Special::Epoll { interest }) = st.fds.get(&fd) else { return (Vec::new(), None) };
                    let mut v = Vec::new();
                    let mut next = None;
                    for (&f, &(want, data)) in interest {
                        let (got, n) = st.epoll_events(fd, f, want, now);
                        if got != 0 && v.len() < max {
                            v.push((f, want, got, data));
                        }
                        next = crate::io::earliest(next, n);
                    }
                    (v, next)
                };
                if !matches!(self.io.lock().fds.get(&fd), Some(Special::Epoll { .. })) {
                    return fail(9);
                }
                let mut found = collect(&self.io.lock(), Instant::now()).0;
                if found.is_empty() && timeout != 0 {
                    let io = self.io.clone();
                    self.unlocked(cpu, || io.wait(deadline, |st, now| {
                        let (v, next) = collect(st, now);
                        (!v.is_empty(), next)
                    }));
                    found = collect(&self.io.lock(), Instant::now()).0;
                }
                // Edge-triggered registrations remember what they reported; one-shot ones are
                // disarmed until the next EPOLL_CTL_MOD.
                {
                    let mut st = self.io.lock();
                    let now = Instant::now();
                    let regs: Vec<(i32, u32)> = match st.fds.get(&fd) {
                        Some(Special::Epoll { interest }) => interest.iter().filter(|(_, &(w, _))| w & crate::io::EPOLLET != 0)
                            .map(|(&f, &(w, _))| (f, w)).collect(),
                        _ => Vec::new(),
                    };
                    for (f, _) in regs {
                        let level = st.poll(f, now).0;
                        let reported = found.iter().find(|e| e.0 == f).map_or(0, |e| e.2);
                        st.note_edges(fd, f, level, reported);
                    }
                    if let Some(Special::Epoll { interest }) = st.fds.get_mut(&fd) {
                        for e in &found {
                            if e.1 & crate::io::EPOLLONESHOT != 0 {
                                if let Some(r) = interest.get_mut(&e.0) { r.0 &= crate::io::EPOLLET | crate::io::EPOLLONESHOT; }
                            }
                        }
                    }
                }
                if self.verbose {
                    let st = self.io.lock();
                    for e in &found {
                        if matches!(st.fds.get(&e.0), Some(Special::Socket { .. })) {
                            eprintln!("[native] epoll_pwait(epfd {fd}): fd {} events {:#x} (registered {:#x})", e.0, e.2, e.1);
                        }
                    }
                }
                let events: Vec<(u32, u64)> = found.iter().map(|e| (e.2, e.3)).collect();
                for (i, (ev, data)) in events.iter().enumerate() {
                    cpu.write_u32(out + i as u64 * 16, *ev)?;
                    cpu.write_u64(out + i as u64 * 16 + 8, *data)?;
                }
                Ok(Some(events.len() as u64))
            }
            73 => { // ppoll(fds, nfds, timeout*, sigmask)
                let (fds_addr, n) = (a[0], a[1] as usize);
                let deadline = if a[2] == 0 {
                    None
                } else {
                    let t = Duration::new(cpu.read_u64(a[2])?, cpu.read_u64(a[2] + 8)?.min(999_999_999) as u32);
                    Some(Instant::now() + t)
                };
                let mut want = Vec::with_capacity(n);
                for i in 0..n {
                    let fd = cpu.read_u32(fds_addr + i as u64 * 8)? as i32;
                    let ev = cpu.read_u16(fds_addr + i as u64 * 8 + 4)? as u32;
                    // Files are always ready; this module's descriptors report their state.
                    want.push((fd, ev, self.files.contains_key(&fd)));
                }
                let check = |st: &crate::io::IoState, now: Instant| -> (Vec<u32>, Option<Instant>) {
                    let mut next = None;
                    let got = want.iter().map(|&(fd, ev, file)| {
                        if fd < 0 { return 0; }
                        let r = if file { EPOLLIN | EPOLLOUT } else {
                            let (r, n) = st.poll(fd, now);
                            next = crate::io::earliest(next, n);
                            r
                        };
                        r & ev // POLLIN = EPOLLIN, POLLOUT = EPOLLOUT
                    }).collect();
                    (got, next)
                };
                let mut got = check(&self.io.lock(), Instant::now()).0;
                let poll_only = a[2] != 0 && cpu.read_u64(a[2])? == 0 && cpu.read_u64(a[2] + 8)? == 0;
                if got.iter().all(|&r| r == 0) && !poll_only {
                    let io = self.io.clone();
                    self.unlocked(cpu, || io.wait(deadline, |st, now| {
                        let (g, next) = check(st, now);
                        (g.iter().any(|&r| r != 0), next)
                    }));
                    got = check(&self.io.lock(), Instant::now()).0;
                }
                for (i, r) in got.iter().enumerate() {
                    cpu.write(fds_addr + i as u64 * 8 + 6, &(*r as u16).to_le_bytes())?;
                }
                Ok(Some(got.iter().filter(|&&r| r != 0).count() as u64))
            }
            57 if is_special => { // close
                let mut st = self.io.lock();
                match st.fds.remove(&fd) {
                    Some(Special::PipeWrite { id }) => {
                        if let Some(p) = st.pipes.get_mut(&id) { p.1 = false; }
                    }
                    Some(Special::PipeRead { id }) => { st.pipes.remove(&id); }
                    _ => {}
                }
                st.nonblock.remove(&fd);
                for l in st.loopers.values_mut() {
                    l.fds.retain(|f| f.fd != fd);
                }
                drop(st);
                self.io.notify();
                Ok(Some(0))
            }
            63 if is_special => { // read
                let pipe = match self.io.lock().fds.get(&fd) { Some(Special::PipeRead { id }) => Some(*id), _ => None };
                if let Some(id) = pipe {
                    loop {
                        let mut st = self.io.lock();
                        let nonblock = st.nonblock.contains(&fd);
                        let Some((buf, open)) = st.pipes.get_mut(&id) else { return Ok(Some(0)) };
                        if !buf.is_empty() {
                            let n = (a[2] as usize).min(buf.len());
                            let bytes: Vec<u8> = buf.drain(..n).collect();
                            drop(st);
                            cpu.write(a[1], &bytes)?;
                            self.io.notify();
                            return Ok(Some(n as u64));
                        }
                        if !*open {
                            return Ok(Some(0));
                        }
                        drop(st);
                        if nonblock {
                            return fail(11);
                        }
                        let io = self.io.clone();
                        self.unlocked(cpu, || io.wait(None, |st, now| (st.poll(fd, now).0 & EPOLLIN != 0, None)));
                    }
                }
                if a[2] < 8 {
                    return fail(22);
                }
                loop {
                    let now = Instant::now();
                    let mut st = self.io.lock();
                    let nonblock = st.nonblock.contains(&fd);
                    let value = match st.fds.get_mut(&fd) {
                        Some(Special::Timer { deadline, interval, .. }) => {
                            let v = match *deadline {
                                Some(d) if d <= now => {
                                    let mut n = 1u64;
                                    if interval.is_zero() {
                                        *deadline = None;
                                    } else {
                                        let behind = now.duration_since(d).as_nanos() / interval.as_nanos();
                                        n += behind as u64;
                                        *deadline = Some(d + *interval * n as u32);
                                    }
                                    Some(n)
                                }
                                _ => None,
                            };
                            v
                        }
                        Some(Special::Event { count, semaphore }) => {
                            let v = if *count == 0 {
                                None
                            } else if *semaphore {
                                *count -= 1;
                                Some(1)
                            } else {
                                Some(std::mem::take(count))
                            };
                            v
                        }
                        _ => return fail(22),
                    };
                    drop(st);
                    if let Some(v) = value {
                        cpu.write_u64(a[1], v)?;
                        return Ok(Some(8));
                    }
                    if nonblock {
                        return fail(11);
                    }
                    let io = self.io.clone();
                    self.unlocked(cpu, || io.wait(None, |st, now| {
                        let (r, next) = st.poll(fd, now);
                        (r & EPOLLIN != 0, next)
                    }));
                }
            }
            64 if is_special => { // write
                let pipe = match self.io.lock().fds.get(&fd) { Some(Special::PipeWrite { id }) => Some(*id), _ => None };
                if let Some(id) = pipe {
                    let bytes = cpu.read_vec(a[1], (a[2] as usize).min(1 << 20))?;
                    let mut st = self.io.lock();
                    let Some((buf, _)) = st.pipes.get_mut(&id) else { return fail(32) }; // EPIPE
                    buf.extend(bytes.iter());
                    drop(st);
                    self.io.notify();
                    return Ok(Some(bytes.len() as u64));
                }
                if a[2] < 8 {
                    return fail(22);
                }
                let v = cpu.read_u64(a[1])?;
                let mut st = self.io.lock();
                let Some(Special::Event { count, .. }) = st.fds.get_mut(&fd) else { return fail(22) };
                *count = count.saturating_add(v);
                drop(st);
                self.io.notify();
                Ok(Some(8))
            }
            _ => Ok(None),
        }
    }

    pub(crate) fn alloc_fd(&mut self) -> i32 {
        let fd = self.next_fd;
        self.next_fd += 1;
        fd
    }

    fn open_guest_file(&mut self, guest: &str, flags: u32) -> std::io::Result<i32> {
        // `/dev/urandom` is a device, not a file under the guest root, and opening it has to
        // succeed: libc++'s random_device (and boost's) throw std::system_error when the open
        // fails, which is the exception that killed NetEase Cloud Music's logger (nblog) right
        // after it created its log locker.
        if guest == "/dev/urandom" || guest == "/dev/random" {
            let file = File::open(random_device_file()?)?;
            let fd = self.next_fd.max(512);
            self.next_fd = fd.checked_add(1).unwrap_or(3);
            self.files.insert(fd, file);
            self.fd_paths.insert(fd, guest.to_string());
            return Ok(fd);
        }
        // `/dev/ptmx` is a device the runtime owns, not a file under the guest root. The
        // descriptor it returns is a real C runtime one: Termux hands it to a FileInputStream.
        if guest == "/dev/ptmx" {
            return crate::pty::open_pty();
        }
        let pid_maps = format!("/proc/{}/maps", std::process::id());
        let path = if guest == "/proc/self/maps" || guest == pid_maps {
            self.write_proc_maps()?
        } else if guest == format!("/proc/{ZYGOTE_PID}/cmdline") {
            let p = std::env::temp_dir().join("a2w-zygote-cmdline");
            std::fs::write(&p, b"zygote64\0")?;
            p
        } else {
            self.guest_path(guest)?
        };
        const O_CREAT: u32 = 0x40;
        const O_EXCL: u32 = 0x80;
        const O_TRUNC: u32 = 0x200;
        const O_APPEND: u32 = 0x400;
        const O_DIRECTORY: u32 = 0x1_0000;
        const O_NOFOLLOW: u32 = 0x2_0000;
        if flags & O_NOFOLLOW != 0 && std::fs::symlink_metadata(&path).is_ok_and(|m| m.file_type().is_symlink()) {
            return Err(std::io::Error::from(std::io::ErrorKind::PermissionDenied));
        }
        if flags & O_DIRECTORY != 0 && !path.is_dir() {
            return Err(std::io::Error::from(std::io::ErrorKind::NotADirectory));
        }
        let mut opts = OpenOptions::new();
        match flags & 3 {
            0 => { opts.read(true); }
            1 => { opts.write(true); }
            2 => { opts.read(true).write(true); }
            _ => return Err(std::io::Error::from(std::io::ErrorKind::InvalidInput)),
        }
        if flags & O_CREAT != 0 {
            if flags & 3 == 0 {
                // O_RDONLY | O_CREAT is valid on Linux (Dart's File.create uses it); Rust only
                // creates files it may write, so create it first, then open it read-only.
                let mut c = OpenOptions::new();
                c.write(true);
                if flags & O_EXCL != 0 { c.create_new(true); } else { c.create(true); }
                if !path.is_dir() {
                    c.open(&path)?;
                }
            } else if flags & O_EXCL != 0 { opts.create_new(true); } else { opts.create(true); }
        }
        if flags & O_TRUNC != 0 { opts.truncate(true); }
        if flags & O_APPEND != 0 { opts.append(true); }
        let file = if path.is_dir() { open_directory(&path)? } else { opts.open(path)? };
        let fd = self.next_fd.max(512);
        self.next_fd = fd.checked_add(1).unwrap_or(3);
        self.files.insert(fd, file);
        self.fd_paths.insert(fd, guest.to_string());
        Ok(fd)
    }

    /// Runs the guest's handler for `sig` on this thread, if it installed one. Returns None when
    /// there is none (SIG_DFL or SIG_IGN), so the caller falls back to its default.
    fn deliver_to_self(&mut self, cpu: &mut dyn Cpu, sig: u64) -> Result<Option<u64>> {
        let Some(action) = self.signal_actions.get(&sig).copied() else { return Ok(None) };
        let handler = u64::from_le_bytes(action[0..8].try_into().unwrap());
        if handler <= 1 {
            return Ok(None);
        }
        // siginfo_t (128 bytes) and a zeroed ucontext_t (arm64: 4560 bytes, rounded up).
        let info = self.alloc_data(128 + 0x1400, 16);
        let uc = info + 128;
        let mut si = [0u8; 16];
        si[0..4].copy_from_slice(&(sig as u32).to_le_bytes()); // si_signo
        si[8..12].copy_from_slice(&(-6i32).to_le_bytes()); // si_code = SI_TKILL
        si[12..16].copy_from_slice(&std::process::id().to_le_bytes()); // si_pid
        cpu.write(info, &si)?;
        if self.verbose {
            eprintln!("[native] delivering signal {sig} to {}", self.describe(handler));
        }
        self.call(cpu, handler, &[sig, info, uc])?;
        Ok(Some(0))
    }

    /// A snapshot of /proc/self/maps in a host file, for opening. Hardened libraries find their
    /// own load address this way (NetEase Yidun's libnesec.so reads it in its first initializer
    /// and takes a failed fopen as a valid FILE*). One line per PT_LOAD segment of each loaded
    /// library with its ELF permissions, plus the initial thread's stack. The permissions matter:
    /// libnesec checks that its data segment is not executable before it decides to make its
    /// code pages RWX (not just RW) while it decrypts them.
    fn write_proc_maps(&self) -> std::io::Result<PathBuf> {
        use std::fmt::Write as _;
        let mut lines: Vec<(u64, String)> = Vec::new();
        for l in &self.libs {
            for &(start, end, flags, offset) in &l.segments {
                let perms = format!("{}{}{}p",
                    if flags & 4 != 0 { 'r' } else { '-' },
                    if flags & 2 != 0 { 'w' } else { '-' },
                    if flags & 1 != 0 { 'x' } else { '-' });
                lines.push((start, format!("{start:08x}-{end:08x} {perms} {offset:08x} 00:00 0          {}\n", l.path)));
            }
        }
        for &(start, end, prot) in self.vmas.iter() {
            let perms = format!("{}{}{}p",
                if prot & 1 != 0 { 'r' } else { '-' },
                if prot & 2 != 0 { 'w' } else { '-' },
                if prot & 4 != 0 { 'x' } else { '-' });
            lines.push((start, format!("{start:08x}-{end:08x} {perms} 00000000 00:00 0\n")));
        }
        lines.push((STACK_TOP - STACK_SIZE, format!("{:08x}-{:08x} rw-p 00000000 00:00 0          [stack]\n",
            STACK_TOP - STACK_SIZE, STACK_TOP)));
        lines.sort_by_key(|l| l.0);
        let mut text = String::new();
        for (_, l) in lines {
            let _ = text.write_str(&l);
        }
        let path = std::env::temp_dir().join(format!("a2w-maps-{}.txt", std::process::id()));
        std::fs::write(&path, text)?;
        Ok(path)
    }

    /// The guest path `path` names relative to `dirfd` (AT_FDCWD: the root, the guest's cwd).
    fn at_path(&self, dirfd: u64, path: &str) -> Option<String> {
        let dirfd = dirfd as u32 as i32;
        if path.starts_with('/') || dirfd == -100 {
            return Some(path.to_string());
        }
        let dir = self.fd_paths.get(&dirfd)?;
        Some(format!("{}/{}", dir.trim_end_matches('/'), path))
    }

    fn read_mapping_file(&mut self, fd: i32, offset: u64, size: usize) -> std::io::Result<Vec<u8>> {
        let file = self.files.get_mut(&fd).ok_or_else(|| std::io::Error::from(std::io::ErrorKind::NotFound))?;
        let original = file.stream_position()?;
        file.seek(SeekFrom::Start(offset))?;
        let mut bytes = Vec::new();
        let read_result = (&mut *file).take(size as u64).read_to_end(&mut bytes);
        let restore_result = file.seek(SeekFrom::Start(original));
        read_result?;
        restore_result?;
        bytes.resize(size, 0);
        Ok(bytes)
    }

    /// Copies the guest pages in `[from, to)` back into every writable file window they overlap.
    /// Skipping this leaves the guest and the host file disagreeing, which SQLite notices the
    /// moment a reader looks at `-shm` through the descriptor instead of the mapping.
    fn flush_shared(&mut self, cpu: &mut dyn Cpu, from: u64, to: u64) -> std::io::Result<()> {
        let targets: Vec<SharedMapping> = self
            .shared_maps
            .iter()
            .filter(|m| m.writable && m.addr < to && m.addr + m.size > from)
            .cloned()
            .collect();
        for m in targets {
            let lo = from.max(m.addr);
            let hi = to.min(m.addr + m.size);
            if hi <= lo {
                continue;
            }
            let bytes = cpu
                .read_vec(lo, (hi - lo) as usize)
                .map_err(|_| std::io::Error::other("guest page unreadable"))?;
            let file = self.files.get_mut(&m.fd).ok_or_else(|| std::io::Error::from(std::io::ErrorKind::NotFound))?;
            let original = file.stream_position()?;
            let position = m.offset + (lo - m.addr);
            file.seek(SeekFrom::Start(position))?;
            file.write_all(&bytes)?;
            file.seek(SeekFrom::Start(original))?;
        }
        Ok(())
    }

    fn guest_path(&self, guest: &str) -> std::io::Result<PathBuf> {
        if let Some(p) = mounted_path(guest)? {
            return Ok(p);
        }
        if self.fs_root.as_os_str().is_empty() {
            return Err(std::io::Error::from(std::io::ErrorKind::NotFound));
        }
        let mut path = self.fs_root.clone();
        for part in guest.split(['/', '\\']) {
            match part {
                "" | "." => {}
                ".." => return Err(std::io::Error::from(std::io::ErrorKind::PermissionDenied)),
                s if s.contains(':') => return Err(std::io::Error::from(std::io::ErrorKind::InvalidInput)),
                s => path.push(s),
            }
        }
        let root = self.fs_root.canonicalize()?;
        let canonical = match path.canonicalize() {
            Ok(p) => p,
            Err(e) if e.kind() == std::io::ErrorKind::NotFound => {
                let parent = path.parent().ok_or_else(|| std::io::Error::from(std::io::ErrorKind::NotFound))?.canonicalize()?;
                if !parent.starts_with(&root) {
                    return Err(std::io::Error::from(std::io::ErrorKind::PermissionDenied));
                }
                parent.join(path.file_name().ok_or_else(|| std::io::Error::from(std::io::ErrorKind::NotFound))?)
            }
            Err(e) => return Err(e),
        };
        if !canonical.starts_with(&root) {
            return Err(std::io::Error::from(std::io::ErrorKind::PermissionDenied));
        }
        Ok(canonical)
    }

    fn guest_path_for_stat(&self, guest: &str, nofollow: bool) -> std::io::Result<PathBuf> {
        if nofollow {
            // Resolve and contain the parent, then leave the final component untouched.
            let split = guest.rsplit_once('/');
            let (parent, name) = split.unwrap_or(("", guest));
            if name.is_empty() || name == "." || name == ".." || name.contains(':') {
                return Err(std::io::Error::from(std::io::ErrorKind::InvalidInput));
            }
            let parent = self.guest_path(parent)?;
            let path = parent.join(name);
            if let Ok(canonical) = path.canonicalize() {
                if !canonical.starts_with(self.fs_root.canonicalize()?) {
                    return Err(std::io::Error::from(std::io::ErrorKind::PermissionDenied));
                }
            }
            Ok(path)
        } else {
            self.guest_path(guest)
        }
    }
}

/// Host folders and files shown at fixed guest paths outside the app's root (read-only by intent),
/// e.g. Robolectric's copy of the Android fonts at /system/fonts.
pub static MOUNTS: std::sync::Mutex<Vec<(String, PathBuf)>> = std::sync::Mutex::new(Vec::new());

/// The host path of a guest path under a mount, if it is under one.
fn mounted_path(guest: &str) -> std::io::Result<Option<PathBuf>> {
    let mounts = MOUNTS.lock().unwrap();
    if mounts.is_empty() {
        return Ok(None);
    }
    let mut parts = Vec::new();
    for part in guest.split(['/', '\\']) {
        match part {
            "" | "." => {}
            ".." => { parts.pop(); }
            s if s.contains(':') => return Err(std::io::Error::from(std::io::ErrorKind::InvalidInput)),
            s => parts.push(s),
        }
    }
    let norm = format!("/{}", parts.join("/"));
    for (prefix, host) in mounts.iter() {
        if norm == *prefix {
            return Ok(Some(host.clone()));
        }
        if let Some(rest) = norm.strip_prefix(prefix.as_str()).and_then(|r| r.strip_prefix('/')) {
            return Ok(Some(rest.split('/').fold(host.clone(), |p, s| p.join(s))));
        }
    }
    Ok(None)
}

fn write_guest_stat(cpu: &mut dyn Cpu, addr: u64, meta: &Metadata) -> Result<()> {
    use std::os::windows::fs::MetadataExt;
    fn put32(out: &mut [u8], at: usize, v: u32) { out[at..at + 4].copy_from_slice(&v.to_le_bytes()); }
    fn put64(out: &mut [u8], at: usize, v: u64) { out[at..at + 8].copy_from_slice(&v.to_le_bytes()); }
    fn timespec(filetime: u64) -> (i64, i64) {
        const EPOCH_1601_TO_1970: i128 = 11_644_473_600;
        let ns = filetime as i128 * 100 - EPOCH_1601_TO_1970 * 1_000_000_000;
        ((ns.div_euclid(1_000_000_000)) as i64, ns.rem_euclid(1_000_000_000) as i64)
    }
    let mut out = [0u8; 128];
    let attrs = meta.file_attributes();
    let mut mode = if meta.is_dir() { 0o040000 } else if meta.file_type().is_symlink() { 0o120000 } else { 0o100000 };
    mode |= if attrs & 1 != 0 { 0o444 } else { 0o644 };
    if !meta.is_dir() {
        mode |= 0o111;
    }
    put64(&mut out, 0, 0);
    put64(&mut out, 8, 0);
    put32(&mut out, 16, mode);
    put32(&mut out, 20, 1);
    put32(&mut out, 24, 10000);
    put32(&mut out, 28, 10000);
    put64(&mut out, 32, 0);
    put64(&mut out, 48, meta.file_size());
    put32(&mut out, 56, 4096);
    put64(&mut out, 64, (meta.file_size() + 511) / 512);
    for (at, ft) in [(72, meta.last_access_time()), (88, meta.last_write_time()), (104, meta.creation_time())] {
        let (sec, ns) = timespec(ft);
        put64(&mut out, at, sec as u64);
        put64(&mut out, at + 8, ns as u64);
    }
    cpu.write(addr, &out)
}

/// Opens a directory, so that `fstat` can describe it. Windows' `CreateFile` refuses directories
/// unless backup semantics are requested, and SQLite's `openDirectory` — the handle it holds to
/// detect unlink races — treats that refusal as a fatal `SQLITE_CANTOPEN`.
fn open_directory(path: &Path) -> std::io::Result<File> {
    let mut opts = OpenOptions::new();
    opts.read(true);
    #[cfg(windows)]
    {
        use std::os::windows::fs::OpenOptionsExt;
        const FILE_FLAG_BACKUP_SEMANTICS: u32 = 0x0200_0000;
        opts.custom_flags(FILE_FLAG_BACKUP_SEMANTICS);
    }
    opts.open(path)
}

/// Standing in for `/dev/urandom`: a file of pseudo-random bytes, written once per host process
/// and shared by every open (each open gets its own offset, as the device would). The bytes come
/// from std's randomly seeded hasher — not a CSPRNG, but this only has to seed a logger's
/// file names, and the guest cannot tell it from the device for that purpose. A reader that
/// wants more than this many bytes sees end-of-file, which nothing here does.
fn random_device_file() -> std::io::Result<PathBuf> {
    use std::hash::{BuildHasher, Hasher};
    const SIZE: usize = 1 << 20;
    let path = std::env::temp_dir().join(format!("a2w-urandom-{}", std::process::id()));
    if path.metadata().is_ok_and(|m| m.len() as usize == SIZE) {
        return Ok(path);
    }
    let mut bytes = vec![0u8; SIZE];
    let mut h = std::collections::hash_map::RandomState::new().build_hasher();
    for (i, chunk) in bytes.chunks_mut(8).enumerate() {
        h.write_usize(i);
        let v = h.finish();
        h.write_u64(v);
        chunk.copy_from_slice(&v.to_le_bytes()[..chunk.len()]);
    }
    std::fs::write(&path, &bytes)?;
    Ok(path)
}

fn io_errno(e: &std::io::Error) -> u64 {
    use std::io::ErrorKind::*;
    match e.kind() {
        NotFound => 2, AlreadyExists => 17, PermissionDenied => 13, InvalidInput | InvalidData => 22,
        WouldBlock => 11, OutOfMemory => 12, IsADirectory => 21, NotADirectory => 20,
        _ => 5,
    }
}

fn missing(rt: &mut Runtime, cpu: &mut dyn Cpu) -> Result<u64> {
    let name = rt.hle[rt.current].name.clone();
    let lr = cpu.x(30);
    let at = rt.describe(lr);
    rt.warn_once(&name, || format!("unimplemented function {name} called from {at}; returning 0"));
    Ok(0)
}

fn pure_virtual_called(rt: &mut Runtime, cpu: &mut dyn Cpu) -> Result<u64> {
    err(format!(
        "__cxa_pure_virtual called with this={:#x} from {}",
        cpu.x(0),
        rt.describe(cpu.x(30))
    ))
}

/// CLOCK_MONOTONIC as the guest sees it (clock_gettime and futex timeouts agree).
pub fn monotonic() -> std::time::Duration {
    static START: std::sync::OnceLock<std::time::Instant> = std::sync::OnceLock::new();
    START.get_or_init(std::time::Instant::now).elapsed()
}

/// A guest thread's host side: what `spawn_thread` hands to the new host thread.
struct SpawnedThread {
    rt: *mut Runtime,
    cpu: *mut dyn Cpu,
    ctx: crate::cpu::CpuContext,
    thread: GuestThread,
}

// The pointers are only used while holding the runtime's lock.
unsafe impl Send for SpawnedThread {}

impl SpawnedThread {
    fn run(self) {
        let (rt, cpu) = unsafe { (&mut *self.rt, &mut *self.cpu) };
        let gil = rt.gil.clone();
        let env = crate::jni::attach_current_thread();
        gil.acquire();
        rt.cur = self.thread;
        rt.depth = 1;
        rt.current = 0;
        rt.jni.env = env;
        rt.jni.locals.clear();
        rt.thread_exiting = false;
        cpu.load_context(&self.ctx);
        let pc = self.ctx.pc;
        let r = std::panic::catch_unwind(std::panic::AssertUnwindSafe(|| cpu.run(pc, RET_ADDR, &mut *rt)))
            .unwrap_or_else(|_| err("panic in the runtime"));
        if let Err(e) = r {
            if !rt.thread_exiting {
                let (pc, lr) = (cpu.pc(), cpu.x(30));
                eprintln!("[native] thread {} died: {e}\n  in {} (lr {})", rt.cur.tid, rt.describe(pc), rt.describe(lr));
            }
        }
        rt.thread_exiting = false;
        rt.jni.locals.clear();
        rt.finish_thread(cpu);
        gil.release();
        crate::jni::detach_current_thread(env);
    }
}

impl Traps for Runtime {
    fn svc(&mut self, cpu: &mut dyn Cpu, imm: u32, pc: u64) -> Result<()> {
        if imm == SVC_HLE && pc >= STUB_BASE && pc < STUB_BASE + STUB_SIZE {
            let idx = ((pc - STUB_BASE) / 8) as usize;
            let Some(h) = self.hle.get(idx) else { return err(format!("bad stub {pc:#x}")) };
            let f = h.f;
            crate::threads::note(|| format!("t{} in {} from {}", self.cur.tid, self.hle[idx].name, self.describe(cpu.x(30))));
            let prev = std::mem::replace(&mut self.current, idx);
            let r = f(self, cpu);
            crate::threads::note(|| format!("t{} guest code", self.cur.tid));
            self.current = prev;
            cpu.set_x(0, r?);
            return Ok(());
        }
        if imm == 0 {
            crate::threads::note(|| format!("t{} syscall {} at {} (lr {}; x0 {:#x} x1 {:#x}){}", self.cur.tid, cpu.x(8), self.describe(pc), self.describe(cpu.x(30)), cpu.x(0), cpu.x(1), self.backtrace(cpu)));
            let result = self.syscall(cpu, pc)?;
            crate::threads::note(|| format!("t{} guest code", self.cur.tid));
            cpu.set_x(0, result);
            return Ok(());
        }
        err(format!("svc #{imm} (x8 = {}) at {} is not supported yet", cpu.x(8), self.describe(pc)))
    }

    fn preempted(&mut self, cpu: &mut dyn Cpu) -> Result<()> {
        if self.gil.contended() {
            self.unlocked(cpu, std::thread::yield_now);
        }
        Ok(())
    }
}


/// Global and weak defined symbols of a .dynsym in guest memory.
fn read_exports(cpu: &mut dyn Cpu, symtab: u64, count: usize, strtab: u64, strsz: u64, bias: u64) -> Result<HashMap<String, u64>> {
    let mut names = vec![0u8; strsz as usize];
    cpu.read(strtab, &mut names)?;
    let mut out = HashMap::new();
    for i in 0..count as u64 {
        let mut e = [0u8; 24];
        cpu.read(symtab + i * 24, &mut e)?;
        let name = u32::from_le_bytes(e[0..4].try_into().unwrap()) as usize;
        let bind = e[4] >> 4;
        let shndx = u16::from_le_bytes(e[6..8].try_into().unwrap());
        let value = u64::from_le_bytes(e[8..16].try_into().unwrap());
        if shndx == 0 || name == 0 || name >= names.len() || !(bind == 1 || bind == 2) {
            continue;
        }
        let end = names[name..].iter().position(|&b| b == 0).map_or(names.len(), |p| name + p);
        if let Ok(s) = std::str::from_utf8(&names[name..end]) {
            out.entry(s.to_string()).or_insert(bias + value);
        }
    }
    Ok(out)
}

/// The guest's own mappings as non-overlapping [start, end) ranges with their protection.
#[derive(Default)]
pub(crate) struct Vmas {
    ranges: Vec<(u64, u64, u32)>,
}

impl Vmas {
    /// Sets [start, end) to `prot` (None: unmapped). With `create` false only the parts already
    /// tracked change (mprotect of memory this list never saw, such as a library, is left out).
    pub(crate) fn set(&mut self, start: u64, end: u64, prot: Option<u32>, create: bool) {
        if start >= end {
            return;
        }
        let mut out = Vec::with_capacity(self.ranges.len() + 2);
        let mut covered = Vec::new();
        for &(s, e, p) in &self.ranges {
            if e <= start || s >= end {
                out.push((s, e, p));
                continue;
            }
            if s < start {
                out.push((s, start, p));
            }
            if e > end {
                out.push((end, e, p));
            }
            covered.push((s.max(start), e.min(end)));
        }
        if let Some(p) = prot {
            if create {
                out.push((start, end, p));
            } else {
                out.extend(covered.into_iter().map(|(s, e)| (s, e, p)));
            }
        }
        out.sort_by_key(|r| r.0);
        self.ranges = out;
    }

    pub(crate) fn iter(&self) -> impl Iterator<Item = &(u64, u64, u32)> {
        self.ranges.iter()
    }
}

#[cfg(test)]
mod vmas_tests {
    use super::Vmas;

    #[test]
    fn map_protect_unmap() {
        let mut v = Vmas::default();
        v.set(0x1000, 0x5000, Some(3), true);
        v.set(0x2000, 0x3000, Some(7), false);
        v.set(0x9000, 0xa000, Some(1), false); // never mapped: ignored
        assert_eq!(v.iter().copied().collect::<Vec<_>>(), [(0x1000, 0x2000, 3), (0x2000, 0x3000, 7), (0x3000, 0x5000, 3)]);
        v.set(0x1000, 0x2800, None, true);
        assert_eq!(v.iter().copied().collect::<Vec<_>>(), [(0x2800, 0x3000, 7), (0x3000, 0x5000, 3)]);
    }
}