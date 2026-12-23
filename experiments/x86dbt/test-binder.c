// Binder between processes through Android's own libbinder_ndk. Needs a running servicemanager.
#include <android/binder_ibinder.h>
#include <android/binder_parcel.h>
#include <android/binder_status.h>
#include <dlfcn.h>
#include <errno.h>
#include <fcntl.h>
#include <pthread.h>
#include <signal.h>
#include <stdatomic.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>
#include <sys/syscall.h>
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>

static int fails;
#define CHECK(name, cond, ...) do { int ok_ = (cond); printf("%s %s", ok_ ? "[PASS]" : "[FAIL]", name); \
    if (!ok_) { fails++; printf("  "); printf(__VA_ARGS__); } printf("\n"); fflush(stdout); } while (0)
static double now(void) { struct timespec t; clock_gettime(CLOCK_MONOTONIC, &t); return t.tv_sec * 1000.0 + t.tv_nsec / 1e6; }
static void ms(int n) { struct timespec t = {n / 1000, n % 1000 * 1000000L}; while (nanosleep(&t, &t)) {} }

// Platform functions of libbinder_ndk.so that the NDK does not declare.
static binder_status_t (*add_service)(AIBinder *, const char *);
static AIBinder *(*check_service)(const char *);
static void (*start_pool)(void);
static bool (*set_max_threads)(uint32_t);

enum { ADD = 1, CALL_BACK, WRITE_FD, ONEWAY, COUNT, DIE, SLOW, ECHO, WHO, KEEP, GIVE_FD };
static atomic_int counter, disordered, destroyed;
static AIBinder *kept;
static AIBinder_Class *cls;

static AIBinder *call_i(AIBinder *b, int code, int v, AIBinder *obj, int fd, int flags, int *out, binder_status_t *st) {
    AParcel *in = NULL, *reply = NULL;
    *st = AIBinder_prepareTransaction(b, &in);
    if (*st) return NULL;
    AParcel_writeInt32(in, v);
    if (obj) AParcel_writeStrongBinder(in, obj);
    if (fd >= 0) AParcel_writeParcelFileDescriptor(in, fd);
    *st = AIBinder_transact(b, code, &in, &reply, flags);
    if (!*st && out && reply) AParcel_readInt32(reply, out);
    AParcel_delete(reply);
    return NULL;
}
static int call(AIBinder *b, int code, int v) { int r = -1; binder_status_t st; call_i(b, code, v, NULL, -1, 0, &r, &st); return st ? st : r; }

static void *on_create(void *a) { return a; }
static void on_destroy(void *a) { (void)a; destroyed++; }
static binder_status_t on_transact(AIBinder *self, transaction_code_t code, const AParcel *in, AParcel *out) {
    int v = 0, fd = -1, r = 0;
    AIBinder *cb = NULL;
    (void)self;
    AParcel_readInt32(in, &v);
    switch (code) {
    case ADD: return AParcel_writeInt32(out, v + 1);
    case CALL_BACK: { // back into the caller, `v` deep
        binder_status_t st;
        AParcel_readStrongBinder(in, &cb);
        AIBinder_associateClass(cb, cls);
        if (v > 0) call_i(cb, CALL_BACK, v - 1, self, -1, 0, &r, &st);
        AIBinder_decStrong(cb);
        return AParcel_writeInt32(out, r + 1);
    }
    case WRITE_FD:
        AParcel_readParcelFileDescriptor(in, &fd);
        r = (int)write(fd, "from the server", 15);
        close(fd);
        return AParcel_writeInt32(out, r);
    case GIVE_FD: {
        int m = (int)syscall(SYS_memfd_create, "t", 0);
        ftruncate(m, 65536);
        int *p = mmap(NULL, 65536, PROT_READ | PROT_WRITE, MAP_SHARED, m, 0);
        p[100] = v;
        AParcel_writeParcelFileDescriptor(out, m);
        close(m);
        return STATUS_OK;
    }
    case ONEWAY: if (counter++ != v) disordered++; return STATUS_OK;
    case COUNT: return AParcel_writeInt32(out, disordered ? -1000 : counter);
    case DIE: _exit(3);
    case SLOW: ms(v); return AParcel_writeInt32(out, 1);
    case ECHO: { int32_t n = 0; const char *s = NULL; (void)n; (void)s; AParcel_writeInt32(out, v); for (int i = 0; i < v; i++) AParcel_writeInt32(out, i); return STATUS_OK; }
    case WHO: return AParcel_writeInt32(out, AIBinder_getCallingPid() * 100000 + (int)AIBinder_getCallingUid());
    case KEEP: if (kept) AIBinder_decStrong(kept); kept = NULL; if (v) AParcel_readStrongBinder(in, &kept); return AParcel_writeInt32(out, 0);
    }
    return STATUS_UNKNOWN_TRANSACTION;
}

static pid_t server(const char *name) {
    pid_t k = fork();
    if (k) return k;
    set_max_threads(4);
    AIBinder *b = AIBinder_new(cls, NULL);
    if (add_service(b, name)) _exit(9);
    start_pool();
    for (;;) pause();
}
static AIBinder *find(const char *name) { for (int i = 0; i < 300; i++) { AIBinder *b = check_service(name); if (b) { AIBinder_associateClass(b, cls); return b; } ms(10); } return NULL; }

static atomic_int died;
static void on_death(void *cookie) { died += (int)(long)cookie; }
static void *slow(void *b) { return (void *)(long)call(b, SLOW, 300); }
static void *many(void *b) { long bad = 0; for (int i = 0; i < 500; i++) bad += call(b, ADD, i) != i + 1; return (void *)bad; }
static void *dies(void *b) { return (void *)(long)call(b, SLOW, 5000); }

int main(void) {
    void *h = dlopen("libbinder_ndk.so", RTLD_NOW);
    add_service = dlsym(h, "AServiceManager_addService");
    check_service = dlsym(h, "AServiceManager_checkService");
    start_pool = dlsym(h, "ABinderProcess_startThreadPool");
    set_max_threads = dlsym(h, "ABinderProcess_setThreadPoolMaxThreadCount");
    cls = AIBinder_Class_define("test.binder", on_create, on_destroy, on_transact);
    pid_t s1 = server("test.one"), s2 = server("test.two");
    AIBinder *a = find("test.one"), *b = find("test.two");
    CHECK("services are found", a && b, "%p %p", a, b);
    if (!a || !b) return 1;
    start_pool();
    CHECK("a call and its answer", call(a, ADD, 41) == 42, "%d", call(a, ADD, 41));
    CHECK("the server knows the caller", call(a, WHO, 0) == getpid() * 100000 + (int)getuid(), "%d", call(a, WHO, 0));
    double t0 = now();
    int bad = 0;
    for (int i = 0; i < 3000; i++) bad += call(a, ADD, i) != i + 1;
    double us = (now() - t0) / 3;
    CHECK("3000 calls", !bad, "%d wrong", bad);
    printf("  %.0f us per call\n", us);

    int r = 0; binder_status_t st;
    AIBinder *mine = AIBinder_new(cls, NULL);
    call_i(a, CALL_BACK, 6, mine, -1, 0, &r, &st);
    CHECK("calls back and forth, 7 deep", !st && r == 7, "st %d r %d", st, r);
    for (int i = 0; i < 400; i++) call_i(b, ONEWAY, i, NULL, -1, FLAG_ONEWAY, NULL, &st);
    int n = 0;
    for (int i = 0; i < 100 && (n = call(b, COUNT, 0)) != 400; i++) ms(10);
    CHECK("400 one-way calls arrive in order", n == 400, "%d", n);

    int p[2]; char buf[32] = "";
    pipe(p);
    call_i(a, WRITE_FD, 0, NULL, p[1], 0, &r, &st);
    close(p[1]);
    n = (int)read(p[0], buf, 31);
    CHECK("a pipe goes to the server", n == 15 && !strcmp(buf, "from the server") && read(p[0], buf, 1) == 0, "%d <%s>", n, buf);
    AParcel *in, *out = NULL; int fd = -1;
    AIBinder_prepareTransaction(a, &in); AParcel_writeInt32(in, 777);
    AIBinder_transact(a, GIVE_FD, &in, &out, 0); AParcel_readParcelFileDescriptor(out, &fd); AParcel_delete(out);
    int *m = fd < 0 ? MAP_FAILED : mmap(NULL, 65536, PROT_READ, MAP_SHARED, fd, 0);
    CHECK("shared memory comes back", m != MAP_FAILED && m[100] == 777, "fd %d", fd);

    out = NULL; AIBinder_prepareTransaction(a, &in); AParcel_writeInt32(in, 100000);
    st = AIBinder_transact(a, ECHO, &in, &out, 0); AParcel_readInt32(out, &n);
    bad = n != 100000; for (int i = 0; i < 100000 && !bad; i++) { AParcel_readInt32(out, &r); bad = r != i; }
    AParcel_delete(out);
    CHECK("400 kB in one answer", !st && !bad, "st %d n %d", st, n);
    out = NULL; AIBinder_prepareTransaction(a, &in); AParcel_writeInt32(in, 1000000);
    st = AIBinder_transact(a, ECHO, &in, &out, 0); AParcel_delete(out);
    CHECK("too much data is an error, not a hang", st != 0 && call(a, ADD, 1) == 2, "st %d", st);

    pthread_t t[4]; void *v; long sum = 0;
    t0 = now();
    for (int i = 0; i < 4; i++) pthread_create(&t[i], NULL, slow, a);
    for (int i = 0; i < 4; i++) { pthread_join(t[i], &v); sum += (long)v; }
    double el = now() - t0;
    CHECK("four calls run at the same time", sum == 4 && el < 900, "%ld in %.0f ms", sum, el);
    sum = 0;
    for (int i = 0; i < 4; i++) pthread_create(&t[i], NULL, many, i & 1 ? a : b);
    for (int i = 0; i < 4; i++) { pthread_join(t[i], &v); sum += (long)v; }
    CHECK("2000 calls from four threads", !sum, "%ld wrong", sum);

    // The server holds our object; it goes away when the server lets it go.
    destroyed = 0;
    AIBinder *obj = AIBinder_new(cls, NULL);
    call_i(a, KEEP, 1, obj, -1, 0, &r, &st);
    AIBinder_decStrong(obj);
    ms(100);
    int early = destroyed;
    call(a, KEEP, 0);
    for (int i = 0; i < 100 && !destroyed; i++) ms(10);
    CHECK("references keep an object alive, no longer", !early && destroyed == 1, "%d %d", early, (int)destroyed);

    AIBinder_DeathRecipient *dr = AIBinder_DeathRecipient_new(on_death);
    AIBinder_linkToDeath(a, dr, (void *)1);
    AIBinder_linkToDeath(b, dr, (void *)10);
    pthread_create(&t[0], NULL, dies, b);
    ms(100);
    t0 = now();
    kill(s2, SIGKILL);
    pthread_join(t[0], &v);
    CHECK("a waiting call ends when the server is killed", (int)(long)v == STATUS_DEAD_OBJECT && now() - t0 < 1000, "%ld after %.0f ms", (long)v, now() - t0);
    for (int i = 0; i < 100 && died < 10; i++) ms(10);
    CHECK("death notification of the right one", died == 10, "%d", (int)died);
    CHECK("calls to it fail at once", call(b, ADD, 1) == STATUS_DEAD_OBJECT && !AIBinder_isAlive(b), "%d", call(b, ADD, 1));
    CHECK("the other one still works", call(a, ADD, 1) == 2, "");
    call(a, DIE, 0);
    for (int i = 0; i < 100 && died < 11; i++) ms(10);
    CHECK("and tells when it exits", died == 11, "%d", (int)died);
    CHECK("the service manager forgets it", !check_service("test.one") || (ms(200), !check_service("test.one")), "");
    waitpid(s1, NULL, 0); waitpid(s2, NULL, 0);
    printf(fails ? "%d FAILED\n" : "ALL BINDER TESTS PASSED\n", fails);
    fflush(stdout);
    _exit(fails != 0);
}
