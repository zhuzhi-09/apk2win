//! Guest process (`SharedProc`), guest threads (`GuestThread`), VMA tracking,
//! `fork`/`vfork`/`execve`/`CLONE_THREAD`, POSIX signals (`rt_sigreturn`), and `svc` loop.

use std::collections::{HashMap, HashSet, VecDeque};
use std::sync::atomic::{AtomicBool, AtomicI32, AtomicU32, AtomicUsize, Ordering};
use std::sync::{Arc, Condvar, Mutex};

use crate::cpu::{Cpu, Preempter};
use crate::dynarmic_cpu::{DynarmicCpu, DynarmicSpace, RunStop};
use crate::threads::FutexWaiter;

use super::elf;
use super::fd::{FdTable, ShmMapping};
use super::syscall::{self, SyscallOutcome};
use super::Kernel;

pub const MMAP_MIN_ADDR: u64 = 0x1_0000_0000;
/// Top of the mmap search window (the guest space is 128 GiB, see shim.cpp kSpaceBits). The
/// initial stack and the sigreturn page sit inside it near 16 GiB as ordinary VMAs.
pub const MMAP_MAX_ADDR: u64 = 0x1f_e000_0000;
pub const BRK_MAX_ADDR: u64 = 0x0_4000_0000;
pub const SIGRETURN_TRAMPOLINE: u64 = 0x3_f001_0000;
pub const CODE_CACHE_BYTES: u64 = 16 * 1024 * 1024;
pub const WORKER_CODE_CACHE_BYTES: u64 = 8 * 1024 * 1024;

pub const SA_ONSTACK: u64 = 0x0800_0000;
pub const SA_RESTORER: u64 = 0x0400_0000;
pub const SA_NODEFER: u64 = 0x4000_0000;

#[derive(Clone, Copy, Default, Debug)]
pub struct GuestSigAction {
    pub handler: u64,
    pub flags: u64,
    pub restorer: u64,
    pub mask: u64,
}

#[derive(Clone, Debug)]
pub struct Vma {
    pub start: u64,
    pub end: u64,
    pub prot: u32,
    pub label: String,
    pub shm: Option<Arc<ShmMapping>>,
    pub shm_off: u64,
    pub committed: bool,
    /// File offset of `start` for a file mapping (the /proc/<pid>/maps offset column).
    pub file_off: u64,
    /// `true` for `MAP_SHARED` mappings (`s` in `/proc/<pid>/maps`), `false` for `MAP_PRIVATE` (`p`).
    pub shared: bool,
}

#[derive(Clone, Default)]
pub struct VmaTable {
    pub list: Vec<Vma>,
}

/// Whether a VMA label names a file ("[anon]", "[stack]", ... do not); anonymous
/// mappings show offset 0 in /proc/<pid>/maps, as on Linux.
pub fn is_file_label(label: &str) -> bool {
    !label.is_empty() && !label.starts_with('[')
}

impl VmaTable {
    pub fn find_free(&self, size: u64, min_addr: u64, max_addr: u64) -> Option<u64> {
        let mut cur = min_addr;
        for v in &self.list {
            if v.end <= cur {
                continue;
            }
            if v.start >= max_addr {
                break;
            }
            if v.start.saturating_sub(cur) >= size {
                return Some(cur);
            }
            cur = cur.max(v.end);
        }
        if max_addr.saturating_sub(cur) >= size {
            Some(cur)
        } else {
            None
        }
    }

    pub fn is_any_mapped(&self, start: u64, end: u64) -> bool {
        self.list.iter().any(|v| v.start < end && v.end > start)
    }

    pub fn insert_replace(
        &mut self,
        start: u64,
        end: u64,
        prot: u32,
        label: String,
        shm: Option<Arc<ShmMapping>>,
        shm_off: u64,
        committed: bool,
    ) {
        self.remove_range(start, end);
        self.list.push(Vma {
            start,
            end,
            prot,
            label,
            shm,
            shm_off,
            committed,
            file_off: 0,
            shared: false,
        });
        self.list.sort_by_key(|v| v.start);
        self.coalesce();
    }

    pub fn coalesce(&mut self) {
        if self.list.len() < 2 {
            return;
        }
        let mut merged: Vec<Vma> = Vec::with_capacity(self.list.len());
        for v in self.list.drain(..) {
            if let Some(last) = merged.last_mut() {
                if last.end == v.start
                    && last.prot == v.prot
                    && last.label == v.label
                    && last.committed == v.committed
                    && last.shared == v.shared
                    && last.shm.is_none()
                    && v.shm.is_none()
                    && (!is_file_label(&v.label)
                        || v.file_off == last.file_off + (last.end - last.start))
                {
                    last.end = v.end;
                    continue;
                }
            }
            merged.push(v);
        }
        self.list = merged;
    }

    pub fn remove_range(&mut self, start: u64, end: u64) {
        let mut next = Vec::with_capacity(self.list.len() + 2);
        for v in self.list.drain(..) {
            if v.end <= start || v.start >= end {
                next.push(v);
                continue;
            }
            if v.start < start {
                next.push(Vma {
                    start: v.start,
                    end: start,
                    prot: v.prot,
                    label: v.label.clone(),
                    shm: v.shm.clone(),
                    shm_off: v.shm_off,
                    committed: v.committed,
                    file_off: v.file_off,
                    shared: v.shared,
                });
            }
            if v.end > end {
                let delta = end - v.start;
                next.push(Vma {
                    start: end,
                    end: v.end,
                    prot: v.prot,
                    label: v.label,
                    shm: v.shm,
                    shm_off: v.shm_off + delta,
                    committed: v.committed,
                    file_off: v.file_off + delta,
                    shared: v.shared,
                });
            }
        }
        self.list = next;
    }

    pub fn protect_range(&mut self, start: u64, end: u64, prot: u32) {
        let mut next = Vec::with_capacity(self.list.len() + 2);
        for v in self.list.drain(..) {
            if v.end <= start || v.start >= end {
                next.push(v);
                continue;
            }
            if v.start < start {
                next.push(Vma {
                    start: v.start,
                    end: start,
                    prot: v.prot,
                    label: v.label.clone(),
                    shm: v.shm.clone(),
                    shm_off: v.shm_off,
                    committed: v.committed,
                    file_off: v.file_off,
                    shared: v.shared,
                });
            }
            let mid_start = v.start.max(start);
            let mid_end = v.end.min(end);
            next.push(Vma {
                start: mid_start,
                end: mid_end,
                prot,
                label: v.label.clone(),
                shm: v.shm.clone(),
                shm_off: v.shm_off + (mid_start - v.start),
                committed: v.committed || prot != 0,
                file_off: v.file_off + (mid_start - v.start),
                shared: v.shared,
            });
            if v.end > end {
                next.push(Vma {
                    start: end,
                    end: v.end,
                    prot: v.prot,
                    label: v.label,
                    shm: v.shm,
                    shm_off: v.shm_off + (end - v.start),
                    committed: v.committed,
                    file_off: v.file_off + (end - v.start),
                    shared: v.shared,
                });
            }
        }
        self.list = next;
        self.coalesce();
    }

    /// Records that [start, end) maps a file from offset `off` (call right after mapping it).
    pub fn set_file_off(&mut self, start: u64, end: u64, off: u64) {
        for v in self.list.iter_mut() {
            if v.start >= start && v.end <= end {
                v.file_off = off + (v.start - start);
            }
        }
    }

    /// Marks [start, end) as shared (`MAP_SHARED`, `s` in `/proc/<pid>/maps`).
    pub fn set_shared(&mut self, start: u64, end: u64, shared: bool) {
        for v in self.list.iter_mut() {
            if v.start >= start && v.end <= end {
                v.shared = shared;
            }
        }
    }

    /// Names anonymous VMAs overlapping [start, end) (`prctl(PR_SET_VMA, PR_SET_VMA_ANON_NAME)`).
    pub fn set_anon_name(&mut self, start: u64, end: u64, name: Option<&str>) {
        if start >= end {
            return;
        }
        let new_label = match name {
            Some(n) if !n.is_empty() => format!("[anon:{n}]"),
            _ => "[anon]".to_string(),
        };
        let mut next = Vec::with_capacity(self.list.len() + 2);
        for v in self.list.drain(..) {
            if v.end <= start || v.start >= end || is_file_label(&v.label) {
                next.push(v);
                continue;
            }
            if v.start < start {
                next.push(Vma {
                    start: v.start,
                    end: start,
                    prot: v.prot,
                    label: v.label.clone(),
                    shm: v.shm.clone(),
                    shm_off: v.shm_off,
                    committed: v.committed,
                    file_off: v.file_off,
                    shared: v.shared,
                });
            }
            let mid_start = v.start.max(start);
            let mid_end = v.end.min(end);
            next.push(Vma {
                start: mid_start,
                end: mid_end,
                prot: v.prot,
                label: new_label.clone(),
                shm: v.shm.clone(),
                shm_off: v.shm_off + (mid_start - v.start),
                committed: v.committed,
                file_off: v.file_off + (mid_start - v.start),
                shared: v.shared,
            });
            if v.end > end {
                next.push(Vma {
                    start: end,
                    end: v.end,
                    prot: v.prot,
                    label: v.label,
                    shm: v.shm,
                    shm_off: v.shm_off + (end - v.start),
                    committed: v.committed,
                    file_off: v.file_off + (end - v.start),
                    shared: v.shared,
                });
            }
        }
        self.list = next;
        self.coalesce();
    }

    pub fn format_maps(&self) -> String {
        fn fnv1a_64(s: &str) -> u64 {
            let mut h: u64 = 0xcbf2_9ce4_8422_2325;
            for b in s.as_bytes() {
                h ^= *b as u64;
                h = h.wrapping_mul(0x100_0000_01b3);
            }
            h
        }
        let mut out = String::new();
        for v in &self.list {
            let r = if (v.prot & 1) != 0 { 'r' } else { '-' };
            let w = if (v.prot & 2) != 0 { 'w' } else { '-' };
            let x = if (v.prot & 4) != 0 { 'x' } else { '-' };
            let sp = if v.shared { 's' } else { 'p' };
            let is_file = is_file_label(&v.label);
            let off = if is_file { v.file_off } else { 0 };
            let dev = if is_file { "00:01" } else { "00:00" };
            let ino = if is_file { fnv1a_64(&v.label) } else { 0 };
            if v.label == "[anon]" {
                out.push_str(&format!(
                    "{:08x}-{:08x} {}{}{}{} {:08x} {} {}\n",
                    v.start, v.end, r, w, x, sp, off, dev, ino
                ));
            } else {
                out.push_str(&format!(
                    "{:08x}-{:08x} {}{}{}{} {:08x} {} {}          {}\n",
                    v.start, v.end, r, w, x, sp, off, dev, ino, v.label
                ));
            }
        }
        out
    }
}

pub struct VmState {
    pub space: DynarmicSpace,
    pub vmas: VmaTable,
    pub brk_base: u64,
    pub brk_cur: u64,
    /// `MAP_SHARED` mappings of host files opened for writing (see [`FileWriteback`]).
    pub file_wb: Vec<FileWriteback>,
}

/// A `MAP_SHARED` mapping of a host file opened for writing. The mapping holds a copy of
/// the file; pages the guest changed reach the file on msync, munmap, fork, execve and exit
/// (apt builds its package cache this way). Two mappings of a file do not see each other's
/// writes before that.
#[derive(Clone)]
pub struct FileWriteback {
    pub start: u64,
    pub end: u64,
    pub off: u64,
    /// Its own handle: the path may be renamed or replaced while the mapping lives.
    pub file: Arc<std::fs::File>,
    /// Hash of each page as last read from or written to the file, so that untouched pages
    /// do not overwrite what others wrote there.
    pub pages: Vec<u64>,
}

impl FileWriteback {
    /// `data`: the mapped bytes, a whole number of pages.
    pub fn new(start: u64, off: u64, file: Arc<std::fs::File>, data: &[u8]) -> Self {
        FileWriteback {
            start,
            end: start + data.len() as u64,
            off,
            file,
            pages: data.chunks(4096).map(page_hash).collect(),
        }
    }

    /// The part of the mapping that lies in [s, e), which must overlap it.
    fn slice(&self, s: u64, e: u64) -> Self {
        let (s, e) = (s.max(self.start), e.min(self.end));
        let first = ((s - self.start) / 4096) as usize;
        let n = ((e - s) / 4096) as usize;
        FileWriteback {
            start: s,
            end: e,
            off: self.off + (s - self.start),
            file: self.file.clone(),
            pages: self.pages[first..first + n].to_vec(),
        }
    }
}

fn page_hash(page: &[u8]) -> u64 {
    use std::hash::Hasher;
    let mut h = std::collections::hash_map::DefaultHasher::new();
    h.write(page);
    h.finish()
}

impl VmState {
    /// Writes the pages of [addr, end) the guest changed back to the files mapped shared
    /// there (never past the end of the file, as on Linux).
    pub fn writeback(&mut self, addr: u64, end: u64) {
        use std::os::windows::fs::FileExt;
        let space = &self.space;
        for w in &mut self.file_wb {
            let (s, e) = (w.start.max(addr), w.end.min(end));
            if s >= e {
                continue;
            }
            let flen = w.file.metadata().map(|m| m.len()).unwrap_or(0);
            let mut page = [0u8; 4096];
            for i in ((s - w.start) / 4096)..((e - w.start).div_ceil(4096)) {
                let foff = w.off + i * 4096;
                if foff >= flen {
                    break;
                }
                if space.read(w.start + i * 4096, &mut page).is_err() {
                    continue;
                }
                let h = page_hash(&page);
                if h == w.pages[i as usize] {
                    continue;
                }
                let mut left = &page[..(flen - foff).min(4096) as usize];
                let mut at = foff;
                while !left.is_empty() {
                    match w.file.seek_write(left, at) {
                        Ok(n) if n > 0 => {
                            left = &left[n..];
                            at += n as u64;
                        }
                        _ => break,
                    }
                }
                if left.is_empty() {
                    w.pages[i as usize] = h;
                }
            }
        }
    }

    /// Writes back and forgets the shared file mappings in [addr, end) (munmap, or a new
    /// mapping on top).
    pub fn drop_writeback(&mut self, addr: u64, end: u64) {
        self.writeback(addr, end);
        self.take_writeback(addr, end);
    }

    /// Removes the shared file mappings in [addr, end) and returns them.
    fn take_writeback(&mut self, addr: u64, end: u64) -> Vec<FileWriteback> {
        let mut taken = Vec::new();
        for w in std::mem::take(&mut self.file_wb) {
            if w.end <= addr || w.start >= end {
                self.file_wb.push(w);
                continue;
            }
            if w.start < addr {
                self.file_wb.push(w.slice(w.start, addr));
            }
            if w.end > end {
                self.file_wb.push(w.slice(end, w.end));
            }
            taken.push(w.slice(addr, end));
        }
        taken
    }

    /// mremap moved or grew [old, old + old_size) to [new, new + new_size), which is mapped
    /// and still writable: the shared file mappings follow, and the grown part shows the file.
    /// The cut-off tail of a shrinking mremap must have been dropped before.
    pub fn move_writeback(&mut self, old: u64, old_size: u64, new: u64, new_size: u64) {
        use std::os::windows::fs::FileExt;
        for mut w in self.take_writeback(old, old + old_size) {
            let at_end = w.end == old + old_size;
            w.start = w.start - old + new;
            w.end = w.end - old + new;
            if at_end {
                let mut foff = w.off + (w.end - w.start);
                while w.end < new + new_size {
                    let mut page = [0u8; 4096];
                    let mut n = 0;
                    while n < page.len() {
                        match w.file.seek_read(&mut page[n..], foff + n as u64) {
                            Ok(k) if k > 0 => n += k,
                            _ => break,
                        }
                    }
                    if n > 0 {
                        let _ = self.space.write(w.end, &page);
                    }
                    w.pages.push(page_hash(&page));
                    w.end += 4096;
                    foff += 4096;
                }
            }
            self.file_wb.push(w);
        }
    }

    pub fn map_range_allow_overlap(
        &mut self,
        addr: u64,
        size: u64,
        prot: u32,
        label: &str,
    ) -> Result<(), String> {
        if size == 0 {
            return Ok(());
        }
        let end = addr.checked_add(size).ok_or_else(|| "overflow".to_string())?;
        let mut p = addr;
        while p < end {
            while p < end && self.space.is_mapped(p, 0x1000) {
                let _ = self.space.protect(p, 0x1000, 7);
                p += 0x1000;
            }
            if p >= end {
                break;
            }
            let run_start = p;
            while p < end && !self.space.is_mapped(p, 0x1000) {
                p += 0x1000;
            }
            self.space.map(run_start, p - run_start).map_err(|e| e.0)?;
        }
        self.space.protect(addr, size, prot).map_err(|e| e.0)?;
        self.vmas
            .insert_replace(addr, end, prot, label.to_string(), None, 0, true);
        Ok(())
    }

    pub fn reserve_range(&mut self, addr: u64, size: u64, label: &str) -> Result<(), String> {
        if size == 0 {
            return Ok(());
        }
        let end = addr.checked_add(size).ok_or_else(|| "overflow".to_string())?;
        let slices: Vec<(u64, u64)> = self
            .vmas
            .list
            .iter()
            .filter(|v| v.committed && v.end > addr && v.start < end)
            .map(|v| (v.start.max(addr), v.end.min(end)))
            .collect();
        for (s, e) in slices {
            let mut p = s;
            while p < e {
                while p < e && !self.space.is_mapped(p, 0x1000) {
                    p += 0x1000;
                }
                if p >= e {
                    break;
                }
                let run_start = p;
                while p < e && self.space.is_mapped(p, 0x1000) {
                    p += 0x1000;
                }
                self.space
                    .unmap(run_start, p - run_start)
                    .map_err(|e| e.0)?;
            }
        }
        self.vmas
            .insert_replace(addr, end, 0, label.to_string(), None, 0, false);
        Ok(())
    }

    pub fn map_external_shm(
        &mut self,
        addr: u64,
        size: u64,
        prot: u32,
        label: &str,
        shm: Arc<ShmMapping>,
        shm_off: u64,
    ) -> Result<(), String> {
        if size == 0 {
            return Ok(());
        }
        let end = addr.checked_add(size).ok_or_else(|| "overflow".to_string())?;
        let ptr = unsafe { shm.ptr.add(shm_off as usize) };
        self.space
            .map_external(addr, size, ptr, prot)
            .map_err(|e| e.0)?;
        self.vmas
            .insert_replace(addr, end, prot, label.to_string(), Some(shm), shm_off, true);
        Ok(())
    }

    pub fn unmap_range(&mut self, addr: u64, size: u64) -> Result<(), String> {
        if size == 0 {
            return Ok(());
        }
        let end = addr.checked_add(size).ok_or_else(|| "overflow".to_string())?;
        let slices: Vec<(u64, u64)> = self
            .vmas
            .list
            .iter()
            .filter(|v| v.committed && v.end > addr && v.start < end)
            .map(|v| (v.start.max(addr), v.end.min(end)))
            .collect();
        for (s, e) in slices {
            let mut p = s;
            while p < e {
                while p < e && !self.space.is_mapped(p, 0x1000) {
                    p += 0x1000;
                }
                if p >= e {
                    break;
                }
                let run_start = p;
                while p < e && self.space.is_mapped(p, 0x1000) {
                    p += 0x1000;
                }
                self.space
                    .unmap(run_start, p - run_start)
                    .map_err(|e| e.0)?;
            }
        }
        self.vmas.remove_range(addr, end);
        Ok(())
    }

    pub fn protect_range(&mut self, addr: u64, size: u64, prot: u32) -> Result<(), String> {
        if size == 0 {
            return Ok(());
        }
        let end = addr.checked_add(size).ok_or_else(|| "overflow".to_string())?;
        let slices: Vec<(u64, u64, bool)> = self
            .vmas
            .list
            .iter()
            .filter(|v| v.end > addr && v.start < end)
            .map(|v| (v.start.max(addr), v.end.min(end), v.committed))
            .collect();
        for (s, e, committed) in slices {
            if prot == 0 && !committed {
                continue;
            }
            if !committed {
                let mut p = s;
                while p < e {
                    while p < e && self.space.is_mapped(p, 0x1000) {
                        p += 0x1000;
                    }
                    if p >= e {
                        break;
                    }
                    let run_start = p;
                    while p < e && !self.space.is_mapped(p, 0x1000) {
                        p += 0x1000;
                    }
                    self.space
                        .map(run_start, p - run_start)
                        .map_err(|e| e.0)?;
                }
                self.space.protect(s, e - s, prot).map_err(|e| e.0)?;
            } else {
                let mut p = s;
                while p < e {
                    while p < e && !self.space.is_mapped(p, 0x1000) {
                        p += 0x1000;
                    }
                    if p >= e {
                        break;
                    }
                    let run_start = p;
                    while p < e && self.space.is_mapped(p, 0x1000) {
                        p += 0x1000;
                    }
                    self.space
                        .protect(run_start, p - run_start, prot)
                        .map_err(|e| e.0)?;
                }
            }
        }
        self.vmas.protect_range(addr, end, prot);
        Ok(())
    }
}

#[derive(Default)]
pub struct ThreadControl {
    pub pending_signals: VecDeque<i32>,
    pub active_waiter: Option<Arc<FutexWaiter>>,
    pub preempter: Option<Preempter>,
    pub last_pc: u64,
}

/// Set by `WKERNEL_SAMPLE_PC`: turns on the idle-spin detector in `run_loop`.
pub static LAST_SYSCALL_MS: std::sync::atomic::AtomicU64 = std::sync::atomic::AtomicU64::new(0);
/// Last syscall a thread entered: nr, guest pc and tid. Read by the watchdog.
pub static LAST_NR: std::sync::atomic::AtomicU64 = std::sync::atomic::AtomicU64::new(0);
pub static LAST_PC: std::sync::atomic::AtomicU64 = std::sync::atomic::AtomicU64::new(0);
pub static LAST_TID: std::sync::atomic::AtomicI64 = std::sync::atomic::AtomicI64::new(0);
/// First three syscall arguments of the syscall a thread is sitting in.
pub static LAST_A: [std::sync::atomic::AtomicU64; 3] = [
    std::sync::atomic::AtomicU64::new(0),
    std::sync::atomic::AtomicU64::new(0),
    std::sync::atomic::AtomicU64::new(0),
];

pub fn sample_pc_on() -> bool {
    static ON: std::sync::OnceLock<bool> = std::sync::OnceLock::new();
    *ON.get_or_init(|| std::env::var_os("WKERNEL_SAMPLE_PC").is_some())
}

/// `WKERNEL_PC_DUMP=1`: sample the running guest PC once a second (see `run_cli`). Unlike
/// `WKERNEL_SAMPLE_PC` this fires even when no syscall is in flight, which is the only way
/// to catch a guest that spins in user space.
pub fn pc_dump_on() -> bool {
    static ON: std::sync::OnceLock<bool> = std::sync::OnceLock::new();
    *ON.get_or_init(|| std::env::var_os("WKERNEL_PC_DUMP").is_some())
}

pub(crate) fn now_millis() -> u64 {
    std::time::SystemTime::now()
        .duration_since(std::time::UNIX_EPOCH)
        .map(|d| d.as_millis() as u64)
        .unwrap_or(0)
}

thread_local! {
    /// The last memory fault of this guest thread, with a guest backtrace.
    pub(crate) static LAST_FAULT: std::cell::RefCell<Option<String>> =
        const { std::cell::RefCell::new(None) };
    /// WKERNEL_FAULTS: syscalls still to log after a fault (what the handler does).
    pub(crate) static TRACE_AFTER_FAULT: std::cell::Cell<u32> = const { std::cell::Cell::new(0) };
}

pub struct ProcInit {
    pub kernel: Arc<Kernel>,
    pub pid: i32,
    pub ppid: i32,
    pub pgid: i32,
    pub cwd: String,
    pub argv: Vec<String>,
    pub env: Vec<String>,
    pub fds: FdTable,
}

/// A pid namespace. A process restored from a snapshot keeps seeing the pids/tids recorded
/// in the snapshot (bionic and ART cache them), while wkernel uses fresh global ids. Ids
/// crossing the syscall boundary are translated; an id from outside the namespace reads as 0.
pub struct PidNs {
    inner: Mutex<NsMaps>,
}

struct NsMaps {
    to_global: HashMap<i32, i32>,
    to_local: HashMap<i32, i32>,
    next_local: i32,
}

impl PidNs {
    pub fn new(next_local: i32) -> Arc<Self> {
        Arc::new(PidNs {
            inner: Mutex::new(NsMaps {
                to_global: HashMap::new(),
                to_local: HashMap::new(),
                next_local,
            }),
        })
    }

    pub fn map(&self, local: i32, global: i32) {
        let mut g = self.inner.lock().unwrap();
        g.to_global.insert(local, global);
        g.to_local.insert(global, local);
        if local >= g.next_local {
            g.next_local = local + 1;
        }
    }

    /// Give a new global id a local id in this namespace.
    pub fn add(&self, global: i32) -> i32 {
        let mut g = self.inner.lock().unwrap();
        if let Some(&l) = g.to_local.get(&global) {
            return l;
        }
        let l = g.next_local;
        g.next_local += 1;
        g.to_global.insert(l, global);
        g.to_local.insert(global, l);
        l
    }

    pub fn local(&self, global: i32) -> Option<i32> {
        self.inner.lock().unwrap().to_local.get(&global).copied()
    }

    pub fn global(&self, local: i32) -> Option<i32> {
        self.inner.lock().unwrap().to_global.get(&local).copied()
    }
}

pub struct SharedProc {
    pub kernel: Arc<Kernel>,
    pub pid: i32,
    pub ppid: i32,
    pub pgid: AtomicI32,
    pub cwd: Mutex<String>,
    pub exe: Mutex<String>,
    pub comm: Mutex<String>,
    pub cmdline: Mutex<Vec<String>>,
    /// Guest stack address range `[arg_start, arg_end)` of the initial `argv` strings,
    /// mirroring Linux `mm->arg_start..mm->arg_end` so `/proc/<pid>/cmdline` reflects
    /// in-place updates such as Android's `Process.setArgV0`.
    pub arg_range: Mutex<(u64, u64)>,
    pub umask: AtomicU32,
    pub vm: Mutex<VmState>,
    pub fds: Mutex<FdTable>,
    pub futexes: Mutex<HashMap<u64, Vec<Arc<FutexWaiter>>>>,
    pub sigactions: Mutex<HashMap<i32, GuestSigAction>>,
    pub threads: Mutex<HashMap<i32, Arc<Mutex<ThreadControl>>>>,
    pub live_threads: AtomicUsize,
    pub exited: AtomicBool,
    pub exit_code: AtomicI32,
    pub maps_snapshot: Arc<Mutex<String>>,
    pub fd_snapshot: Arc<Mutex<Vec<(i32, String)>>>,
    pub vfork_done: Mutex<Option<Arc<(Mutex<bool>, Condvar)>>>,
    pub gpu: Mutex<super::gpu::GpuState>,
    /// Set while a zygote snapshot is being taken: every other guest thread parks at a
    /// syscall boundary (see `GuestThread::park_frozen`) so its state can be saved.
    pub freeze: AtomicBool,
    pub frozen: Mutex<Vec<FrozenThread>>,
    pub frozen_cv: Condvar,
    /// Pid namespace (set for processes restored from a snapshot and their children).
    pub ns: Mutex<Option<Arc<PidNs>>>,
    /// Credentials: [real, effective, saved] uid and gid. Per process (bionic only changes
    /// them while single-threaded, as zygote does).
    pub cred: Mutex<Cred>,
}

#[derive(Clone, Copy, Default)]
pub struct Cred {
    pub uid: [u32; 3],
    pub gid: [u32; 3],
}

/// A guest thread parked for a snapshot. `ctx.pc` points either at the next instruction
/// or, for a blocking syscall cut short by the freeze, back at its `svc` so that the
/// restored thread simply issues the syscall again.
#[derive(Clone)]
pub struct FrozenThread {
    pub tid: i32,
    pub ctx: crate::cpu::CpuContext,
    pub clear_child_tid: u64,
    pub sigmask: u64,
    pub sigaltstack: [u8; 24],
    pub pending_signals: Vec<i32>,
}

unsafe impl Send for SharedProc {}
unsafe impl Sync for SharedProc {}

impl SharedProc {
    pub fn pid_ns(&self) -> Option<Arc<PidNs>> {
        self.ns.lock().unwrap().clone()
    }

    /// A global pid/tid as this process sees it (0 when outside its namespace).
    pub fn id_out(&self, global: i32) -> i32 {
        match self.pid_ns() {
            Some(ns) => ns.local(global).unwrap_or(0),
            None => global,
        }
    }

    /// A positive pid/tid named by this process, as a global id.
    pub fn id_in(&self, local: i32) -> Option<i32> {
        if local <= 0 {
            return Some(local);
        }
        match self.pid_ns() {
            Some(ns) => ns.global(local),
            None => Some(local),
        }
    }

    /// Enter a freshly allocated global id into this process's namespace.
    pub fn ns_register(&self, global: i32) {
        if let Some(ns) = self.pid_ns() {
            ns.add(global);
        }
    }

    /// True when blocking syscalls must give up: the process is exiting or being frozen.
    pub fn stop_requested(&self) -> bool {
        self.exited.load(Ordering::Acquire) || self.freeze.load(Ordering::Acquire)
    }

    /// Refreshes `/proc/self/maps` and `/proc/self/fd` snapshots.
    /// Caller MUST NOT hold `self.vm` or `self.fds`.
    pub fn refresh_proc_snapshots(&self) {
        let maps = self.vm.lock().unwrap().vmas.format_maps();
        *self.maps_snapshot.lock().unwrap() = maps;
        let fds = self.fds.lock().unwrap().snapshot();
        *self.fd_snapshot.lock().unwrap() = fds;
    }

    pub fn signal_vfork_done(&self) {
        if let Some(done) = self.vfork_done.lock().unwrap().take() {
            let (lock, cv) = &*done;
            *lock.lock().unwrap() = true;
            cv.notify_all();
        }
    }

    pub fn futex_wake(&self, uaddr: u64, count: usize, bitset: u32) -> usize {
        let mut map = self.futexes.lock().unwrap();
        let Some(list) = map.get_mut(&uaddr) else {
            return 0;
        };
        let mut woken = 0usize;
        let mut idx = 0usize;
        while idx < list.len() && woken < count {
            if (list[idx].bitset & bitset) != 0 {
                let w = list.remove(idx);
                w.wake();
                woken += 1;
            } else {
                idx += 1;
            }
        }
        if list.is_empty() {
            map.remove(&uaddr);
        }
        woken
    }

    pub fn futex_wake_all_queues(&self) {
        let mut map = self.futexes.lock().unwrap();
        for (_, list) in map.drain() {
            for w in list {
                w.wake();
            }
        }
        let threads = self.threads.lock().unwrap();
        for tc in threads.values() {
            if let Some(w) = tc.lock().unwrap().active_waiter.as_ref() {
                w.wake();
            }
        }
    }

    pub fn queue_signal_any(&self, sig: i32) {
        let tctrls: Vec<Arc<Mutex<ThreadControl>>> = {
            let map = self.threads.lock().unwrap();
            if let Some(main_t) = map.get(&self.pid) {
                vec![main_t.clone()]
            } else {
                map.values().cloned().collect()
            }
        };
        for tc in tctrls {
            let mut g = tc.lock().unwrap();
            g.pending_signals.push_back(sig);
            if let Some(w) = g.active_waiter.as_ref() {
                w.wake();
            }
            if let Some(p) = g.preempter.as_ref() {
                p();
            }
        }
        self.kernel.fb.wake_all();
    }

    pub fn wake_all_blocked(&self) {
        self.futex_wake_all_queues();
        let threads = self.threads.lock().unwrap();
        for tc in threads.values() {
            if let Some(p) = tc.lock().unwrap().preempter.as_ref() {
                p();
            }
        }
        self.kernel.fb.wake_all();
    }
}

pub struct GuestThread {
    pub proc: Arc<SharedProc>,
    pub tid: i32,
    pub cpu: DynarmicCpu,
    pub clear_child_tid: u64,
    pub sigmask: u64,
    pub sigaltstack: [u8; 24],
    pub unimpl_warned: HashSet<u64>,
}

/// A thread's preempter points at its CPU: unregister it before the CPU goes away, whatever
/// the path (normal exit, or a thread that never started because a spawn failed).
impl Drop for GuestThread {
    fn drop(&mut self) {
        let tc = self.proc.threads.lock().unwrap().get(&self.tid).cloned();
        if let Some(tc) = tc {
            tc.lock().unwrap().preempter = None;
        }
    }
}

impl GuestThread {
    pub fn make_interrupt_check(&self) -> impl Fn() -> bool {
        let proc = self.proc.clone();
        let tid = self.tid;
        let sigmask = self.sigmask;
        let tctrl = proc.threads.lock().unwrap().get(&tid).cloned();
        move || {
            if proc.stop_requested() {
                return true;
            }
            if let Some(ref tc) = tctrl {
                let g = tc.lock().unwrap();
                if g.pending_signals
                    .iter()
                    .any(|&s| (1..=64).contains(&s) && (sigmask & (1u64 << (s - 1))) == 0)
                {
                    return true;
                }
            }
            false
        }
    }

    pub fn spawn_initial(init: ProcInit) -> Result<Self, String> {
        let mut cpu = DynarmicCpu::new_for_wkernel(CODE_CACHE_BYTES)
            .map_err(|e| format!("dynarmic init: {e}"))?;
        let space = cpu.space_handle();
        let mut vm = VmState {
            space,
            vmas: VmaTable::default(),
            brk_base: 0,
            brk_cur: 0,
            file_wb: Vec::new(),
        };
        let prog = init.argv[0].clone();
        let img = elf::load_program(
            &mut vm,
            &init.kernel.vfs,
            &init.cwd,
            &prog,
            init.argv,
            &init.env,
            init.kernel.trace,
        )
        .map_err(|errno| format!("exec {} failed (errno {})", prog, -errno))?;

        vm.brk_base = img.brk_start;
        vm.brk_cur = img.brk_start;
        cpu.set_sp(img.sp);
        cpu.set_pc(img.entry_pc);
        let preempter = cpu.preempter();

        let maps_snapshot = Arc::new(Mutex::new(vm.vmas.format_maps()));
        let fd_snapshot = Arc::new(Mutex::new(init.fds.snapshot()));

        let mut threads = HashMap::new();
        threads.insert(
            init.pid,
            Arc::new(Mutex::new(ThreadControl {
                preempter,
                last_pc: img.entry_pc,
                ..Default::default()
            })),
        );

        let proc = Arc::new(SharedProc {
            kernel: init.kernel.clone(),
            pid: init.pid,
            ppid: init.ppid,
            pgid: AtomicI32::new(init.pgid),
            cwd: Mutex::new(init.cwd),
            exe: Mutex::new(img.resolved_exe.clone()),
            comm: Mutex::new(img.comm.clone()),
            cmdline: Mutex::new(img.cmdline.clone()),
            arg_range: Mutex::new((img.arg_start, img.arg_end)),
            umask: AtomicU32::new(0o022),
            vm: Mutex::new(vm),
            fds: Mutex::new(init.fds),
            futexes: Mutex::new(HashMap::new()),
            sigactions: Mutex::new(HashMap::new()),
            threads: Mutex::new(threads),
            live_threads: AtomicUsize::new(1),
            exited: AtomicBool::new(false),
            exit_code: AtomicI32::new(0),
            maps_snapshot: maps_snapshot.clone(),
            fd_snapshot: fd_snapshot.clone(),
            vfork_done: Mutex::new(None),
            gpu: Mutex::new(super::gpu::GpuState::default()),
            freeze: AtomicBool::new(false),
            frozen: Mutex::new(Vec::new()),
            frozen_cv: Condvar::new(),
            ns: Mutex::new(None),
            cred: Mutex::new(Cred::default()),
        });

        init.kernel.register_proc(
            proc.pid,
            proc.ppid,
            init.pgid,
            img.comm,
            img.cmdline,
            img.resolved_exe,
            maps_snapshot,
            fd_snapshot,
            Some(Arc::downgrade(&proc)),
        );

        Ok(GuestThread {
            proc,
            tid: init.pid,
            cpu,
            clear_child_tid: 0,
            sigmask: 0,
            sigaltstack: [0; 24],
            unimpl_warned: HashSet::new(),
        })
    }

    /// Kept for call-site clarity around blocking host syscalls; per-thread
    /// `DynarmicCpu` cores run without any global interpreter lock.
    pub fn unlocked<F, R>(&mut self, f: F) -> R
    where
        F: FnOnce() -> R,
    {
        f()
    }

    pub fn exec_program(
        &mut self,
        path: String,
        argv: Vec<String>,
        env: Vec<String>,
    ) -> Result<(), i64> {
        let mut new_cpu =
            DynarmicCpu::new_for_wkernel(CODE_CACHE_BYTES).map_err(|_| -12i64)?;
        let new_space = new_cpu.space_handle();
        let mut new_vm = VmState {
            space: new_space,
            vmas: VmaTable::default(),
            brk_base: 0,
            brk_cur: 0,
            file_wb: Vec::new(),
        };
        let cwd = self.proc.cwd.lock().unwrap().clone();
        match elf::load_program(
            &mut new_vm,
            &self.proc.kernel.vfs,
            &cwd,
            &path,
            argv,
            &env,
            self.proc.kernel.trace,
        ) {
            Ok(img) => {
                new_vm.brk_base = img.brk_start;
                new_vm.brk_cur = img.brk_start;
                new_cpu.set_sp(img.sp);
                new_cpu.set_pc(img.entry_pc);
                let new_preempter = new_cpu.preempter();

                let tctrl = self.proc.threads.lock().unwrap().get(&self.tid).cloned();
                if let Some(ref tc) = tctrl {
                    tc.lock().unwrap().preempter = None;
                }
                {
                    let mut vm = self.proc.vm.lock().unwrap();
                    vm.writeback(0, u64::MAX);
                    *vm = new_vm;
                }
                self.cpu = new_cpu;
                if let Some(ref tc) = tctrl {
                    let mut g = tc.lock().unwrap();
                    g.preempter = new_preempter;
                    g.last_pc = img.entry_pc;
                }

                self.proc.fds.lock().unwrap().close_cloexec();
                self.proc.sigactions.lock().unwrap().clear();
                *self.proc.exe.lock().unwrap() = img.resolved_exe.clone();
                *self.proc.comm.lock().unwrap() = img.comm.clone();
                *self.proc.cmdline.lock().unwrap() = img.cmdline.clone();
                *self.proc.arg_range.lock().unwrap() = (img.arg_start, img.arg_end);
                self.clear_child_tid = 0;
                self.proc.refresh_proc_snapshots();
                self.proc.kernel.update_proc_exec(
                    self.proc.pid,
                    img.comm,
                    img.cmdline,
                    img.resolved_exe,
                );
                self.proc.signal_vfork_done();
                Ok(())
            }
            Err(errno) => Err(errno),
        }
    }

    pub fn spawn_thread(
        &mut self,
        flags: u64,
        child_stack: u64,
        tls: u64,
        parent_tid_ptr: u64,
        child_tid_ptr: u64,
        resume_pc: u64,
    ) -> Result<i32, i64> {
        const CLONE_SETTLS: u64 = 0x0008_0000;
        const CLONE_PARENT_SETTID: u64 = 0x0010_0000;
        const CLONE_CHILD_CLEARTID: u64 = 0x0020_0000;
        const CLONE_CHILD_SETTID: u64 = 0x0100_0000;

        let child_tid = self.proc.kernel.alloc_pid();
        let mut child_cpu = self
            .cpu
            .clone_core(WORKER_CODE_CACHE_BYTES)
            .map_err(|_| -11i64)?;
        let mut child_ctx = self.cpu.save_context();
        child_ctx.x[0] = 0;
        child_ctx.pc = resume_pc;
        if child_stack != 0 {
            child_ctx.sp = child_stack;
        }
        if (flags & CLONE_SETTLS) != 0 {
            child_ctx.tpidr = tls;
        }
        child_cpu.load_context(&child_ctx);
        let child_preempter = child_cpu.preempter();

        self.proc.ns_register(child_tid);
        let local_tid = self.proc.id_out(child_tid);
        if (flags & CLONE_PARENT_SETTID) != 0 && parent_tid_ptr != 0 {
            let _ = self.cpu.write_u32(parent_tid_ptr, local_tid as u32);
        }
        if (flags & CLONE_CHILD_SETTID) != 0 && child_tid_ptr != 0 {
            let _ = self.cpu.write_u32(child_tid_ptr, local_tid as u32);
        }

        self.proc.threads.lock().unwrap().insert(
            child_tid,
            Arc::new(Mutex::new(ThreadControl {
                preempter: child_preempter,
                last_pc: resume_pc,
                ..Default::default()
            })),
        );
        self.proc.live_threads.fetch_add(1, Ordering::AcqRel);

        let child = GuestThread {
            proc: self.proc.clone(),
            tid: child_tid,
            cpu: child_cpu,
            clear_child_tid: if (flags & CLONE_CHILD_CLEARTID) != 0 {
                child_tid_ptr
            } else {
                0
            },
            sigmask: self.sigmask,
            sigaltstack: [0; 24],
            unimpl_warned: HashSet::new(),
        };

        std::thread::Builder::new()
            .name(format!("wkernel-tid-{child_tid}"))
            .stack_size(8 * 1024 * 1024)
            .spawn(move || {
                let mut t = child;
                let _ = t.run_loop();
            })
            .map_err(|_| {
                self.proc.threads.lock().unwrap().remove(&child_tid);
                self.proc.live_threads.fetch_sub(1, Ordering::AcqRel);
                -11i64
            })?;

        Ok(child_tid)
    }

    pub fn fork_child(
        &mut self,
        flags: u64,
        child_stack: u64,
        tls: u64,
        parent_tid_ptr: u64,
        child_tid_ptr: u64,
        resume_pc: u64,
    ) -> Result<i32, i64> {
        const CLONE_SETTLS: u64 = 0x0008_0000;
        const CLONE_PARENT_SETTID: u64 = 0x0010_0000;
        const CLONE_CHILD_CLEARTID: u64 = 0x0020_0000;
        const CLONE_CHILD_SETTID: u64 = 0x0100_0000;
        const CLONE_VFORK: u64 = 0x0000_4000;

        const CLONE_VM: u64 = 0x0000_0100;
        // vfork-style clone (CLONE_VM, as used by posix_spawn and ProcessBuilder): the child
        // borrows the parent's address space until it execs, so nothing is copied.
        let share_vm = (flags & CLONE_VM) != 0;
        let mut child_cpu = if share_vm {
            self.cpu.clone_core(WORKER_CODE_CACHE_BYTES).map_err(|_| -11i64)?
        } else {
            DynarmicCpu::new_for_wkernel(CODE_CACHE_BYTES).map_err(|_| -11i64)?
        };
        let child_space = child_cpu.space_handle();
        let child_preempter = child_cpu.preempter();

        let (child_vmas, child_brk_base, child_brk_cur, child_file_wb) = if share_vm {
            let vm = self.proc.vm.lock().unwrap();
            (vm.vmas.clone(), vm.brk_base, vm.brk_cur, Vec::new())
        } else {
            let mut vm = self.proc.vm.lock().unwrap();
            // The child then writes back only what it changes itself.
            vm.writeback(0, u64::MAX);
            let mut buf = vec![0u8; 64 * 1024];
            for vma in &vm.vmas.list {
                if !vma.committed {
                    continue;
                }
                let size = vma.end - vma.start;
                if let Some(ref shm) = vma.shm {
                    let ptr = unsafe { shm.ptr.add(vma.shm_off as usize) };
                    child_space
                        .map_external(vma.start, size, ptr, vma.prot)
                        .map_err(|_| -12i64)?;
                } else {
                    child_space.map(vma.start, size).map_err(|_| -12i64)?;
                    // Copy only pages the parent has touched; the rest stay lazily zero.
                    let mut off = 0u64;
                    while off < size {
                        let a = vma.start + off;
                        if vm.space.is_committed(a) {
                            let pg = &mut buf[..4096];
                            vm.space.read(a, pg).map_err(|_| -14i64)?;
                            child_space.write(a, pg).map_err(|_| -14i64)?;
                        }
                        off += 4096;
                    }
                    child_space
                        .protect(vma.start, size, vma.prot)
                        .map_err(|_| -12i64)?;
                }
            }
            (vm.vmas.clone(), vm.brk_base, vm.brk_cur, vm.file_wb.clone())
        };

        let child_pid = self.proc.kernel.alloc_pid();
        self.proc.ns_register(child_pid);
        let local_child_pid = self.proc.id_out(child_pid);
        let mut child_ctx = self.cpu.save_context();
        child_ctx.x[0] = 0;
        child_ctx.pc = resume_pc;
        if child_stack != 0 {
            child_ctx.sp = child_stack;
        }
        if (flags & CLONE_SETTLS) != 0 {
            child_ctx.tpidr = tls;
        }
        child_cpu.load_context(&child_ctx);

        if (flags & CLONE_PARENT_SETTID) != 0 && parent_tid_ptr != 0 {
            let _ = self.cpu.write_u32(parent_tid_ptr, local_child_pid as u32);
        }
        if (flags & CLONE_CHILD_SETTID) != 0 && child_tid_ptr != 0 {
            let _ = child_space.write_u32(child_tid_ptr, local_child_pid as u32);
        }

        let is_vfork = (flags & CLONE_VFORK) != 0;
        let vfork_done = if is_vfork {
            Some(Arc::new((Mutex::new(false), Condvar::new())))
        } else {
            None
        };

        let child_vm = VmState {
            space: child_space,
            vmas: child_vmas,
            brk_base: child_brk_base,
            brk_cur: child_brk_cur,
            file_wb: child_file_wb,
        };
        let maps_snapshot = Arc::new(Mutex::new(child_vm.vmas.format_maps()));
        let child_fds = self.proc.fds.lock().unwrap().clone();
        let fd_snapshot = Arc::new(Mutex::new(child_fds.snapshot()));
        let child_sigactions = self.proc.sigactions.lock().unwrap().clone();
        let cwd = self.proc.cwd.lock().unwrap().clone();
        let exe = self.proc.exe.lock().unwrap().clone();
        let comm = self.proc.comm.lock().unwrap().clone();
        let cmdline = self.proc.cmdline.lock().unwrap().clone();
        let pgid = self.proc.pgid.load(Ordering::Relaxed);

        let mut threads = HashMap::new();
        threads.insert(
            child_pid,
            Arc::new(Mutex::new(ThreadControl {
                preempter: child_preempter,
                last_pc: resume_pc,
                ..Default::default()
            })),
        );

        let child_proc = Arc::new(SharedProc {
            kernel: self.proc.kernel.clone(),
            pid: child_pid,
            ppid: self.proc.pid,
            pgid: AtomicI32::new(pgid),
            cwd: Mutex::new(cwd),
            exe: Mutex::new(exe.clone()),
            comm: Mutex::new(comm.clone()),
            cmdline: Mutex::new(cmdline.clone()),
            arg_range: Mutex::new(*self.proc.arg_range.lock().unwrap()),
            umask: AtomicU32::new(self.proc.umask.load(Ordering::Relaxed)),
            vm: Mutex::new(child_vm),
            fds: Mutex::new(child_fds),
            futexes: Mutex::new(HashMap::new()),
            sigactions: Mutex::new(child_sigactions),
            threads: Mutex::new(threads),
            live_threads: AtomicUsize::new(1),
            exited: AtomicBool::new(false),
            exit_code: AtomicI32::new(0),
            maps_snapshot: maps_snapshot.clone(),
            fd_snapshot: fd_snapshot.clone(),
            vfork_done: Mutex::new(vfork_done.clone()),
            gpu: Mutex::new(super::gpu::GpuState::default()),
            freeze: AtomicBool::new(false),
            frozen: Mutex::new(Vec::new()),
            frozen_cv: Condvar::new(),
            ns: Mutex::new(self.proc.pid_ns()),
            cred: Mutex::new(*self.proc.cred.lock().unwrap()),
        });

        self.proc.kernel.register_proc(
            child_pid,
            self.proc.pid,
            pgid,
            comm,
            cmdline,
            exe,
            maps_snapshot,
            fd_snapshot,
            Some(Arc::downgrade(&child_proc)),
        );

        let child_thread = GuestThread {
            proc: child_proc.clone(),
            tid: child_pid,
            cpu: child_cpu,
            clear_child_tid: if (flags & CLONE_CHILD_CLEARTID) != 0 {
                child_tid_ptr
            } else {
                0
            },
            sigmask: self.sigmask,
            sigaltstack: self.sigaltstack,
            unimpl_warned: HashSet::new(),
        };

        std::thread::Builder::new()
            .name(format!("wkernel-pid-{child_pid}"))
            .stack_size(8 * 1024 * 1024)
            .spawn(move || {
                let mut t = child_thread;
                let code = t.run_loop();
                child_proc.signal_vfork_done();
                child_proc.kernel.mark_exited(child_pid, code);
            })
            .map_err(|_| -11i64)?;

        if let Some(done) = vfork_done {
            self.unlocked(|| {
                let (lock, cv) = &*done;
                let mut g = lock.lock().unwrap();
                while !*g {
                    g = cv.wait(g).unwrap();
                }
            });
        }

        Ok(child_pid)
    }

    pub fn deliver_signal(&mut self, signo: i32, si_code: i32, fault_addr: u64) -> bool {
        let act = {
            let map = self.proc.sigactions.lock().unwrap();
            map.get(&signo).copied()
        };
        let Some(act) = act else {
            return false;
        };
        if act.handler == 0 || act.handler == 1 {
            // SIG_DFL or SIG_IGN
            return act.handler == 1;
        }

        let ctx = self.cpu.save_context();
        if self.proc.kernel.trace && signo == 11 {
            eprintln!(
                "[wkernel pid={} tid={}] deliver_signal(SIGSEGV, si_code={si_code}, addr={fault_addr:#x}) pc={} lr={} sp={:#x}",
                self.proc.pid,
                self.tid,
                syscall::vma_label(self, ctx.pc),
                syscall::vma_label(self, ctx.x[30]),
                ctx.sp
            );
        }

        const FRAME_SIZE: u64 = 4688; // 128 (siginfo_t) + 4560 (ucontext_t)
        let alt_sp = u64::from_le_bytes(self.sigaltstack[0..8].try_into().unwrap());
        let alt_flags = i32::from_le_bytes(self.sigaltstack[8..12].try_into().unwrap());
        let alt_size = u64::from_le_bytes(self.sigaltstack[16..24].try_into().unwrap());
        let use_alt = (act.flags & SA_ONSTACK) != 0
            && alt_sp != 0
            && (alt_flags & 2) == 0
            && alt_size >= FRAME_SIZE;

        let frame_sp = if use_alt {
            (alt_sp + alt_size - FRAME_SIZE) & !0xf
        } else {
            ctx.sp.saturating_sub(FRAME_SIZE) & !0xf
        };

        let mut frame = vec![0u8; FRAME_SIZE as usize];
        // siginfo_t at offset 0 (128 bytes)
        frame[0..4].copy_from_slice(&signo.to_le_bytes());
        frame[8..12].copy_from_slice(&si_code.to_le_bytes());
        frame[16..24].copy_from_slice(&fault_addr.to_le_bytes());

        // ucontext_t at offset 128 (4560 bytes)
        let uc = 128usize;
        frame[uc + 16..uc + 40].copy_from_slice(&self.sigaltstack);
        frame[uc + 40..uc + 48].copy_from_slice(&self.sigmask.to_le_bytes());
        // uc_mcontext at uc + 176
        let mc = uc + 176;
        frame[mc..mc + 8].copy_from_slice(&fault_addr.to_le_bytes());
        for i in 0..31 {
            let off = mc + 8 + i * 8;
            frame[off..off + 8].copy_from_slice(&ctx.x[i].to_le_bytes());
        }
        frame[mc + 256..mc + 264].copy_from_slice(&ctx.sp.to_le_bytes());
        frame[mc + 264..mc + 272].copy_from_slice(&ctx.pc.to_le_bytes());
        frame[mc + 272..mc + 280].copy_from_slice(&(ctx.pstate as u64).to_le_bytes());

        // fpsimd_context at mc + 288 (__reserved)
        let fp = mc + 288;
        frame[fp..fp + 4].copy_from_slice(&0x4650_8001u32.to_le_bytes());
        frame[fp + 4..fp + 8].copy_from_slice(&528u32.to_le_bytes());
        frame[fp + 8..fp + 12].copy_from_slice(&ctx.fpsr.to_le_bytes());
        frame[fp + 12..fp + 16].copy_from_slice(&ctx.fpcr.to_le_bytes());
        for i in 0..64 {
            let off = fp + 16 + i * 8;
            frame[off..off + 8].copy_from_slice(&ctx.v[i].to_le_bytes());
        }
        // End record (magic=0, size=0) already zeroed at fp + 528.

        if self.cpu.write(frame_sp, &frame).is_err() {
            return false;
        }

        let uc_addr = frame_sp + 128;
        let lr = if (act.flags & SA_RESTORER) != 0 && act.restorer != 0 {
            act.restorer
        } else {
            SIGRETURN_TRAMPOLINE
        };

        let mut next_ctx = ctx;
        next_ctx.x[0] = signo as u64;
        next_ctx.x[1] = frame_sp;
        next_ctx.x[2] = uc_addr;
        next_ctx.x[30] = lr;
        next_ctx.sp = frame_sp;
        next_ctx.pc = act.handler;
        self.cpu.load_context(&next_ctx);

        self.sigmask |= act.mask;
        if (act.flags & SA_NODEFER) == 0 && (1..=64).contains(&signo) {
            self.sigmask |= 1u64 << (signo - 1);
        }
        true
    }

    pub fn sigreturn(&mut self) -> Result<(), i64> {
        let frame_sp = self.cpu.sp();
        let uc_addr = frame_sp + 128;
        let buf = self.cpu.read_vec(uc_addr, 4560).map_err(|_| -14i64)?;

        self.sigmask = u64::from_le_bytes(buf[40..48].try_into().unwrap());
        let mc = 176usize;
        let mut next = self.cpu.save_context();
        for i in 0..31 {
            let off = mc + 8 + i * 8;
            next.x[i] = u64::from_le_bytes(buf[off..off + 8].try_into().unwrap());
        }
        next.sp = u64::from_le_bytes(buf[mc + 256..mc + 264].try_into().unwrap());
        next.pc = u64::from_le_bytes(buf[mc + 264..mc + 272].try_into().unwrap());
        next.pstate = u64::from_le_bytes(buf[mc + 272..mc + 280].try_into().unwrap()) as u32;
        if std::env::var_os("WKERNEL_FAULTS").is_some() {
            eprintln!(
                "[wkernel pid={} tid={}] sigreturn to {} lr {}",
                self.proc.pid,
                self.tid,
                syscall::vma_label(self, next.pc),
                syscall::vma_label(self, next.x[30])
            );
        }

        let fp = mc + 288;
        let magic = u32::from_le_bytes(buf[fp..fp + 4].try_into().unwrap());
        if magic == 0x4650_8001 {
            next.fpsr = u32::from_le_bytes(buf[fp + 8..fp + 12].try_into().unwrap());
            next.fpcr = u32::from_le_bytes(buf[fp + 12..fp + 16].try_into().unwrap());
            for i in 0..64 {
                let off = fp + 16 + i * 8;
                next.v[i] = u64::from_le_bytes(buf[off..off + 8].try_into().unwrap());
            }
        }
        self.cpu.load_context(&next);
        Ok(())
    }

    pub fn take_pending_signal(&self) -> Option<i32> {
        let tctrl = {
            let map = self.proc.threads.lock().unwrap();
            map.get(&self.tid).cloned()
        }?;
        let mut g = tctrl.lock().unwrap();
        let mut skipped = VecDeque::new();
        let mut picked = None;
        while let Some(sig) = g.pending_signals.pop_front() {
            if picked.is_none() && (1..=64).contains(&sig) && (self.sigmask & (1u64 << (sig - 1))) == 0 {
                picked = Some(sig);
            } else {
                skipped.push_back(sig);
            }
        }
        g.pending_signals = skipped;
        picked
    }

    /// Parks this thread for a snapshot: publishes its state in `proc.frozen` and waits
    /// until the freeze is lifted (snapshot failed) or the process exits (snapshot saved).
    fn park_frozen(&mut self) {
        let pending: Vec<i32> = self
            .proc
            .threads
            .lock()
            .unwrap()
            .get(&self.tid)
            .map(|tc| tc.lock().unwrap().pending_signals.iter().copied().collect())
            .unwrap_or_default();
        let me = FrozenThread {
            tid: self.tid,
            ctx: self.cpu.save_context(),
            clear_child_tid: self.clear_child_tid,
            sigmask: self.sigmask,
            sigaltstack: self.sigaltstack,
            pending_signals: pending,
        };
        let mut g = self.proc.frozen.lock().unwrap();
        g.push(me);
        self.proc.frozen_cv.notify_all();
        while self.proc.freeze.load(Ordering::Acquire) && !self.proc.exited.load(Ordering::Acquire) {
            g = self
                .proc
                .frozen_cv
                .wait_timeout(g, std::time::Duration::from_millis(50))
                .unwrap()
                .0;
        }
        g.retain(|f| f.tid != self.tid);
    }

    pub fn run_loop(&mut self) -> i32 {
        if std::env::var_os("WKERNEL_STACKSTAT").is_none()
            && !super::hoststack::precommit(super::hoststack::GUEST_STACK_COMMIT)
        {
            // No stack to run on safely: the host is out of memory (see hoststack).
            let comm = self.proc.comm.lock().unwrap().clone();
            eprintln!(
                "[wkernel pid={} tid={} ({comm})] killed: out of host memory for its thread stack",
                self.proc.pid, self.tid
            );
            self.proc.exit_code.store(128 + 9, Ordering::Release);
            self.proc.exited.store(true, Ordering::Release);
            self.proc.wake_all_blocked();
        }
        let exit_code = loop {
            if self.proc.exited.load(Ordering::Acquire) {
                break self.proc.exit_code.load(Ordering::Acquire);
            }
            if self.proc.freeze.load(Ordering::Acquire) {
                self.park_frozen();
                continue;
            }

            if let Some(sig) = self.take_pending_signal() {
                if !self.deliver_signal(sig, -6, 0) && sig != 17 && sig != 28 {
                    if matches!(sig, 2 | 3 | 4 | 6 | 7 | 8 | 9 | 11 | 15) {
                        break 128 + sig;
                    }
                }
            }

            super::hoststack::report_depth();
            let step = self.cpu.run_step();
            match step {
                Ok(RunStop::Svc {
                    imm,
                    svc_pc,
                    resume_pc,
                }) => {
                    if imm == super::gpu::GPU_SVC_IMM {
                        let (ret, oom) =
                            crate::dynarmic_cpu::with_host_call(|| super::gpu::handle_hypercall(self));
                        if oom {
                            let comm = self.proc.comm.lock().unwrap().clone();
                            eprintln!(
                                "[wkernel pid={} tid={} ({comm})] killed: out of host memory in a GPU call",
                                self.proc.pid, self.tid
                            );
                            self.proc.exit_code.store(128 + 9, Ordering::Release);
                            self.proc.exited.store(true, Ordering::Release);
                            self.proc.wake_all_blocked();
                            break 128 + 9;
                        }
                        self.cpu.set_x(0, ret);
                        self.cpu.set_pc(resume_pc);
                        continue;
                    }
                    if imm != 0 {
                        eprintln!(
                            "[wkernel pid={} tid={}] unexpected svc #{imm} at {svc_pc:#x}",
                            self.proc.pid, self.tid
                        );
                        break 127;
                    }
                    if sample_pc_on() {
                        LAST_SYSCALL_MS.store(now_millis(), Ordering::Relaxed);
                    }
                    match syscall::handle(self, resume_pc) {
                        SyscallOutcome::Continue(-4) if self.proc.freeze.load(Ordering::Acquire) => {
                            // A blocking syscall gave up because of a snapshot freeze: leave
                            // x0 (its first argument) alone and rewind to the `svc`, so the
                            // thread re-issues the call once it is resumed or restored.
                            self.cpu.set_pc(svc_pc);
                        }
                        SyscallOutcome::Continue(ret) => {
                            self.cpu.set_x(0, ret as u64);
                            self.cpu.set_pc(resume_pc);
                        }
                        SyscallOutcome::Execed | SyscallOutcome::SignalReturned => {
                            // CPU registers/PC already updated.
                        }
                        SyscallOutcome::ExitThread(code) => {
                            if self.clear_child_tid != 0 {
                                let _ = self.cpu.write_u32(self.clear_child_tid, 0);
                                self.proc.futex_wake(self.clear_child_tid, 1, u32::MAX);
                            }
                            break code;
                        }
                        SyscallOutcome::ExitGroup(code) => {
                            if self.clear_child_tid != 0 {
                                let _ = self.cpu.write_u32(self.clear_child_tid, 0);
                                self.proc.futex_wake(self.clear_child_tid, 1, u32::MAX);
                            }
                            self.proc.exit_code.store(code, Ordering::Release);
                            self.proc.exited.store(true, Ordering::Release);
                            self.proc.wake_all_blocked();
                            break code;
                        }
                    }
                }
                Ok(RunStop::Preempted) => {
                    let cur_pc = self.cpu.pc();
                    if let Some(tc) = self.proc.threads.lock().unwrap().get(&self.tid).cloned() {
                        tc.lock().unwrap().last_pc = cur_pc;
                    }
                    if sample_pc_on() {
                        static LAST_REPORT: std::sync::atomic::AtomicU64 =
                            std::sync::atomic::AtomicU64::new(0);
                        let now = now_millis();
                        let last_call = LAST_SYSCALL_MS.load(Ordering::Relaxed);
                        if now.saturating_sub(last_call) > 2000
                            && now.saturating_sub(LAST_REPORT.load(Ordering::Relaxed)) > 2000
                        {
                            LAST_REPORT.store(now, Ordering::Relaxed);
                            let bt = syscall::guest_backtrace(&self.cpu, cur_pc);
                            for (what, addr) in bt.iter().take(12) {
                                eprintln!(
                                    "[spin pid={} tid={}] {what} {addr:#x} {}",
                                    self.proc.pid,
                                    self.tid,
                                    syscall::vma_label(self, *addr)
                                );
                            }
                        }
                    }
                }
                Ok(RunStop::MemoryFault {
                    addr,
                    is_write: _,
                    is_mapped,
                    out_of_memory,
                }) => {
                    if out_of_memory {
                        // What Linux's OOM killer does: SIGKILL the process. A SIGSEGV would
                        // let its handler run into the same refused commit again and again.
                        let comm = self.proc.comm.lock().unwrap().clone();
                        eprintln!(
                            "[wkernel pid={} tid={} ({comm})] killed: out of host memory at {addr:#x}",
                            self.proc.pid, self.tid
                        );
                        self.proc.exit_code.store(128 + 9, Ordering::Release);
                        self.proc.exited.store(true, Ordering::Release);
                        self.proc.wake_all_blocked();
                        break 128 + 9;
                    }
                    let in_vma = is_mapped
                        || self.proc.vm.lock().unwrap().vmas.is_any_mapped(addr, addr + 1);
                    let si_code = if in_vma { 2 } else { 1 }; // SEGV_ACCERR : SEGV_MAPERR
                    // Remember where; printed if the program then dies of it (ART handles
                    // most of these itself: implicit null checks).
                    let pc = self.cpu.pc();
                    let bt = syscall::guest_backtrace(&self.cpu, pc)
                        .into_iter()
                        .take(16)
                        .map(|(k, a)| format!("\n    {k} {}", syscall::vma_label(self, a)))
                        .collect::<String>();
                    let msg = format!("fault addr {addr:#x} at {}{bt}", syscall::vma_label(self, pc));
                    static ALL_FAULTS: std::sync::OnceLock<bool> = std::sync::OnceLock::new();
                    if *ALL_FAULTS.get_or_init(|| std::env::var_os("WKERNEL_FAULTS").is_some()) {
                        let act = self.proc.sigactions.lock().unwrap().get(&11).cloned();
                        let handler = act.as_ref().map_or(0, |a| a.handler);
                        eprintln!(
                            "[wkernel pid={} tid={}] {msg}\n    SIGSEGV handler {} flags {:#x} altstack {:02x?}",
                            self.proc.pid,
                            self.tid,
                            syscall::vma_label(self, handler),
                            act.as_ref().map_or(0, |a| a.flags),
                            &self.sigaltstack[..]
                        );
                        TRACE_AFTER_FAULT.with(|c| c.set(60));
                    }
                    LAST_FAULT.with(|f| {
                        let mut f = f.borrow_mut();
                        // The same fault again right after the handler ran: bionic's crash
                        // handler returned to let the default action kill the process.
                        if f.as_deref() == Some(msg.as_str()) {
                            let comm = self.proc.comm.lock().unwrap().clone();
                            eprintln!(
                                "[wkernel pid={} tid={} ({comm})] fatal SIGSEGV: {msg}",
                                self.proc.pid, self.tid
                            );
                        }
                        *f = Some(msg);
                    });
                    if !self.deliver_signal(11, si_code, addr) {
                        let pc = self.cpu.pc();
                        let sp = self.cpu.sp();
                        let comm = self.proc.comm.lock().unwrap().clone();
                        eprintln!(
                            "[wkernel pid={} tid={} ({})] SIGSEGV at pc={:#x} addr={:#x} sp={:#x}",
                            self.proc.pid, self.tid, comm, pc, addr, sp
                        );
                        self.proc.exit_code.store(139, Ordering::Release);
                        self.proc.exited.store(true, Ordering::Release);
                        self.proc.wake_all_blocked();
                        break 139;
                    }
                }
                Err(e) => {
                    let pc = self.cpu.pc();
                    let sp = self.cpu.sp();
                    let comm = self.proc.comm.lock().unwrap().clone();
                    eprintln!(
                        "[wkernel pid={} tid={} ({})] cpu fault at pc={:#x} sp={:#x}: {}",
                        self.proc.pid, self.tid, comm, pc, sp, e
                    );
                    self.proc.exit_code.store(139, Ordering::Release);
                    self.proc.exited.store(true, Ordering::Release);
                    self.proc.wake_all_blocked();
                    break 139;
                }
            }
        };

        // Clear preempter and unregister BEFORE GuestThread::cpu is dropped.
        if let Some(tc) = self.proc.threads.lock().unwrap().remove(&self.tid) {
            tc.lock().unwrap().preempter = None;
        }
        let remaining = self.proc.live_threads.fetch_sub(1, Ordering::AcqRel) - 1;
        if remaining == 0 {
            self.proc.signal_vfork_done();
        }
        exit_code
    }
}
