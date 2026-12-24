// How fast waits end: descriptors that become ready, and times. Android's 60 pictures a second need it.
#include <poll.h>
#include <pthread.h>
#include <stdint.h>
#include <stdio.h>
#include <sys/epoll.h>
#include <sys/eventfd.h>
#include <sys/socket.h>
#include <sys/timerfd.h>
#include <time.h>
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
int main(void) {
    pi_mutex();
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
