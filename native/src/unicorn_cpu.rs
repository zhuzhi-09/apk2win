//! Unicorn (QEMU TCG) backend. Used for bring-up: complete ISA coverage and good error reports.

use crate::cpu::{err, Cpu, CpuError, Result, Traps};
use unicorn_engine::{Arch, HookType, MemType, Mode, Prot, RegisterARM64, Unicorn};

/// Per-instance data reachable from hooks: the trap handler of the current `run` call.
pub struct HookData {
    traps: Option<*mut (dyn Traps + 'static)>,
    error: Option<CpuError>,
    mem_fault: Option<String>,
}

pub struct UnicornCpu {
    uc: Unicorn<'static, HookData>,
}

// The engine is only ever used by the thread holding the runtime lock.
unsafe impl Send for UnicornCpu {}

fn uc_err(what: &str, e: unicorn_engine::uc_error) -> CpuError {
    CpuError(format!("{what}: {e:?}"))
}

fn xreg(n: usize) -> i32 {
    match n {
        0..=28 => RegisterARM64::X0 as i32 + n as i32,
        29 => RegisterARM64::X29 as i32,
        30 => RegisterARM64::X30 as i32,
        _ => RegisterARM64::XZR as i32,
    }
}

fn dreg(n: usize) -> i32 {
    RegisterARM64::D0 as i32 + n as i32
}

impl UnicornCpu {
    pub fn new() -> Result<Self> {
        let data = HookData { traps: None, error: None, mem_fault: None };
        let mut uc = Unicorn::new_with_data(Arch::ARM64, Mode::LITTLE_ENDIAN, data)
            .map_err(|e| uc_err("uc_open", e))?;
        // Enable FP/SIMD at EL0/EL1 (CPACR_EL1.FPEN = 0b11); without it every FP insn traps.
        let cpacr = uc.reg_read(RegisterARM64::CPACR_EL1).unwrap_or(0);
        uc.reg_write(RegisterARM64::CPACR_EL1, cpacr | (3 << 20))
            .map_err(|e| uc_err("CPACR_EL1", e))?;
        uc.add_intr_hook(|uc, _intno| {
            let pc = uc.reg_read(RegisterARM64::PC).unwrap_or(0);
            // On an exception the PC already points past the svc.
            let svc_pc = pc.wrapping_sub(4);
            let mut insn = [0u8; 4];
            let imm = match uc.mem_read(svc_pc, &mut insn) {
                Ok(()) => {
                    let w = u32::from_le_bytes(insn);
                    if w & 0xffe0_001f == 0xd400_0001 { (w >> 5) & 0xffff } else { u32::MAX }
                }
                Err(_) => u32::MAX,
            };
            let traps = uc.get_data().traps;
            let result = match (traps, imm) {
                (_, u32::MAX) => err(format!("unexpected exception at pc {svc_pc:#x}")),
                (Some(t), imm) => {
                    let mut view = UcView { uc };
                    // Safety: the pointer is set by run() for the duration of emu_start.
                    unsafe { (*t).svc(&mut view, imm, svc_pc) }
                }
                (None, _) => err("svc outside run()"),
            };
            if let Err(e) = result {
                uc.get_data_mut().error = Some(e);
                let _ = uc.emu_stop();
            }
        })
        .map_err(|e| uc_err("hook", e))?;
        uc.add_mem_hook(HookType::MEM_UNMAPPED, 1, 0, |uc, access: MemType, address, size, _| {
            // Register context makes an unmapped access diagnosable without a rebuild-loop.
            let pc = uc.reg_read(RegisterARM64::PC).unwrap_or(0);
            let sp = uc.reg_read(RegisterARM64::SP).unwrap_or(0);
            let tp = uc.reg_read(RegisterARM64::TPIDR_EL0).unwrap_or(0);
            let x8 = uc.reg_read(RegisterARM64::X8).unwrap_or(0);
            let x9 = uc.reg_read(RegisterARM64::X9).unwrap_or(0);
            uc.get_data_mut().mem_fault = Some(format!(
                "{access:?} at {address:#x} ({size} bytes), pc {pc:#x}, sp {sp:#x}, tpidr {tp:#x}, x8 {x8:#x}, x9 {x9:#x}"
            ));
            false
        })
        .map_err(|e| uc_err("memory hook", e))?;
        // Debug aid: APK2WIN_WATCH=<hex guest address> logs every write into that 8-byte slot,
        // so a value that something silently clobbers can be traced back to its writer.
        if let Some(w) = std::env::var("APK2WIN_WATCH").ok().and_then(|s| {
            u64::from_str_radix(s.trim_start_matches("0x"), 16).ok()
        }) {
            uc.add_mem_hook(HookType::MEM_WRITE, w, w + 7, |uc, _access: MemType, address, size, value| {
                let pc = uc.reg_read(RegisterARM64::PC).unwrap_or(0);
                let lr = uc.reg_read(RegisterARM64::X30).unwrap_or(0);
                eprintln!("[watch] write {size} bytes to {address:#x} at pc {pc:#x} (lr {lr:#x}), value {value:#x}");
                true
            })
            .map_err(|e| uc_err("watch hook", e))?;
        }
        Ok(UnicornCpu { uc })
    }
}

/// A borrowed engine, handed to trap handlers so they can access registers and memory.
struct UcView<'a, 'b> {
    uc: &'a mut Unicorn<'b, HookData>,
}

macro_rules! impl_cpu {
    ($t:ty, $($uc:tt)+) => {
        impl Cpu for $t {
            fn x(&self, n: usize) -> u64 {
                if n >= 31 { return 0; }
                self.$($uc)+.reg_read(xreg(n)).unwrap_or(0)
            }
            fn set_x(&mut self, n: usize, v: u64) {
                if n < 31 { let _ = self.$($uc)+.reg_write(xreg(n), v); }
            }
            fn d(&self, n: usize) -> u64 {
                self.$($uc)+.reg_read(dreg(n)).unwrap_or(0)
            }
            fn set_d(&mut self, n: usize, v: u64) {
                let _ = self.$($uc)+.reg_write(dreg(n), v);
            }
            fn sp(&self) -> u64 { self.$($uc)+.reg_read(RegisterARM64::SP).unwrap_or(0) }
            fn set_sp(&mut self, v: u64) { let _ = self.$($uc)+.reg_write(RegisterARM64::SP, v); }
            fn pc(&self) -> u64 { self.$($uc)+.reg_read(RegisterARM64::PC).unwrap_or(0) }
            fn tpidr(&self) -> u64 { self.$($uc)+.reg_read(RegisterARM64::TPIDR_EL0).unwrap_or(0) }
            fn set_tpidr(&mut self, v: u64) { let _ = self.$($uc)+.reg_write(RegisterARM64::TPIDR_EL0, v); }
            fn map(&mut self, addr: u64, size: u64) -> Result<()> {
                self.$($uc)+.mem_map(addr, size, Prot::ALL)
                    .map_err(|e| CpuError(format!("map {addr:#x}+{size:#x}: {e:?}")))
            }
            fn unmap(&mut self, addr: u64, size: u64) -> Result<()> {
                self.$($uc)+.mem_unmap(addr, size)
                    .map_err(|e| CpuError(format!("unmap {addr:#x}+{size:#x}: {e:?}")))
            }
            fn protect(&mut self, addr: u64, size: u64, prot: u32) -> Result<()> {
                let mut perms = Prot::NONE;
                if prot & 1 != 0 { perms |= Prot::READ; }
                if prot & 2 != 0 { perms |= Prot::WRITE; }
                if prot & 4 != 0 { perms |= Prot::EXEC; }
                self.$($uc)+.mem_protect(addr, size, perms)
                    .map_err(|e| CpuError(format!("protect {addr:#x}+{size:#x}: {e:?}")))
            }
            fn read(&self, addr: u64, buf: &mut [u8]) -> Result<()> {
                self.$($uc)+.mem_read(addr, buf)
                    .map_err(|_| CpuError(format!("read of unmapped memory {addr:#x} ({} bytes)", buf.len())))
            }
            fn write(&mut self, addr: u64, data: &[u8]) -> Result<()> {
                self.$($uc)+.mem_write(addr, data)
                    .map_err(|_| CpuError(format!("write to unmapped memory {addr:#x} ({} bytes)", data.len())))
            }
            fn run(&mut self, pc: u64, until: u64, traps: &mut dyn Traps) -> Result<()> {
                run_engine(self.$($uc)+.borrow_mut_engine(), pc, until, traps)
            }
            // The engine crashes when a host thread other than its creator drives it.
            fn supports_threads(&self) -> bool { false }
            fn save_context(&self) -> crate::cpu::CpuContext {
                let uc = &self.$($uc)+;
                let mut c = crate::cpu::CpuContext::default();
                for i in 0..31 { c.x[i] = uc.reg_read(xreg(i)).unwrap_or(0); }
                for i in 0..32 {
                    let q = uc.reg_read_long(RegisterARM64::Q0 as i32 + i as i32).unwrap_or_default();
                    if q.len() >= 16 {
                        c.v[2 * i] = u64::from_le_bytes(q[..8].try_into().unwrap());
                        c.v[2 * i + 1] = u64::from_le_bytes(q[8..16].try_into().unwrap());
                    }
                }
                c.sp = uc.reg_read(RegisterARM64::SP).unwrap_or(0);
                c.pc = uc.reg_read(RegisterARM64::PC).unwrap_or(0);
                c.tpidr = uc.reg_read(RegisterARM64::TPIDR_EL0).unwrap_or(0);
                c.pstate = uc.reg_read(RegisterARM64::NZCV).unwrap_or(0) as u32;
                c.fpcr = uc.reg_read(RegisterARM64::FPCR).unwrap_or(0) as u32;
                c.fpsr = uc.reg_read(RegisterARM64::FPSR).unwrap_or(0) as u32;
                c
            }
            fn load_context(&mut self, c: &crate::cpu::CpuContext) {
                let uc = &mut self.$($uc)+;
                for i in 0..31 { let _ = uc.reg_write(xreg(i), c.x[i]); }
                for i in 0..32 {
                    let mut q = [0u8; 16];
                    q[..8].copy_from_slice(&c.v[2 * i].to_le_bytes());
                    q[8..].copy_from_slice(&c.v[2 * i + 1].to_le_bytes());
                    let _ = uc.reg_write_long(RegisterARM64::Q0 as i32 + i as i32, &q);
                }
                let _ = uc.reg_write(RegisterARM64::SP, c.sp);
                let _ = uc.reg_write(RegisterARM64::PC, c.pc);
                let _ = uc.reg_write(RegisterARM64::TPIDR_EL0, c.tpidr);
                let _ = uc.reg_write(RegisterARM64::NZCV, c.pstate as u64);
                let _ = uc.reg_write(RegisterARM64::FPCR, c.fpcr as u64);
                let _ = uc.reg_write(RegisterARM64::FPSR, c.fpsr as u64);
            }
        }
    };
}

/// Gives `run_engine` the engine whether it is owned or borrowed.
trait Engine<'b> {
    fn borrow_mut_engine(&mut self) -> &mut Unicorn<'b, HookData>;
}
impl<'b> Engine<'b> for Unicorn<'b, HookData> {
    fn borrow_mut_engine(&mut self) -> &mut Unicorn<'b, HookData> {
        self
    }
}
impl<'b> Engine<'b> for &mut Unicorn<'b, HookData> {
    fn borrow_mut_engine(&mut self) -> &mut Unicorn<'b, HookData> {
        self
    }
}

impl_cpu!(UnicornCpu, uc);
impl_cpu!(UcView<'_, '_>, uc);

fn run_engine(uc: &mut Unicorn<'_, HookData>, pc: u64, until: u64, traps: &mut dyn Traps) -> Result<()> {
    // Nested runs (a trap handler calling back into guest code) save and restore the handler.
    let ptr: *mut (dyn Traps + '_) = traps;
    let ptr: *mut (dyn Traps + 'static) = unsafe { std::mem::transmute(ptr) };
    let saved = uc.get_data_mut().traps.replace(ptr);
    // Unicorn cannot be halted from another thread the way dynarmic can, so it runs in time
    // slices: whenever one ends short of `until`, other guest threads get a turn.
    const SLICE_US: u64 = 10_000;
    let mut start = pc;
    let r = loop {
        let r = uc.emu_start(start, until, SLICE_US, 0);
        let data = uc.get_data_mut();
        if r.is_err() || data.error.is_some() || data.mem_fault.is_some() {
            break r;
        }
        let now = uc.reg_read(RegisterARM64::PC).unwrap_or(until);
        if now == until {
            break r;
        }
        let mut view = UcView { uc: &mut *uc };
        if let Err(e) = traps.preempted(&mut view) {
            uc.get_data_mut().error = Some(e);
            break r;
        }
        start = uc.reg_read(RegisterARM64::PC).unwrap_or(now);
    };
    let data = uc.get_data_mut();
    data.traps = saved;
    if let Some(e) = data.error.take() {
        return Err(e);
    }
    if let Some(fault) = data.mem_fault.take() {
        let pc = uc.reg_read(RegisterARM64::PC).unwrap_or(0);
        return Err(CpuError(format!("{fault} at pc {pc:#x}")));
    }
    r.map_err(|e| {
        let pc = uc.reg_read(RegisterARM64::PC).unwrap_or(0);
        CpuError(format!("{e:?} at pc {pc:#x}"))
    })
}

#[cfg(test)]
mod tests {
    use super::*;

    struct Count(Vec<u32>);
    impl Traps for Count {
        fn svc(&mut self, cpu: &mut dyn Cpu, imm: u32, _pc: u64) -> Result<()> {
            self.0.push(imm);
            // Emulate a host function: x0 = x0 * 3
            let v = cpu.x(0);
            cpu.set_x(0, v * 3);
            Ok(())
        }
    }

    #[test]
    fn svc_trap_returns_into_guest() {
        let mut cpu = UnicornCpu::new().unwrap();
        cpu.map(0x10000, 0x1000).unwrap();
        // mov x0, #7 ; svc #1 ; add x0, x0, #1 ; fmov d0, x0 ; nop(end)
        let code: [u32; 5] = [0xd28000e0, 0xd4000021, 0x91000400, 0x9e670000, 0xd503201f];
        let bytes: Vec<u8> = code.iter().flat_map(|w| w.to_le_bytes()).collect();
        cpu.write(0x10000, &bytes).unwrap();
        let mut t = Count(vec![]);
        cpu.run(0x10000, 0x10010, &mut t).unwrap();
        assert_eq!(t.0, vec![1]);
        assert_eq!(cpu.x(0), 22);
        assert_eq!(cpu.d(0), 22);
    }
}
