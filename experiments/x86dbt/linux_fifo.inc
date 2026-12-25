// Named pipes (mkfifo). Included by linux_net.inc.
//
// The name is an empty file with the mode of a named pipe and Windows' attribute "system", which nothing else
// here has. The data is in the first process of the session, as that of pseudo terminals: every opening is a host
// socket of a kind of its own (HostSock::fifo), connected to itself, which holds a byte while there is something
// to read. In a process it is a NetSock of family FIFO_FAMILY + 1 (may read) + 2 (may write).

static const int FIFO_FAMILY = 900;
struct Fifo {
    std::mutex mu;
    std::deque<u8> data;
    int open[2] = {};                 // by how many it is open now: to read, to write
    u64 opened[2] = {};               // how often it has been
    std::vector<std::weak_ptr<HostSock>> ends;
    static const size_t ROOM = 1 << 16;

    // The writers it had are all gone.
    bool over(const HostSock& h) { return !open[1] && opened[1] != h.fifo_seen[1]; }
    void arm() {
        for (size_t i = 0; i < ends.size();) {
            auto h = ends[i].lock();
            if (!h) { ends.erase(ends.begin() + i); continue; }
            i++;
            char b = 0;
            if (!(h->family & 1) || (!data.empty() || over(*h)) == h->fifo_armed) continue;
            if (!h->fifo_armed) send(h->s, &b, 1, 0);
            else for (int k = 0; k < 1000 && recv(h->s, &b, 1, 0) < 0 && WSAGetLastError() == WSAEWOULDBLOCK; k++) Sleep(0);
            h->fifo_armed = !h->fifo_armed;
        }
    }
};
static std::map<Bytes, std::weak_ptr<Fifo>> g_fifos; // by the file; under g_net_mu

// key: which file. how: 1 to read, 2 to write.
static i64 fifo_open(int pid, const Bytes& key, int how) {
    SOCKET s = self_socket();
    if (s == INVALID_SOCKET) return -105;
    int id = add_sock(s, FIFO_FAMILY + how, false, pid);
    std::lock_guard<std::mutex> lk(g_net_mu);
    auto f = g_fifos[key].lock();
    if (!f) {
        for (auto it = g_fifos.begin(); it != g_fifos.end();) if (it->second.expired()) it = g_fifos.erase(it); else ++it;
        g_fifos[key] = f = std::make_shared<Fifo>();
    }
    auto& h = g_socks[id];
    std::lock_guard<std::mutex> own(f->mu);
    for (int k = 0; k < 2; k++) {
        h->fifo_seen[k] = f->opened[k] - (f->open[k] > 0);
        if (how & (1 << k)) { f->open[k]++; f->opened[k]++; }
    }
    h->fifo = f;
    f->ends.push_back(h);
    f->arm();
    return id;
}
// Under g_net_mu.
static void fifo_closed_locked(HostSock& h) {
    std::lock_guard<std::mutex> lk(h.fifo->mu);
    for (int k = 0; k < 2; k++) if (h.family & (1 << k)) h.fifo->open[k]--;
    if (!h.fifo->open[0] && !h.fifo->open[1]) h.fifo->data.clear();
    h.fifo->arm();
}
// Has the other side been there since this one was opened? Opening waits for that.
static i64 fifo_met(const HostSock& h) {
    std::lock_guard<std::mutex> lk(h.fifo->mu);
    int k = h.family & 1;
    return h.fifo->opened[k] != h.fifo_seen[k];
}
static int fifo_poll(const HostSock& h, int events) {
    Fifo& f = *h.fifo;
    int r = 0;
    std::lock_guard<std::mutex> lk(f.mu);
    if (h.family & 1) r |= (f.data.empty() ? 0 : POLLIN_) | (f.over(h) ? POLLHUP_ : 0);
    if (h.family & 2) r |= (f.data.size() + 4096 <= Fifo::ROOM ? POLLOUT_ : 0) | (f.open[0] ? 0 : POLLERR_);
    return r & (events | POLLERR_ | POLLHUP_);
}
static i64 fifo_write(const HostSock& h, const Bytes& d) {
    Fifo& f = *h.fifo;
    std::lock_guard<std::mutex> lk(f.mu);
    if (!(h.family & 2)) return -9;
    if (!f.open[0]) return -32;
    size_t k = std::min(d.size(), Fifo::ROOM - f.data.size());
    if (!d.empty() && (!k || (d.size() <= 4096 && k < d.size()))) return -11; // a small one is never torn apart
    f.data.insert(f.data.end(), d.begin(), d.begin() + k);
    f.arm();
    return (i64)k;
}
static i64 fifo_read(const HostSock& h, size_t len, Bytes* d) {
    Fifo& f = *h.fifo;
    std::lock_guard<std::mutex> lk(f.mu);
    d->clear();
    if (!(h.family & 1)) return -9;
    if (f.data.empty()) return f.open[1] || !len ? (len ? -11 : 0) : 0;
    size_t k = std::min(len, f.data.size());
    d->assign(f.data.begin(), f.data.begin() + k);
    f.data.erase(f.data.begin(), f.data.begin() + k);
    f.arm();
    return (i64)k;
}
