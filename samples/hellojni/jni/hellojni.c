#include <jni.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <android/log.h>
#include <pthread.h>
#include <stdint.h>
#include <time.h>
#include <android/looper.h>
#include <sys/epoll.h>
#include <sys/eventfd.h>
#include <sys/timerfd.h>
#include <unistd.h>

#define TAG "hellojni"

JNIEXPORT jstring JNICALL
Java_com_example_hellojni_MainActivity_stringFromJNI(JNIEnv *env, jobject thiz) {
    char buf[128];
    snprintf(buf, sizeof buf, "Hello from arm64 native code! (%s, %d-bit)", "aarch64", (int) (sizeof(void *) * 8));
    return (*env)->NewStringUTF(env, buf);
}

static jint native_add(JNIEnv *env, jclass clazz, jint a, jint b) {
    return a + b;
}

JNIEXPORT jstring JNICALL
Java_com_example_hellojni_MainActivity_reverse(JNIEnv *env, jclass clazz, jstring s) {
    const char *in = (*env)->GetStringUTFChars(env, s, NULL);
    size_t n = strlen(in);
    char *out = malloc(n + 1);
    for (size_t i = 0; i < n; i++) out[i] = in[n - 1 - i];
    out[n] = 0;
    (*env)->ReleaseStringUTFChars(env, s, in);
    jstring result = (*env)->NewStringUTF(env, out);
    free(out);
    return result;
}

static long long fib(int n) {
    return n < 2 ? n : fib(n - 1) + fib(n - 2);
}

JNIEXPORT jlong JNICALL
Java_com_example_hellojni_MainActivity_fib(JNIEnv *env, jclass clazz, jint n) {
    return fib(n);
}

/* Threads: workers add to a shared counter under a mutex, then hand a token around a ring with
 * a condition variable, so mutexes, condvars, join and thread exit all have to work. */
struct shared {
    pthread_mutex_t lock;
    pthread_cond_t cond;
    long counter;
    int turn;
    int n;
    int rounds;
    int order[64];
    int order_len;
};

struct worker {
    struct shared *s;
    int id;
    pid_t tid;
};

static void *work(void *arg) {
    struct worker *w = arg;
    struct shared *s = w->s;
    w->tid = gettid();
    for (int i = 0; i < 10000; i++) {
        pthread_mutex_lock(&s->lock);
        s->counter++;
        pthread_mutex_unlock(&s->lock);
    }
    for (int r = 0; r < s->rounds; r++) {
        pthread_mutex_lock(&s->lock);
        while (s->turn != w->id) pthread_cond_wait(&s->cond, &s->lock);
        if (s->order_len < 64) s->order[s->order_len++] = w->id;
        s->turn = (s->turn + 1) % s->n;
        pthread_cond_broadcast(&s->cond);
        pthread_mutex_unlock(&s->lock);
    }
    return (void *) (long) (w->id + 100);
}

static volatile int spin_flag;

static void *set_flag(void *arg) {
    volatile long x = 0;
    for (long i = 0; i < 2000000; i++) x += i;  /* plain computation, no system calls */
    __atomic_store_n(&spin_flag, 1, __ATOMIC_RELEASE);
    return NULL;
}

/* The caller busy-waits on a flag another thread sets: only works if the runner preempts. */
static int spin_test(void) {
    pthread_t t;
    spin_flag = 0;
    if (pthread_create(&t, NULL, set_flag, NULL) != 0) return 0;
    while (!__atomic_load_n(&spin_flag, __ATOMIC_ACQUIRE)) { }
    pthread_join(t, NULL);
    return 1;
}

/* Returns counter + 1000000 * (ring order correct) or a negative step number on failure. */
__attribute__((visibility("default"))) long apk2win_threads(int n) {
    if (n < 1 || n > 8) return -1;
    if (!spin_test()) return -6;
    struct shared s;
    memset(&s, 0, sizeof s);
    pthread_mutex_init(&s.lock, NULL);
    pthread_cond_init(&s.cond, NULL);
    s.n = n;
    s.rounds = 3;
    pthread_t th[8];
    struct worker ws[8];
    for (int i = 0; i < n; i++) {
        ws[i].s = &s;
        ws[i].id = i;
        ws[i].tid = 0;
        if (pthread_create(&th[i], NULL, work, &ws[i]) != 0) return -2;
    }
    for (int i = 0; i < n; i++) {
        void *ret = NULL;
        if (pthread_join(th[i], &ret) != 0) return -3;
        if ((long) ret != i + 100) return -4;
        if (ws[i].tid == 0 || ws[i].tid == gettid()) return -5;
    }
    int ok = s.order_len == n * s.rounds;
    for (int i = 0; ok && i < s.order_len; i++) ok = s.order[i] == i % n;
    return s.counter + (ok ? 1000000 : 0);
}

/* Descriptors the runtime emulates: a looper thread with a timerfd callback, eventfd + epoll
 * across threads, a pipe, and ALooper_wake. Returns a bit per step that worked (15 = all). */
static int timer_callbacks;

static int on_timer(int fd, int events, void *data) {
    uint64_t n;
    if (read(fd, &n, sizeof n) == sizeof n) timer_callbacks++;
    return 1;
}

static ALooper *volatile woken_looper;

static void *looper_thread(void *arg) {
    long ok = 0;
    ALooper *l = ALooper_prepare(0);
    int tfd = timerfd_create(CLOCK_MONOTONIC, TFD_NONBLOCK | TFD_CLOEXEC);
    ALooper_addFd(l, tfd, ALOOPER_POLL_CALLBACK, ALOOPER_EVENT_INPUT, on_timer, NULL);
    struct itimerspec ts = {{0, 0}, {0, 5 * 1000 * 1000}};
    timerfd_settime(tfd, 0, &ts, NULL);
    if (ALooper_pollOnce(2000, NULL, NULL, NULL) == ALOOPER_POLL_CALLBACK && timer_callbacks == 1) ok |= 1;
    woken_looper = l;
    if (ALooper_pollOnce(2000, NULL, NULL, NULL) == ALOOPER_POLL_WAKE) ok |= 8;
    close(tfd);
    return (void *) ok;
}

static void *write_later(void *arg) {
    usleep(10000);
    uint64_t v = 7;
    write((int) (long) arg, &v, sizeof v);
    return NULL;
}

__attribute__((visibility("default"))) long apk2win_io(void) {
    long ok = 0;
    pthread_t lt, wt;
    if (pthread_create(&lt, NULL, looper_thread, NULL) != 0) return -1;

    int efd = eventfd(0, EFD_CLOEXEC);
    int ep = epoll_create1(EPOLL_CLOEXEC);
    struct epoll_event ev = {.events = EPOLLIN, .data.u64 = 42};
    epoll_ctl(ep, EPOLL_CTL_ADD, efd, &ev);
    pthread_create(&wt, NULL, write_later, (void *) (long) efd);
    struct epoll_event got;
    uint64_t v = 0;
    if (epoll_wait(ep, &got, 1, 2000) == 1 && got.data.u64 == 42 && read(efd, &v, sizeof v) == 8 && v == 7) ok |= 2;
    pthread_join(wt, NULL);

    int p[2];
    char buf[4] = {0};
    if (pipe(p) == 0 && write(p[1], "hi", 2) == 2 && read(p[0], buf, 4) == 2 && buf[0] == 'h') ok |= 4;

    while (!woken_looper) usleep(1000);
    usleep(5000);
    ALooper_wake(woken_looper);
    void *r;
    pthread_join(lt, &r);
    return ok | (long) r;
}

static JavaVM *g_vm;

static void *call_java(void *arg) {
    JNIEnv *env;
    if ((*g_vm)->AttachCurrentThread(g_vm, &env, NULL) != JNI_OK) return NULL;
    jclass cls = (*env)->FindClass(env, "java/lang/Integer");
    jmethodID m = (*env)->GetStaticMethodID(env, cls, "toHexString", "(I)Ljava/lang/String;");
    jstring s = (*env)->CallStaticObjectMethod(env, cls, m, (jint) (long) arg);
    const char *c = (*env)->GetStringUTFChars(env, s, NULL);
    char *out = strdup(c);
    (*env)->ReleaseStringUTFChars(env, s, c);
    (*g_vm)->DetachCurrentThread(g_vm);
    return out;
}

JNIEXPORT jstring JNICALL
Java_com_example_hellojni_MainActivity_threads(JNIEnv *env, jclass clazz, jint n) {
    char buf[160];
    long r = apk2win_threads(n);
    pthread_t t;
    char *hex = NULL;
    if (pthread_create(&t, NULL, call_java, (void *) 48879L) == 0) pthread_join(t, (void **) &hex);
    snprintf(buf, sizeof buf, "threads(%d) = %ld, java from a thread: %s", n, r, hex ? hex : "(failed)");
    free(hex);
    return (*env)->NewStringUTF(env, buf);
}

JNIEXPORT jint JNI_OnLoad(JavaVM *vm, void *reserved) {
    JNIEnv *env;
    g_vm = vm;
    if ((*vm)->GetEnv(vm, (void **) &env, JNI_VERSION_1_6) != JNI_OK) return JNI_ERR;
    jclass cls = (*env)->FindClass(env, "com/example/hellojni/MainActivity");
    if (cls == NULL) return JNI_ERR;
    static const JNINativeMethod methods[] = {
        {"add", "(II)I", (void *) native_add},
    };
    if ((*env)->RegisterNatives(env, cls, methods, 1) != 0) return JNI_ERR;
    __android_log_print(ANDROID_LOG_INFO, TAG, "JNI_OnLoad: registered %d method(s)", 1);
    return JNI_VERSION_1_6;
}
