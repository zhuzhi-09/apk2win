// Pseudo terminals: /dev/ptmx and /dev/pts/<n>. Included by linux_net.inc.
//
// Both ends live in the first process of the session, as host sockets of a kind of their own (HostSock::pty):
// so they are counted, waited for, inherited and passed on as sockets are. The data is not in the socket, but
// here. That one is connected to itself and holds a byte while its end has something to read, for wait_sockets.
// What the terminal is to whom, and the job control, is up to the processes: ProcSlot::ctty, Shared::pty_pgrp.
// In a process a descriptor of an end has a NetSock of family PTY_FAMILY + 2 * n, and 1 more for the slave.

static const int PTY_FAMILY = 1000;
struct Pty {
    std::mutex mu;
    int n = 0, master = 0, slave = 0;  // number, ids of the ends
    std::weak_ptr<HostSock> end[2];
    bool armed[2] = {};                // the byte is there
    bool opened = false, slave_open = false, gone = false; // has the slave ever been open, is it; the master is closed
    u32 locked = 0;
    std::deque<u8> out;                // to the master
    std::deque<u16> in;                // to the slave; END is the end of file
    std::vector<u8> edit;              // the line being typed
    u8 termios[36] = {};
    u16 size[4] = {24, 80, 0, 0};
    int sid = 0;                       // of the session it controls
    static const u16 END = 0x100;
    static const size_t ROOM = 1 << 16;

    u32& flags(int i) { return ((u32*)termios)[i]; } // 0 iflag, 1 oflag, 2 cflag, 3 lflag
    u8 cc(int i) { return termios[17 + i]; }
    bool canon() { return (flags(3) & 2) != 0; }
    bool readable(int e) { return e ? !in.empty() || gone : !out.empty() || (opened && !slave_open); }
    void signal(int sig) { if (int g = g_sh->pty_pgrp[n]) signal_group(g, sig); }
    void arm() {
        for (int e = 0; e < 2; e++) {
            auto h = end[e].lock();
            char b = 0;
            if (!h || readable(e) == armed[e]) continue;
            if (!armed[e]) send(h->s, &b, 1, 0);
            else for (int i = 0; i < 1000 && recv(h->s, &b, 1, 0) < 0 && WSAGetLastError() == WSAEWOULDBLOCK; i++) Sleep(0);
            armed[e] = !armed[e];
        }
    }
    void put(u8 b) { // as output of the slave
        if (b == '\n' && (flags(1) & 5) == 5) out.push_back('\r'); // OPOST, ONLCR
        out.push_back(b);
    }
    void echo(u8 b) {
        if (!(flags(3) & 8) || out.size() > ROOM) return;
        if ((b < 32 || b == 127) && b != '\n' && b != '\t' && (flags(3) & 0x200)) { put('^'); put(b ^ 64); } // ECHOCTL
        else put(b);
    }
    void rub_out() { // the last character of the line
        if (edit.empty()) return;
        u8 b = edit.back();
        if (flags(0) & 0x4000) while (edit.size() > 1 && (edit.back() & 0xC0) == 0x80) edit.pop_back(); // IUTF8
        edit.pop_back();
        if ((flags(3) & 0x18) == 0x18) for (int i = b < 32 && b != '\t' && (flags(3) & 0x200) ? 2 : 1; i--;) for (char x : {'\b', ' ', '\b'}) put(x);
    }
    void type(u8 b) { // somebody typed this
        if (b == '\r') { if (flags(0) & 0x80) return; if (flags(0) & 0x100) b = '\n'; } // IGNCR, ICRNL
        else if (b == '\n' && (flags(0) & 0x40)) b = '\r';
        auto is = [&](int i) { return cc(i) && b == cc(i); };
        if (flags(3) & 1) { // ISIG
            if (int sig = is(0) ? 2 : is(1) ? 3 : is(10) ? 20 : 0) {
                if (!(flags(3) & 0x80)) { in.clear(); edit.clear(); out.clear(); }
                echo(b);
                signal(sig);
                return;
            }
        }
        if ((flags(0) & 0x400) && (is(8) || is(9))) return; // IXON: nothing is held up here
        if (!canon()) { echo(b); in.push_back(b); return; }
        if (is(2)) return rub_out();
        if (is(3)) { while (!edit.empty()) rub_out(); return; }
        if (is(14)) {
            while (!edit.empty() && edit.back() == ' ') rub_out();
            while (!edit.empty() && edit.back() != ' ') rub_out();
            return;
        }
        bool eof = is(4);
        if (!eof) { if (edit.size() >= 4095 && b != '\n') return; echo(b); edit.push_back(b); }
        if (!eof && b != '\n' && !is(11) && !is(16)) return;
        in.insert(in.end(), edit.begin(), edit.end());
        if (eof) in.push_back(END);
        edit.clear();
    }
};
static std::map<int, std::shared_ptr<Pty>> g_ptys; // by number; under g_net_mu

static int pty_end(const HostSock& h) { return h.family & 1; }

static int pty_poll(const HostSock& h, int events) {
    Pty& t = *h.pty;
    int e = pty_end(h), r = 0;
    std::lock_guard<std::mutex> lk(t.mu);
    if (e ? !t.in.empty() || t.gone : !t.out.empty()) r |= POLLIN_;
    if ((e ? t.out.size() : t.in.size()) < Pty::ROOM) r |= POLLOUT_;
    if (e ? t.gone : t.opened && !t.slave_open) r |= POLLHUP_;
    if (e && t.gone) r |= POLLERR_;
    return r & (events | POLLERR_ | POLLHUP_);
}

static i64 pty_write(const HostSock& h, const Bytes& d) {
    Pty& t = *h.pty;
    int e = pty_end(h);
    std::lock_guard<std::mutex> lk(t.mu);
    if (e && t.gone) return -5;
    size_t have = e ? t.out.size() : t.in.size(), k = std::min(d.size(), Pty::ROOM - std::min(have, Pty::ROOM));
    if (!k && !d.empty()) return -11;
    for (size_t i = 0; i < k; i++) if (e) t.put(d[i]); else t.type(d[i]);
    t.arm();
    return (i64)k;
}

// *extra: 256 * tenths of a second after which the read ends without anything (VTIME).
static i64 pty_read(const HostSock& h, size_t len, Bytes* d, i64* extra) {
    Pty& t = *h.pty;
    std::lock_guard<std::mutex> lk(t.mu);
    d->clear();
    if (!pty_end(h)) {
        if (t.out.empty()) return t.opened && !t.slave_open ? -5 : -11;
        size_t k = std::min(len, t.out.size());
        d->assign(t.out.begin(), t.out.begin() + k);
        t.out.erase(t.out.begin(), t.out.begin() + k);
    } else {
        if (t.in.empty()) {
            if (t.gone) return 0;
            if (!t.canon() && !t.cc(6)) { if (!t.cc(5)) return 0; *extra = (i64)t.cc(5) << 8; }
            return -11;
        }
        while (d->size() < len && !t.in.empty()) {
            u16 b = t.in.front();
            if (b == Pty::END && !d->empty() && !t.canon()) break;
            t.in.pop_front();
            if (b == Pty::END) break;
            d->push_back((u8)b);
            if (t.canon() && (b == '\n' || (t.cc(11) && b == t.cc(11)))) { // the end of file after a line that has one is for the next read
                break;
            }
        }
    }
    t.arm();
    return (i64)d->size();
}

static int add_sock(SOCKET s, int family, bool dgram, int pid);
static SOCKET self_socket() { // connected to itself
    sockaddr_in a{};
    a.sin_family = AF_INET;
    a.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    int n = sizeof a;
    SOCKET s = new_socket(AF_INET, SOCK_DGRAM, 0);
    if (!bind(s, (sockaddr*)&a, sizeof a) && !getsockname(s, (sockaddr*)&a, &n) && !connect(s, (sockaddr*)&a, sizeof a)) return s;
    closesocket(s);
    return INVALID_SOCKET;
}
static i64 pty_new(int pid, i64* number) {
    auto t = std::make_shared<Pty>();
    {
        std::lock_guard<std::mutex> lk(g_net_mu);
        while (g_ptys.count(t->n)) t->n++;
        if (t->n >= MAX_PTYS) return -28;
        g_ptys[t->n] = t;
    }
    g_sh->pty_pgrp[t->n] = 0;
    t->flags(0) = 0x0500; t->flags(1) = 0x0005; t->flags(2) = 0x00BF; t->flags(3) = 0x8A3B;
    static const u8 cc[19] = {3, 28, 127, 21, 4, 0, 1, 0, 17, 19, 26, 0, 18, 15, 23, 22, 0, 0, 0};
    memcpy(t->termios + 17, cc, sizeof cc);
    int id[2];
    for (int e = 0; e < 2; e++) {
        SOCKET s = self_socket();
        if (s == INVALID_SOCKET) {
            std::lock_guard<std::mutex> lk(g_net_mu);
            if (e) drop_ref_locked(id[0]);
            g_ptys.erase(t->n);
            return -105;
        }
        id[e] = add_sock(s, PTY_FAMILY + 2 * t->n + e, false, e ? 0 : pid); // the slave is the pty's own, until somebody opens it
    }
    std::lock_guard<std::mutex> lk(g_net_mu);
    for (int e = 0; e < 2; e++) { g_socks[id[e]]->pty = t; t->end[e] = g_socks[id[e]]; }
    t->master = id[0];
    t->slave = id[1];
    *number = t->n;
    return id[0];
}

// Somebody has closed an end; `refs` are left. Under g_net_mu.
static void pty_closed_locked(HostSock& h, int refs) {
    std::shared_ptr<Pty> t = h.pty;
    if (pty_end(h)) {
        if (refs != 1) return; // the pty's own
        std::lock_guard<std::mutex> lk(t->mu);
        t->slave_open = false;
        t->arm();
    } else if (!refs) {
        {
            std::lock_guard<std::mutex> lk(t->mu);
            t->gone = true;
            t->signal(1);
            t->signal(18);
            t->arm();
        }
        g_ptys.erase(t->n);
        DeleteFileA(guest_to_host("/dev/pts/" + std::to_string(t->n)).c_str());
        drop_ref_locked(t->slave);
    }
}

static i64 pty_open_slave(int pid, int n) {
    std::lock_guard<std::mutex> lk(g_net_mu);
    auto it = g_ptys.find(n);
    if (it == g_ptys.end()) return -2;
    Pty& t = *it->second;
    std::lock_guard<std::mutex> own(t.mu);
    if (t.locked) return -5;
    g_socks[t.slave]->refs++;
    g_sock_owners[pid].insert(t.slave);
    t.opened = t.slave_open = true;
    t.arm();
    return t.slave;
}

// The ioctls that are the same for both ends. a: the request, b: its number if it is one.
static i64 pty_ioctl(const HostSock& h, u32 op, i64 b, const Bytes& data, Bytes* out) {
    Pty& t = *h.pty;
    std::lock_guard<std::mutex> lk(t.mu);
    auto give = [&](const void* p, size_t n) { out->assign((const u8*)p, (const u8*)p + n); return (i64)0; };
    u32 n = (u32)t.n;
    switch (op) {
    case 0x5401: return give(t.termios, 36);
    case 0x5402: case 0x5403: case 0x5404: { // TCSETS, TCSETSW, TCSETSF
        if (data.size() < 36) return -14;
        bool was = t.canon();
        if (op == 0x5404) { t.in.clear(); t.edit.clear(); }
        memcpy(t.termios, data.data(), 36);
        if (was && !t.canon()) { t.in.insert(t.in.end(), t.edit.begin(), t.edit.end()); t.edit.clear(); }
        t.arm();
        return 0;
    }
    case 0x540B: // TCFLSH: input, output, both
        if (b != 1) { t.in.clear(); t.edit.clear(); }
        if (b != 0) t.out.clear();
        t.arm();
        return 0;
    case 0x5413: return give(t.size, 8);
    case 0x5414:
        if (data.size() < 8) return -14;
        if (!memcmp(t.size, data.data(), 8)) return 0;
        memcpy(t.size, data.data(), 8);
        t.signal(28);
        return 0;
    case 0x80045430: return give(&n, 4); // TIOCGPTN
    case 0x40045431: if (data.size() >= 4) t.locked = *(const u32*)data.data(); return 0; // TIOCSPTLCK
    case 0x80045439: return give(&t.locked, 4);
    case 0x540E: // TIOCSCTTY, with the session
        if (t.sid && t.sid != (int)b && find_proc(t.sid)) return -1;
        t.sid = (int)b;
        return 0;
    case 0x5429: if (!t.sid) return -25; return give(&t.sid, 4); // TIOCGSID
    case 0x541B: case 0x5411: { u32 k = (u32)((pty_end(h) != 0) == (op == 0x541B) ? t.in.size() : t.out.size()); return give(&k, 4); } // FIONREAD, TIOCOUTQ
    }
    return -25;
}
