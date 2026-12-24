// The library that Linux maps into each process for asking the time. Here every call goes to dbt.exe all the same.
// build: gen_vdso.py makes vdso.h of it.
struct timespec; struct timeval;
static inline long call2(long n, long a, long b) { long r; __asm__ volatile("syscall" : "=a"(r) : "0"(n), "D"(a), "S"(b) : "rcx", "r11", "memory"); return r; }
int __vdso_clock_gettime(int c, struct timespec *t) { return (int)call2(228, c, (long)t); }
int __vdso_clock_getres(int c, struct timespec *t) { return (int)call2(229, c, (long)t); }
int __vdso_gettimeofday(struct timeval *t, void *z) { return (int)call2(96, (long)t, (long)z); }
long __vdso_time(long *t) { return call2(201, (long)t, 0); }
long __vdso_getcpu(unsigned *c, unsigned *n) { return call2(309, (long)c, (long)n); }
int clock_gettime(int, struct timespec *) __attribute__((weak, alias("__vdso_clock_gettime")));
int clock_getres(int, struct timespec *) __attribute__((weak, alias("__vdso_clock_getres")));
int gettimeofday(struct timeval *, void *) __attribute__((weak, alias("__vdso_gettimeofday")));
long time(long *) __attribute__((weak, alias("__vdso_time")));
long getcpu(unsigned *, unsigned *) __attribute__((weak, alias("__vdso_getcpu")));
