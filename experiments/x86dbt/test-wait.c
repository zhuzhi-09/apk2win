#define _GNU_SOURCE
// How fast waits end: descriptors that become ready, and times. Android's 60 pictures a second need it.
#include <errno.h>
#include <fcntl.h>
#include <poll.h>
#include <pthread.h>
#include <setjmp.h>
#include <signal.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include <sys/epoll.h>
#include <sys/eventfd.h>
#include <sys/mman.h>
#include <sys/signalfd.h>
#include <sys/socket.h>
#include <sys/syscall.h>
#include <sys/time.h>
#include <sys/timerfd.h>
#include <sys/wait.h>
#include <time.h>
#include <ucontext.h>
#include <unistd.h>

static int bad;
static double now(void) { struct timespec t; clock_gettime(CLOCK_MONOTONIC, &t); return t.tv_sec * 1e3 + t.tv_nsec / 1e6; }
static void result(const char *what, double ms, double lo, double hi) { // the limits are wide: other programs run, too
    int ok = ms >= lo && ms <= hi;
    bad += !ok;
    printf("[%s] %s: %.3f ms\n", ok ? "PASS" : "FAIL", what, ms);
}
enum { ROUNDS = 100 };
static int ev, sp[2];
static volatile double at, sum;
static volatile int seen;
static void *waiter(void *with_socket) {
    int e = epoll_create1(0);
    struct epoll_event x = {EPOLLIN, {.fd = ev}};
    epoll_ctl(e, EPOLL_CTL_ADD, ev, &x);
    if (with_socket) { x.data.fd = sp[0]; epoll_ctl(e, EPOLL_CTL_ADD, sp[0], &x); }
    for (int i = 0; i < ROUNDS; i++) {
        uint64_t v;
        epoll_wait(e, &x, 1, -1);
        sum += now() - at;
        if (x.data.fd == ev) read(ev, &v, 8); else read(sp[0], &v, 1);
        seen++;
    }
    close(e);
    return NULL;
}
static void ready(const char *what, int with_socket, int by_socket) {
    pthread_t t;
    sum = 0; seen = 0;
    pthread_create(&t, NULL, waiter, (void *)(intptr_t)with_socket);
    for (int i = 0; i < ROUNDS; i++) {
        uint64_t v = 1;
        usleep(3000);
        while (seen < i) usleep(100);
        at = now();
        if (by_socket) write(sp[1], "x", 1); else write(ev, &v, 8);
    }
    pthread_join(t, NULL);
    result(what, sum / ROUNDS, 0, 2);
}
static pthread_mutex_t pi;
static int inside, broken;
static long counted;
static void *pi_user(void *p) {
    for (int i = 0; i < 20000; i++) {
        pthread_mutex_lock(&pi);
        if (inside++) broken = 1;
        counted++;
        if (i % 512 == 0) usleep(100);
        inside--;
        pthread_mutex_unlock(&pi);
    }
    return p;
}
static void pi_mutex(void) { // Android's audio server has these
    pthread_mutexattr_t a;
    pthread_mutexattr_init(&a);
    pthread_mutexattr_setprotocol(&a, PTHREAD_PRIO_INHERIT);
    pthread_mutex_init(&pi, &a);
    pthread_t t[4];
    double t0 = now();
    for (int i = 0; i < 4; i++) pthread_create(&t[i], NULL, pi_user, NULL);
    for (int i = 0; i < 4; i++) pthread_join(t[i], NULL);
    if (broken || counted != 80000) { bad++; printf("[FAIL] two threads had a priority inheritance mutex\n"); }
    result("80000 rounds with a priority inheritance mutex", now() - t0, 0, 10000);
}
// Edge-triggered epoll, as Rust's libraries use it: news are told once, and no news is missed.
static void check(int ok, const char* what) { if (!ok) { bad++; printf("[FAIL] epoll, edges: %s\n", what); } }
static int ep, es[2], een;
static int news(int ms) { struct epoll_event e = {0}; int n = epoll_wait(ep, &e, 1, ms); return n == 1 ? (int)e.events : -n; }
static void* edge_echo(void* p) { // reads all there is after each event; a byte back for each
    char b[64];
    for (int got = 0; got < 3000;) {
        struct epoll_event e;
        if (epoll_wait(ep, &e, 1, 3000) != 1) { check(0, "an event got lost"); break; }
        for (int n; (n = read(es[0], b, sizeof b)) > 0;) { got += n; write(es[0], b, n); }
    }
    return p;
}
static void edges(void) {
    char b[8];
    ep = epoll_create1(0);
    een = eventfd(0, EFD_NONBLOCK);
    socketpair(AF_UNIX, SOCK_STREAM | SOCK_NONBLOCK, 0, es);
    struct epoll_event e = {EPOLLIN | EPOLLOUT | EPOLLRDHUP | EPOLLET, {.u32 = 1}}, v = {EPOLLIN | EPOLLET, {.u32 = 2}};
    epoll_ctl(ep, EPOLL_CTL_ADD, es[0], &e);
    check(news(100) == EPOLLOUT, "writable at first");
    double t0 = now(), c0 = clock();
    check(news(300) == 0, "writable, told twice");
    check(now() - t0 > 290, "the wait was too short");
    check((clock() - c0) / CLOCKS_PER_SEC < 0.15, "the wait took CPU time");
    write(es[1], "ab", 2);
    check(news(100) & EPOLLIN, "data");
    check(news(20) == 0, "the same data, told twice");
    read(es[0], b, 8);
    write(es[1], "c", 1);
    check(news(100) & EPOLLIN, "data after a read");
    read(es[0], b, 8);
    news(0);
    epoll_ctl(ep, EPOLL_CTL_ADD, een, &v);
    uint64_t one = 1;
    for (int i = 0; i < 3; i++) { write(een, &one, 8); check(news(100) & EPOLLIN, "an eventfd that nobody reads"); check(news(0) == 0, "an eventfd, told twice"); }
    epoll_ctl(ep, EPOLL_CTL_DEL, een, NULL);
    pthread_t t;
    pthread_create(&t, NULL, edge_echo, NULL);
    t0 = now();
    for (int i = 0; i < 3000; i++) {
        struct pollfd p = {es[1], POLLIN, 0};
        write(es[1], "x", 1);
        if (poll(&p, 1, 3000) != 1) { check(0, "no answer"); break; }
        read(es[1], b, 1);
    }
    pthread_join(t, NULL);
    result("3000 answers by edges", (now() - t0) / 3000, 0, 2);
    close(es[1]);
    check(news(100) & EPOLLRDHUP, "the end");
    check(read(es[0], b, 1) == 0, "nothing after the end");
    check(news(20) == 0, "the end, told twice");
}
static volatile int fired, value;
static void on_timer(union sigval v) { value = v.sival_int; __atomic_fetch_add(&fired, 1, __ATOMIC_RELAXED); }
static void on_signal(int s, siginfo_t *i, void *u) { if (i->si_code == SI_TIMER) value = 1; fired++; }
static void timers(void) { // of timer_create: with a thread, and with a signal
    timer_t t;
    struct sigevent e = {.sigev_notify = SIGEV_THREAD, .sigev_notify_function = on_timer, .sigev_value.sival_int = 42};
    struct itimerspec s = {{0, 10000000}, {0, 10000000}};
    if (timer_create(CLOCK_MONOTONIC, &e, &t)) { bad++; puts("[FAIL] timer_create"); return; }
    double t0 = now();
    timer_settime(t, 0, &s, 0);
    while (fired < 20 && now() - t0 < 3000) usleep(1000);
    timer_delete(t);
    result("20 ticks of 10 ms", now() - t0, 195, 320);
    if (value != 42) { bad++; puts("[FAIL] the timer's value"); }
    struct sigaction a = {.sa_sigaction = on_signal, .sa_flags = SA_SIGINFO};
    sigaction(SIGUSR2, &a, 0);
    e = (struct sigevent){.sigev_notify = SIGEV_THREAD_ID, .sigev_signo = SIGUSR2};
    e.sigev_notify_thread_id = gettid();
    s = (struct itimerspec){{0, 0}, {0, 20000000}};
    fired = value = 0;
    timer_create(CLOCK_MONOTONIC, &e, &t);
    t0 = now();
    timer_settime(t, 0, &s, 0);
    while (!fired && now() - t0 < 3000) usleep(1000);
    result("a signal after 20 ms", now() - t0, 19, 60);
    if (fired != 1 || !value) { bad++; puts("[FAIL] the timer's signal"); }
    timer_delete(t);
}
// execve() resets handlers, and what else a program has set for a signal: flags, restorer, mask.
struct raw_action { uint64_t handler, flags, restorer, mask; };
static int signals_are_new(void) {
    int good = 1;
    for (int s = 1; s < 65; s++) {
        struct raw_action a = {0};
        if (s != SIGKILL && s != SIGSTOP && syscall(SYS_rt_sigaction, s, 0, &a, 8)) return 0;
        if (s == SIGINT) good &= a.handler == 0 && !a.restorer && !a.mask && !a.flags;
        if (s == SIGALRM) good &= a.handler == 1 && !a.restorer && !a.mask && !a.flags;
    }
    return good;
}
static void exec_signals(void) {
    pid_t k = fork();
    if (!k) {
        struct raw_action a = {0, 0x04000000, 0x277910, 0x10};
        syscall(SYS_rt_sigaction, SIGINT, &a, 0, 8);
        a.handler = 1;
        syscall(SYS_rt_sigaction, SIGALRM, &a, 0, 8);
        execl("/proc/self/exe", "test-wait", "signals", (char *)0);
        _exit(9);
    }
    int st = 0;
    waitpid(k, &st, 0);
    int ok = WIFEXITED(st) && WEXITSTATUS(st) == 0;
    bad += !ok;
    printf("[%s] execve() resets what was set for signals (%#x)\n", ok ? "PASS" : "FAIL", st);
}
// An instruction that traps is a signal like any other.
static sigjmp_buf back;
static volatile int trap_sig, trap_code;
static volatile uintptr_t trap_ip;
static void on_trap(int s, siginfo_t *i, void *u) { trap_sig = s; trap_code = i->si_code; trap_ip = ((ucontext_t *)u)->uc_mcontext.gregs[REG_RIP]; siglongjmp(back, 1); }
extern char at_int3[], at_ud2[];
static void traps(void) {
    struct sigaction a = {.sa_sigaction = on_trap, .sa_flags = SA_SIGINFO};
    sigaction(SIGTRAP, &a, 0);
    sigaction(SIGILL, &a, 0);
    if (!sigsetjmp(back, 1)) __asm__ volatile(".globl at_int3\nat_int3: int3");
    int ok = trap_sig == SIGTRAP && trap_code == 0x80 && trap_ip == (uintptr_t)at_int3 + 1;
    if (!sigsetjmp(back, 1)) __asm__ volatile(".globl at_ud2\nat_ud2: ud2");
    ok &= trap_sig == SIGILL && trap_code == 2 && trap_ip == (uintptr_t)at_ud2;
    bad += !ok;
    printf("[%s] int3 and ud2 are signals\n", ok ? "PASS" : "FAIL");
}
// Memory that others may only read, see memfd_may in linux_proc.inc.
static void seals(void) {
    int f = syscall(SYS_memfd_create, "x", 2 /* MFD_ALLOW_SEALING */), g = syscall(SYS_memfd_create, "y", 0);
    ftruncate(f, 4096);
    char *w = mmap(0, 4096, PROT_READ | PROT_WRITE, MAP_SHARED, f, 0);
    int ok = fcntl(f, 1034) == 0 && fcntl(g, 1034) == 1 && fcntl(g, 1033, 2) < 0 && !fcntl(f, 1033, 0x10);
    w[5] = 7; // what was there before goes on
    pid_t k = fork(); // and another process sees it
    if (!k) {
        char *r = mmap(0, 4096, PROT_READ, MAP_SHARED, f, 0);
        _exit(!(fcntl(f, 1034) == 0x10 && r != MAP_FAILED && r[5] == 7 && mmap(0, 4096, PROT_READ | PROT_WRITE, MAP_SHARED, f, 0) == MAP_FAILED && mmap(0, 4096, PROT_READ | PROT_WRITE, MAP_PRIVATE, f, 0) != MAP_FAILED));
    }
    int st = 1;
    waitpid(k, &st, 0);
    ok &= !st;
    bad += !ok;
    printf("[%s] seals of a memfd\n", ok ? "PASS" : "FAIL");
    close(f), close(g);
}
// A pipe beside a socket, as Android's daemons wait: what comes is seen at once, also from another process, and so is its end.
static void pipes(void) {
    int s[2], p[2];
    socketpair(AF_UNIX, SOCK_STREAM, 0, s);
    pipe(p);
    double worst[3] = {0}, total = 0;
    int ok = 1;
    pid_t k = fork();
    if (!k) {
        close(p[0]);
        for (int i = 0; i < 20; i++) { usleep(15000); double t = now(); write(p[1], &t, sizeof t); }
        usleep(15000);
        double t = now();
        write(s[1], &t, sizeof t); // and then it ends, and the pipe with it
        _exit(0);
    }
    close(p[1]);
    for (int with = 1; with >= 0; with--) {
        struct pollfd f[2] = {{p[0], POLLIN, 0}, {s[0], POLLIN, 0}};
        double t;
        for (int i = 0; i < 10; i++) {
            ok &= poll(f, 1 + with, 1000) == 1 && f[0].revents == POLLIN && read(p[0], &t, sizeof t) == sizeof t;
            t = now() - t;
            total += t;
            if (t > worst[with]) worst[with] = t;
        }
    }
    double ended = 0;
    read(s[0], &ended, sizeof ended);
    struct pollfd f = {p[0], POLLIN, 0};
    ok &= poll(&f, 1, 3000) == 1 && f.revents & POLLHUP;
    worst[2] = now() - ended;
    waitpid(k, 0, 0);
    ok &= total / 20 < 2 && worst[2] < 60;
    bad += !ok;
    printf("[%s] a pipe is seen after %.3f ms (at most %.3f alone, %.3f beside a socket), its end after %.3f ms\n", ok ? "PASS" : "FAIL", total / 20, worst[0], worst[1], worst[2]);
    close(p[0]), close(s[0]), close(s[1]);
}
// Signals as something to read.
static int next_signal(int f, struct signalfd_siginfo *s) { memset(s, 0, sizeof *s); return read(f, s, sizeof *s) == sizeof *s ? (int)s->ssi_signo : -1; }
static void signal_files(void) {
    sigset_t set, was;
    struct signalfd_siginfo s, two[2];
    sigemptyset(&set);
    sigaddset(&set, SIGUSR1), sigaddset(&set, SIGCHLD), sigaddset(&set, SIGALRM);
    sigprocmask(SIG_BLOCK, &set, &was);
    signal(SIGALRM, SIG_DFL);
    int f = signalfd(-1, &set, SFD_NONBLOCK | SFD_CLOEXEC), e = epoll_create1(0), ok = f >= 0;
    struct epoll_event x = {EPOLLIN, {.fd = f}};
    epoll_ctl(e, EPOLL_CTL_ADD, f, &x);
    struct pollfd p = {f, POLLIN, 0};
#define CHECK(what) do { int good = (what); if (!good) printf("  line %d is wrong (signal %d, code %d, pid %d, status %d)\n", __LINE__, s.ssi_signo, s.ssi_code, s.ssi_pid, s.ssi_status); ok &= good; } while (0)
    CHECK(next_signal(f, &s) == -1 && errno == EAGAIN && poll(&p, 1, 0) == 0);
    CHECK(read(f, &s, 100) == -1 && errno == EINVAL);
    raise(SIGUSR1);
    CHECK(poll(&p, 1, 0) == 1 && next_signal(f, &s) == SIGUSR1 && s.ssi_code == SI_TKILL && s.ssi_pid == getpid());
    pid_t k = fork(); // one that tells, waits a little and ends
    if (!k) { usleep(20000); kill(getppid(), SIGUSR1); usleep(20000); _exit(7); }
    CHECK(poll(&p, 1, 2000) == 1 && next_signal(f, &s) == SIGUSR1 && s.ssi_code == SI_USER && s.ssi_pid == (uint32_t)k);
    double t = now();
    CHECK(epoll_wait(e, &x, 1, 2000) == 1 && next_signal(f, &s) == SIGCHLD && s.ssi_code == CLD_EXITED && s.ssi_pid == (uint32_t)k && s.ssi_status == 7);
    t = now() - t;
    waitpid(k, 0, 0);
    fcntl(f, F_SETFL, 0); // a read that waits
    struct itimerval it = {{0, 0}, {0, 30000}};
    setitimer(ITIMER_REAL, &it, 0);
    CHECK(next_signal(f, &s) == SIGALRM);
    kill(getpid(), SIGUSR1), kill(getpid(), SIGALRM);
    CHECK(read(f, two, sizeof two) == sizeof two && two[0].ssi_signo == SIGUSR1 && two[1].ssi_signo == SIGALRM);
    sigdelset(&set, SIGUSR1); // another set for the same descriptor
    CHECK(signalfd(f, &set, 0) == f && signalfd(e, &set, 0) == -1 && errno == EINVAL);
    kill(getpid(), SIGUSR1);
    CHECK(poll(&p, 1, 20) == 0);
    sigset_t left;
    sigpending(&left);
    CHECK(sigismember(&left, SIGUSR1));
    signal(SIGUSR1, SIG_IGN); // drops it
    sigprocmask(SIG_SETMASK, &was, 0);
    CHECK(t < 200);
    bad += !ok;
    printf("[%s] signalfd, the end of a child after %.1f ms\n", ok ? "PASS" : "FAIL", t);
    close(f), close(e);
}
int main(int argc, char **argv) {
    if (argc > 1 && !strcmp(argv[1], "signals")) return !signals_are_new();
    exec_signals();
    traps();
    seals();
    pipes();
    signal_files();
    pi_mutex();
    timers();
    edges();
    ev = eventfd(0, 0);
    socketpair(AF_UNIX, SOCK_SEQPACKET, 0, sp);
    ready("eventfd", 0, 0);
    ready("eventfd beside a socket", 1, 0);
    ready("socket beside an eventfd", 1, 1);
    double t0 = now();
    for (int i = 0; i < 50; i++) usleep(2000);
    result("sleep of 2 ms", (now() - t0) / 50, 1.99, 5);
    int t = timerfd_create(CLOCK_MONOTONIC, 0);
    struct itimerspec s = {{0, 16666667}, {0, 16666667}};
    timerfd_settime(t, 0, &s, NULL);
    double last = now(), off = 0;
    for (int i = 0; i < 60; i++) {
        uint64_t v;
        struct pollfd p = {t, POLLIN, 0};
        poll(&p, 1, -1);
        read(t, &v, 8);
        double n = now(), d = n - last - 16.667;
        off += d < 0 ? -d : d;
        last = n;
    }
    result("timer of 16.67 ms, is off by", off / 60, 0, 3);
    pthread_mutex_t m = PTHREAD_MUTEX_INITIALIZER;
    pthread_cond_t c = PTHREAD_COND_INITIALIZER;
    pthread_mutex_lock(&m);
    t0 = now();
    for (int i = 0; i < 30; i++) {
        struct timespec a;
        clock_gettime(CLOCK_REALTIME, &a);
        a.tv_nsec += 4000000;
        if (a.tv_nsec >= 1000000000) { a.tv_sec++; a.tv_nsec -= 1000000000; }
        pthread_cond_timedwait(&c, &m, &a);
    }
    result("condition with a time of 4 ms", (now() - t0) / 30, 3.9, 8);
    puts(bad ? "WAIT TESTS FAILED" : "ALL WAIT TESTS PASSED");
    return bad != 0;
}
