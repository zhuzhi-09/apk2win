//! The NDK's ALooper (libandroid). A looper belongs to one guest thread and watches descriptors
//! from `io`. Engine threads (Flutter's UI, raster and IO threads) run their own loop with
//! `ALooper_pollOnce`. The main thread's looper is the Java main Looper on Android; here the
//! Java side waits for it in `waitMainLooper` and runs its callbacks through `poll_main`.

use crate::cpu::{Cpu, Result};
use crate::io::{Looper, LooperFd};
use crate::runtime::Runtime;
use std::time::{Duration, Instant};

const POLL_WAKE: i64 = -1;
const POLL_CALLBACK: i64 = -2;
const POLL_TIMEOUT: i64 = -3;
const POLL_ERROR: i64 = -4;

pub fn register(rt: &mut Runtime, cpu: &mut dyn Cpu) -> Result<()> {
    rt.export(cpu, "ALooper_forThread", |rt, _| Ok(for_thread(rt)))?;
    rt.export(cpu, "ALooper_prepare", |rt, _| {
        let h = for_thread(rt);
        if h != 0 {
            return Ok(h);
        }
        let h = rt.alloc_data(16, 16);
        let java_main = !rt.cur.spawned;
        rt.io.lock().loopers.insert(h, Looper { tid: rt.cur.tid, java_main, fds: Vec::new(), woken: false });
        if rt.verbose {
            eprintln!("[native] ALooper_prepare: looper {h:#x} for thread {} (java main: {java_main})", rt.cur.tid);
        }
        Ok(h)
    })?;
    rt.export(cpu, "ALooper_acquire", |_, _| Ok(0))?;
    rt.export(cpu, "ALooper_release", |_, _| Ok(0))?;
    rt.export(cpu, "ALooper_wake", |rt, cpu| {
        if let Some(l) = rt.io.lock().loopers.get_mut(&cpu.x(0)) {
            l.woken = true;
        }
        rt.io.notify();
        Ok(0)
    })?;
    rt.export(cpu, "ALooper_addFd", |rt, cpu| {
        // (looper, fd, ident, events, callback, data)
        let (h, fd, ident, events, callback, data) =
            (cpu.x(0), cpu.x(1) as i32, cpu.x(2) as i32, cpu.x(3) as u32, cpu.x(4), cpu.x(5));
        let mut st = rt.io.lock();
        let Some(l) = st.loopers.get_mut(&h) else { return Ok(-1i64 as u64) };
        l.fds.retain(|f| f.fd != fd);
        l.fds.push(LooperFd { fd, ident, events, callback, data });
        drop(st);
        rt.io.notify();
        Ok(1)
    })?;
    rt.export(cpu, "ALooper_removeFd", |rt, cpu| {
        let (h, fd) = (cpu.x(0), cpu.x(1) as i32);
        let mut st = rt.io.lock();
        let Some(l) = st.loopers.get_mut(&h) else { return Ok(-1i64 as u64) };
        let before = l.fds.len();
        l.fds.retain(|f| f.fd != fd);
        Ok((l.fds.len() != before) as u64)
    })?;
    rt.export(cpu, "ALooper_pollOnce", |rt, cpu| {
        let (timeout, out) = (cpu.x(0) as i32, [cpu.x(1), cpu.x(2), cpu.x(3)]);
        let h = for_thread(rt);
        Ok(poll_once(rt, cpu, h, timeout, out)? as u64)
    })?;
    rt.export(cpu, "ALooper_pollAll", |rt, cpu| {
        let (timeout, out) = (cpu.x(0) as i32, [cpu.x(1), cpu.x(2), cpu.x(3)]);
        let h = for_thread(rt);
        let deadline = (timeout >= 0).then(|| Instant::now() + Duration::from_millis(timeout as u64));
        loop {
            let left = deadline.map_or(-1, |d| d.saturating_duration_since(Instant::now()).as_millis() as i32);
            let r = poll_once(rt, cpu, h, left, out)?;
            if r != POLL_CALLBACK {
                return Ok(r as u64);
            }
        }
    })?;
    Ok(())
}

fn for_thread(rt: &Runtime) -> u64 {
    let tid = rt.cur.tid;
    rt.io.lock().loopers.iter().find(|(_, l)| l.tid == tid).map_or(0, |(&h, _)| h)
}

/// One round of `ALooper_pollOnce` on looper `h`: callbacks of ready descriptors run, a ready
/// descriptor without a callback is reported through `out` (outFd, outEvents, outData).
pub fn poll_once(rt: &mut Runtime, cpu: &mut dyn Cpu, h: u64, timeout_ms: i32, out: [u64; 3]) -> Result<i64> {
    if h == 0 {
        return Ok(POLL_ERROR);
    }
    let deadline = (timeout_ms >= 0).then(|| Instant::now() + Duration::from_millis(timeout_ms as u64));
    loop {
        let (ready, woken, _) = rt.io.lock().looper_ready(h, Instant::now());
        if woken {
            if let Some(l) = rt.io.lock().loopers.get_mut(&h) {
                l.woken = false;
            }
            return Ok(POLL_WAKE);
        }
        if let Some(&(fd, ident, ev, _, data)) = ready.iter().find(|r| r.3 == 0) {
            for (addr, v) in out.iter().zip([fd as u64, ev as u64, data]) {
                if *addr != 0 {
                    if v == data { cpu.write_u64(*addr, v)? } else { cpu.write_u32(*addr, v as u32)? }
                }
            }
            return Ok(ident as i64);
        }
        if !ready.is_empty() {
            for (fd, _, ev, callback, data) in ready {
                let keep = rt.call(cpu, callback, &[fd as u64, ev as u64, data])? as i32;
                if keep == 0 {
                    if let Some(l) = rt.io.lock().loopers.get_mut(&h) {
                        l.fds.retain(|f| !(f.fd == fd && f.callback == callback));
                    }
                }
            }
            return Ok(POLL_CALLBACK);
        }
        if deadline.is_some_and(|d| Instant::now() >= d) {
            return Ok(POLL_TIMEOUT);
        }
        let io = rt.io.clone();
        rt.unlocked(cpu, || {
            io.wait(deadline, |st, now| {
                let (r, w, next) = st.looper_ready(h, now);
                (w || !r.is_empty(), next)
            })
        });
    }
}

/// Runs what is ready on the Java main thread's loopers (called on that thread).
pub fn poll_main(rt: &mut Runtime, cpu: &mut dyn Cpu) -> Result<i32> {
    let mains: Vec<u64> = rt.io.lock().loopers.iter().filter(|(_, l)| l.java_main).map(|(&h, _)| h).collect();
    let mut ran = 0;
    for h in mains {
        // Bounded, so a descriptor that stays ready cannot keep the Java main thread here.
        for _ in 0..8 {
            if poll_once(rt, cpu, h, 0, [0; 3])? != POLL_CALLBACK {
                break;
            }
            ran += 1;
        }
    }
    Ok(ran)
}
