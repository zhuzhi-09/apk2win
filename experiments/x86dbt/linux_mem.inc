// Shared memory mappings, munmap/mremap/madvise, and user and group ids.
// Included by dbt.cpp behind the memory allocator and the fd table.

// ---- Shared file mappings ----
// A MAP_SHARED mapping of a file opened O_RDWR. The mapping holds a copy of the file; pages
// the guest changed reach the file on msync, munmap, fork, execve and exit. Two mappings of a
// file do not see each other's writes before that.
struct SharedFileMap {
    u64 start, end, off;
    std::shared_ptr<void> file; // own handle: the path may be renamed or replaced meanwhile
    // Hash of each page as last read from or written to the file, so that untouched pages do
    // not overwrite what others wrote there.
    std::vector<u64> pages;
};

// A MAP_SHARED|MAP_ANONYMOUS mapping: a view of a pagefile section, which clones inherit.
// [lo, hi) is what munmap has left of [base, end); Windows can only unmap the view as a whole.
// `key` + offset names a byte of the memory in all processes, for futexes.
struct SharedView { u64 base, end, lo, hi, key; };

static std::mutex g_map_mu; // guards both lists
static std::vector<SharedFileMap> g_file_maps;
static std::vector<SharedView> g_shared_views;

static u64 page_hash(const void* page) {
    // Every step can be undone, so a page with one changed word never hashes the same.
    u64 h = 0;
    for (int i = 0; i < 512; i++) {
        h = (h ^ ((const u64*)page)[i]) * 0x9E3779B97F4A7C15ull;
        h ^= h >> 32;
    }
    return h;
}

// Reads or writes at an offset and returns how much was done. The handle's position stays:
// fds of the guest share it, and Windows moves it even when an offset is given.
static u64 file_at(HANDLE h, bool write, u64 mem, u64 len, u64 off) {
    LARGE_INTEGER zero{}, pos{};
    bool have_pos = SetFilePointerEx(h, zero, &pos, FILE_CURRENT);
    u64 done = 0;
    while (done < len) {
        OVERLAPPED ov{};
        ov.Offset = (DWORD)(off + done);
        ov.OffsetHigh = (DWORD)((off + done) >> 32);
        DWORD n = 0, chunk = (DWORD)std::min<u64>(len - done, 64 << 20);
        BOOL ok = write ? WriteFile(h, (void*)(mem + done), chunk, &n, &ov) : ReadFile(h, (void*)(mem + done), chunk, &n, &ov);
        if (!ok || !n) break;
        done += n;
    }
    if (have_pos) SetFilePointerEx(h, pos, nullptr, FILE_BEGIN);
    return done;
}

// Remembers a shared file mapping whose content was just read and is still readable.
static void add_file_map(HANDLE h, u64 start, u64 len, u64 off) {
    // Reopened rather than duplicated where possible, for a file position of its own.
    HANDLE own = ReOpenFile(h, GENERIC_READ | GENERIC_WRITE, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, 0);
    if (own == INVALID_HANDLE_VALUE &&
        !DuplicateHandle(GetCurrentProcess(), h, GetCurrentProcess(), &own, 0, TRUE, DUPLICATE_SAME_ACCESS)) return;
    SetHandleInformation(own, HANDLE_FLAG_INHERIT, HANDLE_FLAG_INHERIT); // a forked child uses it too
    SharedFileMap m{start, start + len, off, std::shared_ptr<void>(own, [](void* p) { CloseHandle(p); }), {}};
    m.pages.reserve(len / 4096);
    static const u64 empty = [] { static const u64 zero[512] = {}; return page_hash(zero); }();
    MEMORY_BASIC_INFORMATION mi{};
    for (u64 p = start; p < start + len; p += 4096) {
        if (p >= (u64)mi.BaseAddress + mi.RegionSize && !VirtualQuery((void*)p, &mi, sizeof mi)) mi.State = MEM_COMMIT;
        m.pages.push_back(mi.State == MEM_COMMIT ? page_hash((void*)p) : empty); // see load_sparse
    }
    std::lock_guard<std::mutex> lk(g_map_mu);
    g_file_maps.push_back(std::move(m));
}

// Writes the pages of [addr, end) the guest changed to their files, never past the end of a
// file, as on Linux. g_map_mu held.
static void writeback_locked(u64 addr, u64 end) {
    for (auto& m : g_file_maps) {
        u64 s = std::max(m.start, addr & ~0xFFFull), e = std::min(m.end, end);
        LARGE_INTEGER flen{};
        if (s >= e || !GetFileSizeEx(m.file.get(), &flen)) continue;
        u64 known = 0;         // up to where `readable` holds
        bool readable = false;
        for (u64 p = s; p < e; p += 4096) {
            u64 off = m.off + (p - m.start);
            if (off >= (u64)flen.QuadPart) break;
            if (p >= known) {
                MEMORY_BASIC_INFORMATION mi;
                if (!VirtualQuery((void*)p, &mi, sizeof mi)) break;
                known = (u64)mi.BaseAddress + mi.RegionSize;
                readable = mi.State == MEM_COMMIT && !(mi.Protect & (PAGE_NOACCESS | PAGE_GUARD));
            }
            u64& seen = m.pages[(p - m.start) / 4096];
            if (!readable || page_hash((void*)p) == seen) continue;
            alignas(8) u8 page[4096]; // other threads may go on writing
            memcpy(page, (void*)p, 4096);
            u64 n = std::min<u64>((u64)flen.QuadPart - off, 4096);
            if (file_at(m.file.get(), true, (u64)page, n, off) == n) seen = page_hash(page);
            else if (g_trace) fprintf(stderr, "[dbt] writing back a shared mapping failed (%lu)\n", GetLastError());
        }
    }
}

static void writeback(u64 addr, u64 end) {
    std::lock_guard<std::mutex> lk(g_map_mu);
    writeback_locked(addr, end);
}

// At the end of the process, possibly on behalf of a thread that crashed holding the lock.
static void writeback_at_exit() {
    for (int i = 0; i < 200 && !g_map_mu.try_lock(); i++) Sleep(i ? 10 : 0);
    writeback_locked(0, ~0ull);
}

static SharedFileMap slice_file_map(const SharedFileMap& m, u64 s, u64 e) {
    s = std::max(s, m.start);
    e = std::min(e, m.end);
    auto first = m.pages.begin() + (s - m.start) / 4096;
    return {s, e, m.off + (s - m.start), m.file, std::vector<u64>(first, first + (e - s) / 4096)};
}

// Reads a file into reserved memory. Android maps some that are nearly empty, and much more than
// there is of others: what is zero gets no memory until it is used.
static bool load_sparse(HANDLE h, u64 base, u64 len, u64 off, u64 prot, bool write_back) {
    std::vector<u64> room(0x10000 / 8);
    u8* part = (u8*)room.data();
    LARGE_INTEGER size{};
    GetFileSizeEx(h, &size);
    u64 have = (u64)size.QuadPart > off ? std::min(len, (u64)size.QuadPart - off) : 0;
    for (u64 at = 0; at < have;) {
        u64 n = std::min(0x10000 - ((base + at) & 0xFFFF), len - at);
        u64 got = file_at(h, false, (u64)part, std::min(n, have - at), off + at);
        if (!got) break;
        memset(part + got, 0, (size_t)(n - got));
        bool zero = true;
        for (u64 i = 0; i < got && zero; i += 8) zero = !*(u64*)(part + i);
        if (!zero) {
            if (!vm_commit(base + at, n, 3)) return false; // it may be more than one reservation
            memcpy((void*)(base + at), part, (size_t)n);
        }
        at += n;
    }
    if (write_back) add_file_map(h, base, len, off);
    for (u64 at = base; at < base + len;) {
        MEMORY_BASIC_INFORMATION mi;
        if (!VirtualQuery((void*)at, &mi, sizeof mi)) return false;
        u64 e = std::min(base + len, (u64)mi.BaseAddress + mi.RegionSize);
        if (mi.State == MEM_COMMIT && prot != 3) protect_pages(at, e - at, prot);
        at = e;
    }
    if (prot) add_lazy_region(base, base + len, prot);
    return true;
}

// Removes the records of the shared file mappings in [addr, end) and returns them. g_map_mu held.
static std::vector<SharedFileMap> take_file_maps(u64 addr, u64 end) {
    std::vector<SharedFileMap> kept, taken;
    for (auto& m : g_file_maps) {
        if (m.end <= addr || m.start >= end) { kept.push_back(std::move(m)); continue; }
        if (m.start < addr) kept.push_back(slice_file_map(m, m.start, addr));
        if (m.end > end) kept.push_back(slice_file_map(m, end, m.end));
        taken.push_back(slice_file_map(m, addr, end));
    }
    g_file_maps.swap(kept);
    return taken;
}

// mremap copied [from, from + len) to `to`, which is still writable: the records follow, and
// what was added at the end shows the file.
static void move_file_maps(u64 from, u64 len, u64 to, u64 new_len) {
    std::lock_guard<std::mutex> lk(g_map_mu);
    for (auto& m : take_file_maps(from, from + len)) {
        bool last = m.end == from + len;
        m.start = m.start - from + to;
        m.end = m.end - from + to;
        if (last && new_len > len) {
            file_at(m.file.get(), false, m.end, new_len - len, m.off + (m.end - m.start));
            for (; m.end < to + new_len; m.end += 4096) m.pages.push_back(page_hash((void*)m.end));
        }
        g_file_maps.push_back(std::move(m));
    }
}

// ---- Shared anonymous memory ----
template <class F> static void for_regions(u64 addr, u64 end, F f) {
    while (addr < end) {
        MEMORY_BASIC_INFORMATION mi;
        if (!VirtualQuery((void*)addr, &mi, sizeof mi)) return;
        u64 e = std::min(end, (u64)mi.BaseAddress + mi.RegionSize);
        f(addr, e, mi);
        addr = e;
    }
}

// ---- Private file mappings ----
// System files are mapped for real, copy on write, so that all processes have them in memory once.
// With placeholders Windows takes any page as address and file offset, not only multiples of 64 KB,
// and clones inherit the views. Elsewhere files are read into private memory: Windows does not
// shorten a file that is mapped, and programs do that to their own.
struct FileView {
    u64 base, end, off;
    std::shared_ptr<void> section; // inherited: a clone may have to split the view
    u64 prot;
    bool changed;                  // may have pages of its own, or different protections
    bool anon = false;             // from share_memory
};
static std::mutex g_view_mu;
static std::vector<FileView> g_file_views;
static const u64 COW_CHUNK = 64 << 10;

static bool shared_file(const std::string& gp) {
    for (const char* dir : {"/system/", "/apex/", "/usr/", "/system_ext/", "/product/", "/vendor/", "/data/misc/apexdata/com.android.art/", "/data/dalvik-cache/"}) if (gp.rfind(dir, 0) == 0) return true;
    // An installed app stays as it is until it goes, and a mapped file may be renamed and deleted. "vmdl..." is where it is put together.
    return gp.rfind("/data/app/", 0) == 0 && gp.find("/vmdl") == std::string::npos;
}

typedef void*(WINAPI* VirtualAlloc2Fn)(HANDLE, void*, SIZE_T, ULONG, ULONG, void*, ULONG);
typedef void*(WINAPI* MapView3Fn)(HANDLE, HANDLE, void*, ULONG64, SIZE_T, ULONG, ULONG, void*, ULONG);
typedef BOOL(WINAPI* UnmapView2Fn)(HANDLE, void*, ULONG);
template <class F> static F kernel_fn(const char* name) { return (F)GetProcAddress(GetModuleHandleA("kernelbase.dll"), name); }
static const VirtualAlloc2Fn virtual_alloc2 = kernel_fn<VirtualAlloc2Fn>("VirtualAlloc2");
static const MapView3Fn map_view3 = kernel_fn<MapView3Fn>("MapViewOfFile3");
static const UnmapView2Fn unmap_view2 = kernel_fn<UnmapView2Fn>("UnmapViewOfFile2");

static bool fill_placeholder(u64 at, u64 end, ULONG more = 0) { // with an ordinary reservation
    return at >= end || virtual_alloc2(GetCurrentProcess(), (void*)at, end - at, MEM_RESERVE | MEM_REPLACE_PLACEHOLDER | more, PAGE_NOACCESS, nullptr, 0);
}
static bool map_placeholder(const FileView& v, u64 at, u64 end) {
    if (at >= end) return true;
    void* p = map_view3(v.section.get(), GetCurrentProcess(), (void*)at, v.off + (at - v.base), end - at, MEM_REPLACE_PLACEHOLDER, v.anon ? PAGE_EXECUTE_READ : PAGE_READONLY, nullptr, 0);
    if (!p) { fill_placeholder(at, end); return false; }
    if (v.anon) { DWORD old; VirtualProtect((void*)at, end - at, v.prot & 4 ? PAGE_EXECUTE_READ : v.prot ? PAGE_READONLY : PAGE_NOACCESS, &old); }
    else if (v.prot != 1) protect_pages(at, end - at, v.prot);
    return true;
}

// Turns [addr, end), part of one reservation without anything in use around it, into a placeholder.
static bool claim_one(u64 addr, u64 end) {
    MEMORY_BASIC_INFORMATION mi;
    if (!VirtualQuery((void*)addr, &mi, sizeof mi) || (mi.State != MEM_FREE && mi.Type != MEM_PRIVATE)) return false;
    bool free = mi.State == MEM_FREE;
    u64 a0 = free ? addr & ~0xFFFFull : (u64)mi.AllocationBase, a1 = free ? (end + 0xFFFF) & ~0xFFFFull : a0;
    if (free) {
        if (!virtual_alloc2(GetCurrentProcess(), (void*)a0, a1 - a0, MEM_RESERVE | MEM_RESERVE_PLACEHOLDER, PAGE_NOACCESS, nullptr, 0)) return false;
    } else for (; VirtualQuery((void*)a1, &mi, sizeof mi) && mi.State != MEM_FREE && (u64)mi.AllocationBase == a0; a1 = (u64)mi.BaseAddress + mi.RegionSize)
        if (mi.State == MEM_COMMIT && ((u64)mi.BaseAddress < addr || (u64)mi.BaseAddress + mi.RegionSize > end)) return false;
    if (end > a1) return false;
    if (!free && !VirtualFree((void*)a0, a1 - a0, MEM_RELEASE | MEM_PRESERVE_PLACEHOLDER)) { // it did not come from a placeholder
        if ((a0 & 0xFFFF) || !VirtualFree((void*)a0, 0, MEM_RELEASE)) return false;
        if (!virtual_alloc2(GetCurrentProcess(), (void*)a0, a1 - a0, MEM_RESERVE | MEM_RESERVE_PLACEHOLDER, PAGE_NOACCESS, nullptr, 0)) die("lost the reservation at %llx (%lu)", (unsigned long long)a0, GetLastError());
    }
    if (a0 < addr) VirtualFree((void*)a0, addr - a0, MEM_RELEASE | MEM_PRESERVE_PLACEHOLDER);
    if (end < a1) VirtualFree((void*)addr, end - addr, MEM_RELEASE | MEM_PRESERVE_PLACEHOLDER);
    fill_placeholder(a0, addr);
    fill_placeholder(end, a1);
    return true;
}

// The same for more than one reservation, as where a library's code is mapped over the page that has
// its headers, too.
static bool claim_placeholder(u64 addr, u64 end) {
    int parts = 0;
    for (u64 at = addr; at < end; parts++) {
        MEMORY_BASIC_INFORMATION mi;
        if (!VirtualQuery((void*)at, &mi, sizeof mi)) return false;
        u64 base = (u64)mi.AllocationBase, to = (u64)mi.BaseAddress + mi.RegionSize;
        if (mi.State == MEM_FREE) to = end;
        else while (to < end && VirtualQuery((void*)to, &mi, sizeof mi) && mi.State != MEM_FREE && (u64)mi.AllocationBase == base) to = (u64)mi.BaseAddress + mi.RegionSize;
        if (!claim_one(at, std::min(to, end))) {
            if (at > addr) for (MEMORY_BASIC_INFORMATION k; addr < at && VirtualQuery((void*)addr, &k, sizeof k); addr += k.RegionSize) fill_placeholder(addr, std::min(at, addr + k.RegionSize)); // as they were: reserved
            return false;
        }
        at = std::min(to, end);
    }
    return parts < 2 || VirtualFree((void*)addr, end - addr, MEM_RELEASE | 1 /* MEM_COALESCE_PLACEHOLDERS */);
}

// Gives [addr, end) a reservation of its own if nothing around it is in use, so that what is
// about to be there does not keep a file from being mapped next to it.
// Whatever is in the range is lost.
static const u64 WATCH_MIN = 16 << 20; // Windows keeps track of the pages written to, see drop_unwritten
static void carve(u64 addr, u64 end, bool watch = true) {
    if (!virtual_alloc2 || !map_view3) return;
    std::lock_guard<std::mutex> lk(g_view_mu);
    if (claim_placeholder(addr, end)) fill_placeholder(addr, end, watch && end - addr >= WATCH_MIN ? MEM_WRITE_WATCH : 0);
}

// The range loses all access. ART sets the unused rest of a heap aside like this: pages that were
// never written to need no memory until it comes back.
static bool g_watch_lost = false; // a forked child does not know what its parent wrote to
static void drop_unwritten(u64 addr, u64 end) {
    if (g_watch_lost) return;
    for_regions(addr, end, [](u64 s, u64 e, const MEMORY_BASIC_INFORMATION& mi) {
        if (mi.State != MEM_COMMIT || mi.Type != MEM_PRIVATE) return;
        ULONG_PTR n = (e - s) / 4096;
        std::vector<void*> written(n);
        DWORD page;
        if (GetWriteWatch(0, (void*)s, e - s, written.data(), &n, &page)) return; // not watched
        written.resize(n);
        written.push_back((void*)e);
        for (void* w : written) {
            if ((u64)w > s) VirtualFree((void*)s, (u64)w - s, MEM_DECOMMIT);
            s = (u64)w + 4096;
        }
    });
}

// Maps [off, off + end - addr) of a file, all of it inside the file. `late`: pages become writable
// when they are first written to, since Windows sets memory aside for all that are writable.
static bool map_file_view(HANDLE h, u64 addr, u64 end, u64 off, u64 prot, bool late) {
    if (!virtual_alloc2 || !map_view3 || !unmap_view2) return false;
    SECURITY_ATTRIBUTES sa{sizeof sa, nullptr, TRUE};
    HANDLE sec = CreateFileMappingA(h, &sa, PAGE_WRITECOPY, 0, 0, nullptr);
    if (!sec) return false;
    FileView v{addr, end, off, std::shared_ptr<void>(sec, [](void* p) { CloseHandle(p); }), prot, (prot & 2) != 0};
    std::lock_guard<std::mutex> lk(g_view_mu);
    if (!claim_placeholder(addr, end)) return false;
    FileView first = v;
    if (late) first.prot = 1;
    if (!map_placeholder(first, addr, end)) return false;
    g_file_views.push_back(std::move(v));
    return true;
}

// A write to a page of a `late` view that the guest may write to.
static bool file_view_fault(u64 addr) {
    std::lock_guard<std::mutex> lk(g_view_mu);
    for (auto& v : g_file_views) {
        if (addr < v.base || addr >= v.end) continue;
        if (!(v.prot & 2)) return false;
        u64 s = std::max(v.base, addr & ~(COW_CHUNK - 1)), e = std::min(v.end, (addr & ~(COW_CHUNK - 1)) + COW_CHUNK);
        drop_code_range(s, e);
        v.changed = true;
        return protect_pages(s, e - s, v.prot);
    }
    return false;
}
static void protect_file_views(u64 addr, u64 end, u64 prot) { // mprotect
    std::lock_guard<std::mutex> lk(g_view_mu);
    for (auto& v : g_file_views) {
        if (v.end <= addr || v.base >= end) continue;
        if ((prot & 2) || addr > v.base || end < v.end) v.changed = true;
        if (addr <= v.base && end >= v.end) v.prot = prot;
    }
}

// Windows can only end a view as a whole, so to get rid of a part, all of it goes and the rest comes back. The other
// threads may be using the rest: for that time they stand still, or what they write would be lost, and what they read
// not there. One of them may hold the heap's lock or any other: as long as this lives nothing may be allocated.
struct OthersStopped {
    std::scoped_lock<std::mutex, std::mutex> lk{g_threads_mu, g_vm_mu}; // no new threads; the list for the pager is whole
    std::vector<HANDLE> threads;
    OthersStopped() {
        Ctx* me = (Ctx*)TlsGetValue(g_tls_ctx_slot);
        for (Ctx* c : g_threads) if (c != me && c->thread) threads.push_back(c->thread);
        for (HANDLE& h : threads) {
            CONTEXT x;
            x.ContextFlags = CONTEXT_CONTROL;
            if (SuspendThread(h) == (DWORD)-1) h = nullptr;
            else GetThreadContext(h, &x); // it has stopped when this returns
        }
    }
    ~OthersStopped() { for (HANDLE h : threads) if (h) ResumeThread(h); }
};
// A copy of up to `most` bytes of memory with its protections.
struct SavedPages {
    struct Part { u64 at, len; DWORD prot; const u8* data; }; // no data: the same as in the section
    Part* parts;
    u8 *data, *end, *committed;
    size_t n = 0;
    explicit SavedPages(u64 most) {
        parts = (Part*)VirtualAlloc(nullptr, (most / 4096 + 1) * sizeof(Part), MEM_RESERVE | MEM_COMMIT, PAGE_READWRITE);
        data = end = committed = (u8*)VirtualAlloc(nullptr, most + 0x10000, MEM_RESERVE, PAGE_NOACCESS);
        if (!parts || !data) die("out of memory splitting a mapping");
    }
    ~SavedPages() { VirtualFree(parts, 0, MEM_RELEASE); VirtualFree(data, 0, MEM_RELEASE); }
    SavedPages(const SavedPages&) = delete;
    void save(u64 a, u64 b, const u8* was) { // `was`: what the section has at `a`
        for_regions(a, b, [&](u64 p, u64 q, const MEMORY_BASIC_INFORMATION& mi) {
            DWORD old;
            if (mi.State != MEM_COMMIT) return;
            if (mi.Protect & PAGE_NOACCESS) VirtualProtect((void*)p, q - p, PAGE_READONLY, &old);
            bool first = true;
            for (u64 at = p; at < q; at += 4096) {
                bool same = was && !memcmp((void*)at, was + (at - a), 4096);
                if (first || same != !parts[n - 1].data) parts[n++] = {at, 0, mi.Protect, same ? nullptr : end};
                first = false;
                parts[n - 1].len += 4096;
                if (same) continue;
                if (end == committed && !VirtualAlloc(end, 0x10000, MEM_COMMIT, PAGE_READWRITE)) die("out of memory splitting a mapping");
                if (end == committed) committed += 0x10000;
                memcpy(end, (void*)at, 4096);
                end += 4096;
            }
        });
    }
    void restore_private() { // into a reservation
        for (size_t i = 0; i < n; i++) {
            const Part& p = parts[i];
            if (!VirtualAlloc((void*)p.at, p.len, MEM_COMMIT, PAGE_READWRITE)) die("out of memory splitting a mapping");
            memcpy((void*)p.at, p.data, p.len);
            DWORD old, prot = p.prot == PAGE_WRITECOPY ? PAGE_READWRITE : p.prot;
            if (prot != PAGE_READWRITE) VirtualProtect((void*)p.at, p.len, prot, &old);
        }
    }
    void restore_changed() { // over a new view of the section
        for (size_t i = 0; i < n; i++) {
            const Part& p = parts[i];
            DWORD old;
            if (p.data) {
                if (!VirtualProtect((void*)p.at, p.len, PAGE_WRITECOPY, &old)) die("out of memory splitting shared memory");
                memcpy((void*)p.at, p.data, p.len);
            }
            if (p.prot != PAGE_READWRITE && p.prot != PAGE_WRITECOPY) VirtualProtect((void*)p.at, p.len, p.prot, &old);
        }
    }
};

// Ends the views in [addr, end), which is reserved memory afterwards. What is left of a view on
// either side stays, as private memory if it was changed.
static void drop_file_views(u64 addr, u64 end) {
    std::lock_guard<std::mutex> lk(g_view_mu);
    std::vector<FileView> kept;
    for (size_t i = 0; i < g_file_views.size();) {
        FileView v = g_file_views[i];
        if (v.end <= addr || v.base >= end) { i++; continue; }
        g_file_views.erase(g_file_views.begin() + i);
        u64 s = std::max(v.base, addr), e = std::min(v.end, end), rest = (s - v.base) + (v.end - e);
        if (!rest) {
            unmap_view2(GetCurrentProcess(), (void*)v.base, MEM_PRESERVE_PLACEHOLDER);
            fill_placeholder(s, e);
            continue;
        }
        kept.reserve(kept.size() + 2);
        SavedPages saved(v.changed ? rest : 0);
        const u8* was = v.anon && v.changed ? (const u8*)MapViewOfFile(v.section.get(), FILE_MAP_READ, 0, 0, 0) : nullptr;
        {
            OthersStopped stopped;
            if (v.changed) {
                saved.save(v.base, s, was ? was + v.off : nullptr);
                saved.save(e, v.end, was ? was + v.off + (e - v.base) : nullptr);
            }
            unmap_view2(GetCurrentProcess(), (void*)v.base, MEM_PRESERVE_PLACEHOLDER);
            if (v.changed && !v.anon) {
                fill_placeholder(v.base, v.end);
                saved.restore_private();
            } else { // what is left stays shared, except for the pages that this process changed
                if (v.base < s) VirtualFree((void*)v.base, s - v.base, MEM_RELEASE | MEM_PRESERVE_PLACEHOLDER);
                if (e < v.end) VirtualFree((void*)s, e - s, MEM_RELEASE | MEM_PRESERVE_PLACEHOLDER);
                fill_placeholder(s, e);
                for (auto [a, b] : {std::pair<u64, u64>{v.base, s}, {e, v.end}}) {
                    if (a >= b) continue;
                    if (!map_placeholder(v, a, b)) die("cannot keep a part of a mapping at %llx (%lu)", (unsigned long long)a, GetLastError());
                    kept.push_back(v);
                    kept.back().base = a; kept.back().end = b; kept.back().off = v.off + (a - v.base);
                }
                saved.restore_changed();
            }
        }
        if (was) UnmapViewOfFile(was);
    }
    for (auto& k : kept) g_file_views.push_back(std::move(k));
}

static bool shared_until_written(u64 addr) {
    std::lock_guard<std::mutex> lk(g_view_mu);
    for (const auto& v : g_file_views) if (addr >= v.base && addr < v.end) return v.anon;
    return false;
}

// Linux counts the memory that a process and its children have in common once, Windows counts all
// writable memory again for every child. So Android's zygote puts what it has into a section before
// its first fork: all processes map that read-only, and the pager gives them copies of the pages
// that they write to. Code that is translated already becomes common, too.
static void share_memory() {
    if (!virtual_alloc2 || !map_view3 || !unmap_view2) return;
    struct Piece { u64 start, end, prot, off; bool guest, shared; DWORD was; };
    struct Block { u64 start, end; std::vector<Piece> pieces; };
    std::vector<Block> blocks;
    u64 total = 0;
    AcquireSRWLockExclusive(&g_xlate_lock); // the translator's own memory: nothing that is there now will change
    g_blocks.freeze(); g_page_in_edges.freeze(); g_page_blocks.freeze(); g_page_pics.freeze(); g_translated_pages.freeze(); g_checked_ro_pages.freeze();
    for (auto& s : g_slabs) s.frozen = true;
    g_pic_count = 0;
    g_pool.freeze();
    ReleaseSRWLockExclusive(&g_xlate_lock);
    const u64 ranges[][2] = {{0x10000, 0x100000000ull}, {0x0000555000000000ull, STACK_TOP - g_stack_size}, {(u64)g_pool.base, (u64)g_pool.base + 1}};
    std::vector<SimpleVma> vmas;
    { std::lock_guard<std::mutex> lk(g_vm_mu); vmas = g_simple_vmas; }
    auto slab_at = [](u64 a) { if (a >= (u64)g_pool.base && a < (u64)g_pool.base + Pool::SIZE) return true; for (auto& s : g_slabs) if (a >= (u64)s.base && a < (u64)s.end) return true; return false; };
    for (auto& r : ranges) for (u64 a = r[0]; a < r[1];) {
        MEMORY_BASIC_INFORMATION mi;
        if (!VirtualQuery((void*)a, &mi, sizeof mi)) break;
        u64 next = (u64)mi.BaseAddress + mi.RegionSize;
        if (mi.State == MEM_FREE || mi.Type != MEM_PRIVATE || a != (u64)mi.AllocationBase) { a = next; continue; }
        Block b{a, a};
        u64 used = 0;
        bool ok = true;
        for (; VirtualQuery((void*)b.end, &mi, sizeof mi) && mi.State != MEM_FREE && (u64)mi.AllocationBase == b.start; b.end = (u64)mi.BaseAddress + mi.RegionSize) {
            u64 s = b.end, e = (u64)mi.BaseAddress + mi.RegionSize;
            if (mi.State == MEM_RESERVE) { b.pieces.push_back({s, e, 0, 0, false, false, 0}); continue; }
            if (mi.Protect & PAGE_GUARD) ok = false;
            used += e - s;
            bool slab = slab_at(s);
            while (s < e) { // by the guest's rights
                auto v = std::upper_bound(vmas.begin(), vmas.end(), s, [](u64 x, const SimpleVma& m) { return x < m.end; });
                bool in = v != vmas.end() && v->start <= s;
                u64 to = std::min(e, in ? v->end : v != vmas.end() ? v->start : e), prot = slab ? 7 : in ? v->prot : 3;
                if (slab) to = e;
                if (!b.pieces.empty() && b.pieces.back().shared && b.pieces.back().end == s && b.pieces.back().prot == prot && b.pieces.back().was == mi.Protect) b.pieces.back().end = to;
                else b.pieces.push_back({s, to, prot, 0, !slab, true, mi.Protect});
                s = to;
            }
        }
        if (b.end == b.start) b.end = next;
        a = b.end;
        if (!ok || used < 0x10000) continue;
        for (auto& p : b.pieces) if (p.shared) { p.off = total; total += p.end - p.start; }
        blocks.push_back(std::move(b));
    }
    if (total < (8 << 20)) return;
    SECURITY_ATTRIBUTES sa{sizeof sa, nullptr, TRUE};
    HANDLE sec = CreateFileMappingA(INVALID_HANDLE_VALUE, &sa, PAGE_EXECUTE_READWRITE, (DWORD)(total >> 32), (DWORD)total, nullptr);
    u8* to = sec ? (u8*)MapViewOfFile(sec, FILE_MAP_WRITE, 0, 0, 0) : nullptr;
    if (!to) { if (sec) CloseHandle(sec); return; }
    std::shared_ptr<void> section(sec, [](void* h) { CloseHandle(h); });
    AcquireSRWLockExclusive(&g_xlate_lock);
    for (auto& b : blocks) {
        for (auto& p : b.pieces) if (p.shared) {
            DWORD old;
            if (p.was & PAGE_NOACCESS) VirtualProtect((void*)p.start, p.end - p.start, PAGE_READONLY, &old);
            memcpy(to + p.off, (void*)p.start, p.end - p.start);
        }
        std::lock_guard<std::mutex> lk(g_view_mu);
        if (!claim_placeholder(b.start, b.end)) die("cannot share the memory at %llx (%lu)", (unsigned long long)b.start, GetLastError());
        for (auto& p : b.pieces) {
            if (p.end < b.end && !VirtualFree((void*)p.start, p.end - p.start, MEM_RELEASE | MEM_PRESERVE_PLACEHOLDER)) die("cannot split the memory at %llx (%lu)", (unsigned long long)p.start, GetLastError());
            if (!p.shared) { if (!fill_placeholder(p.start, p.end)) die("cannot reserve the memory at %llx (%lu)", (unsigned long long)p.start, GetLastError()); continue; }
            FileView v{p.start, p.end, p.off, section, p.prot, true, true};
            if (!map_placeholder(v, p.start, p.end)) die("cannot map the shared memory at %llx (%lu)", (unsigned long long)p.start, GetLastError());
            if (p.guest) g_file_views.push_back(std::move(v));
        }
    }
    UnmapViewOfFile(to);
    // Whoever writes gets a copy; except where code was translated from, see protect_code_page.
    for (auto& b : blocks) for (auto& p : b.pieces) if (p.shared && (p.prot & 2)) add_lazy_region(p.start, p.end, p.prot);
    for (auto* set : {&g_translated_pages, &g_checked_ro_pages}) set->each([](u64 pg) {
        MEMORY_BASIC_INFORMATION mi;
        if (VirtualQuery((void*)pg, &mi, sizeof mi) && mi.Type == MEM_MAPPED) remove_lazy_range(pg, pg + 4096);
    });
    ReleaseSRWLockExclusive(&g_xlate_lock);
    if (g_trace || getenv("X86DBT_SHARE")) fprintf(stderr, "[dbt] process %llu shares %llu MB with its children, %zu pieces\n", (unsigned long long)g_pid, (unsigned long long)total >> 20, g_file_views.size());
}

// A view at an address, or of an offset, that is no multiple of 64 KB. What was there is lost.
// `later`: only to be read for now, the pager makes the parts that are written to private; the caller adds the lazy region.
static void* map_section_at(HANDLE section, u64 addr, u64 len, u64 off, u64 prot, bool shared, bool later = false) {
    if (!virtual_alloc2 || !map_view3) return nullptr;
    std::lock_guard<std::mutex> lk(g_view_mu);
    if (!claim_placeholder(addr, addr + len)) return nullptr;
    ULONG p = later ? win_prot(prot & ~2ull) : !shared && (prot & 2) ? (prot & 4 ? PAGE_EXECUTE_WRITECOPY : PAGE_WRITECOPY) : win_prot(prot ? prot : 1);
    void* v = map_view3(section, GetCurrentProcess(), (void*)addr, off, len, MEM_REPLACE_PLACEHOLDER, p, nullptr, 0);
    if (!v) fill_placeholder(addr, addr + len);
    return v;
}

static void reserve_free(u64 addr, u64 end) {
    for_regions(addr, end, [](u64 s, u64 e, const MEMORY_BASIC_INFORMATION& mi) {
        u64 base = s & ~0xFFFFull;
        if (mi.State == MEM_FREE) VirtualAlloc((void*)base, ((e + 0xFFFF) & ~0xFFFFull) - base, MEM_RESERVE, PAGE_NOACCESS);
    });
}

// Copies what is there of [from, from + len); pages never touched are left alone.
static void copy_mapped(u64 to, u64 from, u64 len) {
    for_regions(from, from + len, [&](u64 s, u64 e, const MEMORY_BASIC_INFORMATION& mi) {
        if (mi.State != MEM_COMMIT) return;
        DWORD old = 0;
        bool hidden = (mi.Protect & PAGE_NOACCESS) != 0;
        if (hidden) VirtualProtect((void*)s, e - s, PAGE_READONLY, &old);
        memcpy((void*)(to + (s - from)), (void*)s, e - s);
        if (hidden) VirtualProtect((void*)s, e - s, old, &old);
    });
}

// A new mapping goes over a part of a shared view, which Windows cannot split: this process
// gets a private copy of the whole.
static void make_private(const SharedView& v) {
    if (g_trace) fprintf(stderr, "[dbt] shared memory at %llx split up: no longer shared here\n", (unsigned long long)v.base);
    u64 top = v.base;
    for (MEMORY_BASIC_INFORMATION mi; VirtualQuery((void*)top, &mi, sizeof mi) && (u64)mi.AllocationBase == v.base;) top += mi.RegionSize;
    SavedPages saved(top - v.base);
    OthersStopped stopped;
    saved.save(v.base, top, nullptr);
    UnmapViewOfFile((void*)v.base);
    VirtualAlloc((void*)v.base, top - v.base, MEM_RESERVE, PAGE_NOACCESS);
    saved.restore_private();
}

// Ends shared mappings in [addr, end): munmap, or a new mapping on top (`reuse`).
static void drop_shared(u64 addr, u64 end, bool reuse) {
    drop_code_range(addr, end);
    {
        std::lock_guard<std::mutex> lk(g_memfd_mu);
        for (size_t i = 0; i < g_memfd_views.size();) { // whole views of memfds; ART maps parts of its code cache anew
            MemfdView& v = g_memfd_views[i];
            if (reuse || v.base < addr || v.base + v.len > end) { i++; continue; }
            UnmapViewOfFile((void*)v.base);
            if (v.alias) UnmapViewOfFile(v.alias);
            CloseHandle(v.section);
            g_memfd_views.erase(g_memfd_views.begin() + i);
        }
    }
    drop_file_views(addr, end);
    std::lock_guard<std::mutex> lk(g_map_mu);
    writeback_locked(addr, end);
    take_file_maps(addr, end);
    for (size_t i = 0; i < g_shared_views.size();) {
        SharedView& v = g_shared_views[i];
        // With `reuse` also the parts munmap left behind are in the way.
        if (end <= (reuse ? v.base : v.lo) || addr >= (reuse ? v.end : v.hi)) { i++; continue; }
        if (addr <= v.lo && end >= v.hi) UnmapViewOfFile((void*)v.base);
        else if (reuse) make_private(v);
        else {
            for_regions(std::max(addr, v.lo), std::min(end, v.hi), [](u64 s, u64 e, const MEMORY_BASIC_INFORMATION& mi) {
                DWORD old;
                if (mi.State == MEM_COMMIT) VirtualProtect((void*)s, e - s, PAGE_NOACCESS, &old);
            });
            if (addr <= v.lo) v.lo = end;
            else if (end >= v.hi) v.hi = addr;
            i++;
            continue;
        }
        g_shared_views.erase(g_shared_views.begin() + i);
    }
}

// Frees the address range for a view if only whole private allocations are in it.
static bool clear_range(u64 addr, u64 end) {
    if (addr & 0xFFFF) return false;
    u64 top = (end + 0xFFFF) & ~0xFFFFull;
    std::set<u64> bases;
    bool ok = true;
    for_regions(addr, top, [&](u64, u64 e, const MEMORY_BASIC_INFORMATION& mi) {
        if (mi.State == MEM_FREE) return;
        if (mi.Type != MEM_PRIVATE || (u64)mi.AllocationBase < addr || (mi.State == MEM_COMMIT && e > end)) ok = false;
        bases.insert((u64)mi.AllocationBase);
    });
    MEMORY_BASIC_INFORMATION mi;
    if (!ok || !VirtualQuery((void*)top, &mi, sizeof mi)) return false;
    if (mi.State != MEM_FREE && (u64)mi.AllocationBase < top) return false;
    for (u64 b : bases) VirtualFree((void*)b, 0, MEM_RELEASE);
    return true;
}

// Maps a section at `fixed`, or where there is room, and closes it. 0: not possible.
// `bytes`: how much of the last page the section has.
static u64 map_view(HANDLE sec, u64 off, u64 bytes, DWORD access, u64 fixed, u64 len, u64 prot, bool lazy, u64 hint, bool map32, u64 key) {
    u64 at = fixed;
    bool ok = sec != nullptr;
    if (ok && fixed) ok = clear_range(fixed, fixed + len);
    else if (ok) {
        at = vm_alloc_range(len, 0, false, hint, map32);
        ok = at != 0;
        if (ok) VirtualFree((void*)at, 0, MEM_RELEASE);
    }
    void* v = ok ? MapViewOfFileEx(sec, access, (DWORD)(off >> 32), (DWORD)off, bytes, (void*)at) : nullptr;
    if (sec) CloseHandle(sec); // the views keep the section
    if (!v) return 0;
    DWORD old;
    if (!lazy) VirtualProtect(v, len, win_prot(prot), &old);
    std::lock_guard<std::mutex> lk(g_map_mu);
    g_shared_views.push_back({at, at + len, at, at + len, key});
    return at;
}

static u64 new_shared_key();

static u64 map_shared_anon(u64 fixed, u64 len, u64 prot, bool lazy, u64 hint, bool map32) {
    // Lazy memory is committed page by page on first use, for all processes sharing it.
    HANDLE sec = CreateFileMappingA(INVALID_HANDLE_VALUE, nullptr, PAGE_EXECUTE_READWRITE | (lazy ? SEC_RESERVE : 0),
                                    (DWORD)(len >> 32), (DWORD)len, nullptr);
    return map_view(sec, 0, len, FILE_MAP_ALL_ACCESS | FILE_MAP_EXECUTE, fixed, len, prot, lazy, hint, map32, new_shared_key());
}

// ---- /dev/shm ----
// Programs share memory through files there (shm_open, sem_open, Python's multiprocessing), so
// these are mapped for real. Other files are not: Windows refuses to shorten a mapped file.
static bool in_shm(const std::string& gp) { return gp.compare(0, 9, "/dev/shm/") == 0 || gp.compare(0, 20, "/dev/__properties__/") == 0; }

// Names a byte of a mapped file in all processes, see SharedView.
static u64 file_key(const BY_HANDLE_FILE_INFORMATION& bi) {
    return ((((u64)bi.nFileIndexHigh << 32) | bi.nFileIndexLow) * 0x9E3779B97F4A7C15ull) | (1ull << 63);
}

static u64 map_shm(HANDLE h, u64 off, u64 fixed, u64 len, u64 prot, bool writable, u64 hint, bool map32) {
    BY_HANDLE_FILE_INFORMATION bi;
    if ((off & 0xFFFF) || (prot & 4) || !GetFileInformationByHandle(h, &bi)) return 0;
    u64 size = ((u64)bi.nFileSizeHigh << 32) | bi.nFileSizeLow;
    if (off + len > ((size + 0xFFF) & ~0xFFFull)) return 0; // a view cannot reach past the end
    HANDLE sec = CreateFileMappingA(h, nullptr, writable ? PAGE_READWRITE : PAGE_READONLY, 0, 0, nullptr);
    return map_view(sec, off, std::min(len, size - off), writable ? FILE_MAP_WRITE : FILE_MAP_READ, fixed, len, prot, false, hint, map32, file_key(bi) + off);
}

// ---- munmap, mremap, madvise ----
static long long guest_munmap(u64 addr, u64 size) {
    u64 len = (size + 0xFFF) & ~0xFFFull;
    if ((addr & 0xFFF) || !len) return -22;
    drop_shared(addr, addr + len, false);
    remove_lazy_range(addr, addr + len);
    vm_decommit(addr, len);
    erase_vma(addr, addr + len);
    low_unmapped(addr, addr + len);
    return 0;
}

static long long guest_mremap(u64 old_addr, u64 old_size, u64 new_size, u64 flags, u64 fixed_addr) {
    u64 old_len = (old_size + 0xFFF) & ~0xFFFull, new_len = (new_size + 0xFFF) & ~0xFFFull;
    if ((old_addr & 0xFFF) || !old_len || !new_len) return -22;
    SimpleVma vma{old_addr, old_addr + old_len, 3, "", VMA_ANON};
    if (!find_vma(old_addr, &vma)) {
        MEMORY_BASIC_INFORMATION mi{};
        VirtualQuery((void*)old_addr, &mi, sizeof mi);
        if (mi.Protect == PAGE_READONLY) vma.prot = 1;
        else if (mi.Protect == PAGE_EXECUTE_READ) vma.prot = 5;
        else if (mi.Protect == PAGE_EXECUTE_READWRITE) vma.prot = 7;
        else if (mi.Protect == PAGE_NOACCESS) vma.prot = 0;
    }
    if (new_len < old_len) {
        guest_munmap(old_addr + new_len, old_len - new_len);
        old_len = new_len;
    }
    if (!(flags & 2) && new_len == old_len) return (long long)old_addr;
    if (!(flags & 1)) return (flags & 2) ? -22 : -12; // never grown in place
    bool keep = (flags & 4) != 0;                     // MREMAP_DONTUNMAP: the old range stays, empty
    if (keep && new_len != old_len) return -22;
    bool big = new_len >= lazy_min();                  // only what is in use gets memory
    {
        std::lock_guard<std::mutex> lk(g_map_mu);
        for (auto& v : g_shared_views) if (old_addr < v.hi && old_addr + old_len > v.lo) return -12; // a view stays where it is
    }
    u64 dst = 0;
    if (flags & 2) { // MREMAP_FIXED
        dst = fixed_addr;
        if ((dst & 0xFFF) || (dst < old_addr + old_len && old_addr < dst + new_len)) return -22;
        drop_shared(dst, dst + new_len, true);
        low_taken(dst, dst + new_len);
        remove_lazy_range(dst, dst + new_len);
        vm_decommit(dst, new_len);
        if (big) reserve_free(dst, dst + new_len);
        else if (!vm_commit(dst, new_len, 3)) return -12;
    } else {
        dst = vm_alloc_range(new_len, big ? 0 : 3);
        if (!dst) return -12;
    }
    if (big) {
        bool ok = true;
        for_regions(old_addr, old_addr + old_len, [&](u64 s, u64 e, const MEMORY_BASIC_INFORMATION& mi) {
            if (mi.State == MEM_COMMIT) ok &= vm_commit(dst + (s - old_addr), e - s, 3);
        });
        if (!ok) return -12;
    }
    if (big && new_len > old_len) { // what is added to a shared file mapping gets the file's content, so it needs memory now
        bool file = false;
        { std::lock_guard<std::mutex> lk(g_map_mu); for (auto& m : g_file_maps) file |= m.start < old_addr + old_len && m.end >= old_addr + old_len; }
        if (file && !vm_commit(dst + old_len, new_len - old_len, 3)) return -12;
    }
    copy_mapped(dst, old_addr, old_len);
    move_file_maps(old_addr, old_len, dst, new_len);
    if (big) {
        for_regions(dst, dst + new_len, [&](u64 s, u64 e, const MEMORY_BASIC_INFORMATION& mi) {
            if (mi.State == MEM_COMMIT && vma.prot != 3) protect_pages(s, e - s, vma.prot);
        });
        if (vma.prot) add_lazy_region(dst, dst + new_len, vma.prot);
    } else if (vma.prot != 3) vm_commit(dst, new_len, vma.prot);
    if (keep) {
        remove_lazy_range(old_addr, old_addr + old_len);
        vm_decommit(old_addr, old_len);
        if (big) add_lazy_region(old_addr, old_addr + old_len, vma.prot);
        else vm_commit(old_addr, old_len, vma.prot);
    } else guest_munmap(old_addr, old_len);
    record_vma(dst, dst + new_len, vma.prot, vma.label, vma.kind, vma.ino ? vma.off + (old_addr - vma.start) : 0, vma.ino);
    return (long long)dst;
}

// MADV_DONTNEED: private anonymous memory reads as zeros afterwards. Shared memory and file
// mappings keep their content, which is what Linux would show again.
static std::mutex g_renew_mu; // held while memory is not there for a moment: other threads that touch it wait
// mmap(MAP_FIXED) over memory in use is one step for the other threads of Linux; here the old goes before the new is there.
// Chromium has its libraries' read-only data, which all of it uses, become shared memory like that.
struct Swap { std::atomic<u64> from, to; std::atomic<DWORD> owner; };
static Swap g_swaps[8];
static std::atomic<u32> g_swap_count{0}; // of beginnings and ends
struct SwapScope {
    Swap* s = nullptr;
    void begin(u64 from, u64 to) {
        for (Swap& x : g_swaps) if (DWORD none = 0; x.owner.compare_exchange_strong(none, GetCurrentThreadId())) { x.from = from; x.to = to; s = &x; g_swap_count++; return; }
    }
    ~SwapScope() { if (s) { s->from = s->to = 0; s->owner = 0; g_swap_count++; } }
};
static bool wait_for_renewal(u64 addr, bool write) {
    u64 end = GetTickCount64() + 5000;
    for (;;) { // without a lock: the one who swaps may need what this thread holds
        u32 seen = g_swap_count;
        bool busy = false;
        for (Swap& x : g_swaps) if (addr >= x.from && addr < x.to && x.owner && x.owner != GetCurrentThreadId()) busy = true;
        if (!busy) {
            std::lock_guard<std::mutex> lk(g_renew_mu);
            MEMORY_BASIC_INFORMATION mi;
            if (VirtualQuery((void*)addr, &mi, sizeof mi) && mi.State == MEM_COMMIT) {
                if (mi.Protect == PAGE_READWRITE || mi.Protect == PAGE_EXECUTE_READWRITE) return true;
                if (!write && (mi.Protect == PAGE_READONLY || mi.Protect == PAGE_WRITECOPY || mi.Protect == PAGE_EXECUTE_READ || mi.Protect == PAGE_EXECUTE_WRITECOPY)) return true;
            }
        }
        if ((!busy && seen == g_swap_count) || GetTickCount64() > end) return false; // else it went on meanwhile
        Sleep(0);
    }
}

static void zero_anonymous(u64 addr, u64 end) { // whole pages
    struct Range { u64 s, e, prot; };
    std::vector<Range> rs;
    auto add = [&](u64 s, u64 e, u64 prot) {
        s = std::max(s, addr);
        e = std::min(e, end);
        if (s < e) rs.push_back({s, e, prot});
    };
    {
        std::lock_guard<std::mutex> lk(g_vm_mu);
        for (const auto& v : g_simple_vmas) if (v.kind == VMA_ANON) add(v.start, v.end, v.prot);
        if (g_brk_base) add(g_brk_base, (g_brk_cur + 0xFFF) & ~0xFFFull, 3);
    }
    add(STACK_TOP - g_stack_size, STACK_TOP, 3);
    std::vector<Range> ours;
    for (const Range& r : rs) {
        drop_code_range(r.s, r.e);
        for_regions(r.s, r.e, [&](u64 s, u64 e, const MEMORY_BASIC_INFORMATION& mi) {
            if (mi.State == MEM_COMMIT && mi.Type == MEM_MAPPED && shared_until_written(s)) { ours.push_back({s, e, r.prot}); return; }
            if (mi.State != MEM_COMMIT || mi.Type != MEM_PRIVATE || (mi.Protect & PAGE_GUARD)) return;
            bool writable = mi.Protect == PAGE_READWRITE || mi.Protect == PAGE_EXECUTE_READWRITE;
            DWORD old;
            if (g_paged && e - s >= 0x10000 && r.prot) { // comes back when it is used
                add_lazy_region(s, e, r.prot);
                VirtualFree((void*)s, e - s, MEM_DECOMMIT);
                return;
            }
            if (e - s >= 0x10000) { // new pages instead, which are not in memory yet
                std::lock_guard<std::mutex> lk(g_renew_mu);
                VirtualFree((void*)s, e - s, MEM_DECOMMIT);
                if (!VirtualAlloc((void*)s, e - s, MEM_COMMIT, mi.Protect)) die("out of memory in madvise");
                return;
            }
            if (!writable) VirtualProtect((void*)s, e - s, PAGE_READWRITE, &old);
            memset((void*)s, 0, e - s);
            if (!writable) VirtualProtect((void*)s, e - s, win_prot(r.prot), &old);
        });
    }
    for (const Range& r : ours) { // common with other processes, see share_memory
        DWORD old;
        if (r.e - r.s >= 0x10000 && r.prot) {
            add_lazy_region(r.s, r.e, r.prot); // first, so that another thread that touches it gets a new page
            drop_file_views(r.s, r.e);
        } else {
            if (!VirtualProtect((void*)r.s, r.e - r.s, PAGE_WRITECOPY, &old)) die("out of memory in madvise");
            memset((void*)r.s, 0, r.e - r.s);
            if (!(r.prot & 2)) VirtualProtect((void*)r.s, r.e - r.s, win_prot(r.prot), &old);
        }
    }
}

// ---- User and group ids ----
// Files have no owners, but programs that give up root check that they did (apt runs its
// downloads as _apt). A forked child has a copy.
struct Creds {
    u32 uid[3] = {}, gid[3] = {}; // real, effective, saved
    std::vector<u32> groups;
};
static Creds g_cred;
// What only root may do, others may with the capability for it. Android's init gives some to a few services.
static const u64 ALL_CAPS = (1ull << 41) - 1;
static u64 g_caps[3] = {ALL_CAPS, ALL_CAPS, 0}; // effective, permitted, inheritable
static u64 g_ambient = 0;                       // of these, what a program keeps that is started without being root
static bool g_keep_caps = false;                // PR_SET_KEEPCAPS
static u64 g_dumpable = 1;                      // PR_SET_DUMPABLE; a change of identity takes it away
enum { CAP_CHOWN_ = 0, CAP_SETGID_ = 6, CAP_SETUID_ = 7, CAP_SYS_ADMIN_ = 21 };
static bool has_cap(int n) { return g_caps[0] >> n & 1; }

// setuid 105, setgid 106, setreuid 113, setregid 114, setresuid 117, setresgid 119
static long long set_ids(u64 nr, u32 a, u32 b, u32 s) {
    const u32 KEEP = ~0u;
    u32* id = (nr == 106 || nr == 114 || nr == 119) ? g_cred.gid : g_cred.uid;
    u32 n[3] = {id[0], id[1], id[2]};
    bool was_root = g_cred.uid[1] == 0, root = was_root || has_cap(id == g_cred.gid ? CAP_SETGID_ : CAP_SETUID_);
    // Without root only a change to an id the process already has is allowed.
    auto may = [&](u32 v) { return root || v == id[0] || v == id[1] || v == id[2]; };
    if (nr == 105 || nr == 106) {
        if (a == KEEP) return -22;
        if (!root && a != id[0] && a != id[2]) return -1;
        n[1] = a;
        if (root) n[0] = n[2] = a;
    } else if (nr == 113 || nr == 114) {
        if (a != KEEP) { if (!root && a != id[0] && a != id[1]) return -1; n[0] = a; }
        if (b != KEEP) { if (!may(b)) return -1; n[1] = b; }
        if (a != KEEP || (b != KEEP && b != id[0])) n[2] = n[1];
    } else {
        u32 want[3] = {a, b, s};
        for (int i = 0; i < 3; i++) if (want[i] != KEEP) { if (!may(want[i])) return -1; n[i] = want[i]; }
    }
    if (n[1] != id[1]) g_dumpable = 0;
    memcpy(id, n, sizeof n);
    if (was_root && g_cred.uid[1]) {
        g_caps[0] = 0;
        if (!g_keep_caps && g_cred.uid[0] && g_cred.uid[2]) g_caps[1] = g_ambient = 0;
    } else if (!was_root && !g_cred.uid[1]) g_caps[0] = g_caps[1]; // root again
    return 0;
}
