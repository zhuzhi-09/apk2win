// Guest test: signals to threads and /proc/<pid>/task. Static x86_64 (bionic), run by regress.ps1.
#define _GNU_SOURCE
#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <pthread.h>
#include <signal.h>
#include <stdatomic.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>
#include <sys/prctl.h>
#include <sys/socket.h>
#include <sys/syscall.h>
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>
#include <linux/futex.h>
#include <poll.h>

static int fails;
#define CHECK(name, cond, ...) do { int ok_ = (cond); printf("%s %s", ok_ ? "[PASS]" : "[FAIL]", name); \
    if (!ok_) { fails++; printf("  "); printf(__VA_ARGS__); } printf("\n"); fflush(stdout); } while (0)

static atomic_int hits, hit_tid, stop, ready;
static void on_sig(int s) { (void)s; hit_tid = gettid(); hits++; }
static void ms(int n) { struct timespec t = {n / 1000, n % 1000 * 1000000L}; while (nanosleep(&t, &t)) {} }
static int wait_hits(int want) { for (int i = 0; i < 200 && hits < want; i++) ms(10); return hits; }

static atomic_int futex_word, tid_of, result, err_of;
static int pipefd[2];
static void *in_futex(void *a) { (void)a; tid_of = gettid(); ready = 1; long r = syscall(SYS_futex, &futex_word, FUTEX_WAIT, 0, NULL, NULL, 0); err_of = errno; result = r; return 0; }
static void *in_read(void *a) { (void)a; char c; tid_of = gettid(); ready = 1; long r = read(pipefd[0], &c, 1); err_of = errno; result = r; return 0; }
static void *in_sleep(void *a) { (void)a; struct timespec t = {20, 0}; tid_of = gettid(); ready = 1; long r = nanosleep(&t, NULL); err_of = errno; result = r; return 0; }
static void *in_loop(void *a) { (void)a; tid_of = gettid(); ready = 1; volatile unsigned long n = 0; while (!stop) n++; return 0; }

static void one(const char *name, void *(*f)(void *), int want_eintr) {
    pthread_t t; hits = 0; ready = 0; stop = 0; result = 99;
    pthread_create(&t, NULL, f, NULL);
    while (!ready) ms(1);
    ms(50);
    pthread_kill(t, SIGUSR1);
    int n = wait_hits(1);
    stop = 1;
    if (n) pthread_join(t, NULL);
    CHECK(name, n == 1 && hit_tid == tid_of && (!want_eintr || (result == -1 && err_of == EINTR)), "hits=%d tid %d want %d r=%d errno=%d", n, hit_tid, tid_of, result, err_of);
    if (!n) _exit(1); // the thread still hangs
}

static void *sigwaiter(void *a) { sigset_t s; int got = 0; sigemptyset(&s); sigaddset(&s, SIGUSR2); *(int *)a = sigwait(&s, &got) ? -1 : got; return 0; }

static int count_tasks(void) { DIR *d = opendir("/proc/self/task"); int n = 0; struct dirent *e; while ((e = readdir(d))) n += e->d_name[0] != '.'; closedir(d); return n; }

static atomic_int done;
static void *busy_worker(void *a) { (void)a; volatile double x = 1; while (!stop) { for (int i = 0; i < 1000; i++) x = x * 1.0000001 + 0.5; void *p = malloc(100); free(p); } done++; return 0; }
static void *fork_worker(void *a) { long bad = 0; for (int i = 0; i < 8; i++) { pid_t p = fork(); if (!p) _exit(7); int st; if (waitpid(p, &st, 0) != p || WEXITSTATUS(st) != 7) bad++; } *(long *)a = bad; return 0; }
static void *exec_worker(void *a) { (void)a; execl("/proc/self/exe", "t", "child", (char *)0); return 0; }

// Cases that ended in a crash or hang once. Each runs in a child of its own, `rounds` times.
static long since(struct timespec a) { struct timespec b; clock_gettime(CLOCK_MONOTONIC, &b); return (b.tv_sec - a.tv_sec) * 1000 + (b.tv_nsec - a.tv_nsec) / 1000000; }
static void child_case(const char *name, void (*f)(void), int rounds, int limit_ms) {
    int st = 0; long worst = 0;
    for (int i = 0; i < rounds; i++) {
        struct timespec a; clock_gettime(CLOCK_MONOTONIC, &a);
        pid_t k = fork(), r = 0;
        if (!k) { f(); _exit(1); }
        while (!(r = waitpid(k, &st, WNOHANG)) && since(a) < limit_ms) ms(5);
        long el = since(a);
        if (el > worst) worst = el;
        if (!r) { kill(k, SIGKILL); waitpid(k, NULL, 0); CHECK(name, 0, "round %d hangs", i); return; }
        if (st) { CHECK(name, 0, "round %d: status %#x", i, st); return; }
    }
    CHECK(name, 1, "");
    (void)worst;
}
static void *exec_true(void *a) { if (a) ms(*(int *)a); execl("/proc/self/exe", "t", "quiet", (char *)0); _exit(9); }
static void block_usr1(void) { sigset_t s; sigemptyset(&s); sigaddset(&s, SIGUSR1); pthread_sigmask(SIG_BLOCK, &s, NULL); }
static void exec_with_pending(void) {
    pthread_t t; block_usr1(); stop = 0;
    for (int i = 0; i < 4; i++) pthread_create(&t, NULL, in_sleep, NULL);
    kill(getpid(), SIGUSR1);
    pthread_create(&t, NULL, exec_true, NULL);
    for (;;) pause();
}
static void exec_twice(void) {
    pthread_t t; static int d = 20;
    for (int i = 0; i < 4; i++) pthread_create(&t, NULL, exec_true, &d);
    for (;;) pause();
}
static void exec_without_main(void) {
    pthread_t t; static int d = 50;
    pthread_create(&t, NULL, exec_true, &d);
    syscall(SYS_exit, 0);
}
static void *kill_loop(void *a) { (void)a; while (!stop) kill(getpid(), SIGUSR1); return 0; }
static void *nothing(void *a) { return a; }
static void create_with_pending(void) { // SIGUSR1 is blocked everywhere: it must not end the process
    pthread_t k[2], t; signal(SIGUSR1, SIG_DFL); block_usr1(); stop = 0;
    for (int i = 0; i < 2; i++) pthread_create(&k[i], NULL, kill_loop, NULL);
    for (int i = 0; i < 1500; i++) { pthread_create(&t, NULL, nothing, NULL); pthread_join(t, NULL); }
    stop = 1;
    for (int i = 0; i < 2; i++) pthread_join(k[i], NULL);
    _exit(0);
}
static void *new_code(void *a) { // translates and drops code all the time
    (void)a;
    for (int i = 0; !stop; i++) {
        unsigned char *p = mmap(NULL, 4096, PROT_READ | PROT_WRITE | PROT_EXEC, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
        for (int k = 0; k < 3; k++) {
            unsigned char code[] = {0xB8, (unsigned char)i, (unsigned char)k, 0, 0, 0xC3}; // mov eax, imm; ret
            memcpy(p, code, sizeof code);
            if (((int (*)(void))p)() != ((i & 255) | k << 8)) _exit(3);
        }
        munmap(p, 4096);
    }
    return 0;
}
static void fork_during_translation(void) {
    pthread_t t[2]; stop = 0;
    for (int i = 0; i < 2; i++) pthread_create(&t[i], NULL, new_code, NULL);
    for (int i = 0; i < 120; i++) { pid_t p = fork(); int st; if (!p) _exit(0); waitpid(p, &st, 0); if (st) _exit(4); }
    _exit(0);
}
static void code_across_pages(void) { // it begins on one page and is changed on the next
    unsigned char *p = mmap(NULL, 8192, PROT_READ | PROT_WRITE | PROT_EXEC, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
    unsigned char *f = p + 4096 - 2, code[] = {0xB8, 0, 0, 0, 0, 0xC3}; // mov eax, imm32; ret
    memcpy(f, code, sizeof code);
    for (int i = 0; i < 20; i++) {
        f[2] = (unsigned char)i;
        for (int k = 0; k < 3; k++) { int got = ((int (*)(void))f)(); if (got != i << 8) { printf("  round %d: got %#x\n", i, got); _exit(6); } }
    }
    _exit(0);
}
static void private_memfd(void) { // two private mappings and the file are three different things
    int fd = (int)syscall(SYS_memfd_create, "t", 0), n = 1 << 17;
    char *src = malloc(n); memset(src, 'a', n);
    if (fd < 0 || ftruncate(fd, n) || write(fd, src, n) != n) _exit(6);
    char *a = mmap(NULL, n, PROT_READ | PROT_WRITE, MAP_PRIVATE, fd, 0), *b = mmap(NULL, n, PROT_READ, MAP_PRIVATE, fd, 0);
    char *hole = mmap(NULL, 1 << 20, PROT_NONE, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
    char *c = mmap(hole + (1 << 17), n, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_FIXED, fd, 0);
    if (a == MAP_FAILED || b == MAP_FAILED || c == MAP_FAILED || mprotect(b, n, PROT_READ | PROT_WRITE)) _exit(7);
    a[5] = 'A'; b[70000] = 'B'; c[9] = 'C';
    char *d = mmap(NULL, n, PROT_READ | PROT_WRITE, MAP_SHARED, fd, 0), *e = mmap(NULL, n, PROT_READ, MAP_SHARED, fd, 0);
    d[1] = 'D';
    if (a[70000] != 'a' || a[9] != 'a' || b[5] != 'a' || b[9] != 'a' || c[5] != 'a' || d[5] != 'a' || d[70000] != 'a') { printf("  private writes are seen elsewhere\n"); _exit(8); }
    _exit(a[5] != 'A' || b[70000] != 'B' || c[9] != 'C' || e[1] != 'D');
}
// Files below /usr are mapped for real, copy on write. `f` is what the file has.
static int same(const char *a, const char *b, long n) { return !memcmp(a, b, n); }
static void private_file(void) {
    int fd = open("/usr/bin/bash", O_RDONLY); long size = lseek(fd, 0, SEEK_END), full = size & ~4095L, n = full + 4096;
    char *f = malloc(size), *x, *y;
    if (fd < 0 || size < 1 << 20 || pread(fd, f, size, 0) != size) _exit(6);
    char *a = mmap(NULL, n, PROT_READ | PROT_WRITE, MAP_PRIVATE, fd, 0), *b = mmap(NULL, n, PROT_READ, MAP_PRIVATE, fd, 0);
    if (!same(a, f, size) || !same(b, f, size) || a[size] || a[n - 1]) _exit(7); // zeros behind the end
    a[5000]++; a[size - 1]++; a[700000]++;
    if (!same(b, f, size) || a[5000] != (char)(f[5000] + 1) || !same(a + 5001, f + 5001, 600000)) _exit(8);
    // The child has the changes, and its own ones are its own.
    pid_t k = fork(); int st = 1;
    if (!k) { if (a[700000] != (char)(f[700000] + 1)) _exit(1); a[700000] = 1; a[900000] = 2; mprotect(b, n, PROT_READ | PROT_WRITE); b[1] = 3; _exit(munmap(b + 4096, 8192) || b[1] != 3 || !same(b + 12288, f + 12288, 100000)); }
    waitpid(k, &st, 0);
    if (st || a[700000] != (char)(f[700000] + 1) || a[900000] != f[900000] || !same(b, f, size)) _exit(9);
    // As a loader does it: the whole file, then parts over it at offsets that are not multiples of 64 KB.
    y = mmap(NULL, 0x40000, PROT_READ, MAP_PRIVATE, fd, 0);
    x = mmap(y + 0x7000, 0x9000, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_FIXED, fd, 0x23000);
    char *z = mmap(y + 0x20000, 0x5000, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_FIXED | MAP_ANONYMOUS, -1, 0);
    if (x != y + 0x7000 || z != y + 0x20000 || !same(y, f, 0x7000) || !same(x, f + 0x23000, 0x9000) || !same(y + 0x10000, f + 0x10000, 0x10000) || z[0] || z[0x4FFF] || !same(y + 0x25000, f + 0x25000, 0x1B000)) _exit(10);
    x[3] = 9; z[7] = 8;
    if (munmap(y + 0x9000, 0x2000) || x[3] != 9 || !same(x + 0x4000, f + 0x27000, 0x5000)) _exit(11);
    if (mprotect(y, 0x7000, PROT_NONE) || mprotect(y, 0x7000, PROT_READ | PROT_WRITE) || !same(y, f, 0x7000)) _exit(12);
    // Memory given back reads as zeros, also while another thread writes to it.
    char *h = mmap(NULL, 1 << 20, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
    memset(h, 7, 1 << 20);
    madvise(h, 1 << 20, MADV_DONTNEED);
    for (int i = 0; i < 1 << 20; i += 997) if (h[i]) _exit(13);
    _exit(0);
}
static char *arena;
static void *arena_writer(void *a) { long n = 0; while (!stop) { arena[(n++ * 4099) & 0xFFFFF] = 1; (void)*(volatile char *)&arena[(n * 8191) & 0xFFFFF]; } return a; }
static void renew_while_used(void) {
    pthread_t t[3]; stop = 0;
    arena = mmap(NULL, 1 << 20, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
    for (int i = 0; i < 3; i++) pthread_create(&t[i], NULL, arena_writer, NULL);
    for (int i = 0; i < 2000; i++) madvise(arena, 1 << 20, MADV_DONTNEED);
    stop = 1; for (int i = 0; i < 3; i++) pthread_join(t[i], NULL);
    _exit(0);
}
static void *link_loop(void *a) {
    char p[64]; snprintf(p, sizeof p, "/tmp/tl-%d-%ld", getpid(), (long)a);
    while (!stop) { if (symlink("x", p)) break; if (unlink(p)) break; }
    return 0;
}
static void stopped_without_locks(void) { // a stopped program must not keep others from changing links
    pid_t k = fork();
    if (!k) { pthread_t t; stop = 0; for (long i = 0; i < 4; i++) pthread_create(&t, NULL, link_loop, (void *)i); for (;;) pause(); }
    int bad = 0;
    for (int i = 0; i < 5; i++) {
        ms(60); kill(k, SIGSTOP); ms(60);
        pid_t w = fork();
        if (!w) { _exit(symlink("x", "/tmp/tl-w") || unlink("/tmp/tl-w")); }
        int st = 1, r = 0;
        for (int n = 0; n < 200 && !(r = waitpid(w, &st, WNOHANG)); n++) ms(5);
        bad |= !r || st;
        kill(k, SIGCONT);
        if (!r) waitpid(w, NULL, 0);
    }
    kill(k, SIGKILL); waitpid(k, NULL, 0);
    for (int i = 0; i < 4; i++) { char p[64]; snprintf(p, sizeof p, "/tmp/tl-%d-%d", k, i); unlink(p); }
    _exit(bad);
}
static void *suspender(void *a) { (void)a; sigset_t s; sigemptyset(&s); ready++; int r = sigsuspend(&s); done++; return (void *)(long)r; }
static void suspend_one(void) { // one process signal ends one sigsuspend; the others wait on, with their mask
    pthread_t t[4]; block_usr1(); done = ready = hits = 0;
    for (int i = 0; i < 4; i++) pthread_create(&t[i], NULL, suspender, NULL);
    while (ready < 4) ms(1);
    for (int i = 1; i <= 4; i++) {
        ms(20); kill(getpid(), SIGUSR1);
        for (int n = 0; n < 200 && done < i; n++) ms(5);
        ms(20);
        if (done != i || hits != i) { printf("  sent %d, handled %d, returned %d\n", i, hits, done); _exit(5); }
    }
    _exit(0);
}
// Locks in memory that processes share: wake-ups must cross from one to the other.
struct shared { pthread_mutex_t mu; pthread_cond_t cv; int turn, count; };
static int ping_pong(struct shared *s) {
    pthread_mutexattr_t ma; pthread_condattr_t ca;
    pthread_mutexattr_init(&ma); pthread_mutexattr_setpshared(&ma, PTHREAD_PROCESS_SHARED); pthread_mutex_init(&s->mu, &ma);
    pthread_condattr_init(&ca); pthread_condattr_setpshared(&ca, PTHREAD_PROCESS_SHARED); pthread_cond_init(&s->cv, &ca);
    s->turn = s->count = 0;
    pid_t k = fork();
    int me = !k;
    for (int i = 0; i < 300; i++) {
        pthread_mutex_lock(&s->mu);
        while (s->turn != me) pthread_cond_wait(&s->cv, &s->mu);
        s->turn = !me; s->count++;
        pthread_cond_signal(&s->cv);
        pthread_mutex_unlock(&s->mu);
    }
    if (!k) _exit(0);
    int st = 1; waitpid(k, &st, 0);
    return st || s->count != 600;
}
static void shared_anon(void) {
    struct shared *s = mmap(NULL, 4096, PROT_READ | PROT_WRITE, MAP_SHARED | MAP_ANONYMOUS, -1, 0);
    _exit(ping_pong(s));
}
static void shared_file(void) { // as shm_open does it
    int fd = open("/dev/shm/test-threads", O_RDWR | O_CREAT | O_EXCL, 0600);
    if (fd < 0 || ftruncate(fd, 100)) _exit(6);
    struct shared *s = mmap(NULL, 4096, PROT_READ | PROT_WRITE, MAP_SHARED, fd, 0), *u;
    if (s == MAP_FAILED || unlink("/dev/shm/test-threads") || !access("/dev/shm/test-threads", F_OK)) _exit(7);
    u = mmap(NULL, 4096, PROT_READ, MAP_SHARED, fd, 0); // the same memory at another address
    close(fd);
    if (ping_pong(s)) _exit(8);
    _exit(u->count != 600);
}
static int pp[2];
static void *big_read(void *a) { char *b = malloc(1 << 17); (void)a; ready = 1; result = read(pp[0], b, 1 << 17); done++; return 0; }
static void pipe_with_waiting_reader(void) { // it must be in nobody's way
    pthread_t t; char b[3000] = {0}; ready = done = 0;
    if (pipe2(pp, O_NONBLOCK)) _exit(6);
    fcntl(pp[0], F_SETFL, 0);
    pthread_create(&t, NULL, big_read, NULL);
    while (!ready) ms(1);
    ms(50);
    struct pollfd p[2] = {{pp[0], POLLIN, 0}, {pp[1], POLLOUT, 0}};
    if (poll(p, 2, 0) != 1 || p[1].revents != POLLOUT) { printf("  poll: %x %x\n", p[0].revents, p[1].revents); _exit(7); }
    if (write(pp[1], b, sizeof b) != sizeof b) { printf("  write: errno %d\n", errno); _exit(8); }
    pthread_join(t, NULL);
    if (result != sizeof b) _exit(9);
    int n = 0; // full now: not writable until something is read
    while (write(pp[1], b, sizeof b) > 0) n++;
    if (n < 10 || errno != EAGAIN || poll(p, 2, 0) != 1 || p[0].revents != POLLIN) _exit(10);
    close(pp[0]);
    signal(SIGPIPE, SIG_IGN);
    if (poll(p + 1, 1, 0) != 1 || !(p[1].revents & POLLERR) || write(pp[1], b, 1) != -1 || errno != EPIPE) _exit(11);
    _exit(0);
}
// SIGSTOP cannot be blocked, stops the thread that raises it at once, and SIGCONT is never lost.
static int *flag;
static void *raiser(void *a) { (void)a; syscall(SYS_tgkill, getpid(), gettid(), SIGSTOP); *flag = 1; return 0; }
static int stopped(pid_t k) { int st = 0, r = 0; for (int n = 0; n < 200 && !(r = waitpid(k, &st, WUNTRACED | WNOHANG)); n++) ms(5); return r == k && WIFSTOPPED(st); }
static int ended(pid_t k) { int st = 1, r = 0; for (int n = 0; n < 400 && !(r = waitpid(k, &st, WNOHANG)); n++) ms(5); if (!r) { kill(k, SIGKILL); waitpid(k, NULL, 0); } return r == k && !st; }
static void stops(void) {
    flag = mmap(NULL, 4096, PROT_READ | PROT_WRITE, MAP_SHARED | MAP_ANONYMOUS, -1, 0);
    pthread_t t; pid_t k = fork();
    if (!k) { pthread_create(&t, NULL, raiser, NULL); pthread_join(t, NULL); _exit(0); }
    if (!stopped(k) || *flag) _exit(6);
    kill(k, SIGCONT);
    if (!ended(k) || !*flag) _exit(7);
    if (!(k = fork())) { unsigned long all = ~0ul; syscall(SYS_rt_sigprocmask, SIG_SETMASK, &all, NULL, 8); ms(150); _exit(0); }
    ms(50); kill(k, SIGSTOP);
    if (!stopped(k)) _exit(8);
    kill(k, SIGCONT);
    if (!ended(k)) _exit(9);
    for (int i = 0; i < 24; i++) { // around an execve from a thread
        if (!(k = fork())) { static int d = 10; stop = 0; pthread_create(&t, NULL, in_loop, NULL); pthread_create(&t, NULL, exec_true, &d); for (;;) pause(); }
        ms(5 + i % 12 * 2); kill(k, SIGSTOP); ms(i % 3 * 8); kill(k, SIGCONT);
        int st = 0, r = 0;
        for (int n = 0; n < 400 && !(r = waitpid(k, &st, WNOHANG)); n++) ms(5);
        if (r != k || st) {
            char p[64], b[256] = ""; snprintf(p, sizeof p, "/proc/%d/stat", k);
            int fd = open(p, O_RDONLY); if (fd >= 0) { b[read(fd, b, 60)] = 0; close(fd); }
            printf("  round %d: %d status %#x, %s\n", i, r, st, b); _exit(10);
        }
    }
    _exit(0);
}
static void pipe_with_two_readers(void) {
    int p[2]; pid_t k[2]; static char b[65536];
    if (pipe(p)) _exit(6);
    for (int i = 0; i < 2; i++) if (!(k[i] = fork())) { close(p[1]); while (read(p[0], b, sizeof b) > 0) {} _exit(0); }
    fcntl(p[1], F_SETFL, O_NONBLOCK);
    for (int i = 0; i < 400; i++) {
        struct pollfd w = {p[1], POLLOUT, 0};
        if (poll(&w, 1, 1000) != 1 || (write(p[1], b, 60000) < 0 && errno != EAGAIN)) { printf("  round %d: the pipe stays full\n", i); _exit(7); }
    }
    char *big = mmap(NULL, 300ul << 20, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0); // not touched yet
    fcntl(p[1], F_SETFL, 0);
    if (write(p[1], big + (5 << 20), 4096) != 4096) _exit(8);
    close(p[1]);
    _exit(!ended(k[0]) || !ended(k[1]));
}
// Run as the first process of a session, which owns the sockets.
static int sockets_close(void) {
    int s[2]; char c;
    if (socketpair(AF_UNIX, SOCK_STREAM, 0, s)) return 1;
    pid_t k = fork(); // any child: it must not keep the connection open
    if (!k) { close(s[0]); close(s[1]); ms(1500); _exit(0); }
    struct timeval tv = {1, 0};
    setsockopt(s[1], SOL_SOCKET, SO_RCVTIMEO, &tv, sizeof tv);
    ms(50); close(s[0]);
    long r = read(s[1], &c, 1);
    CHECK("a closed socket reaches the peer", r == 0, "read %ld errno %d", r, errno);
    kill(k, SIGKILL); waitpid(k, NULL, 0);
    return fails;
}

// Threads use one part of a mapping while other parts of it go, page by page.
static volatile long *split_at; static atomic_int split_bad;
static void *split_user(void *a) { // each has a number in every page, that nobody else changes
    long k = (long)a, n = 0;
    for (; !stop; n++) for (int p = 0; p < 16; p++) { volatile long *x = split_at + 512 * p + k; if (*x != n) { split_bad++; return 0; } *x = n + 1; }
    return 0;
}
static void split_file(void) {
    int fd = open("/usr/bin/bash", O_RDONLY);
    if (fd < 0) _exit(6);
    for (int round = 0; round < 12; round++) {
        char *m = mmap(NULL, 1 << 20, PROT_READ | PROT_WRITE, MAP_PRIVATE, fd, 0);
        if (m == MAP_FAILED) _exit(7);
        split_at = (long *)(m + (60 << 10)); stop = 0;
        for (int p = 0; p < 16; p++) for (int k = 0; k < 3; k++) split_at[512 * p + k] = 0;
        pthread_t t[3];
        for (long k = 0; k < 3; k++) pthread_create(&t[k], NULL, split_user, (void *)k);
        ms(5);
        munmap(m + (512 << 10), 512 << 10);
        ms(2);
        munmap(m, 8192);
        ms(5);
        stop = 1;
        for (int k = 0; k < 3; k++) pthread_join(t[k], NULL);
        munmap(m, 1 << 20);
    }
    _exit(split_bad ? 8 : 0);
}

int main(int argc, char **argv) {
    if (argc > 1 && !strcmp(argv[1], "quiet")) return 0;
    if (argc > 1 && !strcmp(argv[1], "split")) { child_case("a mapping is split while threads use it", split_file, 4, 8000); return fails; }
    if (argc > 1 && !strcmp(argv[1], "sockets")) return sockets_close();
    setvbuf(stdout, NULL, _IONBF, 0);
    if (argc > 1 && !strcmp(argv[1], "stops")) { child_case("stopping and continuing", stops, 6, 15000); return fails; }
    if (argc > 1) { // after execve from a thread
        printf("exec %d %d\n", getpid() == gettid(), count_tasks());
        return 0;
    }
    struct sigaction sa = {.sa_handler = on_sig};
    sigaction(SIGUSR1, &sa, NULL);
    if (pipe(pipefd)) return 1;
    one("signal ends a futex wait", in_futex, 1);
    one("signal ends a pipe read", in_read, 1);
    one("signal ends a sleep", in_sleep, 1);
    one("signal reaches a busy loop", in_loop, 0);

    // A process signal goes to a thread that does not block it.
    pthread_t t; sigset_t set, old; hits = 0; stop = 0; ready = 0;
    pthread_create(&t, NULL, in_loop, NULL);
    while (!ready) ms(1);
    sigemptyset(&set); sigaddset(&set, SIGUSR1); pthread_sigmask(SIG_BLOCK, &set, &old);
    kill(getpid(), SIGUSR1);
    int n = wait_hits(1);
    CHECK("kill() picks an unblocked thread", n == 1 && hit_tid == tid_of, "hits=%d tid %d", n, hit_tid);
    pthread_sigmask(SIG_SETMASK, &old, NULL);
    stop = 1; pthread_join(t, NULL);

    int got = 0;
    sigemptyset(&set); sigaddset(&set, SIGUSR2); pthread_sigmask(SIG_BLOCK, &set, NULL);
    pthread_create(&t, NULL, sigwaiter, &got); ms(50);
    kill(getpid(), SIGUSR2); pthread_join(t, NULL);
    CHECK("sigwait in a thread", got == SIGUSR2, "got %d", got);

    pthread_t w[8]; stop = 0; done = 0;
    for (int i = 0; i < 8; i++) pthread_create(&w[i], NULL, busy_worker, NULL);
    n = count_tasks();
    CHECK("/proc/self/task lists the threads", n == 9, "%d", n);
    pthread_setname_np(w[3], "worker-three"); char nm[16] = "";
    pthread_getname_np(w[3], nm, sizeof nm);
    CHECK("thread names", !strcmp(nm, "worker-three"), "%s", nm);
    hits = 0;
    int sent = 0;
    for (int r = 0; r < 60; r++) for (int i = 0; i < 8; i++) { int before = hits; pthread_kill(w[i], SIGUSR1); sent++; for (int k = 0; k < 2000 && hits == before; k++) sched_yield(); if (hits == before) wait_hits(before + 1); }
    CHECK("480 signals to 8 busy threads", hits == sent, "%d of %d", hits, sent);
    // Forks from other threads while these run.
    long bad[2] = {9, 9}; pthread_t f[2];
    for (int i = 0; i < 2; i++) pthread_create(&f[i], NULL, fork_worker, &bad[i]);
    for (int i = 0; i < 2; i++) pthread_join(f[i], NULL);
    CHECK("fork from two threads", !bad[0] && !bad[1], "%ld %ld", bad[0], bad[1]);
    // Stop and continue the whole process from outside.
    pid_t me = getpid(), k = fork();
    if (!k) { ms(100); kill(me, SIGSTOP); ms(200); kill(me, SIGCONT); _exit(0); }
    struct timespec a, b; clock_gettime(CLOCK_MONOTONIC, &a); waitpid(k, NULL, 0); clock_gettime(CLOCK_MONOTONIC, &b);
    long el = (b.tv_sec - a.tv_sec) * 1000 + (b.tv_nsec - a.tv_nsec) / 1000000;
    CHECK("SIGSTOP and SIGCONT with threads", el >= 250 && el < 2500, "%ld ms", el);
    stop = 1; for (int i = 0; i < 8; i++) pthread_join(w[i], NULL);
    CHECK("they all finish", done == 8 && count_tasks() == 1, "%d, %d left", done, count_tasks());

    int p[2]; char out[64] = "";
    if (pipe(p)) return 1;
    if (!(k = fork())) { dup2(p[1], 1); stop = 0; for (int i = 0; i < 3; i++) pthread_create(&w[i], NULL, busy_worker, NULL); pthread_create(&t, NULL, in_futex, NULL); pthread_create(&t, NULL, exec_worker, NULL); for (;;) pause(); }
    close(p[1]); n = read(p[0], out, 63); waitpid(k, NULL, 0);
    CHECK("execve from a thread ends the others", !strcmp(out, "exec 1 1\n"), "<%s>", out);

    if (!(k = fork())) { pthread_create(&t, NULL, in_loop, NULL); kill(getpid(), SIGTERM); for (;;) pause(); }
    int st = 0; waitpid(k, &st, 0);
    CHECK("a fatal signal ends all threads", WIFSIGNALED(st) && WTERMSIG(st) == SIGTERM, "%#x", st);
    child_case("execve from a thread, signal pending", exec_with_pending, 8, 3000);
    child_case("four threads call execve at once", exec_twice, 8, 3000);
    child_case("execve after the main thread is gone", exec_without_main, 4, 3000);
    child_case("blocked signals while threads start", create_with_pending, 2, 15000);
    child_case("fork while others translate code", fork_during_translation, 3, 15000);
    child_case("changed code that crosses a page", code_across_pages, 1, 3000);
    child_case("private mappings of a memfd", private_memfd, 1, 3000);
    child_case("private mappings of a system file", private_file, 2, 5000);
    child_case("a mapping is split while threads use it", split_file, 4, 8000);
    child_case("memory given back while in use", renew_while_used, 1, 15000);
    child_case("a stopped program holds no lock", stopped_without_locks, 1, 15000);
    child_case("sigsuspend in several threads", suspend_one, 3, 5000);
    child_case("a pipe with a waiting reader", pipe_with_waiting_reader, 3, 3000);
    child_case("a pipe with two waiting readers", pipe_with_two_readers, 2, 5000);
    child_case("stopping and continuing", stops, 1, 15000);
    child_case("mutex and condition in shared memory", shared_anon, 3, 5000);
    child_case("the same in a file in /dev/shm", shared_file, 3, 5000);
    printf(fails ? "%d FAILED\n" : "ALL THREAD TESTS PASSED\n", fails);
    return fails != 0;
}
