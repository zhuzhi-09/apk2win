// Guest test for dbt.exe: shared mappings, munmap/mremap/madvise, user and group ids.
// Built and run by test-mem.ps1. The file mapping cases are those of the wkernel test.
#define _GNU_SOURCE
#define main net_mmap_main
#include <sys/wait.h>
#include <time.h>
#include <string.h>
#include <errno.h>
#include "../../tools/guest-tests/net_mmap.c"
#undef main
#include <grp.h>
#include <sys/syscall.h>

#define RW (PROT_READ | PROT_WRITE)
#define ANON (MAP_PRIVATE | MAP_ANONYMOUS)
#define SHARED (MAP_SHARED | MAP_ANONYMOUS)

static int child(void) { int st = -1; waitpid(-1, &st, 0); return WIFEXITED(st) ? WEXITSTATUS(st) : 256 + WTERMSIG(st); }

// Whether /proc/self/maps lists an address.
static int listed(void *p) {
    char l[512]; int r = 0; FILE *f = fopen("/proc/self/maps", "r");
    while (fgets(l, sizeof l, f)) { unsigned long a, b; if (sscanf(l, "%lx-%lx", &a, &b) == 2 && (unsigned long)p >= a && (unsigned long)p < b) r = 1; }
    fclose(f);
    return r;
}

static void more_files(void) {
    char *p, *q;
    put(F, 'a', 5000); p = map(F, 8192);
    p[4999] = 'L'; p[5001] = 'Z'; munmap(p, 8192);
    struct stat st; stat(F, &st);
    CHECK("nothing goes past the end of the file", st.st_size == 5000 && at(F, 4999) == 'L', "size %ld", (long)st.st_size);

    put(F, 'a', 12288); p = map(F, 12288);
    p[0] = '0'; p[4096] = '1'; p[8192] = '2';
    munmap(p + 4096, 4096);
    int mid = at(F, 4096), early = at(F, 0);
    munmap(p, 4096); munmap(p + 8192, 4096);
    CHECK("partial munmap", mid == '1' && early == 'a' && at(F, 0) == '0' && at(F, 8192) == '2', "%d %d %d %d", mid, early, at(F, 0), at(F, 8192));

    put(F, 'a', 8192); p = map(F, 8192); p[1] = 'V';
    q = mmap(p, 8192, RW, ANON | MAP_FIXED, -1, 0);
    q[2] = 'Q'; munmap(q, 8192);
    CHECK("MAP_FIXED on top writes back and ends it", q == p && at(F, 1) == 'V' && at(F, 2) == 'a', "%d %d", at(F, 1), at(F, 2));

    put(F, 'a', 4096); p = map(F, 4096);
    int fd = open(F, O_RDWR); ftruncate(fd, 8192); pwrite(fd, "g", 1, 6000);
    q = mremap(p, 4096, 8192, MREMAP_MAYMOVE);
    CHECK("mremap shows the file in the grown part", q[0] == 'a' && q[6000] == 'g', "%d %d", q[0], q[6000]);
    q[5] = 'T'; q = mremap(q, 8192, 4096, 0); q[6] = 'u';
    munmap(q, 4096);
    CHECK("shrunk mapping", at(F, 5) == 'T' && at(F, 6) == 'u' && at(F, 6000) == 'g', "%d %d %d", at(F, 5), at(F, 6), at(F, 6000));

    char c[2] = {0};
    lseek(fd, 100, SEEK_SET);
    p = mmap(NULL, 4096, RW, MAP_SHARED, fd, 0); p[100] = 'x'; msync(p, 4096, MS_SYNC);
    read(fd, c, 1);
    CHECK("mmap and msync leave the file position", c[0] == 'x' && lseek(fd, 0, SEEK_CUR) == 101, "%d, at %ld", c[0], (long)lseek(fd, 0, SEEK_CUR));
    p[7] = 'H'; mprotect(p, 4096, PROT_NONE); munmap(p, 4096);
    CHECK("changes before PROT_NONE are kept", at(F, 7) == 'H', "%d", at(F, 7));
    p = mmap(NULL, 4096, RW, MAP_PRIVATE, fd, 0); p[8] = 'P'; munmap(p, 4096);
    CHECK("MAP_PRIVATE never writes", at(F, 8) == 'a', "%d", at(F, 8));
    close(fd);
    fd = open(F, O_RDONLY);
    p = mmap(NULL, 4096, RW, MAP_SHARED, fd, 0);
    CHECK("read-only fd: EACCES", p == MAP_FAILED && errno == EACCES, "errno %d", errno);
    p = mmap(NULL, 4096, PROT_READ, MAP_SHARED, fd, 0);
    CHECK("read-only fd, read-only mapping", p != MAP_FAILED && p[5] == 'T', "errno %d", errno);
    munmap(p, 4096); close(fd); unlink(F);

    put(F, 'a', 8192);
    if (!fork()) { p = map(F, 8192); p[3] = 'K'; kill(getpid(), SIGKILL); }
    int st1 = child();
    CHECK("a killed process keeps its changes", st1 == 256 + 9 && at(F, 3) == 'K', "%d %d", st1, at(F, 3));
    unlink(F);
}

static void shared_anon(void) {
    volatile int *p = mmap(NULL, 100000, RW, SHARED, -1, 0);
    p[0] = 1; p[20000] = 5;
    if (!fork()) {
        int ok = p[0] == 1 && p[20000] == 5;
        p[1] = 77;
        while (p[2] != 88) usleep(1000);
        if (!fork()) { p[3] = 99; _exit(4); }
        _exit(ok && child() == 4 ? 3 : 1);
    }
    for (int i = 0; i < 5000 && p[1] != 77; i++) usleep(1000);
    int live = p[1]; p[2] = 88;
    int st = child();
    CHECK("shared anonymous memory, both ways", live == 77 && st == 3 && p[3] == 99, "%d %d %d", live, st, p[3]);

    if (!fork()) { munmap((void *)p, 100000); _exit(0); }
    child();
    if (!fork()) { munmap((void *)(p + 1024), 4096); p[4] = 12; _exit(0); }
    child();
    if (!fork()) { p[1024] = 6; mmap((void *)p, 4096, RW, ANON | MAP_FIXED, -1, 0); p[5] = 13; _exit(p[0] == 0 && p[1024] == 6 && p[20000] == 5 ? 0 : 1); }
    st = child();
    CHECK("a child's munmap and MAP_FIXED are its own", st == 0 && p[0] == 1 && p[4] == 12 && p[5] == 0 && p[20000] == 5, "%d %d %d %d", st, p[0], p[4], p[5]);
    madvise((void *)p, 100000, MADV_DONTNEED);
    CHECK("MADV_DONTNEED keeps shared memory", p[0] == 1, "%d", p[0]);
    CHECK("munmap", munmap((void *)p, 100000) == 0 && !listed((void *)p), "still listed");
    if (!fork()) { p[0] = 1; _exit(0); }
    st = child();
    CHECK("unmapped means SIGSEGV", st == 256 + SIGSEGV, "%d", st);

    if (!fork()) { p = mmap(NULL, 8192, RW, SHARED, -1, 0); munmap((void *)p, 4096); p[0] = 1; _exit(0); }
    st = child();
    CHECK("partly unmapped means SIGSEGV", st == 256 + SIGSEGV, "%d", st);

    char *b = mmap(NULL, 64 << 20, RW, SHARED | MAP_NORESERVE, -1, 0); // lazy
    if (!fork()) { b[50 << 20] = 'b'; _exit(0); }
    child();
    CHECK("64 MB, first touched by the child", b[50 << 20] == 'b' && b[0] == 0, "%d", b[50 << 20]);
    munmap(b, 64 << 20);

    p = mmap(NULL, 4096, PROT_READ, SHARED, -1, 0);
    mprotect((void *)p, 4096, RW);
    if (!fork()) { p[0] = 21; _exit(0); }
    child();
    CHECK("shared after mprotect", p[0] == 21, "%d", p[0]);
    munmap((void *)p, 4096);

    b = mmap(NULL, 1 << 20, RW, ANON, -1, 0);
    char *f = mmap(b, 1 << 20, RW, SHARED | MAP_FIXED, -1, 0);
    if (!fork()) { f[9] = 'f'; _exit(0); }
    child();
    CHECK("MAP_FIXED shared memory", f == b && f[9] == 'f', "%d", f[9]);
    munmap(f, 1 << 20);
}

static void private_maps(void) {
    char *p = mmap(NULL, 16384, RW, ANON, -1, 0);
    memset(p, 'x', 16384);
    mprotect(p + 4096, 4096, PROT_READ);
    int r = madvise(p, 16384, MADV_DONTNEED);
    CHECK("MADV_DONTNEED zeroes all regions", !r && !p[0] && !p[4096] && !p[8192] && !p[16383], "%d %d %d", p[0], p[4096], p[8192]);
    if (!fork()) { p[4096] = 1; _exit(0); }
    r = child();
    CHECK("and keeps their protection", r == 256 + SIGSEGV, "%d", r);
    munmap(p + 4096, 4096);
    CHECK("munmap in the middle", listed(p) && !listed(p + 4096) && listed(p + 8192), "%d %d %d", listed(p), listed(p + 4096), listed(p + 8192));
    memset(p, 'y', 4096);
    mmap(p, 4096, PROT_NONE, ANON | MAP_FIXED, -1, 0);
    mprotect(p, 4096, RW);
    CHECK("MAP_FIXED PROT_NONE drops the content", p[0] == 0, "%d", p[0]);
    munmap(p, 16384);

    put(F, 'a', 8192);
    int fd = open(F, O_RDONLY);
    p = mmap(NULL, 8192, RW, MAP_PRIVATE, fd, 0); close(fd);
    madvise(p, 8192, MADV_DONTNEED);
    CHECK("MADV_DONTNEED does not zero a file", p[0] == 'a', "%d", p[0]);
    munmap(p, 8192); unlink(F);

    p = mmap(NULL, 24 << 20, RW, ANON, -1, 0);
    p[0] = 'g'; p[(24 << 20) - 1] = 'h';
    p = mremap(p, 24 << 20, 25 << 20, MREMAP_MAYMOVE);
    CHECK("mremap grows a big mapping", p != MAP_FAILED && p[0] == 'g' && p[(24 << 20) - 1] == 'h' && !p[(25 << 20) - 1], "%p", p);
    { // a part of a memfd that begins at any page, as Android's message queues map it
        int m = syscall(SYS_memfd_create, "queue", 0), good = 1;
        ftruncate(m, 200000);
        char *all = mmap(0, 200000, PROT_READ | PROT_WRITE, MAP_SHARED, m, 0);
        for (int i = 0; i < 3000 && good; i++) {
            size_t off = 4096 * (1 + i % 40);
            char *part = mmap(0, 8192, PROT_READ | PROT_WRITE, MAP_SHARED, m, off);
            if (part == MAP_FAILED) { good = 0; break; }
            all[off + 5000] = (char)i;
            good &= part[5000] == (char)i;
            part[7] = (char)(i + 1);
            good &= all[off + 7] == (char)(i + 1);
            good &= !munmap(part, 8192);
        }
        CHECK("memfd mapped from any page, 3000 times", good, "%s", strerror(errno));
        munmap(all, 200000);
        close(m);
    }
    { // another process is woken through a memfd that it maps from another page
        int m = syscall(SYS_memfd_create, "wake", 0);
        ftruncate(m, 65536);
        int *a = mmap(0, 65536, PROT_READ | PROT_WRITE, MAP_SHARED, m, 0);
        if (!fork()) {
            int *b = mmap(0, 8192, PROT_READ | PROT_WRITE, MAP_SHARED, m, 8192);
            for (int i = 1; i <= 200; i++) {
                while (__atomic_load_n(&b[1], __ATOMIC_ACQUIRE) < i) syscall(SYS_futex, &b[1], 0 /* FUTEX_WAIT */, i - 1, 0, 0, 0);
                __atomic_store_n(&b[9], i, __ATOMIC_RELEASE);
                syscall(SYS_futex, &b[9], 1 /* FUTEX_WAKE */, 1, 0, 0, 0);
            }
            _exit(0);
        }
        struct timespec t0, t1;
        clock_gettime(CLOCK_MONOTONIC, &t0);
        for (int i = 1; i <= 200; i++) {
            struct timespec limit = {2, 0};
            __atomic_store_n(&a[2048 + 1], i, __ATOMIC_RELEASE);
            syscall(SYS_futex, &a[2048 + 1], 1, 1, 0, 0, 0);
            while (__atomic_load_n(&a[2048 + 9], __ATOMIC_ACQUIRE) < i) if (syscall(SYS_futex, &a[2048 + 9], 0, i - 1, &limit, 0, 0) && errno == ETIMEDOUT) goto late;
        }
    late:
        clock_gettime(CLOCK_MONOTONIC, &t1);
        double ms = (t1.tv_sec - t0.tv_sec) * 1e3 + (t1.tv_nsec - t0.tv_nsec) / 1e6;
        CHECK("processes wake each other through a memfd", a[2048 + 9] == 200 && ms < 1000, "%d in %.0f ms", a[2048 + 9], ms);
        a[2048 + 1] = 1000;
        syscall(SYS_futex, &a[2048 + 1], 1, 1, 0, 0, 0);
        waitpid(-1, 0, 0);
        munmap(a, 65536);
        close(m);
    }
    { // of a file, too: storage libraries of apps do that
        int f = open("test-mem.big", O_RDWR | O_CREAT | O_TRUNC, 0600);
        ftruncate(f, 300000);
        char *m = mmap(0, 128 << 10, PROT_READ | PROT_WRITE, MAP_SHARED, f, 0);
        pwrite(f, "later", 5, 200000);
        m[5] = 'M';
        m = mremap(m, 128 << 10, 256 << 10, MREMAP_MAYMOVE);
        CHECK("mremap grows a shared file mapping", m != MAP_FAILED && m[5] == 'M' && !memcmp(m + 200000, "later", 5), "%p", m);
        m[250000] = 'E';
        munmap(m, 256 << 10);
        char e[2] = "";
        pread(f, e, 1, 250000); pread(f, e + 1, 1, 5);
        CHECK("and the file gets what is written there", e[0] == 'E' && e[1] == 'M', "%d %d", e[0], e[1]);
        close(f);
        unlink("test-mem.big");
    }
    munmap(p, 25 << 20);

    p = mmap(NULL, 64 << 20, RW, ANON | MAP_NORESERVE, -1, 0); // lazy
    p[0] = 'i'; p[3 << 20] = 'j';
    fd = open(F, O_RDWR | O_CREAT | O_TRUNC, 0644);
    long w = write(fd, p, 4 << 20), pw = pwrite(fd, p + (8 << 20), 4096, 4096), rd = pread(fd, p + (12 << 20), 4 << 20, 0);
    CHECK("files and big mappings with untouched pages", w == 4 << 20 && pw == 4096 && rd == w && p[15 << 20] == 'j', "%ld %ld %ld", w, pw, rd);
    w = write(fd, (void *)16, 4096);
    CHECK("write from a bad address: EFAULT", w == -1 && errno == EFAULT, "%ld errno %d", w, errno);
    close(fd); unlink(F); munmap(p, 64 << 20);
}

static void ids(void) {
    uid_t r, e, s; gid_t g[4] = {0};
    CHECK("starts as root", !getuid() && !geteuid() && !getgid() && !getegid(), "%d", getuid());
    if (!fork()) { // what apt does before a download
        gid_t nog = 65534;
        int bad = setgroups(1, &nog) || setresgid(65534, 65534, 65534) || setresuid(42, 42, 42);
        bad |= getgroups(4, g) != 1 || g[0] != 65534;
        bad |= (getuid() != 42 || geteuid() != 42 || getgid() != 65534 || getegid() != 65534) << 1;
        bad |= (setuid(0) != -1 || errno != EPERM || seteuid(0) != -1 || setgid(0) != -1 || setegid(0) != -1 || setgroups(0, NULL) != -1) << 2;
        getresuid(&r, &e, &s); bad |= (r != 42 || e != 42 || s != 42) << 3;
        if (!fork()) _exit(getuid() == 42 && getgid() == 65534 && getgroups(0, NULL) == 1 ? 0 : 1);
        bad |= (child() != 0) << 4;
        _exit(bad);
    }
    int st = child();
    CHECK("dropping root for good", st == 0, "%d", st);
    CHECK("the parent stays root", getuid() == 0 && getgroups(0, NULL) == 0, "%d", getuid());
    if (!fork()) {
        int bad = seteuid(42) != 0 || getuid() != 0 || geteuid() != 42;
        bad |= (seteuid(0) != 0 || geteuid() != 0) << 1;
        bad |= (setreuid(7, 8) != 0) << 2;
        getresuid(&r, &e, &s); bad |= (r != 7 || e != 8 || s != 8) << 3;
        bad |= (setregid(1, 1) != -1) << 4;
        _exit(bad);
    }
    st = child();
    CHECK("seteuid and back, setreuid", st == 0, "%d", st);
}

int main(void) {
    setvbuf(stdout, NULL, _IONBF, 0);
    shared_maps();
    more_files();
    shared_anon();
    private_maps();
    ids();
    printf(fails ? "%d FAILED\n" : "ALL MEMORY TESTS PASSED\n", fails);
    return fails != 0;
}
