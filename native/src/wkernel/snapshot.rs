//! Zygote-style process snapshots.
//!
//! Starting the Android runtime (linker, ART, boot image, framework class init) costs the
//! same few seconds for every app. A guest that has done that shared part asks for a
//! snapshot with `prctl(PRCTL_WK_SNAPSHOT)`; wkernel then freezes every other guest thread
//! at a syscall boundary, writes the whole process (memory, fds, threads, signal state) to
//! the file named by `WKERNEL_ZYGOTE_SAVE` and exits. `wkernel --restore <file> -- args...`
//! later rebuilds that process in a fresh kernel: the snapshotting thread sees its `prctl`
//! return 1 and reads the new arguments from `/dev/wkargs`, the other threads re-issue the
//! blocking syscall they were parked in.

use std::collections::HashMap;
use std::fs::{File, OpenOptions};
use std::io::{BufReader, BufWriter, Read, Seek, SeekFrom, Write};
use std::os::windows::fs::OpenOptionsExt;
use std::path::PathBuf;
use std::sync::atomic::{AtomicBool, AtomicI32, AtomicU32, AtomicUsize, Ordering};
use std::sync::{Arc, Condvar, Mutex};
use std::time::{Duration, Instant};

use crate::cpu::{Cpu, CpuContext};
use crate::dynarmic_cpu::DynarmicCpu;

use super::fd::{
    BinderState, EpollEntry, EpollState, EventFdState, FdEntry, FdTable, HostFileState,
    MemfdState, OpenFd, PipeInner, PipeReadEnd, PipeState, PipeWriteEnd, ShmMapping,
    TimerFdState, VirtualFileState,
};
use super::process::{
    FrozenThread, GuestSigAction, GuestThread, PidNs, SharedProc, ThreadControl, Vma, VmaTable,
    VmState, CODE_CACHE_BYTES, WORKER_CODE_CACHE_BYTES,
};
use super::binder::ProcSnapshot;
use super::syscall::SyscallOutcome;
use super::vfs::DirEntryItem;
use super::Kernel;

/// `prctl` option ('WSNP') a guest uses to ask for a snapshot.
pub const PRCTL_WK_SNAPSHOT: u64 = 0x5753_4E50;
const MAGIC: &[u8; 8] = b"WKSNAP03";
const PAGE: usize = 0x1000;
const END: u64 = u64::MAX;

// ---------------------------------------------------------------------------------------
// Byte stream helpers
// ---------------------------------------------------------------------------------------

struct W<T: Write> {
    out: T,
}

impl<T: Write> W<T> {
    fn bytes(&mut self, b: &[u8]) -> std::io::Result<()> {
        self.out.write_all(b)
    }
    fn u8(&mut self, v: u8) -> std::io::Result<()> {
        self.bytes(&[v])
    }
    fn u32(&mut self, v: u32) -> std::io::Result<()> {
        self.bytes(&v.to_le_bytes())
    }
    fn u64(&mut self, v: u64) -> std::io::Result<()> {
        self.bytes(&v.to_le_bytes())
    }
    fn i32(&mut self, v: i32) -> std::io::Result<()> {
        self.u32(v as u32)
    }
    fn bool(&mut self, v: bool) -> std::io::Result<()> {
        self.u8(v as u8)
    }
    fn blob(&mut self, b: &[u8]) -> std::io::Result<()> {
        self.u64(b.len() as u64)?;
        self.bytes(b)
    }
    fn str(&mut self, s: &str) -> std::io::Result<()> {
        self.blob(s.as_bytes())
    }
}

struct R<T: Read> {
    inp: T,
}

impl<T: Read> R<T> {
    fn fill(&mut self, b: &mut [u8]) -> Result<(), String> {
        self.inp
            .read_exact(b)
            .map_err(|e| format!("snapshot truncated: {e}"))
    }
    fn u8(&mut self) -> Result<u8, String> {
        let mut b = [0u8; 1];
        self.fill(&mut b)?;
        Ok(b[0])
    }
    fn u32(&mut self) -> Result<u32, String> {
        let mut b = [0u8; 4];
        self.fill(&mut b)?;
        Ok(u32::from_le_bytes(b))
    }
    fn u64(&mut self) -> Result<u64, String> {
        let mut b = [0u8; 8];
        self.fill(&mut b)?;
        Ok(u64::from_le_bytes(b))
    }
    fn i32(&mut self) -> Result<i32, String> {
        Ok(self.u32()? as i32)
    }
    fn bool(&mut self) -> Result<bool, String> {
        Ok(self.u8()? != 0)
    }
    fn blob(&mut self) -> Result<Vec<u8>, String> {
        let n = self.u64()? as usize;
        if n > (1usize << 34) {
            return Err("snapshot corrupt: oversized blob".into());
        }
        let mut v = vec![0u8; n];
        self.fill(&mut v)?;
        Ok(v)
    }
    fn str(&mut self) -> Result<String, String> {
        String::from_utf8(self.blob()?).map_err(|_| "snapshot corrupt: bad string".into())
    }
}

fn write_ctx<T: Write>(w: &mut W<T>, c: &CpuContext) -> std::io::Result<()> {
    for x in c.x {
        w.u64(x)?;
    }
    for v in c.v {
        w.u64(v)?;
    }
    w.u64(c.sp)?;
    w.u64(c.pc)?;
    w.u64(c.tpidr)?;
    w.u32(c.pstate)?;
    w.u32(c.fpcr)?;
    w.u32(c.fpsr)
}

fn read_ctx<T: Read>(r: &mut R<T>) -> Result<CpuContext, String> {
    let mut c = CpuContext::default();
    for x in c.x.iter_mut() {
        *x = r.u64()?;
    }
    for v in c.v.iter_mut() {
        *v = r.u64()?;
    }
    c.sp = r.u64()?;
    c.pc = r.u64()?;
    c.tpidr = r.u64()?;
    c.pstate = r.u32()?;
    c.fpcr = r.u32()?;
    c.fpsr = r.u32()?;
    Ok(c)
}

// ---------------------------------------------------------------------------------------
// Taking a snapshot
// ---------------------------------------------------------------------------------------

/// `prctl(PRCTL_WK_SNAPSHOT)`: freeze, save, exit. Returns `-EINVAL` when no snapshot
/// path is configured and `-EBUSY` when the process cannot be frozen or saved, in which
/// case the guest just carries on without one.
pub fn handle_prctl(t: &mut GuestThread, resume_pc: u64) -> SyscallOutcome {
    let Some(path) = std::env::var_os("WKERNEL_ZYGOTE_SAVE").map(PathBuf::from) else {
        return SyscallOutcome::Continue(-22);
    };
    let started = Instant::now();

    let live_procs = t
        .proc
        .kernel
        .procs
        .lock()
        .unwrap()
        .values()
        .filter(|r| r.exited.is_none())
        .count();
    if live_procs != 1 {
        eprintln!("[snapshot] refused: {live_procs} live processes (need exactly 1)");
        return SyscallOutcome::Continue(-16);
    }
    if !t.proc.gpu.lock().unwrap().is_idle() {
        eprintln!("[snapshot] refused: GPU state already initialised");
        return SyscallOutcome::Continue(-16);
    }

    if let Err(e) = freeze_others(t) {
        eprintln!("[snapshot] refused: {e}");
        thaw(t);
        return SyscallOutcome::Continue(-16);
    }

    let mut me = FrozenThread {
        tid: t.tid,
        ctx: t.cpu.save_context(),
        clear_child_tid: t.clear_child_tid,
        sigmask: t.sigmask,
        sigaltstack: t.sigaltstack,
        pending_signals: Vec::new(),
    };
    me.ctx.pc = resume_pc;
    me.ctx.x[0] = 1; // what the prctl returns in the restored process
    let others = t.proc.frozen.lock().unwrap().clone();

    let tmp = path.with_extension("tmp");
    let res = File::create(&tmp)
        .map_err(|e| format!("create {}: {e}", tmp.display()))
        .and_then(|f| {
            let mut w = W {
                out: BufWriter::with_capacity(1 << 20, f),
            };
            let stats = write_snapshot(&mut w, t, &me, &others).map_err(|e| e.to_string())?;
            w.out.flush().map_err(|e| e.to_string())?;
            Ok(stats)
        })
        .and_then(|stats| {
            let _ = std::fs::remove_file(&path);
            std::fs::rename(&tmp, &path).map_err(|e| format!("rename: {e}"))?;
            Ok(stats)
        });
    match res {
        Ok((pages, fds)) => {
            eprintln!(
                "[snapshot] saved {} ({} threads, {} MiB of memory, {} fds) in {} ms",
                path.display(),
                others.len() + 1,
                pages * PAGE as u64 / (1024 * 1024),
                fds,
                started.elapsed().as_millis()
            );
            SyscallOutcome::ExitGroup(0)
        }
        Err(e) => {
            let _ = std::fs::remove_file(&tmp);
            eprintln!("[snapshot] save failed: {e}");
            thaw(t);
            SyscallOutcome::Continue(-16)
        }
    }
}

fn freeze_others(t: &GuestThread) -> Result<(), String> {
    let proc = &t.proc;
    proc.freeze.store(true, Ordering::Release);
    proc.wake_all_blocked();
    let deadline = Instant::now() + Duration::from_secs(10);
    let mut g = proc.frozen.lock().unwrap();
    loop {
        let want = proc.live_threads.load(Ordering::Acquire).saturating_sub(1);
        if g.len() >= want {
            return Ok(());
        }
        if Instant::now() >= deadline {
            let parked: Vec<i32> = g.iter().map(|f| f.tid).collect();
            let all: Vec<(i32, u64)> = proc
                .threads
                .lock()
                .unwrap()
                .iter()
                .map(|(tid, tc)| (*tid, tc.lock().unwrap().last_pc))
                .collect();
            let stuck: Vec<String> = all
                .iter()
                .filter(|(tid, _)| *tid != t.tid && !parked.contains(tid))
                .map(|(tid, pc)| format!("{tid}@{pc:#x}"))
                .collect();
            return Err(format!("threads did not park within 10 s: {}", stuck.join(" ")));
        }
        // Keep nudging: a thread may have entered a new blocking call after the first wake.
        drop(g);
        proc.wake_all_blocked();
        g = proc.frozen.lock().unwrap();
        g = proc
            .frozen_cv
            .wait_timeout(g, Duration::from_millis(20))
            .unwrap()
            .0;
    }
}

fn thaw(t: &GuestThread) {
    t.proc.freeze.store(false, Ordering::Release);
    t.proc.frozen_cv.notify_all();
}

/// Identity of shared kernel objects, so that sharing survives the round trip.
#[derive(Default)]
struct Ids {
    shm: HashMap<usize, u32>,
    shm_list: Vec<Arc<ShmMapping>>,
    files: HashMap<usize, u32>,
    file_list: Vec<Arc<Mutex<OpenFd>>>,
}

impl Ids {
    fn shm(&mut self, m: &Arc<ShmMapping>) -> u32 {
        let k = Arc::as_ptr(m) as usize;
        if let Some(&id) = self.shm.get(&k) {
            return id;
        }
        let id = self.shm_list.len() as u32;
        self.shm.insert(k, id);
        self.shm_list.push(m.clone());
        id
    }

    /// Registers an open file and, transitively, what it refers to (epoll targets,
    /// memfd backing). Returns its id.
    fn file(&mut self, f: &Arc<Mutex<OpenFd>>) -> Result<u32, String> {
        let k = Arc::as_ptr(f) as usize;
        if let Some(&id) = self.files.get(&k) {
            return Ok(id);
        }
        let id = self.file_list.len() as u32;
        self.files.insert(k, id);
        self.file_list.push(f.clone());
        let nested: Vec<Arc<Mutex<OpenFd>>> = match &*f.lock().unwrap() {
            OpenFd::Epoll(ep) => ep.lock().unwrap().entries.values().filter_map(|e| e.fd.upgrade()).collect(),
            OpenFd::Memfd(m) => {
                if let Some(sh) = m.lock().unwrap().mapping.as_ref() {
                    self.shm(sh);
                }
                Vec::new()
            }
            OpenFd::Wkfb { .. } => return Err("/dev/wkfb is open".into()),
            _ => Vec::new(),
        };
        for n in nested {
            self.file(&n)?;
        }
        Ok(id)
    }
}

fn write_snapshot<T: Write>(
    w: &mut W<T>,
    t: &GuestThread,
    me: &FrozenThread,
    others: &[FrozenThread],
) -> std::io::Result<(u64, usize)> {
    let io = |e: String| std::io::Error::new(std::io::ErrorKind::Other, e);
    let p = &t.proc;
    let k = &p.kernel;
    w.bytes(MAGIC)?;

    // Kernel-wide state.
    w.u64(k.next_pid.load(Ordering::Relaxed) as u64)?;
    w.u64(k.boot_time.elapsed().as_nanos() as u64)?;

    // Process identity.
    w.i32(p.pid)?;
    w.i32(p.ppid)?;
    w.i32(p.pgid.load(Ordering::Relaxed))?;
    w.str(&p.cwd.lock().unwrap())?;
    w.str(&p.exe.lock().unwrap())?;
    w.str(&p.comm.lock().unwrap())?;
    let cmdline = p.cmdline.lock().unwrap().clone();
    w.u32(cmdline.len() as u32)?;
    for a in &cmdline {
        w.str(a)?;
    }
    let (arg_start, arg_end) = *p.arg_range.lock().unwrap();
    w.u64(arg_start)?;
    w.u64(arg_end)?;
    w.u32(p.umask.load(Ordering::Relaxed))?;
    let acts = p.sigactions.lock().unwrap().clone();
    w.u32(acts.len() as u32)?;
    for (sig, a) in &acts {
        w.i32(*sig)?;
        w.u64(a.handler)?;
        w.u64(a.flags)?;
        w.u64(a.restorer)?;
        w.u64(a.mask)?;
    }

    // Collect files and shared memory objects first so that ids are known.
    let mut ids = Ids::default();
    let fd_rows: Vec<(i32, Arc<Mutex<OpenFd>>, bool)> = {
        let fds = p.fds.lock().unwrap();
        fds.entries().map(|(n, e)| (n, e.fd.clone(), e.cloexec)).collect()
    };
    for (_, f, _) in &fd_rows {
        ids.file(f).map_err(io)?;
    }
    let vm = p.vm.lock().unwrap();
    for v in &vm.vmas.list {
        if let Some(sh) = &v.shm {
            ids.shm(sh);
        }
    }

    // Shared memory objects (memfd / ashmem backing).
    w.u32(ids.shm_list.len() as u32)?;
    for sh in &ids.shm_list {
        w.u64(sh.cap as u64)?;
        let data = unsafe { std::slice::from_raw_parts(sh.ptr as *const u8, sh.cap) };
        write_pages(w, 0, data)?;
    }

    // Address space layout.
    w.u64(vm.brk_base)?;
    w.u64(vm.brk_cur)?;
    w.u32(vm.vmas.list.len() as u32)?;
    for v in &vm.vmas.list {
        w.u64(v.start)?;
        w.u64(v.end)?;
        w.u32(v.prot)?;
        w.str(&v.label)?;
        w.bool(v.committed)?;
        w.u64(v.file_off)?;
        w.bool(v.shared)?;
        match &v.shm {
            Some(sh) => {
                w.u32(ids.shm[&(Arc::as_ptr(sh) as usize)])?;
                w.u64(v.shm_off)?;
            }
            None => {
                w.u32(u32::MAX)?;
                w.u64(0)?;
            }
        }
    }

    // Private memory: only pages that are not all zero.
    let mut pages = 0u64;
    let mut buf = vec![0u8; 1 << 20];
    for v in &vm.vmas.list {
        if !v.committed || v.shm.is_some() {
            continue;
        }
        let mut addr = v.start;
        while addr < v.end {
            let n = ((v.end - addr) as usize).min(buf.len());
            let chunk = &mut buf[..n];
            // Page by page: never-touched (uncommitted) pages are zero and must not be read,
            // which would commit them; unmapped holes are skipped too.
            for off in (0..n).step_by(PAGE) {
                let pg = &mut chunk[off..off + PAGE];
                let a = addr + off as u64;
                if !vm.space.is_committed(a) || vm.space.read(a, pg).is_err() {
                    pg.fill(0);
                }
            }
            pages += write_pages(w, addr, chunk)?;
            addr += n as u64;
        }
    }
    w.u64(END)?;
    drop(vm);

    // Open files.
    w.u32(ids.file_list.len() as u32)?;
    let mut pipe_ids: HashMap<usize, u32> = HashMap::new();
    let mut memfd_ids: HashMap<usize, u32> = HashMap::new();
    let mut event_ids: HashMap<usize, u32> = HashMap::new();
    let mut binder_ids: HashMap<usize, u32> = HashMap::new();
    for f in ids.file_list.clone() {
        let g = f.lock().unwrap();
        write_file(
            w,
            &g,
            &mut ids,
            &mut pipe_ids,
            &mut memfd_ids,
            &mut event_ids,
            &mut binder_ids,
        )?;
    }
    w.u32(fd_rows.len() as u32)?;
    for (n, f, cloexec) in &fd_rows {
        w.i32(*n)?;
        w.u32(ids.files[&(Arc::as_ptr(f) as usize)])?;
        w.bool(*cloexec)?;
    }

    // Threads: the snapshotting thread first.
    w.u32(others.len() as u32 + 1)?;
    for th in std::iter::once(me).chain(others.iter()) {
        w.i32(th.tid)?;
        write_ctx(w, &th.ctx)?;
        w.u64(th.clear_child_tid)?;
        w.u64(th.sigmask)?;
        w.bytes(&th.sigaltstack)?;
        w.u32(th.pending_signals.len() as u32)?;
        for s in &th.pending_signals {
            w.i32(*s)?;
        }
    }
    w.bytes(MAGIC)?;
    Ok((pages, fd_rows.len()))
}

/// Writes the non-zero pages of `data` (which starts at guest/offset `base`) as runs of
/// `(addr, page count, bytes)`, terminated by `END`. Returns the page count written.
fn write_pages<T: Write>(w: &mut W<T>, base: u64, data: &[u8]) -> std::io::Result<u64> {
    let npages = data.len() / PAGE;
    let nonzero = |i: usize| {
        let pg = &data[i * PAGE..(i + 1) * PAGE];
        let (pre, mid, post) = unsafe { pg.align_to::<u64>() };
        pre.iter().any(|&b| b != 0) || mid.iter().any(|&x| x != 0) || post.iter().any(|&b| b != 0)
    };
    let mut written = 0u64;
    let mut i = 0usize;
    while i < npages {
        if !nonzero(i) {
            i += 1;
            continue;
        }
        let start = i;
        while i < npages && nonzero(i) {
            i += 1;
        }
        w.u64(base + (start * PAGE) as u64)?;
        w.u32((i - start) as u32)?;
        w.bytes(&data[start * PAGE..i * PAGE])?;
        written += (i - start) as u64;
    }
    // Shared-memory objects end their own run list; private memory ends once at the end.
    if base == 0 {
        w.u64(END)?;
    }
    Ok(written)
}

fn identity<T>(map: &mut HashMap<usize, u32>, a: &Arc<T>) -> (u32, bool) {
    let k = Arc::as_ptr(a) as *const u8 as usize;
    if let Some(&id) = map.get(&k) {
        return (id, false);
    }
    let id = map.len() as u32;
    map.insert(k, id);
    (id, true)
}

fn write_file<T: Write>(
    w: &mut W<T>,
    f: &OpenFd,
    ids: &mut Ids,
    pipes: &mut HashMap<usize, u32>,
    memfds: &mut HashMap<usize, u32>,
    events: &mut HashMap<usize, u32>,
    binders: &mut HashMap<usize, u32>,
) -> std::io::Result<()> {
    match f {
        OpenFd::ConsoleIn(_) => w.u8(0),
        OpenFd::ConsoleOut { is_err } => {
            w.u8(1)?;
            w.bool(*is_err)
        }
        OpenFd::HostFile(h) => {
            w.u8(2)?;
            w.str(&h.host_path.to_string_lossy())?;
            w.str(&h.guest_path)?;
            w.bool(h.is_dir)?;
            w.bool(h.append)?;
            w.bool(h.nonblock)?;
            w.u32(h.access)?;
            let pos = if h.is_dir {
                h.dir_pos as u64
            } else {
                (&h.file).seek(SeekFrom::Current(0)).unwrap_or(0)
            };
            w.u64(pos)
        }
        OpenFd::VirtualFile(v) => {
            w.u8(3)?;
            w.str(&v.guest_path)?;
            w.blob(&v.data)?;
            w.u64(v.pos as u64)?;
            w.bool(v.is_dir)?;
            match &v.dir_entries {
                Some(list) => {
                    w.bool(true)?;
                    w.u32(list.len() as u32)?;
                    for e in list {
                        w.str(&e.name)?;
                        w.u8(e.d_type)?;
                        w.u64(e.ino)?;
                    }
                }
                None => w.bool(false)?,
            }
            w.u64(v.dir_pos as u64)
        }
        OpenFd::Memfd(m) => {
            w.u8(4)?;
            let (id, first) = identity(memfds, m);
            w.u32(id)?;
            w.bool(first)?;
            if first {
                let g = m.lock().unwrap();
                w.str(&g.name)?;
                w.u64(g.len as u64)?;
                w.u64(g.pos as u64)?;
                w.bool(g.is_ashmem)?;
                match &g.mapping {
                    Some(sh) => w.u32(ids.shm(sh))?,
                    None => w.u32(u32::MAX)?,
                }
            }
            Ok(())
        }
        OpenFd::DevNull => w.u8(5),
        OpenFd::DevZero => w.u8(6),
        OpenFd::DevUrandom => w.u8(7),
        OpenFd::PipeRead(PipeReadEnd(st), nonblock) => {
            w.u8(8)?;
            write_pipe(w, pipes, st, *nonblock)
        }
        OpenFd::PipeWrite(PipeWriteEnd(st), nonblock) => {
            w.u8(9)?;
            write_pipe(w, pipes, st, *nonblock)
        }
        OpenFd::UnixSocket {
            connected_logd,
            trace,
        } => {
            w.u8(10)?;
            w.bool(*connected_logd)?;
            w.bool(*trace)
        }
        OpenFd::EventFd(ev) => {
            w.u8(11)?;
            let (id, first) = identity(events, ev);
            w.u32(id)?;
            w.bool(first)?;
            if first {
                let g = ev.inner.lock().unwrap();
                w.u64(g.count)?;
                w.bool(g.semaphore)?;
                w.bool(g.nonblock)?;
            }
            Ok(())
        }
        OpenFd::TimerFd(tf) => {
            // Timers are not shared through dup() in practice; save the plain state.
            w.u8(12)?;
            let g = tf.inner.lock().unwrap();
            w.i32(g.clockid)?;
            let remaining = g
                .next_fire
                .map(|n| n.saturating_duration_since(Instant::now()).as_nanos() as u64 + 1);
            w.u64(remaining.unwrap_or(0))?;
            w.u64(g.interval.as_nanos() as u64)?;
            w.bool(g.nonblock)
        }
        OpenFd::Epoll(ep) => {
            w.u8(13)?;
            let mut g = ep.lock().unwrap();
            g.entries.retain(|_, e| e.fd.strong_count() > 0);
            w.u32(g.entries.len() as u32)?;
            for (fd, e) in &g.entries {
                w.i32(*fd)?;
                w.u32(e.events)?;
                w.u64(e.data)?;
                w.u32(ids.files[&(e.fd.as_ptr() as usize)])?;
            }
            Ok(())
        }
        OpenFd::Binder(b) => {
            w.u8(14)?;
            let (id, first) = identity(binders, b);
            w.u32(id)?;
            w.bool(first)?;
            if first {
                let snap = b
                    .snapshot()
                    .map_err(|e| std::io::Error::new(std::io::ErrorKind::Other, e))?;
                w.str(&b.path)?;
                match snap.mmap {
                    Some((base, len)) => {
                        w.bool(true)?;
                        w.u64(base)?;
                        w.u64(len)?;
                    }
                    None => w.bool(false)?,
                }
                w.u32(snap.bufs.len() as u32)?;
                for (off, len) in &snap.bufs {
                    w.u64(*off)?;
                    w.u64(*len)?;
                }
                w.u32(snap.stubs.len() as u32)?;
                for (h, n) in &snap.stubs {
                    w.u32(*h)?;
                    w.str(n)?;
                }
                w.u32(snap.next_handle)?;
                w.u32(snap.max_threads)?;
                w.u32(snap.started_threads)?;
                w.u32(snap.loopers.len() as u32)?;
                for (tid, l) in &snap.loopers {
                    w.i32(*tid)?;
                    w.u32(*l)?;
                }
            }
            Ok(())
        }
        OpenFd::Wkfb { .. } => Err(std::io::Error::new(
            std::io::ErrorKind::Other,
            "/dev/wkfb cannot be snapshotted",
        )),
        OpenFd::SockPair(..) => Err(std::io::Error::new(
            std::io::ErrorKind::Other,
            "socketpair cannot be snapshotted",
        )),
        OpenFd::Inet(_) => Err(std::io::Error::new(
            std::io::ErrorKind::Other,
            "an inet socket cannot be snapshotted",
        )),
    }
}

fn write_pipe<T: Write>(
    w: &mut W<T>,
    pipes: &mut HashMap<usize, u32>,
    st: &Arc<PipeState>,
    nonblock: bool,
) -> std::io::Result<()> {
    let (id, first) = identity(pipes, st);
    w.u32(id)?;
    w.bool(nonblock)?;
    w.bool(first)?;
    if first {
        let v: Vec<u8> = st.inner.lock().unwrap().buf.iter().copied().collect();
        w.blob(&v)?;
    }
    Ok(())
}

// ---------------------------------------------------------------------------------------
// Restoring
// ---------------------------------------------------------------------------------------

/// Reads the kernel-wide header (pid counter, uptime) so the caller can build a `Kernel`
/// whose monotonic clock continues where the snapshot left off.
pub fn peek_uptime(path: &std::path::Path) -> Result<Duration, String> {
    let f = File::open(path).map_err(|e| format!("open {}: {e}", path.display()))?;
    let mut r = R { inp: BufReader::new(f) };
    let mut magic = [0u8; 8];
    r.fill(&mut magic)?;
    if &magic != MAGIC {
        return Err(format!("{} is not a wkernel snapshot", path.display()));
    }
    let _next_pid = r.u64()?;
    Ok(Duration::from_nanos(r.u64()?))
}

/// Rebuilds the snapshotted process inside `kernel`, starts every thread except the one
/// that took the snapshot on its own host thread, and returns that one for the caller to
/// run.
pub fn restore(kernel: Arc<Kernel>, path: &std::path::Path) -> Result<GuestThread, String> {
    restore_impl(kernel, path, None).map(|t| t.expect("new process"))
}

/// `execve("/dev/wkzygote", argv)`: replace the calling (single-threaded) process with the
/// snapshot, like an exec. The process keeps its global pid; it gets a pid namespace in
/// which it, and its threads, keep the ids recorded in the snapshot.
pub fn exec_restore(t: &mut GuestThread, path: &std::path::Path) -> Result<(), String> {
    let kernel = t.proc.kernel.clone();
    restore_impl(kernel, path, Some(t)).map(|_| ())
}

fn restore_impl(
    kernel: Arc<Kernel>,
    path: &std::path::Path,
    into: Option<&mut GuestThread>,
) -> Result<Option<GuestThread>, String> {
    let started = Instant::now();
    let f = File::open(path).map_err(|e| format!("open {}: {e}", path.display()))?;
    let mut r = R {
        inp: BufReader::with_capacity(1 << 20, f),
    };
    let mut magic = [0u8; 8];
    r.fill(&mut magic)?;
    if &magic != MAGIC {
        return Err(format!("{} is not a wkernel snapshot", path.display()));
    }
    let next_pid = r.u64()? as i32;
    let _uptime = r.u64()?;
    if into.is_none() {
        kernel.next_pid.store(next_pid, Ordering::Relaxed);
    }

    let pid = r.i32()?;
    let ppid = r.i32()?;
    let binder_pid = into.as_ref().map(|t| t.proc.pid).unwrap_or(pid);
    let pgid = r.i32()?;
    let cwd = r.str()?;
    let exe = r.str()?;
    let comm = r.str()?;
    let n = r.u32()?;
    let mut cmdline = Vec::new();
    for _ in 0..n {
        cmdline.push(r.str()?);
    }
    let arg_start = r.u64()?;
    let arg_end = r.u64()?;
    let umask = r.u32()?;
    let mut sigactions = HashMap::new();
    for _ in 0..r.u32()? {
        let sig = r.i32()?;
        sigactions.insert(
            sig,
            GuestSigAction {
                handler: r.u64()?,
                flags: r.u64()?,
                restorer: r.u64()?,
                mask: r.u64()?,
            },
        );
    }

    // Shared memory objects.
    let mut shms: Vec<Arc<ShmMapping>> = Vec::new();
    for _ in 0..r.u32()? {
        let cap = r.u64()? as usize;
        let sh = ShmMapping::new(cap).map_err(|e| format!("shm alloc failed ({e})"))?;
        let dst = unsafe { std::slice::from_raw_parts_mut(sh.ptr, sh.cap) };
        loop {
            let off = r.u64()?;
            if off == END {
                break;
            }
            let n = r.u32()? as usize * PAGE;
            let o = off as usize;
            if o + n > dst.len() {
                return Err("snapshot corrupt: shm page out of range".into());
            }
            r.fill(&mut dst[o..o + n])?;
        }
        shms.push(sh);
    }

    // Address space.
    let cpu = DynarmicCpu::new_for_wkernel(CODE_CACHE_BYTES)
        .map_err(|e| format!("dynarmic init: {e}"))?;
    let space = cpu.space_handle();
    let brk_base = r.u64()?;
    let brk_cur = r.u64()?;
    let mut vmas = VmaTable::default();
    for _ in 0..r.u32()? {
        let start = r.u64()?;
        let end = r.u64()?;
        let prot = r.u32()?;
        let label = r.str()?;
        let committed = r.bool()?;
        let file_off = r.u64()?;
        let shared = r.bool()?;
        let shm_id = r.u32()?;
        let shm_off = r.u64()?;
        let shm = if shm_id == u32::MAX {
            None
        } else {
            Some(
                shms.get(shm_id as usize)
                    .cloned()
                    .ok_or("snapshot corrupt: bad shm id")?,
            )
        };
        if committed {
            match &shm {
                Some(sh) => {
                    let ptr = unsafe { sh.ptr.add(shm_off as usize) };
                    space
                        .map_external(start, end - start, ptr, prot)
                        .map_err(|e| e.0)?;
                }
                None => space.map(start, end - start).map_err(|e| e.0)?,
            }
        }
        vmas.list.push(Vma {
            start,
            end,
            prot,
            label,
            shm,
            shm_off,
            committed,
            file_off,
            shared,
        });
    }
    let base = space.host_base().ok_or("no host base")?;
    let mut mem_pages = 0u64;
    loop {
        let addr = r.u64()?;
        if addr == END {
            break;
        }
        let n = r.u32()? as usize * PAGE;
        if !space.is_mapped(addr, n as u64) {
            return Err(format!("snapshot corrupt: page run {addr:#x} not mapped"));
        }
        space.commit(addr, n as u64).map_err(|e| e.0)?;
        // Freshly mapped private pages are host read/write until `protect` below.
        let dst = unsafe { std::slice::from_raw_parts_mut(base.add(addr as usize), n) };
        r.fill(dst)?;
        mem_pages += (n / PAGE) as u64;
    }
    for v in &vmas.list {
        if v.committed && v.shm.is_none() {
            space
                .protect(v.start, v.end - v.start, v.prot)
                .map_err(|e| e.0)?;
        }
    }
    let vm = VmState {
        space,
        vmas,
        brk_base,
        brk_cur,
        file_wb: Vec::new(),
    };

    // Files.
    let nfiles = r.u32()? as usize;
    let mut files: Vec<Arc<Mutex<OpenFd>>> = Vec::with_capacity(nfiles);
    let mut epoll_fill: Vec<(usize, Vec<(i32, u32, u64, u32)>)> = Vec::new();
    let mut pipes: HashMap<u32, Arc<PipeState>> = HashMap::new();
    let mut memfds: HashMap<u32, Arc<Mutex<MemfdState>>> = HashMap::new();
    let mut events: HashMap<u32, Arc<EventFdState>> = HashMap::new();
    let mut binders: HashMap<u32, Arc<BinderState>> = HashMap::new();
    for i in 0..nfiles {
        let tag = r.u8()?;
        let fd = match tag {
            0 => OpenFd::console_in(),
            1 => OpenFd::console_out(r.bool()?),
            2 => {
                let host_path = PathBuf::from(r.str()?);
                let guest_path = r.str()?;
                let is_dir = r.bool()?;
                let append = r.bool()?;
                let nonblock = r.bool()?;
                let access = r.u32()?;
                let pos = r.u64()?;
                let mut opts = OpenOptions::new();
                if is_dir {
                    opts.read(true).custom_flags(0x0200_0000); // FILE_FLAG_BACKUP_SEMANTICS
                } else {
                    match access {
                        0 => opts.read(true),
                        1 => opts.write(true),
                        _ => opts.read(true).write(true),
                    };
                }
                let mut file = opts
                    .open(&host_path)
                    .map_err(|e| format!("reopen {}: {e}", host_path.display()))?;
                if !is_dir {
                    let _ = file.seek(SeekFrom::Start(pos));
                }
                OpenFd::HostFile(HostFileState {
                    file,
                    access,
                    host_path,
                    guest_path,
                    is_dir,
                    append,
                    nonblock,
                    dir_entries: None,
                    dir_pos: if is_dir { pos as usize } else { 0 },
                })
            }
            3 => {
                let guest_path = r.str()?;
                let data = r.blob()?;
                let pos = r.u64()? as usize;
                let is_dir = r.bool()?;
                let dir_entries = if r.bool()? {
                    let mut list = Vec::new();
                    for _ in 0..r.u32()? {
                        list.push(DirEntryItem {
                            name: r.str()?,
                            d_type: r.u8()?,
                            ino: r.u64()?,
                        });
                    }
                    Some(list)
                } else {
                    None
                };
                let dir_pos = r.u64()? as usize;
                OpenFd::VirtualFile(VirtualFileState {
                    guest_path,
                    data,
                    pos,
                    is_dir,
                    dir_entries,
                    dir_pos,
                })
            }
            4 => {
                let id = r.u32()?;
                if r.bool()? {
                    let name = r.str()?;
                    let len = r.u64()? as usize;
                    let pos = r.u64()? as usize;
                    let is_ashmem = r.bool()?;
                    let sid = r.u32()?;
                    let mapping = if sid == u32::MAX {
                        None
                    } else {
                        Some(
                            shms.get(sid as usize)
                                .cloned()
                                .ok_or("snapshot corrupt: bad memfd shm id")?,
                        )
                    };
                    memfds.insert(
                        id,
                        Arc::new(Mutex::new(MemfdState {
                            name,
                            len,
                            pos,
                            mapping,
                            is_ashmem,
                        })),
                    );
                }
                OpenFd::Memfd(memfds.get(&id).cloned().ok_or("snapshot corrupt: memfd id")?)
            }
            5 => OpenFd::DevNull,
            6 => OpenFd::DevZero,
            7 => OpenFd::DevUrandom,
            8 | 9 => {
                let id = r.u32()?;
                let nonblock = r.bool()?;
                if r.bool()? {
                    let buf = r.blob()?;
                    pipes.insert(
                        id,
                        Arc::new(PipeState {
                            inner: Mutex::new(PipeInner {
                                buf: buf.into_iter().collect(),
                                readers: 0,
                                writers: 0,
                            }),
                            cv: Condvar::new(),
                        }),
                    );
                }
                let st = pipes.get(&id).cloned().ok_or("snapshot corrupt: pipe id")?;
                {
                    let mut g = st.inner.lock().unwrap();
                    if tag == 8 {
                        g.readers += 1;
                    } else {
                        g.writers += 1;
                    }
                }
                if tag == 8 {
                    OpenFd::PipeRead(PipeReadEnd(st), nonblock)
                } else {
                    OpenFd::PipeWrite(PipeWriteEnd(st), nonblock)
                }
            }
            10 => OpenFd::UnixSocket {
                connected_logd: r.bool()?,
                trace: r.bool()?,
            },
            11 => {
                let id = r.u32()?;
                if r.bool()? {
                    let count = r.u64()?;
                    let semaphore = r.bool()?;
                    let nonblock = r.bool()?;
                    events.insert(id, EventFdState::new(count, semaphore, nonblock));
                }
                OpenFd::EventFd(events.get(&id).cloned().ok_or("snapshot corrupt: eventfd id")?)
            }
            12 => {
                let clockid = r.i32()?;
                let remaining = r.u64()?;
                let interval = Duration::from_nanos(r.u64()?);
                let nonblock = r.bool()?;
                let tf = TimerFdState::new(clockid, nonblock);
                {
                    let mut g = tf.inner.lock().unwrap();
                    g.interval = interval;
                    g.next_fire = if remaining == 0 {
                        None
                    } else {
                        Some(Instant::now() + Duration::from_nanos(remaining - 1))
                    };
                }
                OpenFd::TimerFd(tf)
            }
            13 => {
                let mut ents = Vec::new();
                for _ in 0..r.u32()? {
                    ents.push((r.i32()?, r.u32()?, r.u64()?, r.u32()?));
                }
                epoll_fill.push((i, ents));
                OpenFd::Epoll(Arc::new(Mutex::new(EpollState::default())))
            }
            14 => {
                let id = r.u32()?;
                if r.bool()? {
                    let path = r.str()?;
                    let mmap = if r.bool()? { Some((r.u64()?, r.u64()?)) } else { None };
                    let mut bufs = Vec::new();
                    for _ in 0..r.u32()? {
                        bufs.push((r.u64()?, r.u64()?));
                    }
                    let mut stubs = Vec::new();
                    for _ in 0..r.u32()? {
                        stubs.push((r.u32()?, r.str()?));
                    }
                    let next_handle = r.u32()?;
                    let max_threads = r.u32()?;
                    let started_threads = r.u32()?;
                    let mut loopers = Vec::new();
                    for _ in 0..r.u32()? {
                        loopers.push((r.i32()?, r.u32()?));
                    }
                    let dev = kernel.binder_device(&path);
                    let b = BinderState::open(dev, path, binder_pid);
                    b.restore(
                        &ProcSnapshot {
                            mmap,
                            bufs,
                            stubs,
                            next_handle,
                            max_threads,
                            loopers,
                            started_threads,
                        },
                        Some(vm.space.clone()),
                    );
                    binders.insert(id, Arc::new(b));
                }
                OpenFd::Binder(binders.get(&id).cloned().ok_or("snapshot corrupt: binder id")?)
            }
            other => return Err(format!("snapshot corrupt: unknown file tag {other}")),
        };
        files.push(Arc::new(Mutex::new(fd)));
    }
    for (i, ents) in epoll_fill {
        let target = files[i].clone();
        let g = target.lock().unwrap();
        if let OpenFd::Epoll(ep) = &*g {
            let mut eg = ep.lock().unwrap();
            for (fd, events, data, fid) in ents {
                let f = files
                    .get(fid as usize)
                    .cloned()
                    .ok_or("snapshot corrupt: epoll target")?;
                eg.entries.insert(fd, EpollEntry { events, data, fd: Arc::downgrade(&f) });
            }
        }
    }
    let mut fdt = FdTable::new();
    for _ in 0..r.u32()? {
        let n = r.i32()?;
        let fid = r.u32()? as usize;
        let cloexec = r.bool()?;
        let f = files.get(fid).cloned().ok_or("snapshot corrupt: fd target")?;
        fdt.insert_at(n, FdEntry { fd: f, cloexec });
    }

    // Threads.
    let nthreads = r.u32()? as usize;
    let mut frozen = Vec::with_capacity(nthreads);
    for _ in 0..nthreads {
        let tid = r.i32()?;
        let ctx = read_ctx(&mut r)?;
        let clear_child_tid = r.u64()?;
        let sigmask = r.u64()?;
        let mut sigaltstack = [0u8; 24];
        r.fill(&mut sigaltstack)?;
        let mut pending_signals = Vec::new();
        for _ in 0..r.u32()? {
            pending_signals.push(r.i32()?);
        }
        frozen.push(FrozenThread {
            tid,
            ctx,
            clear_child_tid,
            sigmask,
            sigaltstack,
            pending_signals,
        });
    }
    r.fill(&mut magic)?;
    if &magic != MAGIC {
        return Err("snapshot corrupt: bad trailer".into());
    }
    if frozen.is_empty() {
        return Err("snapshot has no threads".into());
    }

    // Cores: the first thread keeps the core that owns the address space.
    let mut cores: Vec<DynarmicCpu> = vec![cpu];
    for _ in 1..frozen.len() {
        let c = cores[0]
            .clone_core(WORKER_CODE_CACHE_BYTES)
            .map_err(|e| e.to_string())?;
        cores.push(c);
    }
    for (c, th) in cores.iter_mut().zip(frozen.iter()) {
        c.load_context(&th.ctx);
    }

    if let Some(t) = into {
        let proc = t.proc.clone();
        let ns = PidNs::new(next_pid);
        ns.map(pid, proc.pid);
        let mut globals = Vec::with_capacity(frozen.len());
        for (i, th) in frozen.iter().enumerate() {
            let g = if i == 0 { t.tid } else { kernel.alloc_pid() };
            ns.map(th.tid, g);
            globals.push(g);
        }
        let tid_map: HashMap<i32, i32> =
            frozen.iter().map(|th| th.tid).zip(globals.iter().copied()).collect();
        let mut seen = std::collections::HashSet::new();
        for e in fdt.entries() {
            if let OpenFd::Binder(b) = &*e.1.fd.lock().unwrap() {
                if seen.insert(Arc::as_ptr(b) as usize) {
                    b.remap_tids(&tid_map);
                }
            }
        }
        let mut cores_it = cores.into_iter();
        let main_core = cores_it.next().expect("one core");
        let tctrl = proc.threads.lock().unwrap().get(&t.tid).cloned();
        if let Some(tc) = &tctrl {
            tc.lock().unwrap().preempter = None;
        }
        *proc.vm.lock().unwrap() = vm;
        t.cpu = main_core;
        if let Some(tc) = &tctrl {
            let mut g = tc.lock().unwrap();
            g.preempter = t.cpu.preempter();
            g.last_pc = frozen[0].ctx.pc;
            g.pending_signals = frozen[0].pending_signals.iter().copied().collect();
        }
        let old_fds = std::mem::replace(&mut *proc.fds.lock().unwrap(), fdt);
        drop(old_fds);
        *proc.sigactions.lock().unwrap() = sigactions;
        *proc.cwd.lock().unwrap() = cwd;
        *proc.exe.lock().unwrap() = exe.clone();
        *proc.comm.lock().unwrap() = comm.clone();
        *proc.cmdline.lock().unwrap() = cmdline.clone();
        *proc.arg_range.lock().unwrap() = (arg_start, arg_end);
        proc.umask.store(umask, Ordering::Relaxed);
        *proc.ns.lock().unwrap() = Some(ns);
        t.clear_child_tid = frozen[0].clear_child_tid;
        t.sigmask = frozen[0].sigmask;
        t.sigaltstack = frozen[0].sigaltstack;

        for ((th, g), c) in frozen.iter().zip(globals.iter()).skip(1).zip(cores_it) {
            proc.threads.lock().unwrap().insert(
                *g,
                Arc::new(Mutex::new(ThreadControl {
                    pending_signals: th.pending_signals.iter().copied().collect(),
                    preempter: c.preempter(),
                    last_pc: th.ctx.pc,
                    ..Default::default()
                })),
            );
            proc.live_threads.fetch_add(1, Ordering::AcqRel);
            let gt = GuestThread {
                proc: proc.clone(),
                tid: *g,
                cpu: c,
                clear_child_tid: th.clear_child_tid,
                sigmask: th.sigmask,
                sigaltstack: th.sigaltstack,
                unimpl_warned: Default::default(),
            };
            let tid = *g;
            std::thread::Builder::new()
                .name(format!("wkernel-tid-{tid}"))
                .stack_size(8 * 1024 * 1024)
                .spawn(move || {
                    let mut t = gt;
                    let _ = t.run_loop();
                })
                .map_err(|e| format!("spawn thread {tid}: {e}"))?;
        }
        proc.refresh_proc_snapshots();
        kernel.update_proc_exec(proc.pid, comm, cmdline, exe);
        proc.signal_vfork_done();
        if std::env::var_os("WKERNEL_SNAPSHOT_LOG").is_some() {
            eprintln!(
                "[snapshot] pid {} became zygote pid {pid}: {} threads, {} MiB, {nfiles} files in {} ms",
                proc.pid,
                proc.live_threads.load(Ordering::Relaxed),
                mem_pages * PAGE as u64 / (1024 * 1024),
                started.elapsed().as_millis()
            );
        }
        return Ok(None);
    }

    let maps_snapshot = Arc::new(Mutex::new(vm.vmas.format_maps()));
    let fd_snapshot = Arc::new(Mutex::new(fdt.snapshot()));
    let mut threads = HashMap::new();
    for (th, c) in frozen.iter().zip(cores.iter()) {
        threads.insert(
            th.tid,
            Arc::new(Mutex::new(ThreadControl {
                pending_signals: th.pending_signals.iter().copied().collect(),
                preempter: c.preempter(),
                last_pc: th.ctx.pc,
                ..Default::default()
            })),
        );
    }
    let proc = Arc::new(SharedProc {
        kernel: kernel.clone(),
        pid,
        ppid,
        pgid: AtomicI32::new(pgid),
        cwd: Mutex::new(cwd),
        exe: Mutex::new(exe.clone()),
        comm: Mutex::new(comm.clone()),
        cmdline: Mutex::new(cmdline.clone()),
        arg_range: Mutex::new((arg_start, arg_end)),
        umask: AtomicU32::new(umask),
        vm: Mutex::new(vm),
        fds: Mutex::new(fdt),
        futexes: Mutex::new(HashMap::new()),
        sigactions: Mutex::new(sigactions),
        threads: Mutex::new(threads),
        live_threads: AtomicUsize::new(frozen.len()),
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
        cred: Mutex::new(Default::default()),
    });
    kernel.register_proc(
        pid,
        ppid,
        pgid,
        comm,
        cmdline,
        exe,
        maps_snapshot,
        fd_snapshot,
        Some(Arc::downgrade(&proc)),
    );

    let mut main = None;
    for (th, c) in frozen.into_iter().zip(cores.into_iter()) {
        let gt = GuestThread {
            proc: proc.clone(),
            tid: th.tid,
            cpu: c,
            clear_child_tid: th.clear_child_tid,
            sigmask: th.sigmask,
            sigaltstack: th.sigaltstack,
            unimpl_warned: Default::default(),
        };
        if main.is_none() {
            main = Some(gt);
            continue;
        }
        let tid = gt.tid;
        std::thread::Builder::new()
            .name(format!("wkernel-tid-{tid}"))
            .stack_size(8 * 1024 * 1024)
            .spawn(move || {
                let mut t = gt;
                let _ = t.run_loop();
            })
            .map_err(|e| format!("spawn thread {tid}: {e}"))?;
    }
    if std::env::var_os("WKERNEL_SNAPSHOT_LOG").is_some() {
        eprintln!(
            "[snapshot] restored pid {pid}: {} threads, {} MiB, {nfiles} files in {} ms",
            proc.live_threads.load(Ordering::Relaxed),
            mem_pages * PAGE as u64 / (1024 * 1024),
            started.elapsed().as_millis()
        );
    }
    main.map(Some).ok_or_else(|| "snapshot has no threads".to_string())
}
