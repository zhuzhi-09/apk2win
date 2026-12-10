//! Guest sockets on Winsock, and DNS through Windows' resolver.
//!
//! A guest socket is a descriptor in `io` (`Special::Socket`) wrapping a host SOCKET that is
//! always in non-blocking mode. A guest socket in blocking mode waits for readiness without the
//! guest lock and retries, the way pipes do. Readiness comes from WSAPoll; nothing tells the
//! runtime when the network changes a socket, so waiters re-check every few milliseconds
//! (`io::SOCKET_RECHECK`). Dart registers its sockets edge-triggered; `io` emulates that.
//!
//! Linux and Windows lay out sockaddr_in/sockaddr_in6 the same way; only AF_INET6 differs
//! (10 vs 23). Socket options are translated where they matter and otherwise accepted and ignored.
//!
//! DNS: bionic's getaddrinfo asks netd over /dev/socket/dnsproxyd, which does not exist here, so
//! getaddrinfo/freeaddrinfo are host functions that take the place of libc's.

use crate::cpu::{Cpu, Result};
use crate::io::{Special, EPOLLIN, EPOLLOUT};
use crate::runtime::Runtime;

#[repr(C)]
struct WsaPollFd {
    fd: usize,
    events: i16,
    revents: i16,
}

#[repr(C)]
struct AddrInfoA {
    flags: i32,
    family: i32,
    socktype: i32,
    protocol: i32,
    addrlen: usize,
    canonname: *mut u8,
    addr: *mut u8,
    next: *mut AddrInfoA,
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
    fn getaddrinfo(node: *const u8, service: *const u8, hints: *const AddrInfoA, res: *mut *mut AddrInfoA) -> i32;
    fn freeaddrinfo(ai: *mut AddrInfoA);
}

const INVALID_SOCKET: usize = !0;
const FIONBIO: i32 = 0x8004667Eu32 as i32;
const FIONREAD: i32 = 0x4004667F;
const POLLRDNORM: i16 = 0x100;
const POLLRDBAND: i16 = 0x200;
const POLLWRNORM: i16 = 0x10;
const POLLERR: i16 = 0x1;
const POLLHUP: i16 = 0x2;
const EPOLLERR: u32 = 0x8;
const EPOLLHUP: u32 = 0x10;
const EPOLLRDHUP: u32 = 0x2000;
const WSAEWOULDBLOCK: i32 = 10035;

fn init() {
    static ONCE: std::sync::Once = std::sync::Once::new();
    ONCE.call_once(|| unsafe {
        let mut data = [0u8; 512];
        WSAStartup(0x0202, data.as_mut_ptr());
    });
}

/// Linux errno for a Winsock error.
fn errno(wsa: i32) -> u64 {
    match wsa {
        10004 => 4,             // EINTR
        10009 | 10038 => 88,    // EBADF / ENOTSOCK -> ENOTSOCK
        10013 => 13,            // EACCES
        10014 => 14,            // EFAULT
        10022 => 22,            // EINVAL
        10024 => 24,            // EMFILE
        10035 => 11,            // EWOULDBLOCK -> EAGAIN
        10036 => 115,           // EINPROGRESS
        10037 => 114,           // EALREADY
        10039 => 89,            // EDESTADDRREQ
        10040 => 90,            // EMSGSIZE
        10041 => 91,            // EPROTOTYPE
        10042 => 92,            // ENOPROTOOPT
        10043 => 93,            // EPROTONOSUPPORT
        10044 => 94,            // ESOCKTNOSUPPORT
        10045 => 95,            // EOPNOTSUPP
        10047 => 97,            // EAFNOSUPPORT
        10048 => 98,            // EADDRINUSE
        10049 => 99,            // EADDRNOTAVAIL
        10050 => 100,           // ENETDOWN
        10051 => 101,           // ENETUNREACH
        10052 => 102,           // ENETRESET
        10053 => 103,           // ECONNABORTED
        10054 => 104,           // ECONNRESET
        10055 => 105,           // ENOBUFS
        10056 => 106,           // EISCONN
        10057 => 107,           // ENOTCONN
        10058 => 32,            // ESHUTDOWN -> EPIPE (what a write after shutdown gets on Linux)
        10060 => 110,           // ETIMEDOUT
        10061 => 111,           // ECONNREFUSED
        10064 => 112,           // EHOSTDOWN
        10065 => 113,           // EHOSTUNREACH
        0 => 0,
        _ => 5,                 // EIO
    }
}

fn last_errno() -> u64 {
    errno(unsafe { WSAGetLastError() })
}

/// Epoll events that hold for a host socket now.
pub fn readiness(s: usize) -> u32 {
    let mut p = WsaPollFd { fd: s, events: POLLRDNORM | POLLWRNORM, revents: 0 };
    if unsafe { WSAPoll(&mut p, 1, 0) } <= 0 {
        return 0;
    }
    let mut r = 0;
    if p.revents & (POLLRDNORM | POLLRDBAND) != 0 { r |= EPOLLIN; }
    if p.revents & POLLWRNORM != 0 { r |= EPOLLOUT; }
    if p.revents & POLLERR != 0 { r |= EPOLLERR; }
    if p.revents & POLLHUP != 0 { r |= EPOLLHUP | EPOLLIN | EPOLLRDHUP; }
    r
}

/// A guest sockaddr as host bytes (only the family number differs).
fn host_addr(cpu: &dyn Cpu, addr: u64, len: u64) -> std::result::Result<Vec<u8>, u64> {
    if addr == 0 || len < 2 || len > 128 {
        return Err(22);
    }
    let mut b = cpu.read_vec(addr, len as usize).map_err(|_| 14u64)?;
    match u16::from_le_bytes([b[0], b[1]]) {
        2 => {}
        10 => b[0..2].copy_from_slice(&23u16.to_le_bytes()),
        _ => return Err(97), // EAFNOSUPPORT (AF_UNIX and the rest)
    }
    Ok(b)
}

/// Writes a host sockaddr to guest (addr, *lenp) the way the kernel does: truncated to the
/// buffer, with the full length stored back.
fn put_addr(cpu: &mut dyn Cpu, host: &[u8], addr: u64, lenp: u64) -> Result<()> {
    if addr == 0 || lenp == 0 {
        return Ok(());
    }
    let mut b = host.to_vec();
    if b.len() >= 2 && u16::from_le_bytes([b[0], b[1]]) == 23 {
        b[0..2].copy_from_slice(&10u16.to_le_bytes());
    }
    let room = cpu.read_u32(lenp)? as usize;
    cpu.write(addr, &b[..b.len().min(room)])?;
    cpu.write_u32(lenp, b.len() as u32)
}

/// Linux (level, option) -> Windows, or None to accept and ignore it.
fn sockopt(level: u64, opt: u64) -> Option<(i32, i32)> {
    Some(match (level, opt) {
        (1, 2) => (0xffff, 4),       // SO_REUSEADDR
        (1, 3) => (0xffff, 0x1008),  // SO_TYPE
        (1, 4) => (0xffff, 0x1007),  // SO_ERROR
        (1, 6) => (0xffff, 0x20),    // SO_BROADCAST
        (1, 7) => (0xffff, 0x1001),  // SO_SNDBUF
        (1, 8) => (0xffff, 0x1002),  // SO_RCVBUF
        (1, 9) => (0xffff, 8),       // SO_KEEPALIVE
        (1, 13) => (0xffff, 0x80),   // SO_LINGER (same struct of two ints... u16 on Windows, see below)
        (6, 1) => (6, 1),            // TCP_NODELAY
        (6, 4) => (6, 3),            // TCP_KEEPIDLE -> TCP_KEEPALIVE (seconds)
        (6, 5) => (6, 17),           // TCP_KEEPINTVL
        (6, 6) => (6, 16),           // TCP_KEEPCNT
        (0, 2) => (0, 4),            // IP_TTL
        (0, 1) => (0, 3),            // IP_TOS
        (41, 26) => (41, 27),        // IPV6_V6ONLY
        (41, 16) => (41, 4),         // IPV6_UNICAST_HOPS
        _ => return None,
    })
}

/// Send/recv flags: MSG_OOB and MSG_PEEK carry over; MSG_DONTWAIT is the caller's business and
/// MSG_NOSIGNAL is how Windows behaves anyway.
fn msg_flags(f: u64) -> i32 {
    (f & 3) as i32
}

fn socket_of(rt: &Runtime, fd: i32) -> Option<usize> {
    match rt.io.lock().fds.get(&fd) {
        Some(Special::Socket { s }) => Some(*s),
        _ => None,
    }
}

fn nonblocking(rt: &Runtime, fd: i32) -> bool {
    rt.io.lock().nonblock.contains(&fd)
}

/// Waits (without the guest lock) until the socket has one of `events`, or an error/hangup.
fn wait_for(rt: &mut Runtime, cpu: &mut dyn Cpu, s: usize, events: u32) {
    let io = rt.io.clone();
    rt.unlocked(cpu, || io.wait(None, |_, now| (readiness(s) & (events | EPOLLERR | EPOLLHUP) != 0, Some(now + std::time::Duration::from_millis(4)))));
}

/// Runs a host socket call that may block: once if the guest socket is non-blocking (EAGAIN
/// passes through), else until it stops saying "would block".
fn retry(rt: &mut Runtime, cpu: &mut dyn Cpu, fd: i32, s: usize, events: u32, nonblock_call: bool,
    mut op: impl FnMut(&mut dyn Cpu) -> Result<std::result::Result<u64, i32>>) -> Result<u64> {
    let nonblock = nonblock_call || nonblocking(rt, fd);
    loop {
        match op(cpu)? {
            Ok(v) => return Ok(v),
            Err(WSAEWOULDBLOCK) if !nonblock => wait_for(rt, cpu, s, events),
            Err(e) => return Ok(0u64.wrapping_sub(errno(e))),
        }
    }
}

fn recv_into(cpu: &mut dyn Cpu, s: usize, buf: u64, len: u64, flags: i32, from: Option<(u64, u64)>) -> Result<std::result::Result<u64, i32>> {
    let mut tmp = vec![0u8; (len as usize).min(1 << 20)];
    let mut addr = [0u8; 128];
    let mut alen = addr.len() as i32;
    let n = unsafe {
        if from.is_some() {
            recvfrom(s, tmp.as_mut_ptr(), tmp.len() as i32, flags, addr.as_mut_ptr(), &mut alen)
        } else {
            recv(s, tmp.as_mut_ptr(), tmp.len() as i32, flags)
        }
    };
    if n < 0 {
        let e = unsafe { WSAGetLastError() };
        // A datagram bigger than the buffer: Linux truncates silently.
        if e != 10040 {
            return Ok(Err(e));
        }
    }
    let n = n.max(0) as usize;
    cpu.write(buf, &tmp[..n.min(tmp.len())])?;
    if let Some((a, lenp)) = from {
        if alen > 0 {
            put_addr(cpu, &addr[..alen as usize], a, lenp)?;
        } else if lenp != 0 {
            cpu.write_u32(lenp, 0)?;
        }
    }
    Ok(Ok(n as u64))
}

fn send_from(cpu: &mut dyn Cpu, s: usize, data: &[u8], flags: i32, to: Option<&[u8]>) -> Result<std::result::Result<u64, i32>> {
    let n = unsafe {
        match to {
            Some(a) => sendto(s, data.as_ptr(), data.len() as i32, flags, a.as_ptr(), a.len() as i32),
            None => send(s, data.as_ptr(), data.len() as i32, flags),
        }
    };
    let _ = cpu;
    Ok(if n < 0 { Err(unsafe { WSAGetLastError() }) } else { Ok(n as u64) })
}

/// Gathers a guest iovec array.
fn gather(cpu: &dyn Cpu, iov: u64, n: u64) -> Result<Vec<u8>> {
    let mut out = Vec::new();
    for i in 0..n.min(1024) {
        let (base, len) = (cpu.read_u64(iov + i * 16)?, cpu.read_u64(iov + i * 16 + 8)?);
        out.extend_from_slice(&cpu.read_vec(base, len.min(1 << 20) as usize)?);
    }
    Ok(out)
}

/// Socket syscalls, and read/write/close/ioctl on socket descriptors. None: not ours.
pub fn syscall(rt: &mut Runtime, nr: u32, a: [u64; 6], cpu: &mut dyn Cpu) -> Result<Option<u64>> {
    let fail = |e: u64| Ok(Some(0u64.wrapping_sub(e)));
    let fd = a[0] as i32;
    match nr {
        198 => { // socket(domain, type, protocol)
            init();
            let af = match a[0] {
                2 => 2,
                10 => 23,
                _ => return fail(97), // EAFNOSUPPORT: AF_UNIX, AF_NETLINK, ...
            };
            let ty = (a[1] & 0xf) as i32;
            let s = unsafe { socket(af, ty, a[2] as i32) };
            if s == INVALID_SOCKET {
                return fail(last_errno());
            }
            let mut one = 1u32;
            unsafe { ioctlsocket(s, FIONBIO, &mut one) };
            if af == 23 {
                // Linux sockets are dual-stack unless asked otherwise; Windows' are not.
                let zero = 0i32;
                unsafe { setsockopt(s, 41, 27, (&zero as *const i32).cast(), 4) };
            }
            let fd = rt.alloc_fd();
            let mut st = rt.io.lock();
            st.fds.insert(fd, Special::Socket { s });
            if a[1] & 0x800 != 0 {
                st.nonblock.insert(fd);
            }
            if rt.verbose {
                eprintln!("[native] socket(af {}, type {:#x}) = fd {fd}", a[0], a[1]);
            }
            Ok(Some(fd as u64))
        }
        199 => fail(97), // socketpair: only AF_UNIX exists for it, and there is none
        _ if !matches!(nr, 200..=212 | 242 | 29 | 57 | 63 | 64 | 65 | 66) => Ok(None),
        _ => {
            let Some(s) = socket_of(rt, fd) else {
                // Socket calls on something else: ENOTSOCK; the rest belongs to someone else.
                return if matches!(nr, 200..=212 | 242) && !matches!(nr, 63 | 64) { fail(88) } else { Ok(None) };
            };
            let r = socket_call(rt, nr, a, cpu, fd, s)?;
            if rt.verbose && nr != 29 {
                let name = match nr { 63 => "read", 64 => "write", 57 => "close", 203 => "connect", 207 => "recvfrom",
                    206 => "sendto", 208 => "setsockopt", 209 => "getsockopt", 211 => "sendmsg", 212 => "recvmsg", _ => "socket call" };
                eprintln!("[native] {name}(fd {fd}, {:#x}, {:#x}) = {}", a[1], a[2], r as i64);
            }
            Ok(Some(r))
        }
    }
}

fn socket_call(rt: &mut Runtime, nr: u32, a: [u64; 6], cpu: &mut dyn Cpu, fd: i32, s: usize) -> Result<u64> {
    let fail = |e: u64| Ok(0u64.wrapping_sub(e));
    let rearm = |rt: &Runtime, ev: u32| rt.io.lock().rearm(fd, ev);
    match nr {
        200 => { // bind(fd, addr, len)
            let addr = match host_addr(cpu, a[1], a[2]) { Ok(b) => b, Err(e) => return fail(e) };
            if unsafe { bind(s, addr.as_ptr(), addr.len() as i32) } != 0 { return fail(last_errno()); }
            Ok(0)
        }
        201 => { // listen(fd, backlog)
            if unsafe { listen(s, a[1] as i32) } != 0 { return fail(last_errno()); }
            Ok(0)
        }
        202 | 242 => { // accept(fd, addr, lenp) / accept4(fd, addr, lenp, flags)
            let flags = if nr == 242 { a[3] } else { 0 };
            let mut addr = [0u8; 128];
            let mut alen = addr.len() as i32;
            let r = retry(rt, cpu, fd, s, EPOLLIN, false, |_| {
                let c = unsafe { accept(s, addr.as_mut_ptr(), &mut alen) };
                Ok(if c == INVALID_SOCKET { Err(unsafe { WSAGetLastError() }) } else { Ok(c as u64) })
            })?;
            rearm(rt, EPOLLIN);
            if (r as i64) < 0 {
                return Ok(r);
            }
            let c = r as usize;
            let mut one = 1u32;
            unsafe { ioctlsocket(c, FIONBIO, &mut one) };
            put_addr(cpu, &addr[..alen.max(0) as usize], a[1], a[2])?;
            let nfd = rt.alloc_fd();
            let mut st = rt.io.lock();
            st.fds.insert(nfd, Special::Socket { s: c });
            if flags & 0x800 != 0 {
                st.nonblock.insert(nfd);
            }
            Ok(nfd as u64)
        }
        203 => { // connect(fd, addr, len)
            let addr = match host_addr(cpu, a[1], a[2]) { Ok(b) => b, Err(e) => return fail(e) };
            if unsafe { connect(s, addr.as_ptr(), addr.len() as i32) } == 0 {
                return Ok(0);
            }
            let e = unsafe { WSAGetLastError() };
            if e != WSAEWOULDBLOCK {
                return fail(errno(e));
            }
            if nonblocking(rt, fd) {
                return fail(115); // EINPROGRESS
            }
            wait_for(rt, cpu, s, EPOLLOUT);
            let mut err = 0i32;
            let mut len = 4i32;
            unsafe { getsockopt(s, 0xffff, 0x1007, (&mut err as *mut i32).cast(), &mut len) };
            if err != 0 { fail(errno(err)) } else { Ok(0) }
        }
        204 | 205 => { // getsockname / getpeername (fd, addr, lenp)
            let mut addr = [0u8; 128];
            let mut alen = addr.len() as i32;
            let r = unsafe {
                if nr == 204 { getsockname(s, addr.as_mut_ptr(), &mut alen) } else { getpeername(s, addr.as_mut_ptr(), &mut alen) }
            };
            if r != 0 { return fail(last_errno()); }
            put_addr(cpu, &addr[..alen.max(0) as usize], a[1], a[2])?;
            Ok(0)
        }
        206 | 64 => { // sendto(fd, buf, len, flags, addr, alen) / write(fd, buf, len)
            let data = cpu.read_vec(a[1], (a[2] as usize).min(1 << 20))?;
            let (flags, dontwait) = if nr == 206 { (msg_flags(a[3]), a[3] & 0x40 != 0) } else { (0, false) };
            let to = if nr == 206 && a[4] != 0 {
                match host_addr(cpu, a[4], a[5]) { Ok(b) => Some(b), Err(e) => return fail(e) }
            } else {
                None
            };
            let r = retry(rt, cpu, fd, s, EPOLLOUT, dontwait, |cpu| send_from(cpu, s, &data, flags, to.as_deref()))?;
            rearm(rt, EPOLLOUT);
            Ok(r)
        }
        207 | 63 => { // recvfrom(fd, buf, len, flags, addr, lenp) / read(fd, buf, len)
            let (flags, dontwait) = if nr == 207 { (msg_flags(a[3]), a[3] & 0x40 != 0) } else { (0, false) };
            let from = (nr == 207 && a[4] != 0).then_some((a[4], a[5]));
            let r = retry(rt, cpu, fd, s, EPOLLIN, dontwait, |cpu| recv_into(cpu, s, a[1], a[2], flags, from))?;
            rearm(rt, EPOLLIN);
            Ok(r)
        }
        65 => { // readv(fd, iov, n): into the first non-empty buffer, which is enough for callers
            let mut total = 0u64;
            for i in 0..a[2].min(1024) {
                let (base, len) = (cpu.read_u64(a[1] + i * 16)?, cpu.read_u64(a[1] + i * 16 + 8)?);
                if len == 0 { continue; }
                let r = retry(rt, cpu, fd, s, EPOLLIN, total > 0, |cpu| recv_into(cpu, s, base, len, 0, None))?;
                if (r as i64) < 0 { return Ok(if total > 0 { total } else { r }); }
                total += r;
                if r < len { break; }
            }
            rearm(rt, EPOLLIN);
            Ok(total)
        }
        66 => { // writev(fd, iov, n)
            let data = gather(cpu, a[1], a[2])?;
            let r = retry(rt, cpu, fd, s, EPOLLOUT, false, |cpu| send_from(cpu, s, &data, 0, None))?;
            rearm(rt, EPOLLOUT);
            Ok(r)
        }
        211 => { // sendmsg(fd, msghdr, flags)
            let m = a[1];
            let (name, namelen) = (cpu.read_u64(m)?, cpu.read_u32(m + 8)? as u64);
            let data = gather(cpu, cpu.read_u64(m + 16)?, cpu.read_u64(m + 24)?)?;
            let to = if name != 0 { match host_addr(cpu, name, namelen) { Ok(b) => Some(b), Err(e) => return fail(e) } } else { None };
            let r = retry(rt, cpu, fd, s, EPOLLOUT, a[2] & 0x40 != 0, |cpu| send_from(cpu, s, &data, msg_flags(a[2]), to.as_deref()))?;
            rearm(rt, EPOLLOUT);
            Ok(r)
        }
        212 => { // recvmsg(fd, msghdr, flags): one buffer (the first), no control data
            let m = a[1];
            let (name, iov, n) = (cpu.read_u64(m)?, cpu.read_u64(m + 16)?, cpu.read_u64(m + 24)?);
            if n == 0 { return Ok(0); }
            let (base, len) = (cpu.read_u64(iov)?, cpu.read_u64(iov + 8)?);
            let from = (name != 0).then_some((name, m + 8));
            let r = retry(rt, cpu, fd, s, EPOLLIN, a[2] & 0x40 != 0, |cpu| recv_into(cpu, s, base, len, msg_flags(a[2]), from))?;
            if (r as i64) >= 0 {
                cpu.write_u64(m + 40, 0)?; // msg_controllen
                cpu.write_u32(m + 48, 0)?; // msg_flags
            }
            rearm(rt, EPOLLIN);
            Ok(r)
        }
        208 => { // setsockopt(fd, level, opt, val, len)
            let Some((level, opt)) = sockopt(a[1], a[2]) else { return Ok(0) };
            let mut v = cpu.read_vec(a[3], (a[4] as usize).min(64))?;
            if (level, opt) == (0xffff, 0x80) && v.len() >= 8 {
                // struct linger: two ints on Linux, two u16 on Windows.
                let (on, secs) = (i32::from_le_bytes(v[0..4].try_into().unwrap()), i32::from_le_bytes(v[4..8].try_into().unwrap()));
                v = [(on as u16).to_le_bytes(), (secs as u16).to_le_bytes()].concat();
            }
            if unsafe { setsockopt(s, level, opt, v.as_ptr(), v.len() as i32) } != 0 {
                // Options Windows refuses are not worth failing a connection over.
                if rt.verbose {
                    eprintln!("[native] setsockopt({}, {}) refused: errno {}", a[1], a[2], last_errno());
                }
            }
            Ok(0)
        }
        209 => { // getsockopt(fd, level, opt, val, lenp)
            let room = cpu.read_u32(a[4])? as usize;
            let mut v = [0u8; 64];
            let mut len = v.len() as i32;
            if let Some((level, opt)) = sockopt(a[1], a[2]) {
                if unsafe { getsockopt(s, level, opt, v.as_mut_ptr(), &mut len) } != 0 {
                    return fail(last_errno());
                }
                if (level, opt) == (0xffff, 0x1007) {
                    let e = errno(i32::from_le_bytes(v[0..4].try_into().unwrap())) as i32;
                    v[0..4].copy_from_slice(&e.to_le_bytes());
                }
                if (level, opt) == (0xffff, 0x80) {
                    let (on, secs) = (u16::from_le_bytes([v[0], v[1]]) as i32, u16::from_le_bytes([v[2], v[3]]) as i32);
                    v[0..4].copy_from_slice(&on.to_le_bytes());
                    v[4..8].copy_from_slice(&secs.to_le_bytes());
                    len = 8;
                }
            } else {
                len = 4; // unknown options read as 0
            }
            let n = (len as usize).min(room);
            cpu.write(a[3], &v[..n])?;
            cpu.write_u32(a[4], n as u32)?;
            Ok(0)
        }
        210 => { // shutdown(fd, how): same values
            if unsafe { shutdown(s, a[1] as i32) } != 0 { return fail(last_errno()); }
            Ok(0)
        }
        29 => { // ioctl
            match a[1] as u32 {
                0x541B => { // FIONREAD
                    let mut n = 0u32;
                    if unsafe { ioctlsocket(s, FIONREAD, &mut n) } != 0 { return fail(last_errno()); }
                    cpu.write_u32(a[2], n)?;
                    Ok(0)
                }
                0x5421 => { // FIONBIO
                    let on = cpu.read_u32(a[2])? != 0;
                    let mut st = rt.io.lock();
                    if on { st.nonblock.insert(fd); } else { st.nonblock.remove(&fd); }
                    Ok(0)
                }
                _ => fail(25), // ENOTTY
            }
        }
        57 => { // close
            unsafe { closesocket(s) };
            let mut st = rt.io.lock();
            st.fds.remove(&fd);
            st.nonblock.remove(&fd);
            for sp in st.fds.values_mut() {
                if let Special::Epoll { interest } = sp {
                    interest.remove(&fd);
                }
            }
            st.edges.retain(|&(_, f), _| f != fd);
            drop(st);
            rt.io.notify();
            Ok(0)
        }
        _ => fail(38),
    }
}

// --- DNS ----------------------------------------------------------------------------------

/// bionic's struct addrinfo (BSD order: canonname before addr).
const AI_SIZE: u64 = 48;

pub fn register(rt: &mut Runtime, cpu: &mut dyn Cpu) -> Result<()> {
    // (node, service, hints, res)
    rt.export_override(cpu, "getaddrinfo", |rt, cpu| {
        init();
        let (node_p, serv_p, hints_p, res_p) = (cpu.x(0), cpu.x(1), cpu.x(2), cpu.x(3));
        let cstr = |cpu: &dyn Cpu, p: u64| -> Result<Option<Vec<u8>>> {
            if p == 0 { return Ok(None); }
            let mut v = cpu.read_cstr(p)?;
            v.push(0);
            Ok(Some(v))
        };
        let node = cstr(cpu, node_p)?;
        let serv = cstr(cpu, serv_p)?;
        let mut hints = AddrInfoA { flags: 0, family: 0, socktype: 0, protocol: 0, addrlen: 0,
            canonname: std::ptr::null_mut(), addr: std::ptr::null_mut(), next: std::ptr::null_mut() };
        if hints_p != 0 {
            hints.flags = cpu.read_u32(hints_p)? as i32;
            hints.family = match cpu.read_u32(hints_p + 4)? { 10 => 23, f => f as i32 };
            hints.socktype = cpu.read_u32(hints_p + 8)? as i32;
            hints.protocol = cpu.read_u32(hints_p + 12)? as i32;
        }
        if hints.family != 0 && hints.family != 2 && hints.family != 23 {
            return Ok(5); // EAI_FAMILY
        }
        // Name lookups can take long: not while holding the guest lock.
        let (code, list) = rt.unlocked(cpu, || {
            let mut res: *mut AddrInfoA = std::ptr::null_mut();
            let code = unsafe {
                getaddrinfo(node.as_ref().map_or(std::ptr::null(), |v| v.as_ptr()),
                    serv.as_ref().map_or(std::ptr::null(), |v| v.as_ptr()),
                    if hints_p != 0 { &hints } else { std::ptr::null() }, &mut res)
            };
            let mut list = Vec::new();
            let mut p = res;
            while !p.is_null() {
                let ai = unsafe { &*p };
                let addr = unsafe { std::slice::from_raw_parts(ai.addr, ai.addrlen) }.to_vec();
                let canon = if ai.canonname.is_null() { None } else {
                    Some(unsafe { std::ffi::CStr::from_ptr(ai.canonname.cast()) }.to_bytes().to_vec())
                };
                list.push((ai.flags, ai.family, ai.socktype, ai.protocol, addr, canon));
                p = ai.next;
            }
            if !res.is_null() {
                unsafe { freeaddrinfo(res) };
            }
            (code, list)
        });
        if rt.verbose {
            eprintln!("[native] getaddrinfo({:?}, {:?}, flags {:#x} family {} type {} proto {}) = {code}, {} results",
                node.as_ref().map(|v| String::from_utf8_lossy(&v[..v.len() - 1]).into_owned()),
                serv.as_ref().map(|v| String::from_utf8_lossy(&v[..v.len() - 1]).into_owned()),
                hints.flags, hints.family, hints.socktype, hints.protocol, list.len());
        }
        if code != 0 {
            return Ok(match code {
                11001 => 8,         // WSAHOST_NOT_FOUND -> EAI_NONAME
                11002 => 2,         // WSATRY_AGAIN -> EAI_AGAIN
                11003 => 4,         // WSANO_RECOVERY -> EAI_FAIL
                11004 => 7,         // WSANO_DATA -> EAI_NODATA
                10047 => 5,         // EAI_FAMILY
                10022 => 3,         // EAI_BADFLAGS
                10109 => 9,         // EAI_SERVICE
                10044 => 10,        // EAI_SOCKTYPE
                8 => 6,             // EAI_MEMORY
                _ => 4,
            });
        }
        // One guest block per entry: the addrinfo, its sockaddr, its canonical name.
        let mut head = 0u64;
        let mut prev = 0u64;
        for (flags, family, socktype, protocol, mut addr, canon) in list {
            if family == 23 && addr.len() >= 2 {
                addr[0..2].copy_from_slice(&10u16.to_le_bytes());
            }
            let canon_len = canon.as_ref().map_or(0, |c| c.len() as u64 + 1);
            let block = rt.heap.alloc(cpu, AI_SIZE + addr.len() as u64 + canon_len, 16)?;
            let mut b = vec![0u8; AI_SIZE as usize];
            b[0..4].copy_from_slice(&flags.to_le_bytes());
            b[4..8].copy_from_slice(&(if family == 23 { 10 } else { family }).to_le_bytes());
            b[8..12].copy_from_slice(&socktype.to_le_bytes());
            b[12..16].copy_from_slice(&protocol.to_le_bytes());
            b[16..20].copy_from_slice(&(addr.len() as u32).to_le_bytes());
            if let Some(c) = &canon {
                let cp = block + AI_SIZE + addr.len() as u64;
                let mut z = c.clone();
                z.push(0);
                cpu.write(cp, &z)?;
                b[24..32].copy_from_slice(&cp.to_le_bytes());
            }
            b[32..40].copy_from_slice(&(block + AI_SIZE).to_le_bytes());
            cpu.write(block, &b)?;
            cpu.write(block + AI_SIZE, &addr)?;
            if prev != 0 { cpu.write_u64(prev + 40, block)?; } else { head = block; }
            prev = block;
        }
        if head == 0 {
            return Ok(7); // EAI_NODATA
        }
        cpu.write_u64(res_p, head)?;
        Ok(0)
    })?;
    rt.export_override(cpu, "freeaddrinfo", |rt, cpu| {
        let mut p = cpu.x(0);
        while p != 0 {
            let next = cpu.read_u64(p + 40)?;
            rt.heap.free(p)?;
            p = next;
        }
        Ok(0)
    })?;
    Ok(())
}
