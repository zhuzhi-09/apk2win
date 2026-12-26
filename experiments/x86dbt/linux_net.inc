// Sockets, epoll and eventfd. Included by linux_proc.inc.
//
// Winsock does not work in a cloned process: its handles are valid there, the library's own
// state is not. So the first process of the session, which was started normally, owns every
// host socket. It runs net_exec() directly; the others send it their requests through a named
// pipe. A guest process holds one reference per socket, however many descriptors it has.
// Everything on the host side is non-blocking, except for waiting (N_POLL), which an event of the
// guest's thread ends: for signals, and for news from the other things it waits for.

enum NetOp : u32 {
    N_HELLO, N_SOCKET, N_PAIR, N_CLOSE, N_SHARE, N_BIND, N_CONNECT, N_LISTEN, N_ACCEPT, N_NAME, N_PEER,
    N_SHUTDOWN, N_SETOPT, N_GETOPT, N_SEND, N_RECV, N_POLL, N_AVAIL, N_PASS, N_BOUND, N_PUT_RIGHTS, N_GET_RIGHTS, N_PTY, N_LOG, N_FIFO, N_EVENT,
};
struct NetReq { u32 op; i32 id; i64 a, b, c; u32 addr_len, data_len; };
struct NetRep { i64 ret, extra; u32 addr_len, data_len; };
struct NetPoll { i32 id; i16 events, revents; };
typedef std::vector<u8> Bytes;

static const size_t NET_MAX_IO = 1 << 20;
// Linux poll bits (the Windows headers define other values under the usual names).
enum { POLLIN_ = 1, POLLOUT_ = 4, POLLERR_ = 8, POLLHUP_ = 0x10, POLLRDHUP_ = 0x2000 };

// ---- Host side (first process only) ----
struct PeerCred { i32 pid = 1, uid = 0, gid = 0; }; // struct ucred
// Descriptors sent with SCM_RIGHTS, packed as for binder; see linux_binder.inc.
static void close_rights_later(Bytes&& fds, u32 count);
static void own_rights(const Bytes& fds, u32 count, int pid);
static u32 pack_rights(const i32* fd, u32 n, Bytes* out);
static std::vector<i32> unpack_rights(const Bytes& fds, u32 n, bool cloexec);
struct Rights { u64 at; u32 count; Bytes fds; };
// What Windows' byte streams lack, for one direction of a local connection.
struct Channel {
    std::mutex send_mu, recv_mu, mu; // the last one guards what follows
    bool packet = false;             // SOCK_SEQPACKET (or SOCK_DGRAM): every message is read on its own
    std::deque<u32> sizes;           // of the messages under way
    u64 sent = 0, got = 0;           // bytes
    std::deque<Rights> rights;       // each arrives with byte `at`
    std::atomic<bool> gone{false};   // one end is closed
    ~Channel() { for (auto& r : rights) close_rights_later(std::move(r.fds), r.count); }
};
struct Caller { PeerCred cred; std::shared_ptr<Channel> in, out; }; // as the accepting side sees them
struct HostSock {
    SOCKET s = INVALID_SOCKET;
    int family = 2;
    bool dgram = false, listening = false, rd_shut = false, wr_shut = false, reuse = false;
    int refs = 0;
    PeerCred self, peer;           // AF_UNIX, for SO_PEERCRED
    std::deque<Caller> waiting;    // the connections not accepted yet
    bool packet = false;
    std::shared_ptr<Channel> in, out; // AF_UNIX, once connected
    std::atomic<SOCKET> base{INVALID_SOCKET}; // for wait_sockets
    bool log = false;                         // logd's: each message begins with its sender's struct ucred
    std::shared_ptr<struct Pty> pty;          // see linux_pty.inc
    std::shared_ptr<struct Fifo> fifo;        // see linux_fifo.inc
    u64 fifo_seen[2] = {};
    std::shared_ptr<struct HostEvent> event;  // see linux_event.inc
    bool fifo_armed = false;
    int box_at = 0;                           // see linux_box.inc: bound to 1 the loopback address, 2 that of the card, 3 any
    u16 box_port = 0;                         // as Android knows it, in network order
    bool box_later = false, box_reuse = false;
    SOCKET box_via = INVALID_SOCKET;
};
static std::mutex g_net_mu;                             // guards the maps, not the calls
static std::map<int, std::shared_ptr<HostSock>> g_socks;
static std::map<int, std::multiset<int>> g_sock_owners; // guest pid -> ids it holds
static std::map<Bytes, std::weak_ptr<HostSock>> g_unix_names; // host address -> bound socket
static std::map<int, int> g_net_conns;                  // guest pid -> open connections
static int g_next_sock = 1;
static std::weak_ptr<HostSock> g_log_sock; // of logd, while it runs; see write_log
// Windows has no local datagram sockets. Such a socket is one for UDP that only listens to this machine, with a name in g_unix_names.
static std::map<u16, std::weak_ptr<HostSock>> g_local_ports;

static i64 wsa_errno(int e = WSAGetLastError()) {
    switch (e) {
    case 0: return 0;
    case WSAEINTR: return -4;
    case WSAEBADF: case WSAENOTSOCK: return -88;
    case WSAEACCES: return -13;
    case WSAEFAULT: return -14;
    case WSAEINVAL: return -22;
    case WSAEMFILE: return -24;
    case WSAEWOULDBLOCK: return -11;
    case WSAEINPROGRESS: return -115;
    case WSAEALREADY: return -114;
    case WSAEDESTADDRREQ: return -89;
    case WSAEMSGSIZE: return -90;
    case WSAEPROTOTYPE: return -91;
    case WSAENOPROTOOPT: return -92;
    case WSAEPROTONOSUPPORT: return -93;
    case WSAESOCKTNOSUPPORT: return -94;
    case WSAEOPNOTSUPP: return -95;
    case WSAEAFNOSUPPORT: return -97;
    case WSAEADDRINUSE: return -98;
    case WSAEADDRNOTAVAIL: return -99;
    case WSAENETDOWN: return -100;
    case WSAENETUNREACH: return -101;
    case WSAENETRESET: return -102;
    case WSAECONNABORTED: return -103;
    case WSAECONNRESET: return -104;
    case WSAENOBUFS: return -105;
    case WSAEISCONN: return -106;
    case WSAENOTCONN: return -107;
    case WSAESHUTDOWN: return -32;
    case WSAETIMEDOUT: return -110;
    case WSAECONNREFUSED: return -111;
    case WSAEHOSTDOWN: return -112;
    case WSAEHOSTUNREACH: return -113;
    default: return -5;
    }
}

// Host sockets must not be inherited: a clone of this process would keep them open, and the
// peer would never see the close. Forks hold g_net_mu.
static SOCKET new_socket(int af, int type, int proto) {
    return WSASocketW(af, type, proto, nullptr, 0, WSA_FLAG_OVERLAPPED | WSA_FLAG_NO_HANDLE_INHERIT);
}
static SOCKET accept_socket(SOCKET l, sockaddr* from, int* len) {
    std::lock_guard<std::mutex> lk(g_net_mu);
    SOCKET s = accept(l, from, len);
    if (s != INVALID_SOCKET) SetHandleInformation((HANDLE)s, HANDLE_FLAG_INHERIT, 0);
    return s;
}

static int add_sock(SOCKET s, int family, bool dgram, int pid) {
    u_long one = 1;
    ioctlsocket(s, FIONBIO, &one);
    auto h = std::make_shared<HostSock>();
    h->s = s; h->family = family; h->dgram = dgram; h->refs = 1;
    std::lock_guard<std::mutex> lk(g_net_mu);
    int id = g_next_sock++;
    g_socks[id] = h;
    g_sock_owners[pid].insert(id);
    return id;
}

static void pty_closed_locked(HostSock& h, int refs);
static void fifo_closed_locked(HostSock& h);
static void drop_ref_locked(int id) {
    auto it = g_socks.find(id);
    if (it == g_socks.end()) return;
    std::shared_ptr<HostSock> h = it->second;
    int left = --h->refs;
    if (h->pty) pty_closed_locked(*h, left);
    if (left > 0) return;
    if (h->fifo) fifo_closed_locked(*h);
    for (auto& c : {it->second->in, it->second->out}) if (c) c->gone = true;
    closesocket(it->second->s);
    if (it->second->box_via != INVALID_SOCKET) closesocket(it->second->box_via);
    g_socks.erase(it);
}

static void release_owner(int pid) {
    std::lock_guard<std::mutex> lk(g_net_mu);
    auto it = g_sock_owners.find(pid);
    if (it == g_sock_owners.end()) return;
    for (int id : it->second) drop_ref_locked(id);
    g_sock_owners.erase(it);
}

// When the session ends, so that peers see an orderly close.
static void close_host_sockets() {
    if (!g_net_mu.try_lock()) return;
    for (auto& kv : g_socks) closesocket(kv.second->s);
    g_net_mu.unlock();
}

// Guest socket address <-> host. AF_INET6 has another number and AF_UNIX paths are host paths.
static bool host_addr(const Bytes& g, Bytes* h) {
    *h = g;
    if (g.size() < 2) return false;
    u16 fam = *(const u16*)g.data();
    if (fam == 2) { if (g.size() < 16) return false; h->resize(16); }
    else if (fam == 10) { h->resize(28); *(u16*)h->data() = AF_INET6; }
    else if (fam == 1) {
        std::string p((const char*)g.data() + 2, g.size() - 2);
        p = guest_to_host(p.substr(0, p.find('\0')));
        if (p.size() > 107) return false;
        h->assign(110, 0);
        *(u16*)h->data() = 1;
        memcpy(h->data() + 2, p.data(), p.size());
    }
    return true;
}

static Bytes guest_addr(const u8* h, int len) {
    Bytes g(h, h + std::max(len, 0));
    if (len >= 2 && *(u16*)h == AF_INET6) *(u16*)g.data() = 10;
    if (len >= 2 && *(u16*)h == 1) g.resize(2);
    return g;
}

#include "linux_pty.inc"
#include "linux_fifo.inc"
#include "linux_event.inc"
#include "linux_box.inc"
static int host_poll(const HostSock& h, int events) {
    if (h.pty) return pty_poll(h, events);
    if (h.fifo) return fifo_poll(h, events);
    if (h.event) return event_poll(h, events);
    int r = h.rd_shut ? (POLLIN_ | POLLRDHUP_) : 0;
    WSAPOLLFD p{h.s, POLLRDNORM | POLLWRNORM, 0};
    if (WSAPoll(&p, 1, 0) > 0) {
        if (p.revents & (POLLRDNORM | POLLRDBAND)) r |= POLLIN_;
        if (p.revents & POLLWRNORM) r |= POLLOUT_;
        if (p.revents & POLLERR) r |= POLLERR_ | POLLIN_ | POLLOUT_;
        if (p.revents & POLLHUP) {
            // The peer finished sending. Linux says HUP only when both directions are closed.
            r |= POLLIN_ | POLLRDHUP_;
            if ((p.revents & POLLERR) || h.wr_shut) r |= POLLHUP_;
        }
    }
    if (h.in && h.in->gone) r |= POLLIN_ | POLLRDHUP_ | POLLHUP_; // a local peer that is gone neither sends nor receives
    return r & (events | POLLERR_ | POLLHUP_);
}

// Waits until one of the sockets may be ready, `stop` is set or the time is over. This is what
// WSAPoll does inside (a request to the driver \Device\Afd), but that knows no other events.
static void wait_sockets(const std::vector<std::shared_ptr<HostSock>>& hs, const NetPoll* p, HANDLE stop, i64 us) {
    struct Item { HANDLE h; ULONG events; LONG status; };
    struct Request { LARGE_INTEGER timeout; ULONG n, exclusive; Item items[1]; };
    struct UStr { USHORT len, max; const wchar_t* p; };
    struct ObjAttr { ULONG len; HANDLE root; UStr* name; ULONG flags; void *sd, *qos; };
    typedef LONG(NTAPI* CreateFn)(HANDLE*, ACCESS_MASK, ObjAttr*, void*, LARGE_INTEGER*, ULONG, ULONG, ULONG, ULONG, void*, ULONG);
    typedef LONG(NTAPI* IoctlFn)(HANDLE, HANDLE, void*, void*, void*, ULONG, void*, ULONG, void*, ULONG);
    static HMODULE nt = GetModuleHandleA("ntdll.dll");
    static auto create = (CreateFn)GetProcAddress(nt, "NtCreateFile");
    static auto ioctl = (IoctlFn)GetProcAddress(nt, "NtDeviceIoControlFile");
    static thread_local struct Afd {
        HANDLE dev = nullptr, ev = nullptr;
        ~Afd() { if (dev) CloseHandle(dev); if (ev) CloseHandle(ev); }
    } afd;
    if (!afd.dev) {
        static const wchar_t path[] = L"\\Device\\Afd\\x86dbt";
        UStr name{sizeof path - 2, sizeof path, path};
        ObjAttr oa{sizeof oa, nullptr, &name, 0, nullptr, nullptr};
        void* io[2] = {};
        if (create(&afd.dev, SYNCHRONIZE, &oa, io, nullptr, 0, FILE_SHARE_READ | FILE_SHARE_WRITE, 1 /* open */, 0, nullptr, 0) < 0) afd.dev = nullptr;
        afd.ev = CreateEventA(nullptr, TRUE, FALSE, nullptr);
    }
    Bytes room(sizeof(Request) + hs.size() * sizeof(Item));
    auto* q = (Request*)room.data();
    q->timeout.QuadPart = INT64_MAX;
    for (size_t i = 0; i < hs.size(); i++) if (hs[i]) {
        SOCKET b = hs[i]->base;
        if (b == INVALID_SOCKET) {
            DWORD got;
            if (WSAIoctl(hs[i]->s, 0x48000022 /* SIO_BASE_HANDLE */, nullptr, 0, &b, sizeof b, &got, nullptr, nullptr)) b = hs[i]->s;
            hs[i]->base = b;
        }
        // receive, disconnect, accept; send; abort, closed here, connection failed
        bool pty = hs[i]->pty || hs[i]->fifo || hs[i]->event;
        if (pty && (p[i].events & POLLOUT_)) us = us < 0 || us > 2000 ? 2000 : us; // full: nothing tells when it is not any more
        ULONG ev = ((p[i].events & (POLLIN_ | POLLRDHUP_)) ? 0x01 | 0x08 | 0x80 : 0) | (!pty && (p[i].events & POLLOUT_) ? 0x04 : 0) | 0x10 | 0x20 | 0x100;
        q->items[q->n++] = {(HANDLE)b, ev, 0};
    }
    HANDLE w[3];
    DWORD n = 0;
    struct { union { LONG status; void* p; }; ULONG_PTR info; } io{};
    bool asked = false;
    if (afd.dev && q->n) {
        ResetEvent(afd.ev);
        io.status = 0x103; // pending
        ULONG len = (ULONG)(offsetof(Request, items) + q->n * sizeof(Item));
        LONG st = ioctl(afd.dev, afd.ev, nullptr, nullptr, &io, 0x12024 /* IOCTL_AFD_POLL */, q, len, q, len);
        if (st != 0x103) { if (st >= 0) return; } else { asked = true; w[n++] = afd.ev; }
    }
    if (stop) w[n++] = stop;
    if (!asked) us = us < 0 || us > 5000 ? 5000 : us; // a look now and then has to do
    if (n) wait_us(w, n, us); else Sleep((DWORD)((us + 999) / 1000));
    if (asked && WaitForSingleObject(afd.ev, 0) != WAIT_OBJECT_0) {
        CancelIoEx(afd.dev, (OVERLAPPED*)&io);
        WaitForSingleObject(afd.ev, INFINITE); // it uses our memory until then
    }
}

// Linux (level, option) -> Windows; false: accepted and ignored.
static bool map_opt(i64 level, i64 opt, int* l, int* o) {
    static const int t[][4] = {
        {1, 2, SOL_SOCKET, SO_REUSEADDR}, {1, 3, SOL_SOCKET, SO_TYPE}, {1, 4, SOL_SOCKET, SO_ERROR},
        {1, 6, SOL_SOCKET, SO_BROADCAST}, {1, 7, SOL_SOCKET, SO_SNDBUF}, {1, 8, SOL_SOCKET, SO_RCVBUF},
        {1, 9, SOL_SOCKET, SO_KEEPALIVE}, {1, 13, SOL_SOCKET, SO_LINGER}, {6, 1, IPPROTO_TCP, TCP_NODELAY},
        {6, 4, IPPROTO_TCP, TCP_KEEPIDLE}, {6, 5, IPPROTO_TCP, TCP_KEEPINTVL}, {6, 6, IPPROTO_TCP, TCP_KEEPCNT},
        {0, 2, IPPROTO_IP, IP_TTL}, {0, 1, IPPROTO_IP, IP_TOS}, {41, 26, IPPROTO_IPV6, IPV6_V6ONLY},
        {41, 16, IPPROTO_IPV6, IPV6_UNICAST_HOPS},
    };
    for (auto& r : t) if (r[0] == level && r[1] == opt) { *l = r[2]; *o = r[3]; return true; }
    return false;
}

static i64 host_pair(int pid, bool packet, i64* second) {
    // A connected loopback pair; the accepted peer must be our own connection.
    sockaddr_in a{};
    a.sin_family = AF_INET;
    a.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    int n = sizeof a;
    SOCKET l = new_socket(AF_INET, SOCK_STREAM, 0), c = new_socket(AF_INET, SOCK_STREAM, 0), s = INVALID_SOCKET;
    if (!bind(l, (sockaddr*)&a, sizeof a) && !listen(l, 1) && !getsockname(l, (sockaddr*)&a, &n) && !connect(c, (sockaddr*)&a, sizeof a)) {
        sockaddr_in me{}, peer{};
        n = sizeof me;
        getsockname(c, (sockaddr*)&me, &n);
        n = sizeof peer;
        s = accept_socket(l, (sockaddr*)&peer, &n);
        if (s != INVALID_SOCKET && peer.sin_port != me.sin_port) { closesocket(s); s = INVALID_SOCKET; }
    }
    closesocket(l);
    if (s == INVALID_SOCKET) { closesocket(c); return -105; }
    BOOL one = TRUE;
    setsockopt(c, IPPROTO_TCP, TCP_NODELAY, (char*)&one, sizeof one);
    setsockopt(s, IPPROTO_TCP, TCP_NODELAY, (char*)&one, sizeof one);
    *second = add_sock(s, 1, false, pid);
    i64 first = add_sock(c, 1, false, pid);
    std::lock_guard<std::mutex> lk(g_net_mu);
    HostSock &x = *g_socks[(int)first], &y = *g_socks[(int)*second];
    x.peer.pid = y.peer.pid = pid;
    x.in = y.out = std::make_shared<Channel>();
    x.out = y.in = std::make_shared<Channel>();
    x.packet = y.packet = x.in->packet = x.out->packet = packet;
    return first;
}

// Carries out one request for guest process `pid`.
static NetRep net_exec(int pid, const NetReq& q, const Bytes& addr, const Bytes& data, Bytes* raddr, Bytes* rdata) {
    NetRep r{};
    static std::once_flag once;
    std::call_once(once, [] { WSADATA d; WSAStartup(MAKEWORD(2, 2), &d); });
    auto fail = [&](i64 e) { r.ret = e; return r; };
    std::shared_ptr<HostSock> h;
    if (q.op == N_CLOSE) {
        std::lock_guard<std::mutex> lk(g_net_mu);
        auto& own = g_sock_owners[pid];
        auto it = own.find(q.id);
        if (it != own.end()) { own.erase(it); drop_ref_locked(q.id); }
        return r;
    }
    if (q.op == N_SHARE) { // process a is about to be cloned from pid and will hold these too
        std::lock_guard<std::mutex> lk(g_net_mu);
        for (size_t i = 0; i + 4 <= data.size(); i += 4) {
            int id = *(const i32*)(data.data() + i);
            auto it = g_socks.find(id);
            if (it != g_socks.end()) { it->second->refs++; g_sock_owners[(int)q.a].insert(id); }
        }
        return r;
    }
    if (q.op == N_PASS) { // on its way to another process, see linux_binder.inc
        std::lock_guard<std::mutex> lk(g_net_mu);
        if (auto it = g_socks.find(q.id); it != g_socks.end()) { it->second->refs++; g_sock_owners[-1].insert(q.id); }
        return r;
    }
    if (q.op == N_SOCKET) {
        int fam = (int)q.a, type = (int)q.b;
        int af = fam == 2 ? AF_INET : fam == 10 ? AF_INET6 : fam == 1 ? AF_UNIX : -1;
        if (af < 0) return fail(-97);
        bool packet = fam == 1 && type == 5;
        if (packet) type = 1;
        if (type != 1 && type != 2) return fail(-94);
        bool local = fam == 1 && type == 2;
        SOCKET s = new_socket(local ? AF_INET : af, type, (int)q.c);
        if (s == INVALID_SOCKET) return fail(wsa_errno());
        if (u32 ip = type == 2 && !local ? multicast_ip() : 0) setsockopt(s, IPPROTO_IP, IP_MULTICAST_IF, (char*)&ip, 4); // else it might be a tunnel
        sockaddr_in port{};
        if (local) {
            port.sin_family = AF_INET;
            port.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
            int n = sizeof port;
            if (bind(s, (sockaddr*)&port, n) || getsockname(s, (sockaddr*)&port, &n)) { i64 e = wsa_errno(); closesocket(s); return fail(e); }
        }
        DWORD zero = 0;
        if (af == AF_INET6) setsockopt(s, IPPROTO_IPV6, IPV6_V6ONLY, (char*)&zero, sizeof zero); // dual-stack, as on Linux
        int id = add_sock(s, fam, type == 2, pid);
        std::lock_guard<std::mutex> lk(g_net_mu);
        g_socks[id]->packet = packet;
        if (local) g_local_ports[port.sin_port] = g_socks[id];
        return fail(id);
    }
    if (q.op == N_BOUND) { // is a socket bound to this path?
        Bytes ha;
        std::lock_guard<std::mutex> lk(g_net_mu);
        auto it = host_addr(addr, &ha) ? g_unix_names.find(ha) : g_unix_names.end();
        return fail(it != g_unix_names.end() && it->second.lock() != nullptr);
    }
    if (q.op == N_LOG) {
        static const char resized[] = "Display with ID 0 updated";
        if (g_sh->boot_picture == 1 && std::search(data.begin(), data.end(), resized, resized + sizeof resized - 1) != data.end()) g_sh->boot_picture = 2;
        {
            std::lock_guard<std::mutex> lk(g_net_mu);
            h = g_log_sock.lock();
        }
        sockaddr_in to{};
        int n = sizeof to;
        if (!h || getsockname(h->s, (sockaddr*)&to, &n)) { h.reset(); g_sh->logd_up = 0; return r; }
        PeerCred from{pid, (i32)q.a, (i32)q.b};
        Bytes m((u8*)&from, (u8*)&from + sizeof from);
        m.insert(m.end(), data.begin(), data.end());
        sendto(h->s, (char*)m.data(), (int)m.size(), 0, (sockaddr*)&to, n);
        return r;
    }
    if (q.op == N_PTY && !q.id) { r.ret = q.a < 0 ? pty_new(pid, &r.extra) : pty_open_slave(pid, (int)q.a); return r; }
    if (q.op == N_FIFO && !q.id) { r.ret = fifo_open(pid, addr, (int)q.a); return r; }
    if (q.op == N_EVENT) { r.ret = event_new(pid, (u64)q.a, q.b != 0); return r; }
    if (q.op == N_PAIR) { r.ret = host_pair(pid, q.a != 0, &r.extra); return r; }
    if (q.op == N_POLL) {
        *rdata = data;
        auto* p = (NetPoll*)rdata->data();
        size_t n = rdata->size() / sizeof(NetPoll);
        std::vector<std::shared_ptr<HostSock>> hs(n);
        {
            std::lock_guard<std::mutex> lk(g_net_mu);
            for (size_t i = 0; i < n; i++) { auto it = g_socks.find(p[i].id); if (it != g_socks.end()) hs[i] = it->second; }
        }
        for (int round = 0; round < 2; round++) {
            for (size_t i = 0; i < n; i++) {
                p[i].revents = (i16)(hs[i] ? host_poll(*hs[i], p[i].events) : 0x20);
                r.ret += p[i].revents != 0;
            }
            if (r.ret || round || q.a <= 0) break;
            wait_sockets(hs, p, (HANDLE)q.b, q.a);
        }
        return r;
    }
    {
        std::lock_guard<std::mutex> lk(g_net_mu);
        auto it = g_socks.find(q.id);
        if (it == g_socks.end()) return fail(-9);
        h = it->second;
    }
    if (h->pty) switch (q.op) {
        case N_SEND: return fail(pty_write(*h, data));
        case N_RECV: { i64 got = pty_read(*h, (size_t)std::min<i64>(q.b, NET_MAX_IO), rdata, &r.extra); return fail(got); }
        case N_PTY: return fail(pty_ioctl(*h, (u32)q.a, q.b, data, rdata));
        default: return fail(-88);
    }
    if (h->event) switch (q.op) {
        case N_SEND: return fail(event_write(*h, data));
        case N_RECV: { i64 got = event_read(*h, (size_t)std::min<i64>(q.b, NET_MAX_IO), rdata); return fail(got); }
        default: return fail(-88);
    }
    if (h->fifo) switch (q.op) {
        case N_SEND: return fail(fifo_write(*h, data));
        case N_RECV: { i64 got = fifo_read(*h, (size_t)std::min<i64>(q.b, NET_MAX_IO), rdata); return fail(got); }
        case N_AVAIL: { std::lock_guard<std::mutex> lk(h->fifo->mu); return fail((i64)h->fifo->data.size()); }
        case N_FIFO: return fail(fifo_met(*h));
        default: return fail(-88);
    }
    SOCKET s = h->s;
    // Windows reports "port unreachable" on UDP as a reset; Linux only on connected sockets,
    // as a refused connection. False: ignore it and call again.
    auto real_error = [&](i64* e) {
        int w = WSAGetLastError();
        if (h->dgram && w == WSAECONNRESET) {
            sockaddr_storage ss;
            int n = sizeof ss;
            if (getpeername(s, (sockaddr*)&ss, &n)) return false;
            w = WSAECONNREFUSED;
        }
        *e = wsa_errno(w);
        return true;
    };
    Bytes ha;
    bool local = h->family == 1 && h->dgram, box = g_box.mode && (h->family == 2 || h->family == 10);
    auto port_of = [&](sockaddr_in* a) { // of the socket with the name `ha`
        std::lock_guard<std::mutex> lk(g_net_mu);
        auto it = g_unix_names.find(ha);
        std::shared_ptr<HostSock> to = it == g_unix_names.end() ? nullptr : it->second.lock();
        int n = sizeof *a;
        return to && to->dgram && !getsockname(to->s, (sockaddr*)a, &n);
    };
    switch (q.op) {
    case N_BIND: case N_CONNECT: {
        if (addr.size() >= 2 && *(const u16*)addr.data() == 0 && q.op == N_CONNECT) return r; // AF_UNSPEC
        if (!host_addr(addr, &ha)) return fail(-22);
        if (local) {
            if (q.op == N_BIND) {
                std::lock_guard<std::mutex> lk(g_net_mu);
                g_unix_names[ha] = h;
                std::string name((char*)ha.data() + 2);
                if (name.size() > 5 && !name.compare(name.size() - 5, 5, "logdw")) { h->log = true; g_log_sock = h; g_sh->logd_up = 1; }
                return r;
            }
            sockaddr_in to{};
            if (!port_of(&to)) return fail(-111);
            return connect(s, (sockaddr*)&to, sizeof to) ? fail(wsa_errno()) : r;
        }
        // Connections are accepted in the order they were made.
        std::unique_lock<std::mutex> lk(g_net_mu, std::defer_lock);
        std::shared_ptr<HostSock> server;
        if (h->family == 1) {
            lk.lock();
            h->self = {pid, (i32)q.a, (i32)q.b};
            if (q.op == N_CONNECT) if (auto it = g_unix_names.find(ha); it != g_unix_names.end()) server = it->second.lock();
            if (server) {
                h->in = std::make_shared<Channel>();
                h->out = std::make_shared<Channel>();
                h->in->packet = h->out->packet = h->packet;
                server->waiting.push_back({h->self, h->out, h->in});
            }
        }
        if (box && q.op == N_CONNECT && !box_to(*h, ha)) return fail(-111);
        int e = box && q.op == N_BIND ? (box_bind(*h, ha) ? 0 : -1) : q.op == N_BIND ? bind(s, (sockaddr*)ha.data(), (int)ha.size()) : connect(s, (sockaddr*)ha.data(), (int)ha.size());
        if (e && server && WSAGetLastError() != WSAEWOULDBLOCK) { int w = WSAGetLastError(); server->waiting.pop_back(); WSASetLastError(w); }
        else if (server) h->peer = server->self;
        else if (!e && h->family == 1 && q.op == N_BIND) g_unix_names[ha] = h;
        if (e) { i64 x = wsa_errno(); return fail(q.op == N_CONNECT && x == -11 ? -115 : x); }
        return r;
    }
    case N_LISTEN:
        if (box) box_listen(*h);
        if (listen(s, (int)q.a)) return fail(wsa_errno());
        h->listening = true;
        return r;
    case N_ACCEPT: {
        if (h->rd_shut) return fail(-22);
        sockaddr_storage ss{};
        int n = sizeof ss;
        SOCKET c = accept_socket(s, (sockaddr*)&ss, &n);
        if (c == INVALID_SOCKET) return fail(wsa_errno());
        Bytes from((u8*)&ss, (u8*)&ss + std::max(n, 0));
        if (box) box_from(*h, true, from);
        *raddr = guest_addr(from.data(), (int)from.size());
        int id = add_sock(c, h->family, false, pid);
        std::lock_guard<std::mutex> lk(g_net_mu);
        if (!h->waiting.empty()) {
            HostSock& n = *g_socks[id];
            Caller& w = h->waiting.front();
            n.peer = w.cred; n.in = w.in; n.out = w.out; n.packet = h->packet;
            h->waiting.pop_front();
        }
        return fail(id);
    }
    case N_NAME: case N_PEER: {
        sockaddr_storage ss{};
        int n = sizeof ss;
        if (q.op == N_NAME ? getsockname(s, (sockaddr*)&ss, &n) : getpeername(s, (sockaddr*)&ss, &n)) {
            if (q.op == N_PEER || WSAGetLastError() != WSAEINVAL) return fail(wsa_errno());
            raddr->assign(h->family == 10 ? 28 : h->family == 1 ? 2 : 16, 0); // not bound yet: the wildcard address
            *(u16*)raddr->data() = (u16)h->family;
            return r;
        }
        Bytes name((u8*)&ss, (u8*)&ss + n);
        if (box) box_from(*h, q.op == N_PEER, name);
        *raddr = h->family == 1 ? Bytes{1, 0} : guest_addr(name.data(), n);
        return r;
    }
    case N_SHUTDOWN:
        if (q.a < 0 || q.a > 2) return fail(-22);
        if (shutdown(s, (int)q.a) && !h->listening) return fail(wsa_errno());
        if (q.a != 1) h->rd_shut = true;
        if (q.a != 0) h->wr_shut = true;
        return r;
    case N_SETOPT: {
        int l, o;
        if (q.a == 1 && q.b == 2 && !h->dgram) {
            // Rebinding a port in TIME_WAIT works on Windows anyway; its SO_REUSEADDR would
            // let two programs listen on one port.
            h->reuse = data.size() >= 4 && *(const u32*)data.data();
            return r;
        }
        if (q.a == 0 && ((q.b >= 32 && q.b <= 36) || q.b == 42 || q.b == 45) && h->dgram) { // multicast, by which apps find each other in the local network
            const u32* v = (const u32*)data.data();
            size_t n = data.size();
            u32 group[3];
            int op = (int)q.b;
            if (op >= 42) { // MCAST_JOIN_GROUP, MCAST_LEAVE_GROUP: struct group_req, the interface and then a socket address
                if (n < 16 || *(const u16*)(data.data() + 8) != 2) return fail(-22);
                group[0] = v[3]; group[1] = 0; group[2] = v[0];
                v = group; n = 12;
                op = op == 42 ? 35 : 36;
            }
            if (op == 33 || op == 34) { // IP_MULTICAST_TTL, IP_MULTICAST_LOOP: a byte or an int
                DWORD x = n >= 4 ? *v : n ? data[0] : 0;
                return fail(setsockopt(s, IPPROTO_IP, op == 33 ? IP_MULTICAST_TTL : IP_MULTICAST_LOOP, (char*)&x, sizeof x) ? wsa_errno() : 0);
            }
            if (n < 4 || (op != 32 && n < 8)) return fail(-22);
            // struct ip_mreqn: group, own address, number of the interface; or without the last one; or IP_MULTICAST_IF with the address alone
            u32 mine = n >= 8 ? v[1] : v[0];
            bool lo = n >= 12 && v[2] == 1;
            if (g_box.mode == BOX_NAT) return r; // stays inside
            if (!mine || mine == g_net_ip) mine = lo ? htonl(INADDR_LOOPBACK) : multicast_ip();
            if (op == 32) return fail(setsockopt(s, IPPROTO_IP, IP_MULTICAST_IF, (char*)&mine, 4) ? wsa_errno() : 0);
            ip_mreq m;
            m.imr_multiaddr.s_addr = v[0];
            m.imr_interface.s_addr = mine;
            return fail(setsockopt(s, IPPROTO_IP, op == 35 ? IP_ADD_MEMBERSHIP : IP_DROP_MEMBERSHIP, (char*)&m, sizeof m) ? wsa_errno() : 0);
        }
        if (q.a == 1 && q.b == 2) h->box_reuse = data.size() >= 4 && *(const u32*)data.data();
        if (!map_opt(q.a, q.b, &l, &o)) return r;
        if (o == SO_LINGER && l == SOL_SOCKET && data.size() >= 8) {
            linger li{(u_short)((const u32*)data.data())[0], (u_short)((const u32*)data.data())[1]};
            setsockopt(s, l, o, (char*)&li, sizeof li);
        } else setsockopt(s, l, o, (const char*)data.data(), (int)data.size());
        return r; // what Windows refuses is not worth failing a connection over
    }
    case N_GETOPT: {
        rdata->assign(64, 0);
        u32* v = (u32*)rdata->data();
        int l, o, n = 64;
        if (q.a == 1 && q.b == 2 && !h->dgram) *v = h->reuse, n = 4;
        else if (q.a == 1 && q.b == 3 && h->packet) *v = 5, n = 4; // SO_TYPE
        else if (q.a == 1 && q.b == 17) { memcpy(v, &h->peer, 12); n = 12; } // SO_PEERCRED
        else if (q.a == 1 && q.b == 30) *v = h->listening, n = 4;
        else if (q.a == 1 && q.b == 38) *v = h->family == 1 ? 0 : h->dgram ? 17 : 6, n = 4;
        else if (q.a == 1 && q.b == 39) *v = (u32)h->family, n = 4;
        else if (map_opt(q.a, q.b, &l, &o)) {
            if (getsockopt(s, l, o, (char*)v, &n)) return fail(wsa_errno());
            n = std::max(n, 4);
            if (l == SOL_SOCKET && o == SO_ERROR) *v = (u32)-wsa_errno((int)*v);
            if (l == SOL_SOCKET && o == SO_LINGER) { linger li; memcpy(&li, v, sizeof li); v[0] = li.l_onoff; v[1] = li.l_linger; n = 8; }
        } else n = 4;
        rdata->resize(n);
        return r;
    }
    case N_SEND: {
        if (!addr.empty() && !host_addr(addr, &ha)) return fail(-22);
        if (local && !ha.empty()) {
            sockaddr_in to{};
            if (!port_of(&to)) return fail(-111);
            ha.assign((u8*)&to, (u8*)&to + sizeof to);
        }
        if (box && h->dgram && !ha.empty()) {
            if (!box_to(*h, ha)) return fail((i64)data.size()); // nobody is there
            if (SOCKET via = box_other(*h, ha); via != INVALID_SOCKET) {
                int n = sendto(via, (const char*)data.data(), (int)data.size(), 0, (sockaddr*)ha.data(), (int)ha.size());
                return fail(n < 0 ? wsa_errno() : n);
            }
        }
        if (Channel* ch = h->out.get()) {
            std::lock_guard<std::mutex> one(ch->send_mu);
            if (ch->packet) {
                if (data.empty()) return r;
                std::lock_guard<std::mutex> lk(ch->mu);
                ch->sizes.push_back((u32)data.size());
            }
            size_t done = 0;
            i64 e = 0;
            do {
                int n = send(s, (const char*)data.data() + done, (int)(data.size() - done), (int)(q.a & 1));
                if (n >= 0) done += n;
                else if (real_error(&e)) {
                    if (e != -11 || !done || !ch->packet) break;
                    Sleep(1); // a message is sent as a whole
                }
            } while (ch->packet && done < data.size());
            std::lock_guard<std::mutex> lk(ch->mu);
            ch->sent += done;
            if (!done && ch->packet) ch->sizes.pop_back();
            return fail(done || data.empty() ? (i64)done : e);
        }
        for (;;) {
            int n = ha.empty() || !h->dgram ? send(s, (const char*)data.data(), (int)data.size(), (int)(q.a & 1))
                                            : sendto(s, (const char*)data.data(), (int)data.size(), (int)(q.a & 1), (sockaddr*)ha.data(), (int)ha.size());
            if (n >= 0) return fail(n);
            i64 e;
            if (real_error(&e)) return fail(e);
        }
    }
    case N_RECV: {
        rdata->resize((size_t)std::min<i64>(q.b, NET_MAX_IO));
        if (Channel* ch = h->in.get()) { // extra: 1 if descriptors came along, 2 if the message was longer
            std::lock_guard<std::mutex> one(ch->recv_mu);
            size_t want = rdata->size(), size = 0;
            for (;;) {
                {
                    std::lock_guard<std::mutex> lk(ch->mu);
                    if (!ch->sizes.empty()) size = ch->sizes.front();
                    for (auto& x : ch->rights) if (!ch->packet && x.at > ch->got) { want = (size_t)std::min<u64>(want, x.at - ch->got); break; }
                }
                char b;
                int n = ch->packet && !size ? recv(s, &b, 1, MSG_PEEK) : 1;
                if (n > 0 && ch->packet && !size) continue; // the size is there by now
                if (n > 0) {
                    if (ch->packet) want = std::min(want, size);
                    n = want ? recv(s, (char*)rdata->data(), (int)want, (int)(q.a & 3)) : 0;
                }
                if (n < 0 && WSAGetLastError() != WSAESHUTDOWN) {
                    i64 e;
                    if (!real_error(&e)) continue;
                    rdata->clear();
                    return fail(e);
                }
                size_t k = (size_t)std::max(n, 0);
                bool peek = (q.a & 2) != 0;
                if (k && ch->packet && !peek) { // all of the message, and nothing but it
                    while (k < size) {
                        char rest[4096];
                        bool keep = k < want;
                        n = recv(s, keep ? (char*)rdata->data() + k : rest, (int)(keep ? want - k : std::min(size - k, sizeof rest)), 0);
                        if (n > 0) k += n;
                        else if (!n || WSAGetLastError() != WSAEWOULDBLOCK) break;
                        else Sleep(1);
                    }
                }
                rdata->resize(std::min(k, want));
                std::lock_guard<std::mutex> lk(ch->mu);
                if (k && size > want) r.extra |= 2;
                if (k && !peek) {
                    ch->got += k;
                    if (ch->packet) ch->sizes.pop_front();
                    if (!ch->rights.empty() && ch->rights.front().at < ch->got) r.extra |= 1;
                }
                return fail((i64)rdata->size());
            }
        }
        for (;;) {
            sockaddr_storage ss{};
            int al = sizeof ss;
            int n = recvfrom(s, (char*)rdata->data(), (int)rdata->size(), (int)(q.a & 3), (sockaddr*)&ss, &al);
            if (n < 0) {
                int w = WSAGetLastError();
                if (w == WSAEMSGSIZE) n = (int)rdata->size(); // Linux truncates datagrams
                else if (w == WSAESHUTDOWN) n = 0;
                else {
                    i64 e;
                    WSASetLastError(w);
                    if (!real_error(&e)) continue;
                    rdata->clear();
                    return fail(e);
                }
            }
            rdata->resize(n);
            if (h->log) {
                if (n < (int)sizeof h->peer) { rdata->assign((size_t)std::min<i64>(q.b, NET_MAX_IO), 0); continue; }
                memcpy(&h->peer, rdata->data(), sizeof h->peer);
                rdata->erase(rdata->begin(), rdata->begin() + sizeof h->peer);
                *raddr = Bytes{1, 0};
                return fail((i64)rdata->size());
            }
            if (local) { // from a program of Windows, or one of ours?
                std::lock_guard<std::mutex> lk(g_net_mu);
                auto it = g_local_ports.find(((sockaddr_in*)&ss)->sin_port);
                if (it == g_local_ports.end() || it->second.expired()) { rdata->assign((size_t)std::min<i64>(q.b, NET_MAX_IO), 0); continue; }
                *raddr = Bytes{1, 0};
            } else if (h->dgram) {
                Bytes from((u8*)&ss, (u8*)&ss + std::max(al, 0));
                if (box) box_from(*h, true, from);
                *raddr = guest_addr(from.data(), (int)from.size());
            }
            return fail(n);
        }
    }
    case N_PUT_RIGHTS: { // for the next message; a = 0: that one could not be sent
        if (!h->out) return fail(-22);
        std::lock_guard<std::mutex> lk(h->out->mu);
        if (q.a) h->out->rights.push_back({h->out->sent, (u32)q.a, data});
        else if (!h->out->rights.empty() && h->out->rights.back().at == h->out->sent) {
            close_rights_later(std::move(h->out->rights.back().fds), h->out->rights.back().count);
            h->out->rights.pop_back();
        }
        return r;
    }
    case N_GET_RIGHTS: {
        if (!h->in) return r;
        {
            std::lock_guard<std::mutex> lk(h->in->mu);
            for (auto& w = h->in->rights; !w.empty() && w.front().at < h->in->got; w.pop_front()) {
                r.ret += w.front().count;
                rdata->insert(rdata->end(), w.front().fds.begin(), w.front().fds.end());
            }
        }
        own_rights(*rdata, (u32)r.ret, pid);
        return r;
    }
    case N_AVAIL: {
        if (h->in && h->in->packet) { std::lock_guard<std::mutex> lk(h->in->mu); return fail(h->in->sizes.empty() ? 0 : h->in->sizes.front()); }
        u_long n = 0;
        if (ioctlsocket(s, FIONREAD, &n)) return fail(wsa_errno());
        return fail((i64)n);
    }
    }
    return fail(-22);
}

static bool read_all(HANDLE h, void* p, size_t n) {
    for (u8* b = (u8*)p; n;) {
        DWORD k = 0;
        if (!ReadFile(h, b, (DWORD)n, &k, nullptr) || !k) return false;
        b += k; n -= k;
    }
    return true;
}

static bool write_all(HANDLE h, const Bytes& v) {
    DWORD k = 0;
    return WriteFile(h, v.data(), (DWORD)v.size(), &k, nullptr) && k == v.size();
}

template <class H> static Bytes pack(const H& head, const Bytes& a, const Bytes& d) {
    Bytes m((const u8*)&head, (const u8*)&head + sizeof head);
    m.insert(m.end(), a.begin(), a.end());
    m.insert(m.end(), d.begin(), d.end());
    return m;
}

static std::string net_pipe_name() { return "\\\\.\\pipe\\x86dbt-net-" + std::to_string(g_root_winpid); }

static DWORD WINAPI net_client(LPVOID arg) {
    HANDLE pipe = (HANDLE)arg;
    int pid = 0;
    NetReq q;
    HANDLE stop = nullptr; // the client's poll_ev
    while (read_all(pipe, &q, sizeof q)) {
        Bytes a(q.addr_len), d(q.data_len), ra, rd;
        if (!read_all(pipe, a.data(), a.size()) || !read_all(pipe, d.data(), d.size())) break;
        NetRep r{};
        if (q.op == N_HELLO) {
            pid = q.id;
            std::lock_guard<std::mutex> lk(g_net_mu);
            g_net_conns[pid]++;
        } else {
            if (q.op == N_POLL && q.b) stop = (HANDLE)q.b;
            r = net_exec(pid, q, a, d, &ra, &rd);
        }
        r.addr_len = (u32)ra.size();
        r.data_len = (u32)rd.size();
        if (!write_all(pipe, pack(r, ra, rd))) break;
    }
    CloseHandle(pipe);
    if (stop) CloseHandle(stop);
    bool last = false;
    if (pid) {
        std::lock_guard<std::mutex> lk(g_net_mu);
        last = --g_net_conns[pid] == 0;
        if (last) g_net_conns.erase(pid);
    }
    if (last) release_owner(pid);
    return 0;
}

static DWORD WINAPI net_server(LPVOID first) {
    for (HANDLE pipe = (HANDLE)first;;) {
        if (ConnectNamedPipe(pipe, nullptr) || GetLastError() == ERROR_PIPE_CONNECTED) {
            HANDLE t = CreateThread(nullptr, 256 << 10, net_client, pipe, STACK_SIZE_PARAM_IS_A_RESERVATION, nullptr);
            if (t) CloseHandle(t); else CloseHandle(pipe);
        } else CloseHandle(pipe);
        pipe = CreateNamedPipeA(net_pipe_name().c_str(), PIPE_ACCESS_DUPLEX, PIPE_TYPE_BYTE | PIPE_WAIT | PIPE_REJECT_REMOTE_CLIENTS,
                                PIPE_UNLIMITED_INSTANCES, 1 << 16, 1 << 16, 0, nullptr);
        if (pipe == INVALID_HANDLE_VALUE) return 1;
    }
}

static void start_net_server() {
    HANDLE pipe = CreateNamedPipeA(net_pipe_name().c_str(), PIPE_ACCESS_DUPLEX | FILE_FLAG_FIRST_PIPE_INSTANCE,
                                   PIPE_TYPE_BYTE | PIPE_WAIT | PIPE_REJECT_REMOTE_CLIENTS, PIPE_UNLIMITED_INSTANCES, 1 << 16, 1 << 16, 0, nullptr);
    if (pipe == INVALID_HANDLE_VALUE) return;
    if (HANDLE t = CreateThread(nullptr, 64 << 10, net_server, pipe, 0, nullptr)) CloseHandle(t);
}

// ---- Guest side ----
static bool in_first_process() { return GetCurrentProcessId() == g_root_winpid; }

// Performs a request, in this process or through the pipe (one connection per thread).
static NetRep net_call(NetReq q, const Bytes& addr = {}, const Bytes& data = {}, Bytes* raddr = nullptr, Bytes* rdata = nullptr) {
    Bytes ra, rd;
    q.addr_len = (u32)addr.size();
    q.data_len = (u32)data.size();
    NetRep r{};
    if (in_first_process()) r = net_exec((int)g_pid, q, addr, data, &ra, &rd);
    else {
        Ctx* c = cur_ctx();
        NetRep lost{-100, 0, 0, 0}; // ENETDOWN
        auto rpc = [&](const Bytes& m) {
            if (!write_all(c->net_pipe, m) || !read_all(c->net_pipe, &r, sizeof r)) return false;
            ra.resize(r.addr_len);
            rd.resize(r.data_len);
            return read_all(c->net_pipe, ra.data(), ra.size()) && read_all(c->net_pipe, rd.data(), rd.size());
        };
        if (!c->net_pipe) {
            for (int i = 0; i < 100; i++) {
                HANDLE h = CreateFileA(net_pipe_name().c_str(), GENERIC_READ | GENERIC_WRITE, 0, nullptr, OPEN_EXISTING, 0, nullptr);
                if (h != INVALID_HANDLE_VALUE) { c->net_pipe = h; break; }
                Sleep(1); // the next instance is not up yet
            }
            NetReq hello{N_HELLO, (i32)g_pid};
            if (!c->net_pipe || !rpc(pack(hello, {}, {}))) return lost;
        }
        if (q.op == N_LOG && c->net_owed < 32) { // nobody waits for a line of the log to be written; the answer is read before the next one that matters
            if (!write_all(c->net_pipe, pack(q, addr, data))) return lost;
            c->net_owed++;
            return r;
        }
        for (; c->net_owed; c->net_owed--) if (NetRep x; !read_all(c->net_pipe, &x, sizeof x)) return lost;
        if (!rpc(pack(q, addr, data))) return lost;
    }
    if (g_trace) fprintf(stderr, "[net] op %d of %d (%lld) = %lld\n", q.op, q.id, (long long)q.a, (long long)r.ret);
    if (raddr) raddr->swap(ra);
    if (rdata) rdata->swap(rd);
    return r;
}

struct NetSock { // one guest process's reference to a host socket
    int id = 0, family = 2;
    bool dgram = false, packet = false;
    i64 rcv_ms = -1, snd_ms = -1; // SO_RCVTIMEO, SO_SNDTIMEO
    std::string path;             // AF_UNIX: where it was bound
    bool passcred = false;        // SO_PASSCRED: tells with every message who sent it
    bool props = false;           // connected to Android's property service, which is set_property()
    Bytes request;
    i32 result = -1;
    bool silent = false;          // netlink (and Android's inotify): agrees to everything, has nothing to tell
    std::mutex reply_mu;
    std::deque<Bytes> replies;    // netlink: the answers to what was sent
    bool route = false;           // NETLINK_ROUTE
    ~NetSock() { if (id) net_call({N_CLOSE, id}); }
};
static bool net_is_silent(const NetSock& s) { return s.silent; }
static bool net_has_reply(NetSock& s) { std::lock_guard<std::mutex> lk(s.reply_mu); return !s.replies.empty(); }
// The network interfaces: this machine itself, and the way out through Windows (see windows_network).
struct Interface { const char* name; int index; u32 ip, prefix, flags, mtu, type; };
static std::vector<Interface> interfaces() {
    std::vector<Interface> v = {{"lo", 1, 0x0100007F, 8, 0x49, 65536, 772}}; // up, loopback, running
    if (g_net_ip) v.push_back({"eth0", 2, g_net_ip, g_net_prefix, 0x1043, 1500, 1}); // up, broadcast, running, multicast
    return v;
}
static u32 netmask(u32 prefix) { return prefix ? htonl(~0u << (32 - prefix)) : 0; }
static int netlink_list(NetSock& s, u16 type, u8 family, u32 seq, int only = 0, const char* name = nullptr) { // the answer to RTM_GETLINK (18) or RTM_GETADDR (22): how many
    int n = 0;
    for (const Interface& i : interfaces()) {
        if ((only && i.index != only) || (name && strcmp(name, i.name))) continue;
        Bytes b(16);
        auto add = [&](const void* p, size_t n) { b.insert(b.end(), (const u8*)p, (const u8*)p + n); b.resize((b.size() + 3) & ~(size_t)3); };
        auto attr = [&](u16 what, const void* p, size_t n) { u16 h[2] = {(u16)(4 + n), what}; add(h, 4); add(p, n); };
        if (type == 18) {
            struct { u8 family, pad; u16 type; i32 index; u32 flags, change; } m{0, 0, (u16)i.type, i.index, i.flags, 0};
            static const u8 none[6] = {}, all[6] = {255, 255, 255, 255, 255, 255}, own[6] = {2};
            add(&m, sizeof m);
            attr(3, i.name, strlen(i.name) + 1);
            attr(4, &i.mtu, 4);
            attr(1, i.index == 1 ? none : own, 6);
            attr(2, i.index == 1 ? none : all, 6);
        } else {
            if (family && family != 2) continue;
            struct { u8 family, prefix, flags, scope; u32 index; } m{2, (u8)i.prefix, 0x80, (u8)(i.index == 1 ? 254 : 0), (u32)i.index};
            u32 all = i.ip | ~netmask(i.prefix), flags = 0x80;
            add(&m, sizeof m);
            attr(1, &i.ip, 4);
            attr(2, &i.ip, 4);
            if (i.index != 1) attr(4, &all, 4);
            attr(3, i.name, strlen(i.name) + 1);
            attr(8, &flags, 4);
        }
        struct { u32 len; u16 type, flags; u32 seq, pid; } h{(u32)b.size(), (u16)(type - 2), (u16)(only || name ? 0 : 2), seq, (u32)g_pid};
        memcpy(b.data(), &h, 16);
        s.replies.push_back(b);
        n++;
    }
    return n;
}
static long long interface_ioctl(u32 op, u64 arg) {
    std::vector<Interface> all = interfaces();
    char* name = (char*)arg;
    u8* data = (u8*)arg + 16;
    auto address = [](u8* to, u32 ip) { memset(to, 0, 16); *(u16*)to = 2; memcpy(to + 4, &ip, 4); };
    if (op == 0x8912) { // SIOCGIFCONF: {length, buffer of struct ifreq}
        i32* len = (i32*)arg;
        u8* to = *(u8**)(arg + 8);
        i32 n = 0;
        for (const Interface& i : all) {
            if (to && n + 40 > *len) break;
            if (to) { memset(to + n, 0, 40); strcpy((char*)to + n, i.name); address(to + n + 16, i.ip); }
            n += 40;
        }
        *len = n;
        return 0;
    }
    const Interface* i = nullptr;
    for (const Interface& x : all) if (op == 0x8910 ? x.index == *(i32*)data : !strncmp(name, x.name, 16)) i = &x;
    if (!i) return -19;
    switch (op) {
    case 0x8910: strncpy(name, i->name, 16); return 0;
    case 0x8913: *(i16*)data = (i16)i->flags; return 0;
    case 0x8915: address(data, i->ip); return 0;
    case 0x8919: address(data, i->index == 1 ? 0 : i->ip | ~netmask(i->prefix)); return 0;
    case 0x891B: address(data, netmask(i->prefix)); return 0;
    case 0x8921: *(i32*)data = (i32)i->mtu; return 0;
    case 0x8927: if (is_app()) return -13; memset(data, 0, 16); *(u16*)data = (u16)i->type; if (i->index != 1) data[2] = 2; return 0;
    case 0x8933: *(i32*)data = i->index; return 0;
    }
    return -25;
}
// Which network a packet takes is up to Windows, but netd adds rules for it and takes rules away until the kernel
// has no more (ENOENT), with all of its commands waiting. So the rules are noted. netd is the only one that has any.
static i32 routing_rule(bool add, const u8* p, size_t n) { // struct fib_rule_hdr and attributes
    struct Rule { u8 family, table, action; std::map<u16, Bytes> attrs; };
    static std::mutex mu;
    static std::vector<Rule> rules;
    if (n < 12) return -22;
    Rule r{p[0], p[4], p[7]};
    for (size_t at = 12; at + 4 <= n;) {
        u16 len = *(const u16*)(p + at), type = *(const u16*)(p + at + 2) & 0x3FFF;
        if (len < 4 || at + len > n) break;
        r.attrs[type] = Bytes(p + at + 4, p + at + len);
        at += (len + 3) & ~3u;
    }
    std::lock_guard<std::mutex> lk(mu);
    if (add) { rules.push_back(std::move(r)); return 0; }
    for (size_t i = 0; i < rules.size(); i++) { // the first one that has all that was asked for
        const Rule& x = rules[i];
        bool same = x.family == r.family && (!r.table || x.table == r.table) && (!r.action || x.action == r.action);
        for (auto& a : r.attrs) { auto it = x.attrs.find(a.first); same = same && it != x.attrs.end() && it->second == a.second; }
        if (same) { rules.erase(rules.begin() + i); return 0; }
    }
    return -2;
}
static long long netlink_request(NetSock& s, const Bytes& d) {
    struct Head { u32 len; u16 type, flags; u32 seq, pid; };
    std::lock_guard<std::mutex> lk(s.reply_mu);
    static const bool tell = getenv("X86DBT_MISSING") != nullptr;
    // Android does not tell apps the hardware addresses: they may not even ask.
    if (s.route && is_app() && d.size() >= sizeof(Head) && ((const Head*)d.data())->type == 18) return -13;
    for (size_t at = 0; at + sizeof(Head) <= d.size();) {
        Head h;
        memcpy(&h, d.data() + at, sizeof h);
        if (h.len < sizeof h) return (long long)d.size();
        // NLM_F_DUMP is two bits, NLM_F_ROOT and NLM_F_MATCH. For a question the kernel takes any of them; NetEase Music sets one.
        bool dump = s.route && h.type % 4 == 2 ? (h.flags & 0x300) != 0 : (h.flags & 0x300) == 0x300;
        if (dump && s.route && (h.type == 18 || h.type == 22)) netlink_list(s, h.type, h.len > sizeof h ? d[at + sizeof h] : 0, h.seq);
        i32 error = 0;
        if (s.route && !dump && (h.type == 32 || h.type == 33) && at + h.len <= d.size()) error = routing_rule(h.type == 32, d.data() + at + sizeof h, h.len - sizeof h);
        // A question about one thing always gets an answer, if only that there is none: programs wait for it.
        if (s.route && !dump && h.type >= 16 && h.type % 4 == 2) {
            const u8* p = d.data() + at + sizeof h;
            size_t n = std::min<size_t>(h.len, d.size() - at) - sizeof h;
            error = -95;
            if (h.type == 18 && n >= 16) { // by its number or its name
                int only = *(const i32*)(p + 4);
                std::string name;
                for (size_t k = 16; k + 4 <= n;) {
                    const u16* a = (const u16*)(p + k);
                    if (a[0] < 4 || k + a[0] > n) break;
                    if (a[1] == 3) name.assign((const char*)a + 4, strnlen((const char*)a + 4, a[0] - 4));
                    k += (a[0] + 3) & ~3u;
                }
                error = (only || !name.empty()) && netlink_list(s, 18, 0, h.seq, only, name.empty() ? nullptr : name.c_str()) ? 0 : -19;
            }
        } else if (!s.route && !dump && !(h.flags & 4) && h.type == 16) error = -2; // generic netlink: there is no such family
        if (tell && error) fprintf(stderr, "[dbt] netlink: question %u, flags %x, of %s: %d\n", h.type, h.flags, g_comm, error);
        if (dump || error || (h.flags & 4)) { // NLM_F_DUMP: NLMSG_DONE; NLM_F_ACK: NLMSG_ERROR with the error or 0, and the request's head
            Head r{(u32)(sizeof h + 4 + (dump ? 0 : sizeof h)), (u16)(dump ? 3 : 2), (u16)(dump ? 2 : 0), h.seq, h.pid ? h.pid : (u32)g_pid};
            Bytes b(r.len);
            memcpy(b.data(), &r, sizeof r);
            if (!dump) { memcpy(b.data() + sizeof r, &error, 4); memcpy(b.data() + sizeof r + 4, &h, sizeof h); }
            s.replies.push_back(b);
        }
        at += (h.len + 3) & ~3u;
    }
    return (long long)d.size();
}
// Edge-triggered descriptors (EPOLLET) are reported when something about them is new: a bit that was
// not there at the last look, or one that was reported and since then the program has read (or could
// not write all it wanted), which `EdgeGen` counts. That may be once too often, but never too seldom:
// what arrives before the program has read what was there is found when it has.
struct Watch { u32 events; u64 data; u32 seen = 0, in = 0, out = 0; std::shared_ptr<EdgeGen> gen; };
struct EpollSet { std::map<int, Watch> watch; }; // by descriptor
static std::atomic<bool> g_edges{false};  // is there any?
static std::atomic<u32> g_edge_seq{0};    // changes with each EdgeGen
static Waiters g_edge_waiters;            // threads in epoll_wait with such descriptors; under g_fd_mu
static constexpr u32 EPOLLET_ = 1u << 31, ONESHOT_ = 1u << 30;
static void edge_touch(u64 nr, u64 a0, u64 a2, long long ret) { // after each system call
    if (!g_edges.load(std::memory_order_relaxed)) return;
    bool in = false, out = false;
    switch (nr) {
    case 0: case 19: case 45: case 47: case 299: case 43: case 288: in = ret > 0 || ret == -11 || (ret == 0 && nr != 0 && nr != 19); break;
    case 1: case 44: out = ret == -11 || (ret >= 0 && (u64)ret < a2); in = nr == 1; break; // each write to an eventfd is news to its readers
    case 20: case 46: case 307: case 40: out = true; break;
    case 42: case 48: case 286: in = out = true; break; // connect, shutdown, timerfd_settime
    default: return;
    }
    if (!in && !out) return;
    std::lock_guard<std::mutex> lk(g_fd_mu);
    auto it = g_fds.find((int)a0);
    if (it == g_fds.end() || !it->second.edge) return;
    FdObj& o = it->second;
    if (nr == 1 && !o.ev && !(o.net && o.net->family == EVENT_FAMILY)) in = false;
    if ((nr == 45 || nr == 47) && !ret && o.net && !o.net->dgram) in = false; // the end stays the end
    if (!in && !out) return;
    if (in) o.edge->in++;
    if (out) o.edge->out++;
    g_edge_seq++;
    g_edge_waiters.wake();
}

struct PollItem { int fd; int events; int revents; };
#include "linux_notify.inc"

static HANDLE root_process();
static i64 poll_event(Ctx* c) { // the thread's event, as the process with the sockets knows it
    if (!c->poll_ev) {
        c->poll_number = POLL_EVENTS - (int)InterlockedIncrement(&g_sh->poll_events);
        c->poll_ev = sig_event(c->poll_number, true);
        ResetEvent(c->poll_ev);
        if (in_first_process()) c->poll_ev_there = c->poll_ev;
        else DuplicateHandle(GetCurrentProcess(), c->poll_ev, root_process(), &c->poll_ev_there, 0, FALSE, DUPLICATE_SAME_ACCESS);
    }
    return (i64)c->poll_ev_there;
}

// One look at all items, waiting up to `us` (< 0: any time) if nothing is ready.
// `edge_seq`: also until g_edge_seq is not that any more.
static int poll_round(std::vector<PollItem>& items, i64 us, const u32* edge_seq = nullptr) {
    Ctx* c = cur_ctx();
    int n = 0;
    std::vector<size_t> net;
    std::vector<HANDLE> hs{c->wake_ev};
    std::vector<std::shared_ptr<EventFd>> evs;
    std::vector<std::shared_ptr<TimerFd>> timers;
    std::vector<std::shared_ptr<Inotify>> notes;
    Bytes req;
    std::vector<u64> pipes;
    std::vector<int> places; // see pipe_wait
    bool signals = false;
    bool blind = false; // something here gives no notice: look again soon
    if (us < 0 || us > 1000000) us = 1000000;
    {
        std::lock_guard<std::mutex> lk(g_fd_mu);
        for (size_t i = 0; i < items.size(); i++) {
            auto it = g_fds.find(items[i].fd);
            if (it == g_fds.end()) continue;
            FdObj& o = it->second;
            if (o.net && o.net->id) {
                NetPoll p{o.net->id, (i16)items[i].events, 0};
                req.insert(req.end(), (u8*)&p, (u8*)&p + sizeof p);
                net.push_back(i);
            } else if (o.binder && hs.size() < MAXIMUM_WAIT_OBJECTS - 1) hs.push_back(binder_event(*o.binder));
            else if (o.ev) evs.push_back(o.ev);
            else if (o.timer) timers.push_back(o.timer);
            else if (o.signals) signals = true;
            else if (o.notify) notes.push_back(o.notify);
            else if (o.is_pipe && o.id) pipes.push_back(o.id);
            else if (o.input || o.drm) pipes.push_back(o.input ? INPUT_NEWS : DRM_NEWS);
            else if (o.is_tty || o.is_pipe || o.binder || o.pidfd || o.is_fuse || o.link) blind = true; // anything else is ready now or never
        }
    }
    if (!notes.empty()) notify_awake();
    bool wait = us != 0;
    i64 there = net.empty() && pipes.empty() ? 0 : poll_event(c);
    if (net.empty() && !pipes.empty()) hs.push_back(c->poll_ev);
    HANDLE mine = net.empty() ? c->wake_ev : c->poll_ev;
    // Listed first and looked at then, so that nothing is missed.
    if (wait) {
        for (u64 id : pipes) if (int k = pipe_wait(id, c->poll_number); k >= 0) places.push_back(k); else blind = true;
        if (edge_seq) { std::lock_guard<std::mutex> lk(g_fd_mu); g_edge_waiters.add(mine); if (g_edge_seq != *edge_seq) us = 0; }
        for (auto& e : evs) { std::lock_guard<std::mutex> lk(e->mu); e->waiters.add(mine); if (e->moved) us = 0; }
        for (auto& t : timers) { std::lock_guard<std::mutex> lk(t->mu); t->waiters.add(mine); if (t->at) us = std::min(us, std::max<i64>(t->at - now_us(), 0)); }
        for (auto& w : notes) { std::lock_guard<std::mutex> lk(g_notify_mu); w->waiters.add(mine); }
        if (signals) { std::lock_guard<std::mutex> lk(g_signal_fds.mu); g_signal_fds.waiters.add(mine); }
    }
    for (size_t i = 0, k = 0; i < items.size(); i++) {
        if (k < net.size() && net[k] == i) { k++; continue; }
        items[i].revents = poll_fd(items[i].fd, items[i].events);
        n += items[i].revents != 0;
    }
    if (blind || (!net.empty() && hs.size() > 1)) us = std::min<i64>(us, 5000);
    if (!pipes.empty()) us = std::min<i64>(us, 100000); // a writer that was killed says nothing
    if (net.empty()) {
        if (!n && us) {
            size_t count = hs.size();
            hs.push_back(nullptr); // wait_us needs it
            DWORD k = wait_us(hs.data(), (DWORD)count, us);
            if (k && k < count && hs[k] != c->poll_ev) SetEvent(hs[k]); // for the next look, which takes it
        }
    } else {
        Bytes out;
        net_call({N_POLL, 0, n ? 0 : us, there}, {}, req, nullptr, &out);
        for (size_t k = 0; k < net.size() && (k + 1) * sizeof(NetPoll) <= out.size(); k++) {
            items[net[k]].revents = ((NetPoll*)out.data())[k].revents;
            n += items[net[k]].revents != 0;
        }
    }
    if (wait) {
        for (int k : places) pipe_wait_over(k);
        if (edge_seq) { std::lock_guard<std::mutex> lk(g_fd_mu); g_edge_waiters.remove(mine); }
        for (auto& e : evs) { std::lock_guard<std::mutex> lk(e->mu); e->waiters.remove(mine); }
        for (auto& t : timers) { std::lock_guard<std::mutex> lk(t->mu); t->waiters.remove(mine); }
        for (auto& w : notes) { std::lock_guard<std::mutex> lk(g_notify_mu); w->waiters.remove(mine); }
        if (signals) { std::lock_guard<std::mutex> lk(g_signal_fds.mu); g_signal_fds.waiters.remove(mine); }
    }
    return n;
}

static long long poll_items(Ctx* c, std::vector<PollItem>& items, i64 timeout_us) {
    i64 end = timeout_us < 0 ? -1 : now_us() + timeout_us;
    for (bool first = true;; first = false) {
        i64 left = end < 0 ? -1 : std::max<i64>(end - now_us(), 0);
        if (int n = poll_round(items, first ? 0 : left)) return n;
        if (interrupted(c)) return -4;
        if (!left) return 0;
    }
}

static long long net_wait(Ctx* c, const NetSock& s, int events, i64 timeout_ms) {
    i64 end = timeout_ms < 0 ? -1 : now_us() + timeout_ms * 1000;
    NetPoll p{s.id, (i16)events, 0};
    for (;;) {
        if (interrupted(c)) return -4;
        i64 left = end < 0 ? 1000000 : end - now_us();
        if (left <= 0) return -11;
        if (net_call({N_POLL, 0, std::min<i64>(left, 1000000), poll_event(c)}, {}, Bytes((u8*)&p, (u8*)&p + sizeof p)).ret) return 0;
    }
}

static long long net_recv(Ctx* c, const std::shared_ptr<NetSock>& s, bool nonblock, u64 len, u64 flags, Bytes* data, Bytes* from, int* extra = nullptr) {
    nonblock |= (flags & 0x40) != 0; // MSG_DONTWAIT
    bool all = (flags & 0x100) && !nonblock && !s->dgram && !s->packet && !(flags & 2); // MSG_WAITALL, MSG_PEEK
    data->clear();
    if (s->silent) {
        for (i64 end = s->rcv_ms < 0 ? -1 : now_us() + s->rcv_ms * 1000;;) {
            {
                std::lock_guard<std::mutex> lk(s->reply_mu);
                if (!s->replies.empty()) {
                    Bytes& b = s->replies.front();
                    data->assign(b.begin(), b.begin() + std::min<u64>(len, b.size()));
                    if (from) *from = Bytes{16, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0};
                    if (!(flags & 2)) s->replies.pop_front();
                    return (long long)data->size();
                }
            }
            if (nonblock || (end >= 0 && now_us() >= end)) return -11;
            if (interrupted(c)) return -4;
            Sleep(5);
        }
    }
    if (s->props) { data->assign((u8*)&s->result, (u8*)&s->result + std::min<u64>(len, 4)); return (long long)data->size(); }
    for (;;) {
        Bytes part;
        if (s->family >= PTY_FAMILY && (s->family & 1) && g_me->ctty == (s->family - PTY_FAMILY) / 2 + 1 && g_me->pgid != g_sh->pty_pgrp[g_me->ctty - 1]) {
            // Only the foreground group may read, as in read_tty.
            if (g_sigactions[21].handler == 1 || (c->sigmask & (1ull << 20))) return -5;
            signal_group(g_me->pgid, 21);
            Sleep(1);
            if (interrupted(c)) return -4;
            continue;
        }
        NetRep r = net_call({N_RECV, s->id, (i64)(flags & 3), (i64)(len - data->size())}, {}, {}, from, &part);
        if (s->family == 1 && s->dgram && getenv("X86DBT_DG")) fprintf(stderr, "[dg] %s got %lld of %llu\n", c->comm, (long long)r.ret, (unsigned long long)len);
        long long n = r.ret;
        if (extra) *extra |= (int)r.extra;
        if (n == -11 && s->family >= PTY_FAMILY && r.extra) { // VTIME
            if (nonblock) return n;
            long long e = net_wait(c, *s, 1, (r.extra >> 8) * 100);
            if (e) return e == -11 ? 0 : e;
            continue;
        }
        if (n == -11 && !nonblock) {
            if (long long e = net_wait(c, *s, 1, s->rcv_ms)) return data->empty() ? e : (long long)data->size();
            continue;
        }
        if (n < 0) return data->empty() ? n : (long long)data->size();
        data->insert(data->end(), part.begin(), part.end());
        if (!all || !n || data->size() >= len) return (long long)data->size();
    }
}

// PROP_MSG_SETPROP2: a command, then name and value with their lengths. Answered with 0.
static long long property_request(NetSock& s, const Bytes& data) {
    s.request.insert(s.request.end(), data.begin(), data.end());
    const Bytes& m = s.request;
    std::string part[2];
    size_t at = 4;
    for (auto& p : part) {
        if (m.size() < at + 4) return (long long)data.size();
        u32 n = *(const u32*)(m.data() + at);
        if (m.size() < at + 4 + n) return (long long)data.size();
        p.assign((const char*)m.data() + at + 4, n);
        at += 4 + n;
    }
    s.result = *(const u32*)m.data() == 0x00020001 && set_property(part[0], part[1]) ? 0 : 0x18;
    s.request.clear();
    return (long long)data.size();
}

static long long net_send(Ctx* c, const std::shared_ptr<NetSock>& s, bool nonblock, const Bytes& data, u64 flags, const Bytes& to) {
    if (s->silent) return netlink_request(*s, data);
    if (s->props) return property_request(*s, data);
    nonblock |= (flags & 0x40) != 0;
    size_t done = 0;
    do {
        size_t k = s->dgram || s->packet ? data.size() : std::min(data.size() - done, NET_MAX_IO);
        long long n = net_call({N_SEND, s->id, (i64)(flags & 1)}, to, Bytes(data.begin() + done, data.begin() + done + k)).ret;
        if (n == -11 && !nonblock) {
            if (long long e = net_wait(c, *s, 4, s->snd_ms)) return done ? (long long)done : e;
            continue;
        }
        if (n < 0) {
            if (done) return (long long)done;
            if (n == -32 && !(flags & 0x4000)) c->tpending.fetch_or(1ull << 12); // SIGPIPE unless MSG_NOSIGNAL
            return n;
        }
        done += (size_t)n;
        if (nonblock || s->dgram || s->packet) break;
    } while (done < data.size());
    return (long long)done;
}

static Bytes guest_bytes(u64 p, u64 n) { return p && n ? Bytes((u8*)p, (u8*)p + n) : Bytes(); }

// A line for the log. It always goes where dbt.exe's own messages go; here to logd, too, which runs while somebody debugs.
static void write_log(const u64* iov, u64 n) {
    Bytes m;
    for (u64 i = 0; i < n; i++) m.insert(m.end(), (u8*)iov[2 * i], (u8*)iov[2 * i] + iov[2 * i + 1]);
    net_call({N_LOG, 0, g_cred.uid[1], g_cred.gid[1]}, {}, m);
}

static void put_addr(const Bytes& a, u64 addr, u64 lenp) {
    if (!addr || !lenp) return;
    memcpy((void*)addr, a.data(), std::min<size_t>(a.size(), *(u32*)lenp));
    *(u32*)lenp = (u32)a.size();
}

struct GuestMsg { u64 name; u32 namelen, pad; u64 iov, iovlen, control, controllen; u32 flags, pad2; };

static int add_net_fd(int id, int family, bool dgram, u64 type, bool packet = false) {
    FdObj o;
    o.net = std::make_shared<NetSock>();
    o.net->id = id; o.net->family = family; o.net->dgram = dgram; o.net->packet = packet;
    o.guest_path = "socket:[" + std::to_string(id) + "]";
    o.acc = 2;
    o.nonblock = (type & 04000) != 0;
    o.cloexec = (type & 02000000) != 0;
    std::lock_guard<std::mutex> lk(g_fd_mu);
    return alloc_fd_locked(std::move(o));
}

// A closed descriptor leaves every epoll set.
static void forget_epoll_locked(int fd) {
    for (auto& kv : g_fds) if (kv.second.ep) kv.second.ep->watch.erase(fd);
}

static void guest_close(int fd) {
    std::lock_guard<std::mutex> lk(g_fd_mu);
    auto it = g_fds.find(fd);
    if (it == g_fds.end()) return;
    close_obj(it->second);
    g_fds.erase(it);
    forget_epoll_locked(fd);
}

// A local datagram socket goes to the log (see `is_logd`) until it gets a name, or sends to one that has.
static void local_dgram(u64 nr, int fd, u64 addr, u64 len) {
    {
        std::lock_guard<std::mutex> lk(g_fd_mu);
        auto it = g_fds.find(fd);
        if (it == g_fds.end() || !it->second.is_logd || it->second.net) return;
    }
    if (!addr || len <= 2 || *(u16*)addr != 1) return;
    std::string name((const char*)addr + 2, len - 2);
    if (nr != 49 && (name.rfind("/dev/socket/logd", 0) == 0 || name.rfind("/dev/socket/statsdw", 0) == 0)) return;
    long long id = net_call({N_SOCKET, 0, 1, 2, 0}).ret;
    if (id < 0) return;
    std::lock_guard<std::mutex> lk(g_fd_mu);
    FdObj& o = g_fds[fd];
    o.net = std::make_shared<NetSock>();
    o.net->id = (int)id; o.net->family = 1; o.net->dgram = true;
    o.net->passcred = nr == 49 && name.rfind("/dev/socket/logdw", 0) == 0; // it asked before there was a socket
    o.guest_path = "socket:[" + std::to_string(id) + "]";
    o.is_logd = false;
    o.acc = 2;
}

static bool net_sys(Ctx* c, u64 nr, u64 a0, u64 a1, u64 a2, u64 a3, u64 a4, u64 a5, long long* ret) {
#define RET(x) do { *ret = (long long)(x); return true; } while (0)
    std::shared_ptr<NetSock> s;
    std::shared_ptr<EpollSet> ep;
    bool nb = false;
    if (is_android()) { if (nr == 42 || nr == 49) local_dgram(nr, (int)a0, a1, a2); else if (nr == 44) local_dgram(nr, (int)a0, a4, a5); }
    if ((nr >= 42 && nr <= 55 && nr != 53) || nr == 288 || nr == 299 || nr == 307 || nr == 232 || nr == 233 || nr == 281 || nr == 441) {
        std::lock_guard<std::mutex> lk(g_fd_mu);
        auto it = g_fds.find((int)a0);
        if (it == g_fds.end()) RET(-9);
        s = it->second.net;
        ep = it->second.ep;
        nb = it->second.nonblock;
        if ((nr >= 232 && nr <= 281) || nr == 441) { if (!ep) RET(-22); }
        else if (s && s->family >= FIFO_FAMILY) RET(-88);
        else if (!s) {
            if (!it->second.is_logd) RET(-88);
            if (nr == 54) RET(0);
            if (nr == 55) { if (a3 && a4 && *(u32*)a4 >= 4) { *(u32*)a3 = a2 == 3 ? 2 : a2 == 7 || a2 == 8 ? 212992 : 0; *(u32*)a4 = 4; } RET(0); } // SO_TYPE, the buffers
            if (nr == 51) { put_addr(Bytes{1, 0}, a1, a2); RET(0); }
            return false;
        }
    }
    if (s && s->silent && (nr < 44 || nr > 47) && !(nr == 54 && a1 == 1 && (a2 == 20 || a2 == 21))) { // but SO_RCVTIMEO counts
        if (nr == 51 && a1 && a2) { memset((void*)a1, 0, std::min<u32>(*(u32*)a2, 12)); *(u16*)a1 = 16; ((u32*)a1)[1] = (u32)g_pid; *(u32*)a2 = 12; }
        if (nr == 55 && a3 && a4) memset((void*)a3, 0, *(u32*)a4);
        RET(0);
    }
    switch (nr) {
    case 41: { // socket
        if ((a0 == 16 || a0 == 15) && is_android()) { // AF_NETLINK: no device ever comes or goes; AF_KEY
            int fd = add_net_fd(0, 16, true, a1);
            std::lock_guard<std::mutex> lk(g_fd_mu);
            g_fds[fd].net->silent = true;
            g_fds[fd].net->route = a0 == 16 && a2 == 0;
            RET(fd);
        }
        static const bool android = GetFileAttributesA(guest_to_host("/system/bin").c_str()) != INVALID_FILE_ATTRIBUTES;
        int type = (int)(a1 & 0xF);
        if (a0 == 1 && android && type != 1 && type != 5) return false; // logd
        if (a0 == 1 && type != 1 && type != 5) type = 1;   // Windows has only stream AF_UNIX sockets
        long long id = net_call({N_SOCKET, 0, (i64)a0, type, a0 == 1 ? 0 : (i64)a2}).ret;
        RET(id < 0 ? id : add_net_fd((int)id, (int)a0, type == 2, a1, type == 5));
    }
    case 53: { // socketpair
        if (a0 != 1) RET(-95);
        bool packet = (a1 & 0xF) != 1;
        NetRep r = net_call({N_PAIR, 0, packet});
        if (r.ret < 0) RET(r.ret);
        ((i32*)a3)[0] = add_net_fd((int)r.ret, 1, false, a1, packet);
        ((i32*)a3)[1] = add_net_fd((int)r.extra, 1, false, a1, packet);
        RET(0);
    }
    case 42: case 49: { // connect, bind
        Bytes a = guest_bytes(a1, a2);
        if (s->family == 1 && a.size() > 2) {
            std::string p((char*)a.data() + 2, a.size() - 2), gp;
            bool abstract = !p[0]; // a name of its own kind, which ends with the socket; here a file, too
            if (abstract) {
                char name[48];
                u64 h = 14695981039346656037ull;
                for (char b : p) h = (h ^ (u8)b) * 1099511628211ull;
                snprintf(name, sizeof name, "/dev/.abstract/%016llx", (unsigned long long)h);
                gp = name;
                CreateDirectoryA(guest_to_host("/dev/.abstract").c_str(), nullptr);
                Bytes x{1, 0};
                x.insert(x.end(), gp.begin(), gp.end());
                x.push_back(0);
                bool used = net_call({N_BOUND}, x).ret == 1;
                if (nr == 42 && !used) RET(-111);
                if (nr == 49 && used) RET(-98);
                if (nr == 49) DeleteFileA(guest_to_host(gp).c_str()); // of an earlier one
            } else if (long long e = at_path(-100, p.c_str(), true, &gp)) RET(e);
            if (nr == 42 && gp == "/dev/socket/property_service" && is_android()) { s->props = true; RET(0); }
            if (nr == 42 && !path_exists(gp)) RET(-2);
            if (nr == 49 && path_exists(gp)) RET(-98);
            a.assign(2, 0);
            a[0] = 1;
            a.insert(a.end(), gp.begin(), gp.end());
            a.push_back(0);
        }
        long long r = net_call({nr == 42 ? N_CONNECT : N_BIND, s->id, g_cred.uid[1], g_cred.gid[1]}, a).ret;
        if (!r && nr == 49 && s->family == 1 && s->dgram) { // Windows makes the file only for streams
            std::string file = guest_to_host(std::string((const char*)a.data() + 2));
            HANDLE f = CreateFileA(file.c_str(), GENERIC_WRITE, 7, nullptr, CREATE_ALWAYS, 0, nullptr);
            if (f != INVALID_HANDLE_VALUE) { set_mode_new(f, 0100777 & ~g_umask); CloseHandle(f); }
        }
        if (!r && nr == 49 && s->family == 1) s->path.assign((const char*)a1 + 2, ((const char*)a1)[2] ? strnlen((const char*)a1 + 2, a2 - 2) : a2 - 2);
        if (r != -115 || nb) RET(r);
        if (long long e = net_wait(c, *s, 4, s->snd_ms)) RET(e == -11 ? -115 : e);
        Bytes v;
        net_call({N_GETOPT, s->id, 1, 4}, {}, {}, nullptr, &v);
        RET(v.size() >= 4 ? -(long long)*(i32*)v.data() : 0);
    }
    case 43: case 288: // accept, accept4
        if (nr == 288 && (a3 & 0xffffffff & ~02004000ull)) RET(-22);
        for (;;) {
            Bytes from;
            long long id = net_call({N_ACCEPT, s->id}, {}, {}, &from).ret;
            if (id == -11 && !nb) { if (long long e = net_wait(c, *s, 1, s->rcv_ms)) RET(e); continue; }
            if (id < 0) RET(id);
            put_addr(from, a1, a2);
            int fd = add_net_fd((int)id, s->family, false, nr == 288 ? a3 : 0, s->packet);
            { std::lock_guard<std::mutex> lk(g_fd_mu); g_fds[fd].net->passcred = s->passcred; g_fds[fd].net->path = s->path; } // it has the address of the one that listens
            RET(fd);
        }
    case 50: RET(net_call({N_LISTEN, s->id, (i64)(i32)a1}).ret);
    case 48: RET(net_call({N_SHUTDOWN, s->id, (i64)(i32)a1}).ret);
    case 51: case 52: { // getsockname, getpeername
        Bytes a;
        long long r = net_call({nr == 51 ? N_NAME : N_PEER, s->id}, {}, {}, &a).ret;
        if (!r && nr == 51 && !s->path.empty()) { a.insert(a.end(), s->path.begin(), s->path.end()); if (s->path[0]) a.push_back(0); }
        if (!r) put_addr(a, a1, a2);
        RET(r);
    }
    case 44: { // sendto
        Bytes to = guest_bytes(a4, a5);
        if (s->family == 1 && s->dgram && to.size() > 2) {
            std::string gp;
            if (long long e = at_path(-100, std::string((char*)to.data() + 2, to.size() - 2).c_str(), true, &gp)) RET(e);
            if (!path_exists(gp)) RET(-2);
            to.assign({1, 0});
            to.insert(to.end(), gp.begin(), gp.end());
            to.push_back(0);
        }
        long long sent = net_send(c, s, nb, guest_bytes(a1, a2), a3, to);
        if (getenv("X86DBT_DG")) fprintf(stderr, "[dg] %s sends %llu to %s: %lld\n", c->comm, (unsigned long long)a2, to.size() > 2 ? (char*)to.data() + 2 : "", sent);
        RET(sent);
    }
    case 45: { // recvfrom
        Bytes d, from;
        long long n = net_recv(c, s, nb, a2, a3, &d, &from);
        if (n < 0) RET(n);
        memcpy((void*)a1, d.data(), d.size());
        put_addr(from, a4, a5);
        RET(n);
    }
    case 46: case 307: { // sendmsg, sendmmsg
        u64 cnt = nr == 46 ? 1 : a2, flags = nr == 46 ? a2 : a3;
        for (u64 i = 0; i < cnt; i++) {
            auto* m = (GuestMsg*)(a1 + i * 64);
            Bytes d;
            for (u64 k = 0; k < m->iovlen; k++) { u64* v = (u64*)(m->iov + k * 16); d.insert(d.end(), (u8*)v[0], (u8*)v[0] + v[1]); }
            bool rights = false;
            for (u64 at = 0; s->family == 1 && m->control && at + 16 <= m->controllen;) { // struct cmsghdr
                u64 len = *(u64*)(m->control + at);
                i32* h = (i32*)(m->control + at + 8);
                if (len < 16 || at + len > m->controllen) break;
                if (h[0] == 1 && h[1] == 1 && len >= 20 && !d.empty()) { // SCM_RIGHTS
                    Bytes b;
                    u32 cnt = pack_rights(h + 2, (u32)(len - 16) / 4, &b);
                    if (!cnt) RET(-9);
                    rights |= net_call({N_PUT_RIGHTS, s->id, cnt}, {}, b).ret == 0;
                }
                at += (len + 7) & ~7ull;
            }
            long long n = net_send(c, s, nb || i, d, flags, guest_bytes(m->name, m->namelen));
            if (n < 0 && rights) net_call({N_PUT_RIGHTS, s->id, 0});
            if (nr == 46) RET(n);
            if (n < 0) RET(i ? (long long)i : n);
            *(u32*)(a1 + i * 64 + 56) = (u32)n;
        }
        RET(cnt);
    }
    case 47: case 299: { // recvmsg, recvmmsg
        u64 cnt = nr == 47 ? 1 : a2, flags = nr == 47 ? a2 : a3;
        for (u64 i = 0; i < cnt; i++) {
            auto* m = (GuestMsg*)(a1 + i * 64);
            u64 total = 0;
            for (u64 k = 0; k < m->iovlen; k++) total += ((u64*)(m->iov + k * 16))[1];
            Bytes d, from;
            int extra = 0;
            long long n = net_recv(c, s, nb || i, total, flags, &d, &from, &extra);
            if (n < 0) RET(i ? (long long)i : n);
            size_t off = 0;
            for (u64 k = 0; k < m->iovlen && off < d.size(); k++) {
                u64* v = (u64*)(m->iov + k * 16);
                size_t x = std::min<size_t>(v[1], d.size() - off);
                memcpy((void*)v[0], d.data() + off, x);
                off += x;
            }
            if (m->name) { memcpy((void*)m->name, from.data(), std::min<size_t>(from.size(), m->namelen)); m->namelen = (u32)from.size(); }
            u64 room = m->control ? m->controllen : 0, creds = 0;
            m->controllen = 0;
            if (s->passcred && n > 0 && room >= 28) { // SCM_CREDENTIALS
                Bytes v;
                net_call({N_GETOPT, s->id, 1, 17}, {}, {}, nullptr, &v);
                v.resize(12);
                *(u64*)m->control = 28;
                ((i32*)m->control)[2] = 1; ((i32*)m->control)[3] = 2;
                memcpy((void*)(m->control + 16), v.data(), 12);
                creds = std::min<u64>(room, 32);
                room -= creds;
                m->controllen = creds;
            }
            m->flags = extra & 2 ? 0x20 : 0; // MSG_TRUNC
            if (extra & 1) {
                Bytes b;
                u32 cnt = (u32)net_call({N_GET_RIGHTS, s->id}, {}, {}, nullptr, &b).ret;
                std::vector<i32> fds = unpack_rights(b, cnt, (flags & 0x40000000) != 0); // MSG_CMSG_CLOEXEC
                size_t fit = room < 16 ? 0 : std::min<size_t>(fds.size(), (room - 16) / 4);
                for (size_t k = fit; k < fds.size(); k++) guest_close(fds[k]);
                if (fit < fds.size()) m->flags |= 8; // MSG_CTRUNC
                if (fit) {
                    u64 h = m->control + creds;
                    *(u64*)h = 16 + fit * 4;
                    ((i32*)h)[2] = ((i32*)h)[3] = 1;
                    memcpy((void*)(h + 16), fds.data(), fit * 4);
                    m->controllen = creds + std::min<u64>(room, 16 + ((fit * 4 + 7) & ~7ull));
                }
            }
            if (nr == 47) RET(n);
            *(u32*)(a1 + i * 64 + 56) = (u32)n;
        }
        RET(cnt);
    }
    case 54: // setsockopt
        if (a1 == 1 && a2 == 16 && s->family == 1 && a3) { s->passcred = *(i32*)a3 != 0; RET(0); }
        if (a1 == 1 && (a2 == 20 || a2 == 21)) { // SO_RCVTIMEO, SO_SNDTIMEO
            i64* tv = (i64*)a3;
            i64 ms = tv[0] * 1000 + (tv[1] + 999) / 1000;
            (a2 == 20 ? s->rcv_ms : s->snd_ms) = ms > 0 ? ms : -1;
            RET(0);
        }
        RET(net_call({N_SETOPT, s->id, (i64)a1, (i64)a2}, {}, guest_bytes(a3, a4)).ret);
    case 55: { // getsockopt
        Bytes v;
        long long r = 0;
        if (a1 == 1 && (a2 == 20 || a2 == 21)) {
            i64 ms = std::max<i64>(0, a2 == 20 ? s->rcv_ms : s->snd_ms), tv[2] = {ms / 1000, ms % 1000 * 1000};
            v.assign((u8*)tv, (u8*)tv + 16);
        } else if (a1 == 1 && a2 == 57) { // SO_COOKIE: 8 bytes, the same for all who hold the socket
            if (*(u32*)a4 < 8) RET(-22);
            u64 k = (u64)s->id + 1;
            v.assign((u8*)&k, (u8*)&k + 8);
        } else r = net_call({N_GETOPT, s->id, (i64)a1, (i64)a2}, {}, {}, nullptr, &v).ret;
        if (r) RET(r);
        u32 n = std::min<u32>(*(u32*)a4, (u32)v.size());
        memcpy((void*)a3, v.data(), n);
        *(u32*)a4 = n;
        RET(0);
    }
    case 7: case 271: { // poll, ppoll
        struct Pfd { i32 fd; i16 ev, rev; };
        auto* p = (Pfd*)a0;
        std::vector<PollItem> items(a1);
        for (u64 i = 0; i < a1; i++) items[i] = {p[i].fd, p[i].ev, 0};
        long long n = poll_items(c, items, nr == 7 ? ((i32)a2 < 0 ? -1 : (i64)(i32)a2 * 1000) : a2 ? ts_us(a2) : -1);
        if (n >= 0) for (u64 i = 0; i < a1; i++) p[i].rev = (i16)items[i].revents;
        RET(n);
    }
    case 23: case 270: { // select, pselect6
        i64 us = !a4 ? -1 : nr == 270 ? ts_us(a4) : ((i64*)a4)[0] * 1000000 + ((i64*)a4)[1];
        u64 sets[3] = {a1, a2, a3};
        std::vector<PollItem> items;
        for (int fd = 0; fd < (int)a0; fd++) {
            int ev = 0;
            for (int k = 0; k < 2; k++) if (sets[k] && ((u64*)sets[k])[fd / 64] >> (fd % 64) & 1) ev |= k ? 4 : 1;
            if (ev) items.push_back({fd, ev, 0});
        }
        long long n = poll_items(c, items, us);
        if (n < 0) RET(n);
        for (auto& i : items) if (i.revents & 0x20) RET(-9);
        for (u64 p : sets) if (p) memset((void*)p, 0, (a0 + 63) / 64 * 8);
        n = 0;
        for (auto& i : items) for (int k = 0; k < 2; k++)
            if ((i.events & (k ? 4 : 1)) && (i.revents & (k ? 0xC : 0x19))) { ((u64*)sets[k])[i.fd / 64] |= 1ull << (i.fd % 64); n++; }
        RET(n);
    }
    case 213: case 291: { // epoll_create, epoll_create1
        if (nr == 291 ? (a0 & 0xffffffff & ~02000000ull) != 0 : (i32)a0 <= 0) RET(-22);
        FdObj o;
        o.ep = std::make_shared<EpollSet>();
        o.guest_path = "anon_inode:[eventpoll]";
        o.cloexec = nr == 291 && (a0 & 02000000);
        std::lock_guard<std::mutex> lk(g_fd_mu);
        RET(alloc_fd_locked(std::move(o)));
    }
    case 233: { // epoll_ctl(epfd, op, fd, event); struct epoll_event is packed
        std::lock_guard<std::mutex> lk(g_fd_mu);
        int fd = (int)a2;
        if (!g_fds.count(fd)) RET(-9);
        bool have = ep->watch.count(fd) != 0;
        if (a1 == 2) { if (!have) RET(-2); ep->watch.erase(fd); RET(0); }
        if (a1 == 1 && have) RET(-17);
        if (a1 == 3 && !have) RET(-2);
        u64 data;
        memcpy(&data, (void*)(a3 + 4), 8);
        Watch w{*(u32*)a3, data};
        if (w.events & EPOLLET_) {
            FdObj& o = g_fds[fd];
            if (!o.edge) {
                o.edge = std::make_shared<EdgeGen>();
                for (auto& kv : g_fds) if ((o.net && kv.second.net == o.net) || (o.ev && kv.second.ev == o.ev)) kv.second.edge = o.edge; // its duplicates
            }
            w.gen = o.edge;
            g_edges = true;
        }
        ep->watch[fd] = w;
        if (g_edges) { g_edge_seq++; g_edge_waiters.wake(); }
        RET(0);
    }
    case 441: // epoll_pwait2: the time is a timespec
    case 232: case 281: { // epoll_wait, epoll_pwait
        i64 us = nr == 441 ? (a3 ? ts_us(a3) : -1) : (i32)a3 < 0 ? -1 : (i64)(i32)a3 * 1000;
        if ((i32)a2 <= 0) RET(-22);
        i64 end = us < 0 ? -1 : now_us() + us;
        struct Gen { u32 in, out; };
        for (bool look = true;; look = !look) { // a look at everything, then a wait for what is new
            std::vector<PollItem> items;
            std::vector<Gen> gens;
            u32 seq = g_edge_seq;
            bool edges = false;
            {
                std::lock_guard<std::mutex> lk(g_fd_mu); // read afresh: other threads may change the set
                for (auto& kv : ep->watch) {
                    Watch& w = kv.second;
                    if (w.events == ONESHOT_) continue;
                    int want = (int)(w.events & 0x2005);
                    Gen g{};
                    if (w.gen) {
                        edges = true;
                        g = {w.gen->in, w.gen->out};
                        if (!look && g.in == w.in && g.out == w.out) {
                            want &= ~w.seen;
                            if (w.seen & (POLLERR_ | POLLHUP_)) continue;
                        }
                    }
                    items.push_back({kv.first, want, 0});
                    gens.push_back(g);
                }
            }
            i64 left = end < 0 ? -1 : std::max<i64>(end - now_us(), 0);
            if (poll_round(items, look ? 0 : left, edges && !look ? &seq : nullptr) || edges) {
                int n = 0;
                std::lock_guard<std::mutex> lk(g_fd_mu);
                for (size_t k = 0; k < items.size(); k++) {
                    PollItem& i = items[k];
                    auto it = ep->watch.find(i.fd);
                    if (it == ep->watch.end() || it->second.events == ONESHOT_ || n >= (i32)a2) continue;
                    Watch& w = it->second;
                    if (w.gen) {
                        if (gens[k].in != w.in) { w.seen &= ~(u32)(POLLIN_ | POLLRDHUP_); w.in = gens[k].in; }
                        if (gens[k].out != w.out) { w.seen &= ~(u32)POLLOUT_; w.out = gens[k].out; }
                        w.seen &= (u32)i.revents | ~(u32)(i.events | POLLERR_ | POLLHUP_); // what has gone may come again
                        if (!((u32)i.revents & ~w.seen)) continue;
                        w.seen |= (u32)i.revents;
                    }
                    if (!i.revents) continue;
                    u8* e = (u8*)a1 + n++ * 12;
                    *(u32*)e = (u32)i.revents;
                    memcpy(e + 4, &w.data, 8);
                    if (w.events & ONESHOT_) w.events = ONESHOT_; // EPOLLONESHOT: off until re-armed
                }
                if (n) RET(n);
            }
            if (interrupted(c)) RET(-4);
            if (!left) RET(0);
            if (!look && !edges) look = true; // as before: go on waiting
        }
    }
    case 282: case 289: { // signalfd(fd or -1, set, 8), signalfd4(.., flags)
        if (a2 != 8) RET(-22);
        u64 set = *(const u64*)a1 & ~UNBLOCKABLE, fl = nr == 289 ? a3 : 0;
        if (fl & ~02004000ull) RET(-22);
        std::lock_guard<std::mutex> lk(g_fd_mu);
        if ((int)a0 != -1) {
            auto it = g_fds.find((int)a0);
            if (it == g_fds.end()) RET(-9);
            if (!it->second.signals) RET(-22);
            *it->second.signals = set;
            wake_watcher(); // someone may wait with the set that it had
            RET((int)a0);
        }
        FdObj o;
        o.signals = std::make_shared<std::atomic<u64>>(set);
        o.nonblock = (fl & 04000) != 0;
        o.cloexec = (fl & 02000000) != 0;
        o.guest_path = "anon_inode:[signalfd]";
        RET(alloc_fd_locked(std::move(o)));
    }
    case 283: { // timerfd_create
        if ((a1 & 0xffffffff & ~02004000ull) || (a0 != 0 && a0 != 1 && a0 != 7 && a0 != 8 && a0 != 9)) RET(-22);
        FdObj o;
        o.timer = std::make_shared<TimerFd>();
        o.timer->realtime = a0 == 0;
        o.nonblock = (a1 & 04000) != 0;
        o.cloexec = (a1 & 02000000) != 0;
        o.guest_path = "anon_inode:[timerfd]";
        std::lock_guard<std::mutex> lk(g_fd_mu);
        RET(alloc_fd_locked(std::move(o)));
    }
    case 286: case 287: { // timerfd_settime(fd, flags, new, old), timerfd_gettime(fd, cur)
        std::shared_ptr<TimerFd> t;
        {
            std::lock_guard<std::mutex> lk(g_fd_mu);
            auto it = g_fds.find((int)a0);
            if (it == g_fds.end()) RET(-9);
            t = it->second.timer;
        }
        if (!t) RET(-22);
        std::lock_guard<std::mutex> lk(t->mu);
        i64 now = now_us();
        if (i64* old = (i64*)(nr == 286 ? a3 : a1)) {
            i64 left = t->at ? std::max<i64>(t->at - now, 1) : 0;
            old[0] = t->every / 1000000; old[1] = t->every % 1000000 * 1000; old[2] = left / 1000000; old[3] = left % 1000000 * 1000;
        }
        if (nr == 286) {
            i64 first = ts_us(a2 + 16);
            t->every = ts_us(a2);
            if (first && (a1 & 1)) { i64 clock[2]; sys(c, 228, t->realtime ? 0 : 1, (u64)clock, 0, 0, 0, 0); first = std::max<i64>(first - ts_us((u64)clock), 1); }
            t->at = first ? now + first : 0;
            t->waiters.wake();
        }
        RET(0);
    }
    case 253: case 294: { // inotify_init, inotify_init1: Android gets one that never has news
        if (nr == 294 && (a0 & 0xffffffff & ~02004000ull)) RET(-22);
        if (!is_android()) return notify_sys(nr, a0, a1, a2, ret);
        int fd = add_net_fd(0, 16, true, nr == 294 ? a0 : 0);
        std::lock_guard<std::mutex> lk(g_fd_mu);
        g_fds[fd].net->silent = true;
        RET(fd);
    }
    case 254: { // inotify_add_watch
        if (!is_android()) return notify_sys(nr, a0, a1, a2, ret);
        std::string gp;
        if (long long e = at_path(-100, (const char*)a1, true, &gp)) RET(e);
        if (!path_exists(gp)) RET(-2);
        static std::atomic<int> next{0};
        RET(++next);
    }
    case 255: if (!is_android()) return notify_sys(nr, a0, a1, a2, ret); RET(0); // inotify_rm_watch
    case 284: case 290: { // eventfd, eventfd2
        if (nr == 290 && (a1 & 0xffffffff & ~02004001ull)) RET(-22); // Chromium asks with wrong ones, to see whether there is this call
        FdObj o;
        o.ev = std::make_shared<EventFd>();
        o.ev->count = (u32)a0;
        u64 fl = nr == 290 ? a1 : 0;
        o.ev->semaphore = (fl & 1) != 0;
        o.nonblock = (fl & 04000) != 0;
        o.cloexec = (fl & 02000000) != 0;
        o.acc = 2;
        o.guest_path = "anon_inode:[eventfd]";
        std::lock_guard<std::mutex> lk(g_fd_mu);
        RET(alloc_fd_locked(std::move(o)));
    }
    }
    return false;
#undef RET
}

// Before a fork: the child will hold our sockets as well.
static bool share_sockets(int child) {
    Bytes ids;
    {
        std::lock_guard<std::mutex> lk(g_fd_mu);
        std::set<NetSock*> seen;
        for (auto& kv : g_fds) if (NetSock* s = kv.second.net.get()) if (s->id && seen.insert(s).second) ids.insert(ids.end(), (u8*)&s->id, (u8*)&s->id + 4);
    }
    if (ids.empty()) return false;
    net_call({N_SHARE, 0, child}, {}, ids);
    return true;
}

// Name servers for the guest: Windows' own, unless resolv.conf has something of the user's.
static void write_resolv_conf() {
    std::string gp = resolve_guest_path("/etc/resolv.conf"), path = guest_to_host(gp), head = "# Written by x86dbt from the Windows settings\n";
    if (GetFileAttributesA(guest_to_host("/etc/apt").c_str()) == INVALID_FILE_ATTRIBUTES) return; // Android
    std::ifstream f(path, std::ios::binary);
    std::string old((std::istreambuf_iterator<char>(f)), {});
    f.close();
    if (!old.empty() && old.compare(0, head.size(), head) != 0) return;
    ULONG n = 0;
    GetNetworkParams(nullptr, &n);
    Bytes buf(n + 1);
    auto* fi = (FIXED_INFO*)buf.data();
    std::string text = head;
    if (GetNetworkParams(fi, &n) == ERROR_SUCCESS)
        for (IP_ADDR_STRING* a = &fi->DnsServerList; a; a = a->Next)
            if (a->IpAddress.String[0]) text += "nameserver " + std::string(a->IpAddress.String) + "\n";
    if (text != old) std::ofstream(path, std::ios::binary) << text;
}

// Opens /dev/ptmx (n < 0) or /dev/pts/<n>. `noctty`: O_NOCTTY.
static bool is_event(const NetSock& s) { return s.family == EVENT_FAMILY; }
static bool is_fifo(const NetSock& s) { return s.family > FIFO_FAMILY && s.family < PTY_FAMILY; }
// The named pipe whose file h is. To open one end takes until somebody opens the other.
static long long fifo_open_guest(HANDLE h, u32 acc, bool nonblock, FdObj* o) {
    BY_HANDLE_FILE_INFORMATION bi;
    if (!GetFileInformationByHandle(h, &bi)) return win_errno();
    Bytes key((u8*)&bi.dwVolumeSerialNumber, (u8*)&bi.dwVolumeSerialNumber + 4);
    key.insert(key.end(), (u8*)&bi.nFileIndexHigh, (u8*)&bi.nFileIndexHigh + 8);
    int how = acc == 0 ? 1 : acc == 1 ? 2 : 3;
    long long id = net_call({N_FIFO, 0, how}, key).ret;
    if (id < 0) return id;
    auto s = std::make_shared<NetSock>();
    s->id = (int)id;
    s->family = FIFO_FAMILY + how;
    if (how != 3 && !(how == 1 && nonblock)) for (Ctx* c = cur_ctx(); !net_call({N_FIFO, s->id}).ret;) {
        if (nonblock) return -6;
        if (interrupted(c)) { if (net_call({N_FIFO, s->id}).ret) break; return -4; } // its end may be the signal
        Sleep(1);
    }
    o->net = s;
    return 0;
}
static long long pty_open(int n, bool noctty, FdObj* o) {
    NetRep r = net_call({N_PTY, 0, n});
    if (r.ret < 0) return r.ret;
    bool master = n < 0;
    if (master) n = (int)r.extra;
    o->net = std::make_shared<NetSock>();
    o->net->id = (int)r.ret;
    o->net->family = PTY_FAMILY + 2 * n + !master;
    std::string file = "/dev/pts/" + std::to_string(n);
    if (master) { // a file has its name, owner and mode
        CreateDirectoryA(guest_to_host("/dev/pts").c_str(), nullptr);
        HANDLE f = CreateFileA(guest_to_host(file).c_str(), GENERIC_READ | GENERIC_WRITE, 7, nullptr, CREATE_ALWAYS, 0, nullptr);
        if (f != INVALID_HANDLE_VALUE) { set_mode_new(f, 0100600); CloseHandle(f); }
    } else if (!noctty && g_me->sid == (i32)g_pid && !g_me->ctty && !net_call({N_PTY, o->net->id, 0x540E, g_me->sid}).ret) {
        g_me->ctty = n + 1;
        g_sh->pty_pgrp[n] = g_me->pgid;
    }
    return 0;
}

static long long pty_ioctl_guest(const std::shared_ptr<NetSock>& s, u32 op, u64 arg) {
    int n = (s->family - PTY_FAMILY) / 2, slave = s->family & 1;
    Bytes in, out;
    switch (op) {
    case 0x5409: case 0x540A: case 0x5425: case 0x540C: case 0x540D: case 0x5437: return 0; // TCSBRK, TCXONC, TCSBRKP, TIOCEXCL, TIOCNXCL, TIOCVHANGUP
    case 0x540F: if (slave && g_me->ctty != n + 1) return -25; *(i32*)arg = g_sh->pty_pgrp[n]; return 0;
    case 0x5410: if (g_me->ctty != n + 1) return -25; g_sh->pty_pgrp[n] = *(i32*)arg; return 0;
    case 0x540E: {
        if (g_me->ctty == n + 1) return 0;
        if (g_me->sid != (i32)g_pid || g_me->ctty) return -1;
        long long e = net_call({N_PTY, s->id, op, g_me->sid}).ret;
        if (!e) { g_me->ctty = n + 1; g_sh->pty_pgrp[n] = g_me->pgid; }
        return e;
    }
    case 0x5422: if (g_me->ctty != n + 1) return -25; g_me->ctty = 0; return 0; // TIOCNOTTY
    case 0x5441: { // TIOCGPTPEER: the slave, whatever its name is here
        FdObj o;
        o.guest_path = "/dev/pts/" + std::to_string(n);
        o.acc = (u32)arg & 3;
        o.nonblock = (arg & 04000) != 0;
        o.cloexec = (arg & 02000000) != 0;
        if (long long e = pty_open(n, (arg & 0400) != 0, &o)) return e;
        std::lock_guard<std::mutex> lk(g_fd_mu);
        return alloc_fd_locked(std::move(o));
    }
    case 0x5402: case 0x5403: case 0x5404: in = guest_bytes(arg, 36); break;
    case 0x5414: in = guest_bytes(arg, 8); break;
    case 0x40045431: in = guest_bytes(arg, 4); break;
    }
    long long e = net_call({N_PTY, s->id, (i64)op, (i64)(op == 0x540B ? arg : 0)}, {}, in, nullptr, &out).ret;
    if (!e && !out.empty()) memcpy((void*)arg, out.data(), out.size());
    return e;
}

static int poll_now(int fd, int events) {
    std::vector<PollItem> one{{fd, events, 0}};
    poll_round(one, 0);
    return one[0].revents;
}
