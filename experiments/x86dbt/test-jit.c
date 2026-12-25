// Code that is written while other code on the same page runs, as JIT compilers do it: functions are added,
// changed, called directly and through pointers, from several threads, also across the end of a page.
#define _GNU_SOURCE
#include <pthread.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>
#include <time.h>
#include <unistd.h>
#include <sys/syscall.h>

typedef int (*Fn)(void);
enum { PAGES = 8, SLOT = 32, SLOTS = PAGES * 4096 / SLOT };
static uint8_t *rw, *rx;
static int bad;
static double now(void) { struct timespec t; clock_gettime(CLOCK_MONOTONIC, &t); return t.tv_sec * 1e3 + t.tv_nsec / 1e6; }
static void check(int ok, const char *what) { printf("[%s] %s\n", ok ? "PASS" : "FAIL", what); bad += !ok; }
static Fn put(uint8_t *w, uint8_t *x, int at, int value) { // mov eax, value; ret
    uint8_t c[6] = {0xB8, 0, 0, 0, 0, 0xC3};
    memcpy(c + 1, &value, 4);
    memcpy(w + at, c, 6);
    __builtin___clear_cache((char *)x + at, (char *)x + at + 6);
    return (Fn)(x + at);
}
static Fn put_call(int at, int to, int add) { // sub rsp,8; call to; add eax, add; add rsp,8; ret
    uint8_t c[18] = {0x48, 0x83, 0xEC, 8, 0xE8, 0, 0, 0, 0, 5, 0, 0, 0, 0, 0x48, 0x83, 0xC4, 8};
    int rel = to - (at + 9);
    memcpy(c + 5, &rel, 4);
    memcpy(c + 10, &add, 4);
    memcpy(rw + at, c, 18);
    rw[at + 18] = 0xC3;
    return (Fn)(rx + at);
}
static int call(Fn f) { return f(); } // one indirect call for all
static __attribute__((noinline)) int call2(Fn f) { asm volatile(""); return f() + 0; }

static uint8_t *trw, *trx;
static int wrong;
static void *worker(void *p) { // each thread has every fourth function of the pages that all share
    int me = (int)(intptr_t)p, v[SLOTS] = {0};
    unsigned seed = 7 + me;
    for (int i = 0; i < 30000; i++) {
        int k = (rand_r(&seed) % (SLOTS / 4)) * 4 + me;
        if (!v[k] || rand_r(&seed) % 8 == 0) { v[k] = (i << 2 | me) + 1; put(trw, trx, k * SLOT, v[k]); }
        for (int n = 0; n < 4; n++) {
            int q = (rand_r(&seed) % (SLOTS / 4)) * 4 + me;
            if (v[q] && call((Fn)(trx + q * SLOT)) != v[q]) __atomic_fetch_add(&wrong, 1, __ATOMIC_RELAXED);
        }
    }
    return 0;
}
// Every byte that is written next to code in use arrives, whatever writes it.
static void *writer(void *p) {
    int me = (int)(intptr_t)p;
    unsigned seed = 99 + me;
    uint8_t want[4096], *w = trw + 4096 * 2 * me, *x = trx + 4096 * 2 * me; // two pages: half of the slots have code
    memcpy(want, w, 4096);
    for (int i = 0; i < 20000; i++) {
        int k = rand_r(&seed) % 8, at = 2048 + rand_r(&seed) % 1600, n = 1 + rand_r(&seed) % 300;
        if (rand_r(&seed) % 4 == 0) { int s = rand_r(&seed) % 60; put(w, x, s * SLOT, i); memcpy(want + s * SLOT, w + s * SLOT, 6); if (call((Fn)(x + s * SLOT)) != i) __atomic_fetch_add(&wrong, 1, __ATOMIC_RELAXED); }
        uint8_t from[320];
        for (int b = 0; b < n + 8; b += 4) { int r = rand_r(&seed); memcpy(from + b, &r, 4); }
        uint64_t v; memcpy(&v, from, 8);
        register uint64_t r9v asm("r9") = v; register uint64_t bpv asm("r13") = v;
        if (k == 0) { asm volatile("movb %%sil, (%0)" : : "r"(w + at), "S"(v) : "memory"); n = 1; }
        else if (k == 1) { asm volatile("movw %w1, (%0)" : : "r"(w + at), "r"(r9v) : "memory"); n = 2; }
        else if (k == 2) { asm volatile("movl %k1, (%0,%2,4)" : : "r"(w + at - 40), "r"(bpv), "r"(10L) : "memory"); n = 4; }
        else if (k == 3) { asm volatile("movq %1, (%0)" : : "r"(w + at), "c"(v) : "memory"); n = 8; }
        else if (k == 4) { asm volatile("movups (%1), %%xmm13; movups %%xmm13, (%0)" : : "r"(w + at), "r"(from) : "memory", "xmm13"); n = 16; }
        else if (k == 5) { asm volatile("vmovdqu (%1), %%ymm9; vmovdqu %%ymm9, (%0); vzeroupper" : : "r"(w + at), "r"(from) : "memory", "xmm9"); n = 32; }
        else if (k == 6) { asm volatile("movb $0x81, (%0); movl $0x87654321, 1(%0); movq $-5, 5(%0)" : : "r"(w + at) : "memory"); n = 13; from[0] = 0x81; int c = 0x87654321; memcpy(from + 1, &c, 4); long m = -5; memcpy(from + 5, &m, 8); }
        else memcpy(w + at, from, n);
        memcpy(want + at, from, n);
        if (memcmp(x + at - 64, want + at - 64, n + 128)) __atomic_fetch_add(&wrong, 1, __ATOMIC_RELAXED);
        if (i % 64 == 0 && memcmp(x, want, 4096)) __atomic_fetch_add(&wrong, 1, __ATOMIC_RELAXED);
    }
    return 0;
}
// As a translator chains its pieces: each ends in a jump that first goes to the next instruction, later to another
// piece, and back again. Each thread has every fourth piece of the pages that all share.
enum { PIECE = 64, PIECES = PAGES * 4096 / PIECE };
static void piece(int k, int way) { // add eax, 1; nops; jmp rel32; ret
    uint8_t c[24]; memset(c, 0x90, sizeof c);
    c[0] = 0x83; c[1] = 0xC0; c[2] = 1;
    c[way] = 0xE9; memset(c + way + 1, 0, 4); c[way + 5] = 0xC3;
    memcpy(trw + k * PIECE, c, sizeof c);
}
static void *chainer(void *p) {
    int me = (int)(intptr_t)p, to[PIECES], way[PIECES];
    unsigned seed = 5 + me;
    for (int k = me; k < PIECES; k += 4) { to[k] = -1; piece(k, way[k] = 3 + rand_r(&seed) % 12); }
    for (int i = 0; i < 60000; i++) {
        int k = rand_r(&seed) % (PIECES / 4) * 4 + me, n = 0;
        if (rand_r(&seed) % 3 == 0) { // only forward, so that it ends
            int q = k + 4 * (1 + rand_r(&seed) % 40);
            to[k] = q < PIECES && rand_r(&seed) % 4 ? q : -1;
            *(volatile int *)(trw + k * PIECE + way[k] + 1) = to[k] < 0 ? 0 : (to[k] - k) * PIECE - way[k] - 5;
        }
        for (int q = k; q >= 0; q = to[q]) n++;
        int got = 0; void *f = trx + k * PIECE;
        asm volatile("call *%1" : "+a"(got) : "r"(f) : "memory", "cc");
        if (got != n) __atomic_fetch_add(&wrong, 1, __ATOMIC_RELAXED);
    }
    return 0;
}
// Berberis wants all its code below 2 GiB. When that is full it goes on asking.
static void low_memory(void) {
    enum { SIZE = 4 << 20, MOST = 600 };
    static uint8_t *m[MOST];
    int n = 0, ok = 1;
    while (n < MOST && (m[n] = mmap(0, SIZE, PROT_NONE, MAP_PRIVATE | MAP_ANONYMOUS | MAP_32BIT, -1, 0)) != MAP_FAILED) n++;
    for (int i = 0; i < n; i++) ok &= (uintptr_t)m[i] + SIZE <= 0x80000000u;
    printf("       %d MB below 2 GiB\n", n * 4);
    check(ok && n > 300 && n < MOST, "room below 2 GiB");
    double t0 = now();
    for (int i = 0; i < 300; i++) ok &= mmap(0, SIZE, PROT_NONE, MAP_PRIVATE | MAP_ANONYMOUS | MAP_32BIT, -1, 0) == MAP_FAILED;
    double t = now() - t0;
    printf("       300 times no in %.1f ms\n", t);
    check(ok && t < 500, "no more room is said quickly");
    munmap(m[n / 2], SIZE);
    uint8_t *c = mmap(0, SIZE, PROT_READ | PROT_WRITE | PROT_EXEC, MAP_PRIVATE | MAP_ANONYMOUS | MAP_32BIT, -1, 0);
    check(c == m[n / 2], "what is given back can be had at once");
    if (c != MAP_FAILED) {
        for (int i = 0; i < 20000; i++) { put(c, c, i * SLOT, i); ok &= call((Fn)(c + i * SLOT)) == i; }
        check(ok, "code there runs while all else is taken");
        munmap(c, SIZE);
    }
    for (int i = 0; i < n; i++) if (i != n / 2) munmap(m[i], SIZE);
}
int main(void) {
    int fd = syscall(SYS_memfd_create, "jit", 0);
    ftruncate(fd, 131072);
    rw = mmap(0, 65536, PROT_READ | PROT_WRITE, MAP_SHARED, fd, 0);
    rx = mmap(0, 65536, PROT_READ | PROT_EXEC, MAP_SHARED, fd, 0);
    int ok = 1;
    double t0 = now();
    for (int i = 0; i < SLOTS; i++) { // a new one each time, and the old ones are used
        put(rw, rx, i * SLOT, i + 1);
        for (int k = i; k >= 0 && k > i - 40; k--) ok &= call((Fn)(rx + k * SLOT)) == k + 1;
    }
    check(ok, "functions are added next to others that are in use");
    printf("       %.1f us for each, with 40 calls\n", (now() - t0) * 1000 / SLOTS);
    ok = 1;
    for (int i = 0; i < 4000; i++) {
        int k = i * 37 % SLOTS;
        ok &= call2(put(rw, rx, k * SLOT, i)) == i && call2(put(rw, rx, k * SLOT, i + 5)) == i + 5;
        ok &= call2(put(rw, rx, k * SLOT, i)) == i; // what it was before
    }
    check(ok, "functions change, and change back");
    ok = 1;
    for (int i = 0; i < 2000; i++) { // the constant or the call is in the next page, and that changes
        int at = 4096 * (1 + i % 4) - 1 - i % 5;
        put(rw, rx, at, i);
        ok &= call((Fn)(rx + at)) == i;
        rw[4096 * (1 + i % 4)] ^= 0; // the same again
        ok &= call((Fn)(rx + at)) == i;
        int target = 4096 * 6 + 64, at2 = 4096 * 5 - 7;
        put(rw, rx, target, i);
        Fn f = put_call(at2, target, 3);
        ok &= call(f) == i + 3 && call(f) == i + 3;
        put(rw, rx, target, i * 2);
        ok &= call(f) == i * 2 + 3;
        rw[at2 + 10] = 9; // add 9
        ok &= call(f) == i * 2 + 9;
    }
    check(ok, "code across the end of a page, and calls between pages");
    uint8_t *one = mmap(0, 8192, PROT_READ | PROT_WRITE | PROT_EXEC, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
    ok = 1;
    for (int i = 0; i < 4000; i++) { put(one, one, i % 200 * SLOT, i); ok &= call((Fn)(one + i % 200 * SLOT)) == i && (i < 200 || call((Fn)(one + (i - 100) % 200 * SLOT)) == i - 100); }
    check(ok, "memory that is writable and executable");
    trw = mmap(0, 65536, PROT_READ | PROT_WRITE, MAP_SHARED, fd, 65536);
    trx = mmap(0, 65536, PROT_READ | PROT_EXEC, MAP_SHARED, fd, 65536);
    if (trw == MAP_FAILED || trx == MAP_FAILED) { ftruncate(fd, 131072); return 2; }
    pthread_t t[4];
    t0 = now();
    for (int i = 0; i < 4; i++) pthread_create(&t[i], 0, worker, (void *)(intptr_t)i);
    for (int i = 0; i < 4; i++) pthread_join(t[i], 0);
    if (wrong) printf("       %d wrong results\n", wrong);
    check(!wrong, "four threads write and run code on the same pages");
    printf("       %.0f ms\n", now() - t0);
    wrong = 0;
    for (int i = 0; i < 4; i++) pthread_create(&t[i], 0, writer, (void *)(intptr_t)i);
    for (int i = 0; i < 4; i++) pthread_join(t[i], 0);
    if (wrong) printf("       %d wrong results\n", wrong);
    check(!wrong, "all that is written next to code arrives");
    wrong = 0;
    t0 = now();
    for (int i = 0; i < 4; i++) pthread_create(&t[i], 0, chainer, (void *)(intptr_t)i);
    for (int i = 0; i < 4; i++) pthread_join(t[i], 0);
    if (wrong) printf("       %d wrong results\n", wrong);
    check(!wrong, "pieces of code are chained and unchained while others run");
    printf("       %.0f ms\n", now() - t0);
    low_memory();
    puts(bad ? "JIT TESTS FAILED" : "ALL JIT TESTS PASSED");
    return bad != 0;
}
