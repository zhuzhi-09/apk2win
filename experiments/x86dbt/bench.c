// CPU benchmark for the x86-to-x86 translator feasibility test (see README.md).
// The same source is built three ways with the NDK clang at -O2: x86_64 Android (run by
// dbt.exe), arm64 Android (run by wkernel/dynarmic) and native Windows (the baseline).
// Each phase prints its best time over REPS runs, so first-run translation shows separately.
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#ifdef _WIN32
#include <windows.h>
static double now_ms(void) {
    static LARGE_INTEGER f;
    LARGE_INTEGER c;
    if (!f.QuadPart) QueryPerformanceFrequency(&f);
    QueryPerformanceCounter(&c);
    return (double)c.QuadPart * 1000.0 / (double)f.QuadPart;
}
#define TLS _declspec(thread)
#else
#include <time.h>
static double now_ms(void) {
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return ts.tv_sec * 1000.0 + ts.tv_nsec / 1e6;
}
#define TLS __thread
#endif

#define REPS 5
static volatile uint64_t sink;

// 1. Integer loop: sieve of Eratosthenes.
static uint64_t sieve(void) {
    enum { N = 4000000 };
    static uint8_t comp[N];
    memset(comp, 0, sizeof comp);
    uint64_t count = 0;
    for (uint32_t i = 2; i < N; i++) {
        if (comp[i]) continue;
        count += i;
        for (uint64_t j = (uint64_t)i * i; j < N; j += i) comp[j] = 1;
    }
    return count;
}

// 2. Direct calls (not inlined) and indirect calls through a table, like virtual dispatch.
__attribute__((noinline)) static uint64_t f_add(uint64_t a, uint64_t b) { return a + b; }
__attribute__((noinline)) static uint64_t f_xor(uint64_t a, uint64_t b) { return (a ^ b) * 3; }
__attribute__((noinline)) static uint64_t f_mix(uint64_t a, uint64_t b) { return (a << 7) ^ (b >> 3) ^ a; }
__attribute__((noinline)) static uint64_t f_sub(uint64_t a, uint64_t b) { return a - b + 11; }
typedef uint64_t (*op_fn)(uint64_t, uint64_t);
static op_fn ops[4] = { f_add, f_xor, f_mix, f_sub };
__attribute__((noinline)) static uint64_t fib(uint32_t n) { return n < 2 ? n : fib(n - 1) + fib(n - 2); }
static uint64_t calls(void) {
    uint64_t acc = 1;
    for (uint32_t i = 0; i < 20000000; i++) acc = ops[(acc ^ i) & 3](acc, i);
    return acc + fib(27);
}

// 3. qsort with a comparator callback.
static int cmp_u32(const void *a, const void *b) {
    uint32_t x = *(const uint32_t *)a, y = *(const uint32_t *)b;
    return x < y ? -1 : x > y;
}
static uint64_t sorting(void) {
    enum { N = 400000 };
    static uint32_t v[N];
    uint32_t s = 12345;
    for (int i = 0; i < N; i++) { s = s * 1103515245u + 12345u; v[i] = s; }
    qsort(v, N, sizeof v[0], cmp_u32);
    return v[0] ^ v[N / 2] ^ v[N - 1];
}

// 4. memcpy / memmove / strlen / memchr over buffers (libc's SIMD routines).
static uint64_t memory(void) {
    enum { N = 1 << 20 };
    static char a[N], b[N];
    for (int i = 0; i < N; i++) a[i] = (char)('a' + i % 23);
    a[N - 1] = 0;
    uint64_t acc = 0;
    for (int r = 0; r < 200; r++) {
        memcpy(b, a, N);
        memmove(b + 1, b, N - 1);
        acc += strlen(a + (r & 63));
        acc += (uint64_t)(char *)memchr(b, 'w', N) - (uint64_t)b;
    }
    return acc;
}

// 5. Hash table (open addressing) with string keys: loads, compares, branches.
static uint64_t hashing(void) {
    enum { CAP = 1 << 16, KEYS = 40000 };
    static char keys[CAP][16];
    static uint32_t vals[CAP];
    memset(keys, 0, sizeof keys);
    uint64_t acc = 0;
    char k[16];
    for (int round = 0; round < 8; round++) {
        for (int i = 0; i < KEYS; i++) {
            int n = snprintf(k, sizeof k, "key%d", (i * 7919) % KEYS);
            uint32_t h = 2166136261u;
            for (int j = 0; j < n; j++) h = (h ^ (uint8_t)k[j]) * 16777619u;
            for (uint32_t p = h & (CAP - 1);; p = (p + 1) & (CAP - 1)) {
                if (!keys[p][0]) { memcpy(keys[p], k, 16); vals[p] = i; break; }
                if (!strcmp(keys[p], k)) { acc += vals[p]; vals[p] = i; break; }
            }
        }
    }
    return acc;
}

// 6. Thread-local variable access (the fs-relative path on x86_64 Linux).
static TLS uint64_t tls_counter;
__attribute__((noinline)) static void tls_bump(uint64_t v) { tls_counter += v; }
static uint64_t tls(void) {
    for (uint32_t i = 0; i < 30000000; i++) tls_bump(i);
    return tls_counter;
}

struct phase { const char *name; uint64_t (*fn)(void); };
static const struct phase phases[] = {
    { "sieve", sieve }, { "calls", calls }, { "qsort", sorting },
    { "memory", memory }, { "hash", hashing }, { "tls", tls },
};

int main(void) {
    double total_first = 0, total_best = 0;
    for (size_t p = 0; p < sizeof phases / sizeof phases[0]; p++) {
        double first = 0, best = 1e30;
        uint64_t result = 0;
        for (int r = 0; r < REPS; r++) {
            double t0 = now_ms();
            uint64_t v = phases[p].fn();
            if (r == 0) result = v;
            sink += v;
            double t = now_ms() - t0;
            if (r == 0) first = t;
            if (t < best) best = t;
        }
        total_first += first;
        total_best += best;
        printf("%-7s first %8.1f ms   best %8.1f ms   = %llu\n", phases[p].name, first, best,
               (unsigned long long)result);
    }
    printf("%-7s first %8.1f ms   best %8.1f ms   (sink %llu)\n", "TOTAL", total_first, total_best,
           (unsigned long long)sink);
    return 0;
}
