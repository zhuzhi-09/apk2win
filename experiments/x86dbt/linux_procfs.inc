// More of /proc, as programs expect it on any Linux. Included by linux_proc.inc.
//
// Android does not let apps read some of these (they get EACCES from SELinux); here everybody may.

static const char* sysctl_value(const std::string& name) {
    static const std::map<std::string, const char*> v = {
        {"kernel/ostype", "Linux"}, {"kernel/osrelease", "6.6.30-android16-wkernel"}, {"kernel/version", "#1 SMP PREEMPT"}, {"kernel/hostname", "localhost"}, {"kernel/domainname", "localdomain"},
        {"kernel/pid_max", "32768"}, {"kernel/threads-max", "63704"}, {"kernel/randomize_va_space", "2"}, {"kernel/kptr_restrict", "2"}, {"kernel/perf_event_paranoid", "3"}, {"kernel/ngroups_max", "65536"},
        {"kernel/cap_last_cap", "40"}, {"kernel/random/entropy_avail", "256"}, {"kernel/random/poolsize", "256"}, {"kernel/sched_child_runs_first", "0"}, {"kernel/yama/ptrace_scope", "1"},
        {"vm/overcommit_memory", "1"}, {"vm/overcommit_ratio", "50"}, {"vm/max_map_count", "65530"}, {"vm/swappiness", "100"}, {"vm/page-cluster", "0"}, {"vm/mmap_min_addr", "32768"}, {"vm/min_free_kbytes", "11461"},
        {"fs/file-max", "762624"}, {"fs/nr_open", "1048576"}, {"fs/pipe-max-size", "1048576"}, {"fs/inotify/max_user_watches", "65536"}, {"fs/inotify/max_user_instances", "128"},
        {"net/core/somaxconn", "4096"}, {"net/core/rmem_max", "8388608"}, {"net/core/wmem_max", "8388608"}, {"net/ipv4/tcp_rmem", "4096\t131072\t6291456"}, {"net/ipv4/tcp_wmem", "4096\t16384\t4194304"},
        {"net/ipv4/ip_forward", "0"}, {"net/ipv6/conf/all/disable_ipv6", "0"},
    };
    auto it = v.find(name);
    return it == v.end() ? nullptr : it->second;
}
static bool sysctl_dir(const std::string& gp, std::vector<std::string>* names) { // of the names above
    static const char* const all[] = {"fs/file-max", "fs/inotify/max_user_instances", "fs/inotify/max_user_watches", "fs/nr_open", "fs/pipe-max-size", "kernel/cap_last_cap", "kernel/hostname", "kernel/osrelease", "kernel/ostype", "kernel/pid_max", "kernel/random/boot_id",
        "kernel/random/entropy_avail", "kernel/random/poolsize", "kernel/random/uuid", "kernel/randomize_va_space", "kernel/threads-max", "kernel/version", "net/core/rmem_max", "net/core/somaxconn", "net/core/wmem_max", "net/ipv4/ip_forward", "net/ipv4/tcp_rmem", "net/ipv4/tcp_wmem",
        "vm/max_map_count", "vm/min_free_kbytes", "vm/mmap_min_addr", "vm/overcommit_memory", "vm/overcommit_ratio", "vm/page-cluster", "vm/swappiness"};
    std::string p = gp.size() > 10 ? gp.substr(10) + "/" : "", last;
    bool any = false;
    for (const char* n : all) {
        if (strncmp(n, p.c_str(), p.size())) continue;
        std::string rest = n + p.size();
        size_t end = rest.find('/');
        std::string name = rest.substr(0, end);
        if (name != last && names) names->push_back((end == std::string::npos ? "\10" : "\4") + name);
        last = name;
        any = true;
    }
    return any;
}
static bool system_file(const std::string& gp, std::string& out) {
    if (gp.rfind("/proc/", 0) != 0) return false;
    if (gp.rfind("/proc/sys/", 0) == 0) {
        std::string name = gp.substr(10);
        if (name == "kernel/random/uuid") { // another one each time
            u8 r[16];
            random_bytes(r, 16);
            char b[48];
            snprintf(b, sizeof b, "%02x%02x%02x%02x-%02x%02x-4%x%02x-%x%x%02x-%02x%02x%02x%02x%02x%02x\n", r[0], r[1], r[2], r[3], r[4], r[5], r[6] & 15, r[7], 8 | (r[8] & 3), r[8] >> 4, r[9], r[10], r[11], r[12], r[13], r[14], r[15]);
            out = b;
            return true;
        }
        const char* v = sysctl_value(name);
        if (v) out = std::string(v) + "\n";
        return v != nullptr;
    }
    static const std::map<std::string, const char*> more = {{"partitions", "major minor  #blocks  name\n\n"}, {"locks", ""}, {"key-users", ""}, {"buddyinfo", ""}, {"slabinfo", "slabinfo - version: 2.1\n"}, {"kallsyms", ""}, {"cmdline", "androidboot.hardware=x86dbt\n"},
        {"asound/cards", " 0 [Windows        ]: x86dbt - Windows\n                      the sound of Windows\n"}, {"bus/input/devices", "I: Bus=0006 Vendor=0000 Product=0001 Version=0001\nN: Name=\"x86dbt touch\"\nH: Handlers=event0\n\nI: Bus=0006 Vendor=0000 Product=0002 Version=0001\nN: Name=\"x86dbt keys\"\nH: Handlers=event1\n\n"}};
    if (auto it = more.find(gp.substr(6)); it != more.end() && is_android()) { out = it->second; return true; }
    if (gp == "/proc/interrupts" || gp == "/proc/softirqs" || gp == "/proc/schedstat") {
        out = gp == "/proc/schedstat" ? "version 15\n" : "";
        if (gp != "/proc/schedstat") { for (DWORD i = 0; i < cpu_count(); i++) out += "       CPU" + std::to_string(i); out += "\n"; }
        return is_android();
    }
    static const std::map<std::string, const char*> heads = { // tables with nothing in them that is known here
        {"net/tcp", "  sl  local_address rem_address   st tx_queue rx_queue tr tm->when retrnsmt   uid  timeout inode\n"},
        {"net/tcp6", "  sl  local_address                         remote_address                        st tx_queue rx_queue tr tm->when retrnsmt   uid  timeout inode\n"},
        {"net/udp", "   sl  local_address rem_address   st tx_queue rx_queue tr tm->when retrnsmt   uid  timeout inode ref pointer drops\n"},
        {"net/udp6", "  sl  local_address                         remote_address                        st tx_queue rx_queue tr tm->when retrnsmt   uid  timeout inode ref pointer drops\n"},
        {"net/unix", "Num       RefCount Protocol Flags    Type St Inode Path\n"},
        {"net/arp", "IP address       HW type     Flags       HW address            Mask     Device\n"},
        {"net/route", "Iface\tDestination\tGateway \tFlags\tRefCnt\tUse\tMetric\tMask\t\tMTU\tWindow\tIRTT\n"},
        {"net/ipv6_route", ""}, {"net/if_inet6", "00000000000000000000000000000001 01 80 10 80       lo\n"},
        {"net/dev", "Inter-|   Receive                                                |  Transmit\n face |bytes    packets errs drop fifo frame compressed multicast|bytes    packets errs drop fifo colls carrier compressed\n    lo:       0       0    0    0    0     0          0         0        0       0    0    0    0     0       0          0\n"},
        {"devices", "Character devices:\n  1 mem\n  5 /dev/tty\n 10 misc\n 13 input\n136 pts\n226 drm\n\nBlock devices:\n  7 loop\n254 device-mapper\n"},
        {"misc", " 59 binder\n 58 hwbinder\n 57 vndbinder\n237 loop-control\n  1 psaux\n"},
        {"modules", ""}, {"diskstats", ""}, {"tty/drivers", "/dev/tty             /dev/tty        5       0 system:/dev/tty\n/dev/ptmx            /dev/ptmx       5       2 system\npty_slave            /dev/pts      136 0-1048575 pty:slave\n"},
    };
    if (auto it = heads.find(gp.substr(6)); it != heads.end()) { out = it->second; return true; }
    if (gp == "/proc/swaps" || gp == "/proc/vmstat") {
        MEMORYSTATUSEX m{sizeof m};
        GlobalMemoryStatusEx(&m);
        u64 swap = (m.ullTotalPageFile - m.ullTotalPhys) >> 10, avail = std::min<u64>(swap, m.ullAvailPageFile >> 10);
        char b[256];
        if (gp == "/proc/swaps") snprintf(b, sizeof b, "Filename\t\t\t\tType\t\tSize\t\tUsed\t\tPriority\n/dev/block/zram0                        partition\t%llu\t\t%llu\t\t-2\n", (unsigned long long)swap, (unsigned long long)(swap - avail));
        else snprintf(b, sizeof b, "nr_free_pages %llu\nnr_inactive_anon 0\nnr_active_anon 0\nnr_inactive_file 0\nnr_active_file 0\npgpgin 0\npgpgout 0\npswpin 0\npswpout 0\npgfault 0\npgmajfault 0\noom_kill 0\n", (unsigned long long)m.ullAvailPhys >> 12);
        out = b;
        return true;
    }
    return false;
}


// `rest`: behind /proc/<pid>
static bool process_file(ProcSlot* p, const std::string& rest, std::string& out) {
    char b[256];
    if (rest == "/oom_score_adj") out = std::to_string(p->oom_adj) + "\n";
    else if (rest == "/oom_adj") out = std::to_string(p->oom_adj * 17 / 1000) + "\n";
    else if (rest == "/oom_score") out = std::to_string(std::max(0, (int)p->oom_adj)) + "\n";
    else if (rest == "/personality") out = "00000000\n";
    else if (rest == "/wchan") out = "0";
    else if (rest == "/timerslack_ns") out = "50000\n";
    else if (rest == "/loginuid" || rest == "/sessionid") out = "4294967295";
    else if (rest == "/schedstat") out = "0 0 0\n";
    else if (rest == "/cgroup") {
        const char* kind = p->uid[0] >= 10000 ? "apps" : "system";
        snprintf(b, sizeof b, "4:memory:/%s/uid_%u\n3:cpuset:/%s\n2:cpu:/%s\n1:blkio:/\n0::/%s/uid_%u/pid_%d\n", kind, p->uid[0], p->oom_adj ? "background" : "top-app", p->oom_adj ? "background" : "top-app", kind, p->uid[0], p->pid);
        out = is_android() ? b : "0::/\n";
    } else if (rest == "/cpuset") out = is_android() ? p->oom_adj ? "/background\n" : "/top-app\n" : "/\n";
    else if (rest == "/coredump_filter") out = "00000033\n";
    else if (rest == "/clear_refs") out = "";
    else if (rest == "/mountstats") out = "device /dev/root mounted on / with fstype ext4\n";
    else if (rest == "/timens_offsets") out = "monotonic           0         0\nboottime            0         0\n";
    else if (rest == "/stack") out = "";
    else if (rest == "/syscall") out = "running\n";
    else if (rest == "/smaps" || rest == "/smaps_rollup") {
        if (p != g_me) return false;
        std::string maps;
        make_virtual_file("/proc/self/maps", maps);
        out = smaps(maps, rest != "/smaps");
    } else if (starts(rest, "/fdinfo/") && p == g_me) {
        std::lock_guard<std::mutex> lk(g_fd_mu);
        auto it = g_fds.find(atoi(rest.c_str() + 8));
        if (it == g_fds.end()) return false;
        LARGE_INTEGER zero{}, pos{};
        if (it->second.h != INVALID_HANDLE_VALUE && !it->second.is_pipe && !it->second.is_tty) SetFilePointerEx(it->second.h, zero, &pos, FILE_CURRENT);
        snprintf(b, sizeof b, "pos:\t%lld\nflags:\t0%o\nmnt_id:\t21\nino:\t%llu\n", pos.QuadPart, it->second.acc | (it->second.append ? 02000 : 0) | (it->second.nonblock ? 04000 : 0) | (it->second.cloexec ? 02000000 : 0), (unsigned long long)it->second.id);
        out = b;
    } else if (rest == "/sched") {
        ProcUsage u = proc_usage(p);
        double ms = (double)(u.utime + u.stime) / 1e4;
        char text[900];
        snprintf(text, sizeof text, "%s (%d, #threads: %d)\n-------------------------------------------------------------------\nse.exec_start                                :%22.6f\nse.vruntime                                  :%22.6f\nse.sum_exec_runtime                          :%22.6f\nse.nr_migrations                             :%15d\n"
                 "nr_switches                                  :%15d\nnr_voluntary_switches                        :%15d\nnr_involuntary_switches                      :%15d\nse.load.weight                               :        1048576\npolicy                                       :              0\nprio                                         :            120\n",
                 g_sh->names[p - g_sh->procs].comm, p->pid, (int)threads_of(p).size(), (double)GetTickCount64(), ms, ms, 0, 55, 50, 5);
        out = text;    } else if (rest == "/mountinfo") out = is_android() ? "20 0 254:1 / / ro,relatime shared:1 - ext4 /dev/root ro,seclabel\n21 20 254:2 / /data rw,nosuid,nodev,noatime shared:2 - ext4 /dev/block/dm-1 rw,seclabel\n22 20 0:5 / /dev rw,nosuid,relatime shared:3 - tmpfs tmpfs rw,seclabel,mode=755\n23 20 0:4 / /proc rw,relatime shared:4 - proc proc rw,gid=3009\n24 20 0:6 / /sys rw,relatime shared:5 - sysfs sysfs rw,seclabel\n"
                                                          : "20 0 8:1 / / rw,relatime shared:1 - ext4 /dev/root rw\n";
    else if (rest == "/mounts" && is_android()) out = "/dev/root / ext4 ro,seclabel,relatime 0 0\n/dev/block/dm-1 /data ext4 rw,seclabel,nosuid,nodev,noatime 0 0\ntmpfs /dev tmpfs rw,seclabel,nosuid,relatime,mode=755 0 0\nproc /proc proc rw,relatime,gid=3009 0 0\nsysfs /sys sysfs rw,seclabel,relatime 0 0\n";
    else if (rest == "/limits") {
        out = "Limit                     Soft Limit           Hard Limit           Units     \n";
        const char* const rows[][4] = {{"Max cpu time", "unlimited", "unlimited", "seconds"}, {"Max file size", "unlimited", "unlimited", "bytes"}, {"Max data size", "unlimited", "unlimited", "bytes"}, {"Max stack size", "", "unlimited", "bytes"},
            {"Max core file size", "0", "unlimited", "bytes"}, {"Max resident set", "unlimited", "unlimited", "bytes"}, {"Max processes", "31852", "31852", "processes"}, {"Max open files", is_android() ? "32768" : "1024", is_android() ? "32768" : "1048576", "files"},
            {"Max locked memory", is_android() ? "65536" : "67108864", is_android() ? "65536" : "67108864", "bytes"}, {"Max address space", "unlimited", "unlimited", "bytes"}, {"Max file locks", "unlimited", "unlimited", "locks"}, {"Max pending signals", "31852", "31852", "signals"},
            {"Max msgqueue size", "819200", "819200", "bytes"}, {"Max nice priority", "40", "40", ""}, {"Max realtime priority", "0", "0", ""}, {"Max realtime timeout", "unlimited", "unlimited", "us"}};
        for (auto& r : rows) { snprintf(b, sizeof b, "%-25s %-20s %-20s %-10s\n", r[0], *r[1] ? r[1] : std::to_string(g_stack_size).c_str(), r[2], r[3]); out += b; }
    } else if (rest == "/auxv" && p == g_me) out = g_auxv;
    else if (rest == "/environ" && p == g_me && g_env_end > g_args_end) out.assign((const char*)g_args_end, (size_t)(g_env_end - g_args_end));
    else return false;
    return true;
}
static std::string status_rest(ProcSlot* p, int threads, u64 size, u64 rss) { // what /proc/<pid>/status goes on with
    u64 all = (1ull << 41) - 1, caps = p == g_me ? g_caps[0] : p->uid[1] ? 0 : all;
    DWORD cpus = cpu_count();
    char b[900];
    u64 ignored = 0, caught = 0;
    for (int i = 1; i <= 64 && p == g_me; i++) (g_sigactions[i].handler == 1 ? ignored : caught) |= g_sigactions[i].handler ? 1ull << (i - 1) : 0;
    std::string head = "FDSize:\t64\nGroups:\t";
    if (p == g_me) for (u32 g : g_cred.groups) head += std::to_string(g) + " ";
    snprintf(b, sizeof b, "\nVmPeak:\t%8llu kB\nVmSize:\t%8llu kB\nVmLck:\t       0 kB\nVmPin:\t       0 kB\nVmHWM:\t%8llu kB\nVmRSS:\t%8llu kB\nRssAnon:\t%8llu kB\nRssFile:\t       0 kB\nRssShmem:\t       0 kB\nVmSwap:\t       0 kB\nCoreDumping:\t0\nTHP_enabled:\t1\nThreads:\t%d\n",
             size >> 10, size >> 10, rss >> 10, rss >> 10, rss >> 10, threads);
    head += b;
    if (is_android() && p->uid[1] % 100000 >= 10000) all = 0; // Android takes the bounding set from apps, too
    snprintf(b, sizeof b, "SigQ:\t0/31852\nSigPnd:\t%016llx\nShdPnd:\t%016llx\nSigBlk:\t%016llx\nSigIgn:\t%016llx\nSigCgt:\t%016llx\nCapInh:\t0000000000000000\nCapPrm:\t%016llx\nCapEff:\t%016llx\nCapBnd:\t%016llx\nCapAmb:\t0000000000000000\nNoNewPrivs:\t0\nSeccomp:\t0\n"
             "Speculation_Store_Bypass:\tnot vulnerable\nCpus_allowed:\t%llx\nCpus_allowed_list:\t0-%lu\nMems_allowed:\t1\nMems_allowed_list:\t0\nvoluntary_ctxt_switches:\t%d\nnonvoluntary_ctxt_switches:\t%d\n",
             0ull, (unsigned long long)p->pending, (unsigned long long)(p == g_me ? cur_ctx()->sigmask : 0), (unsigned long long)ignored, (unsigned long long)caught, (unsigned long long)caps, (unsigned long long)caps, (unsigned long long)all, (unsigned long long)((1ull << cpus) - 1), cpus - 1, threads * 50, threads * 5);
    return head + b;
}
// Written to: true if that is all there is to do.
static bool write_proc_file(const std::string& path, const std::string& data) {
    std::string rest;
    ProcSlot* p = proc_of(path, &rest);
    if (!p || rest != "/oom_score_adj") return p && (rest == "/timerslack_ns" || rest == "/oom_adj");
    p->oom_adj = std::clamp(atoi(data.c_str()), -1000, 1000);
    return true;
}
