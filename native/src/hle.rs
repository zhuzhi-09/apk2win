//! High-level emulation of the bionic libc/liblog/libdl/libm functions that libraries import.
//! Each runs on the host with the guest's arguments (AAPCS64 registers).

use crate::args::ArgSrc;
use crate::cpu::{err, Cpu, Result};
use crate::fmt;
use crate::runtime::Runtime;

fn mem(cpu: &dyn Cpu, addr: u64, len: u64) -> Result<Vec<u8>> {
    cpu.read_vec(addr, len as usize)
}

fn write_cstring(rt: &mut Runtime, cpu: &mut dyn Cpu, s: &[u8]) -> Result<u64> {
    let p = rt.heap.alloc(cpu, s.len() as u64 + 1, 16)?;
    cpu.write(p, s)?;
    cpu.write(p + s.len() as u64, &[0])?;
    Ok(p)
}

/// snprintf semantics: writes at most size-1 bytes plus NUL, returns the full length.
fn store_formatted(buf: u64, size: Option<u64>, text: &[u8], cpu: &mut dyn Cpu) -> Result<u64> {
    match size {
        Some(0) => {}
        Some(n) => {
            let k = (text.len() as u64).min(n - 1) as usize;
            cpu.write(buf, &text[..k])?;
            cpu.write(buf + k as u64, &[0])?;
        }
        None => {
            cpu.write(buf, text)?;
            cpu.write(buf + text.len() as u64, &[0])?;
        }
    }
    Ok(text.len() as u64)
}

fn log_line(prio: u64, tag: &str, msg: &[u8]) {
    let p = match prio {
        2 => 'V',
        3 => 'D',
        4 => 'I',
        5 => 'W',
        6 => 'E',
        7 => 'F',
        _ => '?',
    };
    let msg = String::from_utf8_lossy(msg);
    for line in msg.trim_end_matches('\n').split('\n') {
        println!("[native] {p}/{tag}: {line}");
    }
}

fn now() -> std::time::Duration {
    std::time::SystemTime::now().duration_since(std::time::UNIX_EPOCH).unwrap_or_default()
}

fn strtol_impl(cpu: &dyn Cpu, s: u64, base: u64) -> Result<(u64, u64)> {
    let bytes = cpu.read_cstr(s)?;
    let mut i = 0;
    while i < bytes.len() && bytes[i].is_ascii_whitespace() {
        i += 1;
    }
    let mut neg = false;
    if i < bytes.len() && (bytes[i] == b'-' || bytes[i] == b'+') {
        neg = bytes[i] == b'-';
        i += 1;
    }
    let mut base = base as u32;
    if (base == 0 || base == 16) && bytes.get(i) == Some(&b'0') && matches!(bytes.get(i + 1), Some(b'x' | b'X')) {
        i += 2;
        base = 16;
    } else if base == 0 && bytes.get(i) == Some(&b'0') {
        base = 8;
    } else if base == 0 {
        base = 10;
    }
    let start = i;
    let mut v: u64 = 0;
    while i < bytes.len() {
        let Some(d) = (bytes[i] as char).to_digit(base) else { break };
        v = v.wrapping_mul(base as u64).wrapping_add(d as u64);
        i += 1;
    }
    let consumed = if i == start { 0 } else { i };
    let v = if neg { (v as i64).wrapping_neg() as u64 } else { v };
    Ok((v, s + consumed as u64))
}

macro_rules! math1 {
    ($rt:expr, $cpu:expr, $( $name:literal => $f:expr ),* $(,)?) => {
        $( $rt.export($cpu, $name, |_, cpu| {
            let x = f64::from_bits(cpu.d(0));
            let f: fn(f64) -> f64 = $f;
            cpu.set_d(0, f(x).to_bits());
            Ok(0)
        })?; )*
    };
}

macro_rules! math1f {
    ($rt:expr, $cpu:expr, $( $name:literal => $f:expr ),* $(,)?) => {
        $( $rt.export($cpu, $name, |_, cpu| {
            let x = f32::from_bits(cpu.d(0) as u32);
            let f: fn(f32) -> f32 = $f;
            cpu.set_d(0, f(x).to_bits() as u64);
            Ok(0)
        })?; )*
    };
}

/// dlopen(NULL) and the libraries the runtime implements itself.
pub const GLOBAL_HANDLE: u64 = 1;

pub fn register(rt: &mut Runtime, cpu: &mut dyn Cpu) -> Result<()> {
    // --- memory -------------------------------------------------------------------------
    rt.export(cpu, "malloc", |rt, cpu| {
        let n = cpu.x(0);
        rt.heap.alloc(cpu, n, 16)
    })?;
    rt.export(cpu, "free", |rt, cpu| rt.heap.free(cpu.x(0)).map(|_| 0))?;
    rt.export(cpu, "calloc", |rt, cpu| {
        let n = cpu.x(0).saturating_mul(cpu.x(1));
        let p = rt.heap.alloc(cpu, n, 16)?;
        cpu.write(p, &vec![0u8; n as usize])?;
        Ok(p)
    })?;
    rt.export(cpu, "realloc", |rt, cpu| {
        let (old, size) = (cpu.x(0), cpu.x(1));
        if old == 0 {
            return rt.heap.alloc(cpu, size, 16);
        }
        let Some(old_size) = rt.heap.size_of(old) else { return err(format!("realloc of invalid pointer {old:#x}")) };
        if size <= old_size {
            return Ok(old);
        }
        let p = rt.heap.alloc(cpu, size, 16)?;
        let data = mem(cpu, old, old_size)?;
        cpu.write(p, &data)?;
        rt.heap.free(old)?;
        Ok(p)
    })?;
    rt.export(cpu, "memalign", |rt, cpu| {
        let (n, a) = (cpu.x(1), cpu.x(0).max(16));
        rt.heap.alloc(cpu, n, a)
    })?;
    rt.export(cpu, "aligned_alloc", |rt, cpu| {
        let (n, a) = (cpu.x(1), cpu.x(0).max(16));
        rt.heap.alloc(cpu, n, a)
    })?;
    rt.export(cpu, "posix_memalign", |rt, cpu| {
        let (n, a) = (cpu.x(2), cpu.x(1).max(16));
        let p = rt.heap.alloc(cpu, n, a)?;
        cpu.write_u64(cpu.x(0), p)?;
        Ok(0)
    })?;
    rt.export(cpu, "malloc_usable_size", |rt, cpu| Ok(rt.heap.size_of(cpu.x(0)).unwrap_or(0)))?;

    fn memcpy(_: &mut Runtime, cpu: &mut dyn Cpu) -> Result<u64> {
        let (d, s, n) = (cpu.x(0), cpu.x(1), cpu.x(2));
        let data = mem(cpu, s, n)?;
        cpu.write(d, &data)?;
        Ok(d)
    }
    fn memset(_: &mut Runtime, cpu: &mut dyn Cpu) -> Result<u64> {
        let (d, c, n) = (cpu.x(0), cpu.x(1) as u8, cpu.x(2));
        cpu.write(d, &vec![c; n as usize])?;
        Ok(d)
    }
    for n in ["memcpy", "memmove", "__memcpy_chk", "__memmove_chk"] {
        rt.export(cpu, n, memcpy)?;
    }
    for n in ["memset", "__memset_chk"] {
        rt.export(cpu, n, memset)?;
    }
    rt.export(cpu, "memcmp", |_, cpu| {
        let n = cpu.x(2);
        let (a, b) = (mem(cpu, cpu.x(0), n)?, mem(cpu, cpu.x(1), n)?);
        Ok(a.iter().zip(&b).find(|(x, y)| x != y).map(|(x, y)| (*x as i64 - *y as i64) as u64).unwrap_or(0))
    })?;
    rt.export(cpu, "memchr", |_, cpu| {
        let (s, c, n) = (cpu.x(0), cpu.x(1) as u8, cpu.x(2));
        Ok(mem(cpu, s, n)?.iter().position(|&b| b == c).map(|i| s + i as u64).unwrap_or(0))
    })?;

    // --- strings ------------------------------------------------------------------------
    fn strlen(_: &mut Runtime, cpu: &mut dyn Cpu) -> Result<u64> {
        Ok(cpu.read_cstr(cpu.x(0))?.len() as u64)
    }
    rt.export(cpu, "strlen", strlen)?;
    rt.export(cpu, "__strlen_chk", strlen)?;
    rt.export(cpu, "strnlen", |_, cpu| {
        let max = cpu.x(1);
        let mut n = 0;
        while n < max && cpu.read_u8(cpu.x(0) + n)? != 0 {
            n += 1;
        }
        Ok(n)
    })?;
    fn cmp(a: &[u8], b: &[u8]) -> u64 {
        for i in 0..a.len().max(b.len()) {
            let (x, y) = (*a.get(i).unwrap_or(&0) as i64, *b.get(i).unwrap_or(&0) as i64);
            if x != y {
                return (x - y) as u64;
            }
        }
        0
    }
    rt.export(cpu, "strcmp", |_, cpu| Ok(cmp(&cpu.read_cstr(cpu.x(0))?, &cpu.read_cstr(cpu.x(1))?)))?;
    rt.export(cpu, "strncmp", |_, cpu| {
        let n = cpu.x(2) as usize;
        let (mut a, mut b) = (cpu.read_cstr(cpu.x(0))?, cpu.read_cstr(cpu.x(1))?);
        a.truncate(n);
        b.truncate(n);
        Ok(cmp(&a, &b))
    })?;
    rt.export(cpu, "strcasecmp", |_, cpu| {
        let a = cpu.read_cstr(cpu.x(0))?.to_ascii_lowercase();
        let b = cpu.read_cstr(cpu.x(1))?.to_ascii_lowercase();
        Ok(cmp(&a, &b))
    })?;
    fn strcpy(_: &mut Runtime, cpu: &mut dyn Cpu) -> Result<u64> {
        let mut s = cpu.read_cstr(cpu.x(1))?;
        s.push(0);
        cpu.write(cpu.x(0), &s)?;
        Ok(cpu.x(0))
    }
    rt.export(cpu, "strcpy", strcpy)?;
    rt.export(cpu, "__strcpy_chk", strcpy)?;
    rt.export(cpu, "strncpy", |_, cpu| {
        let n = cpu.x(2) as usize;
        let mut s = cpu.read_cstr(cpu.x(1))?;
        s.resize(n, 0);
        cpu.write(cpu.x(0), &s[..n])?;
        Ok(cpu.x(0))
    })?;
    fn strcat(_: &mut Runtime, cpu: &mut dyn Cpu) -> Result<u64> {
        let d = cpu.x(0);
        let end = d + cpu.read_cstr(d)?.len() as u64;
        let mut s = cpu.read_cstr(cpu.x(1))?;
        s.push(0);
        cpu.write(end, &s)?;
        Ok(d)
    }
    rt.export(cpu, "strcat", strcat)?;
    rt.export(cpu, "__strcat_chk", strcat)?;
    fn strchr(_: &mut Runtime, cpu: &mut dyn Cpu) -> Result<u64> {
        let (s, c) = (cpu.x(0), cpu.x(1) as u8);
        let b = cpu.read_cstr(s)?;
        Ok(if c == 0 { s + b.len() as u64 } else { b.iter().position(|&x| x == c).map(|i| s + i as u64).unwrap_or(0) })
    }
    rt.export(cpu, "strchr", strchr)?;
    rt.export(cpu, "__strchr_chk", strchr)?;
    fn strrchr(_: &mut Runtime, cpu: &mut dyn Cpu) -> Result<u64> {
        let (s, c) = (cpu.x(0), cpu.x(1) as u8);
        let b = cpu.read_cstr(s)?;
        Ok(if c == 0 { s + b.len() as u64 } else { b.iter().rposition(|&x| x == c).map(|i| s + i as u64).unwrap_or(0) })
    }
    rt.export(cpu, "strrchr", strrchr)?;
    rt.export(cpu, "__strrchr_chk", strrchr)?;
    rt.export(cpu, "strstr", |_, cpu| {
        let (h, n) = (cpu.read_cstr(cpu.x(0))?, cpu.read_cstr(cpu.x(1))?);
        if n.is_empty() {
            return Ok(cpu.x(0));
        }
        Ok(h.windows(n.len()).position(|w| w == n.as_slice()).map(|i| cpu.x(0) + i as u64).unwrap_or(0))
    })?;
    rt.export(cpu, "strdup", |rt, cpu| {
        let s = cpu.read_cstr(cpu.x(0))?;
        write_cstring(rt, cpu, &s)
    })?;
    rt.export(cpu, "strndup", |rt, cpu| {
        let mut s = cpu.read_cstr(cpu.x(0))?;
        s.truncate(cpu.x(1) as usize);
        write_cstring(rt, cpu, &s)
    })?;
    rt.export(cpu, "strtol", |_, cpu| strtol_ret(cpu))?;
    rt.export(cpu, "strtoll", |_, cpu| strtol_ret(cpu))?;
    rt.export(cpu, "strtoul", |_, cpu| strtol_ret(cpu))?;
    rt.export(cpu, "strtoull", |_, cpu| strtol_ret(cpu))?;
    fn strtol_ret(cpu: &mut dyn Cpu) -> Result<u64> {
        let (v, end) = strtol_impl(cpu, cpu.x(0), cpu.x(2))?;
        if cpu.x(1) != 0 {
            cpu.write_u64(cpu.x(1), if end == cpu.x(0) { cpu.x(0) } else { end })?;
        }
        Ok(v)
    }
    rt.export(cpu, "atoi", |_, cpu| Ok(strtol_impl(cpu, cpu.x(0), 10)?.0 as i32 as i64 as u64))?;
    rt.export(cpu, "atol", |_, cpu| Ok(strtol_impl(cpu, cpu.x(0), 10)?.0))?;
    rt.export(cpu, "strtod", |_, cpu| {
        let s = cpu.read_cstr(cpu.x(0))?;
        let text = String::from_utf8_lossy(&s);
        let t = text.trim_start();
        let lead = text.len() - t.len();
        let mut best = (0.0f64, 0usize);
        for end in (1..=t.len()).rev() {
            if let Ok(v) = t[..end].parse::<f64>() {
                best = (v, end);
                break;
            }
        }
        if cpu.x(1) != 0 {
            let consumed = if best.1 == 0 { 0 } else { lead + best.1 };
            cpu.write_u64(cpu.x(1), cpu.x(0) + consumed as u64)?;
        }
        cpu.set_d(0, best.0.to_bits());
        Ok(0)
    })?;
    for name in ["tolower", "toupper", "isdigit", "isspace", "isalpha", "isalnum", "isupper", "islower", "isxdigit", "isprint"] {
        rt.export(cpu, name, ctype)?;
    }
    fn ctype(rt: &mut Runtime, cpu: &mut dyn Cpu) -> Result<u64> {
        let c = cpu.x(0) as i32;
        let name = rt.hle[rt.current].name.as_str();
        if !(0..256).contains(&c) {
            return Ok(if name.starts_with("to") { c as u64 } else { 0 });
        }
        let b = c as u8;
        Ok(match name {
            "tolower" => b.to_ascii_lowercase() as u64,
            "toupper" => b.to_ascii_uppercase() as u64,
            "isdigit" => b.is_ascii_digit() as u64,
            "isspace" => (b.is_ascii_whitespace() || b == 0x0b) as u64,
            "isalpha" => b.is_ascii_alphabetic() as u64,
            "isalnum" => b.is_ascii_alphanumeric() as u64,
            "isupper" => b.is_ascii_uppercase() as u64,
            "islower" => b.is_ascii_lowercase() as u64,
            "isxdigit" => b.is_ascii_hexdigit() as u64,
            _ => (0x20..0x7f).contains(&b) as u64,
        })
    }

    // --- formatted output ---------------------------------------------------------------
    rt.export(cpu, "snprintf", |_, cpu| {
        let fmt_s = cpu.read_cstr(cpu.x(2))?;
        let text = fmt::format(cpu, &fmt_s, &mut ArgSrc::varargs(cpu, 3, 0))?;
        store_formatted(cpu.x(0), Some(cpu.x(1)), &text, cpu)
    })?;
    // FORTIFY read/write: the buffer-size check is the compiler's; the call is the syscall.
    // Left unresolved, __write_chk returned 0 and Flutter retried the write forever.
    rt.export(cpu, "__write_chk", |rt, cpu| {
        let (a, lr) = ([cpu.x(0), cpu.x(1), cpu.x(2), 0, 0, 0], cpu.x(30));
        rt.dispatch(64, a, cpu, lr)
    })?;
    rt.export(cpu, "__read_chk", |rt, cpu| {
        let (a, lr) = ([cpu.x(0), cpu.x(1), cpu.x(2), 0, 0, 0], cpu.x(30));
        rt.dispatch(63, a, cpu, lr)
    })?;
    rt.export(cpu, "__snprintf_chk", |_, cpu| {
        let fmt_s = cpu.read_cstr(cpu.x(4))?;
        let text = fmt::format(cpu, &fmt_s, &mut ArgSrc::varargs(cpu, 5, 0))?;
        store_formatted(cpu.x(0), Some(cpu.x(1)), &text, cpu)
    })?;
    rt.export(cpu, "sprintf", |_, cpu| {
        let fmt_s = cpu.read_cstr(cpu.x(1))?;
        let text = fmt::format(cpu, &fmt_s, &mut ArgSrc::varargs(cpu, 2, 0))?;
        store_formatted(cpu.x(0), None, &text, cpu)
    })?;
    rt.export(cpu, "__sprintf_chk", |_, cpu| {
        let fmt_s = cpu.read_cstr(cpu.x(3))?;
        let text = fmt::format(cpu, &fmt_s, &mut ArgSrc::varargs(cpu, 4, 0))?;
        store_formatted(cpu.x(0), None, &text, cpu)
    })?;
    rt.export(cpu, "vsnprintf", |_, cpu| {
        let fmt_s = cpu.read_cstr(cpu.x(2))?;
        let mut va = ArgSrc::va_list(cpu, cpu.x(3))?;
        let text = fmt::format(cpu, &fmt_s, &mut va)?;
        store_formatted(cpu.x(0), Some(cpu.x(1)), &text, cpu)
    })?;
    rt.export(cpu, "__vsnprintf_chk", |_, cpu| {
        let fmt_s = cpu.read_cstr(cpu.x(4))?;
        let mut va = ArgSrc::va_list(cpu, cpu.x(5))?;
        let text = fmt::format(cpu, &fmt_s, &mut va)?;
        store_formatted(cpu.x(0), Some(cpu.x(1)), &text, cpu)
    })?;
    rt.export(cpu, "vsprintf", |_, cpu| {
        let fmt_s = cpu.read_cstr(cpu.x(1))?;
        let mut va = ArgSrc::va_list(cpu, cpu.x(2))?;
        let text = fmt::format(cpu, &fmt_s, &mut va)?;
        store_formatted(cpu.x(0), None, &text, cpu)
    })?;
    rt.export(cpu, "printf", |_, cpu| {
        let fmt_s = cpu.read_cstr(cpu.x(0))?;
        let text = fmt::format(cpu, &fmt_s, &mut ArgSrc::varargs(cpu, 1, 0))?;
        print!("{}", String::from_utf8_lossy(&text));
        Ok(text.len() as u64)
    })?;
    rt.export(cpu, "puts", |_, cpu| {
        println!("{}", cpu.read_string(cpu.x(0))?);
        Ok(1)
    })?;

    // --- liblog -------------------------------------------------------------------------
    rt.export(cpu, "__android_log_print", |_, cpu| {
        let tag = if cpu.x(1) == 0 { String::new() } else { cpu.read_string(cpu.x(1))? };
        let fmt_s = cpu.read_cstr(cpu.x(2))?;
        let text = fmt::format(cpu, &fmt_s, &mut ArgSrc::varargs(cpu, 3, 0))?;
        log_line(cpu.x(0), &tag, &text);
        Ok(1)
    })?;
    rt.export(cpu, "__android_log_vprint", |_, cpu| {
        let tag = if cpu.x(1) == 0 { String::new() } else { cpu.read_string(cpu.x(1))? };
        let fmt_s = cpu.read_cstr(cpu.x(2))?;
        let mut va = ArgSrc::va_list(cpu, cpu.x(3))?;
        let text = fmt::format(cpu, &fmt_s, &mut va)?;
        log_line(cpu.x(0), &tag, &text);
        Ok(1)
    })?;
    rt.export(cpu, "__android_log_write", |_, cpu| {
        let tag = if cpu.x(1) == 0 { String::new() } else { cpu.read_string(cpu.x(1))? };
        log_line(cpu.x(0), &tag, &cpu.read_cstr(cpu.x(2))?);
        Ok(1)
    })?;
    rt.export(cpu, "__android_log_assert", |_, cpu| {
        let tag = if cpu.x(1) == 0 { String::new() } else { cpu.read_string(cpu.x(1))? };
        let msg = if cpu.x(2) == 0 {
            Vec::new()
        } else {
            let f = cpu.read_cstr(cpu.x(2))?;
            fmt::format(cpu, &f, &mut ArgSrc::varargs(cpu, 3, 0))?
        };
        err(format!("__android_log_assert: {tag}: {}", String::from_utf8_lossy(&msg)))
    })?;

    // --- process, time, misc ------------------------------------------------------------
    for n in ["__cxa_atexit", "atexit", "__cxa_finalize", "__register_atfork", "pthread_atfork"] {
        rt.export(cpu, n, |_, _| Ok(0))?;
    }
    rt.export(cpu, "abort", |_, _| err("abort() called"))?;
    rt.export(cpu, "__stack_chk_fail", |_, _| err("stack corruption detected (__stack_chk_fail)"))?;
    rt.export(cpu, "__errno", |rt, _| Ok(rt.errno_addr))?;
    rt.export(cpu, "getpid", |_, _| Ok(std::process::id() as u64))?;
    rt.export(cpu, "gettid", |rt, _| Ok(rt.cur.tid as u64))?;
    rt.export(cpu, "getuid", |_, _| Ok(10000))?;
    rt.export(cpu, "time", |_, cpu| {
        let t = now().as_secs();
        if cpu.x(0) != 0 {
            cpu.write_u64(cpu.x(0), t)?;
        }
        Ok(t)
    })?;
    rt.export(cpu, "clock_gettime", |_, cpu| {
        // CLOCK_REALTIME = 0; everything else is treated as monotonic.
        let d = if cpu.x(0) == 0 { now() } else { mono() + std::time::Duration::from_secs(1000) };
        cpu.write_u64(cpu.x(1), d.as_secs())?;
        cpu.write_u64(cpu.x(1) + 8, d.subsec_nanos() as u64)?;
        Ok(0)
    })?;
    rt.export(cpu, "timespec_get", |_, cpu| {
        // C11: returns TIME_UTC on success. Bundled C++ (e.g. Snapshot's nanotime.h) asserts on
        // the result, so returning 0 here aborts the library during its constructors.
        const TIME_UTC: u64 = 1;
        if cpu.x(1) != TIME_UTC || cpu.x(0) == 0 {
            return Ok(0);
        }
        let d = now();
        cpu.write_u64(cpu.x(0), d.as_secs())?;
        cpu.write_u64(cpu.x(0) + 8, d.subsec_nanos() as u64)?;
        Ok(TIME_UTC)
    })?;
    rt.export(cpu, "gettimeofday", |_, cpu| {
        if cpu.x(0) != 0 {
            let d = now();
            cpu.write_u64(cpu.x(0), d.as_secs())?;
            cpu.write_u64(cpu.x(0) + 8, d.subsec_micros() as u64)?;
        }
        Ok(0)
    })?;
    rt.export(cpu, "usleep", |rt, cpu| {
        let d = std::time::Duration::from_micros(cpu.x(0));
        rt.sleep(cpu, d);
        Ok(0)
    })?;
    rt.export(cpu, "nanosleep", |rt, cpu| {
        let (s, ns) = (cpu.read_u64(cpu.x(0))?, cpu.read_u64(cpu.x(0) + 8)?);
        rt.sleep(cpu, std::time::Duration::new(s, ns.min(999_999_999) as u32));
        Ok(0)
    })?;
    rt.export(cpu, "sysconf", |_, cpu| {
        Ok(match cpu.x(0) {
            0x27 | 0x28 => 4096,                                                  // _SC_PAGESIZE / PAGE_SIZE
            0x60 | 0x61 => std::thread::available_parallelism().map(|n| n.get()).unwrap_or(1) as u64, // NPROCESSORS
            _ => u64::MAX,
        })
    })?;
    rt.export(cpu, "__system_property_get", |_, cpu| {
        cpu.write(cpu.x(1), &[0])?;
        Ok(0)
    })?;
    for n in [
        "pthread_mutex_init", "pthread_mutex_destroy", "pthread_mutex_lock", "pthread_mutex_unlock",
        "pthread_mutex_trylock", "pthread_cond_init", "pthread_cond_destroy", "pthread_cond_signal",
        "pthread_cond_broadcast", "pthread_mutexattr_init", "pthread_mutexattr_settype",
        "pthread_mutexattr_destroy", "pthread_rwlock_rdlock", "pthread_rwlock_wrlock", "pthread_rwlock_unlock",
    ] {
        // Guest code runs on one host thread at a time (the runtime lock), so locks are no-ops.
        rt.export(cpu, n, |_, _| Ok(0))?;
    }
    rt.export(cpu, "pthread_self", |_, _| Ok(1))?;
    rt.export(cpu, "pthread_once", |rt, cpu| {
        let (once, init) = (cpu.x(0), cpu.x(1));
        if cpu.read_u32(once)? == 0 {
            cpu.write_u32(once, 1)?;
            rt.call(cpu, init, &[])?;
        }
        Ok(0)
    })?;
    rt.export(cpu, "pthread_key_create", |rt, cpu| {
        let key = rt.jni.next_tls_key;
        rt.jni.next_tls_key += 1;
        cpu.write_u32(cpu.x(0), key)?;
        Ok(0)
    })?;
    rt.export(cpu, "pthread_getspecific", |rt, cpu| Ok(*rt.jni.tls_values.get(&(cpu.x(0) as u32)).unwrap_or(&0)))?;
    rt.export(cpu, "pthread_setspecific", |rt, cpu| {
        rt.jni.tls_values.insert(cpu.x(0) as u32, cpu.x(1));
        Ok(0)
    })?;

    // --- libdl --------------------------------------------------------------------------
    // dlopen loads the library (Flutter opens its AOT snapshot, libapp.so, this way) and
    // returns its base address as the handle. System libraries the runtime provides itself get
    // the global handle, so dlsym on them finds the host functions.
    rt.export(cpu, "dlopen", |rt, cpu| {
        if cpu.x(0) == 0 {
            return Ok(GLOBAL_HANDLE);
        }
        let name = cpu.read_string(cpu.x(0))?;
        match rt.dlopen(cpu, &name) {
            Ok(h) => Ok(h),
            Err(e) => {
                rt.set_dlerror(cpu, &format!("dlopen failed: {e}"))?;
                Ok(0)
            }
        }
    })?;
    rt.export(cpu, "dlclose", |_, _| Ok(0))?;
    rt.export(cpu, "dlerror", |rt, _| Ok(rt.take_dlerror()))?;
    rt.export(cpu, "dlsym", |rt, cpu| {
        let (handle, name) = (cpu.x(0), cpu.read_string(cpu.x(1))?);
        let found = if handle == GLOBAL_HANDLE || handle == 0 || handle == u64::MAX {
            rt.resolve(cpu, &name, true)?
        } else {
            rt.libs.iter().find(|l| l.base == handle).and_then(|l| l.exports.get(&name).copied()).unwrap_or(0)
        };
        if found == 0 {
            rt.set_dlerror(cpu, &format!("undefined symbol: {name}"))?;
        }
        Ok(found)
    })?;

    // dladdr(addr, Dl_info*): { dli_fname, dli_fbase, dli_sname, dli_saddr }. Hardened libraries
    // (libnesec.so) find their own file this way, then open and read it.
    rt.export(cpu, "dladdr", |rt, cpu| {
        let (addr, info) = (cpu.x(0), cpu.x(1));
        let Some(lib) = rt.libs.iter().find(|l| addr >= l.base && addr < l.base + l.size) else {
            return Ok(0);
        };
        let (path, base) = (lib.path.clone(), lib.base);
        let nearest = lib
            .exports
            .iter()
            .filter(|(_, &a)| a <= addr && a >= base)
            .max_by_key(|(_, &a)| a)
            .map(|(n, &a)| (n.clone(), a));
        let fname = rt.alloc_data(path.len() as u64 + 1, 8);
        cpu.write(fname, format!("{path}\0").as_bytes())?;
        let (sname, saddr) = match nearest {
            Some((n, a)) => {
                let s = rt.alloc_data(n.len() as u64 + 1, 8);
                cpu.write(s, format!("{n}\0").as_bytes())?;
                (s, a)
            }
            None => (0, 0),
        };
        cpu.write_u64(info, fname)?;
        cpu.write_u64(info + 8, base)?;
        cpu.write_u64(info + 16, sname)?;
        cpu.write_u64(info + 24, saddr)?;
        Ok(1)
    })?;

    // dl_iterate_phdr(callback, data): call the guest's callback once per loaded library, as
    // bionic's linker does, and stop at the first non-zero return value, which becomes ours.
    // libmmkv uses it to walk the program headers of the process it runs in.
    rt.export(cpu, "dl_iterate_phdr", |rt, cpu| {
        let (cb, data) = (cpu.x(0), cpu.x(1));
        if cb == 0 {
            return err("dl_iterate_phdr called with a null callback");
        }
        // Snapshot first: the callback is guest code and may load another library (dlopen), which
        // would push onto rt.libs while it runs.
        let mut entries = Vec::new();
        for i in 0..rt.libs.len() {
            let (bias, phdr, phnum, path) =
                (rt.libs[i].bias, rt.libs[i].phdr, rt.libs[i].phnum, rt.libs[i].path.clone());
            if rt.libs[i].name_addr == 0 {
                rt.libs[i].name_addr = write_cstring(rt, cpu, path.as_bytes())?;
            }
            entries.push((bias, rt.libs[i].name_addr, phdr, phnum));
        }
        // Nothing is ever unloaded, so the number of additions and no subtractions is the count.
        let adds = rt.libs.len() as u64;
        if rt.verbose {
            eprintln!("[native] dl_iterate_phdr: {} libraries to {:#x}", entries.len(), cb);
        }
        let info = rt.heap.alloc(cpu, DL_PHDR_INFO_SIZE, 8)?;
        for (bias, name, phdr, phnum) in entries {
            cpu.write(info, &dl_phdr_info(bias, name, phdr, phnum, adds))?;
            let r = rt.call(cpu, cb, &[info, DL_PHDR_INFO_SIZE, data])?;
            if r != 0 {
                rt.heap.free(info)?;
                return Ok(r);
            }
        }
        rt.heap.free(info)?;
        Ok(0)
    })?;

    // --- libm ---------------------------------------------------------------------------
    math1!(rt, cpu,
        "sin" => f64::sin, "cos" => f64::cos, "tan" => f64::tan, "asin" => f64::asin, "acos" => f64::acos,
        "atan" => f64::atan, "exp" => f64::exp, "log" => f64::ln, "log10" => f64::log10, "log2" => f64::log2,
        "sqrt" => f64::sqrt, "floor" => f64::floor, "ceil" => f64::ceil, "round" => f64::round,
        "trunc" => f64::trunc, "fabs" => f64::abs, "sinh" => f64::sinh, "cosh" => f64::cosh, "tanh" => f64::tanh,
        "cbrt" => f64::cbrt, "expm1" => f64::exp_m1, "log1p" => f64::ln_1p,
    );
    math1f!(rt, cpu,
        "sinf" => f32::sin, "cosf" => f32::cos, "tanf" => f32::tan, "asinf" => f32::asin, "acosf" => f32::acos,
        "atanf" => f32::atan, "expf" => f32::exp, "logf" => f32::ln, "log10f" => f32::log10, "log2f" => f32::log2,
        "sqrtf" => f32::sqrt, "floorf" => f32::floor, "ceilf" => f32::ceil, "roundf" => f32::round,
        "truncf" => f32::trunc, "fabsf" => f32::abs,
    );
    rt.export(cpu, "pow", |_, cpu| {
        let (a, b) = (f64::from_bits(cpu.d(0)), f64::from_bits(cpu.d(1)));
        cpu.set_d(0, a.powf(b).to_bits());
        Ok(0)
    })?;
    rt.export(cpu, "atan2", |_, cpu| {
        let (a, b) = (f64::from_bits(cpu.d(0)), f64::from_bits(cpu.d(1)));
        cpu.set_d(0, a.atan2(b).to_bits());
        Ok(0)
    })?;
    rt.export(cpu, "fmod", |_, cpu| {
        let (a, b) = (f64::from_bits(cpu.d(0)), f64::from_bits(cpu.d(1)));
        cpu.set_d(0, (a % b).to_bits());
        Ok(0)
    })?;
    rt.export(cpu, "powf", |_, cpu| {
        let (a, b) = (f32::from_bits(cpu.d(0) as u32), f32::from_bits(cpu.d(1) as u32));
        cpu.set_d(0, a.powf(b).to_bits() as u64);
        Ok(0)
    })?;
    rt.export(cpu, "atan2f", |_, cpu| {
        let (a, b) = (f32::from_bits(cpu.d(0) as u32), f32::from_bits(cpu.d(1) as u32));
        cpu.set_d(0, a.atan2(b).to_bits() as u64);
        Ok(0)
    })?;

    // --- data symbols -------------------------------------------------------------------
    let guard = rt.alloc_data(8, 8);
    cpu.write_u64(guard, 0x5a5a_17c3_9e3d_2b71)?;
    rt.data_syms.insert("__stack_chk_guard".into(), guard);
    // Slot 5 of the thread's TLS also holds the guard (used by -mstack-protector-guard=tls).
    let tls = cpu.tpidr();
    cpu.write_u64(tls + 5 * 8, 0x5a5a_17c3_9e3d_2b71)?;
    let sf = rt.alloc_data(3 * 152, 8);
    rt.data_syms.insert("__sF".into(), sf);
    let environ = rt.alloc_data(16, 8);
    rt.data_syms.insert("environ".into(), environ);
    Ok(())
}

fn mono() -> std::time::Duration {
    static START: std::sync::OnceLock<std::time::Instant> = std::sync::OnceLock::new();
    START.get_or_init(std::time::Instant::now).elapsed()
}

/// sizeof(struct dl_phdr_info) on arm64, which is also the `size` bionic passes to the callback:
/// eight bytes per pointer/word, with `dlpi_phnum` (a 16-bit ElfW(Half)) padded to 32.
pub const DL_PHDR_INFO_SIZE: u64 = 64;

/// One `struct dl_phdr_info` as bionic lays it out: `dlpi_addr` (the load bias), `dlpi_name`,
/// `dlpi_phdr`, `dlpi_phnum`, then `dlpi_adds`, `dlpi_subs`, `dlpi_tls_modid` and `dlpi_tls_data`.
/// Callbacks that only know the older, shorter struct read `size` and stop at `dlpi_phnum`.
fn dl_phdr_info(bias: u64, name: u64, phdr: u64, phnum: u32, adds: u64) -> [u8; DL_PHDR_INFO_SIZE as usize] {
    fn put64(out: &mut [u8], at: usize, v: u64) {
        out[at..at + 8].copy_from_slice(&v.to_le_bytes());
    }
    let mut out = [0u8; DL_PHDR_INFO_SIZE as usize];
    put64(&mut out, 0, bias);
    put64(&mut out, 8, name);
    put64(&mut out, 16, phdr);
    out[24..26].copy_from_slice(&(phnum as u16).to_le_bytes());
    put64(&mut out, 32, adds);
    put64(&mut out, 40, 0); // dlpi_subs: no library is ever unloaded
    put64(&mut out, 48, 0); // dlpi_tls_modid
    put64(&mut out, 56, 0); // dlpi_tls_data
    out
}

#[cfg(test)]
mod dl_iterate_phdr_tests {
    use super::{dl_phdr_info, DL_PHDR_INFO_SIZE};

    fn u64_at(b: &[u8], at: usize) -> u64 {
        u64::from_le_bytes(b[at..at + 8].try_into().unwrap())
    }

    #[test]
    fn phdr_info_layout_matches_bionic() {
        let info = dl_phdr_info(0x1000_0000, 0x2000_0000, 0x1000_0040, 9, 7);
        assert_eq!(info.len(), 64, "sizeof(struct dl_phdr_info)");
        assert_eq!(u64_at(&info, 0), 0x1000_0000, "dlpi_addr");
        assert_eq!(u64_at(&info, 8), 0x2000_0000, "dlpi_name");
        assert_eq!(u64_at(&info, 16), 0x1000_0040, "dlpi_phdr");
        assert_eq!(u16::from_le_bytes(info[24..26].try_into().unwrap()), 9, "dlpi_phnum");
        // The tail of the 16-bit field up to the next 8-byte word is padding the guest may read.
        assert_eq!(&info[26..32], &[0u8; 6], "padding after dlpi_phnum");
        assert_eq!(u64_at(&info, 32), 7, "dlpi_adds");
        assert_eq!(u64_at(&info, 40), 0, "dlpi_subs");
        assert_eq!(u64_at(&info, 48), 0, "dlpi_tls_modid");
        assert_eq!(u64_at(&info, 56), 0, "dlpi_tls_data");
        assert_eq!(DL_PHDR_INFO_SIZE, 64);
    }

    #[test]
    fn phdr_count_is_truncated_to_16_bits() {
        // ElfW(Half) holds it: a library with 0x10000 headers would report 0, as bionic does.
        let info = dl_phdr_info(0, 0, 0, 0x1_0001, 0);
        assert_eq!(u16::from_le_bytes(info[24..26].try_into().unwrap()), 1);
    }
}
