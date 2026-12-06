//! Guest heap for the HLE malloc family: size-class free lists over a region that is mapped
//! into the guest in chunks as it grows.

use crate::cpu::{err, Cpu, Result};
use std::collections::HashMap;

const CHUNK: u64 = 4 << 20;

pub struct Heap {
    base: u64,
    limit: u64,
    top: u64,
    mapped_end: u64,
    /// Allocated block -> its rounded size.
    sizes: HashMap<u64, u64>,
    /// Rounded size -> free blocks of exactly that size.
    free: HashMap<u64, Vec<u64>>,
    pub in_use: u64,
}

/// Small sizes round to 16 bytes, then to powers of two up to 1 MB, then to whole pages.
fn class(size: u64) -> u64 {
    let s = size.max(1);
    if s <= 256 {
        (s + 15) & !15
    } else if s <= (1 << 20) {
        s.next_power_of_two()
    } else {
        (s + 0xfff) & !0xfff
    }
}

impl Heap {
    pub fn new(base: u64, limit: u64) -> Self {
        Heap { base, limit, top: base, mapped_end: base, sizes: HashMap::new(), free: HashMap::new(), in_use: 0 }
    }

    pub fn alloc(&mut self, cpu: &mut dyn Cpu, size: u64, align: u64) -> Result<u64> {
        let c = class(size);
        let addr = if align <= 16 {
            match self.free.get_mut(&c).and_then(|v| v.pop()) {
                Some(a) => a,
                None => self.bump(cpu, c, 16)?,
            }
        } else {
            self.bump(cpu, c, align)?
        };
        self.sizes.insert(addr, c);
        self.in_use += c;
        Ok(addr)
    }

    fn bump(&mut self, cpu: &mut dyn Cpu, size: u64, align: u64) -> Result<u64> {
        let addr = (self.top + align - 1) & !(align - 1);
        let end = addr + size;
        if end > self.limit {
            return err(format!("guest heap exhausted ({} MB in use)", self.in_use >> 20));
        }
        while self.mapped_end < end {
            let grow = ((end - self.mapped_end + CHUNK - 1) / CHUNK) * CHUNK;
            cpu.map(self.mapped_end, grow)?;
            self.mapped_end += grow;
        }
        self.top = end;
        Ok(addr)
    }

    /// Returns the usable size of a live block, or None if `addr` is not one.
    pub fn size_of(&self, addr: u64) -> Option<u64> {
        self.sizes.get(&addr).copied()
    }

    pub fn free(&mut self, addr: u64) -> Result<()> {
        if addr == 0 {
            return Ok(());
        }
        match self.sizes.remove(&addr) {
            Some(c) => {
                self.in_use -= c;
                self.free.entry(c).or_default().push(addr);
                Ok(())
            }
            None => err(format!("free of invalid pointer {addr:#x}")),
        }
    }

    pub fn contains(&self, addr: u64) -> bool {
        addr >= self.base && addr < self.limit
    }
}
