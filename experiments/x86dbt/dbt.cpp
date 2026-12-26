// x86_64-to-x86_64 dynamic binary translator for Windows user mode.
// Supports:
//   - Static ET_EXEC and dynamically linked ET_DYN + PT_INTERP (/system/bin/linker64)
//   - Full 64-bit guest address space (PIE, linker, shared libs, mmap)
//   - Multithreading via per-thread Ctx in Windows TEB TLS slots (gs:[0x1480 + slot*8])
//   - fs: (bionic TLS) and gs: (ART thread register) emulation
//   - POSIX signals (rt_sigaction, rt_sigprocmask, sigaltstack, rt_sigreturn, VEH SIGSEGV/SIGFPE/SIGILL)
//   - JIT / self-modifying code invalidation via PAGE_READONLY + VEH write tracking
//   - Android and Ubuntu rootfs VFS (--rootfs <dir>, .wkernel-symlinks.tsv)
//   - fork, execve, wait, pipes and terminals (linux_proc.inc)
#define WIN32_LEAN_AND_MEAN
#define _CRT_SECURE_NO_WARNINGS
#define NOMINMAX
#include <winsock2.h>
#include <ws2tcpip.h>
#include <afunix.h>
#include <windows.h>
#include <winioctl.h>
#include <iphlpapi.h>
#include <mmdeviceapi.h>
#include <audioclient.h>
#undef small // of rpcndr.h
#include <psapi.h>
#include <io.h>
#include <fcntl.h>
#include <sddl.h>

#include <Zydis/Zydis.h>

#include <intrin.h>
#include <nmmintrin.h>

#include <algorithm>
#include <functional>
#include <array>
#include <atomic>
#include <bit>
#include <charconv>
#include <cstdarg>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <fstream>
#include <map>
#include <memory>
#include <mutex>
#include <shared_mutex>
#include <sstream>
#include <filesystem>
#include <string>
#include <unordered_map>
#include <unordered_set>
#include <vector>
#include <memory>
#include <climits>
#include <deque>
#include <set>

// Windows enlarges its page file at once when somebody asks for more memory than there is left, and
// makes it smaller again when it is not needed. False: it cannot.
static unsigned long long commit_left() { MEMORYSTATUSEX m{sizeof m}; GlobalMemoryStatusEx(&m); return m.ullAvailPageFile; }
static bool grow_page_file() {
    LPVOID p = VirtualAlloc(nullptr, commit_left() + (512ull << 20), MEM_RESERVE | MEM_COMMIT, PAGE_READWRITE);
    if (p) VirtualFree(p, 0, MEM_RELEASE);
    return p != nullptr;
}
static LPVOID patient_alloc(LPVOID at, SIZE_T n, DWORD type, DWORD prot) {
    for (int i = 0;; i++) {
        LPVOID p = VirtualAlloc(at, n, type, prot);
        if (p || !(type & MEM_COMMIT) || i == 150 || (GetLastError() != ERROR_COMMITMENT_LIMIT && GetLastError() != ERROR_NOT_ENOUGH_MEMORY && GetLastError() != ERROR_NO_SYSTEM_RESOURCES)) return p;
        if (!grow_page_file()) Sleep(20);
    }
}
#define VirtualAlloc patient_alloc

#pragma comment(lib, "synchronization.lib")
#pragma comment(lib, "advapi32.lib")

typedef uint8_t u8;
typedef uint16_t u16;
typedef uint32_t u32;
#pragma comment(lib, "ws2_32.lib")
#pragma comment(lib, "iphlpapi.lib")
#pragma comment(lib, "ole32.lib")

typedef int16_t i16;
typedef int32_t i32;
typedef int64_t i64;
typedef uint64_t u64;

// ---- Guest / Translator address layout ----
// Keep low 4 GiB clear for ET_EXEC / ART compressed heap; PIE at 0x5555..., linker at 0x5556...,
// dynamic mmap pool at 0x6000..., x86dbt code cache at 0x6800....
static const u64 MAIN_PIE_BIAS = 0x0000555500000000ull;
static const u64 INTERP_BIAS   = 0x0000555600000000ull;
static const u64 MMAP_MIN_ADDR = 0x0000600000000000ull;
static const u64 MMAP_MAX_ADDR = 0x000067FF00000000ull;
static const u64 STACK_TOP     = 0x000067FFFE000000ull;
static u64 g_stack_size = 8ull << 20; // of the main thread; all of it is committed, see start_program
static const u64 SIGRET_PAGE   = 0x000067FFFF000000ull; // and behind it the vdso, see vdso.c
static const u64 CACHE_ADDR    = 0x0000680000000000ull;
static const u64 CACHE_SIZE    = 128ull << 20;

static const u32 TABLE_BITS = 16;
static const u32 TABLE_SIZE = 1u << TABLE_BITS;

enum Kind : u64 { K_DIRECT = 1, K_INDIRECT = 2, K_SYSCALL = 3, K_FAULT = 4, K_SIGDELIVER = 5, K_ASYNC = 6, K_STORE = 7, K_HOOK = 8 };

// Where indirect jumps look up translated code, by 16 bits of a CRC of the guest's address: one table for all
// threads. The CRC is one instruction that leaves the flags alone. The low bits of the address itself are not
// enough: what Berberis makes begins every 64 bytes, and all of it had to share a thousand entries.
// An entry is the address of a block, and the block's guest address stands in the
// 8 bytes before it. So an entry changes at once, and what was read always fits together.
static u64* g_table = nullptr;
static u64 g_no_block[2] = {~0ull, 0xCCCCCCCCCCCCCCCCull}; // what the unused ones point to
static u64& table_entry(u64 guest) { return g_table[(u16)_mm_crc32_u64(0, guest)]; }
static void clear_table() {
    if (!g_table) g_table = (u64*)VirtualAlloc(nullptr, TABLE_SIZE * 8, MEM_RESERVE | MEM_COMMIT, PAGE_READWRITE);
    if (g_table) for (u32 i = 0; i < TABLE_SIZE; i++) g_table[i] = (u64)&g_no_block[1];
}

struct alignas(64) Ctx {
    u64 gpr[16];          // rax rcx rdx rbx rsp rbp rsi rdi r8..r15
    u64 rflags;
    u64 next_rip;
    u64 site;             // rel32 field to link, 0 if none
    u64 kind;
    u64 host_rsp;
    u64 jmp_target;
    u64 s1, s2, s3, tmp;  // scratch for translated code
    u64 fs_base, gs_base;
    u64 tid;
    u64 clear_child_tid;
    u64 sigmask;
    u64 altstack_sp;
    u64 altstack_size;
    u32 altstack_flags;
    u32 pending_sig;
    u64 fault_addr;
    u64 fault_rip;
    u64 fault_err;
    u64 xsave_ptr;        // points to 64B-aligned xsave area right after Ctx
    HANDLE thread;              // this thread
    HANDLE wake_ev;             // ends its waits when a signal comes, see poke_thread
    HANDLE io_ev;               // for its pipe reads and writes, see pipe_io
    HANDLE poll_ev;             // ends a wait for sockets, see poll_round
    int poll_number;            // its name, for other processes
    HANDLE poll_ev_there;       // the same in the process that owns the sockets
    std::atomic<bool> cancellable;   // in a pipe read or write that may be cancelled
    std::atomic<void*> futex_addr;   // what it waits on, if it does
    std::atomic<bool> futex_poked;
    int thread_slot;            // in Shared::threads, 0 for the main thread
    char comm[16];
    std::atomic<u64> tpending;  // signals sent to this thread
    u64 saved_mask;             // sigmask from before rt_sigsuspend, for the handler's frame
    bool has_saved_mask;
    struct DirectData* direct;  // the stub that it left by (K_DIRECT)
    std::atomic<int> in_code;   // it may be in translated code, see dbt_forget.inc
    u32 code_epoch;
    std::atomic<bool> parked;   // the process is stopped, and so is this thread
    HANDLE net_pipe;            // to the process that owns the sockets
    u32 net_owed;               // answers of it that nobody has read yet
    struct BinderConn* binder[3]; // to the driver, see linux_binder.inc
    std::atomic<bool> binder_return; // a descriptor of the driver was closed: do not go on waiting for it
    u32 buffer_width;           // of the graphics buffer it was just asked to allocate
    u64 vk_last;                // the Vulkan function it called last
    std::atomic<int> timer_sig; // the signal in `tpending` that is from a timer, and the timer's value
    u64 timer_value;
    int fault_code;             // si_code for the next frame of a fault, 0: as it usually is
    int trap_sig;               // the one it raises for an instruction, see tgkill
};

static const size_t CTX_ALLOC_SIZE = 0x4000; // Ctx, and from the second page on what xsave stores
static const size_t XSAVE_OFF_IN_ALLOC = 0x1000;

// Windows x64 TEB TLS slot offsets: gs:[0x1480 + slot * 8] for slot < 64.
static u32 TEB_TLS_CTX;
static u32 TEB_TLS_TABLE;
static u32 TEB_TLS_FS;
static u32 TEB_TLS_GS;
static u32 TEB_TLS_S1;
static u32 TEB_TLS_S2;
static u32 TEB_TLS_S3;
static u32 TEB_TLS_TMP;
static u32 TEB_TLS_JMP;
static u32 TEB_TLS_SRSP;
static u32 TEB_TLS_GRSP;
static DWORD g_tls_s3_slot, g_tls_ctx_slot, g_tls_table_slot, g_tls_fs_slot, g_tls_gs_slot, g_tls_srsp_slot;

// ---- Statistics ----
static std::atomic<u64> st_blocks{0}, st_guest_bytes{0}, st_host_bytes{0}, st_syscalls{0}, st_links{0}, st_jit_inval{0};
static std::atomic<u64> st_taken_back{0};
static std::atomic<u64> st_exits[9];
static std::atomic<LONGLONG> st_xlate_ticks{0}, st_inval_ticks{0};
static bool g_trace = false;
static bool g_stats = false;

static double qpc_ms(LONGLONG t) {
    static LARGE_INTEGER f;
    if (!f.QuadPart) QueryPerformanceFrequency(&f);
    return t * 1000.0 / f.QuadPart;
}

[[noreturn]] static void exit_proc(int status);

[[noreturn]] static void die(const char* fmt, ...) {
    va_list ap;
    va_start(ap, fmt);
    vfprintf(stderr, fmt, ap);
    va_end(ap);
    fputc('\n', stderr);
    fflush(stderr);
    exit_proc(99 << 8);
}

static void print_stats();

// ---- Global translator & thread registry ----
static SRWLOCK g_xlate_lock = SRWLOCK_INIT;
static void lock_translations() { // exclusively. It is mostly held for a microsecond or two, and going to sleep takes longer
    for (int i = 0; i < 400; i++) { if (TryAcquireSRWLockExclusive(&g_xlate_lock)) return; for (int k = 0; k < 8; k++) _mm_pause(); }
    AcquireSRWLockExclusive(&g_xlate_lock);
}
// What the translator remembers of its code has memory of its own. The zygote shares it with the apps that it forks,
// as it does the code (share_memory): so what is there then is not written to any more, and what an app adds goes to
// new pages. In the heap of the C library new entries would lie between old ones, and every app had soon a copy of
// all of it. All of this is under g_xlate_lock, held exclusively for changes.
struct Pool {
    static const u64 SIZE = 1ull << 30, CHUNK = 64 << 10, BIG = 32 << 10;
    u8 *base = nullptr, *cur = nullptr, *committed = nullptr;
    u8 *own = nullptr;                  // from here on it is this process' own
    u8 *fresh = nullptr, *end = nullptr; // the part that is in use: all of the own, or a half of it, see turn()
    void* free_list[BIG / 16 + 1] = {};
    static size_t round(size_t n) { // to a class, about an eighth apart
        n = (std::max<size_t>(n, 16) + 15) & ~(size_t)15;
        if (n > 128) { size_t step = (size_t)1 << (std::bit_width(n - 1) - 4); n = (n + step - 1) & ~(step - 1); }
        return n;
    }
    void* get(size_t n) {
        n = round(n);
        if (n > BIG) n = (n + 4095) & ~(size_t)4095;
        else if (void* p = free_list[n / 16]) { free_list[n / 16] = *(void**)p; return p; }
        if (!base) {
            base = cur = committed = own = fresh = (u8*)VirtualAlloc(nullptr, SIZE, MEM_RESERVE, PAGE_READWRITE);
            if (!base) die("no address space for the translator (%lu)", GetLastError());
            end = base + SIZE;
        }
        if (n > BIG) cur = (u8*)(((u64)cur + 4095) & ~4095ull);
        if (cur + n > committed) {
            u64 more = ((u64)(cur + n - committed) + CHUNK - 1) & ~(CHUNK - 1);
            if (committed + more > end || !VirtualAlloc(committed, more, MEM_COMMIT, PAGE_READWRITE)) die("no memory for the translator (%lu)", GetLastError());
            committed += more;
        }
        void* p = cur;
        cur += n;
        return p;
    }
    void put(void* p, size_t n) {
        if (p < fresh || p >= end) return; // of all, of a program before this one, or forgotten
        n = round(n);
        if (n > BIG) { VirtualFree(p, (n + 4095) & ~(size_t)4095, MEM_DECOMMIT); return; }
        *(void**)p = free_list[n / 16];
        free_list[n / 16] = p;
    }
    void freeze() {
        cur = own = fresh = committed;
        memset(free_list, 0, sizeof free_list);
    }
    // When everything of its own is forgotten, a process goes on in the other half of its part. What is in this one is
    // given back later (then the first half may grow into the second again), so this can go on for ever.
    u8* middle() const { return (u8*)(((u64)own + (u64)(base + SIZE - own) / 2) & ~(CHUNK - 1)); }
    bool can_turn() const { return fresh >= middle() || committed <= middle(); }
    void turn() {
        if (fresh >= middle()) { fresh = own; end = middle(); } else { fresh = middle(); end = base + SIZE; }
        VirtualFree(fresh, (size_t)(end - fresh), MEM_DECOMMIT); // a fork may have been in the middle of drop_retired()
        cur = committed = fresh;
        memset(free_list, 0, sizeof free_list);
    }
    void turned() { end = base + SIZE; }
    void release() { // everything; the containers are empty
        MEMORY_BASIC_INFORMATION mi;
        for (u8* a = base; a && a < base + SIZE && VirtualQuery(a, &mi, sizeof mi); a = (u8*)mi.BaseAddress + mi.RegionSize) {
            if (mi.State == MEM_FREE || mi.BaseAddress != mi.AllocationBase) continue;
            if (mi.Type == MEM_MAPPED) UnmapViewOfFile(mi.BaseAddress); else VirtualFree(mi.BaseAddress, 0, MEM_RELEASE);
        }
        *this = {};
    }
};
static Pool g_pool;
template <class T> struct PoolAlloc {
    typedef T value_type;
    PoolAlloc() = default;
    template <class U> PoolAlloc(const PoolAlloc<U>&) {}
    T* allocate(size_t n) { return (T*)g_pool.get(n * sizeof(T)); }
    void deallocate(T* p, size_t n) { g_pool.put(p, n * sizeof(T)); }
    template <class U> bool operator==(const PoolAlloc<U>&) const { return true; }
};
template <class T> using PoolVec = std::vector<T, PoolAlloc<T>>;
// Of each, `old` is what was there when the zygote forked first.
struct PageSet {
    typedef std::unordered_set<u64, std::hash<u64>, std::equal_to<u64>, PoolAlloc<u64>> Set;
    Set now, old;
    bool count(u64 p) const { return now.count(p) || old.count(p); }
    void insert(u64 p) { if (!old.count(p)) now.insert(p); }
    void erase(u64 p) { if (!now.erase(p)) old.erase(p); }
    size_t size() const { return now.size() + old.size(); }
    template <class F> void each(F f) const { for (const Set* s : {&old, &now}) for (u64 p : *s) f(p); }
    void freeze() { if (old.empty()) old.swap(now); }
};
template <class T> struct PageLists { // of a guest page
    typedef std::unordered_map<u64, PoolVec<T>, std::hash<u64>, std::equal_to<u64>, PoolAlloc<std::pair<const u64, PoolVec<T>>>> Map;
    Map now, old;
    bool count(u64 p) const { return now.count(p) || old.count(p); }
    void add(u64 p, const T& x) { now[p].push_back(x); }
    template <class F> void each(u64 p, F f) const { for (const Map* m : {&old, &now}) if (auto it = m->find(p); it != m->end()) for (const T& x : it->second) f(x); }
    void erase(u64 p) { now.erase(p); old.erase(p); }
    void freeze() { if (old.empty()) old.swap(now); }
};
struct CodeSlab {
    u8* base;
    u8* cur;
    u8* committed_end;
    u8* end;
    u64 thunk_pad; // 14-byte `jmp qword ptr [rip+0]; dq THUNK`
    u64 direct_pad, miss_pad;   // see emit_pads
    PoolVec<u32> blocks;        // where they begin, from base; in order
    bool frozen = false;        // shared with other processes: new blocks go elsewhere
};
static const u64 SLAB_SIZE = 32ull << 20;    // 32 MiB reserved per nearby slab
static const i64 SLAB_FULL = 256 << 10;       // no more blocks when only so much is left: it is for far jumps
static const u64 SLAB_COMMIT_CHUNK = 256ull << 10; // commit lazily in 256 KiB chunks
static std::vector<CodeSlab> g_slabs;
static std::mutex g_hole_mu;
static std::vector<u64> g_slab_holes; // address space kept for slabs next to big reservations of the guest
static u8* thunk_mem = nullptr;
static u64 THUNK = 0, ENTER = 0;
static ZydisDecoder decoder;
static u64 g_pid = 100;

// A direct jump out of a block: the rel32 field (48 bits), and how far behind it its stub is.
struct InEdge {
    u64 v;
    u8* site() const { return (u8*)(v & 0xFFFFFFFFFFFFull); }
    u64 stub() const { return (v & 0xFFFFFFFFFFFFull) + (v >> 48); }
};
static PageLists<InEdge> g_page_in_edges; // target_page -> incoming direct-link sites
// Every process has all of this for some hundred thousand blocks, so it is kept small. This stands
// right before a block's code, and behind the code one InsnMap for each of the guest's instructions.
struct InsnMap { u16 host_off; u16 guest_off; };
struct BlockHead {
    u32 host_len;  // of the code with its stubs
    u16 guest_len, insns;
    u64 guest;     // see g_table
    u64 host() const { return (u64)(this + 1); }
    // A block that begins inside another one has the rest of the other's map, so it counts from its first line.
    InsnMap insn(int i) const { auto* m = (const InsnMap*)(host() + host_len); return {(u16)(m[i].host_off - m->host_off), (u16)(m[i].guest_off - m->guest_off)}; }
};
static BlockHead* head_of(u64 host) { return (BlockHead*)host - 1; }
struct BlockSet { // guest address -> block: a hash table of the blocks' addresses, with 16 more bits of the hash on top; 1: one was removed here
    PoolVec<u64> slots, old; // `old`: see PageSet
    size_t used = 0;
    static const u64 HOST = 0xFFFFFFFFFFFFull;
    static size_t hash(u64 g) { return (size_t)((g * 0x9E3779B97F4A7C15ull) >> 20); }
    static u64 tag_of(u64 g) { return (g * 0x9E3779B97F4A7C15ull) >> 48; }
    static u64* find_in(PoolVec<u64>& slots, u64 g) {
        if (slots.empty()) return nullptr;
        u64 tag = tag_of(g);
        for (size_t i = hash(g) & (slots.size() - 1);; i = (i + 1) & (slots.size() - 1)) {
            if (!slots[i]) return nullptr;
            if (slots[i] >> 48 == tag && slots[i] != 1 && head_of(slots[i] & HOST)->guest == g) return &slots[i];
        }
    }
    u64* find_slot(u64 g) { u64* s = find_in(slots, g); return s ? s : find_in(old, g); }
    void freeze() { if (old.empty()) { old.swap(slots); used = 0; } }
    u64 find(u64 g) { u64* s = find_slot(g); return s ? *s & HOST : 0; }
    void erase(u64 g) { if (u64* s = find_slot(g)) *s = 1; }
    void put(u64 h) {
        u64* p = &slots[hash(head_of(h)->guest) & (slots.size() - 1)];
        while (*p > 1) if (++p == slots.data() + slots.size()) p = slots.data();
        used += !*p;
        *p = h | tag_of(head_of(h)->guest) << 48;
    }
    void insert(u64 h) { // there is none with this address
        if ((used + 1) * 10 > slots.size() * 7) {
            size_t live = 0;
            for (u64 x : slots) live += x > 1;
            PoolVec<u64> was(std::max<size_t>(1024, live * 3 > slots.size() ? slots.size() * 2 : slots.size()));
            was.swap(slots);
            used = 0;
            for (u64 x : was) if (x > 1) put(x & HOST);
        }
        put(h);
    }
};
static BlockSet g_blocks;
struct BlockAt { i16 from; u16 len; };
static PageLists<BlockAt> g_page_blocks; // guest page -> the blocks with code in it: where they start, from there
static PageSet g_translated_pages;         // guest pages currently write-protected
static PageSet g_checked_ro_pages;         // guest pages already verified non-writable

// A write to a page of g_translated_pages is an exception, which costs 5 us, and 140 us in a process that has the
// pager for its debugger. Compilers like Berberis do that all the time, with a few instructions. So an instruction that
// did it some times is translated to one that looks here first, and comes to dispatch() instead (K_STORE).
static u8 g_code_filter[65536];                    // by the page's number: how many of g_translated_pages, 255 for ever
struct CodeWriter {
    u32 count;                                     // exceptions so far
    enum : u8 { OTHER, GPR, VEC, IMM } what;       // what it stores, if it does nothing else
    u8 reg, size, len;                             // len: of the instruction
    u64 imm;
};
static std::unordered_map<u64, CodeWriter> g_code_writers; // by the instruction's guest address; under g_xlate_lock
static const u32 CODE_WRITER = 16;                 // from here on it looks first
// If the page is a view of a memfd that runs in another view, the instruction can do even more itself: the page is
// looked at by lines of 64 bytes, and where no code was translated from it writes, to a third view that is not
// protected. Then it looks again, because someone may have translated from there meanwhile: a translator sets the bit
// first and reads the code then. So Berberis can put new code behind the old without dispatch().
struct CodePage { u64 minus_number; i64 to_alias; volatile LONG64 lines; }; // the last line always counts as code: a write there may reach the next page
static CodePage* g_code_pages = nullptr;           // by the page's number like the filter; what the filter knows is committed
static const LONG64 NO_CODE = (LONG64)(1ull << 63);
static std::unordered_map<u64, std::vector<CodePage*>> g_code_lines; // of a page where code runs
static CodePage& code_page(u64 page) { return g_code_pages[page >> 12 & 0xFFFF]; }
static void add_code_page(u64 page) {
    if (g_translated_pages.count(page)) return;
    g_translated_pages.insert(page);
    if (!g_code_pages) g_code_pages = (CodePage*)VirtualAlloc(nullptr, 65536 * sizeof(CodePage), MEM_RESERVE, PAGE_NOACCESS);
    if (!VirtualAlloc(&code_page(page), sizeof(CodePage), MEM_COMMIT, PAGE_READWRITE)) die("no memory for the list of code pages (%lu)", GetLastError());
    u8& n = g_code_filter[page >> 12 & 0xFFFF];
    if (n < 255) n++;
}
static void remove_code_page(u64 page) {
    if (!g_translated_pages.count(page)) return;
    g_translated_pages.erase(page);
    if (code_page(page).minus_number == 0 - (page >> 12)) InterlockedExchange64(&code_page(page).lines, -1);
    u8& n = g_code_filter[page >> 12 & 0xFFFF];
    if (n < 255) n--;
}
struct MemfdView { HANDLE section; u64 base, len, off, prot, id; u8* alias = nullptr; /* the same once more, for store_to_code */ }; // a handle of its own: the descriptor may be closed; id: of the memfd
static std::mutex g_memfd_mu;
static std::vector<MemfdView> g_memfd_views;
static std::unordered_map<u64, std::vector<u64>> g_rw_to_rx_pages;
struct PicSite { // up to four targets that an indirect jump compares with first
    u8* base = nullptr;
    u8 imm[4], rel[4]; // from base: the target's guest address, the jump to it
    u8 count = 0, max_slots = 0;
    bool narrow = false; // the addresses in the code have 32 bits, see emit_narrow_lookup
    u8 gate = 0, others = 0; // of a narrow one: the jump behind the slots; how often it went to what gets no slot: after some times the table has to do
    i32 to_miss = 0;     // what that jump has while there is room: then every new target comes to dispatch(). Else it goes on to the table
    u64 get(int slot) const { u64 v = 0; memcpy(&v, base + imm[slot], narrow ? 4 : 8); return v; }
    void set(int slot, u64 g) {
        if (!narrow) { memcpy(base + imm[slot], &g, 8); return; }
        u32 v = (u32)g;
        memcpy(base + imm[slot], &v, 4);
        turn_gate();
    }
    void no_slot() { if (narrow && others < 8 && ++others == 8) turn_gate(); }
    void turn_gate() {
        bool full = count == max_slots;
        for (int k = 0; k < count; k++) full &= get(k) != 0;
        i32 rel = full || others >= 8 ? 0 : to_miss;
        memcpy(base + gate, &rel, 4);
    }
};
static PicSite* g_pic_sites = nullptr; // room for 256
static size_t g_pic_count = 0;
static std::unordered_map<u64, std::vector<PicSite*>> g_waiting; // jumps to arm64 code that Berberis has not translated yet, by its cell; see kept_jump
static PicSite* new_pic() {
    if (g_pic_count % 256 == 0) g_pic_sites = (PicSite*)g_pool.get(256 * sizeof(PicSite));
    return new (&g_pic_sites[g_pic_count++ % 256]) PicSite;
}
// Which PicSites have a target on a guest page. An entry stays when the page is written to: a thread may be
// between the comparison and the jump, so a slot is only ever filled again for the target that it had.
struct PicUse { PicSite* site; u16 off; u8 slot; };
static PageLists<PicUse> g_page_pics;
// Blocks from pages that have been written to since, by guest address. JITs put new code next to old: most
// of it is as it was, and then a block is taken back instead of translated again. See take_back.
struct Parked { u64 host, hash; };
static std::unordered_map<u64, Parked> g_parked;
static void forget_all_code() { // even empty containers have something in the pool
    auto with_all = [](auto f) { f(g_blocks); f(g_page_blocks); f(g_page_in_edges); f(g_page_pics); f(g_translated_pages); f(g_checked_ro_pages); };
    with_all([](auto& x) { std::destroy_at(&x); });
    g_pool.release();
    with_all([](auto& x) { std::construct_at(&x); });
    g_pic_sites = nullptr;
    g_pic_count = 0;
    g_waiting.clear();
    memset(g_code_filter, 0, sizeof g_code_filter);
    g_code_writers.clear();
    g_code_lines.clear();
    if (g_code_pages) VirtualFree(g_code_pages, 65536 * sizeof(CodePage), MEM_DECOMMIT);
}
static void wake_watcher();
static u64 hash_code(u64 at, size_t n) {
    u64 h = n * 0x9E3779B97F4A7C15ull, x;
    for (; n >= 8; n -= 8, at += 8) { memcpy(&x, (void*)at, 8); h = _rotl64((h ^ x) * 0xBF58476D1CE4E5B9ull, 29); }
    x = 0;
    memcpy(&x, (void*)at, n);
    h = (h ^ x) * 0x94D049BB133111EBull;
    return h ^ h >> 32;
}
static std::string g_exe_guest_path;
static std::mutex g_threads_mu;
static std::vector<Ctx*> g_threads;
static Ctx* g_old_main = nullptr;   // see end_other_threads

static void print_stats() {
    if (!g_stats) return;
    u64 b = st_blocks.load();
    fprintf(stderr,
            "[dbt] %llu blocks, %llu guest bytes -> %llu host bytes, translation %.2f ms (%.2f us/block)\n"
            "[dbt] exits: direct %llu, indirect miss %llu, syscall %llu; links %llu; jit_inval %llu (%.2f ms)\n"
            "[dbt] addrs: teb=%llx slab0=%llx table=%llx\n",
            (unsigned long long)b, (unsigned long long)st_guest_bytes.load(),
            (unsigned long long)st_host_bytes.load(), qpc_ms(st_xlate_ticks.load()),
            b ? qpc_ms(st_xlate_ticks.load()) * 1000.0 / b : 0.0,
            (unsigned long long)st_exits[K_DIRECT].load(), (unsigned long long)st_exits[K_INDIRECT].load(),
            (unsigned long long)st_exits[K_SYSCALL].load(), (unsigned long long)st_links.load(),
            (unsigned long long)st_jit_inval.load(), qpc_ms(st_inval_ticks.load()),
            (unsigned long long)NtCurrentTeb(),
            (unsigned long long)(g_slabs.empty() ? 0 : (u64)g_slabs[0].base),
            (unsigned long long)(u64)g_table);
    fflush(stderr);
}

static Ctx* alloc_ctx() {
    void* mem = VirtualAlloc(nullptr, CTX_ALLOC_SIZE, MEM_RESERVE | MEM_COMMIT, PAGE_READWRITE);
    if (!mem) die("VirtualAlloc Ctx failed (%lu)", GetLastError());
    memset(mem, 0, XSAVE_OFF_IN_ALLOC + 0x2000);
    Ctx* c = reinterpret_cast<Ctx*>(mem);
    c->xsave_ptr = (u64)mem + XSAVE_OFF_IN_ALLOC;
    c->wake_ev = CreateEventA(nullptr, FALSE, FALSE, nullptr);
    return c;
}

// Makes a thread known to the others, once its id, signal mask and handle are in place.
static void publish_ctx(Ctx* c) {
    std::lock_guard<std::mutex> lk(g_threads_mu);
    g_threads.push_back(c);
}

static void close_binder_conns(Ctx* c);

static void free_ctx(Ctx* c) {
    {
        std::lock_guard<std::mutex> lk(g_threads_mu);
        g_threads.erase(std::remove(g_threads.begin(), g_threads.end(), c), g_threads.end());
        if (c == g_old_main) return; // others may still look at it
    }
    close_binder_conns(c);
    if (c->wake_ev) CloseHandle(c->wake_ev);
    if (c->io_ev) CloseHandle(c->io_ev);
    if (c->poll_ev) CloseHandle(c->poll_ev);
    if (c->thread) CloseHandle(c->thread);
    if (c->net_pipe) CloseHandle(c->net_pipe);
    VirtualFree(c, 0, MEM_RELEASE);
}

static void bind_thread_ctx(Ctx* c) {
    TlsSetValue(g_tls_ctx_slot, c);
    TlsSetValue(g_tls_table_slot, g_table);
    TlsSetValue(g_tls_fs_slot, (LPVOID)c->fs_base);
    TlsSetValue(g_tls_gs_slot, (LPVOID)c->gs_base);
    TlsSetValue(g_tls_srsp_slot, nullptr);
}

// ---- Code emission ----
#define COFF(f) ((u32)offsetof(Ctx, f))
#define CGPR(i) ((u32)(offsetof(Ctx, gpr) + 8 * (i)))
struct Emit {
    u8* p;
    void b(u8 x) { *p++ = x; }
    void bytes(const void* s, size_t n) { memcpy(p, s, n); p += n; }
    void d32(u32 x) { memcpy(p, &x, 4); p += 4; }
    void d64(u64 x) { memcpy(p, &x, 8); p += 8; }

    // GS-prefixed 32-bit absolute memory operand (Windows TEB access): gs:[teb_off]
    void gs_abs(u8 reg, u32 teb_off) { b((u8)(0x04 | ((reg & 7) << 3))); b(0x25); d32(teb_off); }
    // mov gs:[teb_off], r64
    void gs_store(u32 teb_off, int r) { b(0x65); b((u8)(0x48 | ((r >> 3) << 2))); b(0x89); gs_abs((u8)r, teb_off); }
    // mov r64, gs:[teb_off]
    void gs_load(int r, u32 teb_off) { b(0x65); b((u8)(0x48 | ((r >> 3) << 2))); b(0x8B); gs_abs((u8)r, teb_off); }
    // mov qword ptr gs:[teb_off], simm32
    void gs_store_imm32(u32 teb_off, u32 imm) { b(0x65); b(0x48); b(0xC7); gs_abs(0, teb_off); d32(imm); }
    // jmp qword ptr gs:[teb_off]
    void gs_jmp(u32 teb_off) { b(0x65); b(0xFF); gs_abs(4, teb_off); }

    // [r11 + disp32] helpers (r11 = 11 -> REX.B=1, rm=3)
    void store_r11(u32 off, int r) {
        b((u8)(0x49 | ((r >> 3) << 2))); b(0x89); b((u8)(0x83 | ((r & 7) << 3))); d32(off);
    }
    void load_r11(int r, u32 off) {
        b((u8)(0x49 | ((r >> 3) << 2))); b(0x8B); b((u8)(0x83 | ((r & 7) << 3))); d32(off);
    }
    void store_r11_imm32(u32 off, u32 imm) {
        b(0x41); b(0xC7); b(0x83); d32(off); d32(imm);
    }
    void store_r11_imm64(u32 off, u64 imm) {
        store_r11_imm32(off, (u32)imm);
        store_r11_imm32(off + 4, (u32)(imm >> 32));
    }
    // movabs r64, imm64
    void mov_imm64(int r, u64 imm) { b((u8)(0x48 | (r >> 3))); b((u8)(0xB8 | (r & 7))); d64(imm); }

    // Of code that is changed while another processor runs it, the changed bytes have to be in one line of the cache:
    // else that one may see the half of it, and jump to a place that is of neither target. The next instruction has
    // such a field of n bytes, `at` bytes from its start.
    void keep_whole(size_t at, size_t n) { while (((u64)(p + at) & 63) + n > 64) b(0x90); }
    // Without flags, for registers below 8: rorx to, from, n; shrx / shlx to, [from + disp] or from, count
    void rorx(int to, int from, int n) { b(0xC4); b(0xE3); b(0xFB); b(0xF0); b((u8)(0xC0 | to << 3 | from)); b((u8)n); }
    void shift(bool right, int to, int from, int disp, int count) { b(0xC4); b(0xE2); b((u8)(0x80 | (~count & 15) << 3 | (right ? 3 : 1))); b(0xF7); if (disp < 0) b((u8)(0xC0 | to << 3 | from)); else { b((u8)(0x40 | to << 3 | from)); b((u8)disp); } }
    // jmp rel32 to target; returns the rel32 field
    u8* jmp(u64 target) { b(0xE9); u8* f = p; d32((u32)(target - (u64)(p + 4))); return f; }
    u8* jcc(u8 cc, u64 target) { b(0x0F); b((u8)(0x80 | cc)); u8* f = p; d32((u32)(target - (u64)(p + 4))); return f; }
};

struct Retired { std::vector<CodeSlab> slabs; u8 *pool = nullptr, *pool_end = nullptr; }; // see dbt_forget.inc
static Retired g_retired; // under g_xlate_lock
static CodeSlab* find_slab_containing(u8* addr) {
    for (auto* set : {&g_slabs, &g_retired.slabs}) for (auto& s : *set) {
        if (addr >= s.base && addr < s.end) return &s;
    }
    return nullptr;
}

static const BlockHead* block_at(u64 pc) { // the one with this translated code; g_xlate_lock held. Allocates nothing.
    CodeSlab* s = find_slab_containing((u8*)pc);
    if (!s) return nullptr;
    auto it = std::upper_bound(s->blocks.begin(), s->blocks.end(), (u32)(pc - (u64)s->base));
    if (it == s->blocks.begin()) return nullptr;
    const BlockHead* b = head_of((u64)s->base + *--it);
    return pc < b->host() + b->host_len ? b : nullptr;
}

static void ensure_slab_committed(CodeSlab& s, size_t need) {
    if (s.committed_end - s.cur >= (ptrdiff_t)need) return;
    u64 want = ((u64)(s.cur + need) - (u64)s.committed_end + SLAB_COMMIT_CHUNK - 1) & ~(SLAB_COMMIT_CHUNK - 1);
    if (s.committed_end + want > s.end) want = (u64)(s.end - s.committed_end);
    if (want && !VirtualAlloc(s.committed_end, want, MEM_COMMIT, PAGE_EXECUTE_READWRITE)) die("VirtualAlloc commit code slab failed (%lu)", GetLastError());
    s.committed_end += want;
    if (s.committed_end - s.cur < (ptrdiff_t)need) die("a code slab is full");
}

// Allocate or reuse a 32 MiB code cache slab within ±1.25 GiB of `guest` so RIP-relative
// memory operands can be patched with a single 32-bit displacement (zero extra instructions).
// What the stubs of a slab have in common. They come with the guest's r11 in gs:[TMP].
static void emit_pads(Emit& e, CodeSlab& s) {
    // The end of a block: r11 = its data {guest address of the next one, distance of the rel32 field}.
    s.direct_pad = (u64)e.p;
    e.gs_store(TEB_TLS_S3, 11);
    e.gs_load(11, TEB_TLS_CTX);
    e.store_r11_imm64(COFF(kind), K_DIRECT);
    e.gs_load(11, TEB_TLS_TMP);
    e.jmp(s.thunk_pad);
    // An indirect jump that found nothing: rax = the guest address, r11 = its PicSite or 0, guest rax in gs:[S1].
    s.miss_pad = (u64)e.p;
    e.gs_store(TEB_TLS_S3, 11);
    e.gs_load(11, TEB_TLS_CTX);
    e.store_r11(COFF(next_rip), 0);
    e.gs_load(0, TEB_TLS_S1);
    e.store_r11_imm64(COFF(kind), K_INDIRECT);
    e.gs_load(11, TEB_TLS_TMP);
    e.jmp(s.thunk_pad);
}

// Berberis asks for room below 2 GiB for all it makes (MAP_32BIT). The slabs for that code go above, where nobody has to
// be: a big game had 800 MB of them, and after some minutes there was no room below for new code.
static const u64 LOW_END = 0x80000000ull;
static bool slab_in_reach(u64 base, u64 guest) {
    i64 dist = (i64)base - (i64)guest;
    return dist > -(i64)0x50000000 && dist < (guest < LOW_END && base >= LOW_END ? (i64)0x60000000 : (i64)0x50000000);
}

// `need`: how much is going to be written at most. A whole region of Berberis takes up to half a megabyte.
static CodeSlab& get_slab_for(u64 guest, size_t need) {
    const i64 room = SLAB_FULL + (i64)need;
    for (auto& s : g_slabs) {
        if (s.frozen || s.end - s.cur < room) continue;
        if (slab_in_reach((u64)s.base, guest)) {
            ensure_slab_committed(s, need);
            return s;
        }
    }
    u64 anchor = guest & ~0x1FFFFFFull; // 32 MiB aligned
    u8* mem = nullptr;
    {
        std::lock_guard<std::mutex> lk(g_hole_mu);
        for (auto it = g_slab_holes.begin(); it != g_slab_holes.end() && !mem; ++it) {
            if (slab_in_reach(*it, guest)) { mem = (u8*)*it; g_slab_holes.erase(it); break; }
        }
    }
    if (guest < LOW_END)
        for (u64 cand = LOW_END; !mem && slab_in_reach(cand, guest); cand += SLAB_SIZE) mem = (u8*)VirtualAlloc((void*)cand, SLAB_SIZE, MEM_RESERVE, PAGE_NOACCESS);
    for (i64 step = 1; step <= 40 && !mem; step++) {
        for (int sign : {1, -1}) {
            i64 cand = (i64)anchor + sign * step * (i64)SLAB_SIZE;
            if (cand < 0x10000000ll || cand >= 0x6F0000000000ll) continue;
            mem = (u8*)VirtualAlloc((void*)cand, SLAB_SIZE, MEM_RESERVE, PAGE_NOACCESS);
            if (mem) break;
        }
    }
    // No room near: any slab will do, only that instructions with RIP-relative operands get longer.
    for (auto& s : g_slabs) if (!mem && !s.frozen && s.end - s.cur >= room) { ensure_slab_committed(s, need); return s; }
    if (!mem) mem = (u8*)VirtualAlloc(nullptr, SLAB_SIZE, MEM_RESERVE, PAGE_NOACCESS);
    if (!mem) die("VirtualAlloc reserve code slab near %llx failed (%lu)", (unsigned long long)guest, GetLastError());
    if (!VirtualAlloc(mem, SLAB_COMMIT_CHUNK, MEM_COMMIT, PAGE_EXECUTE_READWRITE))
        die("VirtualAlloc commit initial code slab failed (%lu)", GetLastError());
    Emit e{mem};
    CodeSlab slab{mem, nullptr, mem + SLAB_COMMIT_CHUNK, mem + SLAB_SIZE, (u64)mem};
    e.b(0xFF); e.b(0x25); e.d32(0); e.d64(THUNK); // a 14-byte `jmp qword ptr [rip + 0]; dq THUNK`
    emit_pads(e, slab);
    slab.cur = e.p;
    ensure_slab_committed(slab, need);
    g_slabs.push_back(std::move(slab));
    return g_slabs.back();
}

// Pads for jumps out of a slab, by slab and target: many blocks jump to the same ones.
struct PadKey { u8* slab; u64 target; bool operator==(const PadKey& o) const { return slab == o.slab && target == o.target; } };
struct PadHash { size_t operator()(const PadKey& k) const { return (size_t)((k.target ^ (u64)k.slab) * 0x9E3779B97F4A7C15ull >> 20); } };
static std::unordered_map<PadKey, u8*, PadHash> g_pads;

// False: no room for a way there; the jump stays as it was (to its stub, which asks the dispatcher).
static bool patch_rel32(u8* field, u64 target) {
    i64 rel = (i64)target - (i64)(field + 4);
    if (rel == (i32)rel) {
        i32 r = (i32)rel;
        memcpy(field, &r, 4);
        return true;
    }
    // Cross-slab far jump (> 2 GiB): emit a 14-byte `jmp qword ptr [rip+0]; dq target` pad in field's slab.
    CodeSlab* slab = find_slab_containing(field);
    if (!slab) die("a jump outside of the translated code (%llx)", (unsigned long long)field);
    u8*& pad = g_pads[{slab->base, target}];
    if (!pad) {
        if (slab->end - slab->cur < 16) { g_pads.erase({slab->base, target}); return false; }
        ensure_slab_committed(*slab, 16);
        pad = slab->cur;
        pad[0] = 0xFF; pad[1] = 0x25;
        memset(pad + 2, 0, 4);
        memcpy(pad + 6, &target, 8);
        slab->cur += 16;
    }
    i64 prel = (i64)pad - (i64)(field + 4);
    if (prel != (i32)prel) die("far pad rel32 out of range");
    i32 r = (i32)prel;
    memcpy(field, &r, 4);
    return true;
}


extern "C" u64 dispatch(Ctx* c);

// Per-thread THUNK and ENTER using Windows TEB TLS slots.
// On entry to THUNK: all 16 guest GPRs and guest RFLAGS are live; Ctx has next_rip/site/kind set.
static void emit_thunk() {
    Emit e{thunk_mem};
    THUNK = (u64)e.p;
    e.gs_store(TEB_TLS_TMP, 11);                        // save guest r11
    e.gs_load(11, TEB_TLS_CTX);                         // r11 = Ctx*
    for (int r = 0; r < 16; r++) if (r != 11) e.store_r11(CGPR(r), r);
    e.gs_load(0, TEB_TLS_TMP);                          // rax = guest r11
    e.store_r11(CGPR(11), 0);
    e.load_r11(4, COFF(host_rsp));                      // rsp = host stack
    e.b(0x9C); e.b(0x58);                               // pushfq; pop rax
    e.store_r11(COFF(rflags), 0);
    // xsave64 [r11->xsave_ptr]
    e.load_r11(1, COFF(xsave_ptr));                     // mov rcx, [r11 + xsave_ptr]
    e.b(0xB8); e.d32(0xFFFFFFFF);                       // mov eax, -1
    e.b(0xBA); e.d32(0xFFFFFFFF);                       // mov edx, -1
    e.b(0x48); e.b(0x0F); e.b(0xAE); e.b(0x21);         // xsave64 [rcx]
    // Windows x64 ABI: rcx = Ctx*, 32B shadow + 8B align = 40B
    e.b(0x4C); e.b(0x89); e.b(0xD9);                    // mov rcx, r11
    e.b(0x48); e.b(0x83); e.b(0xEC); e.b(40);           // sub rsp, 40
    e.mov_imm64(0, (u64)&dispatch);
    e.b(0xFF); e.b(0xD0);                               // call rax
    e.b(0x48); e.b(0x83); e.b(0xC4); e.b(40);           // add rsp, 40
    e.gs_load(11, TEB_TLS_CTX);                         // r11 = Ctx*
    e.store_r11(COFF(jmp_target), 0);
    u8* resume = e.p;
    e.load_r11(1, COFF(xsave_ptr));                     // mov rcx, [r11 + xsave_ptr]
    e.b(0xB8); e.d32(0xFFFFFFFF);
    e.b(0xBA); e.d32(0xFFFFFFFF);
    e.b(0x48); e.b(0x0F); e.b(0xAE); e.b(0x29);         // xrstor64 [rcx]
    e.load_r11(0, COFF(rflags));
    e.b(0x50); e.b(0x9D);                               // push rax; popfq
    e.load_r11(0, COFF(jmp_target));
    e.gs_store(TEB_TLS_JMP, 0);                         // gs:[TLS_JMP] = jmp_target
    e.load_r11(4, CGPR(4));                             // guest rsp
    for (int r = 0; r < 16; r++) if (r != 4 && r != 11) e.load_r11(r, CGPR(r));
    e.load_r11(11, CGPR(11));                           // restore guest r11 last
    e.gs_jmp(TEB_TLS_JMP);                              // jmp qword ptr gs:[TLS_JMP]

    // ENTER(): remembers host rsp in Ctx->host_rsp, then enters guest via resume.
    ENTER = (u64)e.p;
    e.gs_load(11, TEB_TLS_CTX);
    e.store_r11(COFF(host_rsp), 4);                     // [r11 + host_rsp] = rsp
    e.jmp((u64)resume);
}

static u8* emit_stub(Emit& e, u64 thunk_pad, u64 next, u64 kind, u8* site) {
    u8* s = e.p;
    e.gs_store(TEB_TLS_TMP, 11);
    e.gs_load(11, TEB_TLS_CTX);
    e.store_r11_imm64(COFF(next_rip), next);
    e.store_r11_imm64(COFF(site), (u64)site);
    e.store_r11_imm64(COFF(kind), kind);
    e.gs_load(11, TEB_TLS_TMP);
    e.jmp(thunk_pad);
    return s;
}

struct DirectData { u64 next; i32 site; }; // site: from here, 0 = not to be linked; `next` may change, see retarget
static const u64 DIRECT_STUB_DATA = 9 + 7 + 5; // where it is in the stub
static u8* emit_direct_stub(Emit& e, const CodeSlab& slab, u64 next, u8* site) {
    while ((u64)(e.p + DIRECT_STUB_DATA) & 7) e.b(0xCC);
    u8* s = e.p;
    e.gs_store(TEB_TLS_TMP, 11);
    e.b(0x4C); e.b(0x8D); e.b(0x1D); e.d32(5);  // lea r11, [rip + 5]: the data behind the jump
    e.jmp(slab.direct_pad);
    if (e.p - s != (ptrdiff_t)DIRECT_STUB_DATA) die("the stub has changed");
    i64 back = site - e.p;
    e.d64(next);
    e.d32(s - site < 0x10000 ? (u32)(i32)back : 0);
    return s;
}

// Inline per-thread hash lookup using direct TEB TLS slots (zero Ctx indirection on hit!).
// If `pic_slots > 0` and `flags_dead` is true (indirect CALL), uses macro-fused `cmp + jne`
// direct-jump PIC slots (no rcx save, no microcoded jrcxz).
// rax = guest target, guest rax is in gs:[TEB_TLS_S1].
static void emit_lookup(Emit& e, const CodeSlab& slab, int pic_slots = 0, bool flags_dead = false, PicSite* pic = nullptr) {
    u64 thunk_pad = slab.thunk_pad;
    static_assert(TABLE_BITS == 16, "movzx ecx, cx, see table_entry");
    if (pic_slots > 0) {
        if (pic_slots > 4) pic_slots = 4;
        pic = new_pic();
        pic->max_slots = (u8)pic_slots;
        pic->base = e.p;
        if (flags_dead) {
            for (int k = 0; k < pic_slots; k++) {
                // movabs r11? No, avoid clobbering any reg except rax (already saved in S1) + rcx (saved below):
                // Wait: for 64-bit guest targets, save rcx once outside loop, then `movabs rcx, guest_k; cmp rax, rcx; jne skip` (macro-fused!)
                if (k == 0) e.gs_store(TEB_TLS_S2, 1);         // save rcx once
                e.keep_whole(2, 8);
                e.b(0x48); e.b(0xB9);                          // movabs rcx, guest_k
                pic->imm[k] = (u8)(e.p - pic->base);
                e.d64(0);
                e.b(0x48); e.b(0x39); e.b(0xC8);               // cmp rax, rcx
                e.b(0x75); u8* skip = e.p; e.b(0);             // jne short .next_slot (MACRO-FUSED!)
                e.gs_load(1, TEB_TLS_S2);                      // restore rcx
                e.gs_load(0, TEB_TLS_S1);                      // restore rax
                e.keep_whole(1, 4);
                pic->rel[k] = (u8)(e.jmp(thunk_pad) - pic->base); // direct jmp host_k
                *skip = (u8)(e.p - (skip + 1));
            }
        } else {
            e.gs_store(TEB_TLS_S2, 1);                         // save rcx once
            for (int k = 0; k < pic_slots; k++) {
                e.keep_whole(2, 8);
                e.b(0x48); e.b(0xB9);
                pic->imm[k] = (u8)(e.p - pic->base);
                e.d64(0);
                e.b(0x48); e.b(0xF7); e.b(0xD1);               // not rcx (no flags)
                e.b(0x48); e.b(0x8D); e.b(0x4C); e.b(0x01); e.b(0x01); // lea rcx, [rcx+rax+1]
                e.b(0xE3); e.b(2);                             // jrcxz .hit (+2)
                e.b(0xEB); u8* skip = e.p; e.b(0);             // jmp short .next_slot
                e.gs_load(1, TEB_TLS_S2);
                e.gs_load(0, TEB_TLS_S1);
                e.keep_whole(1, 4);
                pic->rel[k] = (u8)(e.jmp(thunk_pad) - pic->base);
                *skip = (u8)(e.p - (skip + 1));
            }
        }
        // Fall through to hash table (rcx already saved in TEB_TLS_S2)
    } else {
        e.gs_store(TEB_TLS_S2, 1);                             // save rcx
    }
    e.gs_store(TEB_TLS_S3, 2);                                 // save rdx
    e.b(0xB9); e.d32(0);                                       // mov ecx, 0
    e.b(0xF2); e.b(0x48); e.b(0x0F); e.b(0x38); e.b(0xF1); e.b(0xC8); // crc32 rcx, rax (no flags)
    e.b(0x0F); e.b(0xB7); e.b(0xC9);                           // movzx ecx, cx
    e.gs_load(2, TEB_TLS_TABLE);                               // rdx = g_table
    e.b(0x48); e.b(0x8B); e.b(0x14); e.b(0xCA);                // mov rdx, [rdx + rcx*8] (host)
    e.b(0x48); e.b(0x8B); e.b(0x4A); e.b(0xF8);                // mov rcx, [rdx - 8] (guest)
    e.b(0x48); e.b(0xF7); e.b(0xD1);                           // not rcx (no flags)
    e.b(0x48); e.b(0x8D); e.b(0x4C); e.b(0x01); e.b(0x01);     // lea rcx, [rcx+rax+1] = rax - guest (no flags)
    e.gs_store(TEB_TLS_JMP, 2);                                // gs:[TLS_JMP] = host
    e.gs_load(2, TEB_TLS_S3);                                  // restore rdx
    e.b(0xE3); u8* hit = e.p; e.b(0);                          // jrcxz hit (no flags)
    // miss:
    e.gs_load(1, TEB_TLS_S2);                                  // restore rcx
    e.gs_store(TEB_TLS_TMP, 11);
    if (pic) e.mov_imm64(11, (u64)pic); else { e.b(0x41); e.b(0xBB); e.d32(0); } // mov r11d, 0 (no flags)
    e.jmp(slab.miss_pad);
    *hit = (u8)(e.p - (hit + 1));
    // hit:
    e.gs_load(1, TEB_TLS_S2);                                  // restore rcx
    e.gs_load(0, TEB_TLS_S1);                                  // restore guest rax
    e.gs_jmp(TEB_TLS_JMP);                                     // jmp qword ptr gs:[TLS_JMP]
}
// Berberis ends its pieces of code with `mov ecx, [where the code for this address is]; jmp rcx`. The target has 32 bits,
// and what computes a jump does not keep flags for later, so it takes little to compare. 0: something else;
// otherwise how many targets to expect.
static int narrow_jump(u64 before, u64 ip) {
    const u8 *p = (const u8*)before, *j = (const u8*)ip;
    if (j[0] != 0xFF || j[1] != 0xE1 || p[0] != 0x8B) return 0;
    return ip - before == 2 && p[1] == 0x09 ? 2 : ip - before == 3 && p[1] == 0x0C ? 4 : 0; // [rcx]: one, but it is translated again when it is used a lot; or from a table
}
static u32 g_not_translated = 0; // where Berberis' code goes when there is none for an address yet; see dbt_keep.inc
static PicSite* emit_narrow_lookup(Emit& e, const CodeSlab& slab, int slots, u8** untranslated) {
    PicSite* pic = new_pic();
    pic->max_slots = (u8)slots;
    pic->narrow = true;
    pic->base = e.p;
    for (int k = 0; k < slots; k++) {
        e.keep_whole(2, 4);
        e.b(0x81); e.b(0xF9);                                  // cmp ecx, guest_k
        pic->imm[k] = (u8)(e.p - pic->base);
        e.d32(0);
        e.b(0x75); u8* skip = e.p; e.b(0);                     // jne
        e.keep_whole(1, 4);
        pic->rel[k] = (u8)(e.jmp(slab.thunk_pad) - pic->base);
        *skip = (u8)(e.p - (skip + 1));
    }
    e.keep_whole(1, 4);
    u8* gate = e.jmp(0);
    pic->gate = (u8)(gate - pic->base);
    e.gs_store(TEB_TLS_S1, 0);
    e.gs_store(TEB_TLS_S2, 1);
    e.b(0x48); e.b(0x89); e.b(0xC8);                           // mov rax, rcx
    emit_lookup(e, slab, 0, true, pic);
    pic->to_miss = (i32)(e.p - (gate + 4));
    memcpy(gate, &pic->to_miss, 4);
    *untranslated = nullptr;
    if (g_not_translated) { // often, and each such jump mostly once: it gets no slot, but need not go to dispatch() either
        e.b(0x81); e.b(0xF9); e.d32(g_not_translated);         // cmp ecx, ..
        e.keep_whole(2, 4);
        *untranslated = e.jcc(4, 0);                           // je
    }
    e.gs_store(TEB_TLS_S1, 0);
    e.b(0x48); e.b(0x89); e.b(0xC8);
    e.gs_store(TEB_TLS_TMP, 11);
    e.mov_imm64(11, (u64)pic);
    e.jmp(slab.miss_pad);
    return pic;
}

static int reg_index(ZydisRegister r) {
    ZydisRegister big = ZydisRegisterGetLargestEnclosing(ZYDIS_MACHINE_MODE_LONG_64, r);
    if (big >= ZYDIS_REGISTER_RAX && big <= ZYDIS_REGISTER_R15) return big - ZYDIS_REGISTER_RAX;
    return -1;
}

// A jump through a fixed place in memory, as those of the PLT, mostly has one target.
static bool one_target(const ZydisDecodedOperand& op) { return op.type == ZYDIS_OPERAND_TYPE_MEMORY && op.mem.base == ZYDIS_REGISTER_RIP; }

static int pick_scratch(const ZydisDecodedInstruction& in, const ZydisDecodedOperand* ops, int forbid = -1) {
    bool used[16] = {};
    if (forbid >= 0 && forbid < 16) used[forbid] = true;
    for (int i = 0; i < in.operand_count; i++) {
        const ZydisDecodedOperand& o = ops[i];
        if (o.type == ZYDIS_OPERAND_TYPE_REGISTER) {
            int r = reg_index(o.reg.value);
            if (r >= 0) used[r] = true;
        } else if (o.type == ZYDIS_OPERAND_TYPE_MEMORY) {
            int b = reg_index(o.mem.base), x = reg_index(o.mem.index);
            if (b >= 0) used[b] = true;
            if (x >= 0) used[x] = true;
        }
    }
    static const int cand[] = {11, 10, 9, 8, 6, 7, 2, 1, 3, 0, 5, 12, 13, 14, 15};
    for (int c : cand) if (!used[c]) return c;
    return -1;
}

// Encodes `mov rax, <operand>` for the target of an indirect call/jmp.
// Guest rax is already saved in gs:[TEB_TLS_S1]; all other 15 guest regs are intact.
static void emit_mov_rax_operand(Emit& e, const ZydisDecodedInstruction& in, const ZydisDecodedOperand& op, u64 ip) {
    if (op.type == ZYDIS_OPERAND_TYPE_REGISTER) {
        int r = reg_index(op.reg.value);
        if (r == 0) return; // already in rax
        ZydisEncoderRequest req{};
        req.machine_mode = ZYDIS_MACHINE_MODE_LONG_64;
        req.mnemonic = ZYDIS_MNEMONIC_MOV;
        req.operand_count = 2;
        req.operands[0].type = ZYDIS_OPERAND_TYPE_REGISTER;
        req.operands[0].reg.value = ZYDIS_REGISTER_RAX;
        req.operands[1].type = ZYDIS_OPERAND_TYPE_REGISTER;
        req.operands[1].reg.value = op.reg.value;
        ZyanUSize len = 15;
        if (ZYAN_FAILED(ZydisEncoderEncodeInstruction(&req, e.p, &len)))
            die("encode mov rax, reg failed at %llx", (unsigned long long)ip);
        e.p += len;
        return;
    }
    if (op.type == ZYDIS_OPERAND_TYPE_MEMORY) {
        if (op.mem.base == ZYDIS_REGISTER_RIP) {
            u64 target = ip + in.length + (i64)op.mem.disp.value;
            i64 nd = (i64)target - (i64)(e.p + 7);
            if (nd == (i32)nd) {
                // mov rax, qword ptr [rip + nd] (7 bytes, 1 instruction)
                e.b(0x48); e.b(0x8B); e.b(0x05); e.d32((u32)(i32)nd);
            } else {
                e.mov_imm64(0, target);
                e.b(0x48); e.b(0x8B); e.b(0x00); // mov rax, [rax]
            }
            return;
        }
        if (op.mem.segment == ZYDIS_REGISTER_FS || op.mem.segment == ZYDIS_REGISTER_GS) {
            e.gs_load(0, (op.mem.segment == ZYDIS_REGISTER_FS) ? TEB_TLS_FS : TEB_TLS_GS);
            int b = reg_index(op.mem.base);
            if (b >= 0) {
                if (b == 0) {
                    // guest rax is in gs:[TEB_TLS_S1]; add via tmp
                    e.gs_store(TEB_TLS_S2, 11);
                    e.gs_load(11, TEB_TLS_S1);
                    e.b(0x49); e.b(0x8D); e.b(0x04); e.b(0x18); // lea rax, [r8? wait: rax + r11 -> 4A 8D 04 18]
                    e.p -= 4;
                    e.b(0x4A); e.b(0x8D); e.b(0x04); e.b(0x18); // lea rax, [rax + r11]
                    e.gs_load(11, TEB_TLS_S2);
                } else {
                    // lea rax, [rax + b]
                    e.b((u8)(0x48 | ((b >> 3) << 1))); e.b(0x8D);
                    e.b(0x04); e.b((u8)(((b & 7) << 3) | 0));
                }
            }
            ZydisEncoderRequest req{};
            req.machine_mode = ZYDIS_MACHINE_MODE_LONG_64;
            req.mnemonic = ZYDIS_MNEMONIC_MOV;
            req.operand_count = 2;
            req.operands[0].type = ZYDIS_OPERAND_TYPE_REGISTER;
            req.operands[0].reg.value = ZYDIS_REGISTER_RAX;
            req.operands[1].type = ZYDIS_OPERAND_TYPE_MEMORY;
            req.operands[1].mem.size = 8;
            req.operands[1].mem.base = ZYDIS_REGISTER_RAX;
            req.operands[1].mem.index = op.mem.index;
            req.operands[1].mem.scale = op.mem.index ? op.mem.scale : 0;
            req.operands[1].mem.displacement = op.mem.disp.value;
            ZyanUSize len = 15;
            if (ZYAN_FAILED(ZydisEncoderEncodeInstruction(&req, e.p, &len)))
                die("encode fs/gs indirect branch failed at %llx", (unsigned long long)ip);
            e.p += len;
            return;
        }
        ZydisEncoderRequest req{};
        req.machine_mode = ZYDIS_MACHINE_MODE_LONG_64;
        req.mnemonic = ZYDIS_MNEMONIC_MOV;
        req.operand_count = 2;
        req.operands[0].type = ZYDIS_OPERAND_TYPE_REGISTER;
        req.operands[0].reg.value = ZYDIS_REGISTER_RAX;
        req.operands[1].type = ZYDIS_OPERAND_TYPE_MEMORY;
        req.operands[1].mem.size = 8;
        req.operands[1].mem.base = op.mem.base;
        req.operands[1].mem.index = op.mem.index;
        req.operands[1].mem.scale = op.mem.index ? op.mem.scale : 0;
        req.operands[1].mem.displacement = op.mem.disp.value;
        ZyanUSize len = 15;
        if (ZYAN_FAILED(ZydisEncoderEncodeInstruction(&req, e.p, &len)))
            die("encode mov rax, mem failed at %llx", (unsigned long long)ip);
        e.p += len;
        return;
    }
    die("indirect branch operand at %llx", (unsigned long long)ip);
}

// Rewrites an instruction with an fs:/gs: memory operand using per-thread Ctx->fs_base/gs_base.
static void emit_segment(Emit& e, const ZydisDecodedInstruction& in, const ZydisDecodedOperand* ops, u64 ip) {
    int memi = -1;
    for (int i = 0; i < in.operand_count; i++) {
        if (ops[i].type == ZYDIS_OPERAND_TYPE_MEMORY &&
            (ops[i].mem.segment == ZYDIS_REGISTER_FS || ops[i].mem.segment == ZYDIS_REGISTER_GS)) {
            memi = i;
            break;
        }
    }
    if (memi < 0) die("segment prefix without fs/gs operand at %llx", (unsigned long long)ip);
    const ZydisDecodedOperand& m = ops[memi];
    if (m.mem.base == ZYDIS_REGISTER_RIP) die("fs:[rip] at %llx", (unsigned long long)ip);
    int t = pick_scratch(in, ops);
    if (t < 0) die("no scratch register for fs/gs at %llx", (unsigned long long)ip);

    e.gs_store(TEB_TLS_TMP, t);
    e.gs_load(t, (m.mem.segment == ZYDIS_REGISTER_FS) ? TEB_TLS_FS : TEB_TLS_GS);

    int base = reg_index(m.mem.base);
    if (base >= 0) {
        // lea t, [base + t*1] (no flags)
        e.b((u8)(0x48 | ((t >> 3) << 2) | ((t >> 3) << 1) | (base >> 3))); e.b(0x8D);
        if ((base & 7) == 5) {
            e.b((u8)(0x44 | ((t & 7) << 3)));
            e.b((u8)(((t & 7) << 3) | (base & 7)));
            e.b(0);
        } else {
            e.b((u8)(0x04 | ((t & 7) << 3)));
            e.b((u8)(((t & 7) << 3) | (base & 7)));
        }
    }
    ZydisEncoderRequest req;
    if (ZYAN_FAILED(ZydisEncoderDecodedInstructionToEncoderRequest(&in, ops, in.operand_count_visible, &req)))
        die("re-encode fs/gs request failed at %llx", (unsigned long long)ip);
    req.prefixes &= ~(ZYDIS_ATTRIB_HAS_SEGMENT_FS | ZYDIS_ATTRIB_HAS_SEGMENT_GS | ZYDIS_ATTRIB_HAS_SEGMENT);
    bool done = false;
    for (int i = 0; i < req.operand_count; i++) {
        if (req.operands[i].type != ZYDIS_OPERAND_TYPE_MEMORY) continue;
        req.operands[i].mem.base = (ZydisRegister)(ZYDIS_REGISTER_RAX + t);
        done = true;
    }
    if (!done) die("no memory operand to rewrite at %llx", (unsigned long long)ip);
    ZyanUSize len = 15;
    if (ZYAN_FAILED(ZydisEncoderEncodeInstruction(&req, e.p, &len)))
        die("re-encode fs/gs instruction failed at %llx", (unsigned long long)ip);
    e.p += len;
    e.gs_load(t, TEB_TLS_TMP);
}

// Rewrites a RIP-relative instruction whose target is > 2 GiB from the code cache.
static void emit_rip_rel_far(Emit& e, const ZydisDecodedInstruction& in, const ZydisDecodedOperand* ops, u64 ip, u64 target) {
    // Special case: `lea dst, [rip + disp]` -> `movabs dst, target` (zero scratch needed!)
    if (in.mnemonic == ZYDIS_MNEMONIC_LEA && ops[0].type == ZYDIS_OPERAND_TYPE_REGISTER) {
        int dst = reg_index(ops[0].reg.value);
        if (dst >= 0 && ops[0].size == 64) {
            e.mov_imm64(dst, target);
            return;
        }
    }
    int t = pick_scratch(in, ops);
    if (t < 0) die("no scratch register for far rip-relative at %llx", (unsigned long long)ip);
    e.gs_store(TEB_TLS_TMP, t);
    e.mov_imm64(t, target);
    ZydisEncoderRequest req;
    if (ZYAN_FAILED(ZydisEncoderDecodedInstructionToEncoderRequest(&in, ops, in.operand_count_visible, &req)))
        die("re-encode far rip-rel request failed at %llx", (unsigned long long)ip);
    bool done = false;
    for (int i = 0; i < req.operand_count; i++) {
        if (req.operands[i].type != ZYDIS_OPERAND_TYPE_MEMORY) continue;
        if (req.operands[i].mem.base == ZYDIS_REGISTER_RIP) {
            req.operands[i].mem.base = (ZydisRegister)(ZYDIS_REGISTER_RAX + t);
            req.operands[i].mem.displacement = 0;
            done = true;
        }
    }
    if (!done) die("far rip-rel had no rip memory operand at %llx", (unsigned long long)ip);
    ZyanUSize len = 15;
    if (ZYAN_FAILED(ZydisEncoderEncodeInstruction(&req, e.p, &len)))
        die("re-encode far rip-rel instruction failed at %llx", (unsigned long long)ip);
    e.p += len;
    e.gs_load(t, TEB_TLS_TMP);
}

static u8* alias_of(MemfdView& v) { // where v.base is in the third view
    u64 skip = v.off & 0xFFFF;
    if (!v.alias) v.alias = (u8*)MapViewOfFile(v.section, FILE_MAP_WRITE, (DWORD)((v.off - skip) >> 32), (DWORD)(v.off - skip), v.len + skip);
    return v.alias ? v.alias + skip : nullptr;
}
static void note_code_line(const std::vector<CodePage*>& pages, u64 at) { // code is going to be read there
    LONG64 bit = (LONG64)(1ull << (at >> 6 & 63));
    for (CodePage* p : pages) if (!(p->lines & bit)) InterlockedOr64(&p->lines, bit);
}

// Write-protect a guest code page so self-modifying/JIT writes trigger VEH invalidation.
static bool g_paged = false; // see linux_pager.inc
static void remove_lazy_range(u64 start, u64 end);
static void protect_code_page(u64 guest_addr) {
    u64 page = guest_addr & ~0xFFFull;
    if (g_translated_pages.count(page) || g_checked_ro_pages.count(page)) return;
    // Check if this page belongs to a dual-mapped memfd RX view (e.g. Berberis / ART JIT):
    // if so, write-protect the corresponding page in any RW view of the same Section!
    {
        std::lock_guard<std::mutex> lk(g_memfd_mu);
        for (const auto& rx : g_memfd_views) {
            if (page >= rx.base && page < rx.base + rx.len) {
                u64 file_off = rx.off + (page - rx.base);
                for (auto& rw : g_memfd_views) {
                    if (rw.id == rx.id && (rw.prot & 2) &&
                        file_off >= rw.off && file_off < rw.off + rw.len) {
                        u64 rw_page = rw.base + (file_off - rw.off);
                        DWORD old;
                        VirtualProtect((void*)rw_page, 4096, PAGE_READONLY, &old);
                        bool fresh = !g_translated_pages.count(rw_page);
                        add_code_page(rw_page);
                        CodePage& cp = code_page(rw_page);
                        if (u8* a = alias_of(rw); a && (!cp.minus_number || cp.minus_number == 0 - (rw_page >> 12))) {
                            cp.to_alias = (i64)(a - (u8*)rw.base);
                            if (fresh) InterlockedExchange64(&cp.lines, NO_CODE);
                            cp.minus_number = 0 - (rw_page >> 12);
                            auto& known = g_code_lines[page];
                            if (std::find(known.begin(), known.end(), &cp) == known.end()) known.push_back(&cp);
                        }
                        g_rw_to_rx_pages[rw_page].push_back(page);
                    }
                }
                g_checked_ro_pages.insert(page);
                return;
            }
        }
    }
    MEMORY_BASIC_INFORMATION mi;
    if (VirtualQuery((void*)page, &mi, sizeof mi) && mi.State == MEM_COMMIT) {
        if (g_paged && mi.Type == MEM_MAPPED) remove_lazy_range(page, page + 4096); // on_fault has to hear of a write
        if (mi.Protect == PAGE_READWRITE || mi.Protect == PAGE_EXECUTE_READWRITE ||
            mi.Protect == PAGE_WRITECOPY || mi.Protect == PAGE_EXECUTE_WRITECOPY) {
            DWORD old;
            VirtualProtect((void*)page, 4096, PAGE_READONLY, &old);
            add_code_page(page);
        } else {
            g_checked_ro_pages.insert(page);
        }
    }
}

// Before an instruction that often writes to code, see g_code_filter. Changes no flags and no memory of the guest.
struct LateStore { u8* jump; u8* store; u64 ip; u8 fast[15]; u8 fast_len, a, b; }; // what comes behind the block: see emit_late_store
static std::vector<LateStore> g_late_stores; // of the block that is being translated
static void emit_store_check(Emit& e, const CodeSlab& slab, const ZydisDecodedInstruction& in, const ZydisDecodedOperand* ops, u64 ip, CodeWriter& w) {
    static const bool can = [] { int r[4]; __cpuidex(r, 7, 0); return (r[1] >> 8 & 1) != 0; }(); // BMI2: rorx
    const ZydisDecodedOperand* m = nullptr;
    for (int i = 0; i < in.operand_count_visible; i++) if (ops[i].type == ZYDIS_OPERAND_TYPE_MEMORY && (ops[i].actions & ZYDIS_OPERAND_ACTION_MASK_WRITE)) m = &ops[i];
    if (!can || !m || m->mem.type != ZYDIS_MEMOP_TYPE_MEM || in.address_width != 64 || m->mem.base == ZYDIS_REGISTER_RIP || (in.attributes & (ZYDIS_ATTRIB_HAS_SEGMENT_FS | ZYDIS_ATTRIB_HAS_SEGMENT_GS))) return;
    ZydisEncoderRequest req{};
    req.machine_mode = ZYDIS_MACHINE_MODE_LONG_64;
    req.mnemonic = ZYDIS_MNEMONIC_LEA;
    req.operand_count = 2;
    req.operands[0].type = ZYDIS_OPERAND_TYPE_REGISTER;
    req.operands[0].reg.value = ZYDIS_REGISTER_RCX;
    req.operands[1].type = ZYDIS_OPERAND_TYPE_MEMORY;
    req.operands[1].mem.base = m->mem.base;
    req.operands[1].mem.index = m->mem.index;
    req.operands[1].mem.scale = m->mem.index == ZYDIS_REGISTER_NONE ? 0 : m->mem.scale;
    req.operands[1].mem.displacement = m->mem.disp.value;
    req.operands[1].mem.size = 8;
    u8 lea[16];
    ZyanUSize len = sizeof lea;
    if (ZYAN_FAILED(ZydisEncoderEncodeInstruction(&req, lea, &len))) return;
    w.what = CodeWriter::OTHER;
    w.size = (u8)(m->size / 8);
    w.len = in.length;
    const ZydisDecodedOperand& from = ops[1];
    if (m == ops && in.operand_count_visible == 2 && in.encoding != ZYDIS_INSTRUCTION_ENCODING_EVEX) switch (in.mnemonic) {
    case ZYDIS_MNEMONIC_MOV:
        if (from.type == ZYDIS_OPERAND_TYPE_IMMEDIATE) { w.what = CodeWriter::IMM; w.imm = from.imm.value.u; }
        else if (from.type == ZYDIS_OPERAND_TYPE_REGISTER && reg_index(from.reg.value) >= 0 && !(from.reg.value >= ZYDIS_REGISTER_AH && from.reg.value <= ZYDIS_REGISTER_BH)) { w.what = CodeWriter::GPR; w.reg = (u8)reg_index(from.reg.value); }
        break;
    case ZYDIS_MNEMONIC_MOVUPS: case ZYDIS_MNEMONIC_MOVAPS: case ZYDIS_MNEMONIC_MOVDQU: case ZYDIS_MNEMONIC_MOVDQA: case ZYDIS_MNEMONIC_MOVQ: case ZYDIS_MNEMONIC_MOVD:
    case ZYDIS_MNEMONIC_VMOVUPS: case ZYDIS_MNEMONIC_VMOVAPS: case ZYDIS_MNEMONIC_VMOVDQU: case ZYDIS_MNEMONIC_VMOVDQA: case ZYDIS_MNEMONIC_VMOVQ: case ZYDIS_MNEMONIC_VMOVD:
        for (int first : {ZYDIS_REGISTER_XMM0, ZYDIS_REGISTER_YMM0})
            if (from.type == ZYDIS_OPERAND_TYPE_REGISTER && from.reg.value >= first && from.reg.value < first + 16) { w.what = CodeWriter::VEC; w.reg = (u8)(from.reg.value - first); }
        break;
    default: break;
    }
    // Two registers besides rcx, not the one that is stored.
    LateStore l{nullptr, nullptr, ip};
    int from_reg = w.what == CodeWriter::GPR ? w.reg : -1;
    l.a = from_reg == 0 ? 2 : 0;
    l.b = from_reg == 0 || from_reg == 2 ? 6 : 2;
    ZydisEncoderRequest st{};
    if (w.what != CodeWriter::OTHER && from_reg != 1 && ZYAN_SUCCESS(ZydisEncoderDecodedInstructionToEncoderRequest(&in, ops, in.operand_count_visible, &st))) {
        st.operands[0].mem.base = ZYDIS_REGISTER_RCX;
        st.operands[0].mem.index = ZYDIS_REGISTER_NONE;
        st.operands[0].mem.scale = 0;
        st.operands[0].mem.displacement = 0;
        ZyanUSize n = sizeof l.fast;
        if (ZYAN_SUCCESS(ZydisEncoderEncodeInstruction(&st, l.fast, &n))) l.fast_len = (u8)n;
    }
    u8 A = l.a;
    e.gs_store(TEB_TLS_S1, A);
    e.gs_store(TEB_TLS_S2, 1);
    e.bytes(lea, len);
    e.gs_store(TEB_TLS_S3, 1);                                  // for dispatch
    e.rorx(A, 1, 12);                                           // the page's number
    e.b(0x0F); e.b(0xB7); e.b((u8)(0xC0 | A << 3 | A));         // movzx A, A.16
    e.mov_imm64(1, (u64)g_code_filter);
    e.b(0x0F); e.b(0xB6); e.b(0x0C); e.b((u8)(A << 3 | 1));     // movzx ecx, byte [rcx + A]
    e.b(0xE3); e.b(5);                                          // jrcxz over the jump
    l.jump = e.jmp(0);
    e.gs_load(A, TEB_TLS_S1);
    e.gs_load(1, TEB_TLS_S2);
    l.store = e.p;
    g_late_stores.push_back(l);
}
// Behind the block: the page has code. See g_code_pages.
static void emit_late_store(Emit& e, const CodeSlab& slab, const LateStore& l, u8* done) {
    u8 A = l.a, B = l.b;
    std::vector<u8*> slow;
    auto unless_zero = [&] { e.b(0xE3); e.b(5); slow.push_back(e.jmp(0)); }; // jrcxz over a jump
    auto line_is_free = [&] { // rcx: the address in any view, or something with the same low bits
        e.rorx(A, 1, 6);
        e.shift(1, 1, B, 16, A);                                // rcx = [B + lines] >> line
        e.b((u8)(0xB8 + A)); e.d32(62);
        e.shift(0, 1, 1, -1, A);                                // rcx <<= 62: this line and the next
        unless_zero();
    };
    e.gs_store(TEB_TLS_JMP, B);
    if (l.fast_len) {
        e.b(0x48); e.b(0x8D); e.b((u8)(A << 3 | 4)); e.b((u8)(0x40 | A << 3 | A)); // lea A, [A + A * 2]
        e.mov_imm64(B, (u64)g_code_pages);
        e.b(0x48); e.b(0x8D); e.b((u8)(B << 3 | 4)); e.b((u8)(0xC0 | A << 3 | B)); // lea B, [B + A * 8]
        static_assert(sizeof(CodePage) == 24 && offsetof(CodePage, to_alias) == 8 && offsetof(CodePage, lines) == 16);
        e.gs_load(1, TEB_TLS_S3);
        e.b((u8)(0xB8 + A)); e.d32(12);
        e.shift(1, A, 1, -1, A);                                // A = the page's number
        e.b(0x48); e.b(0x8B); e.b((u8)(1 << 3 | B));            // mov rcx, [B]
        e.b(0x48); e.b(0x8D); e.b(0x0C); e.b((u8)(A << 3 | 1)); // lea rcx, [rcx + A]
        unless_zero();                                          // another page
        e.gs_load(1, TEB_TLS_S3);
        line_is_free();
        e.gs_load(1, TEB_TLS_S3);
        e.b(0x48); e.b(0x8B); e.b((u8)(0x40 | A << 3 | B)); e.b(8); // mov A, [B + to_alias]
        e.b(0x48); e.b(0x8D); e.b(0x0C); e.b((u8)(A << 3 | 1));
        e.bytes(l.fast, l.fast_len);
        e.b(0x0F); e.b(0xAE); e.b(0xF0);                        // mfence
        line_is_free();                                         // still
        e.gs_load(A, TEB_TLS_S1);
        e.gs_load(1, TEB_TLS_S2);
        e.gs_load(B, TEB_TLS_JMP);
        e.jmp((u64)done);
    }
    for (u8* f : slow) { i32 r = (i32)(e.p - (f + 4)); memcpy(f, &r, 4); }
    e.gs_load(A, TEB_TLS_S1);
    e.gs_load(1, TEB_TLS_S2);
    e.gs_load(B, TEB_TLS_JMP);
    emit_stub(e, slab.thunk_pad, l.ip, K_STORE, l.store);
}

struct Pending { u8* field; u64 target; };

// Nothing that a compiler makes uses the flags after a call, so the fast RET compares with them, and so does an
// indirect CALL. Assembly may return something in the carry flag: the decompressor of UPX does. Where a call is
// followed by an instruction that wants the flags, all code nearby (the same library) gets a RET that leaves them alone.
static std::set<u64> g_flag_regions;    // guest address >> 20; under g_xlate_lock
static std::vector<u64> g_flag_news;    // of these, those whose blocks are still the old ones
static std::atomic<bool> g_flag_any{false};
static bool keeps_flags(u64 guest) { return g_flag_any && g_flag_regions.count(guest >> 20); }
static bool wants_flags(u64 ip) { // the code after a call
    u32 left = ZYDIS_CPUFLAG_CF | ZYDIS_CPUFLAG_PF | ZYDIS_CPUFLAG_AF | ZYDIS_CPUFLAG_ZF | ZYDIS_CPUFLAG_SF | ZYDIS_CPUFLAG_OF;
    u64 page = (ip - 1) >> 12;
    for (int n = 0; n < 8; n++) {
        size_t room = (size_t)(4096 - (ip & 4095));
        if (ip >> 12 != page || room < 15) { // is there more?
            MEMORY_BASIC_INFORMATION mi;
            u64 at = (ip >> 12 != page ? ip : ip + room) & ~4095ull;
            bool more = VirtualQuery((void*)at, &mi, sizeof mi) && mi.State == MEM_COMMIT && !(mi.Protect & (PAGE_NOACCESS | PAGE_GUARD));
            if (ip >> 12 != page) { if (!more) return false; page = ip >> 12; }
            else if (more) room = 15;
        }
        ZydisDecodedInstruction in;
        ZydisDecodedOperand ops[ZYDIS_MAX_OPERAND_COUNT];
        if (ZYAN_FAILED(ZydisDecoderDecodeFull(&decoder, (const void*)ip, std::min<size_t>(room, 15), &in, ops))) return false;
        if (in.cpu_flags) {
            if (in.cpu_flags->tested & left) return true;
            left &= ~(in.cpu_flags->modified | in.cpu_flags->set_0 | in.cpu_flags->set_1 | in.cpu_flags->undefined);
        }
        if (!left || in.meta.category == ZYDIS_CATEGORY_CALL || in.meta.category == ZYDIS_CATEGORY_RET || in.meta.category == ZYDIS_CATEGORY_UNCOND_BR || in.meta.category == ZYDIS_CATEGORY_SYSCALL) return false;
        ip += in.length;
    }
    return false;
}

struct KeptRegion;
static bool kept_hook(u64 at); // see dbt_keep.inc
static u64 kept_end(u64 at);
static void kept_after_fork();
static void kept_jump(PicSite* pic, u64 cell);
static bool kept_heavy(u64 at);
static void kept_note_map(const std::string& name, u64 at, u64 len, u64 off, u64 prot);
// Caller must hold g_xlate_lock exclusively.
#include "dbt_len.inc"
static u64 translate_locked(u64 guest) {
    static const bool check = getenv("X86DBT_CHECK") != nullptr;
    u64 noticed = ~0ull; // the page where a change would be noticed
    LARGE_INTEGER t0, t1;
    QueryPerformanceCounter(&t0);
    // A piece of Berberis' code from the file is translated as a whole: what it jumps to in itself needs no stubs.
    const u64 region = kept_end(guest); // where it ends, or 0
    CodeSlab& slab = get_slab_for(guest, 65536 + (region ? (size_t)(region - guest) * 8 : 0));
    struct Inside { u8* field; u64 target; };
    static std::vector<Inside> inside;
    inside.clear();
    struct ToCell { PicSite* pic; u64 cell; };
    static std::vector<ToCell> jumps;
    jumps.clear();
    static std::vector<u64> entries; // more blocks in it: where calls come back to
    entries.clear();
    // 16-byte align block starts for consistent I-cache / Op-cache / BTB alignment. The guest's address stands before.
    slab.cur = (u8*)(((u64)slab.cur + sizeof(BlockHead) + 15) & ~15ull);
    static InsnMap insns[16384];
    const int most = region ? 16000 : 200;
    const bool all = region && kept_heavy(guest);
    u32 insn_count = 0;
    Emit e{slab.cur};
    u64 host = (u64)e.p;
    BlockHead* head = head_of(host);
    head->guest = guest;

    static std::vector<Pending> pend;
    pend.clear();
    u64 ip = guest;
    bool ended = false;
    const std::vector<CodePage*>* lines = nullptr; // see g_code_pages
    u64 noted = ~0ull;
    auto notice = [&](u64 page) {
        protect_code_page(noticed = page);
        auto l = g_code_lines.find(page);
        lines = l == g_code_lines.end() ? nullptr : &l->second;
        noted = ~0ull;
    };
    auto here = [&](u64 t) { return region && t > guest && t < region; };
    for (int n = 0; n < most; n++) {
        if (ended) { // in a region: go on where something jumps to
            u64 to = ~0ull;
            for (auto& i : inside) if (i.target >= ip) to = std::min(to, i.target);
            if (all && to != ~0ull) to = ip; // has loops: what is next is reached from behind
            if (all && insn_count && *(u16*)(guest + insns[insn_count - 1].guest_off) == 0x25FF) to = ip + 8; // jmp [rip + 0]: its data
            if (all && insn_count > 1 && ip - (guest + insns[insn_count - 2].guest_off) == 8 && *(u64*)(ip - 8) == 0x08EB0000000215FF) to = ip + 8; // call [rip + 2]; jmp over the data
            if (all && to < region) { ip = to; ended = false; continue; }
            if (to == ~0ull) break;
            ip = to;
            ended = false;
        }
        if (region && ip >= region) break;
        if ((ip & ~0xFFFull) != noticed) notice(ip & ~0xFFFull);
        if (lines && ip >> 6 != noted) { note_code_line(*lines, ip); noted = ip >> 6; }
        u64 h_off = (u64)e.p - host;
        u64 g_off = ip - guest;
        if (h_off < 0x10000 && g_off < 0x10000) insns[insn_count++] = {(u16)h_off, (u16)g_off};

        if (n == 0 && kept_hook(ip)) {
            emit_stub(e, slab.thunk_pad, ip, K_HOOK, nullptr);
            ip++;
            ended = true;
            break;
        }

        int plain = plain_length((const u8*)ip);
        if (check && plain) {
            ZydisDecodedInstruction in;
            ZydisDecodedOperand ops[ZYDIS_MAX_OPERAND_COUNT];
            bool jumps = ZYAN_FAILED(ZydisDecoderDecodeFull(&decoder, (const void*)ip, 15, &in, ops)) || in.meta.category == ZYDIS_CATEGORY_COND_BR || in.meta.category == ZYDIS_CATEGORY_UNCOND_BR || in.meta.category == ZYDIS_CATEGORY_CALL || in.meta.category == ZYDIS_CATEGORY_RET;
            if (jumps || in.length != plain || (in.attributes & (ZYDIS_ATTRIB_HAS_SEGMENT_FS | ZYDIS_ATTRIB_HAS_SEGMENT_GS | ZYDIS_ATTRIB_IS_RELATIVE))) die("plain_length is wrong at %llx: %d, %02x %02x %02x %02x %02x", (unsigned long long)ip, plain, ((u8*)ip)[0], ((u8*)ip)[1], ((u8*)ip)[2], ((u8*)ip)[3], ((u8*)ip)[4]);
        }
        if (plain && lines && ((ip + plain - 1) ^ ip) < 4096 && (ip + plain - 1) >> 6 != noted) { note_code_line(*lines, ip + plain - 1); if (plain_length((const u8*)ip) != plain) plain = 0; }
        if (plain && ((ip + plain - 1) ^ ip) < 4096 && !(!g_code_writers.empty() && g_code_writers.count(ip))) {
            e.bytes((const u8*)ip, plain);
            ip += plain;
            continue;
        }

        if (!plain && lines) note_code_line(*lines, std::min(ip + 14, ip | 0xFFF)); // it may be so long
        ZydisDecodedInstruction in;
        ZydisDecodedOperand ops[ZYDIS_MAX_OPERAND_COUNT];
        if (ZYAN_FAILED(ZydisDecoderDecodeFull(&decoder, (const void*)ip, 15, &in, ops))) { // the program learns of it when it gets there
            emit_stub(e, slab.thunk_pad, ip, K_FAULT, nullptr);
            ended = true;
            break;
        }
        u64 next = ip + in.length;
        if ((next - 1) >> 12 != ip >> 12) {
            notice((next - 1) & ~0xFFFull);
            if (lines) note_code_line(*lines, next - 1);
            if (ZYAN_FAILED(ZydisDecoderDecodeFull(&decoder, (const void*)ip, 15, &in, ops)) || ip + in.length != next) die("code that changes at %llx", (unsigned long long)ip);
        }
        const u8* raw = (const u8*)ip;
        if (!g_code_writers.empty()) if (auto w = g_code_writers.find(ip); w != g_code_writers.end() && w->second.count >= CODE_WRITER) emit_store_check(e, slab, in, ops, ip, w->second);

        switch (in.mnemonic) {
        case ZYDIS_MNEMONIC_SYSCALL:
            emit_stub(e, slab.thunk_pad, next, K_SYSCALL, nullptr);
            ended = true;
            break;
        case ZYDIS_MNEMONIC_JMP: {
            if (ops[0].type == ZYDIS_OPERAND_TYPE_IMMEDIATE) {
                u64 t; ZydisCalcAbsoluteAddress(&in, &ops[0], ip, &t);
                if (here(t)) inside.push_back({e.jmp(0), t});
                else { e.keep_whole(1, 4); pend.push_back({e.jmp(0), t}); }
            } else if (int kind = insn_count > 1 ? narrow_jump(guest + insns[insn_count - 2].guest_off, ip) : 0) {
                u8* untranslated;
                PicSite* pic = emit_narrow_lookup(e, slab, kind, &untranslated);
                if (untranslated) pend.push_back({untranslated, g_not_translated});
                // movabs rcx, cell; mov ecx, [rcx]; jmp rcx: in a kept piece the cell is known to be one of Berberis' table
                if (region && kind == 2 && insn_count > 2) if (u64 m = guest + insns[insn_count - 3].guest_off; m + 12 == ip && *(u16*)m == 0xB948) jumps.push_back({pic, *(u64*)(m + 2)});
            } else {
                e.gs_store(TEB_TLS_S1, 0);
                emit_mov_rax_operand(e, in, ops[0], ip);
                emit_lookup(e, slab, one_target(ops[0]) ? 1 : 4);
            }
            ended = true;
            break;
        }
        case ZYDIS_MNEMONIC_CALL: {
            auto emit_push_ret = [&]() {
                if ((next >> 31) == 0) {
                    e.b(0x68); e.d32((u32)next);                                // push imm32 (fast path < 2 GiB)
                } else {
                    e.b(0x48); e.b(0x8D); e.b(0x64); e.b(0x24); e.b(0xF8);      // lea rsp, [rsp-8]
                    e.b(0xC7); e.b(0x04); e.b(0x24); e.d32((u32)next);          // mov dword [rsp], lo
                    e.b(0xC7); e.b(0x44); e.b(0x24); e.b(0x04); e.d32((u32)(next >> 32)); // mov dword [rsp+4], hi
                }
            };
            // 2-instruction TEB shadow return slot: stores {guest_next, host_ret_stub} for RET fast path.
            if (!keeps_flags(ip) && wants_flags(next)) {
                static const bool tell = getenv("X86DBT_MISSING") != nullptr;
                if (tell) fprintf(stderr, "[dbt] flags are used after the call at %llx\n", (unsigned long long)ip);
                for (u64 r = (ip >> 20) - 1; r <= (ip >> 20) + 1; r++) if (g_flag_regions.insert(r).second) g_flag_news.push_back(r);
                g_flag_any = true;
            }
            u8* ret_stub_imm = nullptr;
            u8* ret_stub_disp = nullptr;
            auto emit_shadow_push = [&]() {
                if ((next >> 31) == 0) {
                    e.gs_store_imm32(TEB_TLS_SRSP, (u32)next);
                } else {
                    e.gs_store(TEB_TLS_TMP, 11);
                    e.mov_imm64(11, next);
                    e.gs_store(TEB_TLS_SRSP, 11);
                    if ((u64)e.p >> 31) {
                        e.b(0x4C); e.b(0x8D); e.b(0x1D); ret_stub_disp = e.p; e.d32(0);
                        e.gs_store(TEB_TLS_GRSP, 11);
                        e.gs_load(11, TEB_TLS_TMP);
                        return;
                    }
                    e.gs_load(11, TEB_TLS_TMP);
                }
                if (((u64)e.p >> 31) == 0) {
                    e.b(0x65); e.b(0x48); e.b(0xC7); e.gs_abs(0, TEB_TLS_GRSP);
                    ret_stub_imm = e.p; e.d32(0);
                } else {
                    e.gs_store(TEB_TLS_TMP, 11);
                    e.b(0x4C); e.b(0x8D); e.b(0x1D); ret_stub_disp = e.p; e.d32(0);
                    e.gs_store(TEB_TLS_GRSP, 11);
                    e.gs_load(11, TEB_TLS_TMP);
                }
            };
            if (ops[0].type == ZYDIS_OPERAND_TYPE_IMMEDIATE) {
                u64 t; ZydisCalcAbsoluteAddress(&in, &ops[0], ip, &t);
                emit_push_ret();
                emit_shadow_push();
                if (here(t)) inside.push_back({e.jmp(0), t});
                else { e.keep_whole(1, 4); pend.push_back({e.jmp(0), t}); }
            } else {
                e.gs_store(TEB_TLS_S1, 0);
                emit_mov_rax_operand(e, in, ops[0], ip);
                emit_push_ret();
                emit_shadow_push();
                emit_lookup(e, slab, one_target(ops[0]) ? 1 : 4, !keeps_flags(ip));
            }
            if (here(next)) { // the code goes on right there, as a block of its own
                e.p = (u8*)(((u64)e.p + sizeof(BlockHead) + 15) & ~15ull);
                head_of((u64)e.p)->guest = next;
                entries.push_back((u64)e.p);
            }
            u8* ret_stub = e.p;
            if (ret_stub_imm) {
                u32 v = (u32)(u64)ret_stub;
                memcpy(ret_stub_imm, &v, 4);
            } else if (ret_stub_disp) {
                i32 rdisp = (i32)((u64)ret_stub - (u64)(ret_stub_disp + 4));
                memcpy(ret_stub_disp, &rdisp, 4);
            }
            if (here(next)) break;
            e.keep_whole(1, 4);
            pend.push_back({e.jmp(0), next});
            ended = true;
            break;
        }
        case ZYDIS_MNEMONIC_RET: {
            u32 extra = (in.operand_count_visible && ops[0].type == ZYDIS_OPERAND_TYPE_IMMEDIATE) ? (u32)ops[0].imm.value.u : 0;
            e.gs_store(TEB_TLS_S1, 0);                                          // save guest rax
            e.b(0x48); e.b(0x8B); e.b(0x04); e.b(0x24);                         // mov rax, [rsp] (guest target)
            e.b(0x48); e.b(0x8D); e.b(0xA4); e.b(0x24); e.d32(8 + extra);       // lea rsp, [rsp+8+n]
            if (keeps_flags(ip)) { emit_lookup(e, slab); ended = true; break; }
            // Macro-fused shadow return slot check (zero rcx save, zero jrcxz, zero table lookup!):
            e.b(0x65); e.b(0x48); e.b(0x3B); e.gs_abs(0, TEB_TLS_SRSP);         // cmp rax, gs:[RET_G]
            e.b(0x75); u8* miss_rel = e.p; e.b(0);                              // jne short .miss (MACRO-FUSED!)
            e.gs_load(0, TEB_TLS_S1);                                           // restore guest rax
            e.gs_jmp(TEB_TLS_GRSP);                                             // jmp qword ptr gs:[RET_H]
            *miss_rel = (u8)(e.p - (miss_rel + 1));
            emit_lookup(e, slab, 0, true);
            ended = true;
            break;
        }
        case ZYDIS_MNEMONIC_JRCXZ: case ZYDIS_MNEMONIC_JECXZ:
        case ZYDIS_MNEMONIC_LOOP: case ZYDIS_MNEMONIC_LOOPE: case ZYDIS_MNEMONIC_LOOPNE: {
            u64 t; ZydisCalcAbsoluteAddress(&in, &ops[0], ip, &t);
            u8 op = raw[in.raw.prefix_count];
            for (size_t at = in.raw.prefix_count + 5; ((u64)(e.p + at) & 63) + 4 > 64 || ((u64)(e.p + at + 5) & 63) + 4 > 64;) e.b(0x90); // see keep_whole
            if (in.raw.prefix_count) e.bytes(raw, in.raw.prefix_count);
            e.b(op); e.b(2);
            e.b(0xEB); e.b(5);
            pend.push_back({e.jmp(0), t});
            pend.push_back({e.jmp(0), next});
            ended = true;
            break;
        }
        case ZYDIS_MNEMONIC_INT3: case ZYDIS_MNEMONIC_UD2: case ZYDIS_MNEMONIC_HLT:
            emit_stub(e, slab.thunk_pad, ip, K_FAULT, nullptr);
            ended = true;
            break;
        default:
            if (in.meta.category == ZYDIS_CATEGORY_COND_BR) {
                u64 t; ZydisCalcAbsoluteAddress(&in, &ops[0], ip, &t);
                if (here(t)) inside.push_back({e.jcc((u8)(in.opcode & 0x0F), 0), t});
                else { e.keep_whole(2, 4); pend.push_back({e.jcc((u8)(in.opcode & 0x0F), 0), t}); }
                if (here(next)) break;
                e.keep_whole(1, 4);
                pend.push_back({e.jmp(0), next});
                ended = true;
                break;
            }
            if (in.meta.category == ZYDIS_CATEGORY_UNCOND_BR || in.meta.category == ZYDIS_CATEGORY_CALL ||
                in.meta.category == ZYDIS_CATEGORY_RET || in.mnemonic == ZYDIS_MNEMONIC_SYSENTER)
                die("unsupported control transfer %s at %llx", ZydisMnemonicGetString(in.mnemonic), (unsigned long long)ip);
            if (in.attributes & (ZYDIS_ATTRIB_HAS_SEGMENT_FS | ZYDIS_ATTRIB_HAS_SEGMENT_GS)) {
                emit_segment(e, in, ops, ip);
                break;
            }
            if (in.attributes & ZYDIS_ATTRIB_IS_RELATIVE) {
                u64 target = next + (i64)in.raw.disp.value;
                i64 nd = (i64)target - (i64)(e.p + in.length);
                if (nd == (i32)nd) {
                    u8* at = e.p;
                    e.bytes(raw, in.length);
                    i32 d = (i32)nd;
                    memcpy(at + in.raw.disp.offset, &d, 4);
                } else {
                    emit_rip_rel_far(e, in, ops, ip, target);
                }
                break;
            }
            e.bytes(raw, in.length);
            break;
        }
        ip = next;
    }
    if (!ended) { e.keep_whole(1, 4); pend.push_back({e.jmp(0), ip}); }
    for (auto& i : inside) {
        auto to = std::lower_bound(insns, insns + insn_count, i.target - guest, [](const InsnMap& m, u64 at) { return m.guest_off < at; });
        if (to == insns + insn_count || to->guest_off != i.target - guest) { pend.push_back({i.field, i.target}); continue; } // into an instruction
        i32 r = (i32)((i64)(host + to->host_off) - (i64)(i.field + 4));
        memcpy(i.field, &r, 4);
    }
    for (const LateStore& l : g_late_stores) {
        i32 r = (i32)(e.p - (l.jump + 4));
        memcpy(l.jump, &r, 4);
        emit_late_store(e, slab, l, l.store + g_code_writers.find(l.ip)->second.len);
    }
    g_late_stores.clear();

    // Advance slab.cur before patching so far-jump pads (if any) never overlap stubs.
    slab.cur = e.p;
    for (Pending& p : pend) {
        Emit se{slab.cur};
        u8* s = emit_direct_stub(se, slab, p.target, p.field);
        slab.cur = se.p;
        patch_rel32(p.field, (u64)s);
        if (s - p.field >= 0x10000) continue;
        g_page_in_edges.add(p.target & ~0xFFFull, {(u64)p.field | (u64)(s - p.field) << 48});
        if (u64 to = g_blocks.find(p.target)) st_links += patch_rel32(p.field, to);
    }
    slab.cur = (u8*)(((u64)slab.cur + 3) & ~3ull);
    head->host_len = (u32)((u64)slab.cur - host);
    head->guest_len = (u16)(ip - guest);
    head->insns = (u16)insn_count;
    ensure_slab_committed(slab, insn_count * sizeof(InsnMap));
    const u64 map = (u64)slab.cur;
    memcpy(slab.cur, insns, insn_count * sizeof(InsnMap));
    slab.cur += insn_count * sizeof(InsnMap);
    slab.blocks.push_back((u32)(host - (u64)slab.base));
    for (u64 at : entries) { // each to the end of the whole
        BlockHead* h = head_of(at);
        u64 g = h->guest;
        const InsnMap* m = std::lower_bound(insns, insns + insn_count, g - guest, [](const InsnMap& m, u64 to) { return m.guest_off < to; });
        h->host_len = (u32)(map + (u64)(m - insns) * sizeof(InsnMap) - at); // see BlockHead::insn
        h->guest_len = (u16)(ip > g ? ip - g : 0);
        h->insns = (u16)(insns + insn_count - m);
        slab.blocks.push_back((u32)(at - (u64)slab.base));
        g_blocks.erase(g);
        g_blocks.insert(at);
        for (u64 pg = g & ~0xFFFull; pg < ip; pg += 4096) g_page_blocks.add(pg, {(i16)(i64)(g - pg), h->guest_len});
    }
    g_blocks.erase(guest);
    g_blocks.insert(host);
    for (u64 pg = guest & ~0xFFFull; pg < ip; pg += 4096) g_page_blocks.add(pg, {(i16)(i64)(guest - pg), (u16)(ip - guest)});

    for (auto& j : jumps) kept_jump(j.pic, j.cell);
    st_blocks++;
    st_guest_bytes += ip - guest;
    st_host_bytes += (u64)(slab.cur - (u8*)host);
    QueryPerformanceCounter(&t1);
    st_xlate_ticks += t1.QuadPart - t0.QuadPart;
    return host;
}

static u64 take_back(u64 guest) { // g_xlate_lock held exclusively
    auto it = g_parked.find(guest);
    if (it == g_parked.end()) return 0;
    Parked p = it->second;
    g_parked.erase(it);
    u64 end = guest + head_of(p.host)->guest_len;
    for (u64 pg = guest & ~0xFFFull; pg < end; pg += 4096) {
        protect_code_page(pg); // first: from now on a change is noticed
        if (!g_translated_pages.count(pg) && !g_checked_ro_pages.count(pg)) return 0;
    }
    for (u64 at = guest & ~63ull; at < end; at += 64) if (auto l = g_code_lines.find(at & ~0xFFFull); l != g_code_lines.end()) note_code_line(l->second, at);
    if (hash_code(guest, (size_t)(end - guest)) != p.hash) return 0;
    g_blocks.insert(p.host);
    for (u64 pg = guest & ~0xFFFull; pg < end; pg += 4096) {
        i16 from = (i16)(i64)(guest - pg);
        bool there = false;
        g_page_blocks.each(pg, [&](BlockAt x) { there |= x.from == from && x.len == (u16)(end - guest); });
        if (!there) g_page_blocks.add(pg, {from, (u16)(end - guest)});
    }
    st_taken_back++;
    return p.host;
}

static void forget_region(u64 mib);
static u64 lookup_or_translate(u64 guest);
template <class F> static u64 lookup_and_link(u64 guest, F link);
static char g_comm[16] = "dbt"; // of the program, see publish_name
static bool g_is_zygote = false; // Android's parent of all apps, see share_memory
#include "dbt_forget.inc"
static u64 lookup_or_translate(u64 guest) { return lookup_and_link(guest, nullptr); }
// `link`: what to do with it while nothing can change, if anything.
template <class F> static u64 lookup_and_link(u64 guest, F link) {
    constexpr bool links = !std::is_same_v<F, std::nullptr_t>;
    t_wanted = guest;
    if constexpr (!links) {
        AcquireSRWLockShared(&g_xlate_lock);
        u64 h = g_blocks.find(guest);
        ReleaseSRWLockShared(&g_xlate_lock);
        if (h) return h;
    }
    lock_translations();
    u64 h = g_blocks.find(guest);
    if (!h) h = take_back(guest);
    if (!h) h = translate_locked(guest);
    if constexpr (links) link(h);
    std::vector<u64> news;
    if (!g_flag_news.empty()) news.swap(g_flag_news);
    bool first = !g_code_grows && own_code_size() > FORGET_FROM;
    if (first) g_code_grows = true;
    ReleaseSRWLockExclusive(&g_xlate_lock);
    if (first) wake_watcher();
    for (u64 r : news) forget_region(r);
    return h;
}

// Fine-grained page-level invalidation: only removes blocks on `page` (and its dual-mapped RX page),
// unlinking only incoming direct/PIC/table edges to those pages so non-JIT code (libc, Berberis, ART)
// is NEVER re-translated!
static bool protect_pages(u64 addr, u64 len, u64 prot);

static void forget_block(u64 g, u16 len) { // and all ways to it; g_xlate_lock held exclusively; its page is not of g_page_blocks.old
    for (u64 page = g & ~0xFFFull; page < g + len; page += 4096) {
        auto list = g_page_blocks.now.find(page);
        if (list == g_page_blocks.now.end()) continue;
        auto& v = list->second;
        v.erase(std::remove_if(v.begin(), v.end(), [&](BlockAt b) { return page + (i64)b.from == g; }), v.end());
        if (v.empty()) g_page_blocks.now.erase(list);
    }
    if (!g_blocks.find(g)) return;
    g_blocks.erase(g);
    u64& en = table_entry(g);
    if (((u64*)en)[-1] == g) en = (u64)&g_no_block[1];
    g_page_in_edges.each(g & ~0xFFFull, [&](const InEdge& edge) {
        i32 now;
        memcpy(&now, edge.site(), 4);
        if ((u64)edge.site() + 4 + (i64)now != edge.stub() && ((DirectData*)(edge.stub() + DIRECT_STUB_DATA))->next == g) patch_rel32(edge.site(), edge.stub());
    });
    g_page_pics.each(g & ~0xFFFull, [&](const PicUse& u) {
        if (u.off == (g & 0xFFF) && u.site->get(u.slot) == g) u.site->set(u.slot, 0);
    });
}

// `writable`: the guest is writing to it, so also ends the protection. That has to happen before
// another thread can translate from the page again, or its next change would go unnoticed.
static void invalidate_code_page(u64 page, bool writable = false) {
    LARGE_INTEGER it0, it1;
    QueryPerformanceCounter(&it0);
    AcquireSRWLockExclusive(&g_xlate_lock);
    std::vector<u64> target_pages;
    target_pages.push_back(page);
    auto rwit = g_rw_to_rx_pages.find(page);
    if (rwit != g_rw_to_rx_pages.end()) {
        for (u64 rxp : rwit->second) {
            target_pages.push_back(rxp);
            g_checked_ro_pages.erase(rxp);
            g_code_lines.erase(rxp);
        }
        g_rw_to_rx_pages.erase(rwit);
    }
    bool any = false;
    std::vector<u64> before; // where blocks begin that reach into these pages
    auto unlink = [&](u64 tp, bool all) { // the direct jumps to this page, and the indirect ones
        g_page_in_edges.each(tp, [&](const InEdge& edge) { // they stay registered: they may be linked again
            i32 now;
            memcpy(&now, edge.site(), 4);
            if ((u64)edge.site() + 4 + (i64)now != edge.stub()) patch_rel32(edge.site(), edge.stub());
        });
        g_page_pics.each(tp, [&](const PicUse& u) {
            u64 g = tp + u.off;
            if (u.site->get(u.slot) == g && (all || std::find(before.begin(), before.end(), g) != before.end())) u.site->set(u.slot, 0);
        });
    };
    for (u64 tp : target_pages) {
        if (g_page_blocks.count(tp)) {
            any = true;
            g_page_blocks.each(tp, [&](BlockAt x) {
                i16 from = x.from;
                u64 g = tp + (i64)from, h = g_blocks.find(g);
                if (!h) return; // gone with the other page that it is on
                if (writable) g_parked[g] = {h, hash_code(g, head_of(h)->guest_len)};
                g_blocks.erase(g);
                u64& en = table_entry(g);
                if (((u64*)en)[-1] == g) en = (u64)&g_no_block[1];
                // It may begin on the page before, which is where the ways into it are listed:
                // Berberis changes jumps at the end of its code, and the old ones went on being used.
                if (from < 0) before.push_back(g);
            });
            g_page_blocks.erase(tp);
        }
        unlink(tp, true);
    }
    for (size_t i = 0; i < before.size(); i++) {
        u64 start = before[i] & ~0xFFFull;
        bool done = std::find(target_pages.begin(), target_pages.end(), start) != target_pages.end();
        for (size_t k = 0; k < i && !done; k++) done = (before[k] & ~0xFFFull) == start;
        if (!done) unlink(start, false);
    }
    if (any) {
        TlsSetValue(g_tls_srsp_slot, nullptr);
        st_jit_inval++;
    }
    remove_code_page(page);
    if (writable) protect_pages(page, 4096, 3);
    ReleaseSRWLockExclusive(&g_xlate_lock);
    QueryPerformanceCounter(&it1);
    st_inval_ticks += it1.QuadPart - it0.QuadPart;
}

// The guest writes to code with an instruction that is known. If it does so in one view of a memfd and runs it in
// another, only the blocks that change are forgotten: the page stays protected, and the write goes to a third view.
// Compilers put new code next to code in use, so mostly there are none. False: not done, the page has to be opened.
static u32 stored_value(Ctx* c, const CodeWriter& w) { return w.what == CodeWriter::GPR ? (u32)c->gpr[w.reg] : w.what == CodeWriter::IMM ? (u32)w.imm : *(u32*)((u8*)c->xsave_ptr + 160 + 16 * w.reg); }
// Berberis chains its pieces of code by changing where the jump at the end of one goes. The block need not be translated
// again for that: only its last jump goes somewhere else. `rel`: what the guest's jump is going to have.
static bool retarget(u64 g, u16 len, u32 rel) { // g_xlate_lock held exclusively
    u64 h = g_blocks.find(g), end = g + len;
    if (!h || len < 5 || *(u8*)(end - 5) != 0xE9) return false;
    const BlockHead* b = head_of(h);
    if (b->guest_len != len || !b->insns || b->insn(b->insns - 1).guest_off != len - 5) return false;
    auto* d = (DirectData*)(h + b->host_len - 12); // of the only stub, which is the last thing there
    i32 was;
    memcpy(&was, (void*)(end - 4), 4);
    if (d->next != end + (i64)was || !d->site) return false;
    u8 *site = (u8*)d + d->site, *stub = (u8*)d - DIRECT_STUB_DATA;
    u64 to = end + (i64)(i32)rel;
    patch_rel32(site, (u64)stub);
    *(volatile u64*)&d->next = to;
    g_page_in_edges.add(to & ~0xFFFull, {(u64)site | (u64)(stub - site) << 48});
    if (u64 there = g_blocks.find(to)) st_links += patch_rel32(site, there);
    return true;
}
static bool store_to_code(Ctx* c, u64 at, const CodeWriter& w) { // g_xlate_lock held exclusively
    if (w.what == CodeWriter::OTHER) return false;
    u64 last = (at + w.size - 1) & ~0xFFFull;
    std::pair<u64, u32> parts[8]; // where the blocks may be
    u64 runs_at = 0, written_at = 0;
    int n = 0;
    for (u64 page = at & ~0xFFFull; page <= last; page += 4096) {
        auto rx = g_rw_to_rx_pages.find(page);
        if (rx == g_rw_to_rx_pages.end()) { if (g_translated_pages.count(page)) return false; continue; }
        u64 from = std::max(at, page), to = std::min(at + w.size, page + 4096);
        for (u64 p : rx->second) {
            if (n == 8 || g_page_blocks.old.count(p)) return false;
            if (!g_page_blocks.now.count(p)) continue;
            if (!n) { runs_at = p + (from - page); written_at = from; }
            parts[n++] = {p + (from - page), (u32)(to - from)};
        }
    }
    if (!n) return false; // no code there any more
    u8* to = nullptr;
    {
        std::lock_guard<std::mutex> lk(g_memfd_mu);
        auto same = [&](const MemfdView& v) { // the list may still have a view that something else is mapped over now
            for (auto& u : g_memfd_views) if (u.id == v.id && runs_at >= u.base && runs_at < u.base + u.len && runs_at - u.base + u.off == written_at - v.base + v.off) return true;
            return false;
        };
        for (auto& v : g_memfd_views) {
            if (at < v.base || at + w.size > v.base + v.len || !(v.prot & 2) || !same(v)) continue;
            if (u8* a = alias_of(v)) to = a + (at - v.base);
        }
    }
    if (!to) return false;
    bool any = false;
    for (int i = 0; i < n; i++) {
        u64 x = parts[i].first, end = x + parts[i].second, page = x & ~0xFFFull;
        for (bool more = true; more;) { // the list changes when a block goes
            more = false;
            auto list = g_page_blocks.now.find(page);
            if (list == g_page_blocks.now.end()) break;
            for (BlockAt b : list->second) {
                u64 g = page + (i64)b.from;
                if (g >= end || g + b.len <= x) continue;
                if (w.size == 4 && parts[i].second == 4 && g + b.len == end && retarget(g, b.len, stored_value(c, w))) continue;
                forget_block(g, b.len);
                any = more = true;
                break;
            }
        }
    }
    if (any) {
        TlsSetValue(g_tls_srsp_slot, nullptr);
        st_jit_inval++;
    }
    // If there is no code in these lines any more, the instruction can do the next one itself.
    if (CodePage& cp = code_page(at); n == 1 && cp.minus_number == 0 - (at >> 12)) for (u64 line = at & ~63ull; line < at + w.size; line += 64) {
        bool used = false;
        if (auto list = g_page_blocks.now.find(runs_at & ~0xFFFull); list != g_page_blocks.now.end())
            for (BlockAt b : list->second) { i64 s = b.from, l = (i64)(line & 0xFFF); used |= s < l + 64 && s + b.len > l; }
        if (!used && (line >> 6 & 63) != 63) InterlockedAnd64(&cp.lines, ~(LONG64)(1ull << (line >> 6 & 63)));
    }
    const u8* from = w.what == CodeWriter::GPR ? (const u8*)&c->gpr[w.reg] : (const u8*)&w.imm;
    u8 vec[32];
    if (w.what == CodeWriter::VEC) { // as xsave has put them
        memcpy(vec, (const u8*)c->xsave_ptr + 160 + 16 * w.reg, 16);
        memcpy(vec + 16, (const u8*)c->xsave_ptr + 576 + 16 * w.reg, 16);
        from = vec;
    }
    switch (w.size) { // at once: another thread may run it
    case 1: *(volatile u8*)to = *from; break;
    case 2: *(volatile u16*)to = *(const u16*)from; break;
    case 4: *(volatile u32*)to = *(const u32*)from; break;
    case 8: *(volatile u64*)to = *(const u64*)from; break;
    default: memcpy(to, from, w.size);
    }
    return true;
}

// The memory in [addr, end) is about to change: forgets what was translated from it.
static void forget_region(u64 mib) { // its blocks were made for flags that nobody wants, see wants_flags
    std::vector<u64> pages;
    AcquireSRWLockShared(&g_xlate_lock);
    for (u64 p = mib << 20; p < (mib + 1) << 20; p += 4096) if (g_page_blocks.count(p)) pages.push_back(p);
    ReleaseSRWLockShared(&g_xlate_lock);
    for (u64 p : pages) invalidate_code_page(p);
    AcquireSRWLockExclusive(&g_xlate_lock);
    for (auto it = g_parked.begin(); it != g_parked.end();) if (it->first >> 20 == mib) it = g_parked.erase(it); else ++it;
    ReleaseSRWLockExclusive(&g_xlate_lock);
}

static void drop_code_range(u64 addr, u64 end) {
    std::vector<u64> hit;
    auto each = [&](PageSet& set, auto f) {
        if ((end - addr) / 4096 > set.size()) set.each([&](u64 pg) { if (pg >= addr && pg < end) f(pg); });
        else for (u64 pg = addr; pg < end; pg += 4096) if (set.count(pg)) f(pg);
    };
    addr &= ~0xFFFull;
    AcquireSRWLockExclusive(&g_xlate_lock);
    each(g_checked_ro_pages, [&](u64 pg) { hit.push_back(pg); });
    for (u64 pg : hit) g_checked_ro_pages.erase(pg);
    hit.erase(std::remove_if(hit.begin(), hit.end(), [](u64 pg) { return !g_page_blocks.count(pg); }), hit.end());
    each(g_translated_pages, [&](u64 pg) { hit.push_back(pg); });
    ReleaseSRWLockExclusive(&g_xlate_lock);
    for (u64 pg : hit) invalidate_code_page(pg);
}

// ---- VFS & Rootfs ----
static std::string g_rootfs;
static u64 g_args = 0, g_args_end = 0; // the program's arguments, on its stack
static u64 g_env_end = 0; // the environment begins where the arguments end
static std::string g_auxv;
static void publish_args();
static std::string g_cwd = "/";
// Guest path of each symlink and its target. Threads resolve paths while others change links.
struct LinkMap {
    typedef std::pair<std::string, std::string> Link;
    std::shared_mutex mu;
    std::unordered_map<std::string, std::string> map;
    bool get(const std::string& path, std::string* target) {
        std::shared_lock<std::shared_mutex> lk(mu);
        auto it = map.find(path);
        if (it == map.end()) return false;
        if (target) *target = it->second;
        return true;
    }
    bool has(const std::string& path) { return get(path, nullptr); }
    void set(const std::string& path, const std::string& target) { std::unique_lock<std::shared_mutex> lk(mu); map[path] = target; }
    void erase(const std::string& path) { std::unique_lock<std::shared_mutex> lk(mu); map.erase(path); }
    std::vector<Link> below(const std::string& prefix) { // sorted
        std::vector<Link> v;
        {
            std::shared_lock<std::shared_mutex> lk(mu);
            for (auto& kv : map) if (kv.first.compare(0, prefix.size(), prefix) == 0) v.push_back(kv);
        }
        std::sort(v.begin(), v.end());
        return v;
    }
};
static LinkMap g_symlinks;
static std::mutex g_links_sync; // guards g_links_read: bringing the table up to date, or changing it
static u64 g_links_read = 0;    // how much of the symlink file g_symlinks reflects

// The file is a log: "path<TAB>target" makes a link, "path<TAB>" removes one. Returns the
// number of lines.
static size_t apply_symlink_lines(const std::string& text) {
    size_t lines = 0;
    for (size_t i = 0, e; i < text.size(); i = e + 1, lines++) {
        e = std::min(text.find('\n', i), text.size());
        size_t tab = text.find('\t', i), v_end = e > i && text[e - 1] == '\r' ? e - 1 : e;
        if (tab >= e) continue;
        if (v_end <= tab + 1) g_symlinks.erase(text.substr(i, tab - i));
        else g_symlinks.set(text.substr(i, tab - i), text.substr(tab + 1, v_end - tab - 1));
    }
    return lines;
}

// Reads on from where the last call stopped, up to `end`.
static size_t load_symlinks_tsv(const std::string& rootfs, u64 end = ~0ull) {
    HANDLE h = CreateFileA((rootfs + "\\.wkernel-symlinks.tsv").c_str(), GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE,
                           nullptr, OPEN_EXISTING, 0, nullptr);
    if (h == INVALID_HANDLE_VALUE) return 0;
    LARGE_INTEGER sz{}, at;
    GetFileSizeEx(h, &sz);
    end = std::min(end, (u64)sz.QuadPart);
    std::string text(end > g_links_read ? (size_t)(end - g_links_read) : 0, '\0');
    DWORD n = 0;
    at.QuadPart = (LONGLONG)g_links_read;
    SetFilePointerEx(h, at, nullptr, FILE_BEGIN);
    ReadFile(h, text.data(), (DWORD)text.size(), &n, nullptr);
    CloseHandle(h);
    text.resize(n);
    g_links_read += n;
    return apply_symlink_lines(text);
}

// Appends the components of `p` to the normalized absolute path `out` ("" is the root).
static void append_path(std::string& out, const std::string& p) {
    for (size_t i = 0; i < p.size();) {
        size_t j = p.find('/', i);
        if (j == std::string::npos) j = p.size();
        size_t n = j - i;
        if (n == 2 && p[i] == '.' && p[i + 1] == '.') out.resize(out.empty() ? 0 : out.rfind('/'));
        else if (n && !(n == 1 && p[i] == '.')) { out += '/'; out.append(p, i, n); }
        i = j + 1;
    }
}

static std::string normalize_guest_path(const std::string& raw) {
    std::string out;
    if (raw.empty() || raw[0] != '/') append_path(out, g_cwd);
    append_path(out, raw);
    return out.empty() ? "/" : out;
}

// Component by component, because ".." after a symlink means the parent of its target.
static std::string resolve_guest_path(const std::string& raw, bool follow_last = true) {
    std::string out;                     // resolved so far, "" is the root
    std::string rest = raw;              // still to do
    if (raw.empty() || raw[0] != '/') out = g_cwd == "/" ? "" : g_cwd;
    int links = 0;
    for (size_t i = 0; i < rest.size();) {
        size_t j = std::min(rest.find('/', i), rest.size());
        size_t n = j - i;
        if (!n || (n == 1 && rest[i] == '.')) { i = j + 1; continue; }
        if (n == 2 && rest[i] == '.' && rest[i + 1] == '.') {
            if (!out.empty()) out.resize(out.rfind('/'));
            i = j + 1;
            continue;
        }
        size_t base = out.size();
        out += '/';
        out.append(rest, i, n);
        i = j + 1;
        bool last = rest.find_first_not_of('/', j) == std::string::npos;
        if (last && !follow_last && j == rest.size()) break;
        std::string next;
        if (!g_symlinks.get(out, &next)) continue;
        if (++links > 40) break; // ELOOP: the caller finds a symlink where a file should be
        if (j < rest.size()) next += rest.substr(j);
        out.resize(!next.empty() && next[0] == '/' ? 0 : base);
        rest.swap(next);
        i = 0;
    }
    return out.empty() ? "/" : out;
}

// NTFS has no : * ? and a few more in names; like Cygwin, keep such a character c as U+F000 + c
// (paths are UTF-8, see dbt.manifest).
static bool special_in_ntfs(u8 ch) { return ch < 0x20 || strchr(":*?\"<>|\\", ch); }

static std::string guest_to_host(const std::string& guest_abs) {
    if (g_rootfs.empty()) return guest_abs;
    std::string h = g_rootfs;
    for (char ch : guest_abs) {
        if (ch == '/') h += '\\';
        else if (special_in_ntfs((u8)ch)) { h += '\xEF'; h += (char)(0x80 | (u8)ch >> 6); h += (char)(0x80 | (ch & 0x3F)); }
        else h += ch;
    }
    return h;
}

static std::string host_name_to_guest(std::string n) {
    for (size_t i = 0; (i = n.find('\xEF', i)) != std::string::npos && i + 2 < n.size(); i++) {
        u8 a = (u8)n[i + 1], ch = (u8)((a & 1) << 6 | (n[i + 2] & 0x3F));
        if ((a == 0x80 || a == 0x81) && ch && special_in_ntfs(ch)) n.replace(i, 3, 1, (char)ch);
    }
    return n;
}

// ---- FD table ----
struct NetSock;
struct EpollSet;
// Threads that poll a descriptor of this process: whoever changes it sets their events.
struct Waiters {
    std::vector<HANDLE> list; // under the mutex of what is waited for
    void add(HANDLE h) { list.push_back(h); }
    void remove(HANDLE h) { auto it = std::find(list.begin(), list.end(), h); if (it != list.end()) list.erase(it); }
    void wake() { for (HANDLE h : list) SetEvent(h); }
};
struct EventFd { std::mutex mu; u64 count = 0; bool semaphore = false, moved = false; Waiters waiters; }; // moved: see linux_event.inc
struct BinderFile;
struct DrmFile;
struct EdgeGen { std::atomic<u32> in{0}, out{0}; }; // see EpollSet
struct TimerFd { std::mutex mu; i64 at = 0, every = 0; bool realtime = false; Waiters waiters; }; // now_us() of the next expiry, 0 = off
struct FdObj {
    HANDLE h = INVALID_HANDLE_VALUE;
    HANDLE section = INVALID_HANDLE_VALUE; // for memfd_create (pagefile-backed Section)
    u64 memfd_size = 0;
    u64 memfd_pos = 0;
    std::string guest_path;
    bool is_dir = false;
    bool is_std = false;
    bool outside = false; // came with the session, also in copies: not one of our pipes
    bool is_devnull = false;
    bool is_memfd = false;
    bool is_vfile = false;
    bool is_logd = false;
    HANDLE hw = INVALID_HANDLE_VALUE;      // where writes go when not to `h` (/dev/tty)
    bool is_tty = false, is_pipe = false, is_zero = false, is_random = false;
    bool append = false, nonblock = false;
    u32 acc = 0;                           // O_ACCMODE bits
    std::shared_ptr<NetSock> net;
    std::shared_ptr<EpollSet> ep;
    std::shared_ptr<EdgeGen> edge;         // once an epoll set watches it with EPOLLET
    std::shared_ptr<EventFd> ev;
    std::shared_ptr<BinderFile> binder;
    std::shared_ptr<TimerFd> timer;
    std::shared_ptr<std::atomic<u64>> signals; // of a signalfd: which, see take_queued
    std::shared_ptr<struct Inotify> notify; // see linux_notify.inc
    std::shared_ptr<DrmFile> drm;
    std::shared_ptr<struct InputFile> input;
    u8 bpf = 0, bpf_lock = 0;              // see linux_bpf.inc
    bool fence = false;                    // a signalled sync file; `id` is the time
    u64 id = 0;                            // of a memfd or graphics buffer, the same in all processes
    int desc = 0;                          // slot of the open file description, see flock
    int pidfd = 0;                         // the process that it stands for
    bool is_mem = false;                   // /proc/self/mem, or pagemap
    std::shared_ptr<struct SoundFile> snd; // see linux_sound.inc
    std::shared_ptr<struct LinkFile> link; // see linux_link.inc
    bool is_fuse = false;                  // `id` tells which, see linux_fuse.inc
    std::string vdata;
    size_t vpos = 0;
    bool cloexec = false;
    std::vector<std::string> dir_entries;
    size_t dir_pos = 0;
};
static std::mutex g_fd_mu;
static std::unordered_map<int, FdObj> g_fds;
static int g_next_fd = 3;

static void init_std_fds() {
    static const DWORD ids[] = {STD_INPUT_HANDLE, STD_OUTPUT_HANDLE, STD_ERROR_HANDLE};
    static const char* names[] = {"/dev/stdin", "/dev/stdout", "/dev/stderr"};
    for (int i = 0; i < 3; i++) {
        FdObj f;
        f.h = GetStdHandle(ids[i]);
        f.guest_path = names[i];
        f.is_std = f.outside = true;
        f.acc = i ? 1 : 0;
        DWORD mode;
        if (!f.h || f.h == INVALID_HANDLE_VALUE) { f.h = INVALID_HANDLE_VALUE; f.is_devnull = true; }
        else if (GetConsoleMode(f.h, &mode)) { f.is_tty = true; f.h = INVALID_HANDLE_VALUE; } // see use_console
        else if (GetFileType(f.h) == FILE_TYPE_PIPE) f.is_pipe = true;
        else if (GetFileType(f.h) == FILE_TYPE_CHAR) f.is_devnull = true; // NUL
        g_fds[i] = f;
    }
}

static int alloc_fd_locked(FdObj obj, int min_fd = 0) {
    int fd = std::max(min_fd, 0);
    while (g_fds.count(fd)) fd++;
    g_fds[fd] = std::move(obj);
    return fd;
}

// ---- Virtual memory allocator ----
static std::mutex g_vm_mu;
static u64 g_mmap_cursor = MMAP_MIN_ADDR;
static u64 g_mmap32_cursor = 0x10000000ull; // for MAP_32BIT (< 2 GiB, e.g. Berberis exec_region)
static u64 g_brk_base = 0;
static u64 g_brk_cur = 0;

// Simple VMA list for /proc/self/maps (needed by bionic stack detection & ART)
// and what madvise needs to know. Sorted, without overlaps.
enum : u8 { VMA_FILE, VMA_ANON, VMA_SHARED }; // private file or other, private anonymous, MAP_SHARED
#include "vdso.h"
struct SimpleVma { u64 start, end, prot; std::string label; u8 kind = VMA_FILE; u64 off = 0, ino = 0; }; // off, ino: of a file
static std::vector<SimpleVma> g_simple_vmas;

// Makes `addr` a border between entries and returns the first entry above it. g_vm_mu held.
static size_t split_vma(u64 addr) {
    auto it = std::upper_bound(g_simple_vmas.begin(), g_simple_vmas.end(), addr,
                               [](u64 a, const SimpleVma& v) { return a < v.end; });
    if (it != g_simple_vmas.end() && it->start < addr) {
        SimpleVma low = *it;
        if (it->ino) it->off += addr - it->start;
        low.end = it->start = addr;
        it = g_simple_vmas.insert(it, std::move(low)) + 1;
    }
    return (size_t)(it - g_simple_vmas.begin());
}

static size_t erase_vma_locked(u64 start, u64 end) {
    size_t i = split_vma(start), j = split_vma(end);
    g_simple_vmas.erase(g_simple_vmas.begin() + i, g_simple_vmas.begin() + j);
    return i;
}

static void erase_vma(u64 start, u64 end) {
    std::lock_guard<std::mutex> lk(g_vm_mu);
    erase_vma_locked(start, end);
}

static void record_vma(u64 start, u64 end, u64 prot, const std::string& label, u8 kind = VMA_FILE, u64 off = 0, u64 ino = 0) {
    std::lock_guard<std::mutex> lk(g_vm_mu);
    size_t i = erase_vma_locked(start, end);
    auto& v = g_simple_vmas;
    if (kind == VMA_ANON && i > 0 && v[i - 1].end == start && v[i - 1].kind == VMA_ANON && v[i - 1].prot == prot && v[i - 1].label == label) { v[i - 1].end = end; return; } // one, as Linux has it
    v.insert(v.begin() + i, SimpleVma{start, end, prot, label, kind, off, ino});
}

static bool find_vma(u64 addr, SimpleVma* out) {
    std::lock_guard<std::mutex> lk(g_vm_mu);
    auto it = std::upper_bound(g_simple_vmas.begin(), g_simple_vmas.end(), addr, [](u64 a, const SimpleVma& v) { return a < v.end; });
    if (it == g_simple_vmas.end() || addr < it->start) return false;
    *out = *it;
    return true;
}

// mprotect: the entries stay what they are, and equal neighbours become one again.
static void protect_vma(u64 start, u64 end, u64 prot) {
    std::lock_guard<std::mutex> lk(g_vm_mu);
    auto& v = g_simple_vmas;
    size_t i = split_vma(start), j = split_vma(end);
    if (i == j) { v.insert(v.begin() + i, SimpleVma{start, end, prot, ""}); return; }
    for (size_t k = i; k < j; k++) v[k].prot = prot;
    for (size_t k = std::min(j, v.size() - 1); k > 0 && k >= i; k--) {
        SimpleVma &a = v[k - 1], &b = v[k];
        if (a.end != b.start || a.prot != b.prot || a.kind != b.kind || a.label != b.label || a.ino != b.ino || (a.ino && a.off + (a.end - a.start) != b.off)) continue;
        a.end = b.end;
        v.erase(v.begin() + k);
    }
}
// Lazy demand-paged anonymous reservations (e.g. Berberis 48 GiB MAP_NORESERVE table, ART heap).
// In a process without a pager only for sizes that cannot be committed up front: a page fault in
// guest code makes Windows write its exception record right below rsp, over the 128-byte red zone
// where leaf functions of the System V ABI keep data (liblzma's match finder broke this way). With
// one (see linux_pager.inc) for everything that is not small.
static const u64 LAZY_MIN = 256ull << 20;
static const u64 LAZY_CHUNK = 1ull << 20; // committed per fault, to have few of them
static u64 lazy_min() {
    static const u64 some = [] { const char* e = getenv("X86DBT_LAZY"); return (e ? strtoull(e, nullptr, 10) : 32) << 10; }();
    return g_paged ? some : LAZY_MIN;
}
struct LazyRegion { u64 start, end, prot; };
static std::vector<LazyRegion> g_lazy_regions; // by address; none next to each other with the same rights
struct LazyExport { volatile u32 seq, n; const LazyRegion* list; }; // for the pager; an odd number: being changed
static LazyExport g_lazy_export;

struct LazyChange { // g_vm_mu held
    LazyChange() { g_lazy_export.seq++; MemoryBarrier(); }
    ~LazyChange() { g_lazy_export.n = (u32)g_lazy_regions.size(); g_lazy_export.list = g_lazy_regions.data(); MemoryBarrier(); g_lazy_export.seq++; }
};
static void remove_lazy_locked(u64 start, u64 end) {
    auto& v = g_lazy_regions;
    auto i = std::upper_bound(v.begin(), v.end(), start, [](u64 a, const LazyRegion& r) { return a < r.end; });
    if (i == v.end() || i->start >= end) return;
    LazyRegion first = *i;
    auto j = i;
    LazyRegion last = *i;
    while (j != v.end() && j->start < end) last = *j++;
    i = v.erase(i, j);
    if (last.end > end) i = v.insert(i, {end, last.end, last.prot});
    if (first.start < start) v.insert(i, {first.start, start, first.prot});
}
static void add_lazy_region(u64 start, u64 end, u64 prot) {
    std::lock_guard<std::mutex> lk(g_vm_mu);
    LazyChange change;
    remove_lazy_locked(start, end);
    auto& v = g_lazy_regions;
    auto i = std::upper_bound(v.begin(), v.end(), start, [](u64 a, const LazyRegion& r) { return a < r.end; });
    if (i != v.end() && i->start == end && i->prot == prot) { end = i->end; i = v.erase(i); }
    if (i != v.begin() && (i - 1)->end == start && (i - 1)->prot == prot) { (i - 1)->end = end; return; }
    v.insert(i, {start, end, prot});
}
static void remove_lazy_range(u64 start, u64 end) {
    std::lock_guard<std::mutex> lk(g_vm_mu);
    LazyChange change;
    remove_lazy_locked(start, end);
}

static bool lookup_lazy_prot(u64 addr, u64* out_prot, u64* start, u64* end) {
    std::lock_guard<std::mutex> lk(g_vm_mu);
    for (const auto& r : g_lazy_regions) {
        if (addr >= r.start && addr < r.end) { *out_prot = r.prot; *start = r.start; *end = r.end; return true; }
    }
    return false;
}

static bool lazy_has(u64 addr, u64 prot) { u64 p, s, e; return lookup_lazy_prot(addr, &p, &s, &e) && (p & prot) == prot; }

static DWORD win_prot(u64 prot) {
    if (prot & 4) return (prot & 2) ? PAGE_EXECUTE_READWRITE : PAGE_EXECUTE_READ;
    if (prot & 2) return PAGE_READWRITE;
    if (prot & 1) return PAGE_READONLY;
    return PAGE_NOACCESS;
}

// Views that copy on write do not take the plain writable protections.
static bool protect_pages(u64 addr, u64 len, u64 prot) {
    DWORD old;
    if (VirtualProtect((void*)addr, len, win_prot(prot), &old)) return true;
    if ((prot & 2) && VirtualProtect((void*)addr, len, (prot & 4) ? PAGE_EXECUTE_WRITECOPY : PAGE_WRITECOPY, &old)) return true;
    // Nor do views of files take the right to execute, which only the guest's translation needs.
    return (prot & 4) && VirtualProtect((void*)addr, len, (prot & 2) ? PAGE_WRITECOPY : PAGE_READONLY, &old);
}

static bool shared_until_written(u64 addr);
static bool has_reserved(u64 addr, u64 end) { // or free: something that is not committed
    for (MEMORY_BASIC_INFORMATION mi; addr < end; addr = (u64)mi.BaseAddress + mi.RegionSize) if (!VirtualQuery((void*)addr, &mi, sizeof mi) || mi.State != MEM_COMMIT) return true;
    return false;
}

static bool vm_commit(u64 addr, u64 len, u64 prot) {
    u64 end = addr + len;
    while (addr < end) {
        MEMORY_BASIC_INFORMATION mi;
        if (!VirtualQuery((void*)addr, &mi, sizeof mi)) return false;
        u64 rend = (u64)mi.BaseAddress + mi.RegionSize;
        u64 n = (rend < end ? rend : end) - addr;
        if (mi.State == MEM_FREE) {
            u64 base = addr & ~0xFFFFull;
            u64 sz = ((addr + n + 0xFFFF) & ~0xFFFFull) - base;
            if (!VirtualAlloc((void*)base, sz, MEM_RESERVE, PAGE_NOACCESS)) return false;
            continue;
        }
        if (mi.State == MEM_RESERVE) {
            // Without access it can stay reserved: ART does this to its whole heap for a moment.
            if (prot && !VirtualAlloc((void*)addr, n, MEM_COMMIT, win_prot(prot))) return false;
        } else if (g_paged && mi.Type == MEM_MAPPED && (prot & 2) && shared_until_written(addr)) { // see share_memory
            DWORD old;
            VirtualProtect((void*)addr, n, (prot & 4) ? PAGE_EXECUTE_READ : PAGE_READONLY, &old);
            add_lazy_region(addr, addr + n, prot);
        } else {
            protect_pages(addr, n, prot);
        }
        addr += n;
    }
    return true;
}

// Windows gives every mapping 64 KB of addresses. Berberis makes thousands of 4 KB, which Linux would put next to each
// other: then they are one line of /proc/self/maps, which programs read again and again.
static u64 vm_alloc_range(u64 len, u64 prot, bool lazy, u64 hint, bool map32);
// No room below 2 GiB, until then or until some is given back: looking takes 10 ms, and Berberis asks for every piece of code it makes.
static std::atomic<u64> g_low_full_until{0};
static u64 g_small_at = 0, g_small_end = 0; // what is left of the current megabyte; under g_small_mu
static std::mutex g_small_mu;
static u64 small_mapping(u64 len, u64 prot) {
    std::lock_guard<std::mutex> lk(g_small_mu);
    u64 &at = g_small_at, &end = g_small_end;
    if (at + len > end) {
        at = vm_alloc_range(1 << 20, 0, false, 0, false);
        end = at ? at + (1 << 20) : 0;
        if (!at) return 0;
    }
    if (!VirtualAlloc((void*)at, len, MEM_COMMIT, win_prot(prot))) { at = end = 0; return 0; }
    at += len;
    return at - len;
}

static void vm_decommit(u64 addr, u64 len) {
    drop_code_range(addr, addr + len);
    u64 end = addr + len;
    while (addr < end) {
        MEMORY_BASIC_INFORMATION mi;
        if (!VirtualQuery((void*)addr, &mi, sizeof mi)) return;
        u64 rend = (u64)mi.BaseAddress + mi.RegionSize;
        u64 n = (rend < end ? rend : end) - addr;
        if (mi.State == MEM_COMMIT) VirtualFree((void*)addr, n, MEM_DECOMMIT);
        addr += n;
    }
}

// munmap gives the memory back to Windows, but not the addresses. There are plenty, except below 2 GiB: there they are
// noted, and when it is full, those go back that nobody has taken again. g_vm_mu held for all of these.
static std::vector<std::pair<u64, u64>> g_low_unmapped;
static void low_unmapped(u64 start, u64 end) {
    if (start >= LOW_END) return;
    std::lock_guard<std::mutex> lk(g_vm_mu);
    auto& v = g_low_unmapped;
    v.push_back({start, end});
    if (v.size() % 1024 == 0) {
        std::sort(v.begin(), v.end());
        size_t n = 0;
        for (auto& r : v) if (n && r.first <= v[n - 1].second) v[n - 1].second = std::max(v[n - 1].second, r.second); else v[n++] = r;
        v.resize(n);
    }
    g_low_full_until = 0;
}
static void low_taken(u64 start, u64 end) { // by MAP_FIXED, which writes its line in the table of mappings only when it is done
    if (start >= LOW_END) return;
    std::lock_guard<std::mutex> lk(g_vm_mu);
    g_low_unmapped.erase(std::remove_if(g_low_unmapped.begin(), g_low_unmapped.end(), [&](auto& r) { return r.first < end && start < r.second; }), g_low_unmapped.end());
}
static bool low_give_back() {
    bool any = false;
    for (auto& r : g_low_unmapped) for (u64 a = r.first; a < r.second;) {
        MEMORY_BASIC_INFORMATION mi;
        if (!VirtualQuery((void*)a, &mi, sizeof mi)) break;
        u64 next = (u64)mi.BaseAddress + mi.RegionSize, base = (u64)mi.AllocationBase;
        if (mi.State == MEM_RESERVE && mi.Type == MEM_PRIVATE) { // all of what was reserved together
            bool empty = true;
            for (next = base; VirtualQuery((void*)next, &mi, sizeof mi) && mi.State != MEM_FREE && (u64)mi.AllocationBase == base; next = (u64)mi.BaseAddress + mi.RegionSize) empty &= mi.State == MEM_RESERVE;
            auto& v = g_simple_vmas;
            auto it = std::upper_bound(v.begin(), v.end(), base, [](u64 x, const SimpleVma& m) { return x < m.end; });
            if (empty && (it == v.end() || it->start >= next)) any |= VirtualFree((void*)base, 0, MEM_RELEASE) != 0;
        }
        a = std::max(next, a + 4096);
    }
    g_low_unmapped.clear();
    return any;
}

static u64 vm_alloc_range(u64 len, u64 prot, bool lazy = false, u64 hint = 0, bool map32 = false) {
    std::lock_guard<std::mutex> lk(g_vm_mu);
    u64 sz = (len + 0xFFFF) & ~0xFFFFull;
    if (map32 || (hint >= 0x10000 && hint < 0x100000000ull)) { // ART looks for room below 4 GiB, from any place on, page by page if it gets other addresses
        u64 h = hint ? ((hint + 0xFFFF) & ~0xFFFFull) : 0;
        if (h >= 0x10000 && h + sz <= 0xF0000000ull) {
            void* p = VirtualAlloc((void*)h, sz, MEM_RESERVE, PAGE_NOACCESS);
            if (p) {
                if (prot && !lazy) {
                    if (!VirtualAlloc(p, (len + 0xFFF) & ~0xFFFull, MEM_COMMIT, win_prot(prot))) {
                        fprintf(stderr, "[dbt] no memory for %llx bytes (%lu)\n", (unsigned long long)len, GetLastError());
                        VirtualFree(p, 0, MEM_RELEASE);
                        return 0;
                    }
                }
                return (u64)p;
            }
        }
        u64 lim = map32 ? 0x7E000000ull : 0xF0000000ull;
        static u64 full_size = 0;
        if (map32 && sz >= full_size && GetTickCount64() < g_low_full_until.load()) return 0;
        for (int pass = 0; pass < 3; pass++) { // from the last place on, then from the start, then with what was given back
            if (pass == 2 && !low_give_back()) break;
            for (u64 cand = pass ? 0x10000000ull : g_mmap32_cursor; cand + sz <= lim;) {
                MEMORY_BASIC_INFORMATION mi;
                if (!VirtualQuery((void*)cand, &mi, sizeof mi)) break;
                u64 end = (u64)mi.BaseAddress + mi.RegionSize;
                void* p = mi.State == MEM_FREE && end >= cand + sz ? VirtualAlloc((void*)cand, sz, MEM_RESERVE, PAGE_NOACCESS) : nullptr;
                if (!p) { cand = std::max((end + 0xFFFF) & ~0xFFFFull, cand + 0x10000); continue; }
                g_mmap32_cursor = cand + sz;
                if (prot && !lazy && !VirtualAlloc(p, (len + 0xFFF) & ~0xFFFull, MEM_COMMIT, win_prot(prot))) {
                    VirtualFree(p, 0, MEM_RELEASE);
                    return 0;
                }
                return (u64)p;
            }
        }
        if (map32) { full_size = sz; g_low_full_until = GetTickCount64() + 1000; return 0; }
    }
    // Honor in-pool hints when available.
    if (hint && (hint & 0xFFFF) == 0 && hint >= MMAP_MIN_ADDR && hint + sz <= MMAP_MAX_ADDR) {
        void* p = VirtualAlloc((void*)hint, sz, MEM_RESERVE, PAGE_NOACCESS);
        if (p) {
            if (prot && !lazy) {
                if (!VirtualAlloc(p, (len + 0xFFF) & ~0xFFFull, MEM_COMMIT, win_prot(prot))) {
                    VirtualFree(p, 0, MEM_RELEASE);
                    return 0;
                }
            }
            return (u64)p;
        }
    }
    auto hole = [] { // libraries before and behind a big reservation have to find a slab in reach
        std::lock_guard<std::mutex> hk(g_hole_mu);
        for (int i = 0; i < 2 && g_slab_holes.size() < 64; i++, g_mmap_cursor += SLAB_SIZE)
            if (VirtualAlloc((void*)g_mmap_cursor, SLAB_SIZE, MEM_RESERVE, PAGE_NOACCESS)) g_slab_holes.push_back(g_mmap_cursor);
    };
    bool big = sz >= (256ull << 20);
    if (big) hole();
    for (int pass = 0; pass < 2; pass++) {
        while (g_mmap_cursor + sz <= MMAP_MAX_ADDR) {
            u64 cand = g_mmap_cursor;
            g_mmap_cursor += sz;
            void* p = VirtualAlloc((void*)cand, sz, MEM_RESERVE, PAGE_NOACCESS);
            if (p) {
                if (prot && !lazy) {
                    if (!VirtualAlloc(p, (len + 0xFFF) & ~0xFFFull, MEM_COMMIT, win_prot(prot))) {
                        fprintf(stderr, "[dbt] no memory for %llx bytes (%lu)\n", (unsigned long long)len, GetLastError());
                        VirtualFree(p, 0, MEM_RELEASE);
                        return 0;
                    }
                }
                if (big) hole();
                return (u64)p;
            }
        }
        g_mmap_cursor = MMAP_MIN_ADDR;
    }
    fprintf(stderr, "[dbt] no room for %llx bytes (%lu)\n", (unsigned long long)len, GetLastError());
    return 0;
}

#include "linux_mem.inc"

// ---- Signals (Linux x86_64 rt_sigframe / ucontext_t) ----
struct GuestSigAction {
    u64 handler = 0;  // SIG_DFL=0, SIG_IGN=1
    u64 flags = 0;
    u64 restorer = 0;
    u64 mask = 0;
};
static std::mutex g_sig_mu;
static GuestSigAction g_sigactions[65];

static const u64 SA_ONSTACK  = 0x08000000;
static const u64 SA_RESTORER = 0x04000000;
static const u64 SA_NODEFER  = 0x40000000;

struct LinuxSigInfo {
    i32 si_signo;
    i32 si_errno;
    i32 si_code;
    i32 pad0;
    u64 si_addr;
    u8  pad[128 - 24];
};

struct LinuxStackT {
    u64 ss_sp;
    i32 ss_flags;
    i32 pad;
    u64 ss_size;
};

struct LinuxMContext {
    u64 gregs[23]; // R8..R15, RDI, RSI, RBP, RBX, RDX, RAX, RCX, RSP, RIP, EFL, CSGSFS, ERR, TRAPNO, OLDMASK, CR2
    u64 fpstate;
    u64 reserved1[8];
};

struct LinuxUContext {
    u64 uc_flags;
    u64 uc_link;
    LinuxStackT uc_stack;
    LinuxMContext uc_mcontext;
    u64 uc_sigmask;
};

struct LinuxRtSigFrame {
    u64 pretcode;
    LinuxUContext uc;
    LinuxSigInfo info;
};

static u64 g_xsave_size = 0;

// `sender`: process that sent the signal, negative if to this thread, 0 for a fault.
static void sender_info(i32* si, int sig, int sender);
static u64 deliver_signal_frame(Ctx* c, int sig, u64 fault_addr, u64 fault_rip, u64 fault_err, int sender) {
    GuestSigAction sa;
    {
        std::lock_guard<std::mutex> lk(g_sig_mu);
        if (sig < 1 || sig > 64) die("invalid signal %d", sig);
        sa = g_sigactions[sig];
    }
    if (g_stats && sig == 11) {
        fprintf(stderr, "[dbt] deliver SIGSEGV tid=%llu rip=%llx addr=%llx handler=%llx gs=%llx bytes:",
                (unsigned long long)c->tid, (unsigned long long)fault_rip, (unsigned long long)fault_addr,
                (unsigned long long)sa.handler, (unsigned long long)c->gs_base);
        if (fault_rip >= 0x10000) {
            const u8* b = (const u8*)fault_rip;
            for (int i = 0; i < 12; i++) fprintf(stderr, " %02x", b[i]);
        }
        fprintf(stderr, "\n");
    }
    if (sa.handler == 0 || sa.handler == 1) {
        fprintf(stderr, "[dbt] unhandled signal %d at guest %llx addr %llx (rax=%llx rbx=%llx rcx=%llx rdx=%llx rbp=%llx rsp=%llx)\n",
                sig, (unsigned long long)fault_rip, (unsigned long long)fault_addr,
                (unsigned long long)c->gpr[0], (unsigned long long)c->gpr[3], (unsigned long long)c->gpr[1],
                (unsigned long long)c->gpr[2], (unsigned long long)c->gpr[5], (unsigned long long)c->gpr[4]);
        SimpleVma v;
        MEMORY_BASIC_INFORMATION mi{};
        VirtualQuery((void*)fault_addr, &mi, sizeof mi);
        bool known = sig == 11 && find_vma(fault_addr, &v);
        fprintf(stderr, "[dbt] memory there: %s, %llx to %llx, rights %llu, kind %d; Windows: state %lx, type %lx, protection %lx, lazy %d\n", known ? v.label.c_str() : "none", known ? (unsigned long long)v.start : 0,
                known ? (unsigned long long)v.end : 0, known ? (unsigned long long)v.prot : 0, known ? v.kind : -1, mi.State, mi.Type, mi.Protect, (int)lazy_has(fault_addr, 0));
        { // the views of the same memory
            std::unique_lock<std::mutex> lk(g_memfd_mu, std::try_to_lock);
            for (const auto& m : g_memfd_views) if (lk && fault_addr >= m.base && fault_addr < m.base + m.len)
                for (const auto& o : g_memfd_views) if (o.id == m.id) fprintf(stderr, "[dbt] view%s: %llx, %llx bytes from %llx, rights %llu\n", &o == &m ? " there" : "", (unsigned long long)o.base, (unsigned long long)o.len, (unsigned long long)o.off, (unsigned long long)o.prot);
            fprintf(stderr, "[dbt] page known as translated from: %d, as read-only: %d\n", (int)g_translated_pages.count(fault_addr & ~0xFFFull), (int)g_checked_ro_pages.count(fault_addr & ~0xFFFull));
        }
        if (fault_rip >= 0x10000) {
            const u8* b = (const u8*)fault_rip;
            fprintf(stderr, "[dbt] guest bytes:");
            for (int i = 0; i < 16; i++) fprintf(stderr, " %02x", b[i]);
            fprintf(stderr, "\n");
        }
        if (const char* e = getenv("X86DBT_HOLD")) { fprintf(stderr, "[dbt] process %lu of Windows waits %s s for somebody to look\n", GetCurrentProcessId(), e); Sleep(atoi(e) * 1000); }
        exit_proc(sig);
    }

    if (sa.flags & 0x80000000) { // SA_RESETHAND
        std::lock_guard<std::mutex> lk(g_sig_mu);
        g_sigactions[sig].handler = 0;
    }
    u64 sp = c->gpr[4];
    if ((sa.flags & SA_ONSTACK) && c->altstack_sp && !(c->altstack_flags & 2)) {
        sp = c->altstack_sp + c->altstack_size;
    } else {
        sp -= 128; // x86_64 red zone
    }
    // Handlers may use vector registers; rt_sigreturn puts these back.
    u64 fp = (sp - g_xsave_size) & ~63ull;
    memcpy((void*)fp, (const void*)c->xsave_ptr, g_xsave_size);
    sp = fp;
    // At handler entry, rsp % 16 must be 8 (pretcode at [rsp], uc at [rsp+8]).
    sp = (sp - sizeof(LinuxRtSigFrame)) & ~15ull;
    sp -= 8;

    auto* frame = reinterpret_cast<LinuxRtSigFrame*>(sp);
    memset(frame, 0, sizeof *frame);
    frame->pretcode = (sa.flags & SA_RESTORER) && sa.restorer ? sa.restorer : SIGRET_PAGE;

    // Fill ucontext_t gregs in Linux x86_64 order
    u64* g = frame->uc.uc_mcontext.gregs;
    g[0]  = c->gpr[8];   // R8
    g[1]  = c->gpr[9];   // R9
    g[2]  = c->gpr[10];  // R10
    g[3]  = c->gpr[11];  // R11
    g[4]  = c->gpr[12];  // R12
    g[5]  = c->gpr[13];  // R13
    g[6]  = c->gpr[14];  // R14
    g[7]  = c->gpr[15];  // R15
    g[8]  = c->gpr[7];   // RDI
    g[9]  = c->gpr[6];   // RSI
    g[10] = c->gpr[5];   // RBP
    g[11] = c->gpr[3];   // RBX
    g[12] = c->gpr[2];   // RDX
    g[13] = c->gpr[0];   // RAX
    g[14] = c->gpr[1];   // RCX
    g[15] = c->gpr[4];   // RSP
    g[16] = fault_rip;   // RIP
    g[17] = c->rflags;   // EFL
    g[19] = fault_err;   // ERR
    g[21] = c->sigmask;  // OLDMASK
    frame->uc.uc_mcontext.fpstate = fp;
    g[22] = fault_addr;  // CR2
    frame->uc.uc_sigmask = c->has_saved_mask ? c->saved_mask : c->sigmask;
    c->has_saved_mask = false;

    frame->info.si_signo = sig;
    frame->info.si_code = sender > 0 ? 0 : sender < 0 ? -6 : 1; // SI_USER, SI_TKILL, SEGV_MAPERR
    if (!sender && c->fault_code) frame->info.si_code = std::exchange(c->fault_code, 0);
    if (sender < 0 && c->trap_sig == sig) { frame->info.si_code = 1; c->trap_sig = 0; }
    if (int from = sig; sender < 0 && c->timer_sig.compare_exchange_strong(from, 0)) { frame->info.si_code = -2; memcpy((u8*)&frame->info + 24, &c->timer_value, 8); } // SI_TIMER
    frame->info.si_addr = sender ? (u64)abs(sender) : fault_addr; // si_pid and si_uid share its place
    if (sender > 0) sender_info((i32*)&frame->info, sig, sender);

    if (!(sa.flags & SA_NODEFER)) c->sigmask |= (1ull << (sig - 1));
    c->sigmask |= sa.mask;

    c->gpr[4] = sp;
    c->gpr[7] = (u64)sig;                    // rdi = sig
    c->gpr[6] = (u64)&frame->info;           // rsi = &siginfo
    c->gpr[2] = (u64)&frame->uc;             // rdx = &ucontext
    c->rflags &= ~0x400ull;                  // clear DF
    c->next_rip = sa.handler;
    return lookup_or_translate(sa.handler);
}

static u64 do_rt_sigreturn(Ctx* c) {
    // At rt_sigreturn syscall, rsp points to LinuxUContext (pretcode was popped by ret).
    auto* uc = reinterpret_cast<LinuxUContext*>(c->gpr[4]);
    const u64* g = uc->uc_mcontext.gregs;
    c->gpr[8]  = g[0];
    c->gpr[9]  = g[1];
    c->gpr[10] = g[2];
    c->gpr[11] = g[3];
    c->gpr[12] = g[4];
    c->gpr[13] = g[5];
    c->gpr[14] = g[6];
    c->gpr[15] = g[7];
    c->gpr[7]  = g[8];
    c->gpr[6]  = g[9];
    c->gpr[5]  = g[10];
    c->gpr[3]  = g[11];
    c->gpr[2]  = g[12];
    c->gpr[0]  = g[13];
    c->gpr[1]  = g[14];
    c->gpr[4]  = g[15];
    c->next_rip = g[16];
    c->rflags   = (g[17] & 0x3F7FD5ull) | 0x202ull;
    c->sigmask  = uc->uc_sigmask;
    if (u64 fp = uc->uc_mcontext.fpstate) memcpy((void*)c->xsave_ptr, (const void*)fp, g_xsave_size);
    return lookup_or_translate(c->next_rip);
}

// ---- Linux x86_64 stat struct (144 bytes) ----
struct LinuxStat64 {
    u64 st_dev;
    u64 st_ino;
    u64 st_nlink;
    u32 st_mode;
    u32 st_uid;
    u32 st_gid;
    u32 pad0;
    u64 st_rdev;
    i64 st_size;
    i64 st_blksize;
    i64 st_blocks;
    i64 st_atime;
    i64 st_atime_nsec;
    i64 st_mtime;
    i64 st_mtime_nsec;
    i64 st_ctime;
    i64 st_ctime_nsec;
    i64 unused[3];
};

static u64 fnv1a(const std::string& s) {
    u64 h = 14695981039346656037ull;
    for (u8 c : s) { h ^= c; h *= 1099511628211ull; }
    return h ? h : 1;
}

// FILE_STAT_LX_INFORMATION: stat() in one call, with the mode that WSL keeps in an extended
// attribute ($LXMOD), and the owner ($LXUID, $LXGID). Files without are 0755 and root's.
struct LxStat {
    i64 id, btime, atime, mtime, ctime, alloc, size;
    u32 attrs, tag, nlink, access, flags, uid, gid, mode, dev_major, dev_minor;
};
static const int FILE_STAT_LX = 70;

static thread_local bool t_no_mode; // the last file had none noted
static void lx_to_stat(const LxStat& x, LinuxStat64* st) {
    t_no_mode = !(x.flags & 4);
    bool is_dir = (x.attrs & FILE_ATTRIBUTE_DIRECTORY) != 0;
    st->st_dev = 1;
    st->st_ino = (u64)x.id;
    st->st_nlink = is_dir ? 2 : std::max<u32>(x.nlink, 1);
    st->st_mode = (is_dir ? 0040000 : x.attrs & FILE_ATTRIBUTE_SYSTEM ? 0010000 : 0100000) | ((x.flags & 4) ? x.mode & 07777 : 0755);
    st->st_uid = x.flags & 1 ? x.uid : 0;
    st->st_gid = x.flags & 2 ? x.gid : 0;
    st->st_size = is_dir ? 4096 : x.size;
    st->st_blksize = 4096;
    st->st_blocks = (st->st_size + 511) / 512;
    auto unix_time = [](i64 t, i64* sec, i64* nsec) {
        t -= 116444736000000000ll;
        *sec = t / 10000000;
        *nsec = t % 10000000 * 100;
    };
    unix_time(x.atime, &st->st_atime, &st->st_atime_nsec);
    unix_time(x.mtime, &st->st_mtime, &st->st_mtime_nsec);
    unix_time(x.ctime, &st->st_ctime, &st->st_ctime_nsec);
}

static bool stat_handle(HANDLE h, LinuxStat64* st) {
    typedef LONG(NTAPI* Fn)(HANDLE, void*, void*, ULONG, int);
    static auto query = (Fn)GetProcAddress(GetModuleHandleA("ntdll.dll"), "NtQueryInformationFile");
    void* iosb[2];
    LxStat x{};
    if (GetFileType(h) != FILE_TYPE_DISK || query(h, iosb, &x, sizeof x, FILE_STAT_LX) < 0) return false;
    lx_to_stat(x, st);
    if (st->st_mode & 0100000) st->st_nlink = x.nlink; // 0 once the last name is gone
    return true;
}

// 1 found, 0 not there, -1 cannot tell this way (not NTFS, or an old Windows).
static int stat_by_name(const std::string& hp, LinuxStat64* st) {
    struct UStr { USHORT len, max; wchar_t* s; } name;
    struct Attr { ULONG len; HANDLE root; UStr* name; ULONG flags; void *sd, *qos; } oa{sizeof oa, nullptr, &name, 0x40, nullptr, nullptr};
    typedef LONG(NTAPI* Fn)(Attr*, void*, void*, ULONG, int);
    static auto query = (Fn)GetProcAddress(GetModuleHandleA("ntdll.dll"), "NtQueryInformationByName");
    if (!query || hp.compare(0, 4, "\\\\?\\") != 0) return -1;
    std::vector<wchar_t> w(hp.size() + 1);
    int n = MultiByteToWideChar(CP_UTF8, 0, hp.c_str(), (int)hp.size(), w.data(), (int)w.size());
    if (n > 32000) return 0;
    w[1] = L'?'; // \\?\ is \??\ for the kernel
    name = {(USHORT)(n * 2), (USHORT)(n * 2), w.data()};
    void* iosb[2];
    LxStat x{};
    ULONG r = (ULONG)query(&oa, iosb, &x, sizeof x, FILE_STAT_LX);
    if (r == 0xC0000034 || r == 0xC000003A || r == 0xC0000033 || r == 0xC0000056) return 0; // no such name, path; bad name; being deleted
    if ((LONG)r < 0) return -1;
    lx_to_stat(x, st);
    return 1;
}

// Android's own files, as they are in its images: these come without modes and owners.
static bool is_android_file(const std::string& gp) {
    static const bool android = GetFileAttributesA(guest_to_host("/system/bin").c_str()) != INVALID_FILE_ATTRIBUTES;
    if (android) for (const char* d : {"/system/", "/system_ext/", "/product/", "/vendor/", "/apex/"}) if (gp.compare(0, strlen(d), d) == 0) return true;
    return false;
}
static void system_mode(const std::string& gp, LinuxStat64* st) {
    if ((st->st_mode & 0170000) != 0100000) return;
    bool program = gp.find("/bin/") != std::string::npos || gp.find("/xbin/") != std::string::npos;
    st->st_mode = 0100000 | (program ? 0755 : 0644);
    if (program && gp.compare(0, 6, "/apex/")) st->st_gid = 2000;
}

static bool fill_stat(const std::string& guest_path, bool follow_last, LinuxStat64* st) {
    memset(st, 0, sizeof *st);
    std::string gp = resolve_guest_path(guest_path, follow_last);
    if (!follow_last && gp == "/data/user/0") gp = resolve_guest_path(gp, true); // a mount on Android, see android-init.c
    if (std::string target; !follow_last && g_symlinks.get(gp, &target)) {
        st->st_dev = 1;
        st->st_ino = fnv1a(gp);
        st->st_nlink = 1;
        st->st_mode = 0120777; // S_IFLNK
        st->st_size = (i64)target.size();
        st->st_blksize = 4096;
        return true;
    }
    if (gp == "/dev/null") {
        st->st_dev = 5; st->st_ino = 4; st->st_nlink = 1; st->st_mode = 0020666; st->st_rdev = 0x103; st->st_blksize = 4096;
        return true;
    }
    std::string hp = guest_to_host(gp);
    if (int found = stat_by_name(hp, st); found >= 0) {
        if (found == 1 && t_no_mode && is_android_file(gp)) system_mode(gp, st);
        return found == 1;
    }
    WIN32_FILE_ATTRIBUTE_DATA fad;
    if (!GetFileAttributesExA(hp.c_str(), GetFileExInfoStandard, &fad)) return false;
    bool is_dir = (fad.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) != 0;
    st->st_dev = 1;
    st->st_ino = fnv1a(gp);
    st->st_nlink = is_dir ? 2 : 1;
    st->st_mode = is_dir ? 0040755 : 0100755;
    st->st_size = is_dir ? 4096 : (((i64)fad.nFileSizeHigh << 32) | fad.nFileSizeLow);
    st->st_blksize = 4096;
    st->st_blocks = (st->st_size + 511) / 512;
    auto unix_time = [](FILETIME ft, i64* sec, i64* nsec) {
        i64 t = (i64)((((u64)ft.dwHighDateTime << 32) | ft.dwLowDateTime) - 116444736000000000ull);
        *sec = t / 10000000;
        *nsec = t % 10000000 * 100;
    };
    unix_time(fad.ftLastAccessTime, &st->st_atime, &st->st_atime_nsec);
    unix_time(fad.ftLastWriteTime, &st->st_mtime, &st->st_mtime_nsec);
    st->st_ctime = st->st_mtime;
    st->st_ctime_nsec = st->st_mtime_nsec;
    return true;
}

// ---- Guest thread trampoline for clone(CLONE_THREAD) ----
struct ThreadStart {
    Ctx* ctx;
    u64 start_rip;
};

static DWORD WINAPI guest_thread_entry(LPVOID param) {
    auto* ts = reinterpret_cast<ThreadStart*>(param);
    Ctx* c = ts->ctx;
    u64 rip = ts->start_rip;
    delete ts;
    bind_thread_ctx(c);
    c->jmp_target = into_code(c, lookup_or_translate(rip));
    ((void (*)())ENTER)();
    return 0;
}

// ---- Linux x86_64 system calls ----
// How long FUTEX_WAIT (0, relative) or FUTEX_WAIT_BITSET (9, a point in time) may take, in ms.
// Time in microseconds. GetTickCount64 and plain waits only know steps of 15.6 ms, nearly a frame.
static i64 now_us() {
    static i64 f = [] { LARGE_INTEGER x; QueryPerformanceFrequency(&x); return x.QuadPart; }();
    LARGE_INTEGER t;
    QueryPerformanceCounter(&t);
    return t.QuadPart / f * 1000000 + t.QuadPart % f * 1000000 / f;
}
static thread_local HANDLE t_timer = nullptr; // a cloned process has to make its own
// WaitForMultipleObjects(any), with room for one more in `hs`; us < 0: no end. WAIT_TIMEOUT when the time is over.
static DWORD wait_us(HANDLE* hs, DWORD n, i64 us) {
    if (us == 0 || us < 0) return WaitForMultipleObjects(n, hs, FALSE, us ? INFINITE : 0);
    if (!t_timer) t_timer = CreateWaitableTimerExW(nullptr, nullptr, 2 /* CREATE_WAITABLE_TIMER_HIGH_RESOLUTION */, TIMER_ALL_ACCESS);
    LARGE_INTEGER due;
    due.QuadPart = -us * 10;
    if (!t_timer || !SetWaitableTimer(t_timer, &due, 0, nullptr, nullptr, FALSE)) return WaitForMultipleObjects(n, hs, FALSE, (DWORD)std::min<i64>((us + 999) / 1000, 0x7FFFFFFF));
    hs[n] = t_timer;
    DWORD r = WaitForMultipleObjects(n + 1, hs, FALSE, INFINITE);
    return r == WAIT_OBJECT_0 + n ? WAIT_TIMEOUT : r;
}
// WaitOnAddress has no such timers. While somebody waits like that for a short time, Windows' clock runs finer for this process.
static volatile LONG g_fine_clock = 0;
struct FineClock {
    bool on;
    static void set(BOOLEAN x) {
        static auto f = (LONG(NTAPI*)(ULONG, BOOLEAN, ULONG*))GetProcAddress(GetModuleHandleA("ntdll.dll"), "NtSetTimerResolution");
        ULONG now;
        if (f) f(5000, x, &now);
    }
    FineClock(DWORD ms) : on(ms && ms < 100) { if (on && InterlockedIncrement(&g_fine_clock) == 1) set(TRUE); }
    ~FineClock() { if (on && InterlockedDecrement(&g_fine_clock) == 0) set(FALSE); }
};

// "For ever" comes as the largest number there is, which must not run over: adbd would wait 0 ms, again and again.
static i64 whole_seconds(i64 s) { return std::min<i64>(s, 1000000000000ll); }

static DWORD futex_timeout(int op, bool realtime, u64 timespec) {
    if (!timespec) return INFINITE;
    auto* ts = (const i64*)timespec;
    i64 us = whole_seconds(ts[0]) * 1000000 + (ts[1] + 999) / 1000;
    if (op == 9) {
        if (realtime) {
            FILETIME ft;
            GetSystemTimePreciseAsFileTime(&ft);
            us -= (i64)(((((u64)ft.dwHighDateTime << 32) | ft.dwLowDateTime) - 116444736000000000ull) / 10);
        } else us -= now_us();
    }
    return (DWORD)std::clamp<i64>((us + 999) / 1000, 0, 0x7FFFFFFF);
}

// From the CPU: the state of a generator in this process would be copied by fork.
static void random_bytes(void* p, size_t n) {
    for (u8* b = (u8*)p; n;) {
        unsigned long long v;
        while (!_rdrand64_step(&v)) _mm_pause();
        size_t k = std::min<size_t>(n, 8);
        memcpy(b, &v, k);
        b += k; n -= k;
    }
}

static bool make_virtual_file(const std::string& gp, std::string& out) {
    if (gp == "/proc/self/stat" || gp == "/proc/100/stat") {
        char buf[512];
        // Field 28 is startstack (used by bionic to locate [stack] in /proc/self/maps).
        snprintf(buf, sizeof buf,
                 "%llu (dbt) R 1 %llu %llu 0 -1 4194304 100 0 0 0 1 1 0 0 20 0 1 0 100 104857600 1000 18446744073709551615 0 0 %llu 0 0 0 0 0 0 0 0 0 0 17 0 0 0 0 0 0\n",
                 (unsigned long long)g_pid, (unsigned long long)g_pid, (unsigned long long)g_pid,
                 (unsigned long long)(STACK_TOP - 4096));
        out = buf;
        return true;
    }
    if (gp == "/proc/self/status" || gp == "/proc/100/status") {
        char buf[512];
        snprintf(buf, sizeof buf,
                 "Name:\tdbt\nState:\tR (running)\nTgid:\t%llu\nPid:\t%llu\nPPid:\t1\nTracerPid:\t0\nUid:\t%u\t%u\t%u\t%u\nGid:\t%u\t%u\t%u\t%u\nThreads:\t1\n",
                 (unsigned long long)g_pid, (unsigned long long)g_pid,
                 g_cred.uid[0], g_cred.uid[1], g_cred.uid[2], g_cred.uid[1], g_cred.gid[0], g_cred.gid[1], g_cred.gid[2], g_cred.gid[1]);
        out = buf;
        return true;
    }
    if (gp == "/proc/self/cmdline" || gp == "/proc/100/cmdline") {
        out = g_exe_guest_path;
        out.push_back('\0');
        return true;
    }
    if (gp == "/proc/self/maps" || gp == "/proc/100/maps") {
        auto hex = [&](u64 v, int width) {
            char s[16];
            int n = 0;
            do s[n++] = "0123456789abcdef"[v & 15]; while (v >>= 4);
            while (n < width) s[n++] = '0';
            while (n) out.push_back(s[--n]);
        };
        auto line = [&](u64 start, u64 end, u64 prot, char how, u64 off, u64 ino, const char* label, size_t len) {
            hex(start, 0); out.push_back('-'); hex(end, 0); out.push_back(' ');
            for (char ch : {prot & 1 ? 'r' : '-', prot & 2 ? 'w' : '-', prot & 4 ? 'x' : '-', how, ' '}) out.push_back(ch);
            hex(off, 8);
            out += ino ? " 00:01 " : " 00:00 ";
            char s[24];
            size_t n = (size_t)(std::to_chars(s, s + sizeof s, ino).ptr - s);
            out.append(s, n);
            out.append(n < 27 ? 27 - n : 1, ' ');
            out.append(label, len);
            out.push_back('\n');
        };
        out.clear();
        {
            std::lock_guard<std::mutex> lk(g_vm_mu);
            out.reserve(g_simple_vmas.size() * 100 + 200);
            for (size_t i = 0; i < g_simple_vmas.size(); i++) {
                SimpleVma v = g_simple_vmas[i]; // private memory next to its like is one, as in Linux
                for (; i + 1 < g_simple_vmas.size(); i++) if (const SimpleVma& n = g_simple_vmas[i + 1]; v.kind == VMA_ANON && n.kind == VMA_ANON && n.start == v.end && n.prot == v.prot && n.label == v.label) v.end = n.end; else break;
                if (v.start < v.end) line(v.start, v.end, v.prot, v.kind == VMA_SHARED ? 's' : 'p', v.off, v.ino, v.label.data(), std::min<size_t>(v.label.size(), 180));
            }
        }
        line(STACK_TOP - g_stack_size, STACK_TOP, 3, 'p', 0, 0, "[stack]", 7);
        return true;
    }
    if (gp == "/proc/cpuinfo") {
        int id[4];
        char vendor[13] = {}, model[49] = {};
        __cpuid(id, 0);
        memcpy(vendor, &id[1], 4); memcpy(vendor + 4, &id[3], 4); memcpy(vendor + 8, &id[2], 4);
        for (int k = 0; k < 3; k++) { __cpuid(id, 0x80000002 + k); memcpy(model + k * 16, id, 16); }
        std::string name = model;
        while (!name.empty() && name.back() == ' ') name.pop_back();
        __cpuid(id, 1);
        int family = (id[0] >> 8 & 15) + (id[0] >> 20 & 255), mod = (id[0] >> 4 & 15) | (id[0] >> 12 & 0xF0);
        DWORD mhz = 0, sz = sizeof mhz;
        RegGetValueA(HKEY_LOCAL_MACHINE, "HARDWARE\\DESCRIPTION\\System\\CentralProcessor\\0", "~MHz", RRF_RT_REG_DWORD, nullptr, &mhz, &sz);
        SYSTEM_INFO si;
        GetSystemInfo(&si);
        for (DWORD n = 0; n < si.dwNumberOfProcessors; n++) {
            char buf[512];
            snprintf(buf, sizeof buf,
                     "processor\t: %lu\nvendor_id\t: %s\ncpu family\t: %d\nmodel\t\t: %d\nmodel name\t: %s\nstepping\t: %d\n"
                     "cpu MHz\t\t: %lu.000\nphysical id\t: 0\nsiblings\t: %lu\ncore id\t\t: %lu\ncpu cores\t: %lu\n",
                     n, vendor, family, mod, name.c_str(), id[0] & 15, mhz, si.dwNumberOfProcessors, n, si.dwNumberOfProcessors);
            out += buf;
            out += "flags\t\t: fpu vme de pse tsc msr pae mce cx8 apic sep mtrr pge mca cmov pat pse36 clflush mmx fxsr sse sse2 syscall nx lm constant_tsc rep_good nopl xtopology tsc_reliable nonstop_tsc cpuid pni pclmulqdq ssse3 fma cx16 sse4_1 sse4_2 x2apic movbe popcnt aes xsave avx f16c rdrand avx2 bmi1 bmi2\n\n";
        }
        return true;
    }
    if (gp == "/proc/meminfo") {
        MEMORYSTATUSEX m{sizeof m};
        GlobalMemoryStatusEx(&m);
        u64 total = m.ullTotalPhys >> 10, avail = m.ullAvailPhys >> 10;
        u64 page_file[2] = {}; // size and use, in pages
        K32EnumPageFilesA([](LPVOID ctx, PENUM_PAGE_FILE_INFORMATION f, LPCSTR) -> BOOL {
            ((u64*)ctx)[0] += f->TotalSize;
            ((u64*)ctx)[1] += f->TotalInUse;
            return TRUE;
        }, page_file);
        u64 swap = page_file[0] * 4, swap_free = (page_file[0] - page_file[1]) * 4;
        char buf[512];
        snprintf(buf, sizeof buf,
                 "MemTotal:       %8llu kB\nMemFree:        %8llu kB\nMemAvailable:   %8llu kB\nBuffers:               0 kB\n"
                 "Cached:                0 kB\nSwapCached:            0 kB\nSwapTotal:      %8llu kB\nSwapFree:       %8llu kB\n"
                 "Shmem:                 0 kB\nSReclaimable:          0 kB\n",
                 (unsigned long long)total, (unsigned long long)avail, (unsigned long long)avail,
                 (unsigned long long)swap, (unsigned long long)swap_free);
        out = buf;
        return true;
    }
    if (gp == "/proc/uptime") { out = std::to_string(GetTickCount64() / 1000) + ".00 0.00\n"; return true; }
    if (gp == "/proc/loadavg") { out = "0.00 0.00 0.00 1/1 100\n"; return true; }
    if (gp == "/proc/version") { out = "Linux version 6.6.30-x86dbt (Windows)\n"; return true; }
    if (gp == "/proc/filesystems") { out = "nodev\tproc\n\text4\n"; return true; }
    if (gp == "/proc/mounts" || gp == "/proc/self/mounts" || gp == "/etc/mtab") { out = "rootfs / ext4 rw 0 0\n"; return true; }
    if (gp == "/sys/devices/system/cpu/possible" || gp == "/sys/devices/system/cpu/online" || gp == "/sys/devices/system/cpu/present") {
        SYSTEM_INFO si; GetSystemInfo(&si); out = "0-" + std::to_string(si.dwNumberOfProcessors - 1) + "\n";
        return true;
    }
    return false;
}

static long long handle_openat(int dirfd, const char* path, u64 flags, u64 mode) {
    (void)mode;
    std::string p(path ? path : "");
    if (p.empty()) return -2;
    if (p[0] != '/' && dirfd != -100) {
        std::lock_guard<std::mutex> lk(g_fd_mu);
        auto it = g_fds.find(dirfd);
        if (it == g_fds.end()) return -9;
        p = it->second.guest_path + "/" + p;
    }
    bool nofollow = (flags & 0400000) != 0; // O_NOFOLLOW
    std::string gp = resolve_guest_path(p, !nofollow);
    if (gp == "/dev/null") {
        std::lock_guard<std::mutex> lk(g_fd_mu);
        FdObj obj; obj.guest_path = gp; obj.is_devnull = true; obj.cloexec = (flags & 02000000) != 0;
        return alloc_fd_locked(std::move(obj));
    }
    std::string vcontent;
    if (make_virtual_file(gp, vcontent)) {
        std::lock_guard<std::mutex> lk(g_fd_mu);
        FdObj obj; obj.guest_path = gp; obj.is_vfile = true; obj.vdata = std::move(vcontent); obj.cloexec = (flags & 02000000) != 0;
        return alloc_fd_locked(std::move(obj));
    }
    std::string hp = guest_to_host(gp);
    DWORD attr = GetFileAttributesA(hp.c_str());
    if (attr != INVALID_FILE_ATTRIBUTES && (attr & FILE_ATTRIBUTE_DIRECTORY)) {
        FdObj obj;
        obj.guest_path = gp;
        obj.is_dir = true;
        obj.cloexec = (flags & 02000000) != 0;
        WIN32_FIND_DATAA fd;
        HANDLE fh = FindFirstFileA((hp + "\\*").c_str(), &fd);
        if (fh != INVALID_HANDLE_VALUE) {
            do { obj.dir_entries.push_back(fd.cFileName); } while (FindNextFileA(fh, &fd));
            FindClose(fh);
        }
        std::lock_guard<std::mutex> lk(g_fd_mu);
        return alloc_fd_locked(std::move(obj));
    }
    u64 acc_mode = flags & 3;
    DWORD access = (acc_mode == 0) ? GENERIC_READ : (acc_mode == 1 ? GENERIC_WRITE : (GENERIC_READ | GENERIC_WRITE));
    DWORD disp = OPEN_EXISTING;
    if (flags & 0100) disp = (flags & 01000) ? CREATE_ALWAYS : OPEN_ALWAYS;
    else if (flags & 01000) disp = TRUNCATE_EXISTING;
    HANDLE h = CreateFileA(hp.c_str(), access, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE,
                           nullptr, disp, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (h == INVALID_HANDLE_VALUE) return -2; // ENOENT
    if (flags & 02000) SetFilePointer(h, 0, nullptr, FILE_END);
    std::lock_guard<std::mutex> lk(g_fd_mu);
    FdObj obj; obj.h = h; obj.guest_path = gp; obj.cloexec = (flags & 02000000) != 0;
    return alloc_fd_locked(std::move(obj));
}

static long long sys(Ctx* c, u64 nr, u64 a0, u64 a1, u64 a2, u64 a3, u64 a4, u64 a5);
static void register_thread(Ctx* c, DWORD winid);
static void start_program(Ctx* c, const std::string& guest_path, const std::string& execfn,
                          const std::vector<std::string>& args, const std::vector<std::string>& env);
static bool drm_map(DrmFile& f, u64 off, FdObj* o);
static u32 memfd_may(u64 id); // see linux_proc.inc
static void seal_memfd(u64 id, u32 seals);
static const char* vulkan_name(u64 fn);
#include "linux_proc.inc"
#include "dbt_keep.inc"

struct Trail { u64 n; long long call[40][8]; }; // the last system calls of a thread, with X86DBT_SEGV
static Trail* g_trails[1 << 16];
static Trail*& trail() { return g_trails[GetCurrentThreadId() >> 2 & 0xFFFF]; }
// For debugging, with X86DBT_SEGV set: registers, and what may be return addresses, each with code bytes to look it up by.
static void show_crash(Ctx* c) {
    std::string o;
    char b[256];
    auto code = [&](u64 rip, int n) {
        SimpleVma v;
        if (rip < 0x10000 || !find_vma(rip, &v) || !(v.prot & 4)) return false;
        snprintf(b, sizeof b, "[C] %llx %d ", (unsigned long long)rip, n);
        o += b;
        for (int i = 0; i < 48 && rip + i < v.end; i++) { snprintf(b, sizeof b, "%02x", ((u8*)rip)[i]); o += b; }
        o += "\n";
        return true;
    };
    snprintf(b, sizeof b, "[P] pid %llu tid %llu fault %llx rip %llx\n", (unsigned long long)g_pid, (unsigned long long)c->tid, (unsigned long long)c->fault_addr, (unsigned long long)c->fault_rip);
    o += b;
    MEMORY_BASIC_INFORMATION at{};
    SimpleVma m{};
    bool known = find_vma(c->fault_addr, &m);
    VirtualQuery((void*)c->fault_addr, &at, sizeof at);
    snprintf(b, sizeof b, "[M] ours %d prot %x %llx-%llx, Windows' state %lx protect %lx type %lx %p+%llx\n", known, known ? (unsigned)m.prot : 0, known ? (unsigned long long)m.start : 0, known ? (unsigned long long)m.end : 0, at.State, at.Protect, at.Type, at.BaseAddress, (unsigned long long)at.RegionSize);
    o += b;
    for (int i = 0; i < 16; i++) { snprintf(b, sizeof b, "%s%llx", i ? " " : "[R] ", (unsigned long long)c->gpr[i]); o += b; }
    o += "\n";
    code(c->fault_rip, -1);
    MEMORY_BASIC_INFORMATION mi{};
    VirtualQuery((void*)c->gpr[4], &mi, sizeof mi);
    u64 end = (u64)mi.BaseAddress + mi.RegionSize;
    for (int i = 0, n = 0; i < 600 && n < 30 && c->gpr[4] + i * 8 + 8 <= end; i++) n += code(((u64*)c->gpr[4])[i], i);
    if (const Trail* t = trail()) for (u64 i = t->n > 40 ? t->n - 40 : 0; i < t->n; i++) {
        const long long* k = t->call[i % 40];
        snprintf(b, sizeof b, "[S] %lld(%llx, %llx, %llx, %llx, %llx, %llx) = %llx\n", k[0], k[1], k[2], k[3], k[4], k[5], k[6], k[7]);
        o += b;
    }
    fputs(o.c_str(), stderr);
}

static long long sys(Ctx* c, u64 nr, u64 a0, u64 a1, u64 a2, u64 a3, u64 a4, u64 a5) {
    const long long L_ENOENT = -2, L_EBADF = -9, L_EAGAIN = -11, L_ENOMEM = -12, L_EACCES = -13,
                    L_ENODEV = -19, L_ENOTDIR = -20, L_EINVAL = -22, L_ENOTTY = -25, L_ENOSYS = -38;
    if (g_trace) fprintf(stderr, "[tid %llu] sys %llu(%llx, %llx, %llx, %llx)\n",
                         (unsigned long long)c->tid, (unsigned long long)nr,
                         (unsigned long long)a0, (unsigned long long)a1,
                         (unsigned long long)a2, (unsigned long long)a3);
    if (g_trace && (nr == 257 || nr == 262 || nr == 267 || nr == 269 || nr == 437 || nr == 439 ? a1 : nr == 2 || nr == 4 || nr == 6 || nr == 21 || nr == 59 || nr == 89 ? a0 : 0))
        fprintf(stderr, "[tid %llu]   path %s\n", (unsigned long long)c->tid, (const char*)(nr > 200 ? a1 : a0));
    if (long long done; posix_sys(c, nr, a0, a1, a2, a3, a4, a5, &done)) {
        edge_touch(nr, a0, a2, done);
        if (static const bool tell = getenv("X86DBT_MISSING") != nullptr; tell && (done == -38 || done == -22 || done == -25 || done == -95 || done == -92 || done == -12 || done == -1)) {
            // What somebody asked for and did not get: each kind once per process.
            static std::mutex mu;
            static std::set<std::array<u64, 3>> told;
            u64 what = nr == 16 || nr == 72 || nr == 54 || nr == 55 || nr == 28 ? a1 : nr == 157 || nr == 41 || nr == 202 || nr == 425 ? (nr == 202 ? a1 : a0) : 0, more = nr == 54 || nr == 55 || nr == 28 ? a2 : 0;
            std::lock_guard<std::mutex> lk(mu);
            if (told.insert({nr, what, more}).second) fprintf(stderr, "[dbt] refused: syscall %llu %llx %llx -> %lld in %s\n", (unsigned long long)nr, (unsigned long long)what, (unsigned long long)more, done, c->comm);
        }
        if (g_trace) fprintf(stderr, "[tid %llu]   = %lld\n", (unsigned long long)c->tid, done);
        return done;
    }
    switch (nr) {
    case 0: { // read
        {
            std::lock_guard<std::mutex> lk(g_fd_mu);
            auto it = g_fds.find((int)a0);
            if (it == g_fds.end()) return L_EBADF;
            if (it->second.is_vfile) {
                size_t rem = it->second.vdata.size() - it->second.vpos;
                size_t n = std::min<size_t>(rem, (size_t)a2);
                if (n) memcpy((void*)a1, it->second.vdata.data() + it->second.vpos, n);
                it->second.vpos += n;
                return (long long)n;
            }
        }
        FdObj obj;
        { std::lock_guard<std::mutex> lk(g_fd_mu); auto it = g_fds.find((int)a0); if (it == g_fds.end()) return L_EBADF; obj = it->second; }
        if (obj.is_devnull) return 0;
        if (obj.is_dir) return -21; // EISDIR
        DWORD n = 0;
        if (!ReadFile(obj.h, (void*)a1, (DWORD)a2, &n, nullptr)) return 0;
        return n;
    }
    case 1: { // write
        FdObj obj;
        { std::lock_guard<std::mutex> lk(g_fd_mu); auto it = g_fds.find((int)a0); if (it == g_fds.end()) return L_EBADF; obj = it->second; }
        if (obj.is_devnull) return (long long)a2;
        if (obj.is_memfd) {
            u64 off = obj.memfd_pos, len = a2;
            if (len == 0) return 0;
            if (obj.section == INVALID_HANDLE_VALUE) {
                u64 msz = (off + len + 0xFFFF) & ~0xFFFFull;
                obj.section = CreateFileMappingA(INVALID_HANDLE_VALUE, nullptr, PAGE_EXECUTE_READWRITE,
                                                 (DWORD)(msz >> 32), (DWORD)msz, nullptr);
                if (!obj.section) return L_ENOMEM;
                std::lock_guard<std::mutex> lk(g_fd_mu);
                g_fds[(int)a0].section = obj.section;
                g_fds[(int)a0].memfd_size = msz;
            }
            u64 map_off = off & ~0xFFFFull;
            u64 delta = off - map_off;
            void* v = MapViewOfFile(obj.section, FILE_MAP_WRITE, (DWORD)(map_off >> 32), (DWORD)map_off, (SIZE_T)(delta + len));
            if (!v) return L_ENOMEM;
            memcpy((u8*)v + delta, (const void*)a1, (size_t)len);
            UnmapViewOfFile(v);
            { std::lock_guard<std::mutex> lk(g_fd_mu); g_fds[(int)a0].memfd_pos += len; }
            return (long long)len;
        }
        DWORD n = 0;
        if (!WriteFile(obj.h, (void*)a1, (DWORD)a2, &n, nullptr)) return L_EBADF;
        return n;
    }
    case 2: return handle_openat(-100, (const char*)a0, a1, a2); // open
    case 3: { // close
        std::lock_guard<std::mutex> lk(g_fd_mu);
        auto it = g_fds.find((int)a0);
        if (it == g_fds.end()) return L_EBADF;
        if (!it->second.is_std && it->second.h != INVALID_HANDLE_VALUE) CloseHandle(it->second.h);
        g_fds.erase(it);
        return 0;
    }
    case 4: return fill_stat((const char*)a0, true, (LinuxStat64*)a1) ? 0 : L_ENOENT;  // stat
    case 5: { // fstat
        FdObj obj;
        { std::lock_guard<std::mutex> lk(g_fd_mu); auto it = g_fds.find((int)a0); if (it == g_fds.end()) return L_EBADF; obj = it->second; }
        auto* st = (LinuxStat64*)a1;
        memset(st, 0, sizeof *st);
        if (obj.is_std || obj.is_devnull) { st->st_mode = 0020666; st->st_blksize = 4096; return 0; }
        if (obj.is_vfile) { st->st_mode = 0100444; st->st_size = 0; st->st_blksize = 4096; return 0; }
        if (obj.is_memfd) { st->st_mode = 0100600; st->st_size = (i64)obj.memfd_size; st->st_blksize = 4096; return 0; }
        return fill_stat(obj.guest_path, true, st) ? 0 : L_ENOENT;
    }
    case 6: return fill_stat((const char*)a0, false, (LinuxStat64*)a1) ? 0 : L_ENOENT; // lstat
    case 8: { // lseek
        FdObj obj;
        { std::lock_guard<std::mutex> lk(g_fd_mu); auto it = g_fds.find((int)a0); if (it == g_fds.end()) return L_EBADF; obj = it->second; }
        if (obj.is_memfd) {
            i64 at = (i64)a1 + (a2 == 1 ? (i64)obj.memfd_pos : a2 == 2 ? (i64)obj.memfd_size : 0);
            if (at < 0) return L_EINVAL;
            std::lock_guard<std::mutex> lk(g_fd_mu);
            g_fds[(int)a0].memfd_pos = (u64)at;
            return at;
        }
        if (obj.h == INVALID_HANDLE_VALUE) return -29;
        LARGE_INTEGER dist{}, out{};
        dist.QuadPart = (LONGLONG)a1;
        DWORD method = (a2 == 0) ? FILE_BEGIN : (a2 == 1 ? FILE_CURRENT : FILE_END);
        if (!SetFilePointerEx(obj.h, dist, &out, method)) return L_EINVAL;
        return out.QuadPart;
    }
    case 9: { // mmap
        u64 addr = a0, len = (a1 + 0xFFF) & ~0xFFFull, prot = a2, flags = a3;
        int fd = (int)a4;
        u64 off = a5;
        if (!len) return L_EINVAL;
        bool fixed = (flags & (0x10 | 0x100000)) != 0;
        bool anon = (flags & 0x20) != 0;
        bool map32 = (flags & 0x40) != 0; // MAP_32BIT
        bool noreserve = (flags & 0x4000) != 0;
        bool lazy = anon && prot != 0 && ((noreserve && len >= (64ull << 20)) || len >= (((flags & 0xF) == 2) ? lazy_min() : LAZY_MIN));
        bool shared = (flags & 0xF) == 1 || (flags & 0xF) == 3; // MAP_SHARED, MAP_SHARED_VALIDATE
        if (len >= (1ull << 30) && getenv("X86DBT_SLOW")) fprintf(stderr, "[slow] %s %d: mmap %llx %llx prot %llx flags %llx lazy %d\n", g_comm, (int)g_pid, (unsigned long long)addr, (unsigned long long)len, (unsigned long long)prot, (unsigned long long)flags, lazy);
        bool memfd = false, write_back = false, sparse = false; // sparse: only what is not zero gets memory, see load_sparse
        HANDLE shm = nullptr, image = nullptr;
        std::shared_ptr<BinderFile> binder;
        std::string name; // for /proc/<pid>/maps
        u64 name_ino = 0;
        if (!anon) {
            std::lock_guard<std::mutex> lk(g_fd_mu);
            auto it = g_fds.find(fd);
            if (it == g_fds.end()) return L_EBADF;
            const FdObj& o = it->second;
            if (o.is_memfd && shared && (prot & 2) && !(memfd_may(o.id) & 2)) return -1; // EPERM
            binder = o.binder;
            memfd = o.is_memfd;
            name = o.guest_path;
            if (o.is_memfd) name_ino = o.id >> 40;
            else if (o.h != INVALID_HANDLE_VALUE) { BY_HANDLE_FILE_INFORMATION bi; if (GetFileInformationByHandle(o.h, &bi)) name_ino = ((u64)bi.nFileIndexHigh << 32) | bi.nFileIndexLow; }
            bool file = !o.is_memfd && !o.is_std && o.h != INVALID_HANDLE_VALUE;
            if (file && (o.acc == 1 || (shared && (prot & 2) && o.acc != 2))) return L_EACCES;
            write_back = file && shared && o.acc == 2;
            sparse = file && g_paged && len >= lazy_min() && !o.is_vfile && !o.net && !o.drm && !o.input;
            if (file && !write_back && len >= 0x4000 && shared_file(o.guest_path)) image = o.h;
            if (file && shared && in_shm(o.guest_path))
                DuplicateHandle(GetCurrentProcess(), o.h, GetCurrentProcess(), &shm, 0, FALSE, DUPLICATE_SAME_ACCESS);
        }
        u64 base = 0;
        SwapScope swap;
        bool ours = false; // all of it ordinary memory
        if (MEMORY_BASIC_INFORMATION old; fixed && VirtualQuery((void*)addr, &old, sizeof old) && old.State == MEM_COMMIT) {
            swap.begin(addr, addr + len);
            ours = old.Type == MEM_PRIVATE && (u64)old.BaseAddress + old.RegionSize >= addr + len;
        }
        if (fixed) { drop_shared(addr, addr + len, true); low_taken(addr, addr + len); }
        if (LARGE_INTEGER size; image && !(off & 0xFFF) && GetFileSizeEx(image, &size) && (u64)size.QuadPart > off) {
            // The page that the file ends in, and what is behind, is private memory as before.
            u64 full = std::min(len, ((u64)size.QuadPart - off) & ~0xFFFull), at = addr;
            if (full >= 0x4000) {
                if (!fixed && !(at = vm_alloc_range(len, 0, false, addr, map32))) return L_ENOMEM;
                if (fixed) { remove_lazy_range(at, at + len); vm_decommit(at, len); if (full < len) carve(at, at + len); }
                if (map_file_view(image, at, at + full, off, prot, !fixed && (prot & 2) && full >= (1 << 20))) {
                    if (full < len) {
                        if (!vm_commit(at + full, len - full, 3)) return L_ENOMEM;
                        file_at(image, false, at + full, len - full, off + full);
                        vm_commit(at + full, len - full, prot);
                    }
                    record_vma(at, at + len, prot, name, shared ? VMA_SHARED : VMA_FILE, off, name_ino);
                    kept_note_map(name, at, len, off, prot);
                    return (long long)at;
                }
                if (!fixed) VirtualFree((void*)at, 0, MEM_RELEASE);
            }
        }
        if (binder) return binder_mmap(c, *binder, fixed ? addr : 0, len, addr);
        if (shm) {
            base = map_shm(shm, off, fixed ? addr : 0, len, prot, write_back, addr, map32);
            CloseHandle(shm);
            if (base) {
                record_vma(base, base + len, prot, name, VMA_SHARED, a5, name_ino);
                return (long long)base;
            }
            if (g_trace) fprintf(stderr, "[dbt] mapping of a file in /dev/shm is not shared (%lu)\n", GetLastError());
        }
        if (anon && shared) {
            if (fixed) { remove_lazy_range(addr, addr + len); vm_decommit(addr, len); }
            base = map_shared_anon(fixed ? addr : 0, len, prot, lazy, addr, map32);
            if (base) {
                if (lazy) add_lazy_region(base, base + len, prot);
                record_vma(base, base + len, prot, "", VMA_SHARED);
                return (long long)base;
            }
            if (!fixed) return L_ENOMEM;
            if (g_trace) fprintf(stderr, "[dbt] fixed shared memory at %llx is private\n", (unsigned long long)addr);
        }
        if (fixed) {
            drop_code_range(addr, addr + len);
            remove_lazy_range(addr, addr + len);
            if (anon) vm_decommit(addr, len); // new pages are zero, also ones made readable later
            if (lazy) {
                // Ensure reserved, defer commit until demand fault
                MEMORY_BASIC_INFORMATION mi{};
                if (!VirtualQuery((void*)addr, &mi, sizeof mi) || mi.State == MEM_FREE) {
                    u64 rbase = addr & ~0xFFFFull;
                    u64 rsz = ((addr + len + 0xFFFF) & ~0xFFFFull) - rbase;
                    if (!VirtualAlloc((void*)rbase, rsz, MEM_RESERVE, PAGE_NOACCESS)) return L_ENOMEM;
                }
                if (len >= (1ull << 30)) carve(addr, addr + len, false); // else nothing could be mapped behind it later, once it is in use: see big tables below
                add_lazy_region(addr, addr + len, prot);
                base = addr;
            } else {
                // Small ones in a huge reservation, which is a heap, are not worth it.
                MEMORY_BASIC_INFORMATION room{};
                if (!anon || len >= 0x10000 || (VirtualQuery((void*)addr, &room, sizeof room) && room.State == MEM_RESERVE && room.RegionSize < LAZY_MIN)) carve(addr, addr + len);
                if (sparse || (memfd && !ours)) { vm_decommit(addr, len); reserve_free(addr, addr + len); } // of a memfd: nobody is to see zeros first
                else if (!vm_commit(addr, len, anon ? prot : (prot | 2))) return L_ENOMEM;
                base = addr;
                // Views of a memfd cannot be decommitted.
                MEMORY_BASIC_INFORMATION mi{};
                if (anon && (prot & 2) && VirtualQuery((void*)base, &mi, sizeof mi) && mi.Type == MEM_MAPPED) memset((void*)base, 0, len);
            }
        } else {
            if (anon && !shared && !addr && !map32 && !lazy && (prot & 2) && len < 0x10000) base = small_mapping(len, prot);
            if (!base) base = vm_alloc_range(len, anon ? prot : (prot | 2), lazy || sparse, addr, map32);
            if (!base) return L_ENOMEM;
            if (lazy) add_lazy_region(base, base + len, prot);
        }
        if (!anon) {
            FdObj obj;
            { std::lock_guard<std::mutex> lk(g_fd_mu); auto it = g_fds.find(fd); if (it == g_fds.end()) return L_EBADF; obj = it->second; }
            if (obj.drm && drm_map(*obj.drm, off, &obj)) off = 0;
            if (obj.snd) return -6; // its state is asked for with SYNC_PTR then
            if (obj.is_memfd) {
                // Section-backed dual-view mmap (e.g. Berberis / ART JIT RW + RX views of the same memfd)
                if (obj.section == INVALID_HANDLE_VALUE) {
                    u64 msz = std::max<u64>(obj.memfd_size, off + len);
                    msz = (msz + 0xFFFF) & ~0xFFFFull;
                    obj.section = CreateFileMappingA(INVALID_HANDLE_VALUE, nullptr, PAGE_EXECUTE_READWRITE,
                                                     (DWORD)(msz >> 32), (DWORD)msz, nullptr);
                    if (!obj.section) return L_ENOMEM;
                    std::lock_guard<std::mutex> lk(g_fd_mu);
                    g_fds[fd].section = obj.section;
                    g_fds[fd].memfd_size = msz;
                }
                // Release our reserved placeholder at `base` so MapViewOfFileEx can map the Section there.
                // If `base` sits inside an existing larger MapViewOfFile view (e.g. ART JitCodeCache
                // maps 64 MiB RO at 0xb0000000 then MAP_FIXED 32 MiB RX at 0xb2000000), preserve the prefix!
                MemfdView prefix_to_restore{};
                bool has_prefix = false, later = false;
                void* view = nullptr;
                if (!fixed && (off & 0xFFFF)) { // Android's message queues: Windows takes such an offset only with a placeholder
                    view = map_section_at(obj.section, base, len, off, prot, shared);
                    if (!view) { VirtualFree((void*)base, 0, MEM_RELEASE); return L_ENOMEM; }
                } else if (!fixed) VirtualFree((void*)base, 0, MEM_RELEASE);
                else {
                    // Berberis: the code of arm64 programs, in the middle of a library; and its tables of 64 MB, in the middle of
                    // a reservation (big tables): as copies they took 50 ms and 64 MB each, and it makes 16 of them for one app.
                    MEMORY_BASIC_INFORMATION mi{};
                    bool whole = !((base | off) & 0xFFFF) && VirtualQuery((void*)base, &mi, sizeof mi) && (mi.Type == MEM_MAPPED || mi.State == MEM_FREE);
                    // Windows counts all of a private view at once, 64 MB for each of up to 22 tables; most of a table is never written to.
                    later = !whole && g_paged && !shared && (prot & 2) && len >= (16 << 20);
                    if (!whole) view = map_section_at(obj.section, base, len, off, prot, shared, later);
                    if (!view) later = false;
                    if (len >= (64 << 20) && getenv("X86DBT_SLOW")) fprintf(stderr, "[slow] big memfd at %llx: whole %d, type %lx, state %lx, base %llx, view %p (%lu), off %llx, prot %llx %s\n", (unsigned long long)base, whole, mi.Type, mi.State, (unsigned long long)mi.AllocationBase, view, GetLastError(), (unsigned long long)off, (unsigned long long)prot, obj.guest_path.c_str());
                }
                if (fixed && !view) {
                    MEMORY_BASIC_INFORMATION mi{};
                    if (VirtualQuery((void*)base, &mi, sizeof mi) && mi.State != MEM_FREE) {
                        if (mi.Type == MEM_MAPPED) {
                            u64 alloc_base = (u64)mi.AllocationBase;
                            if (alloc_base < base) {
                                std::lock_guard<std::mutex> lk(g_memfd_mu);
                                for (const auto& mv : g_memfd_views) {
                                    if (mv.base == alloc_base && base < mv.base + mv.len) {
                                        prefix_to_restore = mv;
                                        prefix_to_restore.len = base - alloc_base;
                                        has_prefix = true;
                                        break;
                                    }
                                }
                            }
                            UnmapViewOfFile((void*)alloc_base);
                            if (has_prefix) {
                                DWORD pacc = FILE_MAP_READ | ((prefix_to_restore.prot & 2) ? FILE_MAP_WRITE : 0) | ((prefix_to_restore.prot & 4) ? FILE_MAP_EXECUTE : 0);
                                MapViewOfFileEx(prefix_to_restore.section, pacc,
                                                (DWORD)(prefix_to_restore.off >> 32), (DWORD)prefix_to_restore.off,
                                                (SIZE_T)prefix_to_restore.len, (void*)prefix_to_restore.base);
                            }
                        } else {
                            VirtualFree((void*)base, 0, MEM_RELEASE);
                        }
                    }
                }
                // MAP_PRIVATE: copy on write. Berberis maps one memfd as the initial content of many
                // tables; when they shared their memory, entries of one showed up in the others.
                DWORD access = shared ? FILE_MAP_READ : FILE_MAP_COPY;
                if (shared && (prot & 2)) access |= FILE_MAP_WRITE;
                if (prot & 4) access |= FILE_MAP_EXECUTE;
                if (!view && (base & 0xFFFF) == 0 && (off & 0xFFFF) == 0) {
                    view = MapViewOfFileEx(obj.section, access, (DWORD)(off >> 32), (DWORD)off, (SIZE_T)len, (void*)base);
                }
                if (!view && fixed) {
                    // Non-64KiB-aligned MAP_FIXED on memfd (e.g. linker64/vdso segment): commit + copy bytes
                    if (!vm_commit(base, len, 3)) return L_ENOMEM;
                    u64 map_off = off & ~0xFFFFull;
                    u64 delta = off - map_off;
                    void* tmp = MapViewOfFile(obj.section, FILE_MAP_READ, (DWORD)(map_off >> 32), (DWORD)map_off, (SIZE_T)(delta + len));
                    if (tmp) {
                        memcpy((void*)base, (u8*)tmp + delta, (size_t)len);
                        UnmapViewOfFile(tmp);
                    }
                    vm_commit(base, len, prot);
                    record_vma(base, base + len, prot, obj.guest_path);
                    return (long long)base;
                }
                if (!view && !fixed) view = MapViewOfFileEx(obj.section, access, (DWORD)(off >> 32), (DWORD)off, (SIZE_T)len, nullptr);
                if (!view) return L_ENOMEM;
                if (MEMORY_BASIC_INFORMATION mi; VirtualQuery(view, &mi, sizeof mi) && mi.State == MEM_RESERVE) // a graphics buffer, which mostly only the card uses
                    if (!VirtualAlloc(view, len, MEM_COMMIT, (access & FILE_MAP_WRITE) ? PAGE_READWRITE : PAGE_READONLY)) { UnmapViewOfFile(view); return L_ENOMEM; }
                if (later) {
                    record_vma((u64)view, (u64)view + len, prot, obj.guest_path);
                    add_lazy_region((u64)view, (u64)view + len, prot);
                } else if (!shared) {
                    vm_commit((u64)view, len, prot);
                    record_vma((u64)view, (u64)view + len, prot, obj.guest_path);
                } else {
                    std::lock_guard<std::mutex> lk(g_memfd_mu);
                    HANDLE own = nullptr;
                    DuplicateHandle(GetCurrentProcess(), obj.section, GetCurrentProcess(), &own, 0, TRUE, DUPLICATE_SAME_ACCESS);
                    g_memfd_views.push_back({own, (u64)view, len, off, prot, obj.id});
                }
                return (long long)(u64)view;
            }
            if (obj.is_vfile && vm_commit(base, len, 3)) {
                if (off < obj.vdata.size()) memcpy((void*)base, obj.vdata.data() + off, std::min<u64>(len, obj.vdata.size() - off));
                vm_commit(base, len, prot);
            }
            if (sparse) {
                if (!load_sparse(obj.h, base, len, off, prot, write_back)) return L_ENOMEM;
            } else if (obj.h != INVALID_HANDLE_VALUE) {
                if (!vm_commit(base, len, 3)) return L_ENOMEM;
                memset((void*)base, 0, len);
                file_at(obj.h, false, base, len, off);
                if (write_back) add_file_map(obj.h, base, len, off);
                vm_commit(base, len, prot);
            }
        }
        record_vma(base, base + len, prot, name, anon ? VMA_ANON : shared ? VMA_SHARED : VMA_FILE, anon ? 0 : a5, name_ino);
        if (!anon) kept_note_map(name, base, len, a5, prot);
        return (long long)base;
    }
    case 10: { // mprotect
        u64 len = (a1 + 0xFFF) & ~0xFFFull;
        drop_code_range(a0, a0 + len);
        remove_lazy_range(a0, a0 + len);
        if (!(a2 & 1)) writeback(a0, a0 + len); // not readable later
        protect_file_views(a0, a0 + len, a2);
        protect_vma(a0, a0 + len, a2);
        if (a2 != 0 && len >= lazy_min() && has_reserved(a0, a0 + len)) { // what is in use changes now, the rest is committed on first use
            for_regions(a0, a0 + len, [&](u64 s, u64 e, const MEMORY_BASIC_INFORMATION& mi) {
                if (mi.State == MEM_COMMIT) vm_commit(s, e - s, a2);
            });
            reserve_free(a0, a0 + len);
            add_lazy_region(a0, a0 + len, a2);
            return 0;
        }
        if (!a2 && len >= WATCH_MIN) drop_unwritten(a0, a0 + len);
        MEMORY_BASIC_INFORMATION mi;
        if (a2 && len >= 0x10000 && VirtualQuery((void*)a0, &mi, sizeof mi) && mi.State == MEM_RESERVE && (u64)mi.BaseAddress + mi.RegionSize >= a0 + len) carve(a0, a0 + len);
        return vm_commit(a0, len, a2) ? 0 : L_ENOMEM;
    }
    case 11: return guest_munmap(a0, a1);
    case 12: { // brk
        std::lock_guard<std::mutex> lk(g_vm_mu);
        if (!g_brk_base) {
            g_brk_base = (u64)VirtualAlloc((void*)0x0000555580000000ull, 64 << 20, MEM_RESERVE, PAGE_NOACCESS);
            if (!g_brk_base) g_brk_base = (u64)VirtualAlloc(nullptr, 64 << 20, MEM_RESERVE, PAGE_NOACCESS);
            g_brk_cur = g_brk_base;
        }
        if (a0 == 0 || a0 < g_brk_base || a0 > g_brk_base + (64 << 20)) return (long long)g_brk_cur;
        u64 old_pg = (g_brk_cur + 0xFFF) & ~0xFFFull;
        u64 new_pg = (a0 + 0xFFF) & ~0xFFFull;
        if (new_pg > old_pg) VirtualAlloc((void*)old_pg, new_pg - old_pg, MEM_COMMIT, PAGE_READWRITE);
        g_brk_cur = a0;
        return (long long)g_brk_cur;
    }
    case 13: { // rt_sigaction
        int sig = (int)a0;
        if (sig < 1 || sig > 64) return L_EINVAL;
        std::lock_guard<std::mutex> lk(g_sig_mu);
        if (a2) memcpy((void*)a2, &g_sigactions[sig], sizeof(GuestSigAction));
        if (a1) memcpy(&g_sigactions[sig], (const void*)a1, sizeof(GuestSigAction));
        return 0;
    }
    case 14: { // rt_sigprocmask
        if (a2) *(u64*)a2 = c->sigmask;
        if (a1) {
            u64 set = *(const u64*)a1;
            if (a0 == 0) c->sigmask |= set;       // SIG_BLOCK
            else if (a0 == 1) c->sigmask &= ~set; // SIG_UNBLOCK
            else if (a0 == 2) c->sigmask = set;   // SIG_SETMASK
        }
        return 0;
    }
    case 16: return L_ENOTTY; // ioctl
    case 17: { // pread64
        FdObj obj;
        { std::lock_guard<std::mutex> lk(g_fd_mu); auto it = g_fds.find((int)a0); if (it == g_fds.end()) return L_EBADF; obj = it->second; }
        if (obj.h == INVALID_HANDLE_VALUE) return L_EBADF;
        OVERLAPPED ov{};
        ov.Offset = (DWORD)a3;
        ov.OffsetHigh = (DWORD)(a3 >> 32);
        DWORD got = 0;
        if (!ReadFile(obj.h, (void*)a1, (DWORD)a2, &got, &ov)) return 0;
        return got;
    }
    case 20: { // writev
        FdObj obj;
        bool is_log = false;
        { std::lock_guard<std::mutex> lk(g_fd_mu); auto it = g_fds.find((int)a0); if (it != g_fds.end()) is_log = it->second.is_logd; }
        struct iov { u64 base, len; };
        if (is_log) {
            fprintf(stderr, "[logd]");
            for (u64 i = 0; i < a2; i++) {
                const u8* s = (const u8*)((iov*)a1)[i].base;
                size_t n = (size_t)((iov*)a1)[i].len;
                if (i >= 2 && s && n > 0 && s[0] >= 0x20 && s[0] < 0x7F) {
                    while (n > 0 && (s[n - 1] == 0 || s[n - 1] == '\n')) n--;
                    fprintf(stderr, " %.*s", (int)n, (const char*)s);
                }
            }
            fprintf(stderr, "\n");
            fflush(stderr);
            if (g_sh->logd_up) write_log((const u64*)a1, a2);
            long long tot = 0;
            for (u64 i = 0; i < a2; i++) tot += (long long)((iov*)a1)[i].len;
            return tot;
        }
        long long tot = 0;
        for (u64 i = 0; i < a2; i++) {
            long long r = sys(c, 1, a0, ((iov*)a1)[i].base, ((iov*)a1)[i].len, 0, 0, 0);
            if (r < 0) return tot ? tot : r;
            tot += r;
        }
        return tot;
    }
    case 21: { // access
        LinuxStat64 st;
        return fill_stat((const char*)a0, true, &st) ? 0 : L_ENOENT;
    }
    case 24: SwitchToThread(); return 0; // sched_yield
    case 25: return guest_mremap(a0, a1, a2, a3, a4);
    case 26: { // msync (ART uses msync == -ENOMEM to probe free low-4G address space)
        MEMORY_BASIC_INFORMATION mi{};
        if (!VirtualQuery((void*)a0, &mi, sizeof mi) || mi.State == MEM_FREE) return L_ENOMEM;
        writeback(a0, a0 + a1);
        return 0;
    }
    case 28: // madvise
        if (a0 & 0xFFF) return L_EINVAL;
        if (a2 == 4) zero_anonymous(a0, a0 + ((a1 + 0xFFF) & ~0xFFFull)); // MADV_DONTNEED
        return 0;
    case 32: case 33: case 292: { // dup, dup2, dup3
        std::lock_guard<std::mutex> lk(g_fd_mu);
        auto it = g_fds.find((int)a0);
        if (it == g_fds.end()) return L_EBADF;
        FdObj copy = it->second;
        if (!copy.is_std && copy.h != INVALID_HANDLE_VALUE)
            DuplicateHandle(GetCurrentProcess(), copy.h, GetCurrentProcess(), &copy.h, 0, FALSE, DUPLICATE_SAME_ACCESS);
        if (nr == 32) return alloc_fd_locked(std::move(copy));
        int dst = (int)a1;
        if (dst == (int)a0) return dst;
        if (g_fds.count(dst) && !g_fds[dst].is_std && g_fds[dst].h != INVALID_HANDLE_VALUE) CloseHandle(g_fds[dst].h);
        g_fds[dst] = std::move(copy);
        return dst;
    }
    case 35: { // nanosleep
        if (a0) {
            auto* ts = (const i64*)a0;
            DWORD ms = (DWORD)(ts[0] * 1000 + ts[1] / 1000000);
            Sleep(ms);
        }
        return 0;
    }
    case 39: return (long long)g_pid; // getpid
    case 41: { // socket (capture AF_UNIX logd sockets so ART/Berberis fatal logs print to stderr)
        if (a0 == 1) { // AF_UNIX
            FdObj obj; obj.guest_path = "socket:unix"; obj.is_logd = true; obj.nonblock = (a1 & 04000) != 0; obj.cloexec = (a1 & 02000000) != 0;
            std::lock_guard<std::mutex> lk(g_fd_mu);
            return alloc_fd_locked(std::move(obj));
        }
        return L_ENOSYS;
    }
    case 42: return 0; // connect (accept logdw)
    case 56: { // clone
        u64 flags = a0, child_stack = a1, ptid = a2, ctid = a3, tls = a4;
        if (!(flags & 0x00010000)) return L_ENOSYS; // CLONE_THREAD required here (fork is multi-process)
        Ctx* child = alloc_ctx();
        memcpy(child->gpr, c->gpr, sizeof child->gpr);
        child->rflags = c->rflags;
        child->gpr[0] = 0; // child returns 0
        if (child_stack) child->gpr[4] = child_stack;
        child->fs_base = (flags & 0x00080000) ? tls : c->fs_base; // CLONE_SETTLS
        child->gs_base = c->gs_base;
        child->sigmask = c->sigmask;
        child->tid = (u64)InterlockedIncrement(&g_sh->next_id);
        memcpy((void*)child->xsave_ptr, (void*)c->xsave_ptr, 0x1000);
        if ((flags & 0x00100000) && ptid) *(u32*)ptid = (u32)child->tid; // CLONE_PARENT_SETTID; no address is no error
        if ((flags & 0x01000000) && ctid) *(u32*)ctid = (u32)child->tid; // CLONE_CHILD_SETTID
        if (flags & 0x00200000) child->clear_child_tid = ctid; // CLONE_CHILD_CLEARTID
        auto* ts = new ThreadStart{child, c->next_rip};
        DWORD winid = 0;
        HANDLE th = CreateThread(nullptr, 0, guest_thread_entry, ts, CREATE_SUSPENDED, &winid);
        if (!th) { delete ts; free_ctx(child); return L_EAGAIN; }
        long long tid = (long long)child->tid; // the thread may be gone once it runs
        memcpy(child->comm, c->comm, sizeof child->comm);
        register_thread(child, winid);
        child->thread = th;
        publish_ctx(child);
        ResumeThread(th);
        return tid;
    }
    case 63: { // uname
        struct Uts { char s[65], n[65], r[65], v[65], m[65], d[65]; };
        auto* u = (Uts*)a0;
        memset(u, 0, sizeof *u);
        strcpy(u->s, "Linux");
        strcpy(u->n, "localhost");
        static const bool android = GetFileAttributesA(guest_to_host("/system/bin").c_str()) != INVALID_FILE_ATTRIBUTES;
        strcpy(u->r, android ? "6.6.30-android16-wkernel" : "6.6.30-x86dbt");
        strcpy(u->v, "#1 SMP PREEMPT");
        strcpy(u->m, "x86_64");
        strcpy(u->d, "localdomain");
        return 0;
    }
    case 72: { // fcntl
        if (a1 == 1) return 0; // F_GETFD
        if (a1 == 2) return 0; // F_SETFD
        if (a1 == 3) return 0; // F_GETFL
        if (a1 == 4) return 0; // F_SETFL
        if (a1 == 0 || a1 == 1030) { // F_DUPFD / F_DUPFD_CLOEXEC
            std::lock_guard<std::mutex> lk(g_fd_mu);
            auto it = g_fds.find((int)a0);
            if (it == g_fds.end()) return L_EBADF;
            FdObj copy = it->second;
            if (!copy.is_std && copy.h != INVALID_HANDLE_VALUE)
                DuplicateHandle(GetCurrentProcess(), copy.h, GetCurrentProcess(), &copy.h, 0, FALSE, DUPLICATE_SAME_ACCESS);
            return alloc_fd_locked(std::move(copy), (int)a2);
        }
        return 0;
    }
    case 77: { // ftruncate
        std::lock_guard<std::mutex> lk(g_fd_mu);
        auto it = g_fds.find((int)a0);
        if (it == g_fds.end()) return L_EBADF;
        if (it->second.is_memfd) {
            u64 msz = (a1 + 0xFFFF) & ~0xFFFFull;
            if (msz == 0) msz = 0x10000;
            if (it->second.section != INVALID_HANDLE_VALUE) CloseHandle(it->second.section);
            it->second.section = CreateFileMappingA(INVALID_HANDLE_VALUE, nullptr, PAGE_EXECUTE_READWRITE,
                                                    (DWORD)(msz >> 32), (DWORD)msz, nullptr);
            if (!it->second.section) return L_ENOMEM;
            it->second.memfd_size = a1;
            return 0;
        }
        return 0;
    }
    case 79: { // getcwd
        if (a1 < g_cwd.size() + 1) return -34;
        memcpy((void*)a0, g_cwd.c_str(), g_cwd.size() + 1);
        return (long long)g_cwd.size() + 1;
    }
    case 80: { // chdir
        std::string np = resolve_guest_path((const char*)a0, true);
        g_cwd = np;
        return 0;
    }
    case 89: { // readlink
        std::string gp = normalize_guest_path((const char*)a0);
        std::string target;
        if (gp == "/proc/self/exe") {
            target = g_exe_guest_path;
        } else if (gp.rfind("/proc/self/fd/", 0) == 0) {
            int fd = atoi(gp.c_str() + 14);
            std::lock_guard<std::mutex> lk(g_fd_mu);
            auto it = g_fds.find(fd);
            if (it == g_fds.end()) return L_ENOENT;
            target = it->second.guest_path;
        } else {
            if (!g_symlinks.get(gp, &target)) return L_ENOENT;
        }
        size_t n = std::min<size_t>(target.size(), (size_t)a2);
        memcpy((void*)a1, target.data(), n);
        return (long long)n;
    }
    case 96: { // gettimeofday
        if (a0) {
            FILETIME ft; GetSystemTimePreciseAsFileTime(&ft);
            u64 t = (((u64)ft.dwHighDateTime << 32) | ft.dwLowDateTime) - 116444736000000000ull;
            ((u64*)a0)[0] = t / 10000000;
            ((u64*)a0)[1] = (t % 10000000) / 10;
        }
        return 0;
    }
    case 97: { // getrlimit
        if (a1) { ((u64*)a1)[0] = 8 << 20; ((u64*)a1)[1] = ~0ull; }
        return 0;
    }
    case 102: case 104: case 107: case 108: return 0; // get[e]uid/gid
    case 110: return 1; // getppid
    case 131: { // sigaltstack
        if (a1) {
            auto* old = (LinuxStackT*)a1;
            old->ss_sp = c->altstack_sp;
            old->ss_flags = (i32)c->altstack_flags;
            old->ss_size = c->altstack_size;
        }
        if (a0) {
            auto* ss = (const LinuxStackT*)a0;
            c->altstack_sp = ss->ss_sp;
            c->altstack_flags = (u32)ss->ss_flags;
            c->altstack_size = ss->ss_size;
        }
        return 0;
    }
    case 137: case 138: { // statfs / fstatfs
        u64* sf = (u64*)a1;
        memset(sf, 0, 120);
        sf[0] = nr == 137 && !strncmp((const char*)a0, "/sys/fs/selinux", 15) ? 0xF97CFF8C : nr == 137 && !strncmp((const char*)a0, "/sys/fs/bpf", 11) ? 0xCAFE4A11 : 0xEF53; // SELINUX_MAGIC, BPF_FS_MAGIC, EXT4_SUPER_MAGIC
        sf[1] = 4096;     // f_bsize
        ULARGE_INTEGER avail{}, total{}; // apt looks at this before it installs
        GetDiskFreeSpaceExA(g_rootfs.empty() ? nullptr : g_rootfs.c_str(), &avail, &total, nullptr);
        sf[2] = total.QuadPart / 4096;         // f_blocks
        sf[3] = sf[4] = avail.QuadPart / 4096; // f_bfree, f_bavail
        sf[5] = 100000;   // f_files
        sf[6] = 50000;    // f_ffree
        sf[8] = 255;      // f_namelen
        sf[9] = 4096;     // f_frsize
        return 0;
    }
    case 140: return 20; // getpriority
    case 141: return 0;  // setpriority
    case 143: if (a1) *(u32*)a1 = 0; return 0; // sched_getparam
    case 145: return 0; // sched_getscheduler (SCHED_OTHER)
    case 157: // prctl
        if (a0 == 55 || a0 == 56) return L_EINVAL; // PR_SET/GET_TAGGED_ADDR_CTRL: no TBI/MTE on x86_64
        return 0;
    case 158: // arch_prctl
        switch (a0) {
        case 0x1001: c->gs_base = a1; TlsSetValue(g_tls_gs_slot, (LPVOID)a1); return 0;
        case 0x1002: c->fs_base = a1; TlsSetValue(g_tls_fs_slot, (LPVOID)a1); return 0;
        case 0x1003: *(u64*)a1 = c->fs_base; return 0;
        case 0x1004: *(u64*)a1 = c->gs_base; return 0;
        }
        return L_EINVAL;
    case 186: return (long long)c->tid; // gettid
    case 202: { // futex
        u32* uaddr = (u32*)a0;
        int op = (int)(a1 & 0x7F);
        bool is_realtime = (a1 & 0x100) != 0; // FUTEX_CLOCK_REALTIME
        u32 val = (u32)a2;
        if (op == 0 || op == 9) { // FUTEX_WAIT (relative) / FUTEX_WAIT_BITSET (absolute)
            DWORD timeout = futex_timeout(op, is_realtime, a3);
            FineClock fine(timeout);
            if (!WaitOnAddress(uaddr, &val, 4, timeout)) {
                return (GetLastError() == ERROR_TIMEOUT) ? -110 : L_EAGAIN;
            }
            return 0;
        }
        if (op == 1 || op == 10) { // FUTEX_WAKE / FUTEX_WAKE_BITSET
            if (val <= 1) WakeByAddressSingle(uaddr);
            else WakeByAddressAll(uaddr);
            return (long long)val;
        }
        if (op == 3 || op == 4) { // FUTEX_REQUEUE / FUTEX_CMP_REQUEUE
            if (op == 4 && *(volatile u32*)uaddr != (u32)a5) return L_EAGAIN;
            WakeByAddressAll(uaddr);
            if (a4) WakeByAddressAll((void*)a4);
            return (long long)val;
        }
        if (op == 6 || op == 8 || op == 13) { // FUTEX_LOCK_PI, _TRYLOCK_PI, _LOCK_PI2: the word is the owner's tid, the top bit says that others wait
            const u32 WAITERS = 0x80000000u, TID = 0x3FFFFFFFu;
            bool own_process = (a1 & 0x80) != 0, waited = false;
            for (;;) {
                u32 v = *(volatile u32*)uaddr;
                if (!(v & TID)) { // free; whoever waited cannot know if there are more, so the unlock has to ask us
                    if (InterlockedCompareExchange(uaddr, (u32)c->tid | (v & WAITERS) | (waited ? WAITERS : 0), v) == v) return 0;
                    continue;
                }
                if ((v & TID) == (u32)c->tid) return -35; // EDEADLK
                if (op == 8) return L_EAGAIN;
                DWORD left = futex_timeout(9, op == 6 || is_realtime, a3);
                if (!left) return -110;
                if (!(v & WAITERS) && InterlockedCompareExchange(uaddr, v | WAITERS, v) != v) continue;
                v |= WAITERS;
                waited = true;
                left = std::min<DWORD>(left, own_process ? 1000 : 5); // WaitOnAddress knows nothing of other processes
                FineClock fine(left);
                WaitOnAddress(uaddr, &v, 4, left);
            }
        }
        if (op == 7) { // FUTEX_UNLOCK_PI
            if ((*(volatile u32*)uaddr & 0x3FFFFFFFu) != (u32)c->tid) return -1;
            InterlockedExchange(uaddr, 0);
            WakeByAddressAll(uaddr);
            return 0;
        }
        return L_ENOSYS;
    }
    case 217: { // getdents64
        std::lock_guard<std::mutex> lk(g_fd_mu);
        auto it = g_fds.find((int)a0);
        if (it == g_fds.end() || !it->second.is_dir) return L_ENOTDIR;
        u8* out = (u8*)a1;
        size_t pos = 0, cap = (size_t)a2;
        while (it->second.dir_pos < it->second.dir_entries.size()) {
            const std::string& name = it->second.dir_entries[it->second.dir_pos];
            size_t reclen = (19 + name.size() + 1 + 7) & ~7ull;
            if (pos + reclen > cap) break;
            *(u64*)(out + pos) = fnv1a(name);
            *(i64*)(out + pos + 8) = (i64)(it->second.dir_pos + 1);
            *(u16*)(out + pos + 16) = (u16)reclen;
            out[pos + 18] = 0; // DT_UNKNOWN
            memcpy(out + pos + 19, name.c_str(), name.size() + 1);
            pos += reclen;
            it->second.dir_pos++;
        }
        return (long long)pos;
    }
    case 218: c->clear_child_tid = a0; return (long long)c->tid; // set_tid_address
    case 228: { // clock_gettime
        u64* ts = (u64*)a1;
        if (a0 == 2 || a0 == 3 || (i32)a0 < 0) {
            i64 ns = cpu_clock((i32)a0);
            if (ns < 0) return -22;
            ts[0] = (u64)ns / 1000000000; ts[1] = (u64)ns % 1000000000;
        } else if (a0 == 0 || a0 == 5) { // CLOCK_REALTIME and its coarse twin
            FILETIME ft; GetSystemTimePreciseAsFileTime(&ft);
            u64 t = (((u64)ft.dwHighDateTime << 32) | ft.dwLowDateTime) - 116444736000000000ull;
            ts[0] = t / 10000000; ts[1] = (t % 10000000) * 100;
        } else {
            static LARGE_INTEGER f;
            if (!f.QuadPart) QueryPerformanceFrequency(&f);
            LARGE_INTEGER cnt; QueryPerformanceCounter(&cnt);
            ts[0] = cnt.QuadPart / f.QuadPart;
            ts[1] = (cnt.QuadPart % f.QuadPart) * 1000000000ull / f.QuadPart;
        }
        return 0;
    }
    case 231: // exit_group
        fflush(stdout);
        print_stats();
        ExitProcess((UINT)a0);
    case 257: return handle_openat((int)a0, (const char*)a1, a2, a3); // openat
    case 262: { // newfstatat
        std::string p((const char*)a1 ? (const char*)a1 : "");
        if ((a3 & 0x1000) && p.empty()) return sys(c, 5, a0, a2, 0, 0, 0, 0); // AT_EMPTY_PATH
        if (!p.empty() && p[0] != '/' && (int)a0 != -100) {
            std::lock_guard<std::mutex> lk(g_fd_mu);
            auto it = g_fds.find((int)a0);
            if (it == g_fds.end()) return L_EBADF;
            p = it->second.guest_path + "/" + p;
        }
        bool follow = !(a3 & 0x100); // AT_SYMLINK_NOFOLLOW
        return fill_stat(p, follow, (LinuxStat64*)a2) ? 0 : L_ENOENT;
    }
    case 267: { // readlinkat
        std::string p((const char*)a1 ? (const char*)a1 : "");
        if (p == "/proc/self/exe") {
            // handled below if needed
        }
        return sys(c, 89, (u64)p.c_str(), a2, a3, 0, 0, 0);
    }
    case 269: case 439: { // faccessat / faccessat2
        LinuxStat64 st;
        return fill_stat((const char*)a1, true, &st) ? 0 : L_ENOENT;
    }
    case 273: return 0; // set_robust_list
    case 302: // prlimit64
        if (a3) { ((u64*)a3)[0] = 8 << 20; ((u64*)a3)[1] = ~0ull; }
        return 0;
    case 318: { // getrandom
        random_bytes((void*)a0, (size_t)a1);
        return (long long)a1;
    }
    case 319: { // memfd_create
        if (a1 & 0xffffffff & ~(a1 & 4 ? 0xfc00001full : 0x1bull)) return L_EINVAL;
        std::string name((const char*)a0 ? (const char*)a0 : "memfd");
        FdObj obj;
        obj.guest_path = "/memfd:" + name;
        obj.is_memfd = true;
        obj.id = new_shared_key();
        obj.cloexec = (a1 & 1) != 0;
        if (!(a1 & 2)) seal_memfd(obj.id, 1); // no MFD_ALLOW_SEALING
        std::lock_guard<std::mutex> lk(g_fd_mu);
        return alloc_fd_locked(std::move(obj));
    }
    case 324: // membarrier: programs leave out barriers of their own and rely on this one
        if (!a0) return 0x7F; // the commands there are
        if (a1 || (a0 & (a0 - 1)) || a0 > 64) return L_EINVAL;
        if (a0 & (1 | 2 | 8 | 32)) FlushProcessWriteBuffers(); // the others only register
        return 0;
    case 332: { // statx
        LinuxStat64 st;
        std::string p((const char*)a1 ? (const char*)a1 : "");
        if (!fill_stat(p, !(a2 & 0x100), &st)) return L_ENOENT;
        u8* sx = (u8*)a4;
        memset(sx, 0, 256);
        *(u32*)(sx + 0)  = 0x7FF; // stx_mask
        *(u32*)(sx + 4)  = 4096;  // stx_blksize
        *(u32*)(sx + 16) = (u32)st.st_nlink;
        *(u16*)(sx + 28) = (u16)st.st_mode;
        *(u64*)(sx + 32) = st.st_ino;
        *(u64*)(sx + 40) = (u64)st.st_size;
        *(u64*)(sx + 48) = (u64)st.st_blocks;
        return 0;
    }
    case 334: return L_ENOSYS; // rseq (bionic handles ENOSYS cleanly)
    default: {
        static std::mutex mu;
        static std::unordered_set<u64> seen;
        std::lock_guard<std::mutex> lk(mu);
        static const bool tell = g_trace || getenv("X86DBT_MISSING");
        if (seen.insert(nr).second && tell)
            fprintf(stderr, "[dbt] unimplemented syscall %llu (%llx, %llx, %llx) in %s\n", (unsigned long long)nr, (unsigned long long)a0, (unsigned long long)a1, (unsigned long long)a2, c->comm);
        return L_ENOSYS;
    }
    }
}

static u64 dispatch_inner(Ctx* c);
extern "C" u64 dispatch(Ctx* c) {
    st_exits[c->kind]++;
    if (c->kind == K_DIRECT) {
        auto* d = (DirectData*)TlsGetValue(g_tls_s3_slot);
        c->next_rip = *(volatile u64*)&d->next;
        c->site = d->site ? (u64)d + (i64)d->site : 0;
        c->direct = d;
    }
    c->in_code.store(0); // from here on nothing of the block is looked at
    return into_code(c, dispatch_inner(c));
}
static u64 dispatch_inner(Ctx* c) {
    switch (c->kind) {
    case K_DIRECT: {
        if (!c->site) return lookup_or_translate(c->next_rip);
        return lookup_and_link(c->next_rip, [&](u64 h) {
            if (c->code_epoch != g_code_epoch || c->direct->next != c->next_rip) return;
            patch_rel32((u8*)c->site, h);
            st_links++;
        });
    }
    case K_INDIRECT: {
        c->site = (u64)TlsGetValue(g_tls_s3_slot);
        u64 g = c->next_rip;
        if (!c->site) {
            u64 h = lookup_or_translate(g);
            AcquireSRWLockShared(&g_xlate_lock);
            if (g_blocks.find(g) == h) table_entry(g) = h;
            ReleaseSRWLockShared(&g_xlate_lock);
            return h;
        }
        { // Mostly it is known and the site has all it can have: then other threads need not wait.
            AcquireSRWLockShared(&g_xlate_lock);
            u64 h = 0;
            if (c->code_epoch == g_code_epoch && (h = g_blocks.find(g))) {
                auto* ps = reinterpret_cast<PicSite*>(c->site);
                bool full = ps->count == ps->max_slots;
                for (int k = 0; k < ps->count; k++) full &= ps->get(k) && ps->get(k) != g;
                if (!full) full = ps->narrow && ps->others >= 8 && !kept_end(g) && !g_code_lines.count(g & ~0xFFFull);
                if (full) table_entry(g) = h; else h = 0;
            }
            ReleaseSRWLockShared(&g_xlate_lock);
            if (h) { t_wanted = g; return h; }
        }
        return lookup_and_link(g, [&](u64 h) {
            if (c->code_epoch != g_code_epoch) return;
            auto* ps = reinterpret_cast<PicSite*>(c->site);
            bool dup = false, emptied = false;
            for (int k = 0; k < ps->count; k++) {
                u64 existing = ps->get(k);
                if (existing == g) { dup = true; break; }
                emptied |= !existing;
            }
            if (ps->narrow && !kept_end(g) && !g_code_lines.count(g & ~0xFFFull)) { // what translates it, not a translation: that is mostly for once
                dup = true;
                ps->no_slot();
            }
            if (!dup && ps->max_slots) {
                int slot = -1;
                if (emptied) g_page_pics.each(g & ~0xFFFull, [&](const PicUse& u) { if (u.site == ps && u.off == (g & 0xFFF)) slot = u.slot; }); // it had this target
                bool had = slot >= 0;
                if (!had && ps->count < ps->max_slots) slot = ps->count;
                if (slot >= 0 && patch_rel32(ps->base + ps->rel[slot], h)) {
                    if (!had) { ps->count++; g_page_pics.add(g & ~0xFFFull, {ps, (u16)(g & 0xFFF), (u8)slot}); }
                    ps->set(slot, g);
                    st_links++;
                } else ps->no_slot(); // one is empty, but it was for another target
            }
            table_entry(g) = h;
        });
    }
    case K_SYSCALL: {
        st_syscalls++;
        u64* r = c->gpr;
        if (r[0] == 15) { // rt_sigreturn
            u64 back = do_rt_sigreturn(c);
            u64 h = take_signal(c);
            return h ? h : back;
        }
        u64 nr = r[0];
        static const bool show = getenv("X86DBT_SEGV") != nullptr;
        if (show && ((nr == 234 || nr == 297) ? r[2] : (nr == 200 || nr == 62 || nr == 129) ? r[6] : 0) == 6) { c->fault_rip = c->next_rip; c->fault_addr = 0; show_crash(c); } // abort()
        static const char* const slow = getenv("X86DBT_SLOW"); // tells of system calls that take the processor so many ms, and every 2 s of all
        LARGE_INTEGER t0;
        if (slow) QueryPerformanceCounter(&t0);
        std::string opened = slow && nr == 257 && r[6] ? (const char*)r[6] : "";
        long long* noted = nullptr;
        if (show) {
            if (!trail()) trail() = new Trail{};
            noted = trail()->call[trail()->n++ % 40];
            const u64 now[] = {nr, r[7], r[6], r[2], r[10], r[8], r[9]};
            for (int i = 0; i < 7; i++) noted[i] = (long long)now[i];
        }
        long long ret = sys(c, nr, r[7], r[6], r[2], r[10], r[8], r[9]);
        if (noted) noted[7] = ret;
        if (slow && nr != 202 && nr != 232 && nr != 281 && nr != 16 && nr != 230 && nr != 7 && nr != 271 && nr != 61) {
            static std::atomic<i64> all[512], times[512], said{0};
            LARGE_INTEGER t1;
            QueryPerformanceCounter(&t1);
            double ms = qpc_ms(t1.QuadPart - t0.QuadPart);
            if (nr < 512) { all[nr] += t1.QuadPart - t0.QuadPart; times[nr]++; }
            if (ms >= atof(slow)) fprintf(stderr, "[slow] %s %llu: %.1f ms, call %llu (%llx %llx %llx %llx) = %llx %s\n", g_comm, (unsigned long long)c->tid, ms, (unsigned long long)nr, (unsigned long long)r[7], (unsigned long long)r[6], (unsigned long long)r[2], (unsigned long long)r[10], ret, opened.c_str());
            if (opened.size() > 5 && !opened.compare(opened.size() - 5, 5, "/maps")) fprintf(stderr, "[slow] %s %llu: %.1f ms for %s from %llx\n", g_comm, (unsigned long long)c->tid, ms, opened.c_str(), (unsigned long long)c->next_rip);
            i64 was = said, now = (i64)GetTickCount64();
            if (now - was > 2000 && said.compare_exchange_strong(was, now)) { std::string s; char b[60]; for (int i = 0; i < 512; i++) if (double x = qpc_ms(all[i]); x > 20) { snprintf(b, sizeof b, " %d: %.0f ms/%lld", i, x, (long long)times[i]); s += b; } fprintf(stderr, "[slow] %s all:%s\n", g_comm, s.c_str()); }
        }
        if (ret == EXEC_DONE) return lookup_or_translate(c->next_rip);
        r[0] = (u64)ret;
        r[1] = c->next_rip;
        r[11] = c->rflags;
        // A futex wait starts over only if it has no relative time limit.
        if (ret == -4 && (nr == 0 || nr == 1 || nr == 19 || nr == 20 || nr == 61 || (nr == 202 && (!r[10] || (r[6] & 0x7F) == 9)))) {
            // Interrupted: go again unless a handler without SA_RESTART runs.
            u64 p = deliverable(c);
            int sig = p ? (int)_tzcnt_u64(p) + 1 : 0;
            if (!sig || g_sigactions[sig].handler <= 1 || (g_sigactions[sig].flags & 0x10000000)) { r[0] = nr; c->next_rip -= 2; }
        }
        if (u64 h = take_signal(c)) return h;
        if (ret == -4 && (nr == 130 || nr == 34)) { // sigsuspend, pause: another thread took the signal
            if (c->has_saved_mask) c->sigmask = c->saved_mask;
            c->has_saved_mask = false;
            r[0] = nr;
            c->next_rip -= 2;
        }
        return lookup_or_translate(c->next_rip);
    }
    case K_SIGDELIVER:
        if (static const bool show_it = getenv("X86DBT_SEGV") != nullptr; show_it && (c->pending_sig == 4 || c->pending_sig == 8 || (c->pending_sig == 11 && (c->fault_addr >= 0x10000 || atoi(getenv("X86DBT_SEGV")) > 1)))) show_crash(c);
        return deliver_signal_frame(c, (int)c->pending_sig, c->fault_addr, c->fault_rip, c->fault_err, 0);
    case K_HOOK: return kept_enter(c);
    case K_STORE: { // see g_code_filter; goes on with the instruction itself, which may be an exception all the same
        u64 at = (u64)TlsGetValue(g_tls_s3_slot), page = at & ~0xFFFull;
        t_wanted = c->next_rip;
        AcquireSRWLockExclusive(&g_xlate_lock);
        bool code = g_translated_pages.count(page), done = false;
        u8 len = 0;
        if (code) if (auto w = g_code_writers.find(c->next_rip); w != g_code_writers.end() && (done = store_to_code(c, at, w->second))) len = w->second.len;
        ReleaseSRWLockExclusive(&g_xlate_lock);
        if (done) {
            t_wanted += len;
            return c->site + len; // it was copied as it is
        }
        if (code) invalidate_code_page(page, true);
        return c->site;
    }
    case K_ASYNC: {
        u64 h = take_signal(c);
        return h ? h : lookup_or_translate(c->next_rip);
    }
    case K_FAULT: { // int3, ud2, hlt: how a program gives up, or hands over to its own crash reporter
        u64 at = c->next_rip;
        bool trap = *(u8*)at == 0xCC, hlt = *(u8*)at == 0xF4, ud2 = !trap && !hlt; // or no instruction at all
        if (SimpleVma v; ud2 && *(u8*)at != 0x0F && find_vma(at, &v) && !(v.prot & 4)) { // data, which a real processor would not run
            c->fault_code = 2; // SEGV_ACCERR
            fprintf(stderr, "[dbt] %s jumped to %llx, which is not code (%s)\n", g_comm, (unsigned long long)at, v.label.c_str());
            if (getenv("X86DBT_SEGV")) { c->fault_rip = c->fault_addr = at; show_crash(c); }
            return deliver_signal_frame(c, 11, at, at, 0x15, 0);
        }
        if (const char* e = getenv("X86DBT_SEGV"); e && atoi(e) > 1) { u64 was = c->fault_rip; c->fault_rip = at; show_crash(c); c->fault_rip = was; }
        c->fault_code = trap ? 0x80 : ud2 ? 2 : 0x80; // SI_KERNEL, ILL_ILLOPN, SI_KERNEL
        return deliver_signal_frame(c, trap ? 5 : ud2 ? 4 : 11, ud2 ? at : 0, at + trap, 0, 0);
    }
    default:
        die("unknown way out of translated code (%llu) at %llx", (unsigned long long)c->kind, (unsigned long long)c->next_rip);
    }
}

// ---- VEH: JIT write-protection invalidation + guest signal delivery ----
static bool find_guest_rip(u64 host_pc, u64* out_guest_rip) {
    AcquireSRWLockShared(&g_xlate_lock);
    if (const BlockHead* b = block_at(host_pc)) {
        u64 off = host_pc - b->host(), g_off = 0;
        for (int i = 0; i < b->insns && b->insn(i).host_off <= off; i++) g_off = b->insn(i).guest_off;
        *out_guest_rip = b->guest + g_off;
        ReleaseSRWLockShared(&g_xlate_lock);
        return true;
    }
    ReleaseSRWLockShared(&g_xlate_lock);
    return false;
}

// The instruction at host_pc wrote to code. If it does that often, it is translated again, see g_code_filter.
static void note_code_writer(u64 host_pc) {
    static const bool off = getenv("X86DBT_STORES") && *getenv("X86DBT_STORES") == '0';
    u64 guest;
    if (off || !find_guest_rip(host_pc, &guest)) return;
    AcquireSRWLockExclusive(&g_xlate_lock);
    bool now = ++g_code_writers[guest].count == CODE_WRITER;
    ReleaseSRWLockExclusive(&g_xlate_lock);
    if (now) drop_code_range(guest, (guest & ~0xFFFull) + 4096);
}

static LONG WINAPI on_fault(EXCEPTION_POINTERS* ep) {
    DWORD code = ep->ExceptionRecord->ExceptionCode;
    if (code < 0x80000000u || code == 0xE06D7363) return EXCEPTION_CONTINUE_SEARCH; // debug output, thread names, C++ in a host library
    u64 host_pc = ep->ContextRecord->Rip;

    // 1. Check JIT / self-modifying code write to a write-protected translated code page
    if (code == EXCEPTION_ACCESS_VIOLATION && ep->ExceptionRecord->ExceptionInformation[0] == 1) {
        u64 addr = ep->ExceptionRecord->ExceptionInformation[1];
        u64 page = addr & ~0xFFFull;
        bool is_code_page = false;
        AcquireSRWLockShared(&g_xlate_lock);
        is_code_page = g_translated_pages.count(page) != 0;
        // Or it was one when this thread wrote to it, and another thread's write has ended that since.
        // Both are looked at under the lock: the page may be translated from again right after.
        MEMORY_BASIC_INFORMATION mi;
        bool writable = !is_code_page && VirtualQuery((void*)page, &mi, sizeof mi) && mi.State == MEM_COMMIT && (mi.Protect & (PAGE_READWRITE | PAGE_WRITECOPY | PAGE_EXECUTE_READWRITE | PAGE_EXECUTE_WRITECOPY));
        ReleaseSRWLockShared(&g_xlate_lock);
        if (writable) return EXCEPTION_CONTINUE_EXECUTION;
        if (is_code_page) {
            invalidate_code_page(page, true);
            note_code_writer(host_pc);
            return EXCEPTION_CONTINUE_EXECUTION;
        }
        if (file_view_fault(addr)) return EXCEPTION_CONTINUE_EXECUTION;
    }

    // Another thread just made it writable, or has it cleared by madvise at this moment.
    if (code == EXCEPTION_ACCESS_VIOLATION && ep->ExceptionRecord->ExceptionInformation[0] < 2 && wait_for_renewal(ep->ExceptionRecord->ExceptionInformation[1], ep->ExceptionRecord->ExceptionInformation[0] == 1)) return EXCEPTION_CONTINUE_EXECUTION;

    // 1b. Demand-page commit for lazy MAP_NORESERVE / large anonymous reservations
    if (code == EXCEPTION_ACCESS_VIOLATION) {
        u64 addr = ep->ExceptionRecord->ExceptionInformation[1];
        u64 lprot = 0, lstart = 0, lend = 0;
        if (lookup_lazy_prot(addr, &lprot, &lstart, &lend)) {
            bool is_write = (ep->ExceptionRecord->ExceptionInformation[0] == 1);
            if (!is_write || (lprot & 2)) {
                u64 page = addr & ~0xFFFull;
                u64 from = std::max(page & ~(LAZY_CHUNK - 1), lstart), to = std::min((page & ~(LAZY_CHUNK - 1)) + LAZY_CHUNK, lend);
                MEMORY_BASIC_INFORMATION mi;
                bool fresh = VirtualQuery((void*)from, &mi, sizeof mi) && mi.State == MEM_RESERVE && (u64)mi.BaseAddress + mi.RegionSize >= to;
                if ((fresh && VirtualAlloc((void*)from, to - from, MEM_COMMIT, win_prot(lprot))) ||
                    VirtualAlloc((void*)page, 4096, MEM_COMMIT, win_prot(lprot))) {
                    return EXCEPTION_CONTINUE_EXECUTION;
                }
            }
        }
    }

    // 2. Guest synchronous signal (SIGSEGV / SIGFPE / SIGILL) inside translated code
    int sig = 0;
    if (code == EXCEPTION_ACCESS_VIOLATION) sig = 11;       // SIGSEGV
    else if (code == EXCEPTION_INT_DIVIDE_BY_ZERO) sig = 8; // SIGFPE
    else if (code == EXCEPTION_ILLEGAL_INSTRUCTION) sig = 4;// SIGILL

    u64 guest_rip = 0;
    if (sig && find_guest_rip(host_pc, &guest_rip)) {
        Ctx* c = reinterpret_cast<Ctx*>(TlsGetValue(g_tls_ctx_slot));
        if (c) {
            c->pending_sig = (u32)sig;
            c->fault_addr = (sig == 11) ? ep->ExceptionRecord->ExceptionInformation[1] : guest_rip;
            c->fault_rip = guest_rip;
            c->fault_err = (sig == 11 && ep->ExceptionRecord->ExceptionInformation[0] == 1) ? 6 : 4;
            c->kind = K_SIGDELIVER;
            c->site = 0;
            c->next_rip = guest_rip;
            // Redirect execution to THUNK (all 16 guest GPRs + RFLAGS are in ContextRecord!)
            ep->ContextRecord->Rip = THUNK;
            return EXCEPTION_CONTINUE_EXECUTION;
        }
    }

    HMODULE mod = nullptr;
    char where[MAX_PATH] = "?";
    GetModuleHandleExA(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT, (LPCSTR)host_pc, &mod);
    if (mod) GetModuleFileNameA(mod, where, sizeof where);
    Ctx* self = (Ctx*)TlsGetValue(g_tls_ctx_slot);
    fprintf(stderr, "[dbt] pid %llu tid %llu: %s+%llx, last Vulkan call %s\n", (unsigned long long)g_pid, (unsigned long long)(self ? self->tid : 0), where, host_pc - (u64)mod, vulkan_name(self ? self->vk_last : 0));
    fprintf(stderr, "[dbt] fatal exception %08lx at host %llx (guest %llx), addr %llx\n",
            code, (unsigned long long)host_pc, (unsigned long long)guest_rip,
            (unsigned long long)ep->ExceptionRecord->ExceptionInformation[1]);
    exit_proc(98 << 8);
}

// ---- ELF loader (ET_EXEC + ET_DYN + PT_INTERP) ----
struct Ehdr { u8 ident[16]; u16 type, machine; u32 version; u64 entry, phoff, shoff; u32 flags; u16 ehsize, phentsize, phnum, shentsize, shnum, shstrndx; };
struct Phdr { u32 type, flags; u64 offset, vaddr, paddr, filesz, memsz, align; };

struct MappedElf {
    u64 entry, bias, phdr_vaddr, phent, phnum, max_end;
    std::string interp;
};

static MappedElf load_elf_file(const std::string& guest_path, u64 default_bias) {
    std::string host_path = guest_to_host(guest_path);
    LinuxStat64 st{};
    stat_by_name(host_path, &st);
    FILE* f = fopen(host_path.c_str(), "rb");
    if (!f) die("cannot open ELF %s", host_path.c_str());
    fseek(f, 0, SEEK_END);
    size_t sz = (size_t)ftell(f);
    fseek(f, 0, SEEK_SET);
    std::vector<u8> img(sz);
    fread(img.data(), 1, sz, f);
    fclose(f);

    auto* eh = (Ehdr*)img.data();
    if (sz < sizeof(Ehdr) || memcmp(eh->ident, "\x7f" "ELF", 4) || eh->machine != 62)
        die("%s: not an x86_64 ELF", host_path.c_str());
    if (eh->type != 2 && eh->type != 3) die("%s: unsupported ELF type %u", host_path.c_str(), eh->type);

    u64 bias = (eh->type == 2) ? 0 : default_bias;
    auto* ph = (Phdr*)(img.data() + eh->phoff);
    MappedElf m{};
    m.bias = bias;
    m.entry = bias + eh->entry;
    m.phent = eh->phentsize;
    m.phnum = eh->phnum;

    u64 lo = ~0ull, hi = 0;
    for (int i = 0; i < eh->phnum; i++) {
        if (ph[i].type == 3 && ph[i].filesz > 0) { // PT_INTERP
            m.interp.assign((const char*)(img.data() + ph[i].offset), (size_t)ph[i].filesz);
            while (!m.interp.empty() && m.interp.back() == '\0') m.interp.pop_back();
        }
        if (ph[i].type == 1) { // PT_LOAD
            u64 s = (bias + ph[i].vaddr) & ~0xFFFull;
            u64 e = (bias + ph[i].vaddr + ph[i].memsz + 0xFFF) & ~0xFFFull;
            lo = std::min(lo, s);
            hi = std::max(hi, e);
            if (ph[i].offset <= eh->phoff && eh->phoff < ph[i].offset + ph[i].filesz)
                m.phdr_vaddr = bias + ph[i].vaddr + (eh->phoff - ph[i].offset);
        }
    }
    if (!m.phdr_vaddr) m.phdr_vaddr = lo + eh->phoff;
    m.max_end = hi;

    u64 rlo = lo & ~0xFFFFull;
    u64 rhi = (hi + 0xFFFF) & ~0xFFFFull;
    if (!VirtualAlloc((void*)rlo, rhi - rlo, MEM_RESERVE, PAGE_NOACCESS))
        die("VirtualAlloc reserve %llx..%llx failed (%lu)", (unsigned long long)rlo, (unsigned long long)rhi, GetLastError());
    for (int i = 0; i < eh->phnum; i++) {
        if (ph[i].type != 1 || ph[i].memsz == 0) continue;
        u64 s = (bias + ph[i].vaddr) & ~0xFFFull;
        u64 e = (bias + ph[i].vaddr + ph[i].memsz + 0xFFF) & ~0xFFFull;
        if (!VirtualAlloc((void*)s, e - s, MEM_COMMIT, PAGE_READWRITE))
            die("VirtualAlloc commit %llx..%llx failed (%lu)", (unsigned long long)s, (unsigned long long)e, GetLastError());
        if (ph[i].filesz > 0)
            memcpy((void*)(bias + ph[i].vaddr), img.data() + ph[i].offset, (size_t)ph[i].filesz);
    }
    for (int i = 0; i < eh->phnum; i++) {
        if (ph[i].type != 1 || ph[i].memsz == 0) continue;
        u64 s = (bias + ph[i].vaddr) & ~0xFFFull;
        u64 e = (bias + ph[i].vaddr + ph[i].memsz + 0xFFF) & ~0xFFFull;
        u64 prot = ((ph[i].flags & 4) ? 1 : 0) | ((ph[i].flags & 2) ? 2 : 0) | ((ph[i].flags & 1) ? 4 : 0);
        DWORD old;
        VirtualProtect((void*)s, e - s, win_prot(prot ? prot : 1), &old);
        u64 file_end = std::min(e, (bias + ph[i].vaddr + ph[i].filesz + 0xFFF) & ~0xFFFull); // then comes .bss
        if (file_end > s) record_vma(s, file_end, prot, guest_path, VMA_FILE, ph[i].offset & ~0xFFFull, st.st_ino);
        if (e > file_end) record_vma(file_end, e, prot, "[anon:.bss]", VMA_ANON);
    }
    return m;
}

// Loads a program and its interpreter, builds the initial stack and points `c` at the start.
static void start_program(Ctx* c, const std::string& guest_path, const std::string& execfn_s,
                          const std::vector<std::string>& args, const std::vector<std::string>& env) {
    g_exe_guest_path = guest_path;
    size_t slash = guest_path.rfind('/');
    snprintf(g_comm, sizeof g_comm, "%s", guest_path.c_str() + (slash == std::string::npos ? 0 : slash + 1));
    g_is_zygote = guest_path.find("app_process") != std::string::npos && std::find(args.begin(), args.end(), "--zygote") != args.end();
    if (const char* only = getenv("X86DBT_TRACE")) g_trace = !strcmp(only, g_comm); // the system calls of one program
    publish_name(args);

    static const u64 VDSO_AT = SIGRET_PAGE + 0x1000, VDSO_LEN = (sizeof VDSO + 0xFFF) & ~0xFFFull;
    if (!VirtualAlloc((void*)SIGRET_PAGE, (size_t)(0x1000 + VDSO_LEN), MEM_RESERVE | MEM_COMMIT, PAGE_EXECUTE_READWRITE))
        die("cannot map sigreturn page (%lu)", GetLastError());
    // mov eax, 15; syscall
    static const u8 sigret_code[] = {0xB8, 0x0F, 0x00, 0x00, 0x00, 0x0F, 0x05};
    memcpy((void*)SIGRET_PAGE, sigret_code, sizeof sigret_code);
    memcpy((void*)VDSO_AT, VDSO, sizeof VDSO);
    DWORD was;
    VirtualProtect((void*)VDSO_AT, (size_t)VDSO_LEN, PAGE_EXECUTE_READ, &was);
    record_vma(VDSO_AT, VDSO_AT + VDSO_LEN, 5, "[vdso]", VMA_FILE);

    MappedElf main_elf = load_elf_file(guest_path, MAIN_PIE_BIAS);
    u64 start_pc = main_elf.entry;
    u64 at_base = 0;
    if (!main_elf.interp.empty()) {
        MappedElf interp_elf = load_elf_file(resolve_guest_path(main_elf.interp, true), INTERP_BIAS);
        start_pc = interp_elf.entry;
        at_base = interp_elf.bias;
    }

    // Initial stack. Without a pager it is committed in full: Windows cannot deliver a fault on a stack that is not there.
    u8* stack = (u8*)VirtualAlloc((void*)(STACK_TOP - g_stack_size), g_stack_size, MEM_RESERVE | (g_paged ? 0 : MEM_COMMIT), PAGE_READWRITE);
    if (stack && g_paged) {
        add_lazy_region((u64)stack, (u64)stack + g_stack_size, 3);
        if (!VirtualAlloc(stack + g_stack_size - 0x20000, 0x20000, MEM_COMMIT, PAGE_READWRITE)) stack = nullptr;
    }
    if (!stack) die("cannot map guest stack (%lu)", GetLastError());
    u8* sp = stack + g_stack_size;
    auto push_str = [&](const char* s) { size_t n = strlen(s) + 1; sp -= n; memcpy(sp, s, n); return (u64)sp; };
    // In this order in memory, without gaps: programs that rename themselves write over it.
    std::vector<u64> av(args.size()), ev(env.size());
    static const char* const machine = "x86_64";
    u64 platform = push_str(machine);
    u64 execfn = push_str(execfn_s.c_str());
    g_env_end = (u64)sp;
    for (size_t i = env.size(); i-- > 0;) ev[i] = push_str(env[i].c_str());
    g_args_end = (u64)sp;
    for (size_t i = args.size(); i-- > 0;) av[i] = push_str(args[i].c_str());
    g_args = (u64)sp;
    publish_args();
    sp -= 16;
    u64 random = (u64)sp;
    random_bytes(sp, 16);
    sp = (u8*)((u64)sp & ~15ull);

    std::vector<u64> w;
    w.push_back(av.size());
    for (u64 a : av) w.push_back(a);
    w.push_back(0);
    for (u64 e : ev) w.push_back(e);
    w.push_back(0);
    int id1[4];
    __cpuid(id1, 1);
    u64 aux[][2] = {
        {3, main_elf.phdr_vaddr}, {4, main_elf.phent}, {5, main_elf.phnum},
        {6, 4096}, {7, at_base}, {9, main_elf.entry},
        {11, g_cred.uid[0]}, {12, g_cred.uid[1]}, {13, g_cred.gid[0]}, {14, g_cred.gid[1]}, {15, platform}, {33, VDSO_AT}, {16, (u32)id1[3]}, {17, 100},
        {23, 0}, {25, random}, {31, execfn}, {0, 0}
    };
    for (auto& a : aux) { w.push_back(a[0]); w.push_back(a[1]); }
    g_auxv.assign((const char*)aux, sizeof aux);
    if (w.size() & 1) w.push_back(0);
    sp -= w.size() * 8;
    memcpy(sp, w.data(), w.size() * 8);

    memset(c->gpr, 0, sizeof c->gpr);
    c->gpr[4] = (u64)sp;
    c->rflags = 0x202;
    c->next_rip = start_pc;
}

int main(int argc, char** argv) {
    if (argc == 5 && !strcmp(argv[1], "--display")) return display_main(argv + 2);
    int argi = 1;
    while (argi < argc) {
        if (!strcmp(argv[argi], "--rootfs") && argi + 1 < argc) { g_rootfs = argv[++argi]; argi++; }
        else if (!strcmp(argv[argi], "--trace")) { g_trace = true; argi++; }
        else if (!strcmp(argv[argi], "--stats")) { g_stats = true; argi++; }
        else if (!strcmp(argv[argi], "--")) { argi++; break; }
        else break;
    }
    if (argi >= argc) die("usage: dbt [--rootfs <dir>] [--trace] [--stats] <x86_64 ELF> [args...]");

    if (!g_rootfs.empty()) {
        // A cloned process has no handle for the current directory, and Windows also uses it
        // for absolute paths below that directory: be somewhere the rootfs cannot be.
        char full[MAX_PATH], sys_dir[MAX_PATH];
        if (GetFullPathNameA(g_rootfs.c_str(), sizeof full, full, nullptr)) g_rootfs = full;
        while (!g_rootfs.empty() && g_rootfs.back() == '\\') g_rootfs.pop_back();
        // This form has no length limit and takes names like "aux" and "dot." as they are.
        if (g_rootfs.size() > 1 && g_rootfs[1] == ':') g_rootfs = "\\\\?\\" + g_rootfs;
        GetSystemDirectoryA(sys_dir, sizeof sys_dir);
        SetCurrentDirectoryA(sys_dir);
        load_symlinks_tsv(g_rootfs);
    }
    init_std_fds();
    init_session();

    // Allocate 11 Windows TEB TLS slots (< 64) for direct gs:[teb_off] access (zero Ctx indirection).
    DWORD s_ctx = TlsAlloc(), s_tbl = TlsAlloc(), s_fs = TlsAlloc(), s_gs = TlsAlloc();
    DWORD s_s1 = TlsAlloc(), s_s2 = TlsAlloc(), s_s3 = TlsAlloc(), s_tmp = TlsAlloc(), s_jmp = TlsAlloc();
    DWORD s_srsp = TlsAlloc(), s_grsp = TlsAlloc();
    if (s_ctx >= 64 || s_tbl >= 64 || s_fs >= 64 || s_gs >= 64 ||
        s_s1 >= 64 || s_s2 >= 64 || s_s3 >= 64 || s_tmp >= 64 || s_jmp >= 64 ||
        s_srsp >= 64 || s_grsp >= 64)
        die("TLS slots >= 64");
    g_tls_ctx_slot = s_ctx;
    g_tls_table_slot = s_tbl;
    g_tls_fs_slot = s_fs;
    g_tls_gs_slot = s_gs;
    g_tls_srsp_slot = s_srsp;
    TEB_TLS_CTX   = 0x1480 + s_ctx * 8;
    TEB_TLS_TABLE = 0x1480 + s_tbl * 8;
    TEB_TLS_FS    = 0x1480 + s_fs * 8;
    TEB_TLS_GS    = 0x1480 + s_gs * 8;
    TEB_TLS_S1    = 0x1480 + s_s1 * 8;
    TEB_TLS_S2    = 0x1480 + s_s2 * 8;
    TEB_TLS_S3    = 0x1480 + s_s3 * 8;
    g_tls_s3_slot = s_s3;
    TEB_TLS_TMP   = 0x1480 + s_tmp * 8;
    TEB_TLS_JMP   = 0x1480 + s_jmp * 8;
    TEB_TLS_SRSP  = 0x1480 + s_srsp * 8;
    TEB_TLS_GRSP  = 0x1480 + s_grsp * 8;

    // Allocate global THUNK/ENTER page.
    thunk_mem = (u8*)VirtualAlloc(nullptr, 4096, MEM_RESERVE | MEM_COMMIT, PAGE_EXECUTE_READWRITE);
    if (!thunk_mem) die("cannot map thunk page (%lu)", GetLastError());

    ZydisDecoderInit(&decoder, ZYDIS_MACHINE_MODE_LONG_64, ZYDIS_STACK_WIDTH_64);
    AddVectoredExceptionHandler(1, on_fault);
    emit_thunk();

    std::vector<std::string> args(argv + argi, argv + argc);
    std::vector<std::string> env;
    if (GetFileAttributesA(guest_to_host("/system/bin").c_str()) != INVALID_FILE_ATTRIBUTES) {
        g_stack_size = 2 << 20; // for every one of its many processes
        env = {"PATH=/system/bin:/apex/com.android.art/bin:/apex/com.android.runtime/bin",
               "ANDROID_ROOT=/system", "ANDROID_DATA=/data", "ANDROID_ART_ROOT=/apex/com.android.art",
               "ANDROID_I18N_ROOT=/apex/com.android.i18n", "ANDROID_TZDATA_ROOT=/apex/com.android.tzdata"};
    } else {
        env = {"PATH=/usr/local/sbin:/usr/local/bin:/usr/sbin:/usr/bin:/sbin:/bin", "HOME=/root", "USER=root",
               "LOGNAME=root", "SHELL=/bin/bash", "TERM=xterm-256color", "LANG=C.UTF-8"};
        if (!g_rootfs.empty() && GetFileAttributesA(guest_to_host("/root").c_str()) != INVALID_FILE_ATTRIBUTES) g_cwd = "/root";
    }

    // Main thread Ctx
    clear_table();
    Ctx* main_ctx = alloc_ctx();
    main_ctx->tid = g_pid;
    publish_ctx(main_ctx);
    int ci[4];
    __cpuidex(ci, 0xD, 0);
    if ((u64)ci[1] > 0xE000) die("xsave area too large (%d)", ci[1]);
    g_xsave_size = (u64)ci[1];
    memset((void*)main_ctx->xsave_ptr, 0, ci[1]);
    _xsave64((void*)main_ctx->xsave_ptr, ~0ull);
    bind_thread_ctx(main_ctx);

    if (!g_rootfs.empty()) write_resolv_conf();
    g_main_ctx = main_ctx;
    start_process_threads();
    start_program(main_ctx, g_rootfs.empty() ? args[0] : resolve_guest_path(args[0], true), args[0], args, env);
    main_ctx->jmp_target = into_code(main_ctx, lookup_or_translate(main_ctx->next_rip));
    ((void (*)())ENTER)();
    die("returned from guest");
}
