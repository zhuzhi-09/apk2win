//! The guest CPU, behind a trait so the backend can be swapped (Unicorn for bring-up, dynarmic
//! later). The runtime only needs registers, memory, and "run until this address" with a trap
//! callback: guest code reaches host code (HLE functions, JNI) by executing `svc #1` in a stub.

use std::fmt;

/// Number of the `svc` immediate used by HLE stubs. `svc #0` is left for Linux syscalls.
pub const SVC_HLE: u32 = 1;
/// `svc` placed at the runtime's return address: the JIT backend stops there.
pub const SVC_RETURN: u32 = 2;

/// Creates the CPU backend: dynarmic (JIT) by default, Unicorn with APK2WIN_CPU=unicorn.
pub fn new_cpu() -> Result<Box<dyn Cpu + Send>> {
    let want = std::env::var("APK2WIN_CPU").unwrap_or_default();
    #[cfg(feature = "dynarmic")]
    if want != "unicorn" {
        return Ok(Box::new(crate::dynarmic_cpu::DynarmicCpu::new()?));
    }
    #[cfg(feature = "unicorn")]
    return Ok(Box::new(crate::unicorn_cpu::UnicornCpu::new()?));
    #[allow(unreachable_code)]
    {
        err(format!("no CPU backend for APK2WIN_CPU={want:?} in this build"))
    }
}

#[derive(Debug, Clone)]
pub struct CpuError(pub String);

impl fmt::Display for CpuError {
    fn fmt(&self, f: &mut fmt::Formatter<'_>) -> fmt::Result {
        f.write_str(&self.0)
    }
}

pub type Result<T> = std::result::Result<T, CpuError>;

pub fn err<T>(msg: impl Into<String>) -> Result<T> {
    Err(CpuError(msg.into()))
}

/// Called when the guest executes `svc`. `pc` is the address of the svc instruction itself.
pub trait Traps {
    fn svc(&mut self, cpu: &mut dyn Cpu, imm: u32, pc: u64) -> Result<()>;
    /// The backend stopped because another host thread asked for the CPU (see `Cpu::preempter`).
    fn preempted(&mut self, _cpu: &mut dyn Cpu) -> Result<()> {
        Ok(())
    }
}

/// One guest thread's complete register state. Guest threads take turns on one CPU, and each
/// switch saves the outgoing thread's state and loads the incoming one's.
#[repr(C)]
#[derive(Clone, Copy)]
pub struct CpuContext {
    pub x: [u64; 31],
    /// v0..v31 as (low, high) halves.
    pub v: [u64; 64],
    pub sp: u64,
    pub pc: u64,
    pub tpidr: u64,
    pub pstate: u32,
    pub fpcr: u32,
    pub fpsr: u32,
    pub pad: u32,
}

impl Default for CpuContext {
    fn default() -> Self {
        CpuContext { x: [0; 31], v: [0; 64], sp: 0, pc: 0, tpidr: 0, pstate: 0, fpcr: 0, fpsr: 0, pad: 0 }
    }
}

/// Stops a running guest from another host thread; the backend's `run` then calls
/// `Traps::preempted`.
pub type Preempter = Box<dyn Fn() + Send + Sync>;

/// The guest address space of the dynarmic backend (guest memory is one host mapping of it).
pub const GUEST_SPACE: u64 = 1 << 34;

pub trait Cpu {
    /// General purpose register x0..x30 (n = 31 reads as zero).
    fn x(&self, n: usize) -> u64;
    fn set_x(&mut self, n: usize, v: u64);
    /// Low 64 bits of SIMD/FP register v0..v31 (d0..d31; s0 is the low 32 bits).
    fn d(&self, n: usize) -> u64;
    fn set_d(&mut self, n: usize, v: u64);
    fn sp(&self) -> u64;
    fn set_sp(&mut self, v: u64);
    fn pc(&self) -> u64;
    fn tpidr(&self) -> u64;
    fn set_tpidr(&mut self, v: u64);

    fn map(&mut self, addr: u64, size: u64) -> Result<()>;
    fn unmap(&mut self, addr: u64, size: u64) -> Result<()>;
    fn protect(&mut self, addr: u64, size: u64, prot: u32) -> Result<()>;
    fn read(&self, addr: u64, buf: &mut [u8]) -> Result<()>;
    fn write(&mut self, addr: u64, data: &[u8]) -> Result<()>;

    /// Runs from `pc` until execution reaches `until`. Traps are delivered to `traps`.
    fn run(&mut self, pc: u64, until: u64, traps: &mut dyn Traps) -> Result<()>;

    fn save_context(&self) -> CpuContext;
    fn load_context(&mut self, ctx: &CpuContext);
    /// Whether other host threads may drive this backend (guest threads need that).
    fn supports_threads(&self) -> bool {
        true
    }
    /// Whether every page of [addr, addr+len) is mapped (whatever its protection).
    fn is_mapped(&self, addr: u64, len: u64) -> bool {
        let mut b = [0u8; 1];
        let mut p = addr & !0xfff;
        while p < addr + len {
            if self.read(p, &mut b).is_err() {
                return false;
            }
            p += 0x1000;
        }
        true
    }
    /// Where guest address 0 lives in host memory, if guest memory is one host mapping (then
    /// host code such as the GPU driver can use guest buffers in place).
    fn host_base(&self) -> Option<*mut u8> {
        None
    }
    /// Host address of guest `addr` (only where `host_base` is set). Usually
    /// `host_base + addr`; shared memory mapped from elsewhere lives at its own address.
    fn host_addr(&self, addr: u64) -> Option<u64> {
        self.host_base().map(|b| b as u64 + addr)
    }
    /// A handle other host threads can use to interrupt `run`, if the backend supports it.
    fn preempter(&self) -> Option<Preempter> {
        None
    }

    // Convenience accessors built on read/write.
    fn read_u8(&self, addr: u64) -> Result<u8> {
        let mut b = [0u8; 1];
        self.read(addr, &mut b)?;
        Ok(b[0])
    }
    fn read_u16(&self, addr: u64) -> Result<u16> {
        let mut b = [0u8; 2];
        self.read(addr, &mut b)?;
        Ok(u16::from_le_bytes(b))
    }
    fn read_u32(&self, addr: u64) -> Result<u32> {
        let mut b = [0u8; 4];
        self.read(addr, &mut b)?;
        Ok(u32::from_le_bytes(b))
    }
    fn read_u64(&self, addr: u64) -> Result<u64> {
        let mut b = [0u8; 8];
        self.read(addr, &mut b)?;
        Ok(u64::from_le_bytes(b))
    }
    fn write_u32(&mut self, addr: u64, v: u32) -> Result<()> {
        self.write(addr, &v.to_le_bytes())
    }
    fn write_u64(&mut self, addr: u64, v: u64) -> Result<()> {
        self.write(addr, &v.to_le_bytes())
    }
    fn read_vec(&self, addr: u64, len: usize) -> Result<Vec<u8>> {
        let mut v = vec![0u8; len];
        self.read(addr, &mut v)?;
        Ok(v)
    }
    /// Reads a NUL-terminated byte string (without the NUL).
    fn read_cstr(&self, addr: u64) -> Result<Vec<u8>> {
        if addr == 0 {
            return err("null string pointer");
        }
        let mut out = Vec::new();
        let mut chunk = [0u8; 64];
        let mut a = addr;
        loop {
            // Read byte-wise near page ends so a string at the end of a mapping still works.
            let room = 0x1000 - (a & 0xfff) as usize;
            let n = room.min(chunk.len());
            self.read(a, &mut chunk[..n])?;
            if let Some(i) = chunk[..n].iter().position(|&b| b == 0) {
                out.extend_from_slice(&chunk[..i]);
                return Ok(out);
            }
            out.extend_from_slice(&chunk[..n]);
            a += n as u64;
            if out.len() > (64 << 20) {
                return err(format!("unterminated string at {addr:#x}"));
            }
        }
    }
    fn read_string(&self, addr: u64) -> Result<String> {
        Ok(String::from_utf8_lossy(&self.read_cstr(addr)?).into_owned())
    }
}
