//! Reading the arguments of guest calls: fixed and variadic arguments per AAPCS64, `va_list`
//! structures, and JNI `jvalue` arrays.

use crate::cpu::{Cpu, Result};

pub enum ArgSrc {
    /// Arguments as passed to a (variadic) function: next general/FP register, then the stack.
    Regs { gr: usize, vr: usize, stack: u64 },
    /// An AAPCS64 `va_list`: { __stack, __gr_top, __vr_top, __gr_offs, __vr_offs }.
    VaList { stack: u64, gr_top: u64, vr_top: u64, gr_offs: i32, vr_offs: i32 },
    /// A `jvalue[]` (8 bytes per element).
    Array { ptr: u64 },
}

impl ArgSrc {
    /// Variadic arguments that follow `fixed_gr` general-purpose (and `fixed_vr` FP) arguments.
    pub fn varargs(cpu: &dyn Cpu, fixed_gr: usize, fixed_vr: usize) -> Self {
        ArgSrc::Regs { gr: fixed_gr, vr: fixed_vr, stack: cpu.sp() }
    }

    pub fn va_list(cpu: &dyn Cpu, addr: u64) -> Result<Self> {
        Ok(ArgSrc::VaList {
            stack: cpu.read_u64(addr)?,
            gr_top: cpu.read_u64(addr + 8)?,
            vr_top: cpu.read_u64(addr + 16)?,
            gr_offs: cpu.read_u32(addr + 24)? as i32,
            vr_offs: cpu.read_u32(addr + 28)? as i32,
        })
    }

    /// Next integer-class argument (int, long, pointer), as 64 bits.
    pub fn next_int(&mut self, cpu: &dyn Cpu) -> Result<u64> {
        match self {
            ArgSrc::Regs { gr, stack, .. } => {
                if *gr < 8 {
                    *gr += 1;
                    Ok(cpu.x(*gr - 1))
                } else {
                    let v = cpu.read_u64(*stack)?;
                    *stack += 8;
                    Ok(v)
                }
            }
            ArgSrc::VaList { stack, gr_top, gr_offs, .. } => {
                if *gr_offs < 0 {
                    let v = cpu.read_u64(gr_top.wrapping_add(*gr_offs as i64 as u64))?;
                    *gr_offs += 8;
                    Ok(v)
                } else {
                    let v = cpu.read_u64(*stack)?;
                    *stack += 8;
                    Ok(v)
                }
            }
            ArgSrc::Array { ptr } => {
                let v = cpu.read_u64(*ptr)?;
                *ptr += 8;
                Ok(v)
            }
        }
    }

    /// Next floating-point argument as raw double bits (variadic floats are promoted to double).
    pub fn next_double(&mut self, cpu: &dyn Cpu) -> Result<u64> {
        match self {
            ArgSrc::Regs { vr, stack, .. } => {
                if *vr < 8 {
                    *vr += 1;
                    Ok(cpu.d(*vr - 1))
                } else {
                    let v = cpu.read_u64(*stack)?;
                    *stack += 8;
                    Ok(v)
                }
            }
            ArgSrc::VaList { stack, vr_top, vr_offs, .. } => {
                if *vr_offs < 0 {
                    let v = cpu.read_u64(vr_top.wrapping_add(*vr_offs as i64 as u64))?;
                    *vr_offs += 16;
                    Ok(v)
                } else {
                    let v = cpu.read_u64(*stack)?;
                    *stack += 8;
                    Ok(v)
                }
            }
            ArgSrc::Array { ptr } => {
                let v = cpu.read_u64(*ptr)?;
                *ptr += 8;
                Ok(v)
            }
        }
    }

    /// Next JNI argument of Java type `ty` (one of ZBCSIJFDL), as `jvalue` bits.
    pub fn next_jvalue(&mut self, cpu: &dyn Cpu, ty: u8) -> Result<u64> {
        let is_array = matches!(self, ArgSrc::Array { .. });
        Ok(match ty {
            b'F' => {
                let raw = self.next_double(cpu)?;
                if is_array {
                    raw & 0xffff_ffff
                } else {
                    (f64::from_bits(raw) as f32).to_bits() as u64
                }
            }
            b'D' => self.next_double(cpu)?,
            b'J' | b'L' => self.next_int(cpu)?,
            b'Z' => self.next_int(cpu)? & 0xff,
            b'B' => self.next_int(cpu)? as i8 as i64 as u64,
            b'C' => self.next_int(cpu)? & 0xffff,
            b'S' => self.next_int(cpu)? as i16 as i64 as u64,
            _ => self.next_int(cpu)? as i32 as i64 as u64,
        })
    }
}
