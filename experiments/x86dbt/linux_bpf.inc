// bpf(2), as far as Android's network services need it: maps work, programs are only remembered.
// Traffic goes through Winsock (linux_net.inc), where no program could look at it anyway.
//
// A map lives in a section, whose handle the first process keeps in g_sh->bpf. Pinning it to a path
// writes a small file there that names it.

struct BpfMap { // at the start of the section
    volatile LONG mu;
    u32 type, key, value, max, flags; // value: as programs see it
    char name[16];
    u32 room;      // entries that fit
    u32 slot;      // bytes of an entry: used, key, value
};
enum : u32 { BPF_ROOM = 4096 }; // entries at most; Android's maps say up to a million, which nobody fills

static u32 bpf_value_size(const BpfMap& m) { // per-CPU maps hand out one value for every processor
    bool percpu = m.type == 5 || m.type == 6 || m.type == 10 || m.type == 21;
    return percpu ? ((m.value + 7) & ~7u) * GetActiveProcessorCount(ALL_PROCESSOR_GROUPS) : m.value;
}
static bool bpf_is_array(u32 type) { return type == 2 || type == 3 || type == 4 || type == 6 || type == 12 || type == 14; }

struct BpfView { // of a map, while a call uses it
    BpfMap* m = nullptr;
    explicit BpfView(HANDLE h) { m = (BpfMap*)MapViewOfFile(h, FILE_MAP_ALL_ACCESS, 0, 0, 0); if (m) while (InterlockedCompareExchange(&m->mu, 1, 0)) SwitchToThread(); }
    ~BpfView() { if (m) { InterlockedExchange(&m->mu, 0); UnmapViewOfFile(m); } }
    u8* entry(u32 i) { return (u8*)(m + 1) + (u64)i * m->slot; }
    u32 find(const void* key) {
        if (bpf_is_array(m->type)) return *(const u32*)key < m->room ? *(const u32*)key : ~0u;
        for (u32 i = 0; i < m->room; i++) if (*(u32*)entry(i) && !memcmp(entry(i) + 4, key, m->key)) return i;
        return ~0u;
    }
};

static int bpf_fd(u32 id, HANDLE h, u32 kind) { // kind 1: map, 2: anything else
    FdObj o;
    o.bpf = kind;
    o.id = id;
    if (h) o.section = h;
    o.acc = 2;
    o.cloexec = true;
    o.guest_path = kind == 1 ? "anon_inode:bpf-map" : "anon_inode:bpf-prog";
    std::lock_guard<std::mutex> lk(g_fd_mu);
    return alloc_fd_locked(std::move(o));
}
static long long bpf_new(HANDLE h, u32 kind) {
    LONG id = InterlockedIncrement(&g_sh->bpf_top);
    if (id >= MAX_BPF) return -28;
    HANDLE kept = nullptr;
    if (h) DuplicateHandle(GetCurrentProcess(), h, root_process(), &kept, 0, FALSE, DUPLICATE_SAME_ACCESS);
    g_sh->bpf[id] = {kept, kind, 0, 0, 0};
    return bpf_fd((u32)id, h, kind);
}

static long long bpf_call(u32 cmd, u64 attr, u32 size) {
    if (!attr) return -22;
    std::vector<u8> copy(std::max<size_t>(size, 160));
    memcpy(copy.data(), (void*)attr, size);
    const u32* a = (const u32*)copy.data();
    const u64* q = (const u64*)copy.data();
    auto object = [](u32 fd, FdObj* o) { std::lock_guard<std::mutex> lk(g_fd_mu); auto it = g_fds.find((int)fd); if (it == g_fds.end() || !it->second.bpf) return false; *o = it->second; return true; };
    FdObj o;
    switch (cmd) {
    case 0: { // BPF_MAP_CREATE: type, key size, value size, entries, flags, inner map, node, name
        BpfMap m{};
        m.type = a[0]; m.key = a[1]; m.value = a[2]; m.max = a[3]; m.flags = a[4];
        if (m.type == 14 || m.type == 25) m.flags |= 0x80; // devices: Linux makes them read-only for programs
        memcpy(m.name, a + 7, 15);
        if (m.type == 27) { m.key = m.value = 0; m.slot = 4; } // ring buffer
        else m.slot = (4 + m.key + bpf_value_size(m) + 7) & ~7u;
        m.room = std::min<u32>(m.max, BPF_ROOM);
        u64 bytes = sizeof m + (u64)m.room * m.slot;
        HANDLE h = CreateFileMappingA(INVALID_HANDLE_VALUE, nullptr, PAGE_READWRITE, (DWORD)(bytes >> 32), (DWORD)bytes, nullptr);
        BpfMap* p = h ? (BpfMap*)MapViewOfFile(h, FILE_MAP_WRITE, 0, 0, 0) : nullptr;
        if (!p) return -12;
        *p = m;
        UnmapViewOfFile(p);
        return bpf_new(h, 1);
    }
    case 1: case 2: case 3: case 4: case 21: { // lookup, update, delete, next key, lookup and delete
        if (!object(a[0], &o) || o.bpf != 1) return -9;
        BpfView v(o.section);
        if (!v.m) return -12;
        const void* key = (const void*)q[1];
        void* value = (void*)q[2];
        u32 vs = bpf_value_size(*v.m);
        if (cmd == 4) {
            u32 i = key ? v.find(key) : ~0u;
            for (i = i == ~0u ? 0 : i + 1; i < v.m->room; i++) {
                if (bpf_is_array(v.m->type)) { *(u32*)value = i; return 0; }
                if (*(u32*)v.entry(i)) { memcpy(value, v.entry(i) + 4, v.m->key); return 0; }
            }
            return -2;
        }
        u32 i = v.find(key);
        if (cmd == 2) {
            u64 flags = q[3] & 3;
            if (i != ~0u && flags == 1 && !bpf_is_array(v.m->type)) return -17; // BPF_NOEXIST
            if (i == ~0u && (flags == 2 || bpf_is_array(v.m->type))) return flags == 2 ? -2 : -7;
            for (u32 k = 0; i == ~0u && k < v.m->room; k++) if (!*(u32*)v.entry(k)) i = k;
            if (i == ~0u) return -7; // E2BIG
            *(u32*)v.entry(i) = 1;
            if (!bpf_is_array(v.m->type)) memcpy(v.entry(i) + 4, key, v.m->key);
            memcpy(v.entry(i) + 4 + v.m->key, value, vs);
            return 0;
        }
        if (i == ~0u) return -2;
        if (cmd != 3) memcpy(value, v.entry(i) + 4 + v.m->key, vs);
        if (cmd != 1) { if (bpf_is_array(v.m->type)) return -22; *(u32*)v.entry(i) = 0; }
        return 0;
    }
    case 5: case 18: case 28: return bpf_new(nullptr, 2); // program, type information, link
    case 6: { // BPF_OBJ_PIN: path, fd
        if (!object(a[2], &o)) return -9;
        std::string gp;
        if (long long e = at_path(-100, (const char*)q[0], true, &gp)) return e;
        if (path_exists(gp)) return -17;
        std::ofstream f(guest_to_host(gp), std::ios::binary);
        if (!f) return -2;
        f << g_root_winpid << ' ' << o.id << '\n';
        return 0;
    }
    case 7: { // BPF_OBJ_GET
        std::string gp;
        if (long long e = at_path(-100, (const char*)q[0], true, &gp)) return e;
        std::ifstream f(guest_to_host(gp), std::ios::binary);
        DWORD root = 0;
        u32 id = 0;
        if (!f) return -2;
        if (!(f >> root >> id) || root != g_root_winpid || !id || id >= MAX_BPF) return -2; // of an earlier session
        HANDLE h = nullptr;
        if (g_sh->bpf[id].section) DuplicateHandle(root_process(), g_sh->bpf[id].section, GetCurrentProcess(), &h, 0, FALSE, DUPLICATE_SAME_ACCESS);
        return bpf_fd(id, h, g_sh->bpf[id].kind);
    }
    case 11: case 12: // next program, next map: start id, answer
        for (u32 id = a[0] + 1; id && id <= (u32)g_sh->bpf_top && id < MAX_BPF; id++)
            if (g_sh->bpf[id].kind == (cmd == 11 ? 2u : 1u)) { ((u32*)attr)[1] = id; return 0; }
        return -2;
    case 13: case 14: { // program or map by its id
        u32 id = a[0];
        if (!id || id >= MAX_BPF || g_sh->bpf[id].kind != (cmd == 13 ? 2u : 1u)) return -2;
        HANDLE h = nullptr;
        if (g_sh->bpf[id].section) DuplicateHandle(root_process(), g_sh->bpf[id].section, GetCurrentProcess(), &h, 0, FALSE, DUPLICATE_SAME_ACCESS);
        return bpf_fd(id, h, g_sh->bpf[id].kind);
    }
    case 15: { // BPF_OBJ_GET_INFO_BY_FD: fd, length, info
        if (!object(a[0], &o)) return -9;
        u32 info[64] = {};
        if (o.bpf == 1) {
            BpfView v(o.section);
            if (!v.m) return -12;
            u32 x[] = {v.m->type, (u32)o.id, v.m->key, v.m->value, v.m->max, v.m->flags};
            memcpy(info, x, sizeof x);
            memcpy(info + 6, v.m->name, 16);
        } else { info[1] = (u32)o.id; info[4] = info[5] = 64; } // sizes, of the native code first
        u32 n = std::min<u32>(a[1], sizeof info);
        memcpy((void*)q[1], info, n);
        ((u32*)attr)[1] = n;
        return 0;
    }
    case 16: // BPF_PROG_QUERY: there is one, whatever is asked for
        if (q[2] && a[6]) *(u32*)q[2] = 1;
        ((u32*)attr)[6] = 1;
        return 0;
    case 8: case 9: case 10: case 22: case 35: return 0; // attach, detach, test run, freeze, bind map
    }
    return -22;
}
