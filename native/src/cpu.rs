//! The guest CPU, behind a trait so the backend can be swapped (Unicorn for bring-up, dynarmic
//! later). The runtime only needs registers, memory, and "run until this address" with a trap
//! callback: guest code reaches host code (HLE functions, JNI) by executing `svc #1` in a stub.

use std::fmt;

/// Number of the `svc` immediate used by HLE stubs. `svc #0` is left for Linux syscalls.
pub const SVC_HLE: u32 = 1;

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
}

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
    fn read(&self, addr: u64, buf: &mut [u8]) -> Result<()>;
    fn write(&mut self, addr: u64, data: &[u8]) -> Result<()>;

    /// Runs from `pc` until execution reaches `until`. Traps are delivered to `traps`.
    fn run(&mut self, pc: u64, until: u64, traps: &mut dyn Traps) -> Result<()>;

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
