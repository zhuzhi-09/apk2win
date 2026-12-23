// Guest test for wkernel: AF_INET sockets (over loopback) and MAP_SHARED file mappings
// must behave as on Linux. Built and run by run.ps1; needs no network.
#include <arpa/inet.h>
#include <errno.h>
#include <fcntl.h>
#include <netinet/tcp.h>
#include <poll.h>
#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/epoll.h>
#include <sys/mman.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>

static int fails;
#define CHECK(name, cond, ...) do { \
    int ok_ = (cond); \
    printf("%s %s", ok_ ? "[PASS]" : "[FAIL]", name); \
    if (!ok_) { fails++; printf("  "); printf(__VA_ARGS__); } \
    printf("\n"); fflush(stdout); } while (0)

static long ms(void) { struct timespec t; clock_gettime(CLOCK_MONOTONIC, &t); return t.tv_sec * 1000 + t.tv_nsec / 1000000; }

static struct sockaddr_in loop(int port) {
    struct sockaddr_in a = {.sin_family = AF_INET, .sin_port = htons(port)};
    a.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    return a;
}
static int port_of(int s) { struct sockaddr_in a; socklen_t l = sizeof a; getsockname(s, (void *)&a, &l); return ntohs(a.sin_port); }
static int listener(void) {
    int s = socket(AF_INET, SOCK_STREAM, 0), one = 1;
    struct sockaddr_in a = loop(0);
    setsockopt(s, SOL_SOCKET, SO_REUSEADDR, &one, sizeof one);
    if (bind(s, (void *)&a, sizeof a) || listen(s, 8)) perror("listener");
    return s;
}
static void tcp_pair(int *c, int *s) {
    int l = listener();
    struct sockaddr_in a = loop(port_of(l));
    *c = socket(AF_INET, SOCK_STREAM, 0);
    if (connect(*c, (void *)&a, sizeof a)) perror("connect");
    *s = accept(l, NULL, NULL);
    close(l);
}
static short polled(int fd, short ev, int t) { struct pollfd p = {fd, ev, 0}; poll(&p, 1, t); return p.revents; }

static void *late_sender(void *p) {
    int fd = *(int *)p;
    for (int i = 0; i < 4; i++) { usleep(60000); if (write(fd, "abcd", 4) != 4) perror("late"); }
    return NULL;
}

static void epolls(void) {
    int c, s, r; char b[8]; struct epoll_event e = {.events = EPOLLIN | EPOLLRDHUP, .data.u64 = 7}, o[4];
    int ep = epoll_create1(0);
    tcp_pair(&c, &s);
    epoll_ctl(ep, EPOLL_CTL_ADD, s, &e);
    shutdown(c, SHUT_WR);
    r = epoll_wait(ep, o, 4, 1000);
    CHECK("epoll reports EPOLLRDHUP", r == 1 && o[0].data.u64 == 7 && o[0].events == (EPOLLIN | EPOLLRDHUP), "r=%d ev=%#x", r, o[0].events);
    // Closing the last descriptor removes it from the epoll set and closes the connection.
    int old = s;
    close(s);
    struct pollfd p = {c, POLLIN, 0};
    r = poll(&p, 1, 1000);
    CHECK("close of a watched socket reaches the peer", r == 1 && read(c, b, 8) == 0, "r=%d", r);
    close(c);
    tcp_pair(&c, &s);
    if (c == old || s == old) {
        r = epoll_ctl(ep, EPOLL_CTL_ADD, old, &e);
        CHECK("a reused descriptor can be added again", r == 0, "errno=%d", errno);
        epoll_ctl(ep, EPOLL_CTL_DEL, old, NULL);
    }
    e.events = EPOLLIN | EPOLLONESHOT;
    epoll_ctl(ep, EPOLL_CTL_ADD, s, &e);
    if (write(c, "x", 1) != 1) perror("write");
    r = epoll_wait(ep, o, 4, 1000);
    int again = epoll_wait(ep, o, 4, 50);
    epoll_ctl(ep, EPOLL_CTL_MOD, s, &e);
    int rearmed = epoll_wait(ep, o, 4, 1000);
    CHECK("EPOLLONESHOT", r == 1 && again == 0 && rearmed == 1, "%d %d %d", r, again, rearmed);
    close(c); close(s); close(ep);
}

static void net(void) {
    int c, s, r, v; socklen_t l; char b[64]; long t;
    int u = socket(AF_INET, SOCK_STREAM, 0);
    struct sockaddr_in a; l = sizeof a; memset(&a, 0xff, sizeof a);
    r = getsockname(u, (void *)&a, &l);
    CHECK("getsockname before bind", r == 0 && a.sin_family == AF_INET && a.sin_port == 0, "r=%d errno=%d", r, errno);
    close(u);

    tcp_pair(&c, &s);
    CHECK("tcp echo", write(c, "hello", 5) == 5 && read(s, b, sizeof b) == 5 && !memcmp(b, "hello", 5), "errno=%d", errno);
    v = 1; setsockopt(c, IPPROTO_TCP, TCP_NODELAY, &v, sizeof v);
    v = -1; l = sizeof v; r = getsockopt(c, IPPROTO_TCP, TCP_NODELAY, &v, &l);
    CHECK("getsockopt TCP_NODELAY", r == 0 && v == 1 && l == 4, "v=%#x l=%d", v, (int)l);
    v = -1; l = sizeof v; getsockopt(c, SOL_SOCKET, SO_DOMAIN, &v, &l);
    CHECK("getsockopt SO_DOMAIN", v == AF_INET, "v=%d", v);

    struct timeval tv = {0, 300000};
    setsockopt(c, SOL_SOCKET, SO_RCVTIMEO, &tv, sizeof tv);
    t = ms(); r = read(c, b, 1); v = errno; t = ms() - t;
    CHECK("SO_RCVTIMEO", r == -1 && v == EAGAIN && t >= 250 && t < 1500, "r=%d errno=%d after %ld ms", r, v, t);
    tv.tv_usec = 0; setsockopt(c, SOL_SOCKET, SO_RCVTIMEO, &tv, sizeof tv);

    pthread_t th; pthread_create(&th, NULL, late_sender, &s);
    r = recv(c, b, 16, MSG_WAITALL);
    CHECK("MSG_WAITALL", r == 16, "r=%d", r);
    pthread_join(th, NULL);

    if (write(s, "x", 1) != 1) perror("write");
    struct sockaddr_storage from; struct iovec iov = {b, sizeof b};
    struct msghdr m = {.msg_name = &from, .msg_namelen = sizeof from, .msg_iov = &iov, .msg_iovlen = 1};
    r = recvmsg(c, &m, 0);
    CHECK("recvmsg on tcp has no address", r == 1 && m.msg_namelen == 0, "r=%d namelen=%d", r, (int)m.msg_namelen);

    shutdown(c, SHUT_WR); usleep(100000);
    short rev = polled(s, POLLIN | POLLOUT | POLLRDHUP, 1000);
    CHECK("peer half-close polls IN|RDHUP, not HUP", (rev & (POLLIN | POLLRDHUP)) == (POLLIN | POLLRDHUP) && !(rev & POLLHUP), "revents=%#x", rev);
    CHECK("half-closed peer still gets data", read(s, b, 1) == 0 && write(s, "bye", 3) == 3 && read(c, b, 8) == 3, "errno=%d", errno);
    shutdown(c, SHUT_RD);
    r = read(c, b, 1);
    CHECK("read after SHUT_RD is EOF", r == 0, "r=%d errno=%d", r, errno);
    close(c); close(s);

    int l1 = listener(), one = 1, l2 = socket(AF_INET, SOCK_STREAM, 0);
    a = loop(port_of(l1));
    setsockopt(l2, SOL_SOCKET, SO_REUSEADDR, &one, sizeof one);
    r = bind(l2, (void *)&a, sizeof a);
    CHECK("second listener on a port is refused", r == -1 && errno == EADDRINUSE, "r=%d errno=%d", r, errno);
    int dead = port_of(l1);
    close(l1); close(l2);

    a = loop(dead);
    c = socket(AF_INET, SOCK_STREAM | SOCK_NONBLOCK, 0);
    r = connect(c, (void *)&a, sizeof a);
    CHECK("non-blocking connect starts", r == -1 && errno == EINPROGRESS, "r=%d errno=%d", r, errno);
    rev = polled(c, POLLOUT, 6000);
    v = 0; l = sizeof v; getsockopt(c, SOL_SOCKET, SO_ERROR, &v, &l);
    CHECK("refused connect", (rev & (POLLOUT | POLLERR)) && v == ECONNREFUSED, "revents=%#x so_error=%d", rev, v);
    close(c);

    int d1 = socket(AF_INET, SOCK_DGRAM, 0), d2 = socket(AF_INET, SOCK_DGRAM, 0);
    a = loop(0); bind(d1, (void *)&a, sizeof a); a = loop(0); bind(d2, (void *)&a, sizeof a);
    int p2 = port_of(d2); a = loop(p2);
    if (sendto(d1, "datagram", 8, 0, (void *)&a, sizeof a) != 8) perror("sendto");
    struct sockaddr_in fa; l = sizeof fa;
    r = recvfrom(d2, b, 4, 0, (void *)&fa, &l);
    CHECK("udp truncates and names the sender", r == 4 && l == sizeof fa && ntohs(fa.sin_port) == port_of(d1), "r=%d l=%d", r, (int)l);
    close(d2);
    // Nobody listens on p2 any more.
    tv.tv_usec = 300000; setsockopt(d1, SOL_SOCKET, SO_RCVTIMEO, &tv, sizeof tv);
    sendto(d1, "x", 1, 0, (void *)&a, sizeof a);
    r = recv(d1, b, 4, 0); v = errno;
    CHECK("unconnected udp ignores port unreachable", r == -1 && v == EAGAIN, "r=%d errno=%d", r, v);
    connect(d1, (void *)&a, sizeof a);
    if (write(d1, "x", 1) < 0) perror("udp write");
    r = recv(d1, b, 4, 0); v = errno;
    CHECK("connected udp reports ECONNREFUSED", r == -1 && v == ECONNREFUSED, "r=%d errno=%d", r, v);
    close(d1);
}

#define F "/tmp/a2w-mmap-test"
static void put(const char *path, char ch, int n) {
    char *b = malloc(n); memset(b, ch, n);
    int fd = open(path, O_CREAT | O_TRUNC | O_RDWR, 0644);
    if (write(fd, b, n) != n) perror("put");
    close(fd); free(b);
}
static int at(const char *path, long off) {
    char c = 0; int fd = open(path, O_RDONLY);
    if (fd < 0) return -1;
    int r = pread(fd, &c, 1, off); close(fd);
    return r == 1 ? c : -2;
}
static char *map(const char *path, int len) {
    int fd = open(path, O_RDWR);
    char *p = mmap(NULL, len, PROT_READ | PROT_WRITE, MAP_SHARED, fd, 0);
    close(fd);
    if (p == MAP_FAILED) { perror("mmap"); exit(9); }
    return p;
}

static void shared_maps(void) {
    char *p;
    put(F, 'a', 8192); p = map(F, 8192);
    p[1] = 'M'; msync(p, 8192, MS_SYNC);
    CHECK("msync writes back", at(F, 1) == 'M', "got %d", at(F, 1));
    p[4097] = 'U'; munmap(p, 8192);
    CHECK("munmap writes back", at(F, 4097) == 'U', "got %d", at(F, 4097));

    put(F, 'a', 8192);
    pid_t k = fork();
    if (!k) { p = map(F, 8192); p[5] = 'E'; _exit(0); }
    waitpid(k, NULL, 0);
    CHECK("exit without munmap keeps the data", at(F, 5) == 'E', "got %d", at(F, 5));

    put(F, 'a', 8192);
    k = fork();
    if (!k) { p = map(F, 8192); p[5] = 'X'; execl("/bin/true", "true", (char *)0); execl("/system/bin/true", "true", (char *)0); _exit(1); }
    waitpid(k, NULL, 0);
    CHECK("execve keeps the data", at(F, 5) == 'X', "got %d", at(F, 5));

    put(F, 'a', 8192); p = map(F, 8192);
    k = fork();
    if (!k) { p[9] = 'C'; _exit(0); }
    waitpid(k, NULL, 0);
    CHECK("a forked child's writes reach the file", at(F, 9) == 'C', "got %d", at(F, 9));
    munmap(p, 8192);
    CHECK("the parent's unmap does not undo them", at(F, 9) == 'C', "got %d", at(F, 9));

    put(F, 'a', 8192); p = map(F, 4096);
    p[3] = 'R';
    char *q = mremap(p, 4096, 8192, MREMAP_MAYMOVE);
    q[4100] = 'S'; munmap(q, 8192);
    CHECK("mremap keeps the mapping shared", at(F, 3) == 'R' && at(F, 4100) == 'S', "got %d %d", at(F, 3), at(F, 4100));

    put(F, 'a', 4096); p = map(F, 4096);
    p[7] = 'N';
    rename(F, F ".new"); put(F, 'z', 4096);
    put(F ".b", 'b', 4096);
    if (rename(F ".b", F)) perror("rename over");
    munmap(p, 4096);
    CHECK("a renamed file gets its own data", at(F ".new", 7) == 'N' && at(F, 7) == 'b', "new %d, other %d", at(F ".new", 7), at(F, 7));

    put(F, 'a', 8192); p = map(F, 8192);
    p[1] = 'D';
    int fd = open(F, O_RDWR);
    if (pwrite(fd, "P", 1, 5000) != 1) perror("pwrite");
    close(fd); munmap(p, 8192);
    CHECK("unmap keeps other writes to the file", at(F, 1) == 'D' && at(F, 5000) == 'P', "got %d %d", at(F, 1), at(F, 5000));

    put(F, 'a', 4096);
    fd = open(F, O_RDWR); p = mmap(NULL, 4096, PROT_READ, MAP_SHARED, fd, 0); close(fd);
    mprotect(p, 4096, PROT_READ | PROT_WRITE); p[2] = 'W'; munmap(p, 4096);
    CHECK("mprotect to writable", at(F, 2) == 'W', "got %d", at(F, 2));
    put(F, 'a', 4096); p = map(F, 4096); put(F ".b", 'b', 4096);
    int e1 = rename(F ".b", F), e2 = unlink(F);
    CHECK("a mapped file can be replaced and removed", e1 == 0 && e2 == 0 && at(F, 0) == -1, "%d %d", e1, e2);
    munmap(p, 4096);
    unlink(F); unlink(F ".new");
}

int main(void) {
    setvbuf(stdout, NULL, _IONBF, 0);
   
    shared_maps();
    epolls();
    net();
    printf(fails ? "%d FAILED\n" : "ALL GUEST TESTS PASSED\n", fails);
    return fails != 0;
}
