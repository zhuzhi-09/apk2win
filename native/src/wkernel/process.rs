//! Guest process state, VMA tracking, `fork`/`vfork`/`execve`, and main `svc #0` loop.

use std::collections::HashSet;
use std::sync::{Arc, Condvar, Mutex};

use crate::cpu::Cpu;
use crate::dynarmic_cpu::DynarmicCpu;

use super::elf;
use super::fd::FdTable;
use super::syscall::{self, SyscallOutcome};
use super::Kernel;

pub const MMAP_MIN_ADDR: u64 = 0x1_0000_0000;
pub const MMAP_MAX_ADDR: u64 = 0x3_8000_0000;
pub const BRK_MAX_ADDR: u64 = 0x0_4000_0000;
pub const CODE_CACHE_BYTES: u64 = 8 * 1024 * 1024;

#[derive(Clone, Debug)]
pub struct Vma {
    pub start: u64,
    pub end: u64,
    pub prot: u32,
    pub label: String,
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

    pub fn insert_replace(&mut self, start: u64, end: u64, prot: u32, label: String) {
        self.remove_range(start, end);
        self.list.push(Vma {
            start,
            end,
            prot,
            label,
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
                if last.end == v.start && last.prot == v.prot && last.label == v.label {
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
                });
            }
            if v.end > end {
                next.push(Vma {
                    start: end,
                    end: v.end,
                    prot: v.prot,
                    label: v.label,
                });
            }
        }
        self.list = next;
        self.coalesce();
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
                });
            }
            let mid_start = v.start.max(start);
            let mid_end = v.end.min(end);
            next.push(Vma {
                start: mid_start,
                end: mid_end,
                prot,
                label: v.label.clone(),
            });
            if v.end > end {
                next.push(Vma {
                    start: end,
                    end: v.end,
                    prot: v.prot,
                    label: v.label,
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

pub struct Process {
    pub kernel: Arc<Kernel>,
    pub pid: i32,
    pub ppid: i32,
    pub pgid: i32,
    pub cwd: String,
    pub exe: String,
    pub comm: String,
    pub cmdline: Vec<String>,
    pub cpu: Box<DynarmicCpu>,
    pub vmas: VmaTable,
    pub brk_base: u64,
    pub brk_cur: u64,
    pub fds: FdTable,
    pub umask: u32,
    pub clear_child_tid: u64,
    pub sigmask: u64,
    pub sigaltstack: [u8; 24],
    pub maps_snapshot: Arc<Mutex<String>>,
    pub fd_snapshot: Arc<Mutex<Vec<(i32, String)>>>,
    pub vfork_done: Option<Arc<(Mutex<bool>, Condvar)>>,
    pub unimpl_warned: HashSet<u64>,
}

impl Process {
    pub fn spawn_initial(init: ProcInit) -> Result<Self, String> {
        let cpu = Box::new(
            DynarmicCpu::new_with_cache(CODE_CACHE_BYTES)
                .map_err(|e| format!("dynarmic init: {e}"))?,
        );
        let maps_snapshot = Arc::new(Mutex::new(String::new()));
        let fd_snapshot = Arc::new(Mutex::new(init.fds.snapshot()));
        let mut proc = Process {
            kernel: init.kernel.clone(),
            pid: init.pid,
            ppid: init.ppid,
            pgid: init.pgid,
            cwd: init.cwd.clone(),
            exe: String::new(),
            comm: "init".to_string(),
            cmdline: init.argv.clone(),
            cpu,
            vmas: VmaTable::default(),
            brk_base: 0,
            brk_cur: 0,
            fds: init.fds,
            umask: 0o022,
            clear_child_tid: 0,
            sigmask: 0,
            sigaltstack: [0; 24],
            maps_snapshot: maps_snapshot.clone(),
            fd_snapshot: fd_snapshot.clone(),
            vfork_done: None,
            unimpl_warned: HashSet::new(),
        };

        let prog = init.argv[0].clone();
        let img = elf::load_program(
            &mut proc,
            &init.kernel.vfs,
            &init.cwd,
            &prog,
            init.argv,
            &init.env,
        )
        .map_err(|errno| format!("exec {} failed (errno {})", prog, -errno))?;

        proc.brk_base = img.brk_start;
        proc.brk_cur = img.brk_start;
        proc.exe = img.resolved_exe.clone();
        proc.comm = img.comm.clone();
        proc.cmdline = img.cmdline.clone();
        proc.cpu.set_sp(img.sp);
        proc.cpu.set_pc(img.entry_pc);
        proc.refresh_proc_snapshots();

        init.kernel.register_proc(
            proc.pid,
            proc.ppid,
            proc.pgid,
            proc.comm.clone(),
            proc.cmdline.clone(),
            proc.exe.clone(),
            maps_snapshot,
            fd_snapshot,
        );
        Ok(proc)
    }

    pub fn refresh_proc_snapshots(&self) {
        *self.maps_snapshot.lock().unwrap() = self.vmas.format_maps();
        *self.fd_snapshot.lock().unwrap() = self.fds.snapshot();
    }

    pub fn signal_vfork_done(&mut self) {
        if let Some(done) = self.vfork_done.take() {
            let (lock, cv) = &*done;
            *lock.lock().unwrap() = true;
            cv.notify_all();
        }
    }

    /// Maps `[addr, addr+size)`, mapping only pages not yet mapped so `MAP_FIXED` / adjacent
    /// ELF segments never fail due to already-mapped pages.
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
            // Find maximal contiguous unmapped run.
            while p < end && self.cpu.is_mapped(p, 0x1000) {
                // Ensure writable while caller loads data if requested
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
            self.cpu
                .map(run_start, p - run_start)
                .map_err(|e| e.0)?;
        }
        self.cpu.protect(addr, size, prot).map_err(|e| e.0)?;
        self.vmas.insert_replace(addr, end, prot, label.to_string());
        Ok(())
    }

    pub fn unmap_range(&mut self, addr: u64, size: u64) -> Result<(), String> {
        if size == 0 {
            return Ok(());
        }
        let end = addr.checked_add(size).ok_or_else(|| "overflow".to_string())?;
        let mut p = addr;
        while p < end {
            while p < end && !self.cpu.is_mapped(p, 0x1000) {
                p += 0x1000;
            }
            if p >= end {
                break;
            }
            let run_start = p;
            while p < end && self.cpu.is_mapped(p, 0x1000) {
                p += 0x1000;
            }
            self.cpu
                .unmap(run_start, p - run_start)
                .map_err(|e| e.0)?;
        }
        self.vmas.remove_range(addr, end);
        Ok(())
    }

    pub fn protect_range(&mut self, addr: u64, size: u64, prot: u32) -> Result<(), String> {
        if size == 0 {
            return Ok(());
        }
        let end = addr.checked_add(size).ok_or_else(|| "overflow".to_string())?;
        let mut p = addr;
        while p < end {
            while p < end && !self.cpu.is_mapped(p, 0x1000) {
                p += 0x1000;
            }
            if p >= end {
                break;
            }
            let run_start = p;
            while p < end && self.cpu.is_mapped(p, 0x1000) {
                p += 0x1000;
            }
            self.cpu
                .protect(run_start, p - run_start, prot)
                .map_err(|e| e.0)?;
        }
        self.vmas.protect_range(addr, end, prot);
        Ok(())
    }

    pub fn exec_program(
        &mut self,
        path: String,
        argv: Vec<String>,
        env: Vec<String>,
    ) -> Result<(), i64> {
        let new_cpu = Box::new(
            DynarmicCpu::new_with_cache(CODE_CACHE_BYTES).map_err(|_| -12i64)?,
        );
        let old_cpu = std::mem::replace(&mut self.cpu, new_cpu);
        let old_vmas = std::mem::take(&mut self.vmas);
        let old_brk_base = self.brk_base;
        let old_brk_cur = self.brk_cur;
        let kernel = self.kernel.clone();
        let cwd = self.cwd.clone();

        match elf::load_program(self, &kernel.vfs, &cwd, &path, argv, &env) {
            Ok(img) => {
                drop(old_cpu);
                self.fds.close_cloexec();
                self.brk_base = img.brk_start;
                self.brk_cur = img.brk_start;
                self.exe = img.resolved_exe.clone();
                self.comm = img.comm.clone();
                self.cmdline = img.cmdline.clone();
                self.clear_child_tid = 0;
                self.cpu.set_sp(img.sp);
                self.cpu.set_pc(img.entry_pc);
                self.refresh_proc_snapshots();
                self.kernel.update_proc_exec(
                    self.pid,
                    self.comm.clone(),
                    self.cmdline.clone(),
                    self.exe.clone(),
                );
                self.signal_vfork_done();
                Ok(())
            }
            Err(errno) => {
                // Roll back on ENOENT/ENOEXEC so the calling shell can continue.
                let failed_cpu = std::mem::replace(&mut self.cpu, old_cpu);
                drop(failed_cpu);
                self.vmas = old_vmas;
                self.brk_base = old_brk_base;
                self.brk_cur = old_brk_cur;
                let _ = new_cpu_placeholder_unused();
                Err(errno)
            }
        }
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
            DynarmicCpu::new_with_cache(CODE_CACHE_BYTES).map_err(|_| -11i64)?,
        );

        let mut buf = vec![0u8; 64 * 1024];
        for vma in &self.vmas.list {
            let size = vma.end - vma.start;
            child_cpu.map(vma.start, size).map_err(|_| -12i64)?;
            let mut off = 0u64;
            while off < size {
                let chunk = (size - off).min(buf.len() as u64) as usize;
                self.cpu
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

        let child_pid = self.kernel.alloc_pid();
        let mut ctx = self.cpu.save_context();
        ctx.x[0] = 0;
        ctx.pc = resume_pc;
        if child_stack != 0 {
            ctx.sp = child_stack;
        }
        if (flags & CLONE_SETTLS) != 0 {
            ctx.tpidr = tls;
        }
        child_cpu.load_context(&ctx);

        if (flags & CLONE_PARENT_SETTID) != 0 && parent_tid_ptr != 0 {
            let _ = self.cpu.write_u32(parent_tid_ptr, child_pid as u32);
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

        let maps_snapshot = Arc::new(Mutex::new(self.vmas.format_maps()));
        let child_fds = self.fds.clone();
        let fd_snapshot = Arc::new(Mutex::new(child_fds.snapshot()));

        let child = Process {
            kernel: self.kernel.clone(),
            pid: child_pid,
            ppid: self.pid,
            pgid: self.pgid,
            cwd: self.cwd.clone(),
            exe: self.exe.clone(),
            comm: self.comm.clone(),
            cmdline: self.cmdline.clone(),
            cpu: child_cpu,
            vmas: self.vmas.clone(),
            brk_base: self.brk_base,
            brk_cur: self.brk_cur,
            fds: child_fds,
            umask: self.umask,
            clear_child_tid: if (flags & CLONE_CHILD_CLEARTID) != 0 {
                child_tid_ptr
            } else {
                0
            },
            sigmask: self.sigmask,
            sigaltstack: self.sigaltstack,
            maps_snapshot: maps_snapshot.clone(),
            fd_snapshot: fd_snapshot.clone(),
            vfork_done: vfork_done.clone(),
            unimpl_warned: HashSet::new(),
        };

        self.kernel.register_proc(
            child_pid,
            self.pid,
            self.pgid,
            child.comm.clone(),
            child.cmdline.clone(),
            child.exe.clone(),
            maps_snapshot,
            fd_snapshot,
        );

        let kernel_ref = self.kernel.clone();
        std::thread::Builder::new()
            .name(format!("wkernel-pid-{child_pid}"))
            .stack_size(8 * 1024 * 1024)
            .spawn(move || {
                let mut child = child;
                let code = child.run_loop();
                child.signal_vfork_done();
                kernel_ref.mark_exited(child_pid, code);
            })
            .map_err(|_| -11i64)?;

        if let Some(done) = vfork_done {
            let (lock, cv) = &*done;
            let mut g = lock.lock().unwrap();
            while !*g {
                g = cv.wait(g).unwrap();
            }
        }

        Ok(child_pid)
    }

    pub fn run_loop(&mut self) -> i32 {
        loop {
            match self.cpu.run_until_svc() {
                Ok((imm, svc_pc, resume_pc)) => {
                    if imm != 0 {
                        eprintln!(
                            "[wkernel pid={}] unexpected svc #{imm} at {svc_pc:#x}",
                            self.pid
                        );
                        return 127;
                    }
                    match syscall::handle(self, resume_pc) {
                        SyscallOutcome::Continue(ret) => {
                            self.cpu.set_x(0, ret as u64);
                            self.cpu.set_pc(resume_pc);
                        }
                        SyscallOutcome::Execed => {
                            // `exec_program` already updated CPU, PC, and SP.
                        }
                        SyscallOutcome::Exit(code) => {
                            self.signal_vfork_done();
                            return code;
                        }
                    }
                }
                Err(e) => {
                    eprintln!(
                        "[wkernel pid={} ({})] cpu fault at pc={:#x} sp={:#x}: {}",
                        self.pid,
                        self.comm,
                        self.cpu.pc(),
                        self.cpu.sp(),
                        e
                    );
                    self.signal_vfork_done();
                    return 139; // SIGSEGV-style exit
                }
            }
        }
    }
}

fn new_cpu_placeholder_unused() {}
