//! AF_INET / AF_INET6 sockets (TCP and UDP) on Winsock.
//!
//! A guest socket wraps a host SOCKET that is always non-blocking. A guest socket in
//! blocking mode waits for readiness (WSAPoll in short slices, so signals still interrupt
//! it) outside the kernel lock and retries. Readiness for poll/epoll comes from a
//! zero-timeout WSAPoll, which fits the polling loop of `fd::wait_poll_interruptible`.
//!
//! Linux and Windows lay out sockaddr_in/sockaddr_in6 the same way; only AF_INET6 differs
//! (10 vs 23). Socket options are translated where they matter and otherwise accepted.
//! Other families (AF_NETLINK, AF_PACKET, ...) stay EAFNOSUPPORT; AF_UNIX is elsewhere.
//! The same approach as the old runtime's `crate::net`.

use std::sync::atomic::{AtomicBool, AtomicU64, Ordering};
use std::sync::Arc;
use std::time::{Duration, Instant};

use crate::cpu::Cpu;

use super::fd::{FdEntry, OpenFd, POLLERR, POLLHUP, POLLIN, POLLOUT};
use super::process::GuestThread;
use super::syscall::SyscallOutcome;

#[repr(C)]
struct WsaPollFd {
    fd: usize,
    events: i16,
    revents: i16,
}

#[link(name = "ws2_32")]
extern "system" {
    fn WSAStartup(version: u16, data: *mut u8) -> i32;
    fn WSAGetLastError() -> i32;
    fn socket(af: i32, ty: i32, protocol: i32) -> usize;
    fn closesocket(s: usize) -> i32;
    fn connect(s: usize, name: *const u8, len: i32) -> i32;
    fn bind(s: usize, name: *const u8, len: i32) -> i32;
    fn listen(s: usize, backlog: i32) -> i32;
    fn accept(s: usize, addr: *mut u8, len: *mut i32) -> usize;
    fn send(s: usize, buf: *const u8, len: i32, flags: i32) -> i32;
    fn recv(s: usize, buf: *mut u8, len: i32, flags: i32) -> i32;
    fn sendto(s: usize, buf: *const u8, len: i32, flags: i32, to: *const u8, tolen: i32) -> i32;
    fn recvfrom(s: usize, buf: *mut u8, len: i32, flags: i32, from: *mut u8, fromlen: *mut i32) -> i32;
    fn ioctlsocket(s: usize, cmd: i32, arg: *mut u32) -> i32;
    fn getsockopt(s: usize, level: i32, name: i32, val: *mut u8, len: *mut i32) -> i32;
    fn setsockopt(s: usize, level: i32, name: i32, val: *const u8, len: i32) -> i32;
    fn getsockname(s: usize, name: *mut u8, len: *mut i32) -> i32;
    fn getpeername(s: usize, name: *mut u8, len: *mut i32) -> i32;
    fn shutdown(s: usize, how: i32) -> i32;
    fn WSAPoll(fds: *mut WsaPollFd, n: u32, timeout: i32) -> i32;
}

const INVALID_SOCKET: usize = !0;
const FIONBIO: i32 = 0x8004667Eu32 as i32;
const FIONREAD: i32 = 0x4004667F;
const W_POLLRDNORM: i16 = 0x100;
const W_POLLRDBAND: i16 = 0x200;
const W_POLLWRNORM: i16 = 0x10;
const W_POLLERR: i16 = 0x1;
const W_POLLHUP: i16 = 0x2;
const WSAEWOULDBLOCK: i32 = 10035;
const WSAEINVAL: i32 = 10022;
const WSAEMSGSIZE: i32 = 10040;
const WSAECONNRESET: i32 = 10054;
const WSAESHUTDOWN: i32 = 10058;
const WSAECONNREFUSED: i32 = 10061;
const SOL_SOCKET_W: i32 = 0xffff;
const SO_ERROR_W: i32 = 0x1007;

const O_NONBLOCK: u64 = 0o4000;
const O_CLOEXEC: u64 = 0o2000000;
const MSG_PEEK: u64 = 2;
const MSG_DONTWAIT: u64 = 0x40;
const MSG_WAITALL: u64 = 0x100;
const POLLRDHUP: i16 = 0x2000;
/// Largest single transfer handed to the host (the guest retries for the rest).
const MAX_IO: usize = 4 << 20;

fn init() {
    static ONCE: std::sync::Once = std::sync::Once::new();
    ONCE.call_once(|| unsafe {
        let mut data = [0u8; 512];
        WSAStartup(0x0202, data.as_mut_ptr());
    });
}

/// Linux errno (negative) for a Winsock error.
fn errno(wsa: i32) -> i64 {
    -match wsa {
        10004 => 4,          // EINTR
        10009 | 10038 => 88, // EBADF / ENOTSOCK -> ENOTSOCK
        10013 => 13,         // EACCES
        10014 => 14,         // EFAULT
        10022 => 22,         // EINVAL
        10024 => 24,         // EMFILE
        10035 => 11,         // EWOULDBLOCK -> EAGAIN
        10036 => 115,        // EINPROGRESS
        10037 => 114,        // EALREADY
        10039 => 89,         // EDESTADDRREQ
        10040 => 90,         // EMSGSIZE
        10041 => 91,         // EPROTOTYPE
        10042 => 92,         // ENOPROTOOPT
        10043 => 93,         // EPROTONOSUPPORT
        10044 => 94,         // ESOCKTNOSUPPORT
        10045 => 95,         // EOPNOTSUPP
        10047 => 97,         // EAFNOSUPPORT
        10048 => 98,         // EADDRINUSE
        10049 => 99,         // EADDRNOTAVAIL
        10050 => 100,        // ENETDOWN
        10051 => 101,        // ENETUNREACH
        10052 => 102,        // ENETRESET
        10053 => 103,        // ECONNABORTED
        10054 => 104,        // ECONNRESET
        10055 => 105,        // ENOBUFS
        10056 => 106,        // EISCONN
        10057 => 107,        // ENOTCONN
        10058 => 32,         // ESHUTDOWN -> EPIPE (a write after shutdown on Linux)
        10060 => 110,        // ETIMEDOUT
        10061 => 111,        // ECONNREFUSED
        10064 => 112,        // EHOSTDOWN
        10065 => 113,        // EHOSTUNREACH
        0 => 0,
        _ => 5,              // EIO
    }
}

fn last_error() -> i32 {
    unsafe { WSAGetLastError() }
}

/// One guest AF_INET/AF_INET6 socket. Closed when the last descriptor referring to it goes.
pub struct InetSock {
    s: usize,
    pub nonblock: AtomicBool,
    /// Guest address family (2 or 10).
    family: u16,
    dgram: bool,
    listening: AtomicBool,
    /// shutdown(2) of the reading / writing side.
    rd_shut: AtomicBool,
    wr_shut: AtomicBool,
    /// SO_RCVTIMEO / SO_SNDTIMEO in microseconds, 0 = none. Kept here because the host
    /// socket never blocks.
    rcv_timeo: AtomicU64,
    snd_timeo: AtomicU64,
    /// SO_REUSEADDR of a TCP socket, only remembered (see `call`).
    reuse: AtomicBool,
}

impl Drop for InetSock {
    fn drop(&mut self) {
        unsafe { closesocket(self.s) };
    }
}

impl InetSock {
    fn new(s: usize, nonblock: bool, family: u16, dgram: bool) -> Self {
        let mut one = 1u32;
        unsafe { ioctlsocket(s, FIONBIO, &mut one) };
        InetSock {
            s,
            nonblock: AtomicBool::new(nonblock),
            family,
            dgram,
            listening: AtomicBool::new(false),
            rd_shut: AtomicBool::new(false),
            wr_shut: AtomicBool::new(false),
            rcv_timeo: AtomicU64::new(0),
            snd_timeo: AtomicU64::new(0),
            reuse: AtomicBool::new(false),
        }
    }

    /// The error of a failed host call, with the one Windows quirk that needs the socket: an
    /// ICMP "port unreachable" shows up on UDP sockets as WSAECONNRESET. Linux reports
    /// ECONNREFUSED on a connected socket and nothing otherwise (None: call again).
    fn call_error(&self) -> Option<i32> {
        let e = last_error();
        if !self.dgram || e != WSAECONNRESET {
            return Some(e);
        }
        let mut addr = [0u8; 128];
        let mut len = addr.len() as i32;
        let connected = unsafe { getpeername(self.s, addr.as_mut_ptr(), &mut len) } == 0;
        connected.then_some(WSAECONNREFUSED)
    }

    /// Linux poll bits that hold now (of `events`, plus POLLERR/POLLHUP).
    pub fn poll(&self, events: i16) -> i16 {
        let mut r = 0i16;
        if self.rd_shut.load(Ordering::Relaxed) {
            r |= POLLIN | POLLRDHUP;
        }
        let mut p = WsaPollFd { fd: self.s, events: W_POLLRDNORM | W_POLLWRNORM, revents: 0 };
        if unsafe { WSAPoll(&mut p, 1, 0) } <= 0 {
            return r & events;
        }
        if p.revents & (W_POLLRDNORM | W_POLLRDBAND) != 0 {
            r |= POLLIN;
        }
        if p.revents & W_POLLWRNORM != 0 {
            r |= POLLOUT;
        }
        if p.revents & W_POLLERR != 0 {
            r |= POLLERR | POLLIN | POLLOUT;
        }
        if p.revents & W_POLLHUP != 0 {
            // Windows says so once the peer has finished sending. On Linux that alone is
            // end of file; POLLHUP means both directions are closed.
            r |= POLLIN | POLLRDHUP;
            if p.revents & W_POLLERR != 0 || self.wr_shut.load(Ordering::Relaxed) {
                r |= POLLHUP;
            }
        }
        r & (events | POLLERR | POLLHUP)
    }

    /// When a wait for `events` that starts now ends (SO_RCVTIMEO / SO_SNDTIMEO).
    fn deadline(&self, events: i16) -> Option<Instant> {
        let t = if events & POLLIN != 0 { &self.rcv_timeo } else { &self.snd_timeo };
        match t.load(Ordering::Relaxed) {
            0 => None,
            us => Instant::now().checked_add(Duration::from_micros(us)),
        }
    }

    /// Waits until one of `events` (or an error/hangup) holds; EINTR when a signal arrives,
    /// EAGAIN at the deadline.
    fn wait(&self, events: i16, deadline: Option<Instant>, should_wake: &dyn Fn() -> bool) -> Result<(), i64> {
        loop {
            if self.poll(events) != 0 {
                return Ok(());
            }
            if should_wake() {
                return Err(-4);
            }
            let mut p = WsaPollFd { fd: self.s, events: 0, revents: 0 };
            if events & POLLIN != 0 {
                p.events |= W_POLLRDNORM;
            }
            if events & POLLOUT != 0 {
                p.events |= W_POLLWRNORM;
            }
            let slice = match deadline.map(|d| d.saturating_duration_since(Instant::now())) {
                Some(left) if left.is_zero() => return Err(-11),
                Some(left) => (left.as_millis() as i32 + 1).min(20),
                None => 20,
            };
            unsafe { WSAPoll(&mut p, 1, slice) };
        }
    }

    /// Runs a host call until it stops saying "would block" (once when non-blocking).
    fn retry<T>(
        &self,
        nonblock: bool,
        events: i16,
        should_wake: &dyn Fn() -> bool,
        mut op: impl FnMut() -> Result<T, i32>,
    ) -> Result<T, i64> {
        let nonblock = nonblock || self.nonblock.load(Ordering::Relaxed);
        let deadline = self.deadline(events);
        loop {
            match op() {
                Ok(v) => return Ok(v),
                // accept on a listener that was shut down.
                Err(WSAEWOULDBLOCK) if events & POLLIN != 0 && self.rd_shut.load(Ordering::Relaxed) => return Err(-22),
                Err(WSAEWOULDBLOCK) if !nonblock => self.wait(events, deadline, should_wake)?,
                Err(e) => return Err(errno(e)),
            }
        }
    }

    /// recv/recvfrom into `buf`; the sender's host address comes back when `want_from`.
    fn recv_from(
        &self,
        buf: &mut [u8],
        flags: i32,
        nonblock: bool,
        want_from: bool,
        should_wake: &dyn Fn() -> bool,
    ) -> Result<(usize, Vec<u8>), i64> {
        let mut addr = [0u8; 128];
        let mut alen = 0i32;
        let n = self.retry(nonblock, POLLIN, should_wake, || loop {
            alen = addr.len() as i32;
            let n = unsafe {
                if want_from {
                    recvfrom(self.s, buf.as_mut_ptr(), buf.len() as i32, flags, addr.as_mut_ptr(), &mut alen)
                } else {
                    recv(self.s, buf.as_mut_ptr(), buf.len() as i32, flags)
                }
            };
            if n >= 0 {
                return Ok(n as usize);
            }
            match self.call_error() {
                // A datagram bigger than the buffer: Linux truncates silently.
                Some(WSAEMSGSIZE) => return Ok(buf.len()),
                Some(WSAESHUTDOWN) => return Ok(0), // end of file after SHUT_RD
                Some(e) => return Err(e),
                None => {}
            }
        })?;
        // A TCP socket names no sender.
        let from = if want_from && self.dgram && alen > 0 { guest_addr(&addr[..alen as usize]) } else { Vec::new() };
        Ok((n, from))
    }

    /// recv for MSG_WAITALL: goes on until `buf` is full, or as far as it gets.
    fn recv_all(&self, buf: &mut [u8], flags: i32, should_wake: &dyn Fn() -> bool) -> Result<usize, i64> {
        let mut got = 0;
        while got < buf.len() {
            match self.recv_from(&mut buf[got..], flags, false, false, should_wake) {
                Ok((0, _)) => break,
                Ok((n, _)) => got += n,
                Err(e) if got == 0 => return Err(e),
                Err(_) => break,
            }
        }
        Ok(got)
    }

    /// recvfrom/recvmsg with the guest's flags.
    fn recv_guest(
        &self,
        buf: &mut [u8],
        flags: u64,
        want_from: bool,
        should_wake: &dyn Fn() -> bool,
    ) -> Result<(usize, Vec<u8>), i64> {
        if flags & MSG_WAITALL != 0
            && flags & (MSG_DONTWAIT | MSG_PEEK) == 0
            && !self.dgram
            && !self.nonblock.load(Ordering::Relaxed)
        {
            return self.recv_all(buf, host_flags(flags), should_wake).map(|n| (n, Vec::new()));
        }
        self.recv_from(buf, host_flags(flags), flags & MSG_DONTWAIT != 0, want_from, should_wake)
    }

    fn send_to(
        &self,
        data: &[u8],
        flags: i32,
        to: Option<&[u8]>,
        nonblock: bool,
        should_wake: &dyn Fn() -> bool,
    ) -> Result<usize, i64> {
        self.retry(nonblock, POLLOUT, should_wake, || loop {
            let n = unsafe {
                match to {
                    Some(a) => sendto(self.s, data.as_ptr(), data.len() as i32, flags, a.as_ptr(), a.len() as i32),
                    None => send(self.s, data.as_ptr(), data.len() as i32, flags),
                }
            };
            if n >= 0 {
                return Ok(n as usize);
            }
            if let Some(e) = self.call_error() {
                return Err(e);
            }
        })
    }

    /// Plain read(2) for the generic fd paths.
    pub fn read(&self, buf: &mut [u8], should_wake: &dyn Fn() -> bool) -> Result<usize, i64> {
        let len = buf.len().min(MAX_IO);
        self.recv_from(&mut buf[..len], 0, false, false, should_wake).map(|(n, _)| n)
    }

    /// Plain write(2) for the generic fd paths.
    pub fn write(&self, data: &[u8], should_wake: &dyn Fn() -> bool) -> Result<usize, i64> {
        self.send_to(&data[..data.len().min(MAX_IO)], 0, None, false, should_wake)
    }
}

/// A guest sockaddr as host bytes (only the AF_INET6 number differs).
fn host_addr(t: &GuestThread, addr: u64, len: u64) -> Result<Vec<u8>, i64> {
    if addr == 0 || len < 2 || len > 128 {
        return Err(-22);
    }
    let mut b = t.cpu.read_vec(addr, len as usize).map_err(|_| -14i64)?;
    match u16::from_le_bytes([b[0], b[1]]) {
        2 => b.truncate(16),
        10 => {
            b[0..2].copy_from_slice(&23u16.to_le_bytes());
            b.truncate(28);
        }
        // AF_UNSPEC on connect dissolves a UDP association; Windows wants a zero address.
        0 => {}
        _ => return Err(-97), // EAFNOSUPPORT
    }
    Ok(b)
}

/// A host sockaddr as guest bytes.
fn guest_addr(host: &[u8]) -> Vec<u8> {
    let mut b = host.to_vec();
    if b.len() >= 2 && u16::from_le_bytes([b[0], b[1]]) == 23 {
        b[0..2].copy_from_slice(&10u16.to_le_bytes());
    }
    b
}

/// Writes a guest sockaddr to (addr, *lenp) the way Linux does: truncated to the buffer,
/// the full length stored back.
fn put_addr(t: &mut GuestThread, sa: &[u8], addr: u64, lenp: u64) -> Result<(), i64> {
    if addr == 0 || lenp == 0 {
        return Ok(());
    }
    let room = t.cpu.read_u32(lenp).map_err(|_| -14i64)? as usize;
    t.cpu.write(addr, &sa[..sa.len().min(room)]).map_err(|_| -14i64)?;
    t.cpu.write_u32(lenp, sa.len() as u32).map_err(|_| -14i64)
}

/// Linux (level, option) -> Windows, or None to accept and ignore it.
fn sockopt(level: u64, opt: u64) -> Option<(i32, i32)> {
    Some(match (level, opt) {
        (1, 2) => (0xffff, 4),      // SO_REUSEADDR
        (1, 3) => (0xffff, 0x1008), // SO_TYPE (same values)
        (1, 4) => (0xffff, 0x1007), // SO_ERROR
        (1, 6) => (0xffff, 0x20),   // SO_BROADCAST
        (1, 7) => (0xffff, 0x1001), // SO_SNDBUF
        (1, 8) => (0xffff, 0x1002), // SO_RCVBUF
        (1, 9) => (0xffff, 8),      // SO_KEEPALIVE
        (1, 13) => (0xffff, 0x80),  // SO_LINGER (two ints on Linux, two u16 on Windows)
        (6, 1) => (6, 1),           // TCP_NODELAY
        (6, 4) => (6, 3),           // TCP_KEEPIDLE -> TCP_KEEPALIVE (seconds)
        (6, 5) => (6, 17),          // TCP_KEEPINTVL
        (6, 6) => (6, 16),          // TCP_KEEPCNT
        (0, 2) => (0, 4),           // IP_TTL
        (0, 1) => (0, 3),           // IP_TOS
        (41, 26) => (41, 27),       // IPV6_V6ONLY
        (41, 16) => (41, 4),        // IPV6_UNICAST_HOPS
        _ => return None,
    })
}

/// Send/recv flags the host understands: MSG_OOB and MSG_PEEK carry over. MSG_DONTWAIT is
/// handled here, MSG_NOSIGNAL is how Windows behaves anyway.
fn host_flags(f: u64) -> i32 {
    (f & 3) as i32
}

fn inet_of(e: &FdEntry) -> Option<Arc<InetSock>> {
    match &*e.fd.lock().unwrap() {
        OpenFd::Inet(s) => Some(s.clone()),
        _ => None,
    }
}

/// Reads a guest iovec array as (base, len) pairs.
fn iovecs(t: &GuestThread, iov: u64, n: u64) -> Result<Vec<(u64, usize)>, i64> {
    let mut v = Vec::new();
    for i in 0..n.min(1024) {
        let base = t.cpu.read_u64(iov + i * 16).map_err(|_| -14i64)?;
        let len = t.cpu.read_u64(iov + i * 16 + 8).map_err(|_| -14i64)? as usize;
        v.push((base, len));
    }
    Ok(v)
}

fn gather(t: &GuestThread, segs: &[(u64, usize)]) -> Result<Vec<u8>, i64> {
    let mut out = Vec::new();
    for &(base, len) in segs {
        if len == 0 {
            continue;
        }
        let take = len.min(MAX_IO.saturating_sub(out.len()));
        if take == 0 {
            break;
        }
        out.extend_from_slice(&t.cpu.read_vec(base, take).map_err(|_| -14i64)?);
    }
    Ok(out)
}

fn scatter(t: &mut GuestThread, segs: &[(u64, usize)], data: &[u8]) -> Result<(), i64> {
    let mut off = 0usize;
    for &(base, len) in segs {
        if off >= data.len() {
            break;
        }
        let k = len.min(data.len() - off);
        t.cpu.write(base, &data[off..off + k]).map_err(|_| -14i64)?;
        off += k;
    }
    Ok(())
}

/// socket(2) for AF_INET/AF_INET6; None for any other family (handled elsewhere).
pub fn create(t: &mut GuestThread, domain: u64, ty: u64, protocol: u64) -> Option<SyscallOutcome> {
    let af = match domain {
        2 => 2,
        10 => 23,
        _ => return None,
    };
    init();
    let base = (ty & 0xf) as i32;
    if !matches!(base, 1 | 2) {
        return Some(SyscallOutcome::Continue(-94)); // ESOCKTNOSUPPORT (raw sockets etc.)
    }
    let s = unsafe { socket(af, base, protocol as i32) };
    if s == INVALID_SOCKET {
        return Some(SyscallOutcome::Continue(errno(last_error())));
    }
    if af == 23 {
        // Linux sockets are dual-stack unless asked otherwise; Windows' are not.
        let zero = 0i32;
        unsafe { setsockopt(s, 41, 27, (&zero as *const i32).cast(), 4) };
    }
    let sock = InetSock::new(s, ty & O_NONBLOCK != 0, domain as u16, base == 2);
    let fd = t
        .proc
        .fds
        .lock()
        .unwrap()
        .alloc(0, FdEntry::new(OpenFd::Inet(Arc::new(sock)), ty & O_CLOEXEC != 0));
    t.proc.refresh_proc_snapshots();
    Some(SyscallOutcome::Continue(fd as i64))
}

/// Socket calls (and read/write/readv/writev/ioctl) on an AF_INET/AF_INET6 descriptor.
/// None when `fd` is something else, so the caller's own handling applies.
pub fn syscall(t: &mut GuestThread, nr: u64, a: [u64; 6]) -> Option<SyscallOutcome> {
    if !matches!(nr, 29 | 63..=66 | 200..=212 | 242 | 269) {
        return None;
    }
    let e = t.proc.fds.lock().unwrap().get(a[0] as i32).cloned()?;
    let sock = inet_of(&e)?;
    let r = match call(t, nr, a, &e, &sock) {
        Ok(v) => v,
        Err(err) => err,
    };
    Some(SyscallOutcome::Continue(r))
}

fn call(t: &mut GuestThread, nr: u64, a: [u64; 6], e: &FdEntry, sock: &Arc<InetSock>) -> Result<i64, i64> {
    let s = sock.s;
    let check = t.make_interrupt_check();
    match nr {
        // read(fd, buf, len) / recvfrom(fd, buf, len, flags, addr, lenp)
        63 | 207 => {
            let flags = if nr == 207 { a[3] } else { 0 };
            let want_from = nr == 207 && a[4] != 0;
            let mut buf = vec![0u8; (a[2] as usize).min(MAX_IO)];
            let sk = sock.clone();
            let (n, from) = t.unlocked(|| sk.recv_guest(&mut buf, flags, want_from, &check))?;
            t.cpu.write(a[1], &buf[..n]).map_err(|_| -14i64)?;
            if want_from {
                put_addr(t, &from, a[4], a[5])?;
            }
            Ok(n as i64)
        }
        // write(fd, buf, len) / sendto(fd, buf, len, flags, addr, alen)
        64 | 206 => {
            let data = t.cpu.read_vec(a[1], (a[2] as usize).min(MAX_IO)).map_err(|_| -14i64)?;
            let (flags, dontwait) = if nr == 206 { (host_flags(a[3]), a[3] & MSG_DONTWAIT != 0) } else { (0, false) };
            let to = if nr == 206 && a[4] != 0 { Some(host_addr(t, a[4], a[5])?) } else { None };
            let sk = sock.clone();
            let n = t.unlocked(|| sk.send_to(&data, flags, to.as_deref(), dontwait, &check))?;
            Ok(n as i64)
        }
        // readv(fd, iov, n)
        65 => {
            let segs = iovecs(t, a[1], a[2])?;
            let total = segs.iter().map(|s| s.1).sum::<usize>().min(MAX_IO);
            let mut buf = vec![0u8; total];
            let sk = sock.clone();
            let (n, _) = t.unlocked(|| sk.recv_from(&mut buf, 0, false, false, &check))?;
            scatter(t, &segs, &buf[..n])?;
            Ok(n as i64)
        }
        // writev(fd, iov, n)
        66 => {
            let segs = iovecs(t, a[1], a[2])?;
            let data = gather(t, &segs)?;
            let sk = sock.clone();
            Ok(t.unlocked(|| sk.send_to(&data, 0, None, false, &check))? as i64)
        }
        // sendmsg(fd, msghdr, flags): control data is ignored
        211 => {
            let m = a[1];
            let name = t.cpu.read_u64(m).map_err(|_| -14i64)?;
            let namelen = t.cpu.read_u32(m + 8).map_err(|_| -14i64)? as u64;
            let segs = iovecs(
                t,
                t.cpu.read_u64(m + 16).map_err(|_| -14i64)?,
                t.cpu.read_u64(m + 24).map_err(|_| -14i64)?,
            )?;
            let data = gather(t, &segs)?;
            let to = if name != 0 { Some(host_addr(t, name, namelen)?) } else { None };
            let (flags, dontwait) = (host_flags(a[2]), a[2] & MSG_DONTWAIT != 0);
            let sk = sock.clone();
            Ok(t.unlocked(|| sk.send_to(&data, flags, to.as_deref(), dontwait, &check))? as i64)
        }
        // sendmmsg(fd, msgvec, vlen, flags): glibc's resolver sends its A and AAAA queries
        // together this way.
        269 => {
            let (vec, vlen) = (a[1], a[2].min(1024));
            let mut sent = 0u64;
            for i in 0..vlen {
                let m = vec + i * 64; // struct mmsghdr { msghdr (56), u32 msg_len } padded to 64
                let name = t.cpu.read_u64(m).map_err(|_| -14i64)?;
                let namelen = t.cpu.read_u32(m + 8).map_err(|_| -14i64)? as u64;
                let segs = iovecs(
                    t,
                    t.cpu.read_u64(m + 16).map_err(|_| -14i64)?,
                    t.cpu.read_u64(m + 24).map_err(|_| -14i64)?,
                )?;
                let data = gather(t, &segs)?;
                let to = if name != 0 { Some(host_addr(t, name, namelen)?) } else { None };
                let (flags, dontwait) = (host_flags(a[3]), a[3] & MSG_DONTWAIT != 0 || sent > 0);
                let sk = sock.clone();
                let check = t.make_interrupt_check();
                match t.unlocked(|| sk.send_to(&data, flags, to.as_deref(), dontwait, &check)) {
                    Ok(n) => {
                        t.cpu.write_u32(m + 56, n as u32).map_err(|_| -14i64)?;
                        sent += 1;
                    }
                    Err(err) => return if sent > 0 { Ok(sent as i64) } else { Err(err) },
                }
            }
            Ok(sent as i64)
        }
        // recvmsg(fd, msghdr, flags): no control data
        212 => {
            let m = a[1];
            let name = t.cpu.read_u64(m).map_err(|_| -14i64)?;
            let segs = iovecs(
                t,
                t.cpu.read_u64(m + 16).map_err(|_| -14i64)?,
                t.cpu.read_u64(m + 24).map_err(|_| -14i64)?,
            )?;
            let total = segs.iter().map(|s| s.1).sum::<usize>().min(MAX_IO);
            let mut buf = vec![0u8; total];
            let sk = sock.clone();
            let (n, from) = t.unlocked(|| sk.recv_guest(&mut buf, a[2], name != 0, &check))?;
            scatter(t, &segs, &buf[..n])?;
            if name != 0 {
                put_addr(t, &from, name, m + 8)?;
            }
            t.cpu.write_u64(m + 40, 0).map_err(|_| -14i64)?; // msg_controllen
            t.cpu.write_u32(m + 48, 0).map_err(|_| -14i64)?; // msg_flags
            Ok(n as i64)
        }
        // bind(fd, addr, len)
        200 => {
            let addr = host_addr(t, a[1], a[2])?;
            if unsafe { bind(s, addr.as_ptr(), addr.len() as i32) } != 0 {
                return Err(errno(last_error()));
            }
            Ok(0)
        }
        // listen(fd, backlog)
        201 => {
            if unsafe { listen(s, a[1] as i32) } != 0 {
                return Err(errno(last_error()));
            }
            sock.listening.store(true, Ordering::Relaxed);
            Ok(0)
        }
        // accept(fd, addr, lenp) / accept4(fd, addr, lenp, flags)
        202 | 242 => {
            let flags = if nr == 242 { a[3] } else { 0 };
            let sk = sock.clone();
            let (c, peer) = t.unlocked(|| {
                let mut addr = [0u8; 128];
                let mut alen = 0i32;
                let c = sk.retry(false, POLLIN, &check, || {
                    alen = addr.len() as i32;
                    let c = unsafe { accept(sk.s, addr.as_mut_ptr(), &mut alen) };
                    if c == INVALID_SOCKET { Err(last_error()) } else { Ok(c) }
                })?;
                Ok::<_, i64>((c, guest_addr(&addr[..alen.max(0) as usize])))
            })?;
            let child = InetSock::new(c, flags & O_NONBLOCK != 0, sock.family, false);
            put_addr(t, &peer, a[1], a[2])?;
            let nfd = t
                .proc
                .fds
                .lock()
                .unwrap()
                .alloc(0, FdEntry::new(OpenFd::Inet(Arc::new(child)), flags & O_CLOEXEC != 0));
            t.proc.refresh_proc_snapshots();
            Ok(nfd as i64)
        }
        // connect(fd, addr, len)
        203 => {
            let addr = host_addr(t, a[1], a[2])?;
            if u16::from_le_bytes([addr[0], addr[1]]) == 0 {
                return Ok(0); // AF_UNSPEC: nothing to dissolve on a fresh socket
            }
            if unsafe { connect(s, addr.as_ptr(), addr.len() as i32) } == 0 {
                return Ok(0);
            }
            let err = last_error();
            if err != WSAEWOULDBLOCK {
                return Err(errno(err));
            }
            if sock.nonblock.load(Ordering::Relaxed) {
                return Err(-115); // EINPROGRESS
            }
            let sk = sock.clone();
            let deadline = sk.deadline(POLLOUT);
            t.unlocked(|| sk.wait(POLLOUT, deadline, &check)).map_err(|e| if e == -11 { -115 } else { e })?;
            let mut so_err = 0i32;
            let mut len = 4i32;
            unsafe { getsockopt(s, SOL_SOCKET_W, SO_ERROR_W, (&mut so_err as *mut i32).cast(), &mut len) };
            if so_err != 0 { Err(errno(so_err)) } else { Ok(0) }
        }
        // getsockname / getpeername (fd, addr, lenp)
        204 | 205 => {
            let mut addr = [0u8; 128];
            let mut alen = addr.len() as i32;
            let r = unsafe {
                if nr == 204 {
                    getsockname(s, addr.as_mut_ptr(), &mut alen)
                } else {
                    getpeername(s, addr.as_mut_ptr(), &mut alen)
                }
            };
            if r != 0 {
                let err = last_error();
                if nr == 204 && err == WSAEINVAL {
                    // Not bound yet: Linux names the wildcard address, port 0.
                    let mut any = vec![0u8; if sock.family == 10 { 28 } else { 16 }];
                    any[0..2].copy_from_slice(&sock.family.to_le_bytes());
                    put_addr(t, &any, a[1], a[2])?;
                    return Ok(0);
                }
                return Err(errno(err));
            }
            put_addr(t, &guest_addr(&addr[..alen.max(0) as usize]), a[1], a[2])?;
            Ok(0)
        }
        // setsockopt(fd, level, opt, val, len)
        208 => {
            if a[1] == 1 && matches!(a[2], 20 | 21) {
                // SO_RCVTIMEO / SO_SNDTIMEO: struct timeval
                let sec = t.cpu.read_u64(a[3]).map_err(|_| -14i64)?;
                let usec = t.cpu.read_u64(a[3] + 8).map_err(|_| -14i64)?;
                if usec >= 1_000_000 {
                    return Err(-33); // EDOM
                }
                let us = if (sec as i64) < 0 { 0 } else { sec.saturating_mul(1_000_000).saturating_add(usec) };
                let slot = if a[2] == 20 { &sock.rcv_timeo } else { &sock.snd_timeo };
                slot.store(us, Ordering::Relaxed);
                return Ok(0);
            }
            if (a[1], a[2]) == (1, 2) && !sock.dgram {
                // SO_REUSEADDR on TCP: rebinding a port in TIME_WAIT, its purpose on Linux, is
                // allowed on Windows anyway. The Windows option would let two programs listen
                // on one port instead.
                let on = t.cpu.read_u32(a[3]).map_err(|_| -14i64)? != 0;
                sock.reuse.store(on, Ordering::Relaxed);
                return Ok(0);
            }
            let Some((level, opt)) = sockopt(a[1], a[2]) else { return Ok(0) };
            let mut v = t.cpu.read_vec(a[3], (a[4] as usize).min(64)).map_err(|_| -14i64)?;
            if (level, opt) == (0xffff, 0x80) && v.len() >= 8 {
                let on = i32::from_le_bytes(v[0..4].try_into().unwrap());
                let secs = i32::from_le_bytes(v[4..8].try_into().unwrap());
                v = [(on as u16).to_le_bytes(), (secs as u16).to_le_bytes()].concat();
            }
            // Options Windows refuses are not worth failing a connection over.
            unsafe { setsockopt(s, level, opt, v.as_ptr(), v.len() as i32) };
            Ok(0)
        }
        // getsockopt(fd, level, opt, val, lenp)
        209 => {
            let room = t.cpu.read_u32(a[4]).map_err(|_| -14i64)? as usize;
            let mut v = [0u8; 64];
            let mut len = v.len() as i32;
            let own = match (a[1], a[2]) {
                (1, 2) if !sock.dgram => Some(sock.reuse.load(Ordering::Relaxed) as u64),
                (1, 30) => Some(sock.listening.load(Ordering::Relaxed) as u64), // SO_ACCEPTCONN
                (1, 38) => Some(if sock.dgram { 17 } else { 6 }),               // SO_PROTOCOL
                (1, 39) => Some(sock.family as u64),                            // SO_DOMAIN
                _ => None,
            };
            if let Some(n) = own {
                v[0..4].copy_from_slice(&(n as u32).to_le_bytes());
                len = 4;
            } else if a[1] == 1 && matches!(a[2], 20 | 21) {
                let slot = if a[2] == 20 { &sock.rcv_timeo } else { &sock.snd_timeo };
                let us = slot.load(Ordering::Relaxed);
                v[0..8].copy_from_slice(&(us / 1_000_000).to_le_bytes());
                v[8..16].copy_from_slice(&(us % 1_000_000).to_le_bytes());
                len = 16;
            } else if let Some((level, opt)) = sockopt(a[1], a[2]) {
                if unsafe { getsockopt(s, level, opt, v.as_mut_ptr(), &mut len) } != 0 {
                    return Err(errno(last_error()));
                }
                len = len.max(4); // some come back as one byte, on Linux all are ints
                if (level, opt) == (0xffff, SO_ERROR_W) {
                    let err = -errno(i32::from_le_bytes(v[0..4].try_into().unwrap())) as i32;
                    v[0..4].copy_from_slice(&err.to_le_bytes());
                }
                if (level, opt) == (0xffff, 0x80) {
                    let on = u16::from_le_bytes([v[0], v[1]]) as i32;
                    let secs = u16::from_le_bytes([v[2], v[3]]) as i32;
                    v[0..4].copy_from_slice(&on.to_le_bytes());
                    v[4..8].copy_from_slice(&secs.to_le_bytes());
                    len = 8;
                }
            } else {
                len = 4; // unknown options read as 0
            }
            let n = (len.max(0) as usize).min(room);
            t.cpu.write(a[3], &v[..n]).map_err(|_| -14i64)?;
            t.cpu.write_u32(a[4], n as u32).map_err(|_| -14i64)?;
            Ok(0)
        }
        // shutdown(fd, how): same values
        210 => {
            let how = a[1];
            if how > 2 {
                return Err(-22);
            }
            // On a listener shutdown wakes accept; Windows only knows it for connections.
            if unsafe { shutdown(s, how as i32) } != 0 && !sock.listening.load(Ordering::Relaxed) {
                return Err(errno(last_error()));
            }
            if how != 1 {
                sock.rd_shut.store(true, Ordering::Relaxed);
            }
            if how != 0 {
                sock.wr_shut.store(true, Ordering::Relaxed);
            }
            Ok(0)
        }
        // ioctl
        29 => match a[1] as u32 {
            0x541B => {
                // FIONREAD
                let mut n = 0u32;
                if unsafe { ioctlsocket(s, FIONREAD, &mut n) } != 0 {
                    return Err(errno(last_error()));
                }
                t.cpu.write_u32(a[2], n).map_err(|_| -14i64)?;
                Ok(0)
            }
            0x5421 => {
                // FIONBIO
                let on = t.cpu.read_u32(a[2]).map_err(|_| -14i64)? != 0;
                sock.nonblock.store(on, Ordering::Relaxed);
                Ok(0)
            }
            _ => Err(-25), // ENOTTY
        },
        _ => {
            let _ = e;
            Err(-38)
        }
    }
}

/// O_NONBLOCK as F_GETFL reports it.
pub fn getfl(sock: &InetSock) -> u64 {
    0o2 | if sock.nonblock.load(Ordering::Relaxed) { O_NONBLOCK } else { 0 }
}
