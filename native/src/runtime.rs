//! The native runtime: guest memory layout, HLE function stubs, the dynamic linker and guest
//! function calls.

use crate::cpu::{err, Cpu, Result, Traps, SVC_HLE};
use crate::elf::{self, Lib};
use crate::heap::Heap;
use crate::jni::JniState;
use std::collections::{HashMap, HashSet};
use std::fs::{File, OpenOptions};
use std::io::{Read, Seek, SeekFrom, Write};
use std::path::{Path, PathBuf};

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
const GUEST_PAGE: u64 = 0x1000;
/// Guest functions return here (stub 0, a nop the CPU never executes: `until` stops first).
pub const RET_ADDR: u64 = STUB_BASE;

/// System libraries that are provided by HLE functions rather than loaded from files.
const SYSTEM_LIBS: &[&str] = &[
    "libc.so", "libm.so", "libdl.so", "liblog.so", "libstdc++.so", "libandroid.so", "libz.so",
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
    fs_root: PathBuf,
    files: HashMap<i32, File>,
    next_fd: i32,
}

// Only used under the global runtime lock.
unsafe impl Send for Runtime {}

fn stub_code() -> [u8; 8] {
    let mut b = [0u8; 8];
    b[..4].copy_from_slice(&(0xd400_0001u32 | (SVC_HLE << 5)).to_le_bytes()); // svc #1
    b[4..].copy_from_slice(&0xd65f_03c0u32.to_le_bytes()); // ret
    b
}

impl Runtime {
    pub fn new(cpu: &mut dyn Cpu) -> Result<Self> {
        cpu.map(STUB_BASE, STUB_SIZE)?;
        cpu.map(DATA_BASE, DATA_SIZE)?;
        cpu.map(STACK_TOP - STACK_SIZE, STACK_SIZE)?;
        cpu.write_u32(RET_ADDR, 0xd400_0001 | (crate::cpu::SVC_RETURN << 5))?; // svc #2: end of run
        let mut rt = Runtime {
            hle: vec![Hle { name: "<return>".into(), f: |_, _| err("executed the return stub") }],
            hle_by_name: HashMap::new(),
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
            fs_root: std::env::current_dir().unwrap_or_default().canonicalize().unwrap_or_default(),
            files: HashMap::new(),
            next_fd: 3,
        };
        // Thread pointer: bionic keeps TLS slots there; slot 1 is the thread id.
        let tls = rt.alloc_data(64 * 8, 16);
        cpu.write_u64(tls + 8, 1)?;
        cpu.set_tpidr(tls);
        rt.errno_addr = rt.alloc_data(8, 8);
        crate::hle::register(&mut rt, cpu)?;
        crate::jni::setup(&mut rt, cpu)?;
        Ok(rt)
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

    pub fn warn_once(&mut self, key: &str, msg: impl FnOnce() -> String) {
        if self.warned.insert(key.to_string()) {
            eprintln!("[native] {}", msg());
        }
    }

    /// Resolves an imported symbol: loaded libraries first, then host functions and data.
    pub fn resolve(&mut self, cpu: &mut dyn Cpu, name: &str, weak: bool) -> Result<u64> {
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
    pub fn load_library(&mut self, cpu: &mut dyn Cpu, path: &Path) -> Result<()> {
        let name = path.file_name().map(|n| n.to_string_lossy().into_owned()).unwrap_or_default();
        if self.lib_by_name(&name).is_some() {
            return Ok(());
        }
        let bytes = std::fs::read(path).or_else(|e| err(format!("cannot read {}: {e}", path.display())))?;
        let dir: PathBuf = path.parent().map(Path::to_path_buf).unwrap_or_default();

        let size = elf::image_size(&bytes)?;
        let base = self.next_lib;
        self.next_lib = elf::page_up(base + size + 0x10000);
        let (lib, relocs) = elf::load(cpu, &bytes, &name, base)?;
        let needed = lib.needed.clone();
        let (init, init_array, jni_onload) = (lib.init, lib.init_array, lib.exports.get("JNI_OnLoad").copied());
        if self.verbose {
            eprintln!("[native] {name} at {base:#x} (+{size:#x}), needs {needed:?}");
        }
        for dep in &needed {
            if SYSTEM_LIBS.contains(&dep.as_str()) || self.lib_by_name(dep).is_some() {
                continue;
            }
            let p = dir.join(dep);
            if !p.is_file() {
                return err(format!("{name} needs {dep}, which is not in {}", dir.display()));
            }
            self.load_library(cpu, &p)?;
        }
        let bias = lib.bias;
        self.libs.push(lib);
        for r in relocs {
            self.relocate(cpu, &name, bias, &r)?;
        }

        if let Some(f) = init {
            self.call(cpu, f, &[0, 0, 0])?;
        }
        for i in 0..init_array.1 {
            let f = cpu.read_u64(init_array.0 + i as u64 * 8)?;
            if f != 0 && f != u64::MAX {
                self.call(cpu, f, &[0, 0, 0])?;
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
        let top = if self.depth > 0 { (saved_sp - 128) & !15 } else { STACK_TOP - 64 };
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
            crate::cpu::CpuError(format!("{e}\n  in {} (lr {})", self.describe(pc), self.describe(lr)))
        })?;
        Ok(result)
    }

    /// Handles the Linux AArch64 syscall ABI (number in x8, arguments in x0..x5).
    /// The current shim supports anonymous memory and basic process/time queries.
    fn syscall(&mut self, cpu: &mut dyn Cpu) -> Result<u64> {
        let a = [cpu.x(0), cpu.x(1), cpu.x(2), cpu.x(3), cpu.x(4), cpu.x(5)];
        let fail = |errno: u64| (0u64).wrapping_sub(errno);
        Ok(match cpu.x(8) {
            113 => { // clock_gettime(clockid, timespec*)
                let d = if a[0] == 0 {
                    std::time::SystemTime::now().duration_since(std::time::UNIX_EPOCH).unwrap_or_default()
                } else {
                    static START: std::sync::OnceLock<std::time::Instant> = std::sync::OnceLock::new();
                    START.get_or_init(std::time::Instant::now).elapsed()
                };
                cpu.write_u64(a[1], d.as_secs())?;
                cpu.write_u64(a[1] + 8, d.subsec_nanos() as u64)?;
                0
            }
            160 => fail(38), // uname: utsname is not populated yet
            172 | 178 => std::process::id() as u64, // getpid / gettid (single guest thread)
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
                    match size.filter(|&n| n != 0).map(|n| cpu.unmap(a[0], n)) {
                        Some(Ok(())) => 0,
                        _ => fail(22),
                    }
                }
            }
            222 => { // mmap(addr, length, prot, flags, fd, offset)
                let len = a[1];
                let flags = a[3];
                let anonymous = flags & 0x20 != 0;
                let shared_or_private = flags & 3 != 0;
                if len == 0 || !anonymous || !shared_or_private || flags & 0x10 != 0 || a[5] & (GUEST_PAGE - 1) != 0 {
                    fail(if !anonymous { 19 } else { 22 }) // ENODEV for file maps, EINVAL otherwise
                } else {
                    let size = len.checked_add(GUEST_PAGE - 1).map(|n| n & !(GUEST_PAGE - 1));
                    if let Some(size) = size {
                        let hint = a[0];
                        let candidate = if hint >= SYSCALL_MMAP_BASE && hint & (GUEST_PAGE - 1) == 0 {
                            hint.max(self.syscall_mmap_next)
                        } else {
                            self.syscall_mmap_next
                        };
                        let end = candidate.checked_add(size);
                        if let Some(end) = end.filter(|end| *end <= (u32::MAX as u64 + 1)) {
                            match cpu.map(candidate, size) {
                                Ok(()) => {
                                    self.syscall_mmap_next = end;
                                    candidate
                                }
                                Err(_) => fail(12), // ENOMEM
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
                if len == 0 || a[0] & (GUEST_PAGE - 1) != 0 || a[2] & !7 != 0 {
                    fail(22)
                } else {
                    let size = len.checked_add(GUEST_PAGE - 1).map(|n| n & !(GUEST_PAGE - 1));
                    match size.filter(|&n| n != 0).map(|n| cpu.protect(a[0], n, prot)) {
                        Some(Ok(())) => 0,
                        _ => fail(22),
                    }
                }
            }
            233 => 0, // madvise: advisory only for this runtime.
            24 => 0, // sched_yield: guest code currently runs serially.
            56 => { // openat(dirfd, pathname, flags, mode)
                let flags = a[2] as u32;
                let access = flags & 3;
                if a[0] as i64 != -100 || access == 3 {
                    fail(if access == 3 { 22 } else { 9 }) // EINVAL / EBADF
                } else {
                    let guest = cpu.read_string(a[1])?;
                    match self.open_guest_file(&guest, flags) {
                        Ok(fd) => fd as u64,
                        Err(e) => fail(io_errno(&e)),
                    }
                }
            }
            57 => { // close(fd)
                let fd = a[0] as i32;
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
            46 => { // ftruncate(fd, length)
                match self.files.get(&(a[0] as i32)) {
                    Some(file) => match file.set_len(a[1]) {
                        Ok(()) => 0,
                        Err(e) => fail(io_errno(&e)),
                    },
                    None => fail(9),
                }
            }
            n => {
                self.warn_once(&format!("syscall{n}"), || format!("unsupported Linux syscall {n}"));
                fail(38) // ENOSYS
            }
        })
    }

    fn open_guest_file(&mut self, guest: &str, flags: u32) -> std::io::Result<i32> {
        let path = self.guest_path(guest)?;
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
            if flags & O_EXCL != 0 { opts.create_new(true); } else { opts.create(true); }
        }
        if flags & O_TRUNC != 0 { opts.truncate(true); }
        if flags & O_APPEND != 0 { opts.append(true); }
        let file = opts.open(path)?;
        let fd = self.next_fd.max(3);
        self.next_fd = fd.checked_add(1).unwrap_or(3);
        self.files.insert(fd, file);
        Ok(fd)
    }

    fn guest_path(&self, guest: &str) -> std::io::Result<PathBuf> {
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

impl Traps for Runtime {
    fn svc(&mut self, cpu: &mut dyn Cpu, imm: u32, pc: u64) -> Result<()> {
        if imm == SVC_HLE && pc >= STUB_BASE && pc < STUB_BASE + STUB_SIZE {
            let idx = ((pc - STUB_BASE) / 8) as usize;
            let Some(h) = self.hle.get(idx) else { return err(format!("bad stub {pc:#x}")) };
            let f = h.f;
            let prev = std::mem::replace(&mut self.current, idx);
            let r = f(self, cpu);
            self.current = prev;
            cpu.set_x(0, r?);
            return Ok(());
        }
        if imm == 0 {
            let result = self.syscall(cpu)?;
            cpu.set_x(0, result);
            return Ok(());
        }
        err(format!("svc #{imm} (x8 = {}) at {} is not supported yet", cpu.x(8), self.describe(pc)))
    }
}
