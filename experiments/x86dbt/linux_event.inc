// eventfds that more than one process has. Included by linux_net.inc.
//
// An eventfd lives in the process that made it (EventFd), which is quick. When it is given to another process
// (SCM_RIGHTS or binder), it moves to the first process of the session: a host socket of a kind of its own,
// connected to itself, which holds a byte while the count is not 0. From then on every descriptor of it is a
// NetSock of family EVENT_FAMILY. Chromium wakes the other side of its channels in this way.

static const int EVENT_FAMILY = 890;
struct HostEvent {
    std::mutex mu;
    u64 count = 0;
    bool semaphore = false, armed = false;
    void arm(SOCKET s) {
        char b = 0;
        if ((count != 0) == armed) return;
        if (!armed) send(s, &b, 1, 0);
        else for (int k = 0; k < 1000 && recv(s, &b, 1, 0) < 0 && WSAGetLastError() == WSAEWOULDBLOCK; k++) Sleep(0);
        armed = !armed;
    }
};
static i64 event_new(int pid, u64 count, bool semaphore) {
    SOCKET s = self_socket();
    if (s == INVALID_SOCKET) return -105;
    int id = add_sock(s, EVENT_FAMILY, false, pid);
    std::lock_guard<std::mutex> lk(g_net_mu);
    auto& h = g_socks[id];
    h->event = std::make_shared<HostEvent>();
    h->event->count = count;
    h->event->semaphore = semaphore;
    h->event->arm(h->s);
    return id;
}
static int event_poll(const HostSock& h, int events) {
    std::lock_guard<std::mutex> lk(h.event->mu);
    return ((h.event->count ? POLLIN_ : 0) | (h.event->count < ~1ull ? POLLOUT_ : 0)) & events;
}
static i64 event_write(const HostSock& h, const Bytes& d) {
    HostEvent& e = *h.event;
    if (d.size() < 8) return -22;
    u64 n = *(const u64*)d.data();
    if (n == ~0ull) return -22;
    std::lock_guard<std::mutex> lk(e.mu);
    if (n > ~1ull - e.count) return -11;
    e.count += n;
    e.arm(h.s);
    return 8;
}
static i64 event_read(const HostSock& h, size_t len, Bytes* d) {
    HostEvent& e = *h.event;
    d->clear();
    if (len < 8) return -22;
    std::lock_guard<std::mutex> lk(e.mu);
    if (!e.count) return -11;
    u64 n = e.semaphore ? 1 : e.count;
    e.count -= n;
    e.arm(h.s);
    d->assign((u8*)&n, (u8*)&n + 8);
    return 8;
}
