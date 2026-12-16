// Minimal x86_64-to-x86_64 dynamic binary translator for Windows user mode: feasibility test
// for running x86_64 Android without virtualization (see README.md). Single guest thread.
//
// Guest code runs natively out of a code cache. Translation copies each basic block and only
// rewrites what cannot run as is inside a Windows process:
//   - syscall          -> exit to the host, which emulates the Linux system call;
//   - fs:/gs: operands -> address computed from the emulated fs/gs base (Windows owns gs);
//   - rip-relative     -> displacement re-targeted to the copied location;
//   - branches         -> direct ones go to exit stubs that get linked to the translated
//                         target; ret / indirect ones look the target up in a hash table.
// Flags are assumed dead at ret and indirect branches (true for compiler-generated code).
#define WIN32_LEAN_AND_MEAN
#define _CRT_SECURE_NO_WARNINGS
#include <windows.h>

#include <Zydis/Zydis.h>

#include <intrin.h>

#include <cstdarg>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <unordered_map>
#include <vector>

typedef uint8_t u8;
typedef uint32_t u32;
typedef int32_t i32;
typedef int64_t i64;
typedef uint64_t u64;

// ---- fixed low addresses (all below 2 GiB, so code can use 32-bit absolute addresses) ----
static const u64 TABLE_ADDR = 0x3E000000;  // indirect branch table: {guest, host} x 64K
static const u64 CTX_ADDR = 0x3F000000;    // guest context
static const u64 CACHE_ADDR = 0x40000000;  // code cache
static const u64 CACHE_SIZE = 64ull << 20;
static const u32 TABLE_MASK = 0xFFFF;

enum Kind : u64 { K_DIRECT = 1, K_INDIRECT = 2, K_SYSCALL = 3, K_FAULT = 4 };

struct alignas(64) Ctx {
    u64 gpr[16];      // rax rcx rdx rbx rsp rbp rsi rdi r8..r15 (encoding order)
    u64 rflags;
    u64 next_rip;     // guest address to continue at
    u64 site;         // rel32 field to link, 0 if none
    u64 kind;
    u64 host_rsp;
    u64 jmp_target;   // host address the thunk jumps to
    u64 s1, s2, s3, tmp;  // scratch for translated code
    u64 fs_base, gs_base;
    u64 pad[4];
};
// xsave area for the guest's x87/SSE/AVX(-512) state, 64-byte aligned, after the context.
static const u64 XSAVE_ADDR = CTX_ADDR + 0x1000;
static Ctx* const C = reinterpret_cast<Ctx*>(CTX_ADDR);
// Absolute addresses of context fields (used as 32-bit absolute operands).
#define OFF(f) ((u32)(CTX_ADDR + offsetof(Ctx, f)))
#define GPR(i) ((u32)(CTX_ADDR + offsetof(Ctx, gpr) + 8 * (i)))
struct Entry { u64 guest, host; };
static Entry* const TABLE = reinterpret_cast<Entry*>(TABLE_ADDR);

// ---- statistics ----
static u64 st_blocks, st_guest_bytes, st_host_bytes, st_exits[5], st_syscalls, st_links;
static LARGE_INTEGER st_xlate_ticks;
static double qpc_ms(LONGLONG t) {
    static LARGE_INTEGER f;
    if (!f.QuadPart) QueryPerformanceFrequency(&f);
    return t * 1000.0 / f.QuadPart;
}

[[noreturn]] static void die(const char* fmt, ...) {
    va_list ap;
    va_start(ap, fmt);
    vfprintf(stderr, fmt, ap);
    va_end(ap);
    fputc('\n', stderr);
    fflush(stderr);
    ExitProcess(99);
}

// ---- code emission ----
static u8* cache_cur;
static u8* cache_end;
struct Emit {
    u8* p;
    void b(u8 x) { *p++ = x; }
    void bytes(const void* s, size_t n) { memcpy(p, s, n); p += n; }
    void d32(u32 x) { memcpy(p, &x, 4); p += 4; }
    void d64(u64 x) { memcpy(p, &x, 8); p += 8; }
    // ModRM + SIB for a 32-bit absolute address: mod=00 rm=100, SIB base=101 index=100.
    void abs(u8 reg, u32 addr) { b((u8)(0x04 | ((reg & 7) << 3))); b(0x25); d32(addr); }
    // mov [addr], r64
    void store(u32 addr, int r) { b((u8)(0x48 | ((r >> 3) << 2))); b(0x89); abs((u8)r, addr); }
    // mov r64, [addr]
    void load(int r, u32 addr) { b((u8)(0x48 | ((r >> 3) << 2))); b(0x8B); abs((u8)r, addr); }
    // mov qword [addr], simm32
    void store_imm(u32 addr, u32 imm) { b(0x48); b(0xC7); abs(0, addr); d32(imm); }
    // jmp qword [addr]
    void jmp_mem(u32 addr) { b(0xFF); abs(4, addr); }
    // jmp rel32 to target; returns the rel32 field
    u8* jmp(u64 target) { b(0xE9); u8* f = p; d32((u32)(target - (u64)(p + 4))); return f; }
    u8* jcc(u8 cc, u64 target) { b(0x0F); b((u8)(0x80 | cc)); u8* f = p; d32((u32)(target - (u64)(p + 4))); return f; }
};
static void set_rel32(u8* field, u64 target) {
    i64 rel = (i64)target - (i64)(field + 4);
    if (rel != (i32)rel) die("rel32 out of range");
    i32 r = (i32)rel;
    memcpy(field, &r, 4);
}

static u64 THUNK, ENTER;  // dispatcher entry, host -> guest entry

extern "C" u64 dispatch();

// Saves the guest state, calls dispatch() on the host stack, restores and jumps to
// ctx.jmp_target. ENTER is the restore half, entered once from C++.
static void emit_thunk() {
    Emit e{cache_cur};
    THUNK = (u64)e.p;
    for (int r = 0; r < 16; r++) e.store(GPR(r), r);
    e.load(4, OFF(host_rsp));                         // rsp = host stack
    e.b(0x9C); e.b(0x58);                             // pushfq; pop rax
    e.store(OFF(rflags), 0);
    // xsave64 [XSAVE_ADDR] with every component (edx:eax = -1): fxsave would miss the
    // upper ymm/zmm halves, which host code (CRT memcpy, ntdll) is free to clobber.
    e.b(0xB9); e.d32((u32)XSAVE_ADDR);                // mov ecx, XSAVE_ADDR
    e.b(0xB8); e.d32(0xFFFFFFFF);                     // mov eax, -1
    e.b(0xBA); e.d32(0xFFFFFFFF);                     // mov edx, -1
    e.b(0x48); e.b(0x0F); e.b(0xAE); e.b(0x21);       // xsave64 [rcx]
    e.b(0x48); e.b(0x83); e.b(0xEC); e.b(40);         // sub rsp, 40
    e.b(0x48); e.b(0xB8); e.d64((u64)&dispatch);      // mov rax, dispatch
    e.b(0xFF); e.b(0xD0);                             // call rax
    e.b(0x48); e.b(0x83); e.b(0xC4); e.b(40);         // add rsp, 40
    e.store(OFF(jmp_target), 0);
    u8* resume = e.p;
    e.b(0xB9); e.d32((u32)XSAVE_ADDR);                // mov ecx, XSAVE_ADDR
    e.b(0xB8); e.d32(0xFFFFFFFF);                     // mov eax, -1
    e.b(0xBA); e.d32(0xFFFFFFFF);                     // mov edx, -1
    e.b(0x48); e.b(0x0F); e.b(0xAE); e.b(0x29);       // xrstor64 [rcx]
    e.load(0, OFF(rflags));
    e.b(0x50); e.b(0x9D);                             // push rax; popfq
    e.load(4, GPR(4));                                // guest rsp
    for (int r = 0; r < 16; r++) if (r != 4) e.load(r, GPR(r));
    e.jmp_mem(OFF(jmp_target));
    // ENTER: remember the host stack, then resume.
    ENTER = (u64)e.p;
    e.b(0x48); e.b(0x89); e.abs(4, OFF(host_rsp)); // mov [host_rsp], rsp
    e.jmp((u64)resume);
    cache_cur = e.p;
}

// ---- translation ----
static ZydisDecoder decoder;
static std::unordered_map<u64, u64> blocks;      // guest -> host
static std::vector<std::pair<u64, u64>> starts;  // host block start, guest start (for faults)

struct Pending { u8* field; u64 target; };

static u8* stub(Emit& e, u64 next, u64 kind, u8* site) {
    u8* s = e.p;
    e.store_imm(OFF(next_rip), (u32)next);
    e.store_imm(OFF(site), (u32)(u64)site);
    e.store_imm(OFF(kind), (u32)kind);
    e.jmp(THUNK);
    return s;
}

// Inline hash lookup; rax = guest target, the guest's rax is in ctx.s1. Leaves the flags
// alone (movzx / lea / not / jrcxz only): hand-written assembly can keep flags live across
// an indirect jump.
static void emit_lookup(Emit& e) {
    static_assert(TABLE_MASK == 0xFFFF, "movzx ecx, ax is the hash");
    e.store(OFF(s2), 1);                                         // save rcx
    e.store(OFF(s3), 2);                                         // save rdx
    e.b(0x0F); e.b(0xB7); e.b(0xC8);                             // movzx ecx, ax
    e.b(0x8D); e.b(0x0C); e.b(0x09);                             // lea ecx, [rcx+rcx]
    e.b(0x48); e.b(0x8B); e.b(0x14); e.b(0xCD); e.d32((u32)TABLE_ADDR + 8); // mov rdx, [rcx*8+TABLE+8] (host)
    e.b(0x48); e.b(0x8B); e.b(0x0C); e.b(0xCD); e.d32((u32)TABLE_ADDR);     // mov rcx, [rcx*8+TABLE]   (guest)
    e.b(0x48); e.b(0xF7); e.b(0xD1);                             // not rcx
    e.b(0x48); e.b(0x8D); e.b(0x4C); e.b(0x01); e.b(0x01);       // lea rcx, [rcx+rax+1] = rax - guest
    e.store(OFF(jmp_target), 2);
    e.load(2, OFF(s3));
    e.b(0xE3); u8* hit = e.p; e.b(0);                            // jrcxz hit
    e.load(1, OFF(s2));                                          // miss
    e.store(OFF(next_rip), 0);
    e.load(0, OFF(s1));
    e.store_imm(OFF(site), 0);
    e.store_imm(OFF(kind), K_INDIRECT);
    e.jmp(THUNK);
    *hit = (u8)(e.p - (hit + 1));
    e.load(1, OFF(s2));                                          // hit
    e.load(0, OFF(s1));
    e.jmp_mem(OFF(jmp_target));
}

static int reg_index(ZydisRegister r) {
    ZydisRegister big = ZydisRegisterGetLargestEnclosing(ZYDIS_MACHINE_MODE_LONG_64, r);
    if (big >= ZYDIS_REGISTER_RAX && big <= ZYDIS_REGISTER_R15) return big - ZYDIS_REGISTER_RAX;
    return -1;
}

// Encodes `mov rax, <operand>` for the target of an indirect call/jmp.
static void emit_mov_rax_operand(Emit& e, const ZydisDecodedInstruction& in, const ZydisDecodedOperand& op, u64 ip) {
    ZydisEncoderRequest req;
    memset(&req, 0, sizeof req);
    req.machine_mode = ZYDIS_MACHINE_MODE_LONG_64;
    req.mnemonic = ZYDIS_MNEMONIC_MOV;
    req.operand_count = 2;
    req.operands[0].type = ZYDIS_OPERAND_TYPE_REGISTER;
    req.operands[0].reg.value = ZYDIS_REGISTER_RAX;
    if (op.type == ZYDIS_OPERAND_TYPE_REGISTER) {
        req.operands[1].type = ZYDIS_OPERAND_TYPE_REGISTER;
        req.operands[1].reg.value = op.reg.value;
    } else if (op.type == ZYDIS_OPERAND_TYPE_MEMORY) {
        if (op.mem.segment == ZYDIS_REGISTER_FS || op.mem.segment == ZYDIS_REGISTER_GS)
            die("fs/gs indirect branch at %llx", (unsigned long long)ip);
        req.operands[1].type = ZYDIS_OPERAND_TYPE_MEMORY;
        req.operands[1].mem.size = 8;
        req.operands[1].mem.base = op.mem.base;
        req.operands[1].mem.index = op.mem.index;
        req.operands[1].mem.scale = op.mem.index ? op.mem.scale : 0;
        req.operands[1].mem.displacement = op.mem.disp.value;
        if (op.mem.base == ZYDIS_REGISTER_RIP) {
            req.operands[1].mem.base = ZYDIS_REGISTER_NONE;
            req.operands[1].mem.displacement = (i64)(ip + in.length + op.mem.disp.value);
        }
    } else {
        die("indirect branch operand at %llx", (unsigned long long)ip);
    }
    ZyanUSize len = 15;
    if (ZYAN_FAILED(ZydisEncoderEncodeInstruction(&req, e.p, &len)))
        die("encode mov rax, target failed at %llx", (unsigned long long)ip);
    e.p += len;
}

// Rewrites an instruction with an fs:/gs: memory operand to use [T + index*scale + disp],
// T = segment base (+ the original base register).
static void emit_segment(Emit& e, const ZydisDecodedInstruction& in, const ZydisDecodedOperand* ops, u64 ip) {
    bool used[16] = {};
    int memi = -1;
    for (int i = 0; i < in.operand_count; i++) {
        const ZydisDecodedOperand& o = ops[i];
        if (o.type == ZYDIS_OPERAND_TYPE_REGISTER) {
            int r = reg_index(o.reg.value);
            if (r >= 0) used[r] = true;
        } else if (o.type == ZYDIS_OPERAND_TYPE_MEMORY) {
            int b = reg_index(o.mem.base), x = reg_index(o.mem.index);
            if (b >= 0) used[b] = true;
            if (x >= 0) used[x] = true;
            if (o.mem.segment == ZYDIS_REGISTER_FS || o.mem.segment == ZYDIS_REGISTER_GS) memi = i;
        }
    }
    if (memi < 0) die("segment prefix without fs/gs operand at %llx", (unsigned long long)ip);
    const ZydisDecodedOperand& m = ops[memi];
    if (m.mem.base == ZYDIS_REGISTER_RIP) die("fs:[rip] at %llx", (unsigned long long)ip);
    static const int cand[] = {11, 10, 9, 8, 6, 7, 2, 1, 3};
    int t = -1;
    for (int c : cand) if (!used[c]) { t = c; break; }
    if (t < 0) die("no scratch register at %llx", (unsigned long long)ip);

    e.store(OFF(tmp), t);
    e.load(t, m.mem.segment == ZYDIS_REGISTER_FS ? OFF(fs_base) : OFF(gs_base));
    int base = reg_index(m.mem.base);
    if (base >= 0) {  // lea t, [t + base] (no flags)
        // SIB form [base + t*1]: t is the index (REX.X) and the destination (REX.R).
        e.b((u8)(0x48 | ((t >> 3) << 2) | ((t >> 3) << 1) | (base >> 3))); e.b(0x8D);
        if ((base & 7) == 5) { e.b((u8)(0x44 | ((t & 7) << 3))); e.b((u8)(((t & 7) << 3) | (base & 7))); e.b(0); }
        else { e.b((u8)(0x04 | ((t & 7) << 3))); e.b((u8)(((t & 7) << 3) | (base & 7))); }
    }
    ZydisEncoderRequest req;
    if (ZYAN_FAILED(ZydisEncoderDecodedInstructionToEncoderRequest(&in, ops, in.operand_count_visible, &req)))
        die("re-encode request failed at %llx", (unsigned long long)ip);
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
    e.load(t, OFF(tmp));
}

static u64 translate(u64 guest) {
    LARGE_INTEGER t0, t1;
    QueryPerformanceCounter(&t0);
    if (cache_end - cache_cur < 4096) die("code cache full");
    Emit e{cache_cur};
    u64 host = (u64)e.p;
    std::vector<Pending> pend;
    u64 ip = guest;
    bool ended = false;
    for (int n = 0; n < 200 && !ended; n++) {
        ZydisDecodedInstruction in;
        ZydisDecodedOperand ops[ZYDIS_MAX_OPERAND_COUNT];
        if (ZYAN_FAILED(ZydisDecoderDecodeFull(&decoder, (const void*)ip, 15, &in, ops)))
            die("undecodable instruction at %llx", (unsigned long long)ip);
        u64 next = ip + in.length;
        const u8* raw = (const u8*)ip;
        switch (in.mnemonic) {
        case ZYDIS_MNEMONIC_SYSCALL:
            stub(e, next, K_SYSCALL, nullptr);
            ended = true;
            break;
        case ZYDIS_MNEMONIC_JMP: {
            if (ops[0].type == ZYDIS_OPERAND_TYPE_IMMEDIATE) {
                u64 t; ZydisCalcAbsoluteAddress(&in, &ops[0], ip, &t);
                pend.push_back({e.jmp(0), t});
            } else {
                e.store(OFF(s1), 0);
                emit_mov_rax_operand(e, in, ops[0], ip);
                emit_lookup(e);
            }
            ended = true;
            break;
        }
        case ZYDIS_MNEMONIC_CALL: {
            if (next >> 31) die("return address above 2 GiB");
            if (ops[0].type == ZYDIS_OPERAND_TYPE_IMMEDIATE) {
                u64 t; ZydisCalcAbsoluteAddress(&in, &ops[0], ip, &t);
                e.b(0x68); e.d32((u32)next);                // push next
                pend.push_back({e.jmp(0), t});
            } else {
                e.store(OFF(s1), 0);
                emit_mov_rax_operand(e, in, ops[0], ip);
                e.b(0x68); e.d32((u32)next);
                emit_lookup(e);
            }
            ended = true;
            break;
        }
        case ZYDIS_MNEMONIC_RET: {
            u32 extra = (in.operand_count_visible && ops[0].type == ZYDIS_OPERAND_TYPE_IMMEDIATE) ? (u32)ops[0].imm.value.u : 0;
            e.store(OFF(s1), 0);
            e.b(0x48); e.b(0x8B); e.b(0x04); e.b(0x24);     // mov rax, [rsp]
            e.b(0x48); e.b(0x8D); e.b(0xA4); e.b(0x24); e.d32(8 + extra); // lea rsp, [rsp+8+n]
            emit_lookup(e);
            ended = true;
            break;
        }
        case ZYDIS_MNEMONIC_JRCXZ: case ZYDIS_MNEMONIC_JECXZ:
        case ZYDIS_MNEMONIC_LOOP: case ZYDIS_MNEMONIC_LOOPE: case ZYDIS_MNEMONIC_LOOPNE: {
            u64 t; ZydisCalcAbsoluteAddress(&in, &ops[0], ip, &t);
            u8 op = raw[in.raw.prefix_count];  // E0..E3
            if (in.raw.prefix_count) e.bytes(raw, in.raw.prefix_count);
            e.b(op); e.b(2);                    // -> taken
            e.b(0xEB); e.b(5);                  // -> fallthrough
            pend.push_back({e.jmp(0), t});
            pend.push_back({e.jmp(0), next});
            ended = true;
            break;
        }
        case ZYDIS_MNEMONIC_INT3: case ZYDIS_MNEMONIC_UD2: case ZYDIS_MNEMONIC_HLT:
            stub(e, ip, K_FAULT, nullptr);
            ended = true;
            break;
        default:
            if (in.meta.category == ZYDIS_CATEGORY_COND_BR) {
                u64 t; ZydisCalcAbsoluteAddress(&in, &ops[0], ip, &t);
                pend.push_back({e.jcc((u8)(in.opcode & 0x0F), 0), t});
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
            u8* at = e.p;
            e.bytes(raw, in.length);
            if (in.attributes & ZYDIS_ATTRIB_IS_RELATIVE) {  // rip-relative memory operand
                u64 target = next + (i64)in.raw.disp.value;
                i64 nd = (i64)target - (i64)(at + in.length);
                if (nd != (i32)nd) die("rip-relative out of range at %llx", (unsigned long long)ip);
                i32 d = (i32)nd;
                memcpy(at + in.raw.disp.offset, &d, 4);
            }
            break;
        }
        ip = next;
    }
    if (!ended) pend.push_back({e.jmp(0), ip});
    // Exit stubs, or direct links to blocks that already exist.
    for (Pending& p : pend) {
        auto it = blocks.find(p.target);
        if (it != blocks.end()) { set_rel32(p.field, it->second); st_links++; continue; }
        u8* s = stub(e, p.target, K_DIRECT, p.field);
        set_rel32(p.field, (u64)s);
    }
    cache_cur = e.p;
    blocks[guest] = host;
    starts.push_back({host, guest});
    st_blocks++;
    st_guest_bytes += ip - guest;
    st_host_bytes += (u64)(e.p - (u8*)host);
    QueryPerformanceCounter(&t1);
    st_xlate_ticks.QuadPart += t1.QuadPart - t0.QuadPart;
    return host;
}

static u64 lookup_or_translate(u64 guest) {
    auto it = blocks.find(guest);
    return it != blocks.end() ? it->second : translate(guest);
}

// ---- Linux system calls (x86_64 numbers) ----
static void print_stats();
static long long sys(u64 nr, u64 a0, u64 a1, u64 a2, u64 a3, u64 a4, u64 a5);

extern "C" u64 dispatch() {
    st_exits[C->kind]++;
    switch (C->kind) {
    case K_DIRECT: {
        u64 h = lookup_or_translate(C->next_rip);
        if (C->site) { set_rel32((u8*)C->site, h); st_links++; }
        return h;
    }
    case K_INDIRECT: {
        u64 g = C->next_rip, h = lookup_or_translate(g);
        Entry& en = TABLE[g & TABLE_MASK];
        en.guest = g;
        en.host = h;
        return h;
    }
    case K_SYSCALL: {
        st_syscalls++;
        u64* r = C->gpr;
        long long ret = sys(r[0], r[7], r[6], r[2], r[10], r[8], r[9]);
        r[0] = (u64)ret;
        r[1] = C->next_rip;  // syscall clobbers rcx / r11
        r[11] = C->rflags;
        return lookup_or_translate(C->next_rip);
    }
    default:
        die("guest trap (int3/ud2/hlt) at %llx", (unsigned long long)C->next_rip);
    }
}

static u64 tid_address;
static u64 rng_state = 0x9E3779B97F4A7C15ull;

static DWORD win_prot(u64 prot) {
    if (prot & 4) return PAGE_EXECUTE_READWRITE;
    if (prot & 2) return PAGE_READWRITE;
    if (prot & 1) return PAGE_READONLY;
    return PAGE_NOACCESS;
}
// Commits [addr, addr+len) region by region with the given protection.
static bool commit(u64 addr, u64 len, u64 prot) {
    u64 end = addr + len;
    while (addr < end) {
        MEMORY_BASIC_INFORMATION mi;
        if (!VirtualQuery((void*)addr, &mi, sizeof mi)) return false;
        u64 rend = (u64)mi.BaseAddress + mi.RegionSize;
        u64 n = (rend < end ? rend : end) - addr;
        if (mi.State == MEM_FREE) {
            if (!VirtualAlloc((void*)addr, n, MEM_RESERVE | MEM_COMMIT, win_prot(prot))) return false;
        } else {
            if (!VirtualAlloc((void*)addr, n, MEM_COMMIT, prot ? win_prot(prot) : PAGE_READWRITE)) return false;
            DWORD old;
            VirtualProtect((void*)addr, n, win_prot(prot), &old);
        }
        addr += n;
    }
    return true;
}
static void decommit(u64 addr, u64 len) {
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

static long long sys(u64 nr, u64 a0, u64 a1, u64 a2, u64 a3, u64 a4, u64 a5) {
    (void)a5;
    const long long L_ENOENT = -2, L_EBADF = -9, L_ENOMEM = -12, L_EINVAL = -22, L_ENOTTY = -25, L_ENOSYS = -38, L_ENODEV = -19;
    switch (nr) {
    case 0: return L_EBADF;                                    // read
    case 1: {                                                // write
        if (a0 != 1 && a0 != 2) return L_EBADF;
        DWORD w = 0;
        WriteFile(GetStdHandle(a0 == 1 ? STD_OUTPUT_HANDLE : STD_ERROR_HANDLE), (void*)a1, (DWORD)a2, &w, nullptr);
        return w;
    }
    case 20: {                                               // writev
        if (a0 != 1 && a0 != 2) return L_EBADF;
        struct iov { u64 base, len; };
        long long tot = 0;
        for (u64 i = 0; i < a2; i++) tot += sys(1, a0, ((iov*)a1)[i].base, ((iov*)a1)[i].len, 0, 0, 0);
        return tot;
    }
    case 3: return 0;                                        // close
    case 9: {                                                // mmap
        u64 addr = a0, len = (a1 + 0xFFF) & ~0xFFFull, prot = a2, flags = a3;
        if (!(flags & 0x20)) return L_ENODEV;                  // only MAP_ANONYMOUS
        if (flags & (0x10 | 0x100000)) {                     // MAP_FIXED(_NOREPLACE)
            if (!commit(addr, len, prot ? prot : 1)) return L_ENOMEM;
            if (!prot) { DWORD o; VirtualProtect((void*)addr, len, PAGE_NOACCESS, &o); }
            else memset((void*)addr, 0, len);
            return (long long)addr;
        }
        void* p = VirtualAlloc(nullptr, len, prot ? (MEM_RESERVE | MEM_COMMIT) : MEM_RESERVE, prot ? win_prot(prot) : PAGE_NOACCESS);
        return p ? (long long)p : L_ENOMEM;
    }
    case 10: {                                               // mprotect
        u64 len = (a1 + 0xFFF) & ~0xFFFull;
        if (!a2) { DWORD o; VirtualProtect((void*)a0, len, PAGE_NOACCESS, &o); return 0; }
        return commit(a0, len, a2) ? 0 : L_ENOMEM;
    }
    case 11: decommit(a0, (a1 + 0xFFF) & ~0xFFFull); return 0; // munmap
    case 28:                                                 // madvise
        if (a2 == 4) {                                       // MADV_DONTNEED: zero
            MEMORY_BASIC_INFORMATION mi;
            if (VirtualQuery((void*)a0, &mi, sizeof mi) && mi.State == MEM_COMMIT && mi.Protect != PAGE_NOACCESS)
                memset((void*)a0, 0, (a1 + 0xFFF) & ~0xFFFull);
        }
        return 0;
    case 12: return 0;                                       // brk
    case 13: case 14: case 131: case 273: return 0;          // rt_sigaction, rt_sigprocmask, sigaltstack, set_robust_list
    case 16: return L_ENOTTY;                                  // ioctl
    case 39: case 186: return 1;                             // getpid, gettid
    case 102: case 104: case 107: case 108: return 0;        // get[e]uid / get[e]gid
    case 157: return L_EINVAL;                                 // prctl
    case 158:                                                // arch_prctl
        switch (a0) {
        case 0x1001: C->gs_base = a1; return 0;
        case 0x1002: C->fs_base = a1; return 0;
        case 0x1003: *(u64*)a1 = C->fs_base; return 0;
        case 0x1004: *(u64*)a1 = C->gs_base; return 0;
        }
        return L_EINVAL;
    case 218: tid_address = a0; return 1;                    // set_tid_address
    case 228: {                                              // clock_gettime
        u64* ts = (u64*)a1;
        if (a0 == 0) {
            FILETIME ft;
            GetSystemTimePreciseAsFileTime(&ft);
            u64 t = (((u64)ft.dwHighDateTime << 32) | ft.dwLowDateTime) - 116444736000000000ull;
            ts[0] = t / 10000000; ts[1] = (t % 10000000) * 100;
        } else {
            static LARGE_INTEGER f;
            if (!f.QuadPart) QueryPerformanceFrequency(&f);
            LARGE_INTEGER c;
            QueryPerformanceCounter(&c);
            ts[0] = c.QuadPart / f.QuadPart;
            ts[1] = (c.QuadPart % f.QuadPart) * 1000000000ull / f.QuadPart;
        }
        return 0;
    }
    case 302:                                                // prlimit64
        if (a3) { u64* r = (u64*)a3; r[0] = 8 << 20; r[1] = ~0ull; }
        return 0;
    case 318:                                                // getrandom
        for (u64 i = 0; i < a1; i++) {
            rng_state ^= rng_state << 13; rng_state ^= rng_state >> 7; rng_state ^= rng_state << 17;
            ((u8*)a0)[i] = (u8)rng_state;
        }
        return (long long)a1;
    case 257: case 2: case 89: case 267: return L_ENOENT;      // openat, open, readlink(at)
    case 60: case 231:                                       // exit, exit_group
        fflush(stdout);
        print_stats();
        ExitProcess((UINT)a0);
    default: {
        static bool seen[512];
        if (nr < 512 && !seen[nr]) { seen[nr] = true; fprintf(stderr, "[dbt] unimplemented syscall %llu\n", (unsigned long long)nr); }
        return L_ENOSYS;
    }
    }
}

static void print_stats() {
    fprintf(stderr,
            "[dbt] %llu blocks, %llu guest bytes -> %llu host bytes, translation %.2f ms (%.2f us/block)\n"
            "[dbt] exits: direct %llu, indirect miss %llu, syscall %llu; links %llu\n",
            (unsigned long long)st_blocks, (unsigned long long)st_guest_bytes, (unsigned long long)st_host_bytes,
            qpc_ms(st_xlate_ticks.QuadPart), st_blocks ? qpc_ms(st_xlate_ticks.QuadPart) * 1000.0 / st_blocks : 0.0,
            (unsigned long long)st_exits[K_DIRECT], (unsigned long long)st_exits[K_INDIRECT],
            (unsigned long long)st_exits[K_SYSCALL], (unsigned long long)st_links);
    fflush(stderr);
}

static LONG WINAPI on_fault(EXCEPTION_POINTERS* ep) {
    u64 pc = ep->ContextRecord->Rip;
    u64 bh = 0, bg = 0;
    for (auto& s : starts) if (s.first <= pc && s.first > bh) { bh = s.first; bg = s.second; }
    fprintf(stderr, "[dbt] exception %08lx at host %llx (block for guest %llx +%llx), addr %llx\n",
            ep->ExceptionRecord->ExceptionCode, (unsigned long long)pc, (unsigned long long)bg,
            (unsigned long long)(pc - bh), (unsigned long long)ep->ExceptionRecord->ExceptionInformation[1]);
    print_stats();
    ExitProcess(98);
}

// ---- ELF loading ----
struct Ehdr { u8 ident[16]; uint16_t type, machine; u32 version; u64 entry, phoff, shoff; u32 flags; uint16_t ehsize, phentsize, phnum, shentsize, shnum, shstrndx; };
struct Phdr { u32 type, flags; u64 offset, vaddr, paddr, filesz, memsz, align; };

int main(int argc, char** argv) {
    if (argc < 2) die("usage: dbt <static x86_64 ELF> [args]");
    FILE* f = fopen(argv[1], "rb");
    if (!f) die("cannot open %s", argv[1]);
    std::vector<u8> img;
    fseek(f, 0, SEEK_END);
    img.resize(ftell(f));
    fseek(f, 0, SEEK_SET);
    fread(img.data(), 1, img.size(), f);
    fclose(f);
    Ehdr* eh = (Ehdr*)img.data();
    if (memcmp(eh->ident, "\x7f" "ELF", 4) || eh->machine != 62 || eh->type != 2) die("not a static x86_64 ET_EXEC");
    Phdr* ph = (Phdr*)(img.data() + eh->phoff);
    u64 lo = ~0ull, hi = 0;
    for (int i = 0; i < eh->phnum; i++) if (ph[i].type == 1) {
        lo = ph[i].vaddr < lo ? ph[i].vaddr : lo;
        hi = ph[i].vaddr + ph[i].memsz > hi ? ph[i].vaddr + ph[i].memsz : hi;
    }
    lo &= ~0xFFFFull;
    hi = (hi + 0xFFFF) & ~0xFFFFull;
    if (hi > TABLE_ADDR) die("guest image must end below %llx", (unsigned long long)TABLE_ADDR);
    if (!VirtualAlloc((void*)lo, hi - lo, MEM_RESERVE | MEM_COMMIT, PAGE_EXECUTE_READWRITE))
        die("cannot map guest image at %llx (%lu)", (unsigned long long)lo, GetLastError());
    for (int i = 0; i < eh->phnum; i++) if (ph[i].type == 1)
        memcpy((void*)ph[i].vaddr, img.data() + ph[i].offset, ph[i].filesz);
    if (!VirtualAlloc((void*)TABLE_ADDR, (TABLE_MASK + 1) * sizeof(Entry), MEM_RESERVE | MEM_COMMIT, PAGE_READWRITE) ||
        !VirtualAlloc((void*)CTX_ADDR, 0x10000, MEM_RESERVE | MEM_COMMIT, PAGE_READWRITE) ||
        !VirtualAlloc((void*)CACHE_ADDR, CACHE_SIZE, MEM_RESERVE | MEM_COMMIT, PAGE_EXECUTE_READWRITE))
        die("cannot map translator regions (%lu)", GetLastError());
    cache_cur = (u8*)CACHE_ADDR;
    cache_end = cache_cur + CACHE_SIZE;
    ZydisDecoderInit(&decoder, ZYDIS_MACHINE_MODE_LONG_64, ZYDIS_STACK_WIDTH_64);
    AddVectoredExceptionHandler(1, on_fault);
    emit_thunk();

    // Initial stack: argc, argv, envp, auxv (what bionic's static start-up reads).
    const u64 stack_size = 8 << 20;
    u8* stack = (u8*)VirtualAlloc(nullptr, stack_size, MEM_RESERVE | MEM_COMMIT, PAGE_READWRITE);
    u8* sp = stack + stack_size;
    auto push_str = [&](const char* s) { size_t n = strlen(s) + 1; sp -= n; memcpy(sp, s, n); return (u64)sp; };
    std::vector<u64> av;
    for (int i = 1; i < argc; i++) av.push_back(push_str(argv[i]));
    u64 env0 = push_str("PATH=/system/bin");
    sp -= 16;
    u64 random = (u64)sp;
    for (int i = 0; i < 16; i++) sp[i] = (u8)(i * 37 + 11);
    sp = (u8*)((u64)sp & ~15ull);
    std::vector<u64> w;
    w.push_back(av.size());
    for (u64 a : av) w.push_back(a);
    w.push_back(0);
    w.push_back(env0);
    w.push_back(0);
    u64 aux[][2] = { {3, lo + eh->phoff}, {4, sizeof(Phdr)}, {5, eh->phnum}, {6, 4096}, {9, eh->entry},
                     {25, random}, {23, 0}, {11, 0}, {12, 0}, {13, 0}, {14, 0}, {16, 0}, {0, 0} };
    for (auto& a : aux) { w.push_back(a[0]); w.push_back(a[1]); }
    if (w.size() & 1) w.push_back(0);
    sp -= w.size() * 8;
    memcpy(sp, w.data(), w.size() * 8);

    memset(C, 0, sizeof *C);
    C->gpr[4] = (u64)sp;
    C->rflags = 0x202;
    // A valid xsave image of the current (default) state for the first xrstor.
    int ci[4];
    __cpuidex(ci, 0xD, 0);
    if ((u64)ci[1] > 0xF000) die("xsave area too large (%d)", ci[1]);
    memset((void*)XSAVE_ADDR, 0, ci[1]);
    _xsave64((void*)XSAVE_ADDR, ~0ull);
    C->jmp_target = translate(eh->entry);
    ((void (*)())ENTER)();
    die("returned from the guest");
}
