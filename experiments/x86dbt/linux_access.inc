// What an Android app may see of the system. On a phone SELinux decides this; the rules here are what a real
// device (Android 16) answers to an app, taken with tools/probe/access.sh. Programs of the system see everything.
// Also /sys as far as there is something to say about this computer. Included by linux_proc.inc.

// As there, it is the label that counts: the zygote's child still has the zygote's rights when it already has the
// app's user, and the apps of the system (launcher, status bar) have labels, and rights, of their own.
static bool g_untrusted = false; // this process is an ordinary app
static bool is_app() { return g_untrusted; }
static void set_label(const char* text, size_t n) {
    char* l = g_sh->names[g_me - g_sh->procs].label;
    n = std::min<size_t>(n, 87);
    memcpy(l, text, n);
    l[n] = 0;
    g_untrusted = !strncmp(l, "u:r:untrusted_app", 17) || !strncmp(l, "u:r:isolated_app", 16) || !strncmp(l, "u:r:ephemeral_app", 17);
}
static bool sees_all_processes() { // group readproc
    return !is_app() || std::find(g_cred.groups.begin(), g_cred.groups.end(), 3009u) != g_cred.groups.end();
}
enum Access { SEE = 1, LIST = 2, READ = 4 }; // stat, list a directory, open a file
static bool starts(const std::string& s, const char* with) { return s.compare(0, strlen(with), with) == 0; }

// 0, or the error an app gets.
static long long app_denied(const std::string& path, int what) {
    if (!is_app()) return 0;
    std::string gp = path, rest;
    if (starts(gp, "/proc/")) {
        size_t end = std::min(gp.find('/', 6), gp.size());
        std::string id = gp.substr(6, end - 6);
        rest = gp.substr(end);
        if (!id.empty() && id.find_first_not_of("0123456789") == std::string::npos && id.size() < 10) {
            ProcSlot* p = find_proc(atoi(id.c_str()));
            if (p && p->uid[0] != g_cred.uid[0] && !sees_all_processes()) return -2; // hidepid=2
            id = "self";
        }
        if (id == "self") {
            if (starts(rest, "/net/")) return -13;
            if (rest == "/clear_refs" || rest == "/stack") return what & READ ? -13 : 0;
            if (rest == "/root") return what & LIST ? -13 : 0;
            return 0;
        }
        if (id == "net") return rest.empty() ? 0 : -13;
        if (id == "sys") {
            if (rest.empty() || starts(rest, "/kernel/random")) return 0;
            static const std::set<std::string> dirs = {"/fs", "/kernel", "/vm", "/net", "/kernel/random", "/net/core", "/net/ipv4", "/net/ipv6", "/fs/inotify"};
            return dirs.count(rest) ? 0 : -13;
        }
        static const std::set<std::string> open = {"cpuinfo", "meminfo", "mounts", "bus", "thread-self", "fs", "irq", "tty"};
        if (id == "asound") return rest.empty() && !(what & LIST) ? 0 : -13;
        return open.count(id) && (rest.empty() || id == "thread-self") ? 0 : -13;
    }
    static const std::set<std::string> unseen = {"/cache", "/data/media", "/data/anr", "/data/tombstones", "/data_mirror", "/dev/block", "/dev/fuse", "/dev/kmsg", "/dev/uinput", "/init", "/init.environ.rc",
        "/linkerconfig", "/metadata", "/mnt/user/0", "/mnt/media_rw", "/postinstall", "/system/bin/init", "/vendor/build.prop"};
    if (unseen.count(gp) || starts(gp, "/dev/block/") || starts(gp, "/dev/input") || (starts(gp, "/dev/socket/") && !(what & READ)) || starts(gp, "/sys/class/net/") || starts(gp, "/sys/class/power_supply/") ||
        starts(gp, "/sys/fs/cgroup/") || starts(gp, "/sys/kernel/tracing/") || starts(gp, "/mnt/media_rw/")) return -13;
    if (starts(gp, "/dev/cpuset/") || starts(gp, "/dev/cpuctl/") || starts(gp, "/dev/memcg/") || starts(gp, "/dev/blkio/")) {
        static const std::set<std::string> groups = {"/dev/cpuset/top-app", "/dev/cpuset/background", "/dev/cpuset/foreground", "/dev/cpuset/system-background", "/dev/cpuset/restricted"};
        return groups.count(gp) && !(what & LIST) ? 0 : -13;
    }
    if (what & READ) {
        static const std::set<std::string> closed = {"/system/build.prop", "/dev/vndbinder", "/dev/tun"};
        if (closed.count(gp) || starts(gp, "/sys/fs/selinux/")) return -13;
    }
    if (what & LIST) {
        static const std::set<std::string> closed = {"/", "/apex", "/config", "/data", "/data/app", "/data/data", "/data/local", "/data/local/tmp", "/data/misc", "/data/system", "/data/user", "/data/user/0", "/data/user_de",
            "/data/user_de/0", "/data/dalvik-cache", "/dev", "/dev/__properties__", "/dev/binderfs", "/dev/cpuctl", "/dev/cpuset", "/dev/dri", "/dev/memcg", "/dev/blkio", "/dev/pts", "/mnt/user", "/product/bin", "/storage",
            "/storage/emulated", "/sys", "/sys/block", "/sys/bus", "/sys/class", "/sys/devices", "/sys/devices/system", "/sys/devices/virtual", "/sys/firmware", "/sys/fs", "/sys/kernel", "/sys/kernel/debug", "/sys/kernel/tracing",
            "/sys/module", "/sys/power", "/system/bin", "/system/xbin", "/tmp", "/vendor/bin"};
        if (closed.count(gp) || starts(gp, "/sys/fs/") || (starts(gp, "/sys/class/") && gp != "/sys/class/thermal")) return -13;
    }
    return 0;
}

// ---- /sys ----
static const std::map<std::string, std::string>& sys_files() { // path -> content; made anew every now and then
    static std::mutex mu;
    static std::map<std::string, std::string> kept[2]; // the one before stays for who is still reading it
    static u64 when = 0;
    static int now = 0;
    std::lock_guard<std::mutex> lk(mu);
    if (when && GetTickCount64() - when < 1000) return kept[now];
    when = GetTickCount64();
    now ^= 1;
    auto& f = kept[now];
    f.clear();
    DWORD cpus = cpu_count();
    std::string all = "0-" + std::to_string(cpus - 1) + "\n", cpu = "/sys/devices/system/cpu";
    f[cpu + "/online"] = f[cpu + "/possible"] = f[cpu + "/present"] = all;
    f[cpu + "/offline"] = f[cpu + "/isolated"] = "\n";
    f[cpu + "/kernel_max"] = "31\n";
    struct Power { ULONG number, max, now, limit, idle_max, idle; }; // PROCESSOR_POWER_INFORMATION, MHz
    std::vector<Power> mhz(std::max<DWORD>(cpus, GetActiveProcessorCount(ALL_PROCESSOR_GROUPS)));
    typedef LONG(WINAPI* Info)(int, void*, ULONG, void*, ULONG);
    static HMODULE lib = LoadLibraryExA("powrprof.dll", nullptr, LOAD_LIBRARY_SEARCH_SYSTEM32);
    static auto info = lib ? (Info)GetProcAddress(lib, "CallNtPowerInformation") : nullptr;
    bool known = info && !info(11 /* ProcessorInformation */, nullptr, 0, mhz.data(), (ULONG)(mhz.size() * sizeof(Power)));
    for (DWORD i = 0; i < cpus; i++) {
        std::string c = cpu + "/cpu" + std::to_string(i);
        f[c + "/online"] = "1\n";
        f[c + "/cpu_capacity"] = "1024\n";
        f[c + "/topology/core_id"] = std::to_string(i) + "\n";
        f[c + "/topology/physical_package_id"] = f[c + "/topology/cluster_id"] = "0\n";
        f[c + "/topology/core_siblings_list"] = f[c + "/topology/package_cpus_list"] = f[c + "/topology/cluster_cpus_list"] = all;
        f[c + "/topology/thread_siblings_list"] = f[c + "/topology/core_cpus_list"] = std::to_string(i) + "\n";
        if (!known || !mhz[i].max) continue;
        std::string q = c + "/cpufreq", top = std::to_string(mhz[i].max * 1000) + "\n";
        f[q + "/cpuinfo_max_freq"] = f[q + "/scaling_max_freq"] = f[q + "/scaling_available_frequencies"] = top;
        f[q + "/cpuinfo_min_freq"] = f[q + "/scaling_min_freq"] = std::to_string(std::min<ULONG>(mhz[i].now, mhz[i].max) * 1000) + "\n";
        f[q + "/scaling_cur_freq"] = std::to_string(mhz[i].now * 1000) + "\n";
        f[q + "/scaling_governor"] = f[q + "/scaling_available_governors"] = "schedutil\n";
        f[q + "/affected_cpus"] = f[q + "/related_cpus"] = std::to_string(i) + "\n";
    }
    if (!is_android()) return f;
    for (const char* n : {"lo", "eth0"}) {
        bool lo = !strcmp(n, "lo");
        if (!lo && !g_net_ip) continue;
        std::string d = std::string("/sys/class/net/") + n;
        f[d + "/address"] = lo ? "00:00:00:00:00:00\n" : "02:00:00:00:00:00\n"; // what Android tells apps for every device
        f[d + "/mtu"] = lo ? "65536\n" : "1500\n";
        f[d + "/operstate"] = lo ? "unknown\n" : "up\n";
        f[d + "/carrier"] = "1\n";
        f[d + "/ifindex"] = lo ? "1\n" : "2\n";
        f[d + "/type"] = lo ? "772\n" : "1\n";
        f[d + "/flags"] = lo ? "0x9\n" : "0x1003\n";
    }
    SYSTEM_POWER_STATUS ps{};
    if (GetSystemPowerStatus(&ps)) {
        std::string d = "/sys/class/power_supply";
        f[d + "/ac/type"] = "Mains\n";
        f[d + "/ac/online"] = ps.ACLineStatus == 0 ? "0\n" : "1\n";
        if (!(ps.BatteryFlag & 128) && ps.BatteryLifePercent <= 100) {
            f[d + "/battery/type"] = "Battery\n";
            f[d + "/battery/present"] = "1\n";
            f[d + "/battery/capacity"] = std::to_string(ps.BatteryLifePercent) + "\n";
            f[d + "/battery/status"] = ps.BatteryFlag & 8 ? "Charging\n" : ps.ACLineStatus == 1 ? "Full\n" : "Discharging\n";
            f[d + "/battery/health"] = "Good\n";
        }
    }
    f["/sys/kernel/mm/transparent_hugepage/enabled"] = "always [madvise] never\n";
    return f;
}
static bool sys_file(const std::string& gp, std::string* out) {
    if (!starts(gp, "/sys/")) return false;
    auto& f = sys_files();
    auto it = f.find(gp);
    if (it == f.end()) return false;
    if (out) *out = it->second;
    return true;
}
static bool sys_dir(const std::string& gp, std::vector<std::string>* names) { // names with their d_type in front
    if (!starts(gp, "/sys/devices/system/cpu") && !starts(gp, "/sys/class/net") && !starts(gp, "/sys/class/power_supply") && !starts(gp, "/sys/kernel/mm")) return false;
    auto& f = sys_files();
    std::string p = gp + "/", last;
    bool any = false;
    for (auto it = f.lower_bound(p); it != f.end() && !it->first.compare(0, p.size(), p); ++it) {
        any = true;
        size_t end = it->first.find('/', p.size());
        std::string n = it->first.substr(p.size(), end - p.size());
        if (n != last && names) names->push_back((end == std::string::npos ? "\10" : "\4") + n);
        last = n;
    }
    return any;
}

// ---- More of /proc/<pid> ----
static const char* proc_label(const std::string& gp) {
    std::string rest;
    ProcSlot* p = proc_of(gp, &rest);
    return p ? g_sh->names[p - g_sh->procs].label : "";
}
static std::string map_name(const SimpleVma& v) { char b[40]; snprintf(b, sizeof b, "%llx-%llx", (unsigned long long)v.start, (unsigned long long)v.end); return b; }
// /proc/self/map_files has a link for every line of maps with a file. Those of others only the others know.
static bool map_file(const std::string& name, std::string* target, u64* prot) {
    std::lock_guard<std::mutex> lk(g_vm_mu);
    for (const SimpleVma& v : g_simple_vmas) if (v.ino && map_name(v) == name) { if (target) *target = v.label; if (prot) *prot = v.prot; return true; }
    return false;
}
static bool proc_link(ProcSlot* p, const std::string& rest, std::string* target) { // links that are not followed by name
    if (starts(rest, "/map_files/")) return p == g_me && map_file(rest.substr(11), target, nullptr);
    if (starts(rest, "/ns/")) {
        static const std::map<std::string, u32> ns = {{"cgroup", 4026531835}, {"mnt", 4026531841}, {"net", 4026531840}, {"time", 4026531834}, {"uts", 4026531838}};
        auto it = ns.find(rest.substr(4));
        if (it == ns.end()) return false;
        if (target) *target = it->first + ":[" + std::to_string(it->second) + "]";
        return true;
    }
    if (rest == "/root") { if (target) *target = "/"; return true; }
    if (rest == "/cwd" && p == g_me) { if (target) *target = g_cwd; return true; }
    if (rest == "/exe") { if (target) *target = g_sh->names[p - g_sh->procs].exe; return true; }
    return false;
}
static u64 resident(u64 at, u64 end) { // bytes that are in memory
    static thread_local std::vector<PSAPI_WORKING_SET_EX_INFORMATION> q;
    u64 n = 0;
    while (at < end) {
        MEMORY_BASIC_INFORMATION mi;
        if (!VirtualQuery((void*)at, &mi, sizeof mi)) break;
        u64 to = std::min<u64>(end, (u64)mi.BaseAddress + mi.RegionSize);
        if (mi.State == MEM_COMMIT) while (at < to) {
            size_t k = (size_t)std::min<u64>((to - at) >> 12, 4096);
            if (!k) break;
            q.resize(k);
            for (size_t i = 0; i < k; i++) q[i].VirtualAddress = (void*)(at + i * 4096);
            if (!K32QueryWorkingSetEx(GetCurrentProcess(), q.data(), (DWORD)(k * sizeof q[0]))) break;
            for (size_t i = 0; i < k; i++) n += q[i].VirtualAttributes.Valid ? 4096 : 0;
            at += k * 4096;
        }
        at = to;
    }
    return n;
}
static std::string smaps(const std::string& maps, bool rollup) {
    std::string out, line;
    std::istringstream in(maps);
    u64 rss_all = 0, anon_all = 0, first = 0, last = 0;
    char b[900];
    auto body = [&](u64 rss, bool anon) {
        unsigned long long r = rss >> 10, a = anon ? r : 0, z = r - a;
        snprintf(b, sizeof b, "Rss:            %8llu kB\nPss:            %8llu kB\nPss_Dirty:      %8llu kB\n%sShared_Clean:   %8llu kB\nShared_Dirty:          0 kB\nPrivate_Clean:         0 kB\nPrivate_Dirty:  %8llu kB\nReferenced:     %8llu kB\n"
                 "Anonymous:      %8llu kB\nLazyFree:              0 kB\nAnonHugePages:         0 kB\nShmemPmdMapped:        0 kB\nFilePmdMapped:         0 kB\nShared_Hugetlb:        0 kB\nPrivate_Hugetlb:       0 kB\nSwap:                  0 kB\nSwapPss:               0 kB\nLocked:                0 kB\n",
                 r, r, a, rollup ? ("Pss_Anon:       " + std::to_string(a) + " kB\nPss_File:       " + std::to_string(z) + " kB\nPss_Shmem:             0 kB\n").c_str() : "", z, a, r, a);
        out += b;
    };
    while (std::getline(in, line)) {
        unsigned long long s = 0, e = 0, off, ino = 0;
        char prot[5] = "", dev[16];
        if (sscanf(line.c_str(), "%llx-%llx %4s %llx %15s %llu", &s, &e, prot, &off, dev, &ino) < 6) continue;
        u64 rss = prot[0] == '-' ? 0 : resident(s, e);
        bool anon = !ino && prot[3] == 'p';
        if (!first) first = s;
        last = e; rss_all += rss; anon_all += anon ? rss : 0;
        if (rollup) continue;
        out += line + "\n";
        snprintf(b, sizeof b, "Size:           %8llu kB\nKernelPageSize:        4 kB\nMMUPageSize:           4 kB\n", (e - s) >> 10);
        out += b;
        body(rss, anon);
        out += "THPeligible:    0\nVmFlags:";
        if (prot[0] == 'r') out += " rd";
        if (prot[1] == 'w') out += " wr";
        if (prot[2] == 'x') out += " ex";
        if (prot[3] == 's') out += " sh";
        out += " mr mw me \n";
    }
    if (rollup) {
        snprintf(b, sizeof b, "%llx-%llx ---p 00000000 00:00 0                              [rollup]\n", (unsigned long long)first, (unsigned long long)last);
        out = b;
        unsigned long long r = rss_all >> 10, a = anon_all >> 10;
        snprintf(b, sizeof b, "Rss:            %8llu kB\nPss:            %8llu kB\nPss_Dirty:      %8llu kB\nPss_Anon:       %8llu kB\nPss_File:       %8llu kB\nPss_Shmem:             0 kB\nShared_Clean:   %8llu kB\nShared_Dirty:          0 kB\nPrivate_Clean:         0 kB\nPrivate_Dirty:  %8llu kB\n"
                 "Referenced:     %8llu kB\nAnonymous:      %8llu kB\nLazyFree:              0 kB\nAnonHugePages:         0 kB\nShmemPmdMapped:        0 kB\nFilePmdMapped:         0 kB\nShared_Hugetlb:        0 kB\nPrivate_Hugetlb:       0 kB\nSwap:                  0 kB\nSwapPss:               0 kB\nLocked:                0 kB\n",
                 r, r, a, a, r - a, r - a, a, r, a);
        out += b;
    }
    return out;
}
