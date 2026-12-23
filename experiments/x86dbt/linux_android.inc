// What Android's init sets up before the zygote starts. Included by linux_proc.inc.

// ---- System properties ----
// /dev/__properties__ as one file (bionic's ContextsPreSplit): a tree by the parts of the names,
// siblings in a binary tree ordered by length, then bytes.
struct PropArea {
    std::vector<u8> d = std::vector<u8>(256 << 10); // 128 bytes of header, then the data
    u32 used = 24 + 92;                             // the root node, and bionic's backup of a value
    struct Node { u32 len, prop, left, right, children; };
    u32* word(u32 off, int i) { return (u32*)(d.data() + 128 + off) + i; }
    u32 alloc(size_t n) {
        u32 at = used;
        used += (u32)((n + 3) & ~3ull);
        if (128 + used > d.size()) d.resize(d.size() * 2);
        return at;
    }
    void set(const std::string& name, const std::string& value) {
        u32 node = 0;
        for (size_t i = 0, e; i <= name.size(); i = e + 1) {
            e = std::min(name.find('.', i), name.size());
            std::string part = name.substr(i, e - i);
            u32 from = node;
            int link = 4;
            for (u32 next; (next = *word(from, link)) != 0; from = next) {
                u32 len = *word(next, 0);
                int c = part.size() != len ? (part.size() < len ? -1 : 1) : memcmp(part.data(), word(next, 5), len);
                if (!c) { from = 0; node = next; break; }
                link = c < 0 ? 2 : 3;
            }
            if (*word(from, link) && !from) continue; // found
            u32 n = alloc(sizeof(Node) + part.size() + 1);
            *word(n, 0) = (u32)part.size();
            memcpy(word(n, 5), part.data(), part.size());
            *word(from, link) = n;
            node = n;
        }
        static const char LONG[] = "Must use __system_property_read_callback() to read";
        bool big = value.size() >= 92;
        u32 at = alloc(96 + name.size() + 1);
        *word(at, 0) = big ? (u32)(sizeof LONG - 1) << 24 | 1u << 16 : (u32)value.size() << 24;
        memcpy(word(at, 1), big ? LONG : value.data(), big ? sizeof LONG : value.size());
        memcpy(word(at, 24), name.data(), name.size());
        if (big) {
            u32 v = alloc(value.size() + 1);
            memcpy(word(v, 0), value.data(), value.size());
            *word(at, 15) = v - at;
        }
        *word(node, 1) = at;
    }
    void finish() {
        u32* h = (u32*)d.data();
        h[0] = used; h[1] = 0; h[2] = 0x504F5250; h[3] = 0xFC6ED0AB;
    }
};

static void write_properties() {
    std::ifstream f(guest_to_host("/system/build.prop"), std::ios::binary);
    if (!f) return; // not Android
    std::map<std::string, std::string> props;
    for (std::string line; std::getline(f, line);) {
        while (!line.empty() && (line.back() == '\r' || line.back() == ' ')) line.pop_back();
        size_t eq = line.find('=');
        if (line.empty() || line[0] == '#' || eq == std::string::npos) continue;
        props.emplace(line.substr(0, eq), line.substr(eq + 1)); // of ro.* the first one counts
    }
    // init derives these from the values of the partitions.
    for (const char* k : {"brand", "device", "manufacturer", "model", "name"}) props.emplace(std::string("ro.product.") + k, props[std::string("ro.product.system.") + k]);
    for (const char* k : {"", "32", "64"}) props.emplace(std::string("ro.product.cpu.abilist") + k, props[std::string("ro.system.product.cpu.abilist") + k]);
    props.emplace("ro.build.fingerprint", props["ro.system.build.fingerprint"]);
    static const char* const more[][2] = {
        {"ro.hardware", "x86dbt"}, {"ro.board.platform", "x86dbt"}, {"ro.bootmode", "normal"}, {"ro.zygote", "zygote64"},
        {"ro.vndk.version", ""}, {"ro.sf.lcd_density", "240"}, {"ro.opengles.version", "196610"}, {"ro.kernel.version", "6.6"},
        {"ro.zygote.disable_gl_preload", "1"}, {"ro.config.low_ram", "false"}, {"dalvik.vm.heapsize", "512m"},
        {"dalvik.vm.heapgrowthlimit", "192m"}, {"dalvik.vm.heapstartsize", "8m"}, {"dalvik.vm.dex2oat64.enabled", "true"},
        {"apexd.status", "ready"}, {"ro.crypto.state", "unsupported"}, {"persist.sys.timezone", "UTC"},
    };
    for (auto& m : more) props.emplace(m[0], m[1]);
    PropArea a;
    for (auto& kv : props) a.set(kv.first, kv.second);
    a.finish();
    std::string path = guest_to_host("/dev/__properties__");
    CreateDirectoryA(guest_to_host("/dev").c_str(), nullptr);
    HANDLE h = CreateFileA(path.c_str(), GENERIC_WRITE, 7, nullptr, OPEN_ALWAYS, 0, nullptr);
    if (h == INVALID_HANDLE_VALUE) { fprintf(stderr, "[dbt] cannot write %s (%lu)\n", path.c_str(), GetLastError()); return; }
    file_at(h, true, (u64)a.d.data(), a.d.size(), 0);
    set_mode(h, 0100444);
    CloseHandle(h);
}
