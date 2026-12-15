//! dynarmic backend: an A64 -> x86-64 JIT (dynarmic/shim.cpp is its C API). The default backend.
//!
//! `svc` halts the JIT and returns here, so trap handlers run outside JIT code and may call guest
//! code again (nested `run`). `run` stops when the guest executes the svc at `until`, which is why
//! the runtime places an `svc` at its return address.

use crate::cpu::{err, Cpu, CpuContext, CpuError, Preempter, Result, Traps};
use std::ffi::{c_char, c_void, CStr};

#[repr(C)]
struct Raw {
    _private: [u8; 0],
}

#[repr(C)]
struct RawSpace {
    _private: [u8; 0],
}

extern "C" {
    fn dynarmic_a64_thread_compile_stats(ns: *mut u64, blocks: *mut u64);
    fn dynarmic_a64_thread_phase_stats(out: *mut u64);
    fn a2w_thread_code_reads() -> u64;
    fn a2w_host_call_begin();
    fn a2w_host_call_end() -> i32;
    #[cfg(test)]
    fn a2w_test_refuse_host_call_commits(on: i32);
    fn a2w_dyn_new() -> *mut Raw;
    fn a2w_dyn_new_with_cache(code_cache_bytes: u64, precise_faults: i32) -> *mut Raw;
    fn a2w_dyn_clone_core(parent: *mut Raw, code_cache_bytes: u64) -> *mut Raw;
    fn a2w_dyn_free(c: *mut Raw);
    fn a2w_dyn_space_from_cpu(c: *mut Raw) -> *mut RawSpace;
    fn a2w_dyn_space_clone(s: *mut RawSpace) -> *mut RawSpace;
    fn a2w_dyn_space_free(s: *mut RawSpace);
    fn a2w_dyn_core_from_space(s: *mut RawSpace, code_cache_bytes: u64) -> *mut Raw;
    fn a2w_dyn_space_base(s: *mut RawSpace) -> *mut u8;
    fn a2w_dyn_space_map(s: *mut RawSpace, addr: u64, size: u64) -> i32;
    fn a2w_dyn_space_committed(s: *mut RawSpace, addr: u64) -> i32;
    fn a2w_dyn_space_map_external(
        s: *mut RawSpace,
        addr: u64,
        size: u64,
        host_ptr: *mut u8,
        prot: u32,
    ) -> i32;
    fn a2w_dyn_space_unmap(s: *mut RawSpace, addr: u64, size: u64) -> i32;
    fn a2w_dyn_space_protect(s: *mut RawSpace, addr: u64, size: u64, prot: u32) -> i32;
    fn a2w_dyn_space_is_mapped(s: *mut RawSpace, addr: u64, size: u64) -> i32;
    fn a2w_dyn_space_commit(s: *mut RawSpace, addr: u64, size: u64) -> i32;
    fn a2w_dyn_space_read(s: *mut RawSpace, addr: u64, buf: *mut c_void, len: usize) -> i32;
    fn a2w_dyn_space_write(s: *mut RawSpace, addr: u64, buf: *const c_void, len: usize) -> i32;
    fn a2w_dyn_space_invalidate_cache(s: *mut RawSpace, addr: u64, size: u64);
    fn a2w_dyn_base(c: *mut Raw) -> *mut u8;
    fn a2w_dyn_host_addr(c: *mut Raw, addr: u64) -> *mut u8;
    fn a2w_dyn_map(c: *mut Raw, addr: u64, size: u64) -> i32;
    fn a2w_dyn_map_external(c: *mut Raw, addr: u64, size: u64, host_ptr: *mut u8, prot: u32) -> i32;
    fn a2w_dyn_unmap(c: *mut Raw, addr: u64, size: u64) -> i32;
    fn a2w_dyn_protect(c: *mut Raw, addr: u64, size: u64, prot: u32) -> i32;
    fn a2w_dyn_read(c: *mut Raw, addr: u64, buf: *mut c_void, len: usize) -> i32;
    fn a2w_dyn_write(c: *mut Raw, addr: u64, buf: *const c_void, len: usize) -> i32;
    fn a2w_dyn_invalidate_cache(c: *mut Raw, addr: u64, size: u64);
    fn a2w_dyn_get_x(c: *mut Raw, n: u32) -> u64;
    fn a2w_dyn_set_x(c: *mut Raw, n: u32, v: u64);
    fn a2w_dyn_get_v(c: *mut Raw, n: u32, out: *mut u64);
    fn a2w_dyn_set_v(c: *mut Raw, n: u32, lo: u64, hi: u64);
    fn a2w_dyn_get_sp(c: *mut Raw) -> u64;
    fn a2w_dyn_set_sp(c: *mut Raw, v: u64);
    fn a2w_dyn_get_pc(c: *mut Raw) -> u64;
    fn a2w_dyn_set_pc(c: *mut Raw, v: u64);
    fn a2w_dyn_get_tpidr(c: *mut Raw) -> u64;
    fn a2w_dyn_set_tpidr(c: *mut Raw, v: u64);
    fn a2w_dyn_run(c: *mut Raw, svc: *mut u32) -> i32;
    fn a2w_dyn_get_fault(c: *mut Raw, addr: *mut u64, is_write: *mut i32, is_mapped: *mut i32);
    fn a2w_dyn_take_error(c: *mut Raw) -> *const c_char;
    fn a2w_dyn_preempt(c: *mut Raw);
    fn a2w_dyn_save(c: *mut Raw, out: *mut CpuContext);
    fn a2w_dyn_load(c: *mut Raw, ctx: *const CpuContext);
}

struct RawPtr(*mut Raw);
// a2w_dyn_preempt only raises an atomic halt flag, which dynarmic allows from any thread.
unsafe impl Send for RawPtr {}
unsafe impl Sync for RawPtr {}

impl RawPtr {
    fn preempt(&self) {
        unsafe { a2w_dyn_preempt(self.0) }
    }
}

pub struct DynarmicSpace {
    raw: *mut RawSpace,
}

unsafe impl Send for DynarmicSpace {}
unsafe impl Sync for DynarmicSpace {}

impl Clone for DynarmicSpace {
    fn clone(&self) -> Self {
        let raw = unsafe { a2w_dyn_space_clone(self.raw) };
        DynarmicSpace { raw }
    }
}

impl Drop for DynarmicSpace {
    fn drop(&mut self) {
        unsafe { a2w_dyn_space_free(self.raw) }
    }
}

impl DynarmicSpace {
    pub fn new_core(&self, code_cache_bytes: u64) -> Result<DynarmicCpu> {
        let raw = unsafe { a2w_dyn_core_from_space(self.raw, code_cache_bytes) };
        if raw.is_null() {
            return err("dynarmic: core limit reached or out of memory");
        }
        Ok(DynarmicCpu { raw })
    }

    pub fn host_base(&self) -> Option<*mut u8> {
        Some(unsafe { a2w_dyn_space_base(self.raw) })
    }

    /// Whether the page holding `addr` has backing memory (private pages are committed on
    /// first touch; an uncommitted one reads as zero).
    pub fn is_committed(&self, addr: u64) -> bool {
        unsafe { a2w_dyn_space_committed(self.raw, addr) != 0 }
    }

    pub fn map(&self, addr: u64, size: u64) -> Result<()> {
        match unsafe { a2w_dyn_space_map(self.raw, addr, size) } {
            0 => Ok(()),
            1 => err(format!("map {addr:#x}+{size:#x}: outside the 16 GiB guest space or not page aligned")),
            _ => err(format!("map {addr:#x}+{size:#x}: out of memory")),
        }
    }

    pub fn map_external(&self, addr: u64, size: u64, host_ptr: *mut u8, prot: u32) -> Result<()> {
        match unsafe { a2w_dyn_space_map_external(self.raw, addr, size, host_ptr, prot) } {
            0 => Ok(()),
            2 => err(format!("map_external {addr:#x}+{size:#x}: out of memory")),
            _ => err(format!("map_external {addr:#x}+{size:#x} prot={prot}: invalid range or pointer")),
        }
    }

    pub fn unmap(&self, addr: u64, size: u64) -> Result<()> {
        match unsafe { a2w_dyn_space_unmap(self.raw, addr, size) } {
            0 => Ok(()),
            1 => err(format!("unmap {addr:#x}+{size:#x}: outside the 16 GiB guest space or not page aligned")),
            _ => err(format!("unmap {addr:#x}+{size:#x}: range is not fully mapped")),
        }
    }

    pub fn protect(&self, addr: u64, size: u64, prot: u32) -> Result<()> {
        match unsafe { a2w_dyn_space_protect(self.raw, addr, size, prot) } {
            0 => Ok(()),
            1 => err(format!("protect {addr:#x}+{size:#x}: invalid range or permissions")),
            _ => err(format!("protect {addr:#x}+{size:#x}: range is not fully mapped")),
        }
    }

    pub fn is_mapped(&self, addr: u64, size: u64) -> bool {
        unsafe { a2w_dyn_space_is_mapped(self.raw, addr, size) != 0 }
    }

    /// Commits the host memory behind a mapped range before it is written through
    /// `host_base` directly. Fails when the host is out of memory.
    pub fn commit(&self, addr: u64, size: u64) -> Result<()> {
        if unsafe { a2w_dyn_space_commit(self.raw, addr, size) } != 0 {
            return err(format!("out of host memory committing {addr:#x} ({size} bytes)"));
        }
        Ok(())
    }

    pub fn read(&self, addr: u64, buf: &mut [u8]) -> Result<()> {
        if unsafe { a2w_dyn_space_read(self.raw, addr, buf.as_mut_ptr().cast(), buf.len()) } != 0 {
            return err(format!("read of unmapped memory {addr:#x} ({} bytes)", buf.len()));
        }
        Ok(())
    }

    pub fn write(&self, addr: u64, data: &[u8]) -> Result<()> {
        if unsafe { a2w_dyn_space_write(self.raw, addr, data.as_ptr().cast(), data.len()) } != 0 {
            return err(format!("write to unmapped memory {addr:#x} ({} bytes)", data.len()));
        }
        Ok(())
    }

    pub fn read_u32(&self, addr: u64) -> Result<u32> {
        let mut b = [0u8; 4];
        self.read(addr, &mut b)?;
        Ok(u32::from_le_bytes(b))
    }

    pub fn read_u64(&self, addr: u64) -> Result<u64> {
        let mut b = [0u8; 8];
        self.read(addr, &mut b)?;
        Ok(u64::from_le_bytes(b))
    }

    pub fn write_u32(&self, addr: u64, v: u32) -> Result<()> {
        self.write(addr, &v.to_le_bytes())
    }

    pub fn write_u64(&self, addr: u64, v: u64) -> Result<()> {
        self.write(addr, &v.to_le_bytes())
    }

    pub fn read_vec(&self, addr: u64, len: usize) -> Result<Vec<u8>> {
        let mut b = vec![0u8; len];
        self.read(addr, &mut b)?;
        Ok(b)
    }

    pub fn read_string(&self, addr: u64) -> Result<String> {
        let mut out = Vec::new();
        for i in 0..4096u64 {
            let mut b = [0u8; 1];
            self.read(addr + i, &mut b)?;
            if b[0] == 0 {
                return Ok(String::from_utf8_lossy(&out).into_owned());
            }
            out.push(b[0]);
        }
        err("unterminated string")
    }

    pub fn invalidate_cache(&self, addr: u64, size: u64) {
        unsafe { a2w_dyn_space_invalidate_cache(self.raw, addr, size) }
    }
}

pub struct DynarmicCpu {
    raw: *mut Raw,
}

// Each OS thread owns its own DynarmicCpu instance; shared state lives inside Space.
unsafe impl Send for DynarmicCpu {}

#[derive(Debug)]
pub enum RunStop {
    Svc {
        imm: u32,
        svc_pc: u64,
        resume_pc: u64,
    },
    Preempted,
    MemoryFault {
        addr: u64,
        is_write: bool,
        is_mapped: bool,
        /// The access was allowed but the host refused to commit the memory behind it.
        out_of_memory: bool,
    },
}

/// Runs `f`, a call that hands guest memory to foreign code (the GL driver), with the
/// emergency commit reserve armed: a lazy guest page the driver touches is committed even
/// when the host refuses, so the driver never faults. The bool is true when that reserve
/// had to be used, i.e. the host is out of memory.
pub fn with_host_call<R>(f: impl FnOnce() -> R) -> (R, bool) {
    unsafe { a2w_host_call_begin() };
    let r = f();
    let oom = unsafe { a2w_host_call_end() } != 0;
    (r, oom)
}

/// Time this host thread has spent compiling guest blocks (its own dynarmic Jit), in
/// nanoseconds, and how many blocks it compiled.
pub fn thread_compile_stats() -> (u64, u64) {
    let (mut ns, mut blocks) = (0u64, 0u64);
    unsafe { dynarmic_a64_thread_compile_stats(&mut ns, &mut blocks) };
    (ns, blocks)
}

/// This thread's compile time split into (translate, optimization passes, emit) ns, and
/// the guest instructions it read for translation.
pub fn thread_phase_stats() -> [u64; 4] {
    let mut o = [0u64; 3];
    unsafe { dynarmic_a64_thread_phase_stats(o.as_mut_ptr()) };
    [o[0], o[1], o[2], unsafe { a2w_thread_code_reads() }]
}

impl DynarmicCpu {
    pub fn new() -> Result<Self> {
        let raw = unsafe { a2w_dyn_new() };
        if raw.is_null() {
            return err("dynarmic: could not reserve 16 GiB of address space for guest memory");
        }
        Ok(DynarmicCpu { raw })
    }

    pub fn new_for_wkernel(code_cache_bytes: u64) -> Result<Self> {
        let raw = unsafe { a2w_dyn_new_with_cache(code_cache_bytes, 1) };
        if raw.is_null() {
            return err("dynarmic: could not reserve 16 GiB of address space for guest memory");
        }
        Ok(DynarmicCpu { raw })
    }

    pub fn clone_core(&self, code_cache_bytes: u64) -> Result<Self> {
        let raw = unsafe { a2w_dyn_clone_core(self.raw, code_cache_bytes) };
        if raw.is_null() {
            return err("dynarmic: could not create peer core");
        }
        Ok(DynarmicCpu { raw })
    }

    pub fn space_handle(&self) -> DynarmicSpace {
        let raw = unsafe { a2w_dyn_space_from_cpu(self.raw) };
        DynarmicSpace { raw }
    }

    pub fn set_pc(&mut self, v: u64) {
        unsafe { a2w_dyn_set_pc(self.raw, v) };
    }

    pub fn map_external(&mut self, addr: u64, size: u64, host_ptr: *mut u8, prot: u32) -> Result<()> {
        match unsafe { a2w_dyn_map_external(self.raw, addr, size, host_ptr, prot) } {
            0 => Ok(()),
            _ => err(format!(
                "map_external {addr:#x}+{size:#x} prot={prot}: invalid range or pointer"
            )),
        }
    }

    pub fn invalidate_cache(&mut self, addr: u64, size: u64) {
        unsafe { a2w_dyn_invalidate_cache(self.raw, addr, size) };
    }

    pub fn run_step(&mut self) -> Result<RunStop> {
        let mut imm = 0u32;
        let code = unsafe { a2w_dyn_run(self.raw, &mut imm) };
        match code {
            0 => {
                let resume_pc = self.pc();
                let svc_pc = resume_pc.wrapping_sub(4);
                Ok(RunStop::Svc {
                    imm,
                    svc_pc,
                    resume_pc,
                })
            }
            2 => Ok(RunStop::Preempted),
            3 => {
                let mut addr = 0u64;
                let mut is_write = 0i32;
                let mut is_mapped = 0i32;
                unsafe { a2w_dyn_get_fault(self.raw, &mut addr, &mut is_write, &mut is_mapped) };
                Ok(RunStop::MemoryFault {
                    addr,
                    is_write: is_write != 0,
                    is_mapped: is_mapped != 0,
                    out_of_memory: is_mapped == 2,
                })
            }
            _ => {
                let msg = unsafe { CStr::from_ptr(a2w_dyn_take_error(self.raw)) }
                    .to_string_lossy()
                    .into_owned();
                Err(CpuError(msg))
            }
        }
    }
}

impl Drop for DynarmicCpu {
    fn drop(&mut self) {
        unsafe { a2w_dyn_free(self.raw) }
    }
}

impl Cpu for DynarmicCpu {
    fn x(&self, n: usize) -> u64 {
        if n >= 31 { 0 } else { unsafe { a2w_dyn_get_x(self.raw, n as u32) } }
    }
    fn set_x(&mut self, n: usize, v: u64) {
        if n < 31 {
            unsafe { a2w_dyn_set_x(self.raw, n as u32, v) }
        }
    }
    fn d(&self, n: usize) -> u64 {
        let mut v = [0u64; 2];
        unsafe { a2w_dyn_get_v(self.raw, n as u32, v.as_mut_ptr()) };
        v[0]
    }
    fn set_d(&mut self, n: usize, v: u64) {
        // Like a write to dN on hardware: the upper half of vN becomes zero.
        unsafe { a2w_dyn_set_v(self.raw, n as u32, v, 0) }
    }
    fn sp(&self) -> u64 {
        unsafe { a2w_dyn_get_sp(self.raw) }
    }
    fn set_sp(&mut self, v: u64) {
        unsafe { a2w_dyn_set_sp(self.raw, v) }
    }
    fn pc(&self) -> u64 {
        unsafe { a2w_dyn_get_pc(self.raw) }
    }
    fn tpidr(&self) -> u64 {
        unsafe { a2w_dyn_get_tpidr(self.raw) }
    }
    fn set_tpidr(&mut self, v: u64) {
        unsafe { a2w_dyn_set_tpidr(self.raw, v) }
    }

    fn map(&mut self, addr: u64, size: u64) -> Result<()> {
        match unsafe { a2w_dyn_map(self.raw, addr, size) } {
            0 => Ok(()),
            1 => err(format!("map {addr:#x}+{size:#x}: outside the 16 GiB guest space or not page aligned")),
            _ => err(format!("map {addr:#x}+{size:#x}: out of memory")),
        }
    }
    fn unmap(&mut self, addr: u64, size: u64) -> Result<()> {
        match unsafe { a2w_dyn_unmap(self.raw, addr, size) } {
            0 => Ok(()),
            1 => err(format!("unmap {addr:#x}+{size:#x}: outside the 16 GiB guest space or not page aligned")),
            _ => err(format!("unmap {addr:#x}+{size:#x}: range is not fully mapped")),
        }
    }
    fn protect(&mut self, addr: u64, size: u64, prot: u32) -> Result<()> {
        match unsafe { a2w_dyn_protect(self.raw, addr, size, prot) } {
            0 => Ok(()),
            1 => err(format!("protect {addr:#x}+{size:#x}: invalid range or permissions")),
            _ => err(format!("protect {addr:#x}+{size:#x}: range is not fully mapped")),
        }
    }
    fn read(&self, addr: u64, buf: &mut [u8]) -> Result<()> {
        if unsafe { a2w_dyn_read(self.raw, addr, buf.as_mut_ptr().cast(), buf.len()) } != 0 {
            return err(format!("read of unmapped memory {addr:#x} ({} bytes)", buf.len()));
        }
        Ok(())
    }
    fn write(&mut self, addr: u64, data: &[u8]) -> Result<()> {
        if unsafe { a2w_dyn_write(self.raw, addr, data.as_ptr().cast(), data.len()) } != 0 {
            return err(format!("write to unmapped memory {addr:#x} ({} bytes)", data.len()));
        }
        Ok(())
    }

    fn run(&mut self, pc: u64, until: u64, traps: &mut dyn Traps) -> Result<()> {
        unsafe { a2w_dyn_set_pc(self.raw, pc) };
        loop {
            let mut imm = 0u32;
            let code = unsafe { a2w_dyn_run(self.raw, &mut imm) };
            if code == 2 {
                traps.preempted(self)?;
                continue;
            }
            if code != 0 {
                let msg = unsafe { CStr::from_ptr(a2w_dyn_take_error(self.raw)) }.to_string_lossy().into_owned();
                return Err(CpuError(msg));
            }
            // The JIT stops with PC just past the svc.
            let resume = self.pc();
            let svc_pc = resume.wrapping_sub(4);
            if svc_pc == until {
                return Ok(());
            }
            traps.svc(self, imm, svc_pc)?;
            // A nested run inside the handler moved PC; continue where this one stopped.
            unsafe { a2w_dyn_set_pc(self.raw, resume) };
        }
    }

    fn save_context(&self) -> CpuContext {
        let mut ctx = CpuContext::default();
        unsafe { a2w_dyn_save(self.raw, &mut ctx) };
        ctx
    }
    fn load_context(&mut self, ctx: &CpuContext) {
        unsafe { a2w_dyn_load(self.raw, ctx) }
    }
    fn host_base(&self) -> Option<*mut u8> {
        Some(unsafe { a2w_dyn_base(self.raw) })
    }
    fn host_addr(&self, addr: u64) -> Option<u64> {
        let p = unsafe { a2w_dyn_host_addr(self.raw, addr) };
        (!p.is_null()).then_some(p as u64)
    }
    fn preempter(&self) -> Option<Preempter> {
        let p = RawPtr(self.raw);
        Some(Box::new(move || p.preempt()))
    }
}

#[cfg(test)]
mod tests {
    use super::*;

    struct Count(Vec<u32>);
    impl Traps for Count {
        fn svc(&mut self, cpu: &mut dyn Cpu, imm: u32, _pc: u64) -> Result<()> {
            self.0.push(imm);
            let v = cpu.x(0);
            cpu.set_x(0, v * 3);
            Ok(())
        }
    }

    #[test]
    fn host_call_survives_refused_commit() {
        let mut cpu = DynarmicCpu::new_for_wkernel(4 * 1024 * 1024).unwrap();
        cpu.map(0x20000, 0x20000).unwrap();
        // A lazy page written straight through its host address, as the GL driver would,
        // while the host refuses every commit: the reserve covers it and reports OOM.
        let hp = cpu.host_addr(0x23000).unwrap() as *mut u64;
        unsafe { a2w_test_refuse_host_call_commits(1) };
        let (v, oom) = with_host_call(|| unsafe {
            hp.write_volatile(0x1234_5678);
            hp.read_volatile()
        });
        unsafe { a2w_test_refuse_host_call_commits(0) };
        assert_eq!(v, 0x1234_5678);
        assert!(oom);
        let mut b = [0u8; 8];
        cpu.read(0x23000, &mut b).unwrap();
        assert_eq!(u64::from_le_bytes(b), 0x1234_5678);
        // Normal commits in a host call do not count as OOM, and the reserve is refilled.
        let hp2 = cpu.host_addr(0x25000).unwrap() as *mut u8;
        let ((), oom) = with_host_call(|| unsafe { hp2.write_volatile(7) });
        assert!(!oom);
        unsafe { a2w_test_refuse_host_call_commits(1) };
        let hp3 = cpu.host_addr(0x37000).unwrap() as *mut u8;
        let ((), oom) = with_host_call(|| unsafe { hp3.write_volatile(9) });
        unsafe { a2w_test_refuse_host_call_commits(0) };
        assert!(oom);
    }

    #[test]
    fn svc_trap_returns_into_guest() {
        let mut cpu = DynarmicCpu::new().unwrap();
        cpu.map(0x10000, 0x1000).unwrap();
        // mov x0, #7 ; svc #1 ; add x0, x0, #1 ; fmov d0, x0 ; svc #2 (end)
        let code: [u32; 5] = [0xd28000e0, 0xd4000021, 0x91000400, 0x9e670000, 0xd4000041];
        let bytes: Vec<u8> = code.iter().flat_map(|w| w.to_le_bytes()).collect();
        cpu.write(0x10000, &bytes).unwrap();
        let mut t = Count(vec![]);
        cpu.run(0x10000, 0x10010, &mut t).unwrap();
        assert_eq!(t.0, vec![1]);
        assert_eq!(cpu.x(0), 22);
        assert_eq!(cpu.d(0), 22);
    }

    #[test]
    fn unmapped_read_is_an_error() {
        let mut cpu = DynarmicCpu::new().unwrap();
        cpu.map(0x10000, 0x1000).unwrap();
        // mov x1, #0x5000_0000 ; ldr x0, [x1] ; svc #2
        let code: [u32; 3] = [0xd2aa0001, 0xf9400020, 0xd4000041];
        let bytes: Vec<u8> = code.iter().flat_map(|w| w.to_le_bytes()).collect();
        cpu.write(0x10000, &bytes).unwrap();
        let e = cpu.run(0x10000, 0x10008, &mut Count(vec![])).unwrap_err();
        assert!(e.0.contains("unmapped"), "{}", e.0);
    }

    #[test]
    fn multicore_exclusive_atomics() {
        let c0 = DynarmicCpu::new_for_wkernel(4 * 1024 * 1024).unwrap();
        let c1 = c0.clone_core(4 * 1024 * 1024).unwrap();
        let space = c0.space_handle();
        space.map(0x10000, 0x1000).unwrap();
        space.map(0x20000, 0x1000).unwrap();
        space.write_u32(0x20000, 0).unwrap();

        // loop: ldaxr w0, [x1]; add w0, w0, #1; stxr w3, w0, [x1]; cbnz w3, loop;
        //       subs w2, w2, #1; b.ne loop; svc #2
        let code: [u32; 7] = [
            0x885f_fc20,
            0x1100_0400,
            0x8803_7c20,
            0x35ff_ffa3,
            0x7100_0442,
            0x54ff_ff61,
            0xd400_0041,
        ];
        let bytes: Vec<u8> = code.iter().flat_map(|w| w.to_le_bytes()).collect();
        space.write(0x10000, &bytes).unwrap();
        space.protect(0x10000, 0x1000, 5).unwrap();

        let run_worker = |mut cpu: DynarmicCpu| {
            cpu.set_x(1, 0x20000);
            cpu.set_x(2, 10_000);
            cpu.set_pc(0x10000);
            match cpu.run_step().unwrap() {
                RunStop::Svc { imm: 2, .. } => {}
                other => panic!("unexpected stop: {other:?}"),
            }
        };

        let t0 = std::thread::spawn(move || run_worker(c0));
        let t1 = std::thread::spawn(move || run_worker(c1));
        t0.join().unwrap();
        t1.join().unwrap();
        assert_eq!(space.read_u32(0x20000).unwrap(), 20_000);
    }
}
