// What Android's init sets up before the zygote starts. Included by linux_proc.inc.

// ---- SELinux ----
// Enabled, as Android insists, but permissive and without classes: then everything is allowed.
static const char SELINUX_ACCESS[] = "/sys/fs/selinux/access"; // a question is written, then the answer read
// Files that are asked and answer, or are told what to watch, over one descriptor.
static bool label_file(const std::string& gp) { // the labels that a thread wants for what it makes: accepted, and forgotten
    size_t at = gp.compare(0, 6, "/proc/") ? gp.npos : gp.rfind("/attr/");
    if (at == gp.npos) return false;
    std::string n = gp.substr(at + 6);
    return n == "fscreate" || n == "keycreate" || n == "sockcreate" || n == "exec";
}
static bool written_vfile(const std::string& gp) { return gp == SELINUX_ACCESS || (gp.size() > 13 && gp.compare(gp.size() - 13, 13, "/attr/current") == 0) || gp.compare(0, 15, "/proc/pressure/") == 0 || label_file(gp); }
static const char* proc_label(const std::string& gp);
static bool selinux_file(const std::string& gp, std::string& out) {
    if (label_file(gp)) { out.clear(); return is_android(); }
    if (gp == "/proc/pressure/memory" || gp == "/proc/pressure/io" || gp == "/proc/pressure/cpu") { // lmkd watches these; it never has to end anything
        for (const char* k : {"some", "full"}) out += std::string(k) + " avg10=0.00 avg60=0.00 avg300=0.00 total=0\n";
        return is_android();
    }
    if (gp.size() > 13 && gp.compare(0, 6, "/proc/") == 0 && gp.compare(gp.size() - 13, 13, "/attr/current") == 0) {
        const char* l = proc_label(gp);
        out = *l ? std::string(l, strnlen(l, 87) + 1) : std::string("u:r:su:s0", 10);
    }
    else if (gp.compare(0, 16, "/sys/fs/selinux/") != 0 || GetFileAttributesA(guest_to_host("/system/bin").c_str()) == INVALID_FILE_ATTRIBUTES) return false;
    else if (gp == "/sys/fs/selinux/status") { u32 s[5] = {1, 0, 0, 1, 0}; out.assign((char*)s, sizeof s); } // version, sequence, enforcing, policy loads, deny_unknown
    else if (gp == "/sys/fs/selinux/enforce" || gp == "/sys/fs/selinux/deny_unknown") out = "0";
    else if (gp == "/sys/fs/selinux/policyvers") out = "33";
    else if (gp == SELINUX_ACCESS) out = "ffffffff ffffffff 0 ffffffff 1 0"; // whatever the question: allowed
    else if (gp == "/sys/fs/selinux/context") out = ""; // written to: is this a valid context?
    else return false;
    return true;
}

// ---- System properties ----
// Files in /dev/__properties__ (see linux_props.inc), each with a tree by the parts of the names,
// siblings in a binary tree ordered by length, then bytes.
// Readers look at it without a lock, so the order of the writes matters.
static const u32 PROP_AREA_SIZE = 128 << 10;
struct PropArea {
    u8* d; // 128 bytes of header: bytes used, serial, magic, version; then the data
    struct Node { u32 len, prop, left, right, children; };
    volatile u32* word(u32 off, int i) { return (volatile u32*)(d + 128 + off) + i; }
    u32& used() { return *(u32*)d; }
    void init() {
        u32* h = (u32*)d;
        h[0] = 24 + 92; // the root node, and bionic's backup of a value that is being changed
        h[1] = 0; h[2] = 0x504F5250; h[3] = 0xFC6ED0AB;
    }
    u32 alloc(size_t n) {
        n = (n + 3) & ~3ull;
        if (128 + used() + n > PROP_AREA_SIZE) return 0;
        u32 at = used();
        used() += (u32)n;
        return at;
    }
    // Returns where the entry is (0: no room); `changed`: it was there and has a new serial.
    u32 set(const std::string& name, const std::string& value, bool* changed = nullptr) {
        u32 node = 0;
        for (size_t i = 0, e; i <= name.size(); i = e + 1) {
            e = std::min(name.find('.', i), name.size());
            std::string part = name.substr(i, e - i);
            u32 from = node, next;
            int link = 4;
            for (; (next = *word(from, link)) != 0; from = next) {
                u32 len = *word(next, 0);
                int c = part.size() != len ? (part.size() < len ? -1 : 1) : memcmp(part.data(), (void*)word(next, 5), len);
                if (!c) break;
                link = c < 0 ? 2 : 3;
            }
            if (!next) {
                if (!(next = alloc(sizeof(Node) + part.size() + 1))) return 0;
                *word(next, 0) = (u32)part.size();
                memcpy((void*)word(next, 5), part.data(), part.size());
                *word(from, link) = next;
            }
            node = next;
        }
        if (u32 at = *word(node, 1)) {
            if (name.compare(0, 3, "ro.") == 0) return 0; // set once
            if (value.size() >= 92 || (*word(at, 0) >> 16 & 1)) return 0;
            u32 serial = *word(at, 0);
            memcpy((void*)word(24, 0), (void*)word(at, 1), 92);
            *word(at, 0) = serial | 1; // dirty: readers take the copy
            memset((void*)word(at, 1), 0, 92);
            memcpy((void*)word(at, 1), value.data(), value.size());
            *word(at, 0) = (u32)value.size() << 24 | (((serial | 1) + 1) & 0xFFFFFF);
            if (changed) *changed = true;
            return at;
        }
        static const char LONG[] = "Must use __system_property_read_callback() to read";
        bool big = value.size() >= 92;
        u32 at = alloc(96 + name.size() + 1), v = big ? alloc(value.size() + 1) : 0;
        if (!at || (big && !v)) return 0;
        *word(at, 0) = big ? (u32)(sizeof LONG - 1) << 24 | 1u << 16 : (u32)value.size() << 24;
        memcpy((void*)word(at, 1), big ? LONG : value.data(), big ? sizeof LONG : value.size());
        memcpy((void*)word(at, 24), name.data(), name.size());
        if (big) { memcpy((void*)word(v, 0), value.data(), value.size()); *word(at, 15) = v - at; }
        *word(node, 1) = at;
        return at;
    }
};
static long long shared_futex_wake(u64 key, u32 count, u32 bits);
#include "linux_props.inc"

static void ctl_push(const std::string& m) { // a request to android-init.c
    while (InterlockedCompareExchange(&g_sh->prop_mu, 1, 0)) SwitchToThread();
    snprintf(g_sh->ctl[g_sh->ctl_head % 32], 128, "%s", m.c_str());
    g_sh->ctl_head = g_sh->ctl_head + 1;
    InterlockedExchange(&g_sh->prop_mu, 0);
}

// Properties that outlive the session, each in a file of its own in /data/property, as Android had it until version 9.
// Only those that say whether somebody turned debugging on: the others are the same at each start here.
static bool prop_stays(const std::string& name) { return name == "persist.sys.usb.config" || name == "persist.x86dbt.windows" || name.compare(0, 12, "persist.adb.") == 0; }

// What init's property service does: any process may ask for a property to be set. True: done.
static bool set_property(const std::string& name, const std::string& value) {
    if (g_trace) fprintf(stderr, "[dbt] setprop %s=%s\n", name.c_str(), value.c_str());
    if (name == "sys.powerctl") { ctl_push("powerctl " + value); return true; } // Android has shut down
    if (name == "init.svc.bootanim") g_sh->boot_picture = value == "running";
    if (name == "sys.boot_completed") g_sh->booted = value == "1";
    if (name.compare(0, 4, "ctl.") == 0) { ctl_push(name.substr(4) + " " + value); return true; }
    const std::string& label = prop_contexts().of(name);
    while (InterlockedCompareExchange(&g_sh->prop_mu, 1, 0)) SwitchToThread();
    PropView &view = prop_view(label), &all = prop_view("properties_serial");
    bool changed = false;
    u32 at = view.area.d ? view.area.set(name, value, &changed) : 0;
    if (at) { ((volatile u32*)view.area.d)[1]++; if (all.area.d) ((volatile u32*)all.area.d)[1]++; }
    InterlockedExchange(&g_sh->prop_mu, 0);
    if (!at) return false;
    if (prop_stays(name) && name.find('/') == std::string::npos) std::ofstream(guest_to_host("/data/property/" + name), std::ios::binary) << value;
    if (changed) shared_futex_wake(view.key + 128 + at, ~0u, ~0u);
    shared_futex_wake(all.key + 4, ~0u, ~0u); // whoever waits for any change
    return true;
}

// The network of Windows, for desktop/src/x86dbt/Desktop.java to tell Android of: the adapter that leads outside.
static void box_start(bool android, const std::vector<u32>& own); // see linux_box.inc
static bool box_is_nat();
static u32 g_net_ip = 0, g_net_prefix = 0; // of Windows, for netlink; children have them from the first process
static void windows_network(std::map<std::string, std::string>& props) {
    HMODULE lib = LoadLibraryExA("iphlpapi.dll", nullptr, LOAD_LIBRARY_SEARCH_SYSTEM32);
    auto get = lib ? (decltype(&GetAdaptersAddresses))GetProcAddress(lib, "GetAdaptersAddresses") : nullptr;
    if (!get) return;
    WSADATA wsa;
    WSAStartup(MAKEWORD(2, 2), &wsa);
    ULONG size = 64 << 10;
    std::vector<u8> room(size);
    auto* list = (IP_ADAPTER_ADDRESSES*)room.data();
    if (get(AF_INET, GAA_FLAG_INCLUDE_GATEWAYS | GAA_FLAG_SKIP_ANYCAST | GAA_FLAG_SKIP_MULTICAST, nullptr, list, &size)) return;
    auto text = [](const SOCKET_ADDRESS& a) { char b[64] = ""; inet_ntop(AF_INET, &((sockaddr_in*)a.lpSockaddr)->sin_addr, b, sizeof b); return std::string(b); };
    // The adapter that Windows prefers may be the tunnel of a VPN or proxy. Connections go through it all the same, for
    // Windows decides that, and names are asked for there. But to the others in the local network this machine is known
    // by the address of its network card, and apps that look for each other there need that one.
    IP_ADAPTER_ADDRESSES *best = nullptr, *first = nullptr;
    auto card = [](IP_ADAPTER_ADDRESSES* a) { return a->IfType == IF_TYPE_ETHERNET_CSMACD || a->IfType == IF_TYPE_IEEE80211; };
    for (auto* a = list; a; a = a->Next) {
        if (a->OperStatus != IfOperStatusUp || !a->FirstUnicastAddress || !a->FirstGatewayAddress) continue;
        if (!first || a->Ipv4Metric < first->Ipv4Metric) first = a;
        if (!best || card(a) > card(best) || (card(a) == card(best) && a->Ipv4Metric < best->Ipv4Metric)) best = a;
    }
    if (!best) { box_start(!props.empty(), {}); return; }
    g_net_ip = ((sockaddr_in*)best->FirstUnicastAddress->Address.lpSockaddr)->sin_addr.s_addr;
    g_net_prefix = best->FirstUnicastAddress->OnLinkPrefixLength;
    std::vector<u32> own;
    for (auto* a = list; a; a = a->Next) for (auto* u = a->FirstUnicastAddress; u; u = u->Next) own.push_back(((sockaddr_in*)u->Address.lpSockaddr)->sin_addr.s_addr);
    bool android = !props.empty();
    box_start(android, own);
    char mine[64] = "";
    inet_ntop(AF_INET, &g_net_ip, mine, sizeof mine);
    props["x86dbt.net.address"] = std::string(mine) + "/" + std::to_string(g_net_prefix);
    props["x86dbt.net.gateway"] = box_is_nat() ? "10.0.2.2" : text(best->FirstGatewayAddress->Address);
    std::string dns;
    for (auto* d = first->FirstDnsServerAddress; d; d = d->Next) dns += (dns.empty() ? "" : ",") + text(d->Address);
    props["x86dbt.net.dns"] = dns;
}

static void write_properties() {
    std::map<std::string, std::string> props;
    for (const char* file : {"/system/build.prop", "/system_ext/etc/build.prop", "/vendor/build.prop", "/product/etc/build.prop"}) {
      std::ifstream f(guest_to_host(file), std::ios::binary);
      for (std::string line; std::getline(f, line);) {
        while (!line.empty() && (line.back() == '\r' || line.back() == ' ')) line.pop_back();
        size_t eq = line.find('=');
        if (line.empty() || line[0] == '#' || eq == std::string::npos) continue;
        props[line.substr(0, eq)] = line.substr(eq + 1); // a later partition overrides an earlier one
      }
    }
    if (props.empty()) return; // not Android
    // The files come from Google's emulator, and say so. This is neither made by Google nor an emulator of
    // that kind (there is no QEMU): it has its own name. How the files were built stays as it is.
    for (const char* part : {"system", "system_ext", "product", "vendor", "odm", "bootimage"}) {
        std::string p = std::string("ro.product.") + part + ".";
        props[p + "brand"] = props[p + "manufacturer"] = props[p + "model"] = "apk2win";
        props[p + "name"] = "apk2win_x86_64";
        props[p + "device"] = "x86dbt";
    }
    for (auto& kv : props) {
        size_t n = kv.first.size(), at = kv.second.find(':');
        if (n > 17 && !kv.first.compare(n - 17, 17, "build.fingerprint") && at != std::string::npos) kv.second = "apk2win/apk2win_x86_64/x86dbt" + kv.second.substr(at);
        if (kv.first == "ro.build.description" || kv.first == "ro.build.flavor") if (size_t end = kv.second.find("-userdebug"); end != std::string::npos) kv.second = "apk2win_x86_64" + kv.second.substr(end);
    }
    props.erase("ro.kernel.qemu");
    props["ro.product.board"] = "x86dbt";
    props["ro.build.characteristics"] = "default";
    // Not for debugging: with this every app has a thread that looks for adbd each second.
    props["ro.debuggable"] = "0";
    // See native-bridge.c.
    if (props["ro.dalvik.vm.native.bridge"] == "libberberis_arm64.so" && GetFileAttributesA(guest_to_host("/system/lib64/libx86dbt_bridge.so").c_str()) != INVALID_FILE_ATTRIBUTES) props["ro.dalvik.vm.native.bridge"] = "libx86dbt_bridge.so";
    // init derives these from the values of the partitions.
    for (const char* k : {"brand", "device", "manufacturer", "model", "name"}) props.emplace(std::string("ro.product.") + k, props[std::string("ro.product.system.") + k]);
    for (const char* k : {"", "32", "64"}) props.emplace(std::string("ro.product.cpu.abilist") + k, props[std::string("ro.system.product.cpu.abilist") + k]);
    props.emplace("ro.build.fingerprint", props["ro.system.build.fingerprint"]);
    static const char* const more[][2] = {
        {"ro.hardware", "x86dbt"}, {"ro.vendor.api_level", "202504"}, {"ro.board.platform", "x86dbt"}, {"ro.bootmode", "normal"}, {"ro.zygote", "zygote64"},
        {"ro.vndk.version", ""}, {"ro.sf.lcd_density", "160"} /* the window sets its own */, {"ro.opengles.version", "196610"}, {"ro.kernel.version", "6.6"},
        {"berberis.chain", "0"}, /* it changes jumps in code that runs; about every eighth start of PiliPlus crashed with that, and emit_narrow_lookup is as fast */ {"ro.hw_timeout_multiplier", "3"}, /* apps for arm64 are translated twice; Android asks them for an answer every 5 seconds */ {"ro.config.low_ram", "false"}, {"qemu.hw.mainkeys", "1"} /* back, home and the rest are on the window, see linux_desktop.inc */, {"dalvik.vm.heapsize", "256m"},
        // ART's tables grow with the largest heap, and Windows sets memory aside for all of them in every app.
        {"dalvik.vm.heapgrowthlimit", "128m"}, {"dalvik.vm.heapstartsize", "8m"}, {"dalvik.vm.jitmaxsize", "8m"}, {"dalvik.vm.dex2oat64.enabled", "true"},
        {"ro.config.isolated_compilation_enabled", "false"},
        {"persist.zygote.app_data_isolation", "false"}, {"persist.sys.vold_app_data_isolation_enabled", "false"}, /* there are no mounts */ {"apexd.status", "ready"}, {"apex.all.ready", "true"}, {"odsign.verification.done", "1"}, {"odsign.verification.success", "1"}, {"ro.property_service.version", "2"}, {"ro.crypto.state", "unsupported"}, {"persist.sys.timezone", "UTC"},
        // Graphics: everything through Vulkan, buffers from minigbm, composed on the CPU.
        {"sys.use_memfd", "true"}, {"ro.hardware.vulkan", "x86dbt"}, {"ro.hardware.egl", "angle"}, {"ro.hardware.gralloc", "minigbm"},
        {"ro.vendor.hwcomposer.mode", "client"}, {"ro.vendor.hwcomposer.display_finder_mode", "drm"},
    };
    for (auto& m : more) props[m[0]] = m[1];
    if (gl_wanted()) { // the graphics card draws, see linux_gl.inc
        const char* const gl[][2] = {{"ro.hardware.egl", "x86dbt"}, {"ro.opengles.version", "196608"}, {"ro.x86dbt.vulkan", getenv("X86DBT_VULKAN") ? "cpu" : "none"} /* see vulkan-icd.c */, {"ro.hwui.use_vulkan", "false"}, {"debug.hwui.renderer", "skiagl"}, {"debug.renderengine.backend", "skiaglthreaded"}};
        for (auto& m : gl) props[m[0]] = m[1];
    }
    // Debugging over adb is off until somebody turns it on in the developer options, asks who connects, and is for
    // this computer only. (Wireless debugging is a switch of its own there, and listens for others.)
    props["ro.adb.secure"] = "1";
    props["persist.sys.usb.config"] = "none";
    props["service.adb.listen_addrs"] = "tcp:localhost:5555";
    CreateDirectoryA(guest_to_host("/data/property").c_str(), nullptr);
    WIN32_FIND_DATAA found;
    if (HANDLE f = FindFirstFileA((guest_to_host("/data/property") + "\\persist.*").c_str(), &found); f != INVALID_HANDLE_VALUE) {
        do {
            std::ifstream in(guest_to_host(std::string("/data/property/") + found.cFileName), std::ios::binary);
            if (std::string v; prop_stays(found.cFileName)) { std::getline(in, v, '\0'); props[found.cFileName] = v; }
        } while (FindNextFileA(f, &found));
        FindClose(f);
    }
    if (const char* e = getenv("X86DBT_PROPS")) { // for trying things out: "name=value;name=value"
        std::istringstream in(e);
        for (std::string kv; std::getline(in, kv, ';');) if (size_t eq = kv.find('='); eq != std::string::npos) props[kv.substr(0, eq)] = kv.substr(eq + 1);
    }
    windows_network(props);
    // The time zone and language of Windows. Its copy of ICU knows the usual name of the zone.
    if (HMODULE icu = LoadLibraryExA("icu.dll", nullptr, LOAD_LIBRARY_SEARCH_SYSTEM32)) {
        typedef i32 (*DefaultZone)(wchar_t*, i32, i32*);
        wchar_t zone[64] = {};
        i32 err = 0;
        if (auto f = (DefaultZone)GetProcAddress(icu, "ucal_getDefaultTimeZone")) if (f(zone, 63, &err) > 0 && err <= 0) props["persist.sys.timezone"] = std::string(zone, zone + wcslen(zone));
    }
    wchar_t lang[LOCALE_NAME_MAX_LENGTH];
    if (GetUserDefaultLocaleName(lang, LOCALE_NAME_MAX_LENGTH)) props["persist.sys.locale"] = std::string(lang, lang + wcslen(lang));
    CreateDirectoryA(guest_to_host("/dev").c_str(), nullptr);
    CreateDirectoryA(guest_to_host("/dev/input").c_str(), nullptr);
    for (const char* dev : {"/dev/input/event0", "/dev/input/event1"}) { // for their names; see linux_input.inc
        HANDLE d = CreateFileA(guest_to_host(dev).c_str(), GENERIC_WRITE, 7, nullptr, OPEN_ALWAYS, 0, nullptr);
        if (d != INVALID_HANDLE_VALUE) CloseHandle(d);
    }
    write_prop_files(props);
}
