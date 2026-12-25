// Keeps what Berberis, the translator of arm64 programs, makes of a library: the next start takes it from a file.
//
// Berberis translates a piece of arm64 code when it is reached first, to x86 code below 4 GB, and we translate that once
// more. For an app with a lot of arm64 code this is most of the time that it takes to start. Here four of its functions
// are looked at when they are entered (hooks, K_HOOK):
//  TryLiteTranslateAndInstallRegion(pc, params): is the piece in the file, and the arm64 code the same as then? Then the
//    x86 code goes to memory of ours, is translated in one go (see `region` in translate_locked), and the function returns.
//  InstallTranslated(machine code, pc, size, ..): what was not in the file is put down, for the file.
//  HeavyOptimizeAndInstallRegion(pc): the same for its second, better translation of what is used a lot. If the file has
//    that, it is what TryLite.. gives from the start.
//  FindRecoveryCode(host pc, ..): where to go on after a fault in code that we put there.
// In the code are addresses that are others in the next process. Berberis' own list has only some of them, so the
// instructions are looked at, too, and each address is put down as what it is (KeptReloc). If one is not known the piece
// is not kept. X86DBT_KEEP=0: off. X86DBT_KEEP=check: everything is translated as ever and compared with the file.
//
// The files are next to the root directory, <rootfs>.kept/<library>-<number, size, time>.kept: a KeptFile, and then
// records (KeptHead), each complete when its `size` is there: it is written last.

struct KeptReloc {
    enum : u8 { PC, COUNTER, CELL, TABLE, BERBERIS, ENTRY, ENTRY_REL, KINDS };
    u32 at : 24, kind : 8;  // in the code: 8 bytes, or 4 for ENTRY and ENTRY_REL
    i32 add;                // PC, CELL: from the piece's own arm64 address; BERBERIS: from the library's; ENTRY: which variable
};
struct KeptRecovery { u32 at, to; };
struct KeptHead {
    static const u32 MAGIC = 0x4B455031;
    u32 magic, size;        // of all of it
    u64 hash;               // of the arm64 code
    u32 pc, guest_len;      // offset in the library's file, and one of the following
    u32 code_len, params;
    u16 relocs, recoveries;
    u32 sum;                // of the rest, see kept_sum
    const KeptReloc* reloc() const { return (const KeptReloc*)(this + 1); }
    const KeptRecovery* recovery() const { return (const KeptRecovery*)(reloc() + relocs); }
    const u8* code() const { return (const u8*)(recovery() + recoveries); }
};
static const u32 KEPT_HEAVY = 0x80000000; // the better translation; without code: Berberis cannot make one
static const u32 KEPT_PLAIN = 0x40000000; // what it makes then, which does not count any more how often it is used
static u32 kept_sum(const KeptHead* h) { u32 a = offsetof(KeptHead, sum); return (u32)(hash_code((u64)h, a) ^ hash_code((u64)h + a + 4, h->size - a - 4)); }
struct KeptFile { char magic[8]; u64 translator; char library[496]; }; // which Berberis and which version of this
static const char KEPT_MAGIC[9] = "x86dbtK1";

struct KeptLib {
    u64 ino = 0;
    std::string path, guest;            // of the file here; of the library
    const u8* view = nullptr;           // the file as it was
    u64 seen = 0;                       // so much of it
    std::vector<u64> index;             // hash table: offset of the record + 1
    size_t used = 0;
    std::vector<std::unique_ptr<u8[]>> fresh; // not in the file yet
    std::unordered_set<u32> fresh_pcs;
    const KeptHead* find(u32 pc) const {
        if (index.empty()) return nullptr;
        for (size_t i = slot(pc);; i = (i + 1) & (index.size() - 1)) {
            if (!index[i]) return nullptr;
            auto* h = (const KeptHead*)(view + index[i] - 1);
            if (h->pc == pc) return h;
        }
    }
    size_t slot(u32 pc) const { return (pc * 0x9E3779B1u >> 7) & (index.size() - 1); }
};
struct KeptRegion { u32 at, len; const KeptHead* head; }; // code of ours
struct KeptArena { u32 base, cur, end; std::vector<KeptRegion> regions; }; // these by address

static struct {
    int mode = -1;                      // 0 off, 1 on, 2 check
    u64 base = 0;                       // of Berberis
    u64 translator = 0;
    u64 hook[4] = {};                   // TryLite, Install, FindRecovery, HeavyOptimizeAndInstall
    u64 cache_ptr = 0;                  // where the pointer to its TranslationCache is
    u64 not_translated = 0;             // one of these
    std::vector<u64> entries;           // of its variables with the address of an entry
    std::mutex mu;
    std::unordered_map<u64, std::unique_ptr<KeptLib>> libs;
    DWORD writer = 0;                   // the process that has the thread which writes
    std::atomic<u64> last_new{0};
} g_kept;
static std::deque<KeptArena> g_kept_arenas; // under g_xlate_lock
static std::atomic<u64> st_kept_hits{0}, st_kept_new{0}, st_kept_no{0}, st_kept_same{0}, st_kept_other{0};
struct KeptWanted { u64 pc = 0, counter = 0; u32 params = 0, heavy = 0; const KeptHead* expect = nullptr; };
static thread_local KeptWanted t_kept; // what this thread's Berberis is translating

static bool kept_hook(u64 at) { return at && (at == g_kept.hook[0] || at == g_kept.hook[1] || at == g_kept.hook[2] || at == g_kept.hook[3]); }
static const KeptRegion* kept_region(u64 at) { // g_xlate_lock held
    if (at >> 32) return nullptr;
    for (auto i = g_kept_arenas.rbegin(); i != g_kept_arenas.rend(); ++i) if (auto& a = *i; at >= a.base && at < a.cur) { // mostly in the last one
        auto it = std::upper_bound(a.regions.begin(), a.regions.end(), (u32)at, [](u32 x, const KeptRegion& r) { return x < r.at; });
        return it == a.regions.begin() ? nullptr : &*--it;
    }
    return nullptr;
}
static u64 kept_end(u64 at) { const KeptRegion* r = kept_region(at); return r && r->at == at ? (u64)r->at + r->len : 0; }
static bool kept_heavy(u64 at) { const KeptRegion* r = kept_region(at); return r && r->head->pc & KEPT_HEAVY; }
static void kept_link(PicSite* ps, u64 g, u64 h) { // as dispatch() does when the jump is made; g_xlate_lock held exclusively
    for (int k = 0; k < ps->count; k++) if (ps->get(k) == g) return;
    int slot = ps->count;
    if (slot >= ps->max_slots || !patch_rel32(ps->base + ps->rel[slot], h)) return;
    ps->count++;
    g_page_pics.add(g & ~0xFFFull, {ps, (u16)(g & 0xFFF), (u8)slot});
    ps->set(slot, g);
    st_links++;
}
static void kept_jump(PicSite* pic, u64 cell) { // a new jump to what the cell says
    u32 now = *(volatile u32*)cell;
    if (now == g_not_translated) { g_waiting[cell].push_back(pic); return; }
    if (u64 h = kept_end(now) ? g_blocks.find(now) : 0) kept_link(pic, now, h);
}
static u64 kept_file_hash(const std::vector<u8>& d) {
    u64 h = 0xcbf29ce484222325ull ^ d.size();
    for (size_t i = 0; i + 8 <= d.size(); i += 8) { u64 x; memcpy(&x, &d[i], 8); h = (h ^ x) * 0x9E3779B97F4A7C15ull; h ^= h >> 29; }
    return h;
}

// Berberis is mapped: where are its functions? `off`: of the part that has the code.
static void kept_note_map(const std::string& name, u64 at, u64 len, u64 off, u64 prot) {
    static const char lib[] = "/libberberis_arm64.so";
    if (!(prot & 4) || name.size() < sizeof lib || name.compare(name.size() - (sizeof lib - 1), sizeof lib - 1, lib)) return;
    const char* e = getenv("X86DBT_KEEP");
    g_kept.mode = 0;
    if (e && *e == '0') return;
    std::ifstream f(std::filesystem::u8path(guest_to_host(name)), std::ios::binary);
    std::vector<u8> d((std::istreambuf_iterator<char>(f)), {});
    if (d.size() < 0x1000) return;
    auto rd = [&](u64 o, int n) { u64 v = 0; if (o + n <= d.size()) memcpy(&v, &d[o], n); return v; };
    u64 phoff = rd(0x20, 8), shoff = rd(0x28, 8), base = 0;
    int phn = (int)rd(0x38, 2), shn = (int)rd(0x3C, 2);
    bool found = false;
    for (int i = 0; i < phn; i++) {
        u64 p = phoff + 56 * i, o = rd(p + 8, 8), v = rd(p + 16, 8), n = rd(p + 32, 8);
        if (rd(p, 4) == 1 && (rd(p + 4, 4) & 1) && off >= (o & ~0xFFFull) && off < o + n) { base = at - ((v - o) + off); found = true; }
    }
    if (!found) return;
    std::map<std::string, u64> sym;
    for (int i = 0; i < shn; i++) {
        u64 s = shoff + 64 * i;
        if (rd(s + 4, 4) != 11) continue; // SHT_DYNSYM
        u64 so = rd(s + 24, 8), sn = rd(s + 32, 8), str = rd(shoff + 64 * rd(s + 40, 4) + 24, 8);
        for (u64 k = so; k < so + sn; k += 24) {
            u64 a = str + rd(k, 4);
            if (a < d.size() && rd(k + 8, 8)) if (const char* n = (const char*)&d[a]; !strncmp(n, "_ZN8berberis", 12)) sym[n] = rd(k + 8, 8);
        }
    }
    static const char* const want[] = {"_ZN8berberis32TryLiteTranslateAndInstallRegionEmNS_19LiteTranslateParamsE", "_ZN8berberis17InstallTranslatedEPNS_11MachineCodeEmmPKc", "_ZN8berberis16FindRecoveryCodeEmPNS_11ThreadStateE", "_ZN8berberis29HeavyOptimizeAndInstallRegionEm"};
    u64 hook[4];
    for (int i = 0; i < 4; i++) if (!(hook[i] = sym[want[i]])) { if (g_trace) fprintf(stderr, "[keep] no %s\n", want[i]); return; }
    // The layouts of its structures are those of one build; another one works without all this.
    u64 inst = sym["_ZN8berberis16TranslationCache11GetInstanceEv"];
    static const u8 load[] = {0x48, 0x8B, 0x05};
    if (!inst) return;
    u64 q = 0; // file offset of GetInstance
    for (int i = 0; i < phn; i++) { u64 p = phoff + 56 * i; if (rd(p, 4) == 1 && inst >= rd(p + 16, 8) && inst < rd(p + 16, 8) + rd(p + 32, 8)) q = inst - rd(p + 16, 8) + rd(p + 8, 8); }
    if (!q || q + 24 > d.size() || memcmp(&d[q + 11], load, 3)) return;
    g_kept.translator = kept_file_hash(d);
    if (g_kept.translator != 0) if (const char* t = getenv("X86DBT_KEEP_TELL")) fprintf(stderr, "[keep] Berberis %llx (%s)\n", (unsigned long long)g_kept.translator, t);
    g_kept.cache_ptr = base + inst + 18 + (i64)(i32)rd(q + 14, 4);
    g_kept.entries.clear();
    for (auto& [n, v] : sym) if (n.compare(0, 19, "_ZN8berberis11kEntr", 19) == 0 || n.find("8berberis") != n.npos && n.find("kEntry") != n.npos) g_kept.entries.push_back(base + v);
    if (u64 v = sym["_ZN8berberis19kEntryNotTranslatedE"]) g_kept.not_translated = base + v;
    for (int i = 0; i < 4; i++) g_kept.hook[i] = base + hook[i];
    g_kept.base = base;
    g_kept.mode = e && !strcmp(e, "check") ? 2 : 1;
}

struct KeptPlace { u64 ino = 0, file_off = 0; };
static KeptPlace kept_place(u64 pc) {
    std::lock_guard<std::mutex> lk(g_vm_mu);
    auto it = std::upper_bound(g_simple_vmas.begin(), g_simple_vmas.end(), pc, [](u64 a, const SimpleVma& v) { return a < v.end; });
    if (it == g_simple_vmas.end() || pc < it->start || !it->ino || it->kind == VMA_ANON) return {};
    return {it->ino, it->off + (pc - it->start)};
}

static void kept_read(KeptLib& l) { // what the file has now; g_kept.mu held
    HANDLE f = CreateFileW(std::filesystem::u8path(l.path).c_str(), GENERIC_READ | FILE_WRITE_ATTRIBUTES, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, nullptr, OPEN_EXISTING, 0, nullptr);
    if (f == INVALID_HANDLE_VALUE) return;
    FILETIME now;
    GetSystemTimeAsFileTime(&now);
    SetFileTime(f, nullptr, &now, nullptr); // Windows itself may not note it; see kept_clean
    LARGE_INTEGER n{};
    GetFileSizeEx(f, &n);
    HANDLE m = n.QuadPart > (i64)sizeof(KeptFile) ? CreateFileMappingW(f, nullptr, PAGE_READONLY, 0, 0, nullptr) : nullptr;
    const u8* v = m ? (const u8*)MapViewOfFile(m, FILE_MAP_READ, 0, 0, 0) : nullptr;
    if (m) CloseHandle(m);
    CloseHandle(f);
    if (!v) return;
    auto* k = (const KeptFile*)v;
    if (memcmp(k->magic, KEPT_MAGIC, 8) || k->translator != g_kept.translator) { UnmapViewOfFile(v); return; }
    WIN32_MEMORY_RANGE_ENTRY r{(void*)v, (SIZE_T)n.QuadPart};
    PrefetchVirtualMemory(GetCurrentProcess(), 1, &r, 0);
    std::vector<u32> at;
    u64 o = sizeof(KeptFile);
    std::vector<u64> found;
    while (o + sizeof(KeptHead) <= (u64)n.QuadPart) {
        auto* h = (const KeptHead*)(v + o);
        if (h->magic != KeptHead::MAGIC || h->size < sizeof(KeptHead) || o + h->size > (u64)n.QuadPart) break;
        found.push_back(o);
        o += h->size;
    }
    l.view = v; // an older one stays: code may refer to it
    l.seen = o;
    size_t cap = 1024;
    while (cap < found.size() * 2) cap *= 2;
    l.index.assign(cap, 0);
    for (u64 x : found) {
        size_t i = l.slot(((const KeptHead*)(v + x))->pc);
        while (l.index[i]) i = (i + 1) & (cap - 1);
        l.index[i] = x + 1;
    }
}
static std::string kept_name(const std::string& guest) { // of the file for this library as it is now; empty: there is no such library
    HANDLE f = CreateFileW(std::filesystem::u8path(guest_to_host(guest)).c_str(), FILE_READ_ATTRIBUTES, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, nullptr, OPEN_EXISTING, FILE_FLAG_BACKUP_SEMANTICS, nullptr);
    BY_HANDLE_FILE_INFORMATION a;
    bool ok = f != INVALID_HANDLE_VALUE && GetFileInformationByHandle(f, &a);
    if (f != INVALID_HANDLE_VALUE) CloseHandle(f);
    if (!ok) return "";
    std::string name = guest.substr(guest.rfind('/') + 1);
    for (char& c : name) if (!isalnum((u8)c) && c != '.' && c != '-' && c != '_') c = '_';
    char id[96];
    snprintf(id, sizeof id, "-%lx%08lx-%lx-%lx%08lx.kept", a.nFileIndexHigh, a.nFileIndexLow, a.nFileSizeLow, a.ftLastWriteTime.dwHighDateTime, a.ftLastWriteTime.dwLowDateTime);
    return name + id;
}
// Files of libraries that are gone or have changed, or of another version of all this, and what was not used for the
// longest time when it is more than 2 GB together (X86DBT_KEEP_MB).
static void kept_clean() {
    const std::filesystem::path dir = std::filesystem::u8path(g_rootfs + ".kept");
    struct Old { u64 used, size; std::filesystem::path p; };
    std::vector<Old> rest;
    u64 all = 0;
    WIN32_FIND_DATAW d;
    HANDLE s = FindFirstFileW((dir / L"*.kept").c_str(), &d);
    if (s == INVALID_HANDLE_VALUE) return;
    do {
        std::filesystem::path p = dir / d.cFileName;
        HANDLE f = CreateFileW(p.c_str(), GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, nullptr, OPEN_EXISTING, 0, nullptr);
        if (f == INVALID_HANDLE_VALUE) continue;
        KeptFile k{};
        DWORD n = 0;
        bool whole = ReadFile(f, &k, sizeof k, &n, nullptr) && n == sizeof k;
        CloseHandle(f);
        k.library[sizeof k.library - 1] = 0;
        if (!whole || memcmp(k.magic, KEPT_MAGIC, 7)) continue; // just being made, or not ours
        if (memcmp(k.magic, KEPT_MAGIC, 8) || k.translator != g_kept.translator || std::filesystem::u8path(kept_name(k.library)) != std::filesystem::path(d.cFileName)) { DeleteFileW(p.c_str()); continue; } // fails while it is in use
        rest.push_back({(u64)d.ftLastAccessTime.dwHighDateTime << 32 | d.ftLastAccessTime.dwLowDateTime, (u64)d.nFileSizeHigh << 32 | d.nFileSizeLow, p});
        all += rest.back().size;
    } while (FindNextFileW(s, &d));
    FindClose(s);
    const char* e = getenv("X86DBT_KEEP_MB");
    const u64 most = (e ? strtoull(e, nullptr, 10) : 2048) << 20;
    if (all <= most) return;
    std::sort(rest.begin(), rest.end(), [](const Old& a, const Old& b) { return a.used < b.used; });
    for (const Old& o : rest) { // down to three quarters, not to be here again at once
        if (all <= most / 4 * 3) break;
        if (DeleteFileW(o.p.c_str())) all -= o.size;
    }
}
static KeptLib* kept_lib(u64 pc, const KeptPlace& p) {
    std::lock_guard<std::mutex> lk(g_kept.mu);
    auto& l = g_kept.libs[p.ino];
    if (l) return l.get();
    l = std::make_unique<KeptLib>();
    l->ino = p.ino;
    SimpleVma v;
    if (!find_vma(pc, &v)) return l.get();
    l->guest = v.label;
    std::string name = kept_name(v.label);
    if (name.empty() || v.label.size() >= sizeof KeptFile::library) return l.get();
    l->path = g_rootfs + ".kept\\" + name;
    kept_read(*l);
    return l.get();
}

static void kept_write(KeptLib& l) { // to the end of the file; one process at a time
    std::vector<std::unique_ptr<u8[]>> news;
    {
        std::lock_guard<std::mutex> lk(g_kept.mu);
        if (l.path.empty() || l.fresh.empty()) return;
        news.swap(l.fresh);
    }
    auto back = [&] { std::lock_guard<std::mutex> lk(g_kept.mu); for (auto& x : news) l.fresh.push_back(std::move(x)); };
    CreateDirectoryW(std::filesystem::u8path(g_rootfs + ".kept").c_str(), nullptr);
    HANDLE f = CreateFileW(std::filesystem::u8path(l.path).c_str(), GENERIC_READ | GENERIC_WRITE, FILE_SHARE_READ, nullptr, OPEN_ALWAYS, 0, nullptr);
    if (f == INVALID_HANDLE_VALUE) { if (getenv("X86DBT_KEEP_TELL")) fprintf(stderr, "[keep] cannot write %s (%lu)\n", l.path.c_str(), GetLastError()); back(); return; }
    KeptFile k{};
    DWORD n = 0;
    LARGE_INTEGER size{}, at{};
    GetFileSizeEx(f, &size);
    bool good = ReadFile(f, &k, sizeof k, &n, nullptr) && n == sizeof k && !memcmp(k.magic, KEPT_MAGIC, 8) && k.translator == g_kept.translator;
    std::unordered_set<u32> there;
    u64 end = sizeof k;
    if (good) { // what another process has added
        std::vector<u8> d((size_t)size.QuadPart);
        u64 got = 0;
        SetFilePointerEx(f, at, nullptr, FILE_BEGIN);
        while (got < d.size() && ReadFile(f, &d[got], (DWORD)std::min<u64>(d.size() - got, 64 << 20), &n, nullptr) && n) got += n;
        while (end + sizeof(KeptHead) <= got) {
            auto* h = (const KeptHead*)&d[end];
            if (h->magic != KeptHead::MAGIC || h->size < sizeof(KeptHead) || end + h->size > got) break;
            there.insert(h->pc);
            end += h->size;
        }
    } else {
        memcpy(k.magic, KEPT_MAGIC, 8);
        k.translator = g_kept.translator;
        strncpy_s(k.library, l.guest.c_str(), _TRUNCATE);
        SetFilePointerEx(f, at, nullptr, FILE_BEGIN);
        WriteFile(f, &k, sizeof k, &n, nullptr);
    }
    std::vector<u8> out;
    for (auto& x : news) if (auto* h = (const KeptHead*)x.get(); there.insert(h->pc).second) out.insert(out.end(), x.get(), x.get() + h->size);
    at.QuadPart = (i64)end;
    SetFilePointerEx(f, at, nullptr, FILE_BEGIN);
    u64 put = 0;
    while (put < out.size() && WriteFile(f, &out[put], (DWORD)std::min<u64>(out.size() - put, 64 << 20), &n, nullptr) && n) put += n;
    SetEndOfFile(f); // fails while someone has it mapped; what does not begin with the magic ends it as well
    CloseHandle(f);
    static bool cleaned = false;
    if (!good && !cleaned) { cleaned = true; kept_clean(); }
}
static void kept_tell_blocks() { // whose code is translated here
    std::vector<std::pair<u64, u32>> all;
    AcquireSRWLockShared(&g_xlate_lock);
    for (auto& s : g_slabs) if (!s.frozen) for (u32 b : s.blocks) { auto* h = head_of((u64)s.base + b); const KeptRegion* r = kept_region(h->guest); all.push_back({h->guest, r ? r->at == h->guest ? 1u : 2u : 0u}); }
    ReleaseSRWLockShared(&g_xlate_lock);
    std::map<std::string, int> n;
    SimpleVma v;
    for (auto& [g, k] : all) n[k ? k == 1 ? "a kept piece" : "inside of a kept piece" : find_vma(g, &v) ? v.label.substr(v.label.rfind('/') + 1) : "?"]++;
    std::vector<std::pair<int, std::string>> o;
    for (auto& [s, c] : n) o.push_back({c, s});
    std::sort(o.rbegin(), o.rend());
    std::string t;
    for (size_t i = 0; i < o.size() && i < 14; i++) t += " " + o[i].second + " " + std::to_string(o[i].first) + ",";
    fprintf(stderr, "[keep] blocks:%s\n", t.c_str());
}
static DWORD WINAPI kept_writer(void*) { // when nothing new has come for a while, or after some seconds: the app may end at any time
    SetThreadPriority(GetCurrentThread(), THREAD_PRIORITY_LOWEST);
    for (int waited = 0;;) {
        Sleep(500);
        u64 last = g_kept.last_new;
        if (!last || (GetTickCount64() - last < 1000 && ++waited < 8)) continue;
        waited = 0;
        g_kept.last_new = 0;
        std::vector<KeptLib*> all;
        { std::lock_guard<std::mutex> lk(g_kept.mu); for (auto& l : g_kept.libs) if (!l.second->fresh.empty()) all.push_back(l.second.get()); }
        for (KeptLib* l : all) kept_write(*l);
        if (getenv("X86DBT_KEEP_TELL")) fprintf(stderr, "[keep] %s: %llu taken, %llu new, %llu cannot be kept; compared: %llu the same, %llu not; ways out: %llu direct, %llu indirect, %llu calls, %llu hooks, %llu blocks\n", g_comm, (unsigned long long)st_kept_hits, (unsigned long long)st_kept_new, (unsigned long long)st_kept_no, (unsigned long long)st_kept_same, (unsigned long long)st_kept_other, (unsigned long long)st_exits[K_DIRECT], (unsigned long long)st_exits[K_INDIRECT], (unsigned long long)st_exits[K_SYSCALL], (unsigned long long)st_exits[K_HOOK], (unsigned long long)st_blocks), kept_tell_blocks();
    }
}

static u64* kept_table() { // Berberis' main table: by the upper bits of an arm64 address, the table with the 4 bytes for each
    u64 cache = *(u64*)g_kept.cache_ptr;
    return cache ? *(u64**)(cache + 0xA8) : nullptr;
}
static bool kept_cell(u64 addr, u64* cell) {
    u64* t = kept_table();
    if (!t) return false;
    u64 sub = t[addr >> 24 & 0xFFFFFF];
    if (!sub || sub == t[0]) return false; // the one that all share which have none yet
    *cell = sub + (addr & 0xFFFFFF) * 4;
    return true;
}

// What an address in the code is. False: not known.
static bool kept_what(u64 v, const KeptWanted& w, KeptReloc* r, bool* plain) {
    *plain = false;
    if (w.counter && v == w.counter) { r->kind = KeptReloc::COUNTER; r->add = 0; return true; }
    u64* t = kept_table();
    if (v == (u64)t) { r->kind = KeptReloc::TABLE; r->add = 0; return true; }
    if (t) for (i64 hi = (i64)(w.pc >> 24) - 9; hi <= (i64)(w.pc >> 24) + 9; hi++) {
        u64 sub = t[hi & 0xFFFFFF];
        if (!sub || sub == t[0] || v < sub || v >= sub + (64ull << 20)) continue;
        if ((v - sub) & 3) return false;
        r->kind = KeptReloc::CELL;
        r->add = (i32)(i64)(((u64)hi << 24) + (v - sub) / 4 - w.pc);
        return true;
    }
    if (v >= g_kept.base && v < g_kept.base + 0x800000) { r->kind = KeptReloc::BERBERIS; r->add = (i32)(v - g_kept.base); return true; }
    if (v >> 32) {
        for (size_t i = 0; i < g_kept.entries.size(); i++) if (v == *(u32*)g_kept.entries[i]) return false;
        i64 d = (i64)(v - w.pc);
        SimpleVma m;
        bool there = find_vma(v, &m);
        if (d == (i32)d) { // everything that arm64 code computes from its own address
            if (there && m.ino != kept_place(w.pc).ino && m.kind != VMA_ANON) return false;
            r->kind = KeptReloc::PC;
            r->add = (i32)d;
            return true;
        }
        if (there) return false;
    }
    *plain = true; // a number of the program
    return true;
}

// The machine code of Berberis, as it comes to InstallTranslated: 18, 20: code, 38, 40: its list.
static std::unique_ptr<u8[]> kept_record(u64 mc, u64 pc, u32 guest_len, u32 file_off, const KeptWanted& w) {
    struct Item { u32 at, type, pc, pad; u64 target; }; // 0: relative address of target, 1: recovery, 2: see berberis.chain
    const u8* from = *(const u8**)(mc + 0x18);
    u64 len = *(u64*)(mc + 0x20) - (u64)from;
    if (!len || len > 60000) return nullptr;
    std::vector<u8> code(from, from + len);
    std::vector<KeptReloc> rel;
    std::vector<KeptRecovery> rec;
    static const bool tell = getenv("X86DBT_KEEP_TELL") != nullptr;
    auto no = [&](const char* why, u64 v, u64 at) {
        static std::atomic<int> said{0};
        if (tell && said++ < 40) { fprintf(stderr, "[keep] %s: %llx at %llu of %llu for %llx:", why, (unsigned long long)v, (unsigned long long)at, (unsigned long long)len, (unsigned long long)pc); for (u64 i = 0; i < std::min(len, at + 12); i++) fprintf(stderr, " %02x", from[i]); fprintf(stderr, "\n"); }
        return nullptr;
    };
    auto entry = [&](u64 v) { for (size_t i = 0; i < g_kept.entries.size(); i++) if (*(u32*)g_kept.entries[i] == v) return (int)i; return -1; };
    for (Item* i = *(Item**)(mc + 0x38); i < *(Item**)(mc + 0x40); i++) {
        if (i->type == 1) rec.push_back({i->pc, (u32)i->target});
        else if (i->type == 0) {
            int k = entry(i->target);
            if (k < 0 || i->at + 4 > len || i->pc != i->at + 4) return no("jump to", i->target, i->at);
            rel.push_back({i->at, KeptReloc::ENTRY_REL, k});
        } else return no("chain", i->target, i->at);
    }
    std::map<u64, u32> data; // between the instructions: what jumps, calls and loads take from there
    auto number = [&](u64 at) { // of 8 bytes; false: not known
        u64 v;
        memcpy(&v, from + at, 8);
        KeptReloc r{};
        bool plain;
        if (!kept_what(v, w, &r, &plain)) return false;
        r.at = (u32)at;
        if (!plain) rel.push_back(r);
        return true;
    };
    for (u64 at = 0; at < len;) {
        if (auto d = data.find(at); d != data.end()) {
            if (d->second == 8 && !number(at)) return no("data", *(u64*)(from + at), at);
            at += d->second;
            continue;
        }
        ZydisDecodedInstruction in;
        ZydisDecodedOperand ops[ZYDIS_MAX_OPERAND_COUNT];
        if (ZYAN_FAILED(ZydisDecoderDecodeFull(&decoder, from + at, std::min<u64>(len - at, 15), &in, ops))) return no("no instruction", 0, at);
        for (auto& imm : in.raw.imm) if (imm.size == 64) {
            if (!number(at + imm.offset)) return no("number", *(u64*)(from + at + imm.offset), at);
        }
        bool low = in.mnemonic == ZYDIS_MNEMONIC_MOV && ops[0].type == ZYDIS_OPERAND_TYPE_REGISTER && ops[1].type == ZYDIS_OPERAND_TYPE_IMMEDIATE && in.raw.imm[0].size == 32;
        bool absolute = false;
        for (int i = 0; i < in.operand_count; i++) absolute |= ops[i].type == ZYDIS_OPERAND_TYPE_MEMORY && in.raw.disp.size == 32 && ops[i].mem.base == ZYDIS_REGISTER_NONE && (ops[i].mem.segment != ZYDIS_REGISTER_FS && ops[i].mem.segment != ZYDIS_REGISTER_GS);
        for (int k = 0; k < 2; k++) if (k ? absolute : low) {
            u32 off = (u32)at + (k ? in.raw.disp.offset : in.raw.imm[0].offset), v;
            memcpy(&v, from + off, 4);
            if (int e = entry(v); e >= 0 && v) { rel.push_back({off, KeptReloc::ENTRY, e}); continue; }
            SimpleVma m;
            if (v < 0x10000 || v >> 31) continue;
            if (k || (find_vma(v, &m) && (m.prot & 4))) return no(k ? "place" : "low address", v, at);
        }
        for (int i = 0; i < in.operand_count; i++) if (ops[i].type == ZYDIS_OPERAND_TYPE_MEMORY && ops[i].mem.base == ZYDIS_REGISTER_RIP) {
            u64 t = at + in.length + (u64)in.raw.disp.value;
            u32 n = ops[i].size / 8;
            if (t < at + in.length || t + n > len) return no("beside it", t, at);
            data[t] = n;
        }
        at += in.length;
    }
    std::sort(rel.begin(), rel.end(), [](const KeptReloc& a, const KeptReloc& b) { return a.at < b.at; });
    for (auto& r : rel) memset(&code[r.at], 0, r.kind >= KeptReloc::ENTRY ? 4 : 8);
    if (rel.size() > 65535 || rec.size() > 65535) return nullptr;
    u32 size = (u32)(sizeof(KeptHead) + rel.size() * sizeof(KeptReloc) + rec.size() * sizeof(KeptRecovery) + len + 7) & ~7u;
    auto out = std::make_unique<u8[]>(size);
    auto* h = (KeptHead*)out.get();
    *h = {KeptHead::MAGIC, size, hash_code(pc, guest_len), file_off, guest_len, (u32)len, w.params, (u16)rel.size(), (u16)rec.size(), 0};
    if (!rel.empty()) memcpy((void*)h->reloc(), rel.data(), rel.size() * sizeof(KeptReloc));
    if (!rec.empty()) memcpy((void*)h->recovery(), rec.data(), rec.size() * sizeof(KeptRecovery));
    memcpy((void*)h->code(), code.data(), len);
    h->sum = kept_sum(h);
    return out;
}

// The address of the code, or 0.
static u64 kept_install(const KeptHead* h, const KeptWanted& w) {
    u64 value[64];
    if (h->relocs > 4096) return 0;
    std::vector<u64> many;
    u64* v = value;
    if (h->relocs > 64) { many.resize(h->relocs); v = many.data(); }
    for (int i = 0; i < h->relocs; i++) {
        const KeptReloc& r = h->reloc()[i];
        switch (r.kind) {
        case KeptReloc::PC: v[i] = w.pc + (i64)r.add; break;
        case KeptReloc::COUNTER: v[i] = w.counter; break;
        case KeptReloc::CELL: if (!kept_cell(w.pc + (i64)r.add, &v[i])) return 0; break;
        case KeptReloc::TABLE: v[i] = (u64)kept_table(); break;
        case KeptReloc::BERBERIS: v[i] = g_kept.base + (u32)r.add; break;
        case KeptReloc::ENTRY: case KeptReloc::ENTRY_REL:
            if ((u32)r.add >= g_kept.entries.size() || !(v[i] = *(u32*)g_kept.entries[r.add])) return 0;
            break;
        default: return 0;
        }
    }
    lock_translations();
    KeptArena* a = g_kept_arenas.empty() ? nullptr : &g_kept_arenas.back();
    if (!a || a->end - a->cur < h->code_len) {
        const u32 CHUNK = 4 << 20;
        ReleaseSRWLockExclusive(&g_xlate_lock);
        u64 at = vm_alloc_range(CHUNK, 7, false, 0, true);
        if (!at || at >> 32) return 0;
        record_vma(at, at + CHUNK, 5, "[anon:x86dbt kept code]", VMA_ANON);
        AcquireSRWLockExclusive(&g_xlate_lock);
        for (u64 p = at; p < at + CHUNK; p += 4096) g_checked_ro_pages.insert(p); // only we write here
        g_kept_arenas.push_back({(u32)at, (u32)at, (u32)(at + CHUNK)});
        a = &g_kept_arenas.back();
    }
    u32 at = a->cur;
    u8* p = (u8*)(u64)at;
    memcpy(p, h->code(), h->code_len);
    for (int i = 0; i < h->relocs; i++) {
        const KeptReloc& r = h->reloc()[i];
        if (r.kind == KeptReloc::ENTRY_REL) { u32 d = (u32)(v[i] - (at + r.at + 4)); memcpy(p + r.at, &d, 4); }
        else memcpy(p + r.at, &v[i], r.kind == KeptReloc::ENTRY ? 4 : 8);
    }
    a->cur += h->code_len;
    a->regions.push_back({at, h->code_len, h});
    u64 host = translate_locked(at);
    g_table[at & 0xFFFF] = host;
    if (u64 cell; kept_cell(w.pc, &cell)) if (auto it = g_waiting.find(cell); it != g_waiting.end()) {
        for (PicSite* p : it->second) kept_link(p, at, host);
        g_waiting.erase(it);
    }
    ReleaseSRWLockExclusive(&g_xlate_lock);
    return at;
}

static void kept_add(KeptLib* l, std::unique_ptr<u8[]> x) {
    const u32 key = ((KeptHead*)x.get())->pc;
    std::lock_guard<std::mutex> lk(g_kept.mu);
    if (l->path.empty() || l->find(key) || !l->fresh_pcs.insert(key).second) return;
    l->fresh.push_back(std::move(x));
    st_kept_new++;
    g_kept.last_new = GetTickCount64();
    if (g_kept.writer != GetCurrentProcessId()) {
        g_kept.writer = GetCurrentProcessId();
        if (HANDLE t = CreateThread(nullptr, 256 << 10, kept_writer, nullptr, STACK_SIZE_PARAM_IS_A_RESERVATION, nullptr)) CloseHandle(t);
    }
}
static u64 kept_enter(Ctx* c) { // K_HOOK, at the beginning of one of the functions
    u64* r = c->gpr; // rax rcx rdx rbx rsp rbp rsi rdi
    u64 at = c->next_rip;
    auto go_on = [&] { r[4] -= 8; *(u64*)r[4] = r[5]; return lookup_or_translate(at + 1); }; // they begin with `push rbp`
    auto leave = [&](u64 rax) { r[0] = rax; u64 ret = *(u64*)r[4]; r[4] += 8; c->next_rip = ret; return lookup_or_translate(ret); };
    if (at == g_kept.hook[2]) {
        if (!(r[7] >> 32) && r[6] && *(u8*)(r[6] + 0x361) == 1) {
            u64 to = 0;
            AcquireSRWLockShared(&g_xlate_lock);
            if (auto* k = kept_region(r[7])) for (int i = 0; i < k->head->recoveries; i++) if (k->head->recovery()[i].at == r[7] - k->at) to = k->at + k->head->recovery()[i].to;
            ReleaseSRWLockShared(&g_xlate_lock);
            if (to) return leave(to);
        }
        return go_on();
    }
    if (at == g_kept.hook[0] || at == g_kept.hook[3]) {
        struct Params { u64 end; u8 flag[8]; u64 counter; u32 threshold, zero; u64 reached; }* p = (Params*)(r[4] + 8);
        const bool failed = t_kept.heavy && t_kept.pc == r[6] && !t_kept.expect && at == g_kept.hook[0]; // the better one did not come to InstallTranslated
        t_kept = {};
        if (at == g_kept.hook[0] && p->end != 0x800000000000ull) return go_on();
        KeptWanted w{r[6], p->counter, p->threshold ^ (u32)p->flag[0] << 24 ^ (u32)p->flag[1] << 25 ^ (u32)p->flag[2] << 26};
        bool first = p->flag[2]; // it counts how often the code is used
        if (at == g_kept.hook[3]) w = {r[6], 0, 0, KEPT_HEAVY};
        else if (!first) w.heavy = KEPT_PLAIN;
        KeptPlace place = kept_place(w.pc);
        if (!place.ino || place.file_off >> 30) return go_on();
        KeptLib* l = kept_lib(w.pc, place);
        auto look = [&](u32 heavy, u32 params) {
            const KeptHead* h = l->find((u32)place.file_off | heavy);
            return h && h->sum == kept_sum(h) && (h->params == params || heavy) && h->hash == hash_code(w.pc, h->guest_len) ? h : nullptr;
        };
        const KeptHead* h = w.heavy ? look(w.heavy, 0) : g_kept.mode == 1 ? look(KEPT_HEAVY, 0) : nullptr;
        if (h && !h->code_len && !w.heavy) h = look(KEPT_PLAIN, 0);
        if (!h && !w.heavy) h = look(0, w.params);
        if (failed) {
            auto x = std::make_unique<u8[]>(sizeof(KeptHead));
            auto* f = (KeptHead*)x.get();
            *f = {KeptHead::MAGIC, sizeof(KeptHead), hash_code(w.pc, 4), (u32)place.file_off | KEPT_HEAVY, 4, 0, 0, 0, 0, 0};
            f->sum = kept_sum(f);
            kept_add(l, std::move(x));
        }
        if (!g_not_translated && g_kept.not_translated) g_not_translated = *(u32*)g_kept.not_translated;
        t_kept = w;
        if (g_kept.mode == 2) { t_kept.expect = h; return go_on(); }
        if (h && !h->code_len) { // it cannot be made: TryLite.. comes next
            u8* out = (u8*)r[7];
            out[0] = 0;
            *(u64*)(out + 4) = *(u64*)(out + 16) = 0;
            *(u32*)(out + 24) = 0;
            t_kept = {};
            return leave(r[7]);
        }
        u64 code = h ? kept_install(h, w) : 0;
        if (!code) return go_on();
        st_kept_hits++;
        t_kept = {};
        u8* out = (u8*)r[7];
        out[0] = 1;
        *(u64*)(out + 4) = code | (u64)h->code_len << 32;
        *(u64*)(out + 16) = h->guest_len;
        *(u32*)(out + 24) = h->pc & KEPT_HEAVY ? 2 : 1;
        return leave(r[7]);
    }
    KeptWanted w = t_kept; // InstallTranslated
    t_kept = {};
    if (!w.pc || w.pc != r[6] || r[2] > 60000) return go_on();
    KeptPlace place = kept_place(w.pc);
    if (!place.ino) return go_on();
    const u32 key = (u32)place.file_off | w.heavy;
    auto x = kept_record(r[7], w.pc, (u32)r[2], key, w);
    if (!x) { st_kept_no++; return go_on(); }
    if (w.expect) {
        auto* h = (KeptHead*)x.get();
        bool same = h->size == w.expect->size && !memcmp(h, w.expect, h->size);
        (same ? st_kept_same : st_kept_other)++;
        static std::atomic<int> said{0};
        if (!same && said++ < 10) {
            u32 i = 0;
            while (i < std::min(h->size, w.expect->size) && ((u8*)h)[i] == ((u8*)w.expect)[i]) i++;
            fprintf(stderr, "[keep] not the same: %llx, sizes %u %u, from %u (head %zu, %d relocs, %d recoveries)\n", (unsigned long long)w.pc, h->size, w.expect->size, i, sizeof(KeptHead), h->relocs, h->recoveries);
        }
        return go_on();
    }
    KeptLib* l = kept_lib(w.pc, place);
    kept_add(l, std::move(x));
    return go_on();
}
static void kept_after_fork() { // what is not written yet is the parent's
    new (&g_kept.mu) std::mutex;
    for (auto& l : g_kept.libs) if (l.second) l.second->fresh.clear();
    g_kept.last_new = 0;
    if (getenv("X86DBT_KEEP_TELL")) { for (auto& x : st_exits) x = 0; st_blocks = 0; } // of this program alone
}
