//! Guest process (`SharedProc`), guest threads (`GuestThread`), VMA tracking,
//! `fork`/`vfork`/`execve`/`CLONE_THREAD`, POSIX signals (`rt_sigreturn`), and `svc` loop.

use std::cell::UnsafeCell;
use std::collections::{HashMap, HashSet, VecDeque};
use std::sync::atomic::{AtomicBool, AtomicI32, AtomicU32, AtomicUsize, Ordering};
use std::sync::{Arc, Condvar, Mutex};

use crate::cpu::{Cpu, CpuContext, Preempter};
use crate::dynarmic_cpu::{DynarmicCpu, RunStop};
use crate::threads::{FutexWaiter, Gil};

use super::elf;
use super::fd::{FdTable, ShmMapping};
use super::syscall::{self, SyscallOutcome};
use super::Kernel;

pub const MMAP_MIN_ADDR: u64 = 0x1_0000_0000;
pub const MMAP_MAX_ADDR: u64 = 0x3_e000_0000;
pub const BRK_MAX_ADDR: u64 = 0x0_4000_0000;
pub const SIGRETURN_TRAMPOLINE: u64 = 0x3_f001_0000;
pub const CODE_CACHE_BYTES: u64 = 8 * 1024 * 1024;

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
}

#[derive(Clone, Default)]
pub struct VmaTable {
    pub list: Vec<Vma>,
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
                    && last.shm.is_none()
                    && v.shm.is_none()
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
                });
            }
        }
        self.list = next;
        self.coalesce();
    }

    pub fn format_maps(&self) -> String {
        let mut out = String::new();
        for v in &self.list {
            let r = if (v.prot & 1) != 0 { 'r' } else { '-' };
            let w = if (v.prot & 2) != 0 { 'w' } else { '-' };
            let x = if (v.prot & 4) != 0 { 'x' } else { '-' };
            out.push_str(&format!(
                "{:08x}-{:08x} {}{}{}p 00000000 00:00 0          {}\n",
                v.start, v.end, r, w, x, v.label
            ));
        }
        out
    }
}

pub struct VmState {
    pub cpu: Box<DynarmicCpu>,
    pub vmas: VmaTable,
    pub brk_base: u64,
    pub brk_cur: u64,
}

impl VmState {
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
            while p < end && self.cpu.is_mapped(p, 0x1000) {
                let _ = self.cpu.protect(p, 0x1000, 7);
                p += 0x1000;
            }
            if p >= end {
                break;
            }
            let run_start = p;
            while p < end && !self.cpu.is_mapped(p, 0x1000) {
                p += 0x1000;
            }
            self.cpu.map(run_start, p - run_start).map_err(|e| e.0)?;
        }
        self.cpu.protect(addr, size, prot).map_err(|e| e.0)?;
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
                while p < e && !self.cpu.is_mapped(p, 0x1000) {
                    p += 0x1000;
                }
                if p >= e {
                    break;
                }
                let run_start = p;
                while p < e && self.cpu.is_mapped(p, 0x1000) {
                    p += 0x1000;
                }
                self.cpu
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
        self.cpu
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
                while p < e && !self.cpu.is_mapped(p, 0x1000) {
                    p += 0x1000;
                }
                if p >= e {
                    break;
                }
                let run_start = p;
                while p < e && self.cpu.is_mapped(p, 0x1000) {
                    p += 0x1000;
                }
                self.cpu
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
                    while p < e && self.cpu.is_mapped(p, 0x1000) {
                        p += 0x1000;
                    }
                    if p >= e {
                        break;
                    }
                    let run_start = p;
                    while p < e && !self.cpu.is_mapped(p, 0x1000) {
                        p += 0x1000;
                    }
                    self.cpu
                        .map(run_start, p - run_start)
                        .map_err(|e| e.0)?;
                }
                self.cpu.protect(s, e - s, prot).map_err(|e| e.0)?;
            } else {
                let mut p = s;
                while p < e {
                    while p < e && !self.cpu.is_mapped(p, 0x1000) {
                        p += 0x1000;
                    }
                    if p >= e {
                        break;
                    }
                    let run_start = p;
                    while p < e && self.cpu.is_mapped(p, 0x1000) {
                        p += 0x1000;
                    }
                    self.cpu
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

pub struct SharedProc {
    pub kernel: Arc<Kernel>,
    pub pid: i32,
    pub ppid: i32,
    pub pgid: AtomicI32,
    pub cwd: Mutex<String>,
    pub exe: Mutex<String>,
    pub comm: Mutex<String>,
    pub cmdline: Mutex<Vec<String>>,
    pub umask: AtomicU32,
    pub gil: Gil,
    pub preempter_slot: Arc<Mutex<Option<Preempter>>>,
    vm: UnsafeCell<VmState>,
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
}

unsafe impl Send for SharedProc {}
unsafe impl Sync for SharedProc {}

impl SharedProc {
    /// Safety: caller MUST currently hold `self.gil`.
    #[allow(clippy::mut_from_ref)]
    pub unsafe fn vm(&self) -> &mut VmState {
        debug_assert!(self.gil.held_by_me());
        &mut *self.vm.get()
    }

    pub fn refresh_proc_snapshots(&self) {
        if self.gil.held_by_me() {
            let maps = unsafe { self.vm().vmas.format_maps() };
            *self.maps_snapshot.lock().unwrap() = maps;
        }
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
        }
        if let Some(p) = self.preempter_slot.lock().unwrap().as_ref() {
            p();
        }
        self.kernel.fb.wake_all();
    }

    pub fn wake_all_blocked(&self) {
        self.futex_wake_all_queues();
        self.kernel.fb.wake_all();
    }
}

pub struct GuestThread {
    pub proc: Arc<SharedProc>,
    pub tid: i32,
    pub ctx: CpuContext,
    pub clear_child_tid: u64,
    pub sigmask: u64,
    pub sigaltstack: [u8; 24],
    pub unimpl_warned: HashSet<u64>,
}

impl GuestThread {
    pub fn make_interrupt_check(&self) -> impl Fn() -> bool {
        let proc = self.proc.clone();
        let tid = self.tid;
        let sigmask = self.sigmask;
        let tctrl = proc.threads.lock().unwrap().get(&tid).cloned();
        move || {
            if proc.exited.load(Ordering::Acquire) {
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
        let cpu = Box::new(
            DynarmicCpu::new_for_wkernel(CODE_CACHE_BYTES)
                .map_err(|e| format!("dynarmic init: {e}"))?,
        );
        let mut vm = VmState {
            cpu,
            vmas: VmaTable::default(),
            brk_base: 0,
            brk_cur: 0,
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
        vm.cpu.set_sp(img.sp);
        vm.cpu.set_pc(img.entry_pc);
        let ctx = vm.cpu.save_context();
        let preempter = vm.cpu.preempter();

        let maps_snapshot = Arc::new(Mutex::new(vm.vmas.format_maps()));
        let fd_snapshot = Arc::new(Mutex::new(init.fds.snapshot()));

        let mut threads = HashMap::new();
        threads.insert(init.pid, Arc::new(Mutex::new(ThreadControl::default())));

        let preempter_slot = Arc::new(Mutex::new(preempter));
        let slot_clone = preempter_slot.clone();
        let proc = Arc::new(SharedProc {
            kernel: init.kernel.clone(),
            pid: init.pid,
            ppid: init.ppid,
            pgid: AtomicI32::new(init.pgid),
            cwd: Mutex::new(init.cwd),
            exe: Mutex::new(img.resolved_exe.clone()),
            comm: Mutex::new(img.comm.clone()),
            cmdline: Mutex::new(img.cmdline.clone()),
            umask: AtomicU32::new(0o022),
            gil: Gil::default(),
            preempter_slot,
            vm: UnsafeCell::new(vm),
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
        });
        proc.gil.set_preempter(Some(Box::new(move || {
            if let Some(p) = slot_clone.lock().unwrap().as_ref() {
                p();
            }
        })));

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
            ctx,
            clear_child_tid: 0,
            sigmask: 0,
            sigaltstack: [0; 24],
            unimpl_warned: HashSet::new(),
        })
    }

    /// Releases the process GIL around a blocking host operation, saving and restoring
    /// this thread's CPU context across the unlock.
    pub fn unlocked<F, R>(&mut self, f: F) -> R
    where
        F: FnOnce() -> R,
    {
        self.ctx = unsafe { self.proc.vm().cpu.save_context() };
        self.proc.gil.release();
        let res = f();
        self.proc.gil.acquire();
        unsafe { self.proc.vm().cpu.load_context(&self.ctx) };
        res
    }

    pub fn exec_program(
        &mut self,
        path: String,
        argv: Vec<String>,
        env: Vec<String>,
    ) -> Result<(), i64> {
        let new_cpu = Box::new(
            DynarmicCpu::new_for_wkernel(CODE_CACHE_BYTES).map_err(|_| -12i64)?,
        );
        let new_preempter = new_cpu.preempter();
        let mut new_vm = VmState {
            cpu: new_cpu,
            vmas: VmaTable::default(),
            brk_base: 0,
            brk_cur: 0,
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
                new_vm.cpu.set_sp(img.sp);
                new_vm.cpu.set_pc(img.entry_pc);
                self.ctx = new_vm.cpu.save_context();

                // Replace VM and update preempter under GIL.
                let vm = unsafe { self.proc.vm() };
                *vm = new_vm;
                *self.proc.preempter_slot.lock().unwrap() = new_preempter;

                self.proc.fds.lock().unwrap().close_cloexec();
                self.proc.sigactions.lock().unwrap().clear();
                *self.proc.exe.lock().unwrap() = img.resolved_exe.clone();
                *self.proc.comm.lock().unwrap() = img.comm.clone();
                *self.proc.cmdline.lock().unwrap() = img.cmdline.clone();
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
        let vm = unsafe { self.proc.vm() };
        let mut child_ctx = vm.cpu.save_context();
        child_ctx.x[0] = 0;
        child_ctx.pc = resume_pc;
        if child_stack != 0 {
            child_ctx.sp = child_stack;
        }
        if (flags & CLONE_SETTLS) != 0 {
            child_ctx.tpidr = tls;
        }
        if (flags & CLONE_PARENT_SETTID) != 0 && parent_tid_ptr != 0 {
            let _ = vm.cpu.write_u32(parent_tid_ptr, child_tid as u32);
        }
        if (flags & CLONE_CHILD_SETTID) != 0 && child_tid_ptr != 0 {
            let _ = vm.cpu.write_u32(child_tid_ptr, child_tid as u32);
        }

        self.proc
            .threads
            .lock()
            .unwrap()
            .insert(child_tid, Arc::new(Mutex::new(ThreadControl::default())));
        self.proc.live_threads.fetch_add(1, Ordering::AcqRel);

        let child = GuestThread {
            proc: self.proc.clone(),
            tid: child_tid,
            ctx: child_ctx,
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

        let mut child_cpu = Box::new(
            DynarmicCpu::new_for_wkernel(CODE_CACHE_BYTES).map_err(|_| -11i64)?,
        );
        let child_preempter = child_cpu.preempter();

        let vm = unsafe { self.proc.vm() };
        let mut buf = vec![0u8; 64 * 1024];
        for vma in &vm.vmas.list {
            if !vma.committed {
                continue;
            }
            let size = vma.end - vma.start;
            if let Some(ref shm) = vma.shm {
                let ptr = unsafe { shm.ptr.add(vma.shm_off as usize) };
                child_cpu
                    .map_external(vma.start, size, ptr, vma.prot)
                    .map_err(|_| -12i64)?;
            } else {
                child_cpu.map(vma.start, size).map_err(|_| -12i64)?;
                let mut off = 0u64;
                while off < size {
                    let chunk = (size - off).min(buf.len() as u64) as usize;
                    vm.cpu
                        .read(vma.start + off, &mut buf[..chunk])
                        .map_err(|_| -14i64)?;
                    child_cpu
                        .write(vma.start + off, &buf[..chunk])
                        .map_err(|_| -14i64)?;
                    off += chunk as u64;
                }
                child_cpu
                    .protect(vma.start, size, vma.prot)
                    .map_err(|_| -12i64)?;
            }
        }

        let child_pid = self.proc.kernel.alloc_pid();
        let mut child_ctx = vm.cpu.save_context();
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
            let _ = vm.cpu.write_u32(parent_tid_ptr, child_pid as u32);
        }
        if (flags & CLONE_CHILD_SETTID) != 0 && child_tid_ptr != 0 {
            let _ = child_cpu.write_u32(child_tid_ptr, child_pid as u32);
        }

        let is_vfork = (flags & CLONE_VFORK) != 0;
        let vfork_done = if is_vfork {
            Some(Arc::new((Mutex::new(false), Condvar::new())))
        } else {
            None
        };

        let child_vm = VmState {
            cpu: child_cpu,
            vmas: vm.vmas.clone(),
            brk_base: vm.brk_base,
            brk_cur: vm.brk_cur,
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
        threads.insert(child_pid, Arc::new(Mutex::new(ThreadControl::default())));

        let child_preempter_slot = Arc::new(Mutex::new(child_preempter));
        let child_slot_clone = child_preempter_slot.clone();
        let child_proc = Arc::new(SharedProc {
            kernel: self.proc.kernel.clone(),
            pid: child_pid,
            ppid: self.proc.pid,
            pgid: AtomicI32::new(pgid),
            cwd: Mutex::new(cwd),
            exe: Mutex::new(exe.clone()),
            comm: Mutex::new(comm.clone()),
            cmdline: Mutex::new(cmdline.clone()),
            umask: AtomicU32::new(self.proc.umask.load(Ordering::Relaxed)),
            gil: Gil::default(),
            preempter_slot: child_preempter_slot,
            vm: UnsafeCell::new(child_vm),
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
        });
        child_proc.gil.set_preempter(Some(Box::new(move || {
            if let Some(p) = child_slot_clone.lock().unwrap().as_ref() {
                p();
            }
        })));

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
            ctx: child_ctx,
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

        let ctx = {
            let cpu = unsafe { &mut *self.proc.vm().cpu };
            cpu.save_context()
        };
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
        let cpu = unsafe { &mut *self.proc.vm().cpu };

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

        if cpu.write(frame_sp, &frame).is_err() {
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
        cpu.load_context(&next_ctx);
        self.ctx = next_ctx;

        self.sigmask |= act.mask;
        if (act.flags & SA_NODEFER) == 0 && (1..=64).contains(&signo) {
            self.sigmask |= 1u64 << (signo - 1);
        }
        true
    }

    pub fn sigreturn(&mut self) -> Result<(), i64> {
        let cpu = unsafe { &mut *self.proc.vm().cpu };
        let frame_sp = cpu.sp();
        let uc_addr = frame_sp + 128;
        let buf = cpu.read_vec(uc_addr, 4560).map_err(|_| -14i64)?;

        self.sigmask = u64::from_le_bytes(buf[40..48].try_into().unwrap());
        let mc = 176usize;
        let mut next = cpu.save_context();
        for i in 0..31 {
            let off = mc + 8 + i * 8;
            next.x[i] = u64::from_le_bytes(buf[off..off + 8].try_into().unwrap());
        }
        next.sp = u64::from_le_bytes(buf[mc + 256..mc + 264].try_into().unwrap());
        next.pc = u64::from_le_bytes(buf[mc + 264..mc + 272].try_into().unwrap());
        next.pstate = u64::from_le_bytes(buf[mc + 272..mc + 280].try_into().unwrap()) as u32;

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
        cpu.load_context(&next);
        self.ctx = next;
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

    pub fn run_loop(&mut self) -> i32 {
        self.proc.gil.acquire();
        unsafe { self.proc.vm().cpu.load_context(&self.ctx) };

        let exit_code = loop {
            if self.proc.exited.load(Ordering::Acquire) {
                break self.proc.exit_code.load(Ordering::Acquire);
            }

            if let Some(sig) = self.take_pending_signal() {
                if !self.deliver_signal(sig, -6, 0) && sig != 17 && sig != 28 {
                    // Unhandled non-CHLD/WINCH signal: ignore benign ones or exit?
                    // Default for SIGTERM/SIGKILL/SIGABRT terminates; SIGUSR1/2 if default ignored? No, wait:
                    if matches!(sig, 2 | 3 | 4 | 6 | 7 | 8 | 9 | 11 | 15) {
                        break 128 + sig;
                    }
                }
            }

            let step = unsafe { self.proc.vm().cpu.run_step() };
            match step {
                Ok(RunStop::Svc {
                    imm,
                    svc_pc,
                    resume_pc,
                }) => {
                    if imm == super::gpu::GPU_SVC_IMM {
                        let ret = super::gpu::handle_hypercall(self);
                        let cpu = unsafe { &mut *self.proc.vm().cpu };
                        cpu.set_x(0, ret);
                        cpu.set_pc(resume_pc);
                        continue;
                    }
                    if imm != 0 {
                        eprintln!(
                            "[wkernel pid={} tid={}] unexpected svc #{imm} at {svc_pc:#x}",
                            self.proc.pid, self.tid
                        );
                        break 127;
                    }
                    // Debug aid: `WKERNEL_SAMPLE_PC=1` turns on the idle-spin detector
                    // below, which needs to know when this thread last entered a syscall.
                    if sample_pc_on() {
                        LAST_SYSCALL_MS.store(now_millis(), Ordering::Relaxed);
                    }
                    match syscall::handle(self, resume_pc) {
                        SyscallOutcome::Continue(ret) => {
                            let cpu = unsafe { &mut *self.proc.vm().cpu };
                            cpu.set_x(0, ret as u64);
                            cpu.set_pc(resume_pc);
                        }
                        SyscallOutcome::Execed | SyscallOutcome::SignalReturned => {
                            // CPU registers/PC already updated.
                        }
                        SyscallOutcome::ExitThread(code) => {
                            if self.clear_child_tid != 0 {
                                let _ = unsafe { self.proc.vm().cpu.write_u32(self.clear_child_tid, 0) };
                                self.proc.futex_wake(self.clear_child_tid, 1, u32::MAX);
                            }
                            break code;
                        }
                        SyscallOutcome::ExitGroup(code) => {
                            if self.clear_child_tid != 0 {
                                let _ = unsafe { self.proc.vm().cpu.write_u32(self.clear_child_tid, 0) };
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
                    self.ctx = unsafe { self.proc.vm().cpu.save_context() };
                    self.proc.gil.release();
                    std::thread::yield_now();
                    self.proc.gil.acquire();
                    unsafe { self.proc.vm().cpu.load_context(&self.ctx) };
                    if sample_pc_on() {
                        static LAST_REPORT: std::sync::atomic::AtomicU64 =
                            std::sync::atomic::AtomicU64::new(0);
                        let now = now_millis();
                        let last_call = LAST_SYSCALL_MS.load(Ordering::Relaxed);
                        if now.saturating_sub(last_call) > 2000
                            && now.saturating_sub(LAST_REPORT.load(Ordering::Relaxed)) > 2000
                        {
                            LAST_REPORT.store(now, Ordering::Relaxed);
                            let bt = {
                                let cpu = unsafe { &*self.proc.vm().cpu };
                                syscall::guest_backtrace(cpu, cpu.pc())
                            };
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
                }) => {
                    let in_vma = is_mapped
                        || unsafe { self.proc.vm().vmas.is_any_mapped(addr, addr + 1) };
                    let si_code = if in_vma { 2 } else { 1 }; // SEGV_ACCERR : SEGV_MAPERR
                    if !self.deliver_signal(11, si_code, addr) {
                        let pc = unsafe { self.proc.vm().cpu.pc() };
                        let sp = unsafe { self.proc.vm().cpu.sp() };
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
                    let pc = unsafe { self.proc.vm().cpu.pc() };
                    let sp = unsafe { self.proc.vm().cpu.sp() };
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

        self.proc.threads.lock().unwrap().remove(&self.tid);
        let remaining = self.proc.live_threads.fetch_sub(1, Ordering::AcqRel) - 1;
        if remaining == 0 {
            self.proc.signal_vfork_done();
        }
        self.proc.gil.release();
        exit_code
    }
}
