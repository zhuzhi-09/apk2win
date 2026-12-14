// A C API over dynarmic's A64 JIT for the Rust side (src/dynarmic_cpu.rs).
//
// Guest memory is one 16 GiB host reservation: guest address A lives at host base + A. Pages are
// committed when the runtime maps them, and dynarmic's page table points at them (absolute
// offsets), so loads and stores are inlined in the JIT code. Accesses to unmapped pages, or that
// cross into one, fall back to the callbacks below, which record an error and halt.
//
// `svc` does not run host code inside the JIT: CallSVC records the immediate and halts, a2w_dyn_run
// returns, and Rust handles the trap and resumes. Trap handlers can therefore call guest code again
// (nested runs) without re-entering the JIT.

#define WIN32_LEAN_AND_MEAN
#define NOMINMAX
#include <windows.h>

#include <algorithm>
#include <array>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <memory>
#include <string>
#include <vector>

#include <dynarmic/interface/A64/a64.h>
#include <dynarmic/interface/A64/config.h>
#include <dynarmic/interface/exclusive_monitor.h>

using u8 = std::uint8_t;
using u16 = std::uint16_t;
using u32 = std::uint32_t;
using u64 = std::uint64_t;

namespace {

// 16 GiB: room above 4 GiB for big reservations (the Dart VM's 4 GiB-aligned compressed heap).
constexpr u64 kSpaceBits = 34;
constexpr u64 kSpace = 1ull << kSpaceBits;
constexpr u64 kPageBits = 12;
constexpr u64 kPage = 1ull << kPageBits;
constexpr u64 kPages = kSpace >> kPageBits;

constexpr auto kHaltSvc = Dynarmic::HaltReason::UserDefined1;
constexpr auto kHaltError = Dynarmic::HaltReason::UserDefined2;
// Requested from another host thread (a2w_dyn_preempt) when a guest thread waits for its turn.
constexpr auto kHaltPreempt = Dynarmic::HaltReason::UserDefined3;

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
    u8* base = nullptr;
    // Per-page arrays, committed zero pages from VirtualAlloc: untouched parts cost no memory.
    u8* mapped = nullptr;        // per page: 0 = unmapped, 1 = private VirtualAlloc, 2 = external shared
    u8* protection = nullptr;    // per page: Linux PROT_READ/WRITE/EXEC bits
    u8* code = nullptr;          // per page: 1 = translated code was read from it
    u8** page_host = nullptr;    // per page: host backing pointer for that 4 KiB page
    void** table = nullptr;      // dynarmic page table (absolute offsets)
    u64 tpidr = 0;
    u64 tpidrro = 0;
    u32 svc = 0;
    bool precise_faults = false;
    u64 fault_addr = 0;
    int fault_is_write = 0;
    int fault_is_mapped = 0;
    std::string error;
    Callbacks cb{this};
    Dynarmic::ExclusiveMonitor monitor{1};
    std::unique_ptr<Dynarmic::A64::Jit> jit;

    bool IsMapped(u64 addr, u64 len) const {
        if (len == 0) return true;
        if (addr >= kSpace || len > kSpace - addr) return false;
        for (u64 p = addr >> kPageBits; p <= (addr + len - 1) >> kPageBits; p++) {
            if (!mapped[p]) return false;
        }
        return true;
    }

    bool Allows(u64 addr, u64 len, u8 prot) const {
        if (!IsMapped(addr, len)) return false;
        if (len == 0) return true;
        for (u64 p = addr >> kPageBits; p <= (addr + len - 1) >> kPageBits; p++) {
            if ((protection[p] & prot) != prot) return false;
        }
        return true;
    }

    void CopyFromGuest(u64 vaddr, void* dst, size_t len) const {
        u8* out = static_cast<u8*>(dst);
        while (len > 0) {
            u64 page = vaddr >> kPageBits;
            size_t off = static_cast<size_t>(vaddr & (kPage - 1));
            size_t chunk = std::min(len, static_cast<size_t>(kPage - off));
            DWORD old_prot = 0;
            bool temporarily_unprotected = false;
            if (mapped[page] == 1 && (protection[page] & 1) == 0) {
                temporarily_unprotected = VirtualProtect(page_host[page], kPage, PAGE_READONLY, &old_prot) != 0;
            }
            std::memcpy(out, page_host[page] + off, chunk);
            if (temporarily_unprotected) {
                VirtualProtect(page_host[page], kPage, old_prot, &old_prot);
            }
            vaddr += chunk;
            out += chunk;
            len -= chunk;
        }
    }

    void CopyToGuest(u64 vaddr, const void* src, size_t len) {
        const u8* inp = static_cast<const u8*>(src);
        while (len > 0) {
            u64 page = vaddr >> kPageBits;
            size_t off = static_cast<size_t>(vaddr & (kPage - 1));
            size_t chunk = std::min(len, static_cast<size_t>(kPage - off));
            DWORD old_prot = 0;
            bool temporarily_unprotected = false;
            if (mapped[page] == 1 && (protection[page] & 2) == 0) {
                temporarily_unprotected = VirtualProtect(page_host[page], kPage, PAGE_READWRITE, &old_prot) != 0;
            }
            std::memcpy(page_host[page] + off, inp, chunk);
            if (temporarily_unprotected) {
                VirtualProtect(page_host[page], kPage, old_prot, &old_prot);
            }
            vaddr += chunk;
            inp += chunk;
            len -= chunk;
        }
    }

    void RecordFault(u64 vaddr, size_t len, int is_write) {
        fault_addr = vaddr;
        fault_is_write = is_write;
        fault_is_mapped = IsMapped(vaddr, len) ? 1 : 0;
        jit->HaltExecution(Dynarmic::HaltReason::MemoryAbort);
    }

    void Fail(std::string msg) {
        if (error.empty()) error = std::move(msg);
        jit->HaltExecution(kHaltError);
    }
};

inline u64 Untag(const Cpu* c, u64 va) {
    return c->precise_faults ? (va & 0x00ff'ffff'ffff'ffffull) : va;
}

template<typename T> T Callbacks::Read(u64 vaddr) {
    u64 va = Untag(cpu, vaddr);
    T v{};
    if (cpu->Allows(va, sizeof(T), 1)) {
        cpu->CopyFromGuest(va, &v, sizeof(T));
    } else if (cpu->precise_faults) {
        cpu->RecordFault(va, sizeof(T), 0);
    } else {
        char msg[96];
        std::snprintf(msg, sizeof msg, "read from inaccessible or unmapped memory %#llx (%zu bytes)", (unsigned long long)va, sizeof(T));
        cpu->Fail(msg);
    }
    return v;
}

template<typename T> void Callbacks::Write(u64 vaddr, T value) {
    u64 va = Untag(cpu, vaddr);
    if (cpu->Allows(va, sizeof(T), 2)) {
        cpu->CopyToGuest(va, &value, sizeof(T));
    } else if (cpu->precise_faults) {
        cpu->RecordFault(va, sizeof(T), 1);
    } else {
        char msg[96];
        std::snprintf(msg, sizeof msg, "write to inaccessible or unmapped memory %#llx (%zu bytes)", (unsigned long long)va, sizeof(T));
        cpu->Fail(msg);
    }
}

template<typename T> bool Callbacks::WriteExclusive(u64 vaddr, T value, T expected) {
    u64 va = Untag(cpu, vaddr);
    if (!cpu->Allows(va, sizeof(T), 2)) {
        Write(va, value);  // reports fault or error
        return false;
    }
    u64 p0 = va >> kPageBits;
    u64 p1 = (va + sizeof(T) - 1) >> kPageBits;
    if (p0 != p1) {
        // Cross-page exclusive fallback: check and write bytewise.
        T cur{};
        cpu->CopyFromGuest(va, &cur, sizeof(T));
        if (std::memcmp(&cur, &expected, sizeof(T)) != 0) return false;
        cpu->CopyToGuest(va, &value, sizeof(T));
        return true;
    }
    void* p = cpu->page_host[p0] + (va & (kPage - 1));
    if constexpr (sizeof(T) == 1) {
        return (u8)_InterlockedCompareExchange8((volatile char*)p, (char)value, (char)expected) == expected;
    } else if constexpr (sizeof(T) == 2) {
        return (u16)_InterlockedCompareExchange16((volatile short*)p, (short)value, (short)expected) == expected;
    } else if constexpr (sizeof(T) == 4) {
        return (u32)_InterlockedCompareExchange((volatile long*)p, (long)value, (long)expected) == expected;
    } else if constexpr (sizeof(T) == 8) {
        return (u64)_InterlockedCompareExchange64((volatile long long*)p, (long long)value, (long long)expected) == expected;
    } else {
        long long cmp[2] = {(long long)expected[0], (long long)expected[1]};
        return _InterlockedCompareExchange128((volatile long long*)p, (long long)value[1], (long long)value[0], cmp) != 0;
    }
}

std::optional<u32> Callbacks::MemoryReadCode(u64 vaddr) {
    if (!cpu->Allows(vaddr, 4, 4)) return std::nullopt;  // raises NoExecuteFault
    cpu->code[vaddr >> kPageBits] = 1;
    u32 insn;
    cpu->CopyFromGuest(vaddr, &insn, 4);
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
    if (e == E::NoExecuteFault && cpu->precise_faults) {
        cpu->RecordFault(pc, 4, 0);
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
    if (cpu->IsMapped(pc, 4)) cpu->CopyFromGuest(pc, &insn, 4);
    char msg[128];
    std::snprintf(msg, sizeof msg, "%s at pc %#llx (insn %08x)", what, (unsigned long long)pc, insn);
    cpu->Fail(msg);
}

void Callbacks::InstructionCacheOperationRaised(Dynarmic::A64::InstructionCacheOperation op, u64 value) {
    using Op = Dynarmic::A64::InstructionCacheOperation;
    switch (op) {
    case Op::InvalidateByVAToPoU:
        cpu->jit->InvalidateCacheRange(value & ~63ull, 64);
        break;
    case Op::InvalidateAllToPoU:
    case Op::InvalidateAllToPoUInnerSharable:
        cpu->jit->ClearCache();
        break;
    }
}

}  // namespace

extern "C" {

void a2w_dyn_free(Cpu* c);

Cpu* a2w_dyn_new_with_cache(u64 code_cache_bytes, int precise_faults) {
    auto* c = new Cpu();
    c->precise_faults = (precise_faults != 0);
    c->base = static_cast<u8*>(VirtualAlloc(nullptr, kSpace, MEM_RESERVE, PAGE_READWRITE));
    if (!c->base) {
        delete c;
        return nullptr;
    }
    auto zeroed = [](u64 bytes) { return VirtualAlloc(nullptr, bytes, MEM_RESERVE | MEM_COMMIT, PAGE_READWRITE); };
    c->mapped = static_cast<u8*>(zeroed(kPages));
    c->protection = static_cast<u8*>(zeroed(kPages));
    c->code = static_cast<u8*>(zeroed(kPages));
    c->page_host = static_cast<u8**>(zeroed(kPages * sizeof(u8*)));
    c->table = static_cast<void**>(zeroed(kPages * sizeof(void*)));
    if (!c->mapped || !c->protection || !c->code || !c->page_host || !c->table) {
        a2w_dyn_free(c);
        return nullptr;
    }

    if (code_cache_bytes < 4 * 1024 * 1024) code_cache_bytes = 4 * 1024 * 1024;

    Dynarmic::A64::UserConfig conf;
    conf.callbacks = &c->cb;
    conf.global_monitor = &c->monitor;
    conf.processor_id = 0;
    conf.tpidr_el0 = &c->tpidr;
    conf.tpidrro_el0 = &c->tpidrro;
    conf.page_table = c->table;
    conf.page_table_address_space_bits = kSpaceBits;
    conf.silently_mirror_page_table = false;
    conf.absolute_offset_page_table = true;
    // Accesses that straddle a page go through the callbacks, which check both pages.
    conf.detect_misaligned_access_via_page_table = 16 | 32 | 64 | 128;
    conf.only_detect_misalignment_via_page_table_on_page_boundary = true;
    conf.fastmem_pointer = reinterpret_cast<uintptr_t>(c->base);
    conf.fastmem_address_space_bits = kSpaceBits;
    conf.silently_mirror_fastmem = false;
    conf.recompile_on_fastmem_failure = true;
    conf.fastmem_exclusive_access = false;
    conf.check_halt_on_memory_access = c->precise_faults;
    conf.enable_cycle_counting = false;
    conf.wall_clock_cntpct = true;
    conf.code_cache_size = static_cast<size_t>(code_cache_bytes);
    c->jit = std::make_unique<Dynarmic::A64::Jit>(conf);
    return c;
}

Cpu* a2w_dyn_new() {
    return a2w_dyn_new_with_cache(64 * 1024 * 1024, 0);
}

u8* a2w_dyn_base(Cpu* c) {
    return c->base;
}

void a2w_dyn_free(Cpu* c) {
    if (!c) return;
    c->jit.reset();
    for (void* p : {static_cast<void*>(c->base), static_cast<void*>(c->mapped), static_cast<void*>(c->protection),
                    static_cast<void*>(c->code), static_cast<void*>(c->page_host), static_cast<void*>(c->table)}) {
        if (p) VirtualFree(p, 0, MEM_RELEASE);
    }
    delete c;
}

/// Commits [addr, addr+size) (page aligned). Returns 0 on success.
int a2w_dyn_map(Cpu* c, u64 addr, u64 size) {
    if ((addr | size) & (kPage - 1) || size == 0 || addr >= kSpace || size > kSpace - addr) return 1;
    if (!VirtualAlloc(c->base + addr, size, MEM_COMMIT, PAGE_READWRITE)) return 2;
    for (u64 p = addr >> kPageBits; p < (addr + size) >> kPageBits; p++) {
        c->mapped[p] = 1;
        c->protection[p] = 7;
        c->page_host[p] = c->base + (p << kPageBits);
        c->table[p] = c->base;  // absolute offset: host = entry + vaddr
    }
    return 0;
}

/// Maps [addr, addr+size) directly to an external host memory buffer (e.g. memfd/ashmem).
int a2w_dyn_map_external(Cpu* c, u64 addr, u64 size, u8* host_ptr, u32 prot) {
    if ((addr | size) & (kPage - 1) || size == 0 || !host_ptr || addr >= kSpace || size > kSpace - addr || (prot & ~7u)) {
        return 1;
    }
    u64 start_p = addr >> kPageBits;
    u64 end_p = (addr + size) >> kPageBits;
    bool had_code = false;
    for (u64 p = start_p; p < end_p; p++) {
        if (c->mapped[p] == 1) {
            VirtualFree(c->base + (p << kPageBits), kPage, MEM_DECOMMIT);
        }
        if (c->code[p]) {
            had_code = true;
            c->code[p] = 0;
        }
        u8* hp = host_ptr + ((p - start_p) << kPageBits);
        c->mapped[p] = 2;
        c->protection[p] = static_cast<u8>(prot);
        c->page_host[p] = hp;
        c->table[p] = ((prot & 3) == 3)
            ? reinterpret_cast<void*>(reinterpret_cast<uintptr_t>(hp) - static_cast<uintptr_t>(p << kPageBits))
            : nullptr;
    }
    if (had_code) {
        c->jit->InvalidateCacheRange(addr, size);
    }
    return 0;
}

/// Decommits [addr, addr+size) (page aligned). Returns 0 on success.
int a2w_dyn_unmap(Cpu* c, u64 addr, u64 size) {
    if ((addr | size) & (kPage - 1) || size == 0 || addr >= kSpace || size > kSpace - addr) return 1;
    if (!c->IsMapped(addr, size)) return 2;
    for (u64 p = addr >> kPageBits; p < (addr + size) >> kPageBits; p++) {
        if (c->mapped[p] == 1) {
            VirtualFree(c->base + (p << kPageBits), kPage, MEM_DECOMMIT);
        }
        c->mapped[p] = 0;
        c->protection[p] = 0;
        c->code[p] = 0;
        c->page_host[p] = nullptr;
        c->table[p] = nullptr;
    }
    c->jit->InvalidateCacheRange(addr, size);
    return 0;
}

/// Changes guest permissions for [addr, addr+size) (page aligned). Returns 0 on success.
int a2w_dyn_protect(Cpu* c, u64 addr, u64 size, u32 prot) {
    if ((addr | size) & (kPage - 1) || size == 0 || addr >= kSpace || size > kSpace - addr || (prot & ~7u)) return 1;
    if (!c->IsMapped(addr, size)) return 2;
    const DWORD win_prot = (prot & 2) ? PAGE_READWRITE : ((prot & 1) ? PAGE_READONLY : PAGE_NOACCESS);
    bool had_code = false;
    const u64 end_p = (addr + size) >> kPageBits;
    u64 run_start = 0;
    bool in_run = false;
    for (u64 p = addr >> kPageBits; p < end_p; p++) {
        c->protection[p] = static_cast<u8>(prot);
        // Directly readable and writable pages retain the fast direct page-table path.
        // Restricted pages use callbacks / fastmem faults so access checks stay exact.
        c->table[p] = ((prot & 3) == 3)
            ? reinterpret_cast<void*>(reinterpret_cast<uintptr_t>(c->page_host[p]) - static_cast<uintptr_t>(p << kPageBits))
            : nullptr;
        if (c->code[p]) {
            had_code = true;
            c->code[p] = 0;
        }
        if (c->mapped[p] == 1) {
            if (!in_run) {
                run_start = p;
                in_run = true;
            }
        } else if (in_run) {
            DWORD old_prot = 0;
            VirtualProtect(c->base + (run_start << kPageBits), (p - run_start) << kPageBits, win_prot, &old_prot);
            in_run = false;
        }
    }
    if (in_run) {
        DWORD old_prot = 0;
        VirtualProtect(c->base + (run_start << kPageBits), (end_p - run_start) << kPageBits, win_prot, &old_prot);
    }
    if (had_code) {
        c->jit->InvalidateCacheRange(addr, size);
    }
    return 0;
}

int a2w_dyn_read(Cpu* c, u64 addr, void* buf, size_t len) {
    addr = Untag(c, addr);
    if (!c->IsMapped(addr, len)) return 1;
    c->CopyFromGuest(addr, buf, len);
    return 0;
}

int a2w_dyn_write(Cpu* c, u64 addr, const void* buf, size_t len) {
    addr = Untag(c, addr);
    if (!c->IsMapped(addr, len)) return 1;
    c->CopyToGuest(addr, buf, len);
    if (len == 0) return 0;
    // Host writes into pages that hold translated code (loader, relocations, stubs) drop the
    // translations; pure data writes cost only this check.
    for (u64 p = addr >> kPageBits; p <= (addr + len - 1) >> kPageBits; p++) {
        if (c->code[p]) {
            c->jit->InvalidateCacheRange(addr, len);
            break;
        }
    }
    return 0;
}

void a2w_dyn_invalidate_cache(Cpu* c, u64 addr, u64 size) {
    if (size > 0) c->jit->InvalidateCacheRange(addr, size);
}

u64 a2w_dyn_get_x(Cpu* c, u32 n) { return c->jit->GetRegister(n); }
void a2w_dyn_set_x(Cpu* c, u32 n, u64 v) { c->jit->SetRegister(n, v); }
void a2w_dyn_get_v(Cpu* c, u32 n, u64* out) {
    auto v = c->jit->GetVector(n);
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
    for (;;) {
        auto r = c->jit->Run();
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
        // Other halt reasons (cache invalidation) just resume.
        c->jit->ClearHalt(r);
    }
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

/// Everything that makes up one guest thread's CPU state, so several guest threads can take
/// turns on one JIT (and share its code cache).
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
    // A load-exclusive of the previous thread must not let this one's store-exclusive succeed.
    c->jit->ClearExclusiveState();
}

}  // extern "C"

