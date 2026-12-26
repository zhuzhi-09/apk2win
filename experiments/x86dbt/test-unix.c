// Local sockets: message boundaries of SOCK_SEQPACKET, and descriptors sent with SCM_RIGHTS.
#define _GNU_SOURCE
#include <errno.h>
#include <fcntl.h>
#include <linux/netlink.h>
#include <linux/rtnetlink.h>
#include <net/if.h>
#include <poll.h>
#include <sched.h>
#include <signal.h>
#include <pthread.h>
#include <stddef.h>
#include <stdint.h>
#include <sys/epoll.h>
#include <sys/eventfd.h>
#include <stdio.h>
#include <string.h>
#include <sys/mman.h>
#include <sys/prctl.h>
#include <sys/stat.h>
#include <sys/xattr.h>
#include <sys/socket.h>
#include <sys/time.h>
#include <sys/syscall.h>
#include <sys/un.h>
#include <sys/wait.h>
#include <unistd.h>
static int bad;
static void check(const char *what, long got, long want) { int ok = got == want; bad += !ok; printf("%s %s", ok ? "ok  " : "FAIL", what); if (!ok) printf(": %ld, not %ld", got, want); puts(""); fflush(stdout); }
// Questions to the kernel about the network interfaces always get an answer; programs wait for it.
static long ask(int s, int type, int flags, const char *name, char *b, int room) {
    struct { struct nlmsghdr h; struct ifinfomsg m; struct rtattr a; char name[12]; } q = {0};
    q.h.nlmsg_len = NLMSG_LENGTH(sizeof q.m); q.h.nlmsg_type = type; q.h.nlmsg_flags = NLM_F_REQUEST | flags; q.h.nlmsg_seq = 7;
    if (name) { q.a.rta_type = IFLA_IFNAME; q.a.rta_len = RTA_LENGTH(strlen(name) + 1); strcpy(q.name, name); q.h.nlmsg_len += RTA_ALIGN(q.a.rta_len); }
    if (send(s, &q, q.h.nlmsg_len, 0) < 0) return -errno;
    long n = recv(s, b, room, 0);
    if (n < 0) return -errno;
    struct nlmsghdr *h = (void *)b;
    return h->nlmsg_type == NLMSG_ERROR ? ((struct nlmsgerr *)NLMSG_DATA(h))->error : h->nlmsg_type;
}
static void netlink(void) {
    int s = socket(AF_NETLINK, SOCK_RAW, NETLINK_ROUTE);
    struct timeval t = {0, 300000};
    char b[4096];
    setsockopt(s, SOL_SOCKET, SO_RCVTIMEO, &t, sizeof t); // so that this ends if there is no answer
    check("one interface by its name", ask(s, RTM_GETLINK, 0, "lo", b, sizeof b), RTM_NEWLINK);
    check("which is that one", ((struct ifinfomsg *)NLMSG_DATA((struct nlmsghdr *)b))->ifi_index, 1);
    check("one that is not there", ask(s, RTM_GETLINK, 0, "none", b, sizeof b), -ENODEV);
    check("all addresses, asked for with one bit of NLM_F_DUMP", ask(s, RTM_GETADDR, NLM_F_ROOT, NULL, b, sizeof b), RTM_NEWADDR);
    int end = 0;
    for (long n; !end && (n = recv(s, b, sizeof b, 0)) > 0;) end = ((struct nlmsghdr *)b)->nlmsg_type == NLMSG_DONE;
    check("and their end", end, 1);
    check("a time limit", recv(s, b, sizeof b, 0) < 0 ? errno : 0, EAGAIN);
    close(s);
}
static long put(int s, const char *t, int n, const int *fd, int fds) {
    char c[64] = {0};
    struct iovec v = {(void *)t, n};
    struct msghdr m = {.msg_iov = &v, .msg_iovlen = 1};
    if (fds) {
        m.msg_control = c; m.msg_controllen = CMSG_SPACE(4 * fds);
        struct cmsghdr *h = CMSG_FIRSTHDR(&m);
        h->cmsg_level = SOL_SOCKET; h->cmsg_type = SCM_RIGHTS; h->cmsg_len = CMSG_LEN(4 * fds);
        memcpy(CMSG_DATA(h), fd, 4 * fds);
    }
    return sendmsg(s, &m, 0);
}
static long get(int s, char *t, int n, int *fd, int *fds, int *flags) {
    char c[64];
    struct iovec v = {t, n};
    struct msghdr m = {.msg_iov = &v, .msg_iovlen = 1, .msg_control = c, .msg_controllen = sizeof c};
    long r = recvmsg(s, &m, MSG_CMSG_CLOEXEC);
    struct cmsghdr *h = CMSG_FIRSTHDR(&m);
    *fds = h ? (h->cmsg_len - CMSG_LEN(0)) / 4 : 0;
    if (h) memcpy(fd, CMSG_DATA(h), 4 * *fds);
    if (flags) *flags = m.msg_flags;
    return r;
}
/* Chromium asks for these with wrong flags to see whether there is the call at all, and ends if it gets one. */
static void flags(void) {
    int p[2], s = socket(AF_UNIX, SOCK_STREAM, 0);
    uint64_t cookie = 0;
    socklen_t n = sizeof cookie;
    check("memfd_create, wrong flags", syscall(SYS_memfd_create, "", ~0) < 0 ? errno : 0, EINVAL);
    check("eventfd2, wrong flags", syscall(SYS_eventfd2, 0, ~0) < 0 ? errno : 0, EINVAL);
    check("pipe2, wrong flags", syscall(SYS_pipe2, p, ~0) < 0 ? errno : 0, EINVAL);
    check("dup3, wrong flags", syscall(SYS_dup3, s, 90, ~0) < 0 ? errno : 0, EINVAL);
    check("epoll_create1, wrong flags", syscall(SYS_epoll_create1, ~0) < 0 ? errno : 0, EINVAL);
    check("timerfd_create, wrong flags", syscall(SYS_timerfd_create, 1, ~0) < 0 ? errno : 0, EINVAL);
    check("inotify_init1, wrong flags", syscall(SYS_inotify_init1, ~0) < 0 ? errno : 0, EINVAL);
    for (int i = 0; i < 2; i++) { int f = i ? syscall(SYS_eventfd2, 3, EFD_SEMAPHORE | EFD_CLOEXEC | EFD_NONBLOCK) : syscall(SYS_memfd_create, "", 3); check(i ? "eventfd2, all its flags" : "memfd_create, two flags", f >= 0, 1); close(f); }
    check("SO_COOKIE", getsockopt(s, SOL_SOCKET, 57, &cookie, &n), 0);
    check("eight bytes of it", n == 8 && cookie != 0, 1);
    close(s);
}

/* An eventfd that another process gets is the same for both, also for who waits for it already. */
static void *reader(void *fd) { uint64_t n = 0; return (void *)(long)(read(*(int *)fd, &n, 8) == 8 ? n : 99); }
static void events(void) {
    int s[2], e[2] = {eventfd(2, EFD_NONBLOCK), eventfd(0, 0)}, got[4], n, fl, st = 0, d = dup(e[0]), ep = epoll_create1(0);
    uint64_t v = 0;
    char b[8];
    void *r = 0;
    struct epoll_event w = {.events = EPOLLIN};
    struct stat f;
    pthread_t t;
    alarm(30); /* it would wait for ever */
    socketpair(AF_UNIX, SOCK_STREAM, 0, s);
    pid_t k = fork(); /* it has copies of its own, which it does not use */
    if (!k) {
        if (get(s[1], b, 8, got, &n, &fl) != 1 || n != 2) _exit(1);
        if (read(got[0], &v, 8) != 8 || v != 2) _exit(2);
        if (read(got[0], &v, 8) != -1 || errno != EAGAIN) _exit(3);
        if (read(got[0], &v, 4) != -1 || errno != EINVAL) _exit(4);
        v = 5;
        if (write(got[1], &v, 8) != 8) _exit(5);
        struct pollfd p = {got[0], POLLIN, 0};
        for (int sum = 0; sum < 7; sum += (int)v) if (poll(&p, 1, 5000) != 1 || read(got[0], &v, 8) != 8 || v > 7) _exit(6); /* 3 and 4, or both at once */
        v = 9; write(got[0], &v, 8);
        _exit(0);
    }
    pthread_create(&t, NULL, reader, &e[1]);
    usleep(100000);
    epoll_ctl(ep, EPOLL_CTL_ADD, d, &w);
    put(s[0], "x", 1, e, 2);
    pthread_join(t, &r);
    check("who read an eventfd when it was passed on", (long)r, 5);
    check("empty for both", epoll_wait(ep, &w, 1, 0), 0);
    v = 3; write(e[0], &v, 8); v = 4; write(d, &v, 8);
    waitpid(k, &st, 0);
    check("the other process and the eventfds", WEXITSTATUS(st), 0);
    check("news from it", epoll_wait(ep, &w, 1, 5000), 1);
    check("after its end", read(d, &v, 8) == 8 ? (long)v : -errno, 9);
    check("not a socket", fstat(d, &f) == 0 && S_ISSOCK(f.st_mode), 0);
    int q = eventfd(3, EFD_SEMAPHORE | EFD_NONBLOCK);
    put(s[0], "x", 1, &q, 1);
    get(s[1], b, 8, got, &n, &fl);
    long sum = 0;
    for (n = 0; read(n & 1 ? q : got[0], &v, 8) == 8; n++) sum += v;
    check("one at a time", sum * 10 + n, 33);
    close(s[0]); close(s[1]); close(d); close(ep); close(q); close(got[0]); close(e[0]); close(e[1]);
    alarm(0);
}

/* What replaces memory in use is there at once for the other threads. */
static volatile int g_over;
static void *looks(void *p) { long wrong = 0; while (!g_over) for (int i = 0; i < 16; i++) wrong += ((volatile long *)p)[i * 4096 + 7] != 0x1234567; return (void *)wrong; }
static void replaced(void) {
    size_t len = 16 * 4096 * sizeof(long);
    int f = syscall(SYS_memfd_create, "x", 1);
    pthread_t t[2];
    void *r[2];
    ftruncate(f, len);
    long *w = mmap(NULL, len, PROT_READ | PROT_WRITE, MAP_SHARED, f, 0), *at = mmap(NULL, len + 8192, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0) + 4096;
    for (size_t i = 0; i < len / sizeof *w; i++) at[i] = w[i] = 0x1234567;
    for (int i = 0; i < 2; i++) pthread_create(&t[i], NULL, looks, at);
    int failed = 0;
    for (int i = 0; i < 300; i++) failed += mmap(at, len, PROT_READ, MAP_SHARED | MAP_FIXED, f, 0) != at;
    g_over = 1;
    for (int i = 0; i < 2; i++) pthread_join(t[i], &r[i]);
    check("memory replaced under other threads", failed, 0);
    check("what they saw", (long)r[0] + (long)r[1], 0);
    munmap(w, len); close(f);
}

/* The kernel does not write where the program itself may not. Chromium makes sure of that. */
static void refused(void) {
    char *p = mmap(NULL, 0x20000, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
    long pipes[2];
    memset(p, 1, 0x20000);
    mprotect(p, 0x1000e, PROT_READ);
    check("getrlimit to read-only memory", syscall(SYS_getrlimit, 6, p) < 0 ? errno : 0, EFAULT);
    check("which stays as it is", p[0], 1);
    check("getrlimit behind it", syscall(SYS_getrlimit, 6, p + 0x11000), 0);
    check("prlimit64", syscall(SYS_prlimit64, 0, 7, NULL, p) < 0 ? errno : 0, EFAULT);
    check("uname", syscall(SYS_uname, p) < 0 ? errno : 0, EFAULT);
    check("sysinfo", syscall(SYS_sysinfo, p) < 0 ? errno : 0, EFAULT);
    check("getrusage", syscall(SYS_getrusage, 0, p) < 0 ? errno : 0, EFAULT);
    check("pipe2", syscall(SYS_pipe2, p, 0) < 0 ? errno : 0, EFAULT);
    check("getrandom", syscall(SYS_getrandom, p, 16, 0) < 0 ? errno : 0, EFAULT);
    check("no memory at all", syscall(SYS_getrlimit, 6, 0x1000) < 0 ? errno : 0, EFAULT);
    check("pipe2, in order", syscall(SYS_pipe2, pipes, 0), 0);
    close(((int *)pipes)[0]); close(((int *)pipes)[1]);
    int st = -1;
    long k = syscall(SYS_clone, SIGCHLD | CLONE_CHILD_SETTID | CLONE_PARENT_SETTID, NULL, NULL, NULL, 0); /* the numbers go nowhere, and that is no error */
    if (!k) _exit(5);
    waitpid(k, &st, 0);
    check("a child whose number goes nowhere", WEXITSTATUS(st), 5);
    munmap(p, 0x20000);
}

/* What /proc says of itself: the kind of file system, the same by name and by descriptor, maps in order, map_files. */
static void procfs(void) {
    struct { long type, rest[14]; } f;
    struct stat a, b;
    int fd = open("/proc/self/status", O_RDONLY), files = 0, links = 0, wrong = 0, stack = 0;
    check("statfs /proc/self/status", syscall(SYS_statfs, "/proc/self/status", &f) ? -errno : f.type, 0x9FA0);
    check("fstatfs of it", syscall(SYS_fstatfs, fd, &f) ? -errno : f.type, 0x9FA0);
    check("it has no blocks", f.rest[1], 0);
    check("statfs /sys", syscall(SYS_statfs, "/sys", &f) ? -errno : f.type, 0x62656572);
    check("statfs /dev/null", syscall(SYS_statfs, "/dev/null", &f) ? -errno : f.type, 0x01021994);
    check("statfs /data", syscall(SYS_statfs, "/data", &f) ? -errno : f.type, 0xEF53);
    check("statfs of nothing", syscall(SYS_statfs, "/data/none", &f) ? errno : 0, ENOENT);
    check("fstatfs of no descriptor", syscall(SYS_fstatfs, 999, &f) ? errno : 0, EBADF);
    check("stat, fstat", stat("/proc/self/status", &a) | fstat(fd, &b), 0);
    check("the same file", a.st_ino && a.st_ino == b.st_ino && a.st_mode == b.st_mode && a.st_uid == b.st_uid && a.st_nlink == b.st_nlink, 1);
    close(fd);
    char l[600], name[64], to[512];
    unsigned long last = 0, s, e, ino;
    char prot[8];
    FILE *m = fopen("/proc/self/maps", "r");
    while (fgets(l, sizeof l, m)) {
        if (sscanf(l, "%lx-%lx %7s %*x %*s %lu", &s, &e, prot, &ino) != 4 || s < last || e <= s) wrong++;
        last = e;
        stack += strstr(l, "[stack]") != 0 && (unsigned long)l >= s && (unsigned long)l < e;
        if (!ino) continue;
        files++;
        snprintf(name, sizeof name, "/proc/self/map_files/%lx-%lx", s, e);
        long n = readlink(name, to, sizeof to - 1);
        to[n > 0 ? n : 0] = 0;
        links += n > 0 && strstr(l, to) && !lstat(name, &a) && S_ISLNK(a.st_mode);
    }
    fclose(m);
    check("maps in order, nothing twice", wrong, 0);
    check("the stack is there once", stack, 1);
    check("maps has files", files > 0, 1);
    check("each is a link in map_files", links, files);
    int st = -1, k = fork();
    if (!k) {
        if (prctl(PR_GET_DUMPABLE) != 1) _exit(1);
        if (setresuid(10123, 10123, 10123)) _exit(2);
        if (prctl(PR_GET_DUMPABLE) != 0) _exit(3);
        if (open("/proc/self/map_files", O_RDONLY | O_DIRECTORY) >= 0 || errno != EACCES) _exit(4);
        prctl(PR_SET_DUMPABLE, 1);
        if (open("/proc/self/map_files", O_RDONLY | O_DIRECTORY) < 0) _exit(5);
        if (open(name, O_RDONLY) >= 0 || errno != EPERM) _exit(6);
        _exit(0);
    }
    waitpid(k, &st, 0);
    check("map_files of a program with another identity", st >> 8, 0);
}

int main(void) {
    procfs();
    refused();
    flags();
    events();
    replaced();
    int s[2], fd[4], n, fl, type = 0;
    socklen_t tl = sizeof type;
    char b[64];
    check("socketpair", socketpair(AF_UNIX, SOCK_SEQPACKET, 0, s), 0);
    getsockopt(s[0], SOL_SOCKET, SO_TYPE, &type, &tl);
    check("SO_TYPE", type, SOCK_SEQPACKET);
    write(s[0], "one", 3); write(s[0], "three", 5); write(s[0], "x", 1);
    check("peek", recv(s[1], b, sizeof b, MSG_PEEK), 3);
    check("first message", read(s[1], b, sizeof b), 3);
    check("cut message", get(s[1], b, 2, fd, &n, &fl), 2);
    check("MSG_TRUNC", fl & MSG_TRUNC, MSG_TRUNC);
    check("the message after it", read(s[1], b, sizeof b), 1);
    check("nothing more", recv(s[1], b, sizeof b, MSG_DONTWAIT), -1);
    int mem = syscall(SYS_memfd_create, "m", 0), p[2];
    ftruncate(mem, 4096); pwrite(mem, "shared", 6, 0); pipe(p);
    socketpair(AF_UNIX, SOCK_STREAM, 0, fd); // a socket to pass on, too
    int give[3] = {mem, p[1], fd[1]}, keep = fd[0];
    pid_t k = fork();
    if (!k) {
        close(s[0]); close(keep);
        long r = get(s[1], b, sizeof b, fd, &n, NULL);
        char *q = mmap(0, 4096, 3, MAP_SHARED, fd[0], 0);
        int ok = r == 4 && n == 3 && !memcmp(q, "shared", 6) && (fcntl(fd[0], F_GETFD) & 1);
        memcpy(q, "CHANGE", 6); write(fd[1], "pipe", 4); write(fd[2], "sock", 4);
        _exit(ok ? 7 : 1);
    }
    check("send three descriptors", put(s[0], "take", 4, give, 3), 4);
    close(p[1]); close(give[2]);
    waitpid(k, &n, 0);
    check("another process gets them", WEXITSTATUS(n), 7);
    pread(mem, b, 6, 0);
    check("shared memory", memcmp(b, "CHANGE", 6), 0);
    check("pipe", read(p[0], b, 9), 4);
    check("socket", read(keep, b, 9), 4);
    check("their ends are closed", read(p[0], b, 9) + read(keep, b, 9), 0);
    // streams: a read ends before the bytes that bring the next descriptors
    socketpair(AF_UNIX, SOCK_STREAM, 0, s);
    put(s[0], "ab", 2, &mem, 1); put(s[0], "cd", 2, &mem, 1); write(s[0], "ef", 2);
    check("stream, first", get(s[1], b, 64, fd, &n, NULL) * 10 + n, 21);
    check("stream, rest", get(s[1], b, 64, fd, &n, NULL) * 10 + n, 41);
    // by name
    struct sockaddr_un a = {.sun_family = AF_UNIX, .sun_path = "test-unix.sock"};
    unlink(a.sun_path);
    int l = socket(AF_UNIX, SOCK_SEQPACKET, 0), c = socket(AF_UNIX, SOCK_SEQPACKET, 0);
    check("bind", bind(l, (void *)&a, sizeof a), 0);
    check("listen", listen(l, 4), 0);
    check("connect", connect(c, (void *)&a, sizeof a), 0);
    put(c, "early", 5, &mem, 1); write(c, "2", 1); // before accept()
    int d = accept4(l, 0, 0, SOCK_CLOEXEC);
    struct pollfd pf = {d, POLLIN};
    check("poll", poll(&pf, 1, 1000), 1);
    check("sent before accept", get(d, b, 64, fd, &n, NULL) * 10 + n, 51);
    check("its next", read(d, b, 64), 1);
    close(c);
    poll(&pf, 1, 1000);
    check("POLLHUP", pf.revents & POLLHUP, POLLHUP);
    check("end", read(d, b, 64), 0);
    // abstract names
    struct sockaddr_un x = {.sun_family = AF_UNIX, .sun_path = "\0test-unix"};
    socklen_t xl = offsetof(struct sockaddr_un, sun_path) + 10;
    l = socket(AF_UNIX, SOCK_STREAM, 0); c = socket(AF_UNIX, SOCK_STREAM, 0);
    check("nobody there", connect(c, (void *)&x, xl), -1);
    check("abstract bind", bind(l, (void *)&x, xl), 0);
    check("abstract listen", listen(l, 4), 0);
    check("taken", bind(c, (void *)&x, xl), -1);
    check("abstract connect", connect(c, (void *)&x, xl), 0);
    close(l); close(c);
    l = socket(AF_UNIX, SOCK_STREAM, 0);
    check("free again", bind(l, (void *)&x, xl), 0);
    unlink(a.sun_path);
    // datagrams
    struct sockaddr_un g = {AF_UNIX, "test-unix.dgram"};
    unlink(g.sun_path);
    l = socket(AF_UNIX, SOCK_DGRAM | SOCK_NONBLOCK, 0); c = socket(AF_UNIX, SOCK_DGRAM, 0);
    check("nowhere to send", sendto(c, "x", 1, 0, (void *)&g, sizeof g), -1);
    check("dgram bind", bind(l, (void *)&g, sizeof g), 0);
    check("nothing yet", read(l, b, 64), -1);
    check("sendto", sendto(c, "first", 5, 0, (void *)&g, sizeof g), 5);
    check("dgram connect", connect(c, (void *)&g, sizeof g), 0);
    check("write", write(c, "2", 1), 1);
    pf = (struct pollfd){l, POLLIN};
    check("dgram poll", poll(&pf, 1, 1000), 1);
    check("one message", read(l, b, 64), 5);
    poll(&pf, 1, 1000);
    check("and the next", read(l, b, 64), 1);
    unlink(g.sun_path);
    // a file that gets its name later
    unlink("test-unix.file");
    char name[64];
    int f = open(".", O_WRONLY | O_TMPFILE, 0640);
    check("O_TMPFILE", f >= 0 && write(f, "hello", 5) == 5, 1);
    snprintf(name, sizeof name, "/proc/self/fd/%d", f);
    check("linkat", linkat(AT_FDCWD, name, AT_FDCWD, "test-unix.file", AT_SYMLINK_FOLLOW), 0);
    close(f);
    f = open("test-unix.file", O_RDONLY);
    check("it stays", read(f, b, 64), 5);
    close(f);
    unlink("test-unix.file");
    // attributes and owners
    mkdir("test-unix.dir", 0755);
    check("no attribute", getxattr("test-unix.dir", "user.Default", b, 64), -1);
    check("setxattr", setxattr("test-unix.dir", "user.Default", "", 0, 0), 0);
    check("an empty one", getxattr("test-unix.dir", "user.Default", b, 64), 0);
    check("another", setxattr("test-unix.dir", "user.inode", "12345678", 8, 0), 0);
    check("XATTR_CREATE", setxattr("test-unix.dir", "user.inode", "1", 1, XATTR_CREATE), -1);
    check("getxattr", getxattr("test-unix.dir", "user.inode", b, 64), 8);
    check("listxattr", listxattr("test-unix.dir", b, 64), 13 + 11);
    check("removexattr", removexattr("test-unix.dir", "user.Default"), 0);
    check("removed", getxattr("test-unix.dir", "user.Default", b, 64), -1);
    struct stat st1;
    check("chown", chown("test-unix.dir", 10050, 10051), 0);
    check("owner", stat("test-unix.dir", &st1) ? -1 : (long)st1.st_uid * 100000 + st1.st_gid, 1005010051);
    check("chmod", chmod("test-unix.dir", 0711) || stat("test-unix.dir", &st1) ? -1 : (long)st1.st_mode & 0777, 0711);
    check("still the owner", st1.st_uid, 10050);
    rename("test-unix.dir", "test-unix.dir2");
    check("renamed", stat("test-unix.dir2", &st1) ? -1 : (long)st1.st_uid, 10050);
    check("with its attribute", getxattr("test-unix.dir2", "user.inode", b, 64), 8);
    rmdir("test-unix.dir2");
    // a process as a descriptor
    int child = fork();
    if (!child) { usleep(50000); _exit(3); }
    f = syscall(434, child, 0);
    pf = (struct pollfd){f, POLLIN};
    check("pidfd, alive", poll(&pf, 1, 0), 0);
    check("pidfd, gone", poll(&pf, 1, 3000), 1);
    int st = 0;
    waitpid(child, &st, 0);
    check("its status", WEXITSTATUS(st), 3);
    netlink();
    puts(bad ? "UNIX SOCKET TESTS FAILED" : "ALL UNIX SOCKET TESTS PASSED");
    return bad;
}
