//! Guest threads. Every guest thread is a host thread, but only one of them runs guest code (or
//! touches the runtime) at a time: the one holding the `Gil`. All guest threads share the one
//! CPU backend and take turns on it; whoever takes the lock loads its own registers first.
//!
//! The holder gives the lock up when it blocks (futex waits, sleeps, calls into Java) and when
//! another thread has waited a couple of milliseconds, which halts the JIT at the next block
//! boundary (`Cpu::preempter`). The lock is a ticket lock, so turns go round in arrival order.

use crate::cpu::Preempter;
use std::sync::{Condvar, Mutex, OnceLock};
use std::thread::ThreadId;
use std::time::{Duration, Instant};

/// How long a thread waits for its turn before it asks the running guest to stop.
const SLICE: Duration = Duration::from_millis(2);

#[derive(Default)]
struct GilState {
    next_ticket: u64,
    serving: u64,
    owner: Option<ThreadId>,
}

#[derive(Default)]
pub struct Gil {
    state: Mutex<GilState>,
    cv: Condvar,
    preempt: OnceLock<Preempter>,
}

impl Gil {
    pub fn set_preempter(&self, p: Option<Preempter>) {
        if let Some(p) = p {
            let _ = self.preempt.set(p);
        }
    }

    pub fn acquire(&self) {
        let me = std::thread::current().id();
        let mut st = self.state.lock().unwrap_or_else(|p| p.into_inner());
        assert!(st.owner != Some(me), "apk2win: guest lock taken twice by one thread");
        let ticket = st.next_ticket;
        st.next_ticket += 1;
        while !(st.serving == ticket && st.owner.is_none()) {
            let (s, timeout) = self.cv.wait_timeout(st, SLICE).unwrap_or_else(|p| p.into_inner());
            st = s;
            if timeout.timed_out() && st.owner.is_some() {
                if let Some(p) = self.preempt.get() {
                    p();
                }
            }
        }
        st.owner = Some(me);
    }

    pub fn release(&self) {
        let mut st = self.state.lock().unwrap_or_else(|p| p.into_inner());
        debug_assert_eq!(st.owner, Some(std::thread::current().id()));
        st.owner = None;
        st.serving += 1;
        drop(st);
        self.cv.notify_all();
    }

    pub fn held_by_me(&self) -> bool {
        let st = self.state.lock().unwrap_or_else(|p| p.into_inner());
        st.owner == Some(std::thread::current().id())
    }

    /// Whether some other thread is waiting for its turn.
    pub fn contended(&self) -> bool {
        let st = self.state.lock().unwrap_or_else(|p| p.into_inner());
        st.next_ticket > st.serving + 1
    }
}

/// One thread parked in `futex(FUTEX_WAIT*)`.
pub struct FutexWaiter {
    pub bitset: u32,
    woken: Mutex<bool>,
    cv: Condvar,
}

impl FutexWaiter {
    pub fn new(bitset: u32) -> Self {
        FutexWaiter { bitset, woken: Mutex::new(false), cv: Condvar::new() }
    }

    pub fn wake(&self) {
        *self.woken.lock().unwrap_or_else(|p| p.into_inner()) = true;
        self.cv.notify_one();
    }

    /// Waits until woken or until `deadline`. Returns whether it was woken.
    pub fn wait(&self, deadline: Option<Instant>) -> bool {
        let mut w = self.woken.lock().unwrap_or_else(|p| p.into_inner());
        while !*w {
            match deadline {
                None => w = self.cv.wait(w).unwrap_or_else(|p| p.into_inner()),
                Some(d) => {
                    let now = Instant::now();
                    if now >= d {
                        return false;
                    }
                    w = self.cv.wait_timeout(w, d - now).unwrap_or_else(|p| p.into_inner()).0;
                }
            }
        }
        true
    }
}

/// The per-thread part of the runtime: saved when a thread gives up the lock, restored when it
/// takes it back.
#[derive(Clone)]
pub struct GuestThread {
    pub tid: u32,
    /// TPIDR_EL0 and stack top used when this thread enters the guest from the host (depth 0).
    pub tls: u64,
    pub stack_top: u64,
    /// CLONE_CHILD_CLEARTID: zeroed and futex-woken when the thread exits.
    pub clear_tid: u64,
    /// Created by the guest's `clone`, as opposed to a host (Java) thread calling in.
    pub spawned: bool,
}
