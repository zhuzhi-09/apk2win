// What an arm64 program finds: run it on a phone and in ours, and compare. It changes nothing.
#define _GNU_SOURCE
#include <dlfcn.h>
#include <elf.h>
#include <errno.h>
#include <fcntl.h>
#include <link.h>
#include <pthread.h>
#include <setjmp.h>
#include <signal.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/auxv.h>
#include <sys/mman.h>
#include <sys/prctl.h>
#include <sys/ptrace.h>
#include <sys/syscall.h>
#include <sys/utsname.h>
#include <sys/wait.h>
#include <time.h>
#include <ucontext.h>
#include <unistd.h>
#define SECTION(n) printf("=== %s\n", n), fflush(stdout)
#define MRS(r) ({ uint64_t v; asm volatile("mrs %0, " r : "=r"(v)); v; })

static volatile int got, code_;
static volatile uint64_t fault_pc, fault_addr, x20_, sp_, pstate_, esr_;
static volatile int has_fpsimd, skip = 4;
static void on_signal(int s, siginfo_t *i, void *p) {
    ucontext_t *u = p;
    got = s; code_ = i->si_code; fault_addr = (uint64_t)i->si_addr;
    fault_pc = u->uc_mcontext.pc; x20_ = u->uc_mcontext.regs[20]; sp_ = u->uc_mcontext.sp; pstate_ = u->uc_mcontext.pstate;
    has_fpsimd = 0; esr_ = 0;
    for (uint8_t *q = u->uc_mcontext.__reserved; q < u->uc_mcontext.__reserved + sizeof u->uc_mcontext.__reserved;) {
        struct _aarch64_ctx *h = (void *)q;
        if (!h->magic || !h->size) break;
        if (h->magic == 0x46508001) has_fpsimd = 1;
        if (h->magic == 0x45535201) esr_ = ((uint64_t *)q)[1];
        q += h->size;
    }
    if (!skip) return; // not one of TRY's: its registers are in use
    u->uc_mcontext.regs[21] = 0x1234;
    u->uc_mcontext.pc += skip;
}
#define TRY(name, before, insn) do { \
    got = 0; uint64_t r21, at; \
    asm volatile("mov x20, #0x77\n mov x21, #0\n " before "\n adr %1, 1f\n 1: " insn "\n mov %0, x21\n" : "=&r"(r21), "=&r"(at) : : "x20", "x21", "x0", "x1", "memory", "cc"); \
    printf("%s: signal %d code %d, pc %s, x20 %s, x21 set by the handler %s, fpsimd %d, esr class %llx, address %s\n", name, got, code_, got ? fault_pc == at ? "exact" : "OFF" : "-", got ? x20_ == 0x77 ? "exact" : "OFF" : "-", \
        got ? r21 == 0x1234 ? "yes" : "NO" : "-", has_fpsimd, (unsigned long long)(got ? esr_ >> 26 : 0), got ? fault_addr == at ? "pc" : fault_addr == 0 ? "0" : fault_addr == 0x10 ? "0x10" : "other" : "-"); fflush(stdout); } while (0)

static int modules, own;
static int each(struct dl_phdr_info *i, size_t n, void *p) { modules++; if (i->dlpi_name && strstr(i->dlpi_name, "libc.so")) own++; return 0; }
static void *thread(void *p) { *(int *)p = gettid() != getpid(); return p; }

int main(int argc, char **argv) {
    char line[512];
    SECTION("auxv");
    printf("hwcap %lx hwcap2 %lx platform %s pagesz %lu clktck %lu secure %lu sysinfo_ehdr %d minsigstksz %lu\n", getauxval(AT_HWCAP), getauxval(AT_HWCAP2), (char *)getauxval(AT_PLATFORM), getauxval(AT_PAGESZ), getauxval(AT_CLKTCK), getauxval(AT_SECURE), getauxval(33) != 0, getauxval(51));
    SECTION("uname");
    struct utsname u; uname(&u); printf("%s %s\n", u.sysname, u.machine);
    SECTION("cpuinfo");
    FILE *f = fopen("/proc/cpuinfo", "r");
    for (int n = 0; f && fgets(line, sizeof line, f) && n < 10; n++) printf("%s", line);
    if (f) fclose(f);
    SECTION("maps");
    int r = 0, x = 0, wx = 0, all = 0; f = fopen("/proc/self/maps", "r");
    while (f && fgets(line, sizeof line, f)) {
        char prot[8]; unsigned long a, b; sscanf(line, "%lx-%lx %7s", &a, &b, prot); all++; x += prot[2] == 'x'; wx += prot[2] == 'x' && prot[1] == 'w';
        if ((uint64_t)main >= a && (uint64_t)main < b) printf("main in: %s %s", prot, strchr(line, '/') ? strrchr(line, '/') : "no file\n");
        if ((uint64_t)fopen >= a && (uint64_t)fopen < b) printf("libc in: %s %s", prot, strchr(line, '/') ? strrchr(line, '/') : "no file\n");
    }
    if (f) fclose(f);
    printf("exec and write: %d\n", wx);
    SECTION("registers");
    printf("ctr %llx dczid %llx cntfrq %llu\n", (unsigned long long)MRS("ctr_el0"), (unsigned long long)MRS("dczid_el0"), (unsigned long long)MRS("cntfrq_el0"));
    printf("tpidr %s fpcr %llx fpsr %llx nzcv ok\n", MRS("tpidr_el0") ? "set" : "0", (unsigned long long)MRS("fpcr"), (unsigned long long)MRS("fpsr"));
    if (getauxval(AT_HWCAP) & (1 << 11)) printf("midr %llx isar0 %llx pfr0 %llx mmfr0 %llx\n", (unsigned long long)MRS("midr_el1"), (unsigned long long)MRS("id_aa64isar0_el1"), (unsigned long long)MRS("id_aa64pfr0_el1"), (unsigned long long)MRS("id_aa64mmfr0_el1"));
    uint64_t c0 = MRS("cntvct_el0"); struct timespec t0, t1; clock_gettime(CLOCK_MONOTONIC, &t0); usleep(50000); uint64_t c1 = MRS("cntvct_el0"); clock_gettime(CLOCK_MONOTONIC, &t1);
    double s1 = (c1 - c0) / (double)MRS("cntfrq_el0"), s2 = (t1.tv_sec - t0.tv_sec) + (t1.tv_nsec - t0.tv_nsec) / 1e9;
    printf("counter and clock agree: %s\n", s1 / s2 > 0.95 && s1 / s2 < 1.05 ? "yes" : "NO");
    SECTION("signals");
    struct sigaction a = {.sa_sigaction = on_signal, .sa_flags = SA_SIGINFO}, old;
    int sigs[] = {SIGSEGV, SIGILL, SIGTRAP, SIGBUS, SIGFPE};
    for (int i = 0; i < 5; i++) sigaction(sigs[i], &a, &old);
    TRY("read of 0", "mov x0, #0", "ldr x1, [x0]");
    skip = 4;
    TRY("brk 0", "nop", "brk #0");
    TRY("brk 1000", "nop", "brk #1000");
    TRY("udf", "nop", ".inst 0x00000000");
    TRY("bad opcode", "nop", ".inst 0xffffffff");
    TRY("hlt", "nop", "hlt #0");
    TRY("write to 0x10", "mov x0, #0x10", "str x1, [x0]");
    TRY("privileged", "nop", "mrs x0, sctlr_el1");
    SECTION("sigqueue");
    got = 0; sigaction(SIGUSR1, &a, NULL); skip = 0; raise(SIGUSR1); printf("raise: %d code %d\n", got, code_); skip = 4;
    SECTION("code made at run time");
    uint32_t *m = mmap(0, 8192, PROT_READ | PROT_WRITE | PROT_EXEC, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
    printf("rwx memory: %s\n", m == MAP_FAILED ? strerror(errno) : "ok");
    if (m == MAP_FAILED) m = mmap(0, 8192, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
    int ok = 1;
    for (int i = 0; i < 200; i++) {
        mprotect(m, 8192, PROT_READ | PROT_WRITE);
        m[0] = 0x52800000 | i << 5; m[1] = 0xd65f03c0; // mov w0, #i; ret
        __builtin___clear_cache((char *)m, (char *)(m + 2));
        if (mprotect(m, 8192, PROT_READ | PROT_EXEC)) { printf("mprotect: %s\n", strerror(errno)); break; }
        ok &= ((int (*)(void))m)() == i;
    }
    printf("changed 200 times: %s\n", ok ? "right each time" : "WRONG");
    mprotect(m, 8192, PROT_READ | PROT_WRITE | PROT_EXEC);
    ok = 1;
    for (int i = 0; i < 200; i++) { m[0] = 0x52800000 | i << 5; __builtin___clear_cache((char *)m, (char *)(m + 1)); ok &= ((int (*)(void))m)() == i; }
    printf("changed in place: %s\n", ok ? "right each time" : "WRONG");
    got = 0; mprotect(m, 4096, PROT_NONE); void (*volatile nx)(void) = (void (*)(void))m; (void)nx;
    volatile int v = 0; (void)v;
    SECTION("system calls");
    long ret;
#define SYS(n, ...) (errno = 0, ret = syscall(n, ##__VA_ARGS__), ret < 0 ? strerror(errno) : "ok")
    printf("getpid by svc: "); { register long x8 asm("x8") = 172, x0 asm("x0"); asm volatile("svc #0" : "=r"(x0) : "r"(x8) : "memory"); printf("%s\n", x0 == getpid() ? "same" : "OTHER"); }
    printf("no such call: "); { register long x8 asm("x8") = 9999, x0 asm("x0") = 0; asm volatile("svc #0" : "+r"(x0) : "r"(x8) : "memory"); printf("%ld\n", x0); }
    printf("prctl dumpable %d, no_new_privs %d, name %d, seccomp %d (%s)\n", prctl(PR_GET_DUMPABLE), prctl(PR_GET_NO_NEW_PRIVS, 0, 0, 0, 0), prctl(PR_GET_NAME, line), prctl(PR_GET_SECCOMP), line);
    printf("tagged address ctrl %d, pac keys %d\n", prctl(56, 0, 0, 0, 0), prctl(54, 0, 0, 0, 0));
    char src[16] = "0123456789", dst[16] = ""; struct iovec l = {dst, 10}, q = {src, 10};
    printf("process_vm_readv self: %s %s\n", SYS(__NR_process_vm_readv, getpid(), &l, 1, &q, 1, 0), dst);
    int mem = open("/proc/self/mem", O_RDONLY); memset(dst, 0, 16); printf("/proc/self/mem: %ld %s\n", (long)pread64(mem, dst, 10, (off64_t)(uintptr_t)src), dst); close(mem);
    printf("membarrier %s, getrandom %s, memfd %s, pidfd_open %s, close_range %s, openat2 %s, clone3 %s, rseq %s, userfaultfd %s, perf %s\n", SYS(__NR_membarrier, 0, 0, 0) , SYS(__NR_getrandom, dst, 8, 0), SYS(__NR_memfd_create, "x", 0), SYS(434, getpid(), 0), SYS(436, 900, 901, 0), SYS(437, -100, "/", 0, 0), SYS(435, 0, 0), SYS(293, 0, 0, 0, 0), SYS(282, 1), SYS(241, 0, 0, -1, -1, 0));
    pid_t k = fork();
    if (!k) _exit(7);
    int st = 0; waitpid(k, &st, 0); printf("child: %d\n", WEXITSTATUS(st));
    k = fork();
    if (!k) { long t = ptrace(PTRACE_TRACEME, 0, 0, 0); _exit(t ? 100 + errno : 5); }
    waitpid(k, &st, 0); printf("traceme: %d\n", WEXITSTATUS(st));
    k = fork();
    if (!k) { sleep(1); _exit(0); }
    errno = 0; ret = ptrace(PTRACE_ATTACH, k, 0, 0); printf("attach: %ld %s\n", ret, ret ? strerror(errno) : "");
    if (!ret) { waitpid(k, &st, 0); struct { uint64_t r[34]; } regs; struct iovec io = {&regs, sizeof regs}; errno = 0; long g = ptrace(PTRACE_GETREGSET, k, (void *)NT_PRSTATUS, &io); printf("stopped %d by %d, registers: %ld %s, %zu bytes\n", WIFSTOPPED(st), WSTOPSIG(st), g, g ? strerror(errno) : "", io.iov_len); ptrace(PTRACE_DETACH, k, 0, 0); }
    kill(k, SIGKILL); waitpid(k, &st, 0);
    SECTION("libraries");
    dl_iterate_phdr(each, 0); printf("modules %s, libc once: %s\n", modules > 2 ? "some" : "FEW", own == 1 ? "yes" : "NO");
    Dl_info d; printf("dladdr(fopen): %s\n", dladdr((void *)fopen, &d) && d.dli_fname ? strrchr(d.dli_fname, '/') : "nothing");
    void *lc = dlopen("libc.so", RTLD_NOW); printf("libc by dlsym: %s\n", lc && dlsym(lc, "fopen") == (void *)fopen ? "the same" : "OTHER");
    printf("fopen begins with %08x, open %08x, mprotect %08x\n", *(uint32_t *)fopen, *(uint32_t *)open, *(uint32_t *)mprotect);
    // Is the code of libc in memory what is in its file?
    if (dladdr((void *)fopen, &d)) {
        int fd = open(d.dli_fname, O_RDONLY); Elf64_Ehdr *e = fd < 0 ? MAP_FAILED : mmap(0, 1 << 21, PROT_READ, MAP_PRIVATE, fd, 0);
        printf("libc's file: %s\n", d.dli_fname);
        if (e != MAP_FAILED) { Elf64_Phdr *ph = (void *)((char *)e + e->e_phoff); for (int i = 0; i < e->e_phnum; i++) if (ph[i].p_type == PT_LOAD && ph[i].p_flags & PF_X) { long diff = 0; for (size_t o = 0; o + 4 <= ph[i].p_filesz; o += 4) diff += *(uint32_t *)((char *)e + ph[i].p_offset + o) != *(uint32_t *)((char *)d.dli_fbase + ph[i].p_vaddr + o); printf("code of libc: machine %d, %ld words differ\n", e->e_machine, diff); } }
    }
    SECTION("threads");
    pthread_t t; int other = 0; pthread_create(&t, 0, thread, &other); pthread_join(t, 0); printf("another tid: %s\n", other ? "yes" : "NO");
    pthread_attr_t at; void *sb; size_t sz; pthread_getattr_np(pthread_self(), &at); pthread_attr_getstack(&at, &sb, &sz); printf("main stack %s, sp inside: %s\n", sz > 1 << 20 ? "large" : "small", (char *)&at > (char *)sb && (char *)&at < (char *)sb + sz ? "yes" : "NO");
    SECTION("end");
    return 0;
}
