// A C API over dynarmic's A64 JIT for the Rust side (src/dynarmic_cpu.rs).
//
// Multiple guest cores (`Cpu`) can execute concurrently against one shared 16 GiB
// guest address space (`Space`) backed by shared page tables, fastmem arena, and
// a shared `Dynarmic::ExclusiveMonitor`.

#define WIN32_LEAN_AND_MEAN
#define NOMINMAX
#include <windows.h>

#include <algorithm>
#include <array>
#include <atomic>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <exception>
#include <memory>
#include <mutex>
#include <string>
#include <unordered_map>
#include <unordered_set>
#include <utility>
#include <vector>

#include <dynarmic/interface/A64/a64.h>
#include <dynarmic/interface/A64/config.h>
#include <dynarmic/interface/exclusive_monitor.h>

using u8 = std::uint8_t;
using u16 = std::uint16_t;
using u32 = std::uint32_t;
using u64 = std::uint64_t;

namespace {

// 16 GiB: room above 4 GiB for big reservations.
// Guest virtual address space: 128 GiB. 16 GiB (34 bits) ran out: NetEase Cloud Music reserves
// ~9 GiB of PROT_NONE address space for its allocators on top of bionic's 2 GiB CFI shadow (a
// phone gives apps 512 GiB). Everything here is reserved, not committed, and only pages that are
// touched cost memory.
constexpr u64 kSpaceBits = 37;
constexpr u64 kSpace = 1ull << kSpaceBits;
constexpr u64 kPageBits = 12;
constexpr u64 kPage = 1ull << kPageBits;
constexpr u64 kPages = kSpace >> kPageBits;
// Guest threads per address space (one dynarmic core each). 128 was too few: NetEase Cloud
// Music has more threads than that, and its RenderThread's clone failed with EAGAIN. A core's
// code cache is reserved, not committed, so an idle id costs nothing; the exclusive monitor
// scans only up to the highest id in use.
constexpr size_t kMaxCores = 1024;

constexpr auto kHaltSvc = Dynarmic::HaltReason::UserDefined1;
constexpr auto kHaltError = Dynarmic::HaltReason::UserDefined2;
// Requested from another host thread (a2w_dyn_preempt).
constexpr auto kHaltPreempt = Dynarmic::HaltReason::UserDefined3;
// Queued cross-core JIT cache invalidation.
constexpr auto kHaltInvalidate = Dynarmic::HaltReason::UserDefined4;

struct Space;
struct Cpu;

struct Callbacks final : Dynarmic::A64::UserCallbacks {
    Cpu* cpu;
    explicit Callbacks(Cpu* c) : cpu(c) {}

    template<typename T> T Read(u64 vaddr);
    template<typename T> void Write(u64 vaddr, T value);
    template<typename T> bool WriteExclusive(u64 vaddr, T value, T expected);

    std::optional<u32> MemoryReadCode(u64 vaddr) override;
    u8 MemoryRead8(u64 a) override { return Read<u8>(a); }
    u16 MemoryRead16(u64 a) override { return Read<u16>(a); }
    u32 MemoryRead32(u64 a) override { return Read<u32>(a); }
    u64 MemoryRead64(u64 a) override { return Read<u64>(a); }
    Dynarmic::A64::Vector MemoryRead128(u64 a) override { return Read<Dynarmic::A64::Vector>(a); }
    void MemoryWrite8(u64 a, u8 v) override { Write(a, v); }
    void MemoryWrite16(u64 a, u16 v) override { Write(a, v); }
    void MemoryWrite32(u64 a, u32 v) override { Write(a, v); }
    void MemoryWrite64(u64 a, u64 v) override { Write(a, v); }
    void MemoryWrite128(u64 a, Dynarmic::A64::Vector v) override { Write(a, v); }
    bool MemoryWriteExclusive8(u64 a, u8 v, u8 e) override { return WriteExclusive(a, v, e); }
    bool MemoryWriteExclusive16(u64 a, u16 v, u16 e) override { return WriteExclusive(a, v, e); }
    bool MemoryWriteExclusive32(u64 a, u32 v, u32 e) override { return WriteExclusive(a, v, e); }
    bool MemoryWriteExclusive64(u64 a, u64 v, u64 e) override { return WriteExclusive(a, v, e); }
    bool MemoryWriteExclusive128(u64 a, Dynarmic::A64::Vector v, Dynarmic::A64::Vector e) override {
        return WriteExclusive(a, v, e);
    }

    void InterpreterFallback(u64 pc, size_t n) override;
    void CallSVC(u32 swi) override;
    void ExceptionRaised(u64 pc, Dynarmic::A64::Exception e) override;
    void InstructionCacheOperationRaised(Dynarmic::A64::InstructionCacheOperation op, u64 value) override;
    void AddTicks(u64) override {}
    u64 GetTicksRemaining() override { return ~0ull; }
    u64 GetCNTPCT() override {
        LARGE_INTEGER t;
        QueryPerformanceCounter(&t);
        return static_cast<u64>(t.QuadPart);
    }
};

struct Cpu {
    Space* space = nullptr;
    size_t processor_id = 0;
    u64 tpidr = 0;
    u64 tpidrro = 0;
    u32 svc = 0;
    u64 fault_addr = 0;
    int fault_is_write = 0;
    int fault_is_mapped = 0;
    std::string error;

    std::mutex inv_mu;
    bool inv_all = false;
    std::vector<std::pair<u64, u64>> inv_ranges;

    Callbacks cb{this};
    std::unique_ptr<Dynarmic::A64::Jit> jit;

    void QueueInvalidate(u64 addr, u64 size) {
        {
            std::lock_guard<std::mutex> g(inv_mu);
            if (!inv_all) {
                inv_ranges.emplace_back(addr, size);
            }
        }
        jit->HaltExecution(kHaltInvalidate);
    }

    void QueueClearCache() {
        {
            std::lock_guard<std::mutex> g(inv_mu);
            inv_all = true;
            inv_ranges.clear();
        }
        jit->HaltExecution(kHaltInvalidate);
    }

    void DrainInvalidations() {
        bool do_all = false;
        std::vector<std::pair<u64, u64>> ranges;
        {
            std::lock_guard<std::mutex> g(inv_mu);
            do_all = inv_all;
            inv_all = false;
            ranges.swap(inv_ranges);
        }
        if (do_all) {
            jit->ClearCache();
        } else {
            for (const auto& [addr, size] : ranges) {
                if (size > 0) {
                    jit->InvalidateCacheRange(addr, size);
                }
            }
        }
    }

    void RecordFault(u64 vaddr, int is_write, int is_mapped) {
        fault_addr = vaddr;
        fault_is_write = is_write;
        fault_is_mapped = is_mapped;
        jit->HaltExecution(Dynarmic::HaltReason::MemoryAbort);
    }

    void Fail(std::string msg) {
        if (error.empty()) error = std::move(msg);
        jit->HaltExecution(kHaltError);
    }
};

// ---- Commit on demand -----------------------------------------------------------------
// Guest memory and the per-page tables are only reserved; a page is committed the first time
// anything touches it (a vectored exception handler that runs before dynarmic's own). This
// keeps the Windows commit charge proportional to what a process really uses: ART reserves
// hundreds of MiB it never touches, and several ART processes run at once in mode 2.

struct LazyRange {
    u8* start;
    u8* end;
    struct Space* space;  // non-null: guest memory of this space; null: a metadata table
};

static SRWLOCK g_lazy_lock = SRWLOCK_INIT;
static std::vector<LazyRange> g_lazy_ranges;
static std::once_flag g_lazy_once;
static LONG CALLBACK LazyCommitHandler(EXCEPTION_POINTERS* ep);

static void LazyRegister(u8* start, u64 len, struct Space* sp) {
    std::call_once(g_lazy_once, [] { AddVectoredExceptionHandler(1, LazyCommitHandler); });
    AcquireSRWLockExclusive(&g_lazy_lock);
    g_lazy_ranges.push_back({start, start + len, sp});
    ReleaseSRWLockExclusive(&g_lazy_lock);
}

static void LazyUnregister(u8* start) {
    AcquireSRWLockExclusive(&g_lazy_lock);
    g_lazy_ranges.erase(std::remove_if(g_lazy_ranges.begin(), g_lazy_ranges.end(),
                                       [start](const LazyRange& r) { return r.start == start; }),
                        g_lazy_ranges.end());
    ReleaseSRWLockExclusive(&g_lazy_lock);
}

static DWORD WinProt(u32 prot) {
    return (prot & 2) ? PAGE_READWRITE : ((prot & 1) ? PAGE_READONLY : PAGE_NOACCESS);
}

/** MEM_COMMIT with a short retry: under commit pressure Windows refuses commits while the
 *  pagefile is still growing or other processes are releasing memory, so a refusal is often
 *  transient (Linux stalls in reclaim in the same situation). Gives up after about 2 s. */
// After a commit was refused through all its retries, the host is out of memory for a while:
// later commits try once and fail fast, until one succeeds or none was refused for 2 s.
// Otherwise a large guest write (say a read() into a buffer of many lazy pages) waited 2 s
// per page and looked hung.
static std::atomic<u64> g_commit_refused_until{0};

static bool CommitHostMemory(void* p, size_t len, DWORD prot) {
    static std::atomic<int> warned{0};
    const bool fail_fast = GetTickCount64() < g_commit_refused_until.load(std::memory_order_relaxed);
    for (int i = 0;; i++) {
        if (VirtualAlloc(p, len, MEM_COMMIT, prot)) {
            if (i > 0 || fail_fast) g_commit_refused_until.store(0, std::memory_order_relaxed);
            return true;
        }
        if (fail_fast) {
            // Still refused: the pressure goes on, so does failing fast.
            g_commit_refused_until.store(GetTickCount64() + 2000, std::memory_order_relaxed);
            return false;
        }
        if (i == 0 && warned.fetch_add(1) < 8) {
            MEMORYSTATUSEX ms{};
            ms.dwLength = sizeof ms;
            GlobalMemoryStatusEx(&ms);
            std::fprintf(stderr,
                         "[a2w] host commit refused for %llu KiB (system commit avail %llu MiB, error %lu); retrying\n",
                         (unsigned long long)(len >> 10), (unsigned long long)(ms.ullAvailPageFile >> 20),
                         GetLastError());
            std::fflush(stderr);
        }
        if (i >= 50) {
            std::fprintf(stderr, "[a2w] host commit still refused after retries: out of memory\n");
            std::fflush(stderr);
            g_commit_refused_until.store(GetTickCount64() + 2000, std::memory_order_relaxed);
            return false;
        }
        Sleep(40);
    }
}

/* Emergency commit reserve for host calls that hand guest memory to code we cannot make
 * fail softly (the GL driver: it reads client arrays, texture and buffer data through raw
 * pointers of often unknown length). Committed up front; when such code touches a lazy
 * guest page and the host refuses the commit, part of the reserve is decommitted to make
 * room, so the call completes. The caller then learns the reserve was used (OOM) and kills
 * the guest process; the reserve is refilled when memory allows. */
constexpr size_t kReserveBytes = 8 * 1024 * 1024;
static u8* g_reserve = nullptr;
static size_t g_reserve_left = 0;  // committed bytes at the start of g_reserve
static SRWLOCK g_reserve_lock = SRWLOCK_INIT;
static thread_local int t_host_call = 0;
static thread_local bool t_reserve_used = false;
static thread_local bool t_test_refuse = false;  // a2w_test_refuse_host_call_commits

static void RefillReserve() {
    AcquireSRWLockExclusive(&g_reserve_lock);
    if (!g_reserve) {
        g_reserve = static_cast<u8*>(VirtualAlloc(nullptr, kReserveBytes, MEM_RESERVE, PAGE_READWRITE));
    }
    if (g_reserve && g_reserve_left < kReserveBytes &&
        VirtualAlloc(g_reserve + g_reserve_left, kReserveBytes - g_reserve_left, MEM_COMMIT, PAGE_READWRITE)) {
        g_reserve_left = kReserveBytes;
    }
    ReleaseSRWLockExclusive(&g_reserve_lock);
}

/** Commit for a fault inside a host call: on refusal, spends the reserve (64 KiB at a time,
 *  racing other committers) until the commit succeeds or the reserve is gone. */
/** LazyCommitHandler's first attempt: the usual retrying commit, but a single try once
 *  this host call has already fallen back to the reserve (the host is out of memory, and
 *  a driver call can touch many pages). */
static bool CommitInHandler(void* p, size_t len, DWORD prot) {
    // Test switch: inside host calls, treat every commit as refused (exercises the reserve).
    static const bool test_oom = std::getenv("A2W_TEST_HOSTCALL_OOM") != nullptr;
    if ((test_oom || t_test_refuse) && t_host_call) return false;
    if (t_host_call && t_reserve_used) return VirtualAlloc(p, len, MEM_COMMIT, prot) != nullptr;
    return CommitHostMemory(p, len, prot);
}

static bool CommitFromReserve(void* p, size_t len, DWORD prot) {
    if (t_host_call == 0) return false;
    AcquireSRWLockExclusive(&g_reserve_lock);
    bool ok = false;
    while (g_reserve_left > 0) {
        size_t give = std::min<size_t>(g_reserve_left, std::max<size_t>(len, 0x10000));
        g_reserve_left -= give;
        VirtualFree(g_reserve + g_reserve_left, give, MEM_DECOMMIT);
        if (VirtualAlloc(p, len, MEM_COMMIT, prot)) {
            ok = true;
            break;
        }
    }
    ReleaseSRWLockExclusive(&g_reserve_lock);
    if (ok) t_reserve_used = true;
    return ok;
}

struct Space {
    std::atomic<u32> refcount{1};
    u8* base = nullptr;
    // Per-page arrays, committed zero pages from VirtualAlloc: untouched parts cost no memory.
    u8* mapped = nullptr;        // per page: 0 = unmapped, 1 = private committed, 2 = external shared,
                                 //           3 = private, not committed yet (see LazyCommitHandler)
    u8* protection = nullptr;    // per page: Linux PROT_READ/WRITE/EXEC bits
    u8* code = nullptr;          // per page: 1 = translated code was read from it
    u8** page_host = nullptr;    // per page: host backing pointer for that 4 KiB page
    void** table = nullptr;      // dynarmic page table (absolute offsets)
    bool precise_faults = false;

    SRWLOCK mem_lock = SRWLOCK_INIT;
    std::mutex cores_mu;
    std::vector<Cpu*> cores;
    std::array<bool, kMaxCores> proc_id_used{};
    Dynarmic::ExclusiveMonitor monitor{kMaxCores};

    static Space* Create(bool precise_faults) {
        auto* s = new Space();
        s->precise_faults = precise_faults;
        s->base = static_cast<u8*>(VirtualAlloc(nullptr, kSpace, MEM_RESERVE, PAGE_READWRITE));
        if (!s->base) {
            delete s;
            return nullptr;
        }
        auto zeroed = [](u64 bytes) -> void* {
            void* p = VirtualAlloc(nullptr, bytes, MEM_RESERVE, PAGE_READWRITE);
            if (p) LazyRegister(static_cast<u8*>(p), bytes, nullptr);
            return p;
        };
        LazyRegister(s->base, kSpace, s);
        RefillReserve();
        s->mapped = static_cast<u8*>(zeroed(kPages));
        s->protection = static_cast<u8*>(zeroed(kPages));
        s->code = static_cast<u8*>(zeroed(kPages));
        s->page_host = static_cast<u8**>(zeroed(kPages * sizeof(u8*)));
        s->table = static_cast<void**>(zeroed(kPages * sizeof(void*)));
        if (!s->mapped || !s->protection || !s->code || !s->page_host || !s->table) {
            s->Release();
            return nullptr;
        }
        return s;
    }

    void AddRef() {
        refcount.fetch_add(1, std::memory_order_relaxed);
    }

    void Release() {
        if (refcount.fetch_sub(1, std::memory_order_acq_rel) == 1) {
            for (void* p : {static_cast<void*>(base), static_cast<void*>(mapped),
                            static_cast<void*>(protection), static_cast<void*>(code),
                            static_cast<void*>(page_host), static_cast<void*>(table)}) {
                if (p) {
                    LazyUnregister(static_cast<u8*>(p));
                    VirtualFree(p, 0, MEM_RELEASE);
                }
            }
            delete this;
        }
    }

    size_t AllocateCoreId() {
        std::lock_guard<std::mutex> g(cores_mu);
        for (size_t i = 0; i < kMaxCores; i++) {
            if (!proc_id_used[i]) {
                proc_id_used[i] = true;
                return i;
            }
        }
        return SIZE_MAX;
    }

    void FreeCoreId(size_t id) {
        std::lock_guard<std::mutex> g(cores_mu);
        if (id < kMaxCores) {
            monitor.ClearProcessor(id);
            proc_id_used[id] = false;
        }
    }

    void RegisterCore(Cpu* c) {
        std::lock_guard<std::mutex> g(cores_mu);
        cores.push_back(c);
    }

    void UnregisterCore(Cpu* c) {
        std::lock_guard<std::mutex> g(cores_mu);
        cores.erase(std::remove(cores.begin(), cores.end(), c), cores.end());
    }

    void BroadcastInvalidate(Cpu* current_core, u64 addr, u64 size) {
        if (size == 0) return;
        {
            std::lock_guard<std::mutex> g(cores_mu);
            for (Cpu* c : cores) {
                if (c != current_core) {
                    c->QueueInvalidate(addr, size);
                }
            }
        }
        if (current_core) {
            current_core->jit->InvalidateCacheRange(addr, size);
        }
    }

    void BroadcastClearCache(Cpu* current_core) {
        {
            std::lock_guard<std::mutex> g(cores_mu);
            for (Cpu* c : cores) {
                if (c != current_core) {
                    c->QueueClearCache();
                }
            }
        }
        if (current_core) {
            current_core->jit->ClearCache();
        }
    }

    bool IsMappedLocked(u64 addr, u64 len) const {
        if (len == 0) return true;
        if (addr >= kSpace || len > kSpace - addr) return false;
        for (u64 p = addr >> kPageBits; p <= (addr + len - 1) >> kPageBits; p++) {
            if (!mapped[p]) return false;
        }
        return true;
    }

    bool AllowsLocked(u64 addr, u64 len, u8 prot) const {
        if (!IsMappedLocked(addr, len)) return false;
        if (len == 0) return true;
        for (u64 p = addr >> kPageBits; p <= (addr + len - 1) >> kPageBits; p++) {
            if ((protection[p] & prot) != prot) return false;
        }
        return true;
    }

    /** Commits a lazily mapped private page (with its guest protection). Safe under the
     *  shared lock: committing an already committed page keeps its contents. */
    void CommitPage(u64 p) {
        if (mapped[p] == 3) {
            // Only flip to "committed" when the commit succeeded; otherwise the access that
            // follows faults into LazyCommitHandler, which retries.
            if (CommitHostMemory(base + (p << kPageBits), kPage, WinProt(protection[p]))) {
                _InterlockedCompareExchange8(reinterpret_cast<volatile char*>(&mapped[p]), 1, 3);
            }
        }
        // Lazy pages stay out of the page table (see Map); once committed (here or by
        // LazyCommitHandler after a fastmem access) the fast path may use them again.
        if (mapped[p] == 1 && table[p] == nullptr && (protection[p] & 3) == 3) {
            table[p] = base;
        }
    }

    /** Commits the per-page metadata of pages [p0, p1) up front, so filling it in cannot
     *  fault on a lazily committed table page the host refuses to commit. */
    bool CommitMeta(u64 p0, u64 p1) {
        auto commit = [](void* arr, u64 elem, u64 p0, u64 p1) {
            uintptr_t a = reinterpret_cast<uintptr_t>(arr) + p0 * elem;
            uintptr_t b = reinterpret_cast<uintptr_t>(arr) + p1 * elem;
            a &= ~uintptr_t(kPage - 1);
            b = (b + kPage - 1) & ~uintptr_t(kPage - 1);
            return CommitHostMemory(reinterpret_cast<void*>(a), b - a, PAGE_READWRITE);
        };
        return commit(mapped, 1, p0, p1) && commit(protection, 1, p0, p1) && commit(code, 1, p0, p1) &&
               commit(page_host, sizeof(u8*), p0, p1) && commit(table, sizeof(void*), p0, p1);
    }

    /** Commits the lazily mapped pages of [addr, addr + len) before host code touches them
     *  directly (safe under the shared lock). False when the host refused the commit (out of
     *  memory): the caller must not touch the memory and reports a fault instead, so only the
     *  guest sees the failure rather than an access violation in wkernel. */
    bool CommitRangeLocked(u64 addr, u64 len) {
        if (len == 0) return true;
        for (u64 p = addr >> kPageBits; p <= (addr + len - 1) >> kPageBits; p++) {
            CommitPage(p);
            if (mapped[p] == 3) return false;
        }
        return true;
    }

    /** Why an access the callbacks refused failed: 0 = unmapped, 1 = mapped but not
     *  allowed, 2 = allowed but the host refused to commit the memory (out of memory). */
    int FaultKindLocked(u64 addr, u64 len, u8 prot) const {
        if (!IsMappedLocked(addr, len)) return 0;
        return AllowsLocked(addr, len, prot) ? 2 : 1;
    }

    bool IsMapped(u64 addr, u64 len) {
        AcquireSRWLockShared(&mem_lock);
        bool ok = IsMappedLocked(addr, len);
        ReleaseSRWLockShared(&mem_lock);
        return ok;
    }

    int Map(u64 addr, u64 size) {
        if ((addr | size) & (kPage - 1) || size == 0 || addr >= kSpace || size > kSpace - addr) return 1;
        AcquireSRWLockExclusive(&mem_lock);
        if (!CommitMeta(addr >> kPageBits, (addr + size) >> kPageBits)) {
            ReleaseSRWLockExclusive(&mem_lock);
            return 2;  // out of host memory
        }
        for (u64 p = addr >> kPageBits; p < (addr + size) >> kPageBits; p++) {
            // Already committed private pages stay as they are (as before, contents kept).
            if (mapped[p] != 1) {
                mapped[p] = 3;
            }
            protection[p] = 7;
            page_host[p] = base + (p << kPageBits);
            // Absolute offset: host = entry + vaddr. A lazy page gets no entry, so translated
            // code reaches it through the callbacks, which commit it and can report a failed
            // commit as a guest fault; a direct access there would be an unrecoverable fault
            // in JIT code. The callbacks put the entry in once it is committed.
            table[p] = (mapped[p] == 1) ? static_cast<void*>(base) : nullptr;
        }
        ReleaseSRWLockExclusive(&mem_lock);
        return 0;
    }

    int MapExternal(Cpu* caller, u64 addr, u64 size, u8* host_ptr, u32 prot) {
        if ((addr | size) & (kPage - 1) || size == 0 || !host_ptr || addr >= kSpace || size > kSpace - addr || (prot & ~7u)) {
            return 1;
        }
        AcquireSRWLockExclusive(&mem_lock);
        u64 start_p = addr >> kPageBits;
        u64 end_p = (addr + size) >> kPageBits;
        if (!CommitMeta(start_p, end_p)) {
            ReleaseSRWLockExclusive(&mem_lock);
            return 2;  // out of host memory
        }
        bool had_code = false;
        for (u64 p = start_p; p < end_p; p++) {
            if (mapped[p] == 1 || mapped[p] == 3) {
                VirtualFree(base + (p << kPageBits), kPage, MEM_DECOMMIT);
            }
            if (code[p]) {
                had_code = true;
                code[p] = 0;
            }
            u8* hp = host_ptr + ((p - start_p) << kPageBits);
            mapped[p] = 2;
            protection[p] = static_cast<u8>(prot);
            page_host[p] = hp;
            table[p] = ((prot & 3) == 3)
                ? reinterpret_cast<void*>(reinterpret_cast<uintptr_t>(hp) - static_cast<uintptr_t>(p << kPageBits))
                : nullptr;
        }
        ReleaseSRWLockExclusive(&mem_lock);
        if (had_code) {
            BroadcastInvalidate(caller, addr, size);
        }
        return 0;
    }

    int Unmap(Cpu* caller, u64 addr, u64 size) {
        if ((addr | size) & (kPage - 1) || size == 0 || addr >= kSpace || size > kSpace - addr) return 1;
        AcquireSRWLockExclusive(&mem_lock);
        if (!IsMappedLocked(addr, size)) {
            ReleaseSRWLockExclusive(&mem_lock);
            return 2;
        }
        for (u64 p = addr >> kPageBits; p < (addr + size) >> kPageBits; p++) {
            u8 prev = mapped[p];
            mapped[p] = 0;
            protection[p] = 0;
            code[p] = 0;
            page_host[p] = nullptr;
            table[p] = nullptr;
            if (prev == 1 || prev == 3) {
                VirtualFree(base + (p << kPageBits), kPage, MEM_DECOMMIT);
            }
        }
        ReleaseSRWLockExclusive(&mem_lock);
        BroadcastInvalidate(caller, addr, size);
        return 0;
    }

    int Protect(Cpu* caller, u64 addr, u64 size, u32 prot) {
        if ((addr | size) & (kPage - 1) || size == 0 || addr >= kSpace || size > kSpace - addr || (prot & ~7u)) return 1;
        AcquireSRWLockExclusive(&mem_lock);
        if (!IsMappedLocked(addr, size)) {
            ReleaseSRWLockExclusive(&mem_lock);
            return 2;
        }
        const DWORD win_prot = (prot & 2) ? PAGE_READWRITE : ((prot & 1) ? PAGE_READONLY : PAGE_NOACCESS);
        bool had_code = false;
        const u64 end_p = (addr + size) >> kPageBits;
        u64 run_start = 0;
        bool in_run = false;
        for (u64 p = addr >> kPageBits; p < end_p; p++) {
            protection[p] = static_cast<u8>(prot);
            table[p] = ((prot & 3) == 3 && mapped[p] != 3)
                ? reinterpret_cast<void*>(reinterpret_cast<uintptr_t>(page_host[p]) - static_cast<uintptr_t>(p << kPageBits))
                : nullptr;
            if (code[p]) {
                had_code = true;
                code[p] = 0;
            }
            if (mapped[p] == 1) {
                if (!in_run) {
                    run_start = p;
                    in_run = true;
                }
            } else if (in_run) {
                DWORD old_prot = 0;
                VirtualProtect(base + (run_start << kPageBits), (p - run_start) << kPageBits, win_prot, &old_prot);
                in_run = false;
            }
        }
        if (in_run) {
            DWORD old_prot = 0;
            VirtualProtect(base + (run_start << kPageBits), (end_p - run_start) << kPageBits, win_prot, &old_prot);
        }
        ReleaseSRWLockExclusive(&mem_lock);
        if (had_code) {
            BroadcastInvalidate(caller, addr, size);
        }
        return 0;
    }

    void CopyDirectLocked(u64 vaddr, void* dst, size_t len) const {
        u8* out = static_cast<u8*>(dst);
        while (len > 0) {
            u64 page = vaddr >> kPageBits;
            size_t off = static_cast<size_t>(vaddr & (kPage - 1));
            size_t chunk = std::min(len, static_cast<size_t>(kPage - off));
            std::memcpy(out, page_host[page] + off, chunk);
            vaddr += chunk;
            out += chunk;
            len -= chunk;
        }
    }

    void WriteDirectLocked(u64 vaddr, const void* src, size_t len) {
        const u8* inp = static_cast<const u8*>(src);
        while (len > 0) {
            u64 page = vaddr >> kPageBits;
            size_t off = static_cast<size_t>(vaddr & (kPage - 1));
            size_t chunk = std::min(len, static_cast<size_t>(kPage - off));
            std::memcpy(page_host[page] + off, inp, chunk);
            vaddr += chunk;
            inp += chunk;
            len -= chunk;
        }
    }

    int ReadHost(u64 addr, void* buf, size_t len) {
        if (len == 0) return 0;
        AcquireSRWLockShared(&mem_lock);
        if (!IsMappedLocked(addr, len)) {
            ReleaseSRWLockShared(&mem_lock);
            return 1;
        }
        bool needs_unprotect = false;
        for (u64 p = addr >> kPageBits; p <= (addr + len - 1) >> kPageBits; p++) {
            if ((mapped[p] == 1 || mapped[p] == 3) && (protection[p] & 1) == 0) {
                needs_unprotect = true;
                break;
            }
        }
        if (!needs_unprotect) {
            if (!CommitRangeLocked(addr, len)) {
                ReleaseSRWLockShared(&mem_lock);
                return 1;
            }
            CopyDirectLocked(addr, buf, len);
            ReleaseSRWLockShared(&mem_lock);
            return 0;
        }
        ReleaseSRWLockShared(&mem_lock);

        AcquireSRWLockExclusive(&mem_lock);
        if (!IsMappedLocked(addr, len)) {
            ReleaseSRWLockExclusive(&mem_lock);
            return 1;
        }
        u8* out = static_cast<u8*>(buf);
        u64 cur = addr;
        size_t rem = len;
        while (rem > 0) {
            u64 page = cur >> kPageBits;
            size_t off = static_cast<size_t>(cur & (kPage - 1));
            size_t chunk = std::min(rem, static_cast<size_t>(kPage - off));
            DWORD old_prot = 0;
            bool unprot = false;
            CommitPage(page);
            if (mapped[page] == 3) {
                ReleaseSRWLockExclusive(&mem_lock);
                return 1;  // out of host memory
            }
            if (mapped[page] == 1 && (protection[page] & 1) == 0) {
                unprot = VirtualProtect(page_host[page], kPage, PAGE_READONLY, &old_prot) != 0;
            }
            std::memcpy(out, page_host[page] + off, chunk);
            if (unprot) {
                VirtualProtect(page_host[page], kPage, old_prot, &old_prot);
            }
            cur += chunk;
            out += chunk;
            rem -= chunk;
        }
        ReleaseSRWLockExclusive(&mem_lock);
        return 0;
    }

    int WriteHost(Cpu* caller, u64 addr, const void* buf, size_t len) {
        if (len == 0) return 0;
        AcquireSRWLockShared(&mem_lock);
        if (!IsMappedLocked(addr, len)) {
            ReleaseSRWLockShared(&mem_lock);
            return 1;
        }
        bool needs_unprotect = false;
        bool had_code = false;
        for (u64 p = addr >> kPageBits; p <= (addr + len - 1) >> kPageBits; p++) {
            if ((mapped[p] == 1 || mapped[p] == 3) && (protection[p] & 2) == 0) {
                needs_unprotect = true;
            }
            if (code[p]) had_code = true;
        }
        if (!needs_unprotect) {
            if (!CommitRangeLocked(addr, len)) {
                ReleaseSRWLockShared(&mem_lock);
                return 1;
            }
            WriteDirectLocked(addr, buf, len);
            ReleaseSRWLockShared(&mem_lock);
            if (had_code) BroadcastInvalidate(caller, addr, len);
            return 0;
        }
        ReleaseSRWLockShared(&mem_lock);

        AcquireSRWLockExclusive(&mem_lock);
        if (!IsMappedLocked(addr, len)) {
            ReleaseSRWLockExclusive(&mem_lock);
            return 1;
        }
        had_code = false;
        const u8* inp = static_cast<const u8*>(buf);
        u64 cur = addr;
        size_t rem = len;
        while (rem > 0) {
            u64 page = cur >> kPageBits;
            if (code[page]) had_code = true;
            size_t off = static_cast<size_t>(cur & (kPage - 1));
            size_t chunk = std::min(rem, static_cast<size_t>(kPage - off));
            DWORD old_prot = 0;
            bool unprot = false;
            CommitPage(page);
            if (mapped[page] == 3) {
                ReleaseSRWLockExclusive(&mem_lock);
                if (had_code) BroadcastInvalidate(caller, addr, len);
                return 1;  // out of host memory
            }
            if (mapped[page] == 1 && (protection[page] & 2) == 0) {
                unprot = VirtualProtect(page_host[page], kPage, PAGE_READWRITE, &old_prot) != 0;
            }
            std::memcpy(page_host[page] + off, inp, chunk);
            if (unprot) {
                VirtualProtect(page_host[page], kPage, old_prot, &old_prot);
            }
            cur += chunk;
            inp += chunk;
            rem -= chunk;
        }
        ReleaseSRWLockExclusive(&mem_lock);
        if (had_code) BroadcastInvalidate(caller, addr, len);
        return 0;
    }
};

static LONG CALLBACK LazyCommitHandler(EXCEPTION_POINTERS* ep) {
    if (ep->ExceptionRecord->ExceptionCode != EXCEPTION_ACCESS_VIOLATION ||
        ep->ExceptionRecord->NumberParameters < 2) {
        return EXCEPTION_CONTINUE_SEARCH;
    }
    u8* addr = reinterpret_cast<u8*>(ep->ExceptionRecord->ExceptionInformation[1]);
    LazyRange hit{nullptr, nullptr, nullptr};
    AcquireSRWLockShared(&g_lazy_lock);
    for (const LazyRange& r : g_lazy_ranges) {
        if (addr >= r.start && addr < r.end) {
            hit = r;
            break;
        }
    }
    ReleaseSRWLockShared(&g_lazy_lock);
    if (!hit.start) {
        return EXCEPTION_CONTINUE_SEARCH;
    }
    if (!hit.space) {
        // A per-page table of some space: plain zero-filled memory, commit 64 KiB at a time.
        u8* page = reinterpret_cast<u8*>(reinterpret_cast<uintptr_t>(addr) & ~uintptr_t(0xffff));
        if (page < hit.start) page = hit.start;
        MEMORY_BASIC_INFORMATION mbi;
        if (VirtualQuery(addr, &mbi, sizeof mbi) && mbi.State == MEM_COMMIT) {
            return EXCEPTION_CONTINUE_SEARCH;
        }
        u64 len = std::min<u64>(0x10000, static_cast<u64>(hit.end - page));
        return (CommitInHandler(page, len, PAGE_READWRITE) || CommitFromReserve(page, len, PAGE_READWRITE))
            ? EXCEPTION_CONTINUE_EXECUTION
            : EXCEPTION_CONTINUE_SEARCH;
    }
    Space* sp = hit.space;
    u64 p = static_cast<u64>(addr - sp->base) >> kPageBits;
    if (sp->mapped[p] != 3) {
        return EXCEPTION_CONTINUE_SEARCH;  // a real fault: let dynarmic / the guest handle it
    }
    // Commit the whole aligned 64 KiB block around it (lazy pages with the same protection):
    // one exception per 16 pages instead of one per page.
    const u8 prot = sp->protection[p];
    const u64 first = p & ~u64(15);
    u64 lo = p, hi = p + 1;
    while (lo > first && sp->mapped[lo - 1] == 3 && sp->protection[lo - 1] == prot) lo--;
    while (hi < first + 16 && hi < kPages && sp->mapped[hi] == 3 && sp->protection[hi] == prot) hi++;
    if (!CommitInHandler(sp->base + (lo << kPageBits), (hi - lo) << kPageBits, WinProt(prot))) {
        // Only the faulting page, from the reserve (inside a host call only).
        if (!CommitFromReserve(sp->base + (p << kPageBits), kPage, WinProt(prot))) {
            return EXCEPTION_CONTINUE_SEARCH;
        }
        lo = p;
        hi = p + 1;
    }
    for (u64 q = lo; q < hi; q++) {
        _InterlockedCompareExchange8(reinterpret_cast<volatile char*>(&sp->mapped[q]), 1, 3);
    }
    return EXCEPTION_CONTINUE_EXECUTION;
}

/** Brackets a host call that passes guest memory to foreign code (GL driver). End returns
 *  1 when the call only completed by spending the emergency reserve (out of memory). */
extern "C" void a2w_host_call_begin() {
    if (t_host_call++ == 0) {
        t_reserve_used = false;
        if (g_reserve_left < kReserveBytes) RefillReserve();
    }
}
/** Tests: make this thread's commits inside host calls fail as if out of memory. */
extern "C" void a2w_test_refuse_host_call_commits(int on) { t_test_refuse = on != 0; }
extern "C" int a2w_host_call_end() {
    if (--t_host_call > 0) return 0;
    bool used = t_reserve_used;
    t_reserve_used = false;
    return used ? 1 : 0;
}

extern "C" int a2w_dyn_space_committed(Space* s, u64 addr) {
    if (addr >= kSpace) return 0;
    u8 m = s->mapped[addr >> kPageBits];
    return (m == 1 || m == 2) ? 1 : 0;
}

inline u64 Untag(const Cpu* c, u64 va) {
    return c->space->precise_faults ? (va & 0x00ff'ffff'ffff'ffffull) : va;
}

template<typename T> T Callbacks::Read(u64 vaddr) {
    u64 va = Untag(cpu, vaddr);
    Space* sp = cpu->space;
    T v{};
    AcquireSRWLockShared(&sp->mem_lock);
    if (sp->AllowsLocked(va, sizeof(T), 1) && sp->CommitRangeLocked(va, sizeof(T))) {
        sp->CopyDirectLocked(va, &v, sizeof(T));
        ReleaseSRWLockShared(&sp->mem_lock);
        return v;
    }
    int is_mapped = sp->FaultKindLocked(va, sizeof(T), 1);
    ReleaseSRWLockShared(&sp->mem_lock);
    if (sp->precise_faults) {
        cpu->RecordFault(va, 0, is_mapped);
    } else {
        char msg[96];
        std::snprintf(msg, sizeof msg, "read from inaccessible or unmapped memory %#llx (%zu bytes)", (unsigned long long)va, sizeof(T));
        cpu->Fail(msg);
    }
    return v;
}

template<typename T> void Callbacks::Write(u64 vaddr, T value) {
    u64 va = Untag(cpu, vaddr);
    Space* sp = cpu->space;
    AcquireSRWLockShared(&sp->mem_lock);
    if (sp->AllowsLocked(va, sizeof(T), 2) && sp->CommitRangeLocked(va, sizeof(T))) {
        sp->WriteDirectLocked(va, &value, sizeof(T));
        ReleaseSRWLockShared(&sp->mem_lock);
        return;
    }
    int is_mapped = sp->FaultKindLocked(va, sizeof(T), 2);
    ReleaseSRWLockShared(&sp->mem_lock);
    if (sp->precise_faults) {
        cpu->RecordFault(va, 1, is_mapped);
    } else {
        char msg[96];
        std::snprintf(msg, sizeof msg, "write to inaccessible or unmapped memory %#llx (%zu bytes)", (unsigned long long)va, sizeof(T));
        cpu->Fail(msg);
    }
}

template<typename T> bool Callbacks::WriteExclusive(u64 vaddr, T value, T expected) {
    u64 va = Untag(cpu, vaddr);
    Space* sp = cpu->space;
    AcquireSRWLockShared(&sp->mem_lock);
    if (!sp->AllowsLocked(va, sizeof(T), 2) || !sp->CommitRangeLocked(va, sizeof(T))) {
        int is_mapped = sp->FaultKindLocked(va, sizeof(T), 2);
        ReleaseSRWLockShared(&sp->mem_lock);
        if (sp->precise_faults) {
            cpu->RecordFault(va, 1, is_mapped);
        } else {
            char msg[96];
            std::snprintf(msg, sizeof msg, "write to inaccessible or unmapped memory %#llx (%zu bytes)", (unsigned long long)va, sizeof(T));
            cpu->Fail(msg);
        }
        return false;
    }
    u64 p0 = va >> kPageBits;
    u64 p1 = (va + sizeof(T) - 1) >> kPageBits;
    if (p0 != p1) {
        T cur{};
        sp->CopyDirectLocked(va, &cur, sizeof(T));
        bool ok = (std::memcmp(&cur, &expected, sizeof(T)) == 0);
        if (ok) {
            sp->WriteDirectLocked(va, &value, sizeof(T));
        }
        ReleaseSRWLockShared(&sp->mem_lock);
        return ok;
    }
    void* p = sp->page_host[p0] + (va & (kPage - 1));
    bool ok = false;
    if constexpr (sizeof(T) == 1) {
        ok = (u8)_InterlockedCompareExchange8((volatile char*)p, (char)value, (char)expected) == expected;
    } else if constexpr (sizeof(T) == 2) {
        ok = (u16)_InterlockedCompareExchange16((volatile short*)p, (short)value, (short)expected) == expected;
    } else if constexpr (sizeof(T) == 4) {
        ok = (u32)_InterlockedCompareExchange((volatile long*)p, (long)value, (long)expected) == expected;
    } else if constexpr (sizeof(T) == 8) {
        ok = (u64)_InterlockedCompareExchange64((volatile long long*)p, (long long)value, (long long)expected) == expected;
    } else {
        long long cmp[2] = {(long long)expected[0], (long long)expected[1]};
        ok = _InterlockedCompareExchange128((volatile long long*)p, (long long)value[1], (long long)value[0], cmp) != 0;
    }
    ReleaseSRWLockShared(&sp->mem_lock);
    return ok;
}

// WKERNEL_PERF: how many compiled blocks repeat within a thread (cache evictions), within
// a process and across processes. Printed every 50000 compiled blocks.
extern "C" void (*a2w_compile_hook)(void* callbacks, std::uint64_t location);
static void CompileHook(void* cbp, std::uint64_t loc) {
    static std::mutex mu;
    static std::unordered_map<const void*, std::unordered_set<u64>> per_space;
    static std::unordered_set<u64> global;
    static std::unordered_map<const void*, std::unordered_set<u64>> per_core;
    static u64 total = 0, uniq_space = 0, uniq_core = 0;
    const void* sp = static_cast<Callbacks*>(static_cast<Dynarmic::A64::UserCallbacks*>(cbp))->cpu->space;
    std::lock_guard<std::mutex> g(mu);
    total++;
    if (per_space[sp].insert(loc).second) uniq_space++;
    if (per_core[cbp].insert(loc).second) uniq_core++;
    global.insert(loc);
    if (total % 50000 == 0) {
        std::fprintf(stderr, "[a2w] compiled blocks: %llu total, %llu unique per thread (%zu), %llu unique per process, %llu unique overall (%zu processes)\n",
                     (unsigned long long)total, (unsigned long long)uniq_core, per_core.size(), (unsigned long long)uniq_space, (unsigned long long)global.size(), per_space.size());
    }
}
struct CompileHookInit {
    CompileHookInit() {
        const char* v = std::getenv("WKERNEL_PERF");
        if (v && v[0] == '1') a2w_compile_hook = CompileHook;
    }
} g_compile_hook_init;

// Guest instructions this host thread has read for translation (WKERNEL_PERF).
static thread_local u64 t_code_reads = 0;
extern "C" u64 a2w_thread_code_reads() { return t_code_reads; }

std::optional<u32> Callbacks::MemoryReadCode(u64 vaddr) {
    t_code_reads++;
    Space* sp = cpu->space;
    AcquireSRWLockShared(&sp->mem_lock);
    if (!sp->AllowsLocked(vaddr, 4, 4)) {
        ReleaseSRWLockShared(&sp->mem_lock);
        return std::nullopt;  // raises NoExecuteFault
    }
    u64 p = vaddr >> kPageBits;
    sp->code[p] = 1;
    if ((sp->mapped[p] == 1 || sp->mapped[p] == 3) && (sp->protection[p] & 1) == 0) {
        ReleaseSRWLockShared(&sp->mem_lock);
        u32 insn = 0;
        if (sp->ReadHost(vaddr, &insn, 4) != 0) return std::nullopt;
        return insn;
    }
    if (!sp->CommitRangeLocked(vaddr, 4)) {
        ReleaseSRWLockShared(&sp->mem_lock);
        return std::nullopt;  // out of host memory
    }
    u32 insn = 0;
    sp->CopyDirectLocked(vaddr, &insn, 4);
    ReleaseSRWLockShared(&sp->mem_lock);
    return insn;
}

void Callbacks::InterpreterFallback(u64 pc, size_t n) {
    char msg[128];
    std::snprintf(msg, sizeof msg, "unsupported instruction at pc %#llx (%zu instructions)", (unsigned long long)pc, n);
    cpu->Fail(msg);
}

void Callbacks::CallSVC(u32 swi) {
    cpu->svc = swi;
    cpu->jit->HaltExecution(kHaltSvc);
}

void Callbacks::ExceptionRaised(u64 pc, Dynarmic::A64::Exception e) {
    using E = Dynarmic::A64::Exception;
    // Hints are harmless in user code; the JIT continues after them.
    if (e == E::Yield || e == E::WaitForEvent || e == E::SendEvent || e == E::SendEventLocal ||
        e == E::WaitForInterrupt) {
        return;
    }
    if (e == E::NoExecuteFault && cpu->space->precise_faults) {
        AcquireSRWLockShared(&cpu->space->mem_lock);
        int is_mapped = cpu->space->IsMappedLocked(pc, 4) ? 1 : 0;
        ReleaseSRWLockShared(&cpu->space->mem_lock);
        cpu->RecordFault(pc, 0, is_mapped);
        return;
    }
    const char* what = "exception";
    switch (e) {
    case E::UnallocatedEncoding: what = "undefined instruction"; break;
    case E::ReservedValue: what = "reserved value"; break;
    case E::UnpredictableInstruction: what = "unpredictable instruction"; break;
    case E::Breakpoint: what = "breakpoint (brk)"; break;
    case E::NoExecuteFault: what = "jump to unmapped memory"; break;
    default: break;
    }
    u32 insn = 0;
    if (cpu->space->IsMapped(pc, 4)) cpu->space->ReadHost(pc, &insn, 4);
    char msg[128];
    std::snprintf(msg, sizeof msg, "%s at pc %#llx (insn %08x)", what, (unsigned long long)pc, insn);
    cpu->Fail(msg);
}

void Callbacks::InstructionCacheOperationRaised(Dynarmic::A64::InstructionCacheOperation op, u64 value) {
    using Op = Dynarmic::A64::InstructionCacheOperation;
    switch (op) {
    case Op::InvalidateByVAToPoU:
        cpu->space->BroadcastInvalidate(cpu, value & ~63ull, 64);
        break;
    case Op::InvalidateAllToPoU:
    case Op::InvalidateAllToPoUInnerSharable:
        cpu->space->BroadcastClearCache(cpu);
        break;
    }
}

// Dynarmic/Xbyak may throw (code cache exhaustion, bad_alloc). Nothing may unwind
// across the C ABI into Rust, so every entry point that can throw is guarded.
template<typename F, typename R>
R Guard(const char* what, R fail, F&& fn) {
    try {
        return fn();
    } catch (const std::exception& e) {
        std::fprintf(stderr, "[a2w] C++ exception in %s: %s\n", what, e.what());
        std::fflush(stderr);
    } catch (...) {
        std::fprintf(stderr, "[a2w] C++ exception in %s: unknown\n", what);
        std::fflush(stderr);
    }
    return fail;
}

// TEMP diagnostics: report where an unhandled exception came from.
[[maybe_unused]] void PrintFrame(int i, void* addr) {
    HMODULE mod = nullptr;
    char path[MAX_PATH]{};
    GetModuleHandleExA(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT,
                       static_cast<LPCSTR>(addr), &mod);
    if (mod) {
        GetModuleFileNameA(mod, path, MAX_PATH);
        const char* slash = std::strrchr(path, '\\');
        const char* name = slash ? slash + 1 : path;
        std::fprintf(stderr, "  #%d %s+0x%llx\n", i, name,
                     (unsigned long long)((uintptr_t)addr - (uintptr_t)mod));
    } else {
        std::fprintf(stderr, "  #%d %p\n", i, addr);
    }
}

LONG WINAPI A2wUnhandledFilter(EXCEPTION_POINTERS* ep) {
    std::fprintf(stderr, "[a2w] unhandled exception code=%08lx address=%p\n",
                 (unsigned long)ep->ExceptionRecord->ExceptionCode,
                 ep->ExceptionRecord->ExceptionAddress);
    if (ep->ExceptionRecord->NumberParameters > 0) {
        std::fprintf(stderr, "  param0=%p\n",
                     (void*)(uintptr_t)ep->ExceptionRecord->ExceptionInformation[0]);
    }
    void* frames[40];
    USHORT n = CaptureStackBackTrace(0, 40, frames, nullptr);
    for (USHORT i = 0; i < n; i++) PrintFrame(i, frames[i]);
    std::fflush(stderr);
    return EXCEPTION_EXECUTE_HANDLER;
}

void A2wTerminate() {
    std::fprintf(stderr, "[a2w] std::terminate called\n");
    std::fflush(stderr);
    std::abort();
}

struct A2wCrashInit {
    A2wCrashInit() {
        SetUnhandledExceptionFilter(A2wUnhandledFilter);
        std::set_terminate(A2wTerminate);
    }
} g_a2w_crash_init;

Cpu* CreateCoreUnsafe(Space* space, u64 code_cache_bytes) {
    if (!space) return nullptr;
    size_t id = space->AllocateCoreId();
    if (id == SIZE_MAX) {
        static std::atomic<bool> warned{false};
        if (!warned.exchange(true)) {
            std::fprintf(stderr, "[a2w] out of guest thread slots (%zu per process); clone fails with EAGAIN\n",
                         kMaxCores);
            std::fflush(stderr);
        }
        return nullptr;
    }

    space->AddRef();
    auto* c = new Cpu();
    c->space = space;
    c->processor_id = id;


    Dynarmic::A64::UserConfig conf;
    conf.callbacks = &c->cb;
    conf.global_monitor = &space->monitor;
    conf.processor_id = id;
    conf.tpidr_el0 = &c->tpidr;
    conf.tpidrro_el0 = &c->tpidrro;
    conf.page_table = space->table;
    conf.page_table_address_space_bits = kSpaceBits;
    conf.silently_mirror_page_table = false;
    conf.absolute_offset_page_table = true;
    conf.detect_misaligned_access_via_page_table = 16 | 32 | 64 | 128;
    conf.only_detect_misalignment_via_page_table_on_page_boundary = true;
    conf.fastmem_pointer = reinterpret_cast<uintptr_t>(space->base);
    conf.fastmem_address_space_bits = kSpaceBits;
    conf.silently_mirror_fastmem = false;
    conf.recompile_on_fastmem_failure = true;
    conf.fastmem_exclusive_access = false;
    conf.check_halt_on_memory_access = space->precise_faults;
    conf.enable_cycle_counting = false;
    conf.wall_clock_cntpct = true;
    conf.code_cache_size = static_cast<size_t>(code_cache_bytes);
    MEMORYSTATUSEX ms0{};
    ms0.dwLength = sizeof ms0;
    GlobalMemoryStatusEx(&ms0);
    try {
        c->jit = std::make_unique<Dynarmic::A64::Jit>(conf);
    } catch (...) {
        // Dynarmic/Xbyak commit the whole code cache up front; on a machine with a
        // small commit limit that can fail. Undo the bookkeeping so the caller can
        // retry with a smaller cache.
        c->space = nullptr;
        delete c;
        space->FreeCoreId(id);
        space->Release();
        throw;
    }
    space->RegisterCore(c);
    MEMORYSTATUSEX ms1{};
    ms1.dwLength = sizeof ms1;
    GlobalMemoryStatusEx(&ms1);
    if (std::getenv("A2W_CORE_LOG")) {
        std::fprintf(stderr,
                     "[a2w] core #%llu (%llu MiB code cache): committed %lld KiB (system commit avail %llu MiB)\n",
                     (unsigned long long)id,
                     (unsigned long long)(code_cache_bytes >> 20),
                     (long long)(((__int64)ms0.ullAvailPageFile - (__int64)ms1.ullAvailPageFile) >> 10),
                     (unsigned long long)(ms1.ullAvailPageFile >> 20));
        std::fflush(stderr);
    }
    return c;
}

// Budget for the JIT code committed by all code caches together (dynarmic
// perf-jit-commit-budget.patch): a quarter of the per-process or job commit limit when the
// host runs under one, else 1 GiB (the Launcher3 -> Settings run commits ~0.5 GiB of code).
// A2W_JIT_COMMIT_MIB overrides; 0 means no budget.
extern "C" std::atomic<size_t> a2w_jit_commit_limit;
static void SetJitCommitBudget() {
    static std::once_flag once;
    std::call_once(once, [] {
        u64 budget = 1024ull << 20;
        JOBOBJECT_EXTENDED_LIMIT_INFORMATION li{};
        if (QueryInformationJobObject(nullptr, JobObjectExtendedLimitInformation, &li, sizeof li, nullptr)) {
            u64 limit = 0;
            if (li.BasicLimitInformation.LimitFlags & JOB_OBJECT_LIMIT_PROCESS_MEMORY) limit = li.ProcessMemoryLimit;
            if ((li.BasicLimitInformation.LimitFlags & JOB_OBJECT_LIMIT_JOB_MEMORY) &&
                (limit == 0 || li.JobMemoryLimit < limit)) {
                limit = li.JobMemoryLimit;
            }
            if (limit != 0) budget = std::min<u64>(budget, limit / 4);
        }
        if (const char* v = std::getenv("A2W_JIT_COMMIT_MIB")) budget = std::strtoull(v, nullptr, 10) << 20;
        a2w_jit_commit_limit.store(static_cast<size_t>(budget));
    });
}

Cpu* CreateCore(Space* space, u64 code_cache_bytes) {
    SetJitCommitBudget();
    // The cache is reserved up front but committed as it fills (block_of_code.cpp), so a big
    // reservation costs address space, not memory. A small one fills up and dynarmic then
    // throws every block away and compiles them again: with 8-16 MiB that was most of the
    // compile work during app start (each block compiled ~3-5 times by the same thread).
    // 64 MiB: no thread came near it in the Launcher3 -> Settings run; A2W_CODE_CACHE_MIB
    // overrides.
    static const u64 min_cache = [] {
        u64 mib = 64;
        if (const char* v = std::getenv("A2W_CODE_CACHE_MIB")) mib = std::strtoull(v, nullptr, 10);
        return std::max<u64>(mib, 4) * 1024 * 1024;
    }();
    if (code_cache_bytes < min_cache) code_cache_bytes = min_cache;
    u64 size = code_cache_bytes;
    int floor_retries = 0;
    for (;;) {
        if (size < 4 * 1024 * 1024) size = 4 * 1024 * 1024;
        try {
            Cpu* c = CreateCoreUnsafe(space, size);
            if (c && size != code_cache_bytes) {
                std::fprintf(stderr,
                             "[a2w] core created with a reduced %llu MiB code cache (commit pressure)\n",
                             (unsigned long long)(size >> 20));
                std::fflush(stderr);
            }
            return c;
        } catch (const std::exception& e) {
            if (size <= 4 * 1024 * 1024) {
                // A refused commit is often transient (pagefile growing): wait a little first.
                if (floor_retries++ < 25) {
                    Sleep(80);
                    continue;
                }
                std::fprintf(stderr, "[a2w] CreateCore failed at the 4 MiB floor: %s\n", e.what());
                std::fflush(stderr);
                return nullptr;
            }
            size /= 2;
        } catch (...) {
            std::fprintf(stderr, "[a2w] CreateCore failed with an unknown exception\n");
            std::fflush(stderr);
            return nullptr;
        }
    }
}

}  // namespace

extern "C" {

void a2w_dyn_free(Cpu* c);

Cpu* a2w_dyn_new_with_cache(u64 code_cache_bytes, int precise_faults) {
    Space* s = Space::Create(precise_faults != 0);
    if (!s) return nullptr;
    Cpu* c = CreateCore(s, code_cache_bytes);
    s->Release();  // initial ref transferred to Cpu; null out if CreateCore failed
    return c;
}

Cpu* a2w_dyn_new() {
    return a2w_dyn_new_with_cache(64 * 1024 * 1024, 0);
}

Cpu* a2w_dyn_clone_core(Cpu* parent, u64 code_cache_bytes) {
    if (!parent) return nullptr;
    return CreateCore(parent->space, code_cache_bytes);
}

void a2w_dyn_free(Cpu* c) {
    if (!c) return;
    Space* s = c->space;
    s->UnregisterCore(c);
    c->jit.reset();
    s->FreeCoreId(c->processor_id);
    s->Release();
    delete c;
}

Space* a2w_dyn_space_from_cpu(Cpu* c) {
    if (!c) return nullptr;
    c->space->AddRef();
    return c->space;
}

Space* a2w_dyn_space_clone(Space* s) {
    if (!s) return nullptr;
    s->AddRef();
    return s;
}

void a2w_dyn_space_free(Space* s) {
    if (s) s->Release();
}

Cpu* a2w_dyn_core_from_space(Space* s, u64 code_cache_bytes) {
    return CreateCore(s, code_cache_bytes);
}

u8* a2w_dyn_space_base(Space* s) { return s->base; }
int a2w_dyn_space_map(Space* s, u64 addr, u64 size) { return s->Map(addr, size); }
int a2w_dyn_space_map_external(Space* s, u64 addr, u64 size, u8* host_ptr, u32 prot) {
    return s->MapExternal(nullptr, addr, size, host_ptr, prot);
}
int a2w_dyn_space_unmap(Space* s, u64 addr, u64 size) { return s->Unmap(nullptr, addr, size); }
int a2w_dyn_space_protect(Space* s, u64 addr, u64 size, u32 prot) { return s->Protect(nullptr, addr, size, prot); }
int a2w_dyn_space_is_mapped(Space* s, u64 addr, u64 size) { return s->IsMapped(addr, size) ? 1 : 0; }
// Commits the lazily mapped pages of a range before the host writes it directly (snapshot
// restore). 0 on success, 1 when out of host memory.
int a2w_dyn_space_commit(Space* s, u64 addr, u64 size) {
    AcquireSRWLockShared(&s->mem_lock);
    bool ok = s->CommitRangeLocked(addr, size);
    ReleaseSRWLockShared(&s->mem_lock);
    return ok ? 0 : 1;
}
int a2w_dyn_space_read(Space* s, u64 addr, void* buf, size_t len) { return s->ReadHost(addr, buf, len); }
int a2w_dyn_space_write(Space* s, u64 addr, const void* buf, size_t len) { return s->WriteHost(nullptr, addr, buf, len); }
void a2w_dyn_space_invalidate_cache(Space* s, u64 addr, u64 size) { s->BroadcastInvalidate(nullptr, addr, size); }

u8* a2w_dyn_base(Cpu* c) { return c->space->base; }
// Host address of guest `addr`: base + addr, except in pages mapped from elsewhere
// (MapExternal: memfd / ashmem shared memory), which live at their own host pointer.
u8* a2w_dyn_host_addr(Cpu* c, u64 addr) {
    Space* s = c->space;
    if (addr >= kSpace) return nullptr;
    u64 p = addr >> kPageBits;
    if (s->mapped[p] == 2 && s->page_host[p]) return s->page_host[p] + (addr & (kPage - 1));
    return s->base + addr;
}
int a2w_dyn_map(Cpu* c, u64 addr, u64 size) { return c->space->Map(addr, size); }
int a2w_dyn_map_external(Cpu* c, u64 addr, u64 size, u8* host_ptr, u32 prot) {
    return c->space->MapExternal(c, addr, size, host_ptr, prot);
}
int a2w_dyn_unmap(Cpu* c, u64 addr, u64 size) { return c->space->Unmap(c, addr, size); }
int a2w_dyn_protect(Cpu* c, u64 addr, u64 size, u32 prot) { return c->space->Protect(c, addr, size, prot); }

int a2w_dyn_read(Cpu* c, u64 addr, void* buf, size_t len) {
    return c->space->ReadHost(Untag(c, addr), buf, len);
}

int a2w_dyn_write(Cpu* c, u64 addr, const void* buf, size_t len) {
    return c->space->WriteHost(c, Untag(c, addr), buf, len);
}

void a2w_dyn_invalidate_cache(Cpu* c, u64 addr, u64 size) {
    c->space->BroadcastInvalidate(c, addr, size);
}

u64 a2w_dyn_get_x(Cpu* c, u32 n) { return c->jit->GetRegister(n); }
void a2w_dyn_set_x(Cpu* c, u32 n, u64 v) { c->jit->SetRegister(n, v); }
void a2w_dyn_get_v(Cpu* c, u32 n, u64* out) {
    auto v = c->jit->GetVectors()[n];
    out[0] = v[0];
    out[1] = v[1];
}
void a2w_dyn_set_v(Cpu* c, u32 n, u64 lo, u64 hi) { c->jit->SetVector(n, {lo, hi}); }
u64 a2w_dyn_get_sp(Cpu* c) { return c->jit->GetSP(); }
void a2w_dyn_set_sp(Cpu* c, u64 v) { c->jit->SetSP(v); }
u64 a2w_dyn_get_pc(Cpu* c) { return c->jit->GetPC(); }
void a2w_dyn_set_pc(Cpu* c, u64 v) { c->jit->SetPC(v); }
u64 a2w_dyn_get_tpidr(Cpu* c) { return c->tpidr; }
void a2w_dyn_set_tpidr(Cpu* c, u64 v) { c->tpidr = v; }

/// Runs from the current PC. Returns 0 after an `svc`, 1 on an error, 2 on preempt, 3 on memory fault.
int a2w_dyn_run(Cpu* c, u32* svc) {
    return Guard("a2w_dyn_run", 1, [&] {
        // ClearHalt BEFORE DrainInvalidations so any concurrent QueueInvalidate after ClearHalt
        // raises a fresh halt inside jit->Run().
        c->jit->ClearHalt(kHaltInvalidate);
        c->DrainInvalidations();
        int oom_retries = 0;
        for (;;) {
            auto r = c->jit->Run();
            if ((r & kHaltInvalidate) != Dynarmic::HaltReason{}) {
                c->jit->ClearHalt(kHaltInvalidate);
                c->DrainInvalidations();
            }
            if ((r & Dynarmic::HaltReason::JitOutOfMemory) != Dynarmic::HaltReason{}) {
                // Compiling the next block ran out of host memory; dynarmic dropped its code
                // cache. Host memory pressure is often transient, so wait and retry for a
                // while before failing this thread (and with it only this guest process).
                c->jit->ClearHalt(Dynarmic::HaltReason::JitOutOfMemory);
                if (oom_retries++ == 0) {
                    std::fprintf(stderr, "[a2w] JIT out of host memory at pc %#llx; retrying\n",
                                 (unsigned long long)c->jit->GetPC());
                    std::fflush(stderr);
                }
                if (oom_retries > 25) {
                    c->Fail("JIT out of host memory");
                    c->jit->ClearHalt(kHaltError | kHaltSvc);
                    return 1;
                }
                Sleep(80);
                continue;
            }
            if ((r & Dynarmic::HaltReason::MemoryAbort) != Dynarmic::HaltReason{}) {
                c->jit->ClearHalt(Dynarmic::HaltReason::MemoryAbort);
                return 3;
            }
            if ((r & kHaltError) != Dynarmic::HaltReason{}) {
                c->jit->ClearHalt(kHaltError | kHaltSvc);
                return 1;
            }
            if ((r & kHaltSvc) != Dynarmic::HaltReason{}) {
                c->jit->ClearHalt(kHaltSvc);
                *svc = c->svc;
                return 0;
            }
            if ((r & kHaltPreempt) != Dynarmic::HaltReason{}) {
                c->jit->ClearHalt(kHaltPreempt);
                return 2;
            }
            auto other = r & ~(kHaltInvalidate);
            if (other != Dynarmic::HaltReason{}) {
                c->jit->ClearHalt(other);
            }
        }
    });
}

void a2w_dyn_get_fault(Cpu* c, u64* addr, int* is_write, int* is_mapped) {
    *addr = c->fault_addr;
    *is_write = c->fault_is_write;
    *is_mapped = c->fault_is_mapped;
}

/// The last error (and clears it). The pointer stays valid until the next call.
const char* a2w_dyn_take_error(Cpu* c) {
    static thread_local std::string last;
    last = std::move(c->error);
    c->error.clear();
    if (last.empty()) last = "unknown error";
    return last.c_str();
}

/// Asks the running JIT to stop at the next block boundary; a2w_dyn_run then returns 2. Safe to
/// call from any host thread. If the JIT is not running, the next a2w_dyn_run returns 2 at once.
void a2w_dyn_preempt(Cpu* c) { c->jit->HaltExecution(kHaltPreempt); }

struct A2wContext {
    u64 x[31];
    u64 v[64];
    u64 sp, pc, tpidr;
    u32 pstate, fpcr, fpsr, pad;
};

void a2w_dyn_save(Cpu* c, A2wContext* out) {
    auto x = c->jit->GetRegisters();
    std::memcpy(out->x, x.data(), sizeof out->x);
    auto v = c->jit->GetVectors();
    for (int i = 0; i < 32; i++) {
        out->v[2 * i] = v[i][0];
        out->v[2 * i + 1] = v[i][1];
    }
    out->sp = c->jit->GetSP();
    out->pc = c->jit->GetPC();
    out->tpidr = c->tpidr;
    out->pstate = c->jit->GetPstate();
    out->fpcr = c->jit->GetFpcr();
    out->fpsr = c->jit->GetFpsr();
}

void a2w_dyn_load(Cpu* c, const A2wContext* in) {
    std::array<u64, 31> x;
    std::memcpy(x.data(), in->x, sizeof in->x);
    c->jit->SetRegisters(x);
    std::array<Dynarmic::A64::Vector, 32> v;
    for (int i = 0; i < 32; i++) v[i] = {in->v[2 * i], in->v[2 * i + 1]};
    c->jit->SetVectors(v);
    c->jit->SetSP(in->sp);
    c->jit->SetPC(in->pc);
    c->tpidr = in->tpidr;
    c->jit->SetPstate(in->pstate);
    c->jit->SetFpcr(in->fpcr);
    c->jit->SetFpsr(in->fpsr);
    c->jit->ClearExclusiveState();
}

}  // extern "C"
