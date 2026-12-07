//! Counts the Linux syscalls the guest asks for, so the shim can be grown from evidence.
//!
//! The dispatch table in `runtime.rs` was built from whatever the first app happened to need.
//! Continuing like that means guessing which numbers matter next. This module records the real
//! traffic instead: set `APK2WIN_SYSCALL_LOG=<file>` and every couple of seconds the runtime
//! rewrites a tab-separated table at that path.
//!
//! The file is rewritten rather than appended because most runs end in a kill, not a clean exit.
//! A rewrite leaves the table readable at any point; an append-only log would need an end marker
//! that never arrives.

use std::collections::BTreeMap;
use std::fmt::Write as _;
use std::path::PathBuf;
use std::time::{Duration, Instant};

/// How stale the file is allowed to get. Short enough that a kill loses almost nothing, long
/// enough that the write itself never shows up in a profile.
const FLUSH_INTERVAL: Duration = Duration::from_secs(2);

#[derive(Default)]
struct Stat {
    count: u64,
    ok: u64,
    failed: u64,
    last_result: i64,
    last_args: [u64; 6],
    first_caller: String,
    last_caller: String,
}

pub struct Log {
    path: Option<PathBuf>,
    stats: BTreeMap<u32, Stat>,
    dirty: bool,
    /// Set once the file exists. Until then a flush happens even with no traffic, so an empty
    /// table means "the app made no syscalls" instead of "the log never ran".
    written: bool,
    last_flush: Instant,
}

impl Log {
    pub fn from_env() -> Self {
        let path = std::env::var_os("APK2WIN_SYSCALL_LOG").map(PathBuf::from);
        if let Some(p) = &path {
            eprintln!("[native] syscall log -> {}", p.display());
        }
        Self::new(path)
    }

    pub fn new(path: Option<PathBuf>) -> Self {
        Self {
            path,
            stats: BTreeMap::new(),
            dirty: false,
            written: false,
            last_flush: Instant::now(),
        }
    }

    /// False when no path was configured; callers use it to skip building the caller string.
    pub fn enabled(&self) -> bool {
        self.path.is_some()
    }

    /// Records one syscall. `result` is the value the guest gets in x0, negative for `-errno`.
    pub fn record(&mut self, nr: u32, args: [u64; 6], result: i64, caller: &str) {
        if self.path.is_none() {
            return;
        }
        // A number seen for the first time is written out immediately. Runs usually end in a
        // crash or a kill, and the last couple of seconds would otherwise be lost -- precisely
        // the window in which a run dies.
        let is_new = !self.stats.contains_key(&nr);
        let stat = self.stats.entry(nr).or_default();
        stat.count += 1;
        if result < 0 {
            stat.failed += 1;
        } else {
            stat.ok += 1;
        }
        stat.last_result = result;
        stat.last_args = args;
        if stat.first_caller.is_empty() {
            stat.first_caller = caller.to_string();
        }
        stat.last_caller = caller.to_string();
        self.dirty = true;
        if is_new || !self.written || self.last_flush.elapsed() >= FLUSH_INTERVAL {
            self.flush();
        }
    }

    /// Writes the table if anything changed since the last write, and once unconditionally so
    /// the file always appears.
    pub fn flush(&mut self) {
        if !self.dirty && self.written {
            return;
        }
        let Some(path) = self.path.clone() else { return };
        let mut out = String::with_capacity(6 * 1024);
        out.push_str("nr\tname\tcount\tok\tfailed\tlast_result\tlast_args\tfirst_caller\tlast_caller\n");
        for (nr, stat) in &self.stats {
            let args: Vec<String> = stat.last_args.iter().map(|v| format!("{v:#x}")).collect();
            let _ = writeln!(
                out,
                "{nr}\t{}\t{}\t{}\t{}\t{}\t{}\t{}\t{}",
                name(*nr),
                stat.count,
                stat.ok,
                stat.failed,
                stat.last_result,
                args.join(","),
                stat.first_caller,
                stat.last_caller
            );
        }
        // Write beside the target and rename over it, so a reader never sees half a table.
        let tmp = path.with_extension("tmp");
        if std::fs::write(&tmp, out.as_bytes()).is_ok() {
            let _ = std::fs::rename(&tmp, &path);
        }
        self.dirty = false;
        self.written = true;
        self.last_flush = Instant::now();
    }
}

/// AArch64 numbers from `asm-generic/unistd.h`. Anything missing prints as `sys_<nr>`, which is
/// still enough to look up in the header.
pub fn name(nr: u32) -> &'static str {
    match nr {
        0 => "io_setup",
        1 => "io_destroy",
        2 => "io_submit",
        3 => "io_cancel",
        4 => "io_getevents",
        5 => "setxattr",
        8 => "getxattr",
        11 => "listxattr",
        14 => "removexattr",
        17 => "getcwd",
        19 => "eventfd2",
        20 => "epoll_create1",
        21 => "epoll_ctl",
        22 => "epoll_pwait",
        23 => "dup",
        24 => "dup3",
        25 => "fcntl",
        26 => "inotify_init1",
        27 => "inotify_add_watch",
        28 => "inotify_rm_watch",
        29 => "ioctl",
        32 => "flock",
        33 => "mknodat",
        34 => "mkdirat",
        35 => "unlinkat",
        36 => "symlinkat",
        37 => "linkat",
        38 => "renameat",
        39 => "umount2",
        43 => "statfs",
        44 => "fstatfs",
        45 => "truncate",
        46 => "ftruncate",
        47 => "fallocate",
        48 => "faccessat",
        49 => "chdir",
        50 => "fchdir",
        51 => "chroot",
        52 => "fchmod",
        53 => "fchmodat",
        54 => "fchownat",
        55 => "fchown",
        56 => "openat",
        57 => "close",
        59 => "pipe2",
        61 => "getdents64",
        62 => "lseek",
        63 => "read",
        64 => "write",
        65 => "readv",
        66 => "writev",
        67 => "pread64",
        68 => "pwrite64",
        69 => "preadv",
        70 => "pwritev",
        71 => "sendfile",
        72 => "pselect6",
        73 => "ppoll",
        74 => "signalfd4",
        75 => "vmsplice",
        76 => "splice",
        77 => "tee",
        78 => "readlinkat",
        79 => "newfstatat",
        80 => "fstat",
        81 => "sync",
        82 => "fsync",
        83 => "fdatasync",
        84 => "sync_file_range",
        85 => "timerfd_create",
        86 => "timerfd_settime",
        87 => "timerfd_gettime",
        88 => "utimensat",
        92 => "personality",
        93 => "exit",
        94 => "exit_group",
        95 => "waitid",
        96 => "set_tid_address",
        97 => "unshare",
        98 => "futex",
        99 => "set_robust_list",
        100 => "get_robust_list",
        101 => "nanosleep",
        102 => "getitimer",
        103 => "setitimer",
        113 => "clock_gettime",
        114 => "clock_getres",
        115 => "clock_nanosleep",
        116 => "syslog",
        117 => "ptrace",
        122 => "sched_setaffinity",
        123 => "sched_getaffinity",
        124 => "sched_yield",
        129 => "kill",
        130 => "tkill",
        131 => "tgkill",
        132 => "sigaltstack",
        133 => "rt_sigsuspend",
        134 => "rt_sigaction",
        135 => "rt_sigprocmask",
        136 => "rt_sigpending",
        137 => "rt_sigtimedwait",
        138 => "rt_sigqueueinfo",
        139 => "rt_sigreturn",
        140 => "setpriority",
        141 => "getpriority",
        153 => "times",
        154 => "setpgid",
        155 => "getpgid",
        156 => "getsid",
        157 => "setsid",
        158 => "getgroups",
        159 => "setgroups",
        160 => "uname",
        161 => "semget",
        162 => "semop",
        163 => "semctl",
        164 => "shmget",
        165 => "getrusage",
        166 => "umask",
        167 => "prctl",
        168 => "getcpu",
        169 => "gettimeofday",
        170 => "settimeofday",
        171 => "adjtimex",
        172 => "getpid",
        173 => "getppid",
        174 => "getuid",
        175 => "geteuid",
        176 => "getgid",
        177 => "getegid",
        178 => "gettid",
        179 => "sysinfo",
        198 => "socket",
        199 => "socketpair",
        200 => "bind",
        201 => "listen",
        202 => "accept",
        203 => "connect",
        204 => "getsockname",
        205 => "getpeername",
        206 => "sendto",
        207 => "recvfrom",
        208 => "setsockopt",
        209 => "getsockopt",
        210 => "shutdown",
        211 => "sendmsg",
        212 => "recvmsg",
        213 => "readahead",
        214 => "brk",
        215 => "munmap",
        216 => "mremap",
        217 => "add_key",
        218 => "request_key",
        219 => "keyctl",
        220 => "clone",
        221 => "execve",
        222 => "mmap",
        223 => "fadvise64",
        224 => "swapon",
        225 => "swapoff",
        226 => "mprotect",
        227 => "msync",
        228 => "mlock",
        229 => "munlock",
        230 => "mlockall",
        231 => "munlockall",
        232 => "mincore",
        233 => "madvise",
        234 => "remap_file_pages",
        240 => "rt_tgsigqueueinfo",
        241 => "perf_event_open",
        242 => "accept4",
        243 => "recvmmsg",
        260 => "wait4",
        261 => "prlimit64",
        262 => "fanotify_init",
        264 => "name_to_handle_at",
        265 => "open_by_handle_at",
        266 => "clock_adjtime",
        267 => "syncfs",
        268 => "setns",
        269 => "sendmmsg",
        270 => "process_vm_readv",
        271 => "process_vm_writev",
        272 => "kcmp",
        273 => "finit_module",
        274 => "sched_setattr",
        275 => "sched_getattr",
        276 => "renameat2",
        277 => "seccomp",
        278 => "getrandom",
        279 => "memfd_create",
        280 => "bpf",
        281 => "execveat",
        282 => "userfaultfd",
        283 => "membarrier",
        284 => "mlock2",
        285 => "copy_file_range",
        286 => "preadv2",
        287 => "pwritev2",
        288 => "pkey_mprotect",
        289 => "pkey_alloc",
        290 => "pkey_free",
        291 => "statx",
        292 => "io_pgetevents",
        293 => "rseq",
        _ => "",
    }
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn counts_and_classifies_results() {
        let mut log = Log::new(Some(std::env::temp_dir().join("apk2win-syscall-log-test.tsv")));
        log.record(63, [0, 0x1000, 16, 0, 0, 0], 16, "libfoo.so+0x10");
        log.record(63, [0, 0x1000, 16, 0, 0, 0], 16, "libbar.so+0x20");
        log.record(56, [0xffff_ff9c, 0, 0, 0, 0, 0], -2, "libfoo.so+0x40");
        let read = &log.stats[&63];
        assert_eq!((read.count, read.ok, read.failed), (2, 2, 0));
        assert_eq!(read.first_caller, "libfoo.so+0x10");
        assert_eq!(read.last_caller, "libbar.so+0x20");
        let open = &log.stats[&56];
        assert_eq!((open.count, open.ok, open.failed), (1, 0, 1));
    }

    #[test]
    fn table_has_a_header_and_one_row_per_number() {
        let dir = std::env::temp_dir();
        let path = dir.join("apk2win-syscall-log-test2.tsv");
        let _ = std::fs::remove_file(&path);
        let mut log = Log::new(Some(path.clone()));
        log.record(63, [0; 6], 4, "a");
        log.record(172, [0; 6], 100, "b");
        log.flush();
        let text = std::fs::read_to_string(&path).unwrap();
        let lines: Vec<&str> = text.lines().collect();
        assert_eq!(lines.len(), 3);
        assert!(lines[0].starts_with("nr\tname\tcount"));
        assert!(lines[1].starts_with("63\tread\t1\t1\t0"));
        assert!(lines[2].starts_with("172\tgetpid\t1\t1\t0"));
        let _ = std::fs::remove_file(&path);
    }
}
