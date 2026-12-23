// Guest test: signals to threads and /proc/<pid>/task. Static x86_64 (bionic), run by regress.ps1.
#define _GNU_SOURCE
#include <dirent.h>
#include <errno.h>
#include <pthread.h>
#include <signal.h>
#include <stdatomic.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/prctl.h>
#include <sys/syscall.h>
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>
#include <linux/futex.h>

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

int main(int argc, char **argv) {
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
    printf(fails ? "%d FAILED\n" : "ALL THREAD TESTS PASSED\n", fails);
    return fails != 0;
}
