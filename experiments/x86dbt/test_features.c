// End-to-end test for x86dbt: dynamic linking, multithreading, signals (SIGSEGV + rt_sigreturn),
// gs: segment emulation, and JIT / self-modifying code write-protection invalidation.
#define _GNU_SOURCE
#include <dlfcn.h>
#include <pthread.h>
#include <signal.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>
#include <sys/syscall.h>
#include <ucontext.h>
#include <unistd.h>

// ---- 1. Multithreading + TLS + futex ----
static pthread_mutex_t g_mu = PTHREAD_MUTEX_INITIALIZER;
static long g_sum = 0;
static __thread long tls_acc = 0;

static void* worker(void* arg) {
    long id = (long)(intptr_t)arg;
    tls_acc = id * 1000;
    for (int i = 0; i < 10000; i++) tls_acc += 1;
    pthread_mutex_lock(&g_mu);
    g_sum += tls_acc;
    pthread_mutex_unlock(&g_mu);
    return (void*)(intptr_t)tls_acc;
}

static int test_threads(void) {
    pthread_t th[4];
    for (long i = 0; i < 4; i++) {
        if (pthread_create(&th[i], NULL, worker, (void*)(intptr_t)(i + 1)) != 0) {
            printf("[FAIL] pthread_create %ld\n", i);
            return 1;
        }
    }
    long expected = 0;
    for (long i = 0; i < 4; i++) {
        void* ret = NULL;
        pthread_join(th[i], &ret);
        long want = (i + 1) * 1000 + 10000;
        if ((long)(intptr_t)ret != want) {
            printf("[FAIL] thread %ld ret=%ld want=%ld\n", i, (long)(intptr_t)ret, want);
            return 1;
        }
        expected += want;
    }
    if (g_sum != expected) {
        printf("[FAIL] g_sum=%ld expected=%ld\n", g_sum, expected);
        return 1;
    }
    printf("[PASS] threads + TLS + mutex (4 threads, sum=%ld)\n", g_sum);
    return 0;
}

// ---- 2. Signal handling (SIGSEGV -> fix register in ucontext_t -> rt_sigreturn) ----
static volatile int g_sig_caught = 0;
static int g_fallback_val = 1234;

static void segv_handler(int sig, siginfo_t* info, void* uctx) {
    ucontext_t* uc = (ucontext_t*)uctx;
    if (sig == SIGSEGV && info->si_addr == NULL) {
        g_sig_caught = 1;
        // Fix RAX (which held NULL) to point to g_fallback_val so `mov eax, [rax]` succeeds on resume.
        uc->uc_mcontext.gregs[REG_RAX] = (greg_t)(uintptr_t)&g_fallback_val;
    }
}

static int test_signals(void) {
    struct sigaction sa;
    memset(&sa, 0, sizeof sa);
    sa.sa_sigaction = segv_handler;
    sa.sa_flags = SA_SIGINFO;
    if (sigaction(SIGSEGV, &sa, NULL) != 0) {
        printf("[FAIL] sigaction\n");
        return 1;
    }
    int val = 0;
    __asm__ volatile(
        "xor %%rax, %%rax\n"
        "mov (%%rax), %0\n"
        : "=r"(val)
        :
        : "rax", "memory"
    );
    if (!g_sig_caught || val != 1234) {
        printf("[FAIL] signal caught=%d val=%d\n", g_sig_caught, val);
        return 1;
    }
    printf("[PASS] SIGSEGV + ucontext_t + rt_sigreturn (recovered val=%d)\n", val);
    return 0;
}

// ---- 3. JIT / Self-modifying code (VEH write-protection invalidation) ----
static int test_jit(void) {
    unsigned char* code = (unsigned char*)mmap(NULL, 4096, PROT_READ | PROT_WRITE | PROT_EXEC,
                                               MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
    if (code == MAP_FAILED) {
        printf("[FAIL] mmap RWX\n");
        return 1;
    }
    // mov eax, 42; ret
    unsigned char fn1[] = {0xB8, 42, 0, 0, 0, 0xC3};
    memcpy(code, fn1, sizeof fn1);
    int (*fn)(void) = (int (*)(void))code;
    int r1 = fn();

    // Overwrite in place: mov eax, 99; ret (triggers VEH write-protection invalidation!)
    unsigned char fn2[] = {0xB8, 99, 0, 0, 0, 0xC3};
    memcpy(code, fn2, sizeof fn2);
    int r2 = fn();

    munmap(code, 4096);
    if (r1 != 42 || r2 != 99) {
        printf("[FAIL] jit r1=%d r2=%d\n", r1, r2);
        return 1;
    }
    printf("[PASS] JIT / self-modifying code (r1=%d -> r2=%d)\n", r1, r2);
    return 0;
}

// ---- 4. Dynamic linking (dlopen / dlsym) ----
static int test_dlopen(void) {
    void* h = dlopen("libm.so", RTLD_NOW);
    if (!h) {
        printf("[FAIL] dlopen libm.so: %s\n", dlerror());
        return 1;
    }
    double (*my_sqrt)(double) = (double (*)(double))dlsym(h, "sqrt");
    if (!my_sqrt) {
        printf("[FAIL] dlsym sqrt\n");
        return 1;
    }
    double r = my_sqrt(144.0);
    dlclose(h);
    if (r < 11.999 || r > 12.001) {
        printf("[FAIL] sqrt(144)=%f\n", r);
        return 1;
    }
    printf("[PASS] dynamic linking + dlopen(libm.so) sqrt(144)=%.1f\n", r);
    return 0;
}

// ---- 5. gs: segment emulation (used by ART on x86_64) ----
static int test_gs_segment(void) {
    uint64_t buf[4] = {0x1122334455667788ULL, 0xCAFEBABEDEADBEEFULL, 0, 0};
    if (syscall(SYS_arch_prctl, 0x1001 /* ARCH_SET_GS */, (uintptr_t)buf) != 0) {
        printf("[FAIL] arch_prctl ARCH_SET_GS\n");
        return 1;
    }
    uint64_t v0 = 0, v1 = 0;
    __asm__ volatile(
        "mov %%gs:0, %0\n"
        "mov %%gs:8, %1\n"
        : "=r"(v0), "=r"(v1)
    );
    if (v0 != 0x1122334455667788ULL || v1 != 0xCAFEBABEDEADBEEFULL) {
        printf("[FAIL] gs: read v0=%llx v1=%llx\n", (unsigned long long)v0, (unsigned long long)v1);
        return 1;
    }
    printf("[PASS] gs: segment emulation (ART thread pointer, v1=0x%llx)\n", (unsigned long long)v1);
    return 0;
}

int main(void) {
    int fails = 0;
    fails += test_dlopen();
    fails += test_threads();
    fails += test_signals();
    fails += test_jit();
    fails += test_gs_segment();
    printf(fails == 0 ? "ALL TESTS PASSED\n" : "FAILED (%d)\n", fails);
    return fails;
}
