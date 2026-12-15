//! Virtual filesystem over `linux-rootfs/` with virtual symlinks, `/proc`, and `/dev`.

use std::collections::{BTreeSet, HashMap};
use std::fs;
use std::path::PathBuf;
use std::sync::RwLock;

use super::Kernel;

#[derive(Debug, Clone)]
pub enum ResolvedKind {
    /// Real file or directory inside `linux-rootfs/`.
    Host { host_path: PathBuf, guest_path: String },
    /// Recorded symlink (only returned when `follow_final == false` and target is a link).
    Symlink { guest_path: String, target: String },
    /// Virtual `/dev/*` node.
    Dev { guest_path: String, name: String },
    /// Virtual `/proc/*` node.
    Proc { guest_path: String, rel: String },
    /// Virtual `/sys/*` node.
    Sys { guest_path: String, rel: String },
}

pub struct DirEntryItem {
    pub name: String,
    pub d_type: u8,
    pub ino: u64,
}

/// `/proc/mounts` and `/proc/<pid>/mounts` (one static view: no real mounts exist).
const MOUNTS: &[u8] = b"/dev/root / ext4 rw,relatime 0 0\nproc /proc proc rw,nosuid,nodev,noexec,relatime 0 0\nsysfs /sys sysfs rw,nosuid,nodev,noexec,relatime 0 0\ndevtmpfs /dev devtmpfs rw,nosuid,mode=755 0 0\ndevpts /dev/pts devpts rw,nosuid,noexec,relatime,mode=620 0 0\ntmpfs /tmp tmpfs rw,nosuid,nodev 0 0\n";
/// `/proc/<pid>/mountinfo`, the same mounts (read by coreutils `df`).
const MOUNTINFO: &[u8] = b"1 0 254:0 / / rw,relatime - ext4 /dev/root rw\n2 1 0:4 / /proc rw,nosuid,nodev,noexec,relatime - proc proc rw\n3 1 0:5 / /sys rw,nosuid,nodev,noexec,relatime - sysfs sysfs rw\n4 1 0:6 / /dev rw,nosuid - devtmpfs devtmpfs rw,mode=755\n5 4 0:7 / /dev/pts rw,nosuid,noexec,relatime - devpts devpts rw,mode=620\n6 1 0:8 / /tmp rw,nosuid,nodev - tmpfs tmpfs rw\n";

pub const DT_DIR: u8 = 4;
pub const DT_REG: u8 = 8;
pub const DT_LNK: u8 = 10;
pub const DT_CHR: u8 = 2;

pub struct Vfs {
    pub rootfs: PathBuf,
    symlinks_file: PathBuf,
    symlinks: RwLock<HashMap<String, String>>,
}

impl Vfs {
    pub fn new(rootfs: PathBuf) -> Result<Self, String> {
        if !rootfs.is_dir() {
            return Err(format!("rootfs directory not found: {}", rootfs.display()));
        }
        let symlinks_file = rootfs.join(".wkernel-symlinks.tsv");
        let mut map = HashMap::new();
        if symlinks_file.is_file() {
            let content = fs::read_to_string(&symlinks_file)
                .map_err(|e| format!("failed to read {}: {e}", symlinks_file.display()))?;
            for line in content.lines() {
                if let Some((k, v)) = line.split_once('\t') {
                    let k = normalize_lexical(k);
                    map.insert(k, v.to_string());
                }
            }
        }
        Ok(Vfs {
            rootfs,
            symlinks_file,
            symlinks: RwLock::new(map),
        })
    }

    fn save_symlinks(&self, map: &HashMap<String, String>) -> Result<(), i64> {
        let mut keys: Vec<&String> = map.keys().collect();
        keys.sort();
        let mut out = String::new();
        for k in keys {
            out.push_str(k);
            out.push('\t');
            out.push_str(&map[k]);
            out.push('\n');
        }
        fs::write(&self.symlinks_file, out).map_err(|_| -5) // EIO
    }

    pub fn host_path_for(&self, canonical_guest: &str) -> PathBuf {
        let rel = canonical_guest.trim_start_matches('/');
        if rel.is_empty() {
            return self.rootfs.clone();
        }
        let mut pb = self.rootfs.clone();
        for seg in rel.split('/') {
            if !seg.is_empty() {
                pb.push(seg);
            }
        }
        pb
    }

    /// Resolves `raw_path` relative to `base_dir` (which must already be a canonical guest dir).
    pub fn resolve(
        &self,
        base_dir: &str,
        raw_path: &str,
        follow_final: bool,
    ) -> Result<ResolvedKind, i64> {
        if raw_path.is_empty() {
            return Err(-2); // ENOENT
        }
        let trailing_slash = raw_path.len() > 1 && raw_path.ends_with('/');
        let follow = follow_final || trailing_slash;

        let mut work = if raw_path.starts_with('/') {
            raw_path.to_string()
        } else if base_dir == "/" {
            format!("/{raw_path}")
        } else {
            format!("{base_dir}/{raw_path}")
        };

        let symlinks = self.symlinks.read().unwrap();
        let mut hops = 0usize;

        'restart: loop {
            let mut cur = String::from("/");
            let parts: Vec<&str> = work.split('/').filter(|s| !s.is_empty() && *s != ".").collect();
            for (idx, part) in parts.iter().enumerate() {
                if *part == ".." {
                    if let Some(pos) = cur.rfind('/') {
                        if pos == 0 {
                            cur = "/".to_string();
                        } else {
                            cur.truncate(pos);
                        }
                    }
                    continue;
                }
                if cur == "/" {
                    cur.push_str(part);
                } else {
                    cur.push('/');
                    cur.push_str(part);
                }

                let is_last = idx + 1 == parts.len();
                if (!is_last || follow) && symlinks.contains_key(&cur) {
                    hops += 1;
                    if hops > 40 {
                        return Err(-40); // ELOOP
                    }
                    let target = &symlinks[&cur];
                    let expanded = if target.starts_with('/') {
                        target.clone()
                    } else {
                        let parent = parent_of(&cur);
                        if parent == "/" {
                            format!("/{target}")
                        } else {
                            format!("{parent}/{target}")
                        }
                    };
                    if is_last {
                        work = expanded;
                    } else {
                        let rest = parts[idx + 1..].join("/");
                        work = format!("{expanded}/{rest}");
                    }
                    continue 'restart;
                }
                if is_last && !follow {
                    if let Some(target) = symlinks.get(&cur) {
                        return Ok(ResolvedKind::Symlink {
                            guest_path: cur,
                            target: target.clone(),
                        });
                    }
                }
            }

            // Virtual /dev and /proc handling
            if cur == "/dev" || cur.starts_with("/dev/") {
                let name = cur.strip_prefix("/dev").unwrap_or("").trim_start_matches('/').to_string();
                return Ok(ResolvedKind::Dev {
                    guest_path: cur,
                    name,
                });
            }
            if cur == "/proc" || cur.starts_with("/proc/") {
                let rel = cur.strip_prefix("/proc").unwrap_or("").trim_start_matches('/').to_string();
                return Ok(ResolvedKind::Proc {
                    guest_path: cur,
                    rel,
                });
            }
            if cur == "/sys" || cur.starts_with("/sys/") {
                let rel = cur.strip_prefix("/sys").unwrap_or("").trim_start_matches('/').to_string();
                return Ok(ResolvedKind::Sys {
                    guest_path: cur,
                    rel,
                });
            }

            let host_path = self.host_path_for(&cur);
            return Ok(ResolvedKind::Host {
                host_path,
                guest_path: cur,
            });
        }
    }

    pub fn readlink(&self, base_dir: &str, raw_path: &str) -> Result<String, i64> {
        match self.resolve(base_dir, raw_path, false)? {
            ResolvedKind::Symlink { target, .. } => Ok(target),
            ResolvedKind::Proc { rel, .. } => {
                if rel == "self/exe" || rel.ends_with("/exe") {
                    Err(-22) // Handled in syscall with current process info when needed
                } else {
                    Err(-22)
                }
            }
            ResolvedKind::Host { host_path, .. } => {
                if host_path.exists() {
                    Err(-22) // EINVAL: not a symlink
                } else {
                    Err(-2) // ENOENT
                }
            }
            ResolvedKind::Dev { .. } | ResolvedKind::Sys { .. } => Err(-22),
        }
    }

    pub fn add_symlink(&self, link_guest: &str, target: &str) -> Result<(), i64> {
        let mut map = self.symlinks.write().unwrap();
        map.insert(link_guest.to_string(), target.to_string());
        self.save_symlinks(&map)
    }

    pub fn remove_symlink(&self, link_guest: &str) -> bool {
        let mut map = self.symlinks.write().unwrap();
        if map.remove(link_guest).is_some() {
            let _ = self.save_symlinks(&map);
            true
        } else {
            false
        }
    }

    pub fn has_symlink(&self, guest: &str) -> bool {
        self.symlinks.read().unwrap().contains_key(guest)
    }

    pub fn list_dir(&self, guest_dir: &str, kernel: &Kernel, cur_pid: i32) -> Result<Vec<DirEntryItem>, i64> {
        let mut entries = Vec::new();
        let mut seen = BTreeSet::new();

        let add = |entries: &mut Vec<DirEntryItem>, seen: &mut BTreeSet<String>, name: String, d_type: u8| {
            if seen.insert(name.clone()) {
                let ino = fnv1a_64(&format!("{guest_dir}/{name}"));
                entries.push(DirEntryItem { name, d_type, ino });
            }
        };

        add(&mut entries, &mut seen, ".".to_string(), DT_DIR);
        add(&mut entries, &mut seen, "..".to_string(), DT_DIR);

        if guest_dir == "/proc" {
            for name in ["self", "version", "cpuinfo", "meminfo", "uptime", "mounts", "filesystems", "stat"] {
                let dt = if name == "self" { DT_LNK } else { DT_REG };
                add(&mut entries, &mut seen, name.to_string(), dt);
            }
            let procs = kernel.procs.lock().unwrap();
            if !procs.contains_key(&1) {
                add(&mut entries, &mut seen, "1".to_string(), DT_DIR);
            }
            for (&pid, rec) in procs.iter() {
                if rec.exited.is_none() {
                    add(&mut entries, &mut seen, pid.to_string(), DT_DIR);
                }
            }
            return Ok(entries);
        }

        if let Some(pid_str) = guest_dir.strip_prefix("/proc/") {
            let pid_str = pid_str.trim_end_matches('/');
            let target_pid = if pid_str == "self" {
                Some(cur_pid)
            } else if let Ok(p) = pid_str.parse::<i32>() {
                Some(p)
            } else {
                None
            };
            if let Some(p) = target_pid {
                let procs = kernel.procs.lock().unwrap();
                if p == 1 || procs.contains_key(&p) {
                    for name in ["maps", "cmdline", "comm", "exe", "stat", "status", "fd", "mounts", "mountinfo"] {
                        let dt = if name == "exe" {
                            DT_LNK
                        } else if name == "fd" {
                            DT_DIR
                        } else {
                            DT_REG
                        };
                        add(&mut entries, &mut seen, name.to_string(), dt);
                    }
                    return Ok(entries);
                }
            }
            if let Some(pid_part) = pid_str.strip_suffix("/fd") {
                let p = if pid_part == "self" {
                    cur_pid
                } else {
                    pid_part.parse::<i32>().unwrap_or(-1)
                };
                let procs = kernel.procs.lock().unwrap();
                if let Some(rec) = procs.get(&p) {
                    let fds = rec.fd_snapshot.lock().unwrap();
                    for (fd_num, _) in fds.iter() {
                        add(&mut entries, &mut seen, fd_num.to_string(), DT_LNK);
                    }
                    return Ok(entries);
                }
            }
            return Err(-2);
        }

        if guest_dir == "/dev" {
            for (name, dt) in [
                ("null", DT_CHR),
                ("zero", DT_CHR),
                ("urandom", DT_CHR),
                ("random", DT_CHR),
                ("tty", DT_CHR),
                ("console", DT_CHR),
                ("ashmem", DT_CHR),
                ("binder", DT_CHR),
                ("vndbinder", DT_CHR),
                ("hwbinder", DT_CHR),
                ("wkfb", DT_CHR),
                ("__properties__", DT_REG),
                ("stdin", DT_LNK),
                ("stdout", DT_LNK),
                ("stderr", DT_LNK),
                ("fd", DT_LNK),
            ] {
                add(&mut entries, &mut seen, name.to_string(), dt);
            }
            return Ok(entries);
        }

        if guest_dir == "/sys" || guest_dir.starts_with("/sys/") {
            let rel = guest_dir.strip_prefix("/sys").unwrap_or("").trim_matches('/');
            let sys_entries: Vec<(&str, u8)> = match rel {
                "" => vec![("devices", DT_DIR), ("firmware", DT_DIR), ("fs", DT_DIR)],
                "fs" => vec![("selinux", DT_DIR)],
                "fs/selinux" => vec![("status", DT_REG), ("enforce", DT_REG), ("deny_unknown", DT_REG)],
                "firmware" => vec![("devicetree", DT_DIR)],
                "firmware/devicetree" => vec![("base", DT_DIR)],
                "firmware/devicetree/base" => vec![("model", DT_REG)],
                "devices" => vec![("system", DT_DIR), ("virtual", DT_DIR)],
                "devices/virtual" => vec![("dmi", DT_DIR)],
                "devices/virtual/dmi" => vec![("id", DT_DIR)],
                "devices/virtual/dmi/id" => vec![("product_name", DT_REG), ("sys_vendor", DT_REG)],
                "devices/system" => vec![("cpu", DT_DIR)],
                "devices/system/cpu" => vec![
                    ("present", DT_REG),
                    ("online", DT_REG),
                    ("possible", DT_REG),
                    ("cpu0", DT_DIR),
                    ("cpu1", DT_DIR),
                    ("cpu2", DT_DIR),
                    ("cpu3", DT_DIR),
                ],
                "devices/system/cpu/cpu0"
                | "devices/system/cpu/cpu1"
                | "devices/system/cpu/cpu2"
                | "devices/system/cpu/cpu3" => vec![("online", DT_REG), ("cpufreq", DT_DIR)],
                "devices/system/cpu/cpu0/cpufreq"
                | "devices/system/cpu/cpu1/cpufreq"
                | "devices/system/cpu/cpu2/cpufreq"
                | "devices/system/cpu/cpu3/cpufreq" => {
                    vec![("scaling_max_freq", DT_REG), ("cpuinfo_max_freq", DT_REG)]
                }
                _ => return Err(-2),
            };
            for (name, dt) in sys_entries {
                add(&mut entries, &mut seen, name.to_string(), dt);
            }
            return Ok(entries);
        }

        let host_dir = self.host_path_for(guest_dir);
        let rd = fs::read_dir(&host_dir).map_err(io_to_errno)?;
        for item in rd.flatten() {
            let name = item.file_name().to_string_lossy().into_owned();
            if name == ".wkernel-symlinks.tsv" || name == "_tmp.tar.gz" {
                continue;
            }
            let dt = match item.file_type() {
                Ok(ft) if ft.is_dir() => DT_DIR,
                _ => DT_REG,
            };
            add(&mut entries, &mut seen, name, dt);
        }

        let symlinks = self.symlinks.read().unwrap();
        let prefix = if guest_dir == "/" {
            "/".to_string()
        } else {
            format!("{guest_dir}/")
        };
        for k in symlinks.keys() {
            if let Some(rest) = k.strip_prefix(&prefix) {
                if !rest.is_empty() && !rest.contains('/') {
                    add(&mut entries, &mut seen, rest.to_string(), DT_LNK);
                }
            }
        }

        Ok(entries)
    }

    pub fn read_proc_file(&self, rel: &str, kernel: &Kernel, cur_pid: i32) -> Option<Vec<u8>> {
        match rel {
            "version" => {
                return Some(
                    b"Linux version 6.6.0-wkernel (wkernel@apk2win) (aarch64-alpine-linux-musl-gcc) #1 SMP PREEMPT\n"
                        .to_vec(),
                );
            }
            "cpuinfo" => {
                let mut out = String::new();
                for cpu in 0..4 {
                    out.push_str(&format!(
                        "processor\t: {cpu}\nBogoMIPS\t: 48.00\nFeatures\t: fp asimd evtstrm aes pmull sha1 sha2 crc32 atomics\nCPU implementer\t: 0x41\nCPU architecture: 8\nCPU variant\t: 0x1\nCPU part\t: 0xd0c\nCPU revision\t: 1\n\n"
                    ));
                }
                return Some(out.into_bytes());
            }
            "meminfo" => {
                return Some(
                    b"MemTotal:        8388608 kB\nMemFree:         6291456 kB\nMemAvailable:    6291456 kB\nBuffers:          131072 kB\nCached:           524288 kB\nSwapTotal:             0 kB\nSwapFree:              0 kB\n"
                        .to_vec(),
                );
            }
            "uptime" => {
                let secs = kernel.boot_time.elapsed().as_secs_f64();
                return Some(format!("{secs:.2} {secs:.2}\n").into_bytes());
            }
            "mounts" => return Some(MOUNTS.to_vec()),
            "filesystems" => {
                return Some(b"nodev\tproc\nnodev\ttmpfs\nnodev\tdevtmpfs\n\text4\n".to_vec());
            }
            "stat" => {
                return Some(
                    b"cpu  100 0 50 10000 0 0 0 0 0 0\ncpu0 25 0 12 2500 0 0 0 0 0 0\ncpu1 25 0 12 2500 0 0 0 0 0 0\ncpu2 25 0 13 2500 0 0 0 0 0 0\ncpu3 25 0 13 2500 0 0 0 0 0 0\nintr 1000\nctxt 5000\nbtime 1700000000\nprocesses 10\nprocs_running 1\nprocs_blocked 0\n"
                        .to_vec(),
                );
            }
            "sys/kernel/random/boot_id" => {
                return Some(b"00000000-0000-4000-8000-000000000001\n".to_vec());
            }
            _ => {}
        }

        let (pid_part, leaf) = rel.split_once('/')?;
        if pid_part == "1" && !kernel.procs.lock().unwrap().contains_key(&1) {
            // Android's init on an Android rootfs; a plain distro shows a generic init.
            let android = self.rootfs.join("system").join("bin").join("init").exists();
            return match leaf {
                "cmdline" if android => Some(b"/system/bin/init\0second_stage\0".to_vec()),
                "cmdline" => Some(b"/sbin/init\0".to_vec()),
                "mounts" => Some(MOUNTS.to_vec()),
                "mountinfo" => Some(MOUNTINFO.to_vec()),
                "comm" => Some(b"init\n".to_vec()),
                "attr/current" => Some(b"u:r:init:s0\0".to_vec()),
                "maps" => Some(Vec::new()),
                "stat" => Some(
                    b"1 (init) S 0 1 1 0 -1 4194304 0 0 0 0 0 0 0 0 20 0 1 0 1 0 0 18446744073709551615 0 0 0 0 0 0 0 0 0 0 0 0 0 17 0 0 0 0 0 0\n"
                        .to_vec(),
                ),
                "status" => Some(
                    b"Name:\tinit\nState:\tS (sleeping)\nTgid:\t1\nPid:\t1\nPPid:\t0\nTracerPid:\t0\nUid:\t0\t0\t0\t0\nGid:\t0\t0\t0\t0\nThreads:\t1\n"
                        .to_vec(),
                ),
                _ => None,
            };
        }
        let target_pid = if pid_part == "self" || pid_part == "thread-self" {
            cur_pid
        } else {
            kernel.pid_from_view(cur_pid, pid_part.parse::<i32>().ok()?)?
        };
        let (rec_pid, rec_ppid, rec_pgid, rec_comm, rec_cmdline, maps_snap, live) = {
            let procs = kernel.procs.lock().unwrap();
            let rec = procs.get(&target_pid)?;
            (
                rec.pid,
                rec.ppid,
                rec.pgid,
                rec.comm.clone(),
                rec.cmdline.clone(),
                rec.maps_snapshot.clone(),
                rec.live_proc.as_ref().and_then(|w| w.upgrade()),
            )
        };
        match leaf {
            "mounts" => Some(MOUNTS.to_vec()),
            "mountinfo" => Some(MOUNTINFO.to_vec()),
            "maps" => {
                let s = maps_snap.lock().unwrap().clone();
                Some(s.into_bytes())
            }
            "cmdline" => {
                if let Some(p) = live {
                    let (arg_start, arg_end) = *p.arg_range.lock().unwrap();
                    if arg_start != 0 && arg_end > arg_start {
                        let len = (arg_end - arg_start).min(64 * 1024) as usize;
                        let space = p.vm.lock().unwrap().space.clone();
                        if let Ok(mut b) = space.read_vec(arg_start, len) {
                            while b.len() > 1 && b[b.len() - 1] == 0 && b[b.len() - 2] == 0 {
                                b.pop();
                            }
                            if !b.is_empty() && b[0] != 0 {
                                if *b.last().unwrap() != 0 {
                                    b.push(0);
                                }
                                return Some(b);
                            }
                        }
                    }
                }
                let mut b = Vec::new();
                for arg in &rec_cmdline {
                    b.extend_from_slice(arg.as_bytes());
                    b.push(0);
                }
                Some(b)
            }
            "comm" => Some(format!("{rec_comm}\n").into_bytes()),
            // SELinux context (`getcon`/`getpidcon`); see the selinuxfs in `read_sys_file`.
            "attr/current" => Some(
                match rec_comm.as_str() {
                    "servicemanager" => "u:r:servicemanager:s0\0",
                    _ => "u:r:su:s0\0",
                }
                .as_bytes()
                .to_vec(),
            ),
            "stat" => {
                let threads = live
                    .as_ref()
                    .map(|p| p.threads.lock().unwrap().len().max(1))
                    .unwrap_or(1);
                Some(
                    format!(
                        "{rec_pid} ({rec_comm}) R {rec_ppid} {rec_pgid} {rec_pgid} 0 -1 4194304 0 0 0 0 0 0 0 0 20 0 {threads} 0 100 0 0 18446744073709551615 4194304 4194304 16911368192 0 0 0 0 0 0 0 0 0 17 0 0 0 0 0 0\n"
                    )
                    .into_bytes(),
                )
            }
            "status" => {
                let (uid, gid, threads) = if let Some(p) = live {
                    let c = *p.cred.lock().unwrap();
                    let n = p.threads.lock().unwrap().len().max(1);
                    (c.uid, c.gid, n)
                } else {
                    ([0, 0, 0], [0, 0, 0], 1)
                };
                Some(
                    format!(
                        "Name:\t{rec_comm}\nState:\tR (running)\nTgid:\t{rec_pid}\nPid:\t{rec_pid}\nPPid:\t{rec_ppid}\nTracerPid:\t0\nUid:\t{}\t{}\t{}\t{}\nGid:\t{}\t{}\t{}\t{}\nThreads:\t{threads}\n",
                        uid[0], uid[1], uid[2], uid[1],
                        gid[0], gid[1], gid[2], gid[1],
                    )
                    .into_bytes(),
                )
            }
            _ => None,
        }
    }

    pub fn read_sys_file(&self, rel: &str) -> Option<Vec<u8>> {
        match rel {
            // A permissive selinuxfs: enough for libselinux to consider SELinux enabled
            // (servicemanager CHECKs `selinux_status_open`), while `deny_unknown = 0`
            // and the absent `class/` directory make every access check pass.
            "fs/selinux/status" => {
                // struct selinux_status_t { version, sequence, enforcing, policyload, deny_unknown }
                let mut page = vec![0u8; 4096];
                page[0..4].copy_from_slice(&1u32.to_le_bytes());
                Some(page)
            }
            "fs/selinux/enforce" | "fs/selinux/deny_unknown" => Some(b"0".to_vec()),
            "firmware/devicetree/base/model" => {
                Some(b"apk2win wkernel (Zero-Virtualization ARM64 on Windows)\0".to_vec())
            }
            "devices/virtual/dmi/id/product_name" => {
                Some(b"apk2win wkernel (Zero-Virtualization ARM64 on Windows)\n".to_vec())
            }
            "devices/virtual/dmi/id/sys_vendor" => Some(b"apk2win\n".to_vec()),
            "devices/system/cpu/present"
            | "devices/system/cpu/online"
            | "devices/system/cpu/possible" => Some(b"0-3\n".to_vec()),
            "devices/system/cpu/cpu0/online"
            | "devices/system/cpu/cpu1/online"
            | "devices/system/cpu/cpu2/online"
            | "devices/system/cpu/cpu3/online" => Some(b"1\n".to_vec()),
            "devices/system/cpu/cpu0/cpufreq/scaling_max_freq"
            | "devices/system/cpu/cpu0/cpufreq/cpuinfo_max_freq"
            | "devices/system/cpu/cpu1/cpufreq/scaling_max_freq"
            | "devices/system/cpu/cpu1/cpufreq/cpuinfo_max_freq"
            | "devices/system/cpu/cpu2/cpufreq/scaling_max_freq"
            | "devices/system/cpu/cpu2/cpufreq/cpuinfo_max_freq"
            | "devices/system/cpu/cpu3/cpufreq/scaling_max_freq"
            | "devices/system/cpu/cpu3/cpufreq/cpuinfo_max_freq" => Some(b"2400000\n".to_vec()),
            _ => None,
        }
    }

    pub fn is_sys_dir(&self, rel: &str) -> bool {
        matches!(
            rel,
            "" | "firmware"
                | "fs"
                | "fs/selinux"
                | "firmware/devicetree"
                | "firmware/devicetree/base"
                | "devices"
                | "devices/virtual"
                | "devices/virtual/dmi"
                | "devices/virtual/dmi/id"
                | "devices/system"
                | "devices/system/cpu"
                | "devices/system/cpu/cpu0"
                | "devices/system/cpu/cpu0/cpufreq"
                | "devices/system/cpu/cpu1"
                | "devices/system/cpu/cpu1/cpufreq"
                | "devices/system/cpu/cpu2"
                | "devices/system/cpu/cpu2/cpufreq"
                | "devices/system/cpu/cpu3"
                | "devices/system/cpu/cpu3/cpufreq"
        )
    }
}

pub fn normalize_lexical(path: &str) -> String {
    let mut parts: Vec<&str> = Vec::new();
    for seg in path.split('/') {
        match seg {
            "" | "." => {}
            ".." => {
                parts.pop();
            }
            s => parts.push(s),
        }
    }
    if parts.is_empty() {
        "/".to_string()
    } else {
        format!("/{}", parts.join("/"))
    }
}

pub fn parent_of(path: &str) -> String {
    let p = path.trim_end_matches('/');
    if let Some(idx) = p.rfind('/') {
        if idx == 0 {
            "/".to_string()
        } else {
            p[..idx].to_string()
        }
    } else {
        "/".to_string()
    }
}

pub fn fnv1a_64(s: &str) -> u64 {
    let mut h: u64 = 0xcbf2_9ce4_8422_2325;
    for b in s.as_bytes() {
        h ^= *b as u64;
        h = h.wrapping_mul(0x0100_0000_01b3);
    }
    if h == 0 { 1 } else { h }
}

pub fn io_to_errno(e: std::io::Error) -> i64 {
    use std::io::ErrorKind::*;
    match e.kind() {
        NotFound => -2,          // ENOENT
        PermissionDenied => -13, // EACCES
        AlreadyExists => -17,    // EEXIST
        InvalidInput => -22,     // EINVAL
        BrokenPipe => -32,       // EPIPE
        WouldBlock => -11,       // EAGAIN
        _ => match e.raw_os_error() {
            Some(2 | 3) => -2,     // ENOENT
            Some(5) => -13,        // EACCES
            Some(80 | 183) => -17, // EEXIST
            Some(145) => -39,      // ENOTEMPTY
            _ => -5,               // EIO
        },
    }
}
