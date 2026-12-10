//! Descriptors that are not files: timerfd, eventfd and epoll, plus the NDK's ALooper built on
//! them. Their state lives apart from the runtime, behind its own lock, so a host thread can wait
//! for a descriptor to become ready without holding the guest lock (see `Io::wait`), and the
//! Java main thread can learn that its looper has work without entering the guest.
//!
//! Every change that can make something ready notifies the condition variable; waiters
//! re-check and otherwise sleep until the nearest timer deadline.

use std::collections::HashMap;
use std::sync::{Condvar, Mutex, MutexGuard};
use std::time::{Duration, Instant};

pub const EPOLLIN: u32 = 0x1;
pub const EPOLLOUT: u32 = 0x4;
pub const EPOLLET: u32 = 1 << 31;
pub const EPOLLONESHOT: u32 = 1 << 30;

/// How often a thread waiting on sockets polls them again.
const SOCKET_RECHECK: Duration = Duration::from_millis(4);

pub enum Special {
    Timer { deadline: Option<Instant>, interval: Duration, realtime: bool },
    Event { count: u64, semaphore: bool },
    /// The two ends of a pipe share a buffer in `IoState::pipes`.
    PipeRead { id: u64 },
    PipeWrite { id: u64 },
    /// fd -> (events, data)
    Epoll { interest: HashMap<i32, (u32, u64)> },
    /// A host (Winsock) socket, always in non-blocking mode; see `net`.
    Socket { s: usize },
}

pub struct LooperFd {
    pub fd: i32,
    pub ident: i32,
    pub events: u32,
    pub callback: u64,
    pub data: u64,
}

pub struct Looper {
    /// Guest thread the looper belongs to.
    pub tid: u32,
    /// Belongs to the guest's main thread, whose loop is the Java main Looper rather than
    /// `ALooper_pollOnce` calls; the Java side polls it when `main_ready` says so.
    pub java_main: bool,
    pub fds: Vec<LooperFd>,
    pub woken: bool,
}

#[derive(Default)]
pub struct IoState {
    pub fds: HashMap<i32, Special>,
    /// Keyed by the guest handle (`ALooper*`).
    pub loopers: HashMap<u64, Looper>,
    /// Pipe buffers and whether their write end is still open.
    pub pipes: HashMap<u64, (std::collections::VecDeque<u8>, bool)>,
    pub next_pipe: u64,
    /// Descriptors in O_NONBLOCK mode.
    pub nonblock: std::collections::HashSet<i32>,
    /// Edge-triggered epoll registrations (EPOLLET): (epoll fd, fd) -> the events already
    /// reported and not re-armed since. A bit is re-armed when the condition goes away or the
    /// guest reads or writes the descriptor (see `rearm`).
    pub edges: HashMap<(i32, i32), u32>,
}

#[derive(Default)]
pub struct Io {
    state: Mutex<IoState>,
    cv: Condvar,
}

impl Io {
    pub fn lock(&self) -> MutexGuard<'_, IoState> {
        self.state.lock().unwrap_or_else(|p| p.into_inner())
    }

    /// Wakes every waiter so it re-checks; call after any change that can make something ready.
    pub fn notify(&self) {
        self.cv.notify_all();
    }

    /// Waits until `ready` holds, `deadline` passes (returns false) or forever without one.
    /// `ready` also reports the nearest timer deadline that could change its answer.
    pub fn wait(&self, deadline: Option<Instant>, mut ready: impl FnMut(&IoState, Instant) -> (bool, Option<Instant>)) -> bool {
        let mut st = self.lock();
        loop {
            let now = Instant::now();
            let (ok, next) = ready(&st, now);
            if ok {
                return true;
            }
            if deadline.is_some_and(|d| now >= d) {
                return false;
            }
            let until = match (deadline, next) {
                (Some(a), Some(b)) => Some(a.min(b)),
                (a, b) => a.or(b),
            };
            st = match until {
                None => self.cv.wait(st).unwrap_or_else(|p| p.into_inner()),
                Some(u) => self.cv.wait_timeout(st, u.saturating_duration_since(now)).unwrap_or_else(|p| p.into_inner()).0,
            };
        }
    }
}

impl IoState {
    /// Readiness of `fd` as epoll events, with the timer deadline that would make it readable.
    /// Descriptors this module does not own (files, pipes, sockets) count as never ready.
    pub fn poll(&self, fd: i32, now: Instant) -> (u32, Option<Instant>) {
        match self.fds.get(&fd) {
            Some(Special::Timer { deadline: Some(d), .. }) => {
                if *d <= now { (EPOLLIN, None) } else { (0, Some(*d)) }
            }
            Some(Special::Timer { deadline: None, .. }) => (0, None),
            Some(Special::Event { count, .. }) => (EPOLLOUT | if *count > 0 { EPOLLIN } else { 0 }, None),
            Some(Special::PipeRead { id }) => match self.pipes.get(id) {
                // A closed write end reads as end-of-file, which is readable (EPOLLHUP too).
                Some((buf, open)) => (if !buf.is_empty() { EPOLLIN } else if !*open { EPOLLIN | 0x10 } else { 0 }, None),
                None => (EPOLLIN | 0x10, None),
            },
            Some(Special::PipeWrite { .. }) => (EPOLLOUT, None),
            Some(Special::Epoll { interest }) => {
                let mut next = None;
                for (&f, &(ev, _)) in interest {
                    if f == fd {
                        continue;
                    }
                    let (r, n) = self.poll(f, now);
                    if r & ev & !self.edges.get(&(fd, f)).copied().unwrap_or(0) != 0 {
                        return (EPOLLIN, None);
                    }
                    next = earliest(next, n);
                }
                (0, next)
            }
            // The network changes a socket's state without telling anyone, so a waiter looks
            // again shortly.
            Some(Special::Socket { s }) => (crate::net::readiness(*s), Some(now + SOCKET_RECHECK)),
            None => (0, None),
        }
    }

    /// Looper fds that are ready now, as (fd, ident, ALOOPER events, callback, data), and the
    /// nearest deadline otherwise.
    pub fn looper_ready(&self, handle: u64, now: Instant) -> (Vec<(i32, i32, u32, u64, u64)>, bool, Option<Instant>) {
        let Some(l) = self.loopers.get(&handle) else { return (Vec::new(), false, None) };
        let mut out = Vec::new();
        let mut next = None;
        for f in &l.fds {
            let (r, n) = self.poll(f.fd, now);
            // ALOOPER_EVENT_INPUT = 1, OUTPUT = 2.
            let ev = (if r & EPOLLIN != 0 { 1 } else { 0 }) | (if r & EPOLLOUT != 0 { 2 } else { 0 });
            if ev & f.events != 0 {
                out.push((f.fd, f.ident, ev & f.events, f.callback, f.data));
            }
            next = earliest(next, n);
        }
        (out, l.woken, next)
    }

    /// Whether the Java main thread's looper has something to do.
    pub fn main_ready(&self, now: Instant) -> (bool, Option<Instant>) {
        let mut next = None;
        for (&h, l) in &self.loopers {
            if !l.java_main {
                continue;
            }
            let (fds, woken, n) = self.looper_ready(h, now);
            if woken || !fds.is_empty() {
                return (true, None);
            }
            next = earliest(next, n);
        }
        (false, next)
    }
}

impl IoState {
    /// The events of an epoll registration that epoll_wait would report now: all of them when
    /// level-triggered, only those not reported since the last re-arm when edge-triggered.
    pub fn epoll_events(&self, epfd: i32, fd: i32, want: u32, now: Instant) -> (u32, Option<Instant>) {
        let (r, next) = self.poll(fd, now);
        let mut got = r & (want | 0x18); // plus EPOLLERR | EPOLLHUP
        if want & EPOLLET != 0 {
            got &= !self.edges.get(&(epfd, fd)).copied().unwrap_or(0);
        }
        (got, next)
    }

    /// Records what epoll_wait reported for an edge-triggered registration, and drops the bits
    /// whose condition has gone (`level`), so they fire again when it comes back.
    pub fn note_edges(&mut self, epfd: i32, fd: i32, level: u32, reported: u32) {
        let e = self.edges.entry((epfd, fd)).or_insert(0);
        *e = (*e & level) | reported;
    }

    /// The guest read (EPOLLIN) or wrote (EPOLLOUT) `fd`: what it consumed may be back, so
    /// edge-triggered registrations report it again if it still holds.
    pub fn rearm(&mut self, fd: i32, events: u32) {
        for ((_, f), e) in self.edges.iter_mut() {
            if *f == fd {
                *e &= !events;
            }
        }
    }
}

pub fn earliest(a: Option<Instant>, b: Option<Instant>) -> Option<Instant> {
    match (a, b) {
        (Some(x), Some(y)) => Some(x.min(y)),
        (x, y) => x.or(y),
    }
}
