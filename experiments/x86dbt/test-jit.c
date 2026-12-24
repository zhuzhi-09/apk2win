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
    puts(bad ? "JIT TESTS FAILED" : "ALL JIT TESTS PASSED");
    return bad != 0;
}
