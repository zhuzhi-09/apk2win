// Local sockets: message boundaries of SOCK_SEQPACKET, and descriptors sent with SCM_RIGHTS.
#define _GNU_SOURCE
#include <errno.h>
#include <fcntl.h>
#include <linux/netlink.h>
#include <linux/rtnetlink.h>
#include <net/if.h>
#include <poll.h>
#include <stddef.h>
#include <stdio.h>
#include <string.h>
#include <sys/mman.h>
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
int main(void) {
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
