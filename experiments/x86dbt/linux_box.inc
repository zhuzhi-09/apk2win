// Where Android is in the network. Included by linux_net.inc; all of this is in the first process of the session.
//
// shared: its sockets are Windows' own. Every port is there only once, for both.
// nat:    it has an address of its own that nobody else knows (10.0.2.15), and Windows is 10.0.2.2, as in virtual
//         machines. Windows reaches what listens there at 127.77.0.2; other machines do not.
// bridge: it has another address of the network card, given to it by network.ps1. The local network sees a machine
//         of its own there.
// In the last two its 127.0.0.1 is not that of Windows. There is no second network stack: Windows still makes the
// connections and decides which way they go. Only addresses are exchanged, here, where they pass.

enum { BOX_SHARED, BOX_NAT, BOX_BRIDGE };
static struct { int mode = BOX_SHARED; u32 lo = 0, eth = 0, guest = 0, gateway = 0; } g_box; // addresses in network order; lo, eth: in Windows
static bool box_is_nat() { return g_box.mode == BOX_NAT; }
static u32 netmask(u32 prefix);
static std::string beside_exe(const char* name);
static u32 ip4(u32 a, u32 b, u32 c, u32 d) { return a | b << 8 | c << 16 | d << 24; }
static bool ip_loop(u32 a) { return (a & 0xFF) == 127; }

// The IPv4 address in one of either kind, or null: then it stays as it is. ::1 and :: count, too.
struct BoxAddr { u32* ip = nullptr; u16* port = nullptr; };
static BoxAddr box_addr(Bytes& a) {
    if (a.size() >= sizeof(sockaddr_in) && *(u16*)a.data() == AF_INET) return {(u32*)&((sockaddr_in*)a.data())->sin_addr.s_addr, &((sockaddr_in*)a.data())->sin_port};
    if (a.size() < sizeof(sockaddr_in6) || *(u16*)a.data() != AF_INET6) return {};
    auto* s = (sockaddr_in6*)a.data();
    u32* w = (u32*)&s->sin6_addr;
    if (!w[0] && !w[1] && !w[2] && (!w[3] || w[3] == htonl(1))) { w[2] = htonl(0xFFFF); if (w[3]) w[3] = ip4(127, 0, 0, 1); }
    if (w[0] || w[1] || w[2] != htonl(0xFFFF)) return {};
    return {w + 3, &s->sin6_port};
}
static void box_any(Bytes& a) { // the wildcard address of IPv6 is that of both kinds again
    if (a.size() < sizeof(sockaddr_in6) || *(u16*)a.data() != AF_INET6) return;
    u32* w = (u32*)&((sockaddr_in6*)a.data())->sin6_addr;
    if (!w[0] && !w[1] && w[2] == htonl(0xFFFF) && !w[3]) w[2] = 0;
}
static Bytes box_name(SOCKET s) {
    Bytes a(sizeof(sockaddr_storage));
    int n = (int)a.size();
    if (getsockname(s, (sockaddr*)a.data(), &n)) n = 0;
    a.resize(n);
    return a;
}
// One of ours that has this port, under g_net_mu. at: 1 on the loopback address, 2 on the other one; 3: either
static std::shared_ptr<HostSock> box_find(bool dgram, u16 port, int at) {
    std::shared_ptr<HostSock> any;
    for (auto& i : g_socks) {
        HostSock& h = *i.second;
        if (h.box_port != port || h.dgram != dgram || !port || (!dgram && !h.listening)) continue;
        if (h.box_at == at || (at == 3 && h.box_at)) return i.second;
        if (h.box_at == 3) any = i.second; // it takes both
    }
    return any;
}

// bind: false: Windows has said no, see WSAGetLastError.
static bool box_bind(HostSock& h, Bytes a) {
    BoxAddr b = box_addr(a);
    if (!b.ip) return !bind(h.s, (sockaddr*)a.data(), (int)a.size());
    int at = ip_loop(*b.ip) ? 1 : !*b.ip ? 3 : 2;
    u16 port = *b.port;
    if (port && !(h.dgram && h.box_reuse)) { // what Windows would not notice
        std::lock_guard<std::mutex> lk(g_net_mu);
        for (int k : {1, 2}) if ((at & k) && box_find(h.dgram, port, k)) { WSASetLastError(WSAEADDRINUSE); return false; }
    }
    if (at == 3 && !port && !h.dgram) { h.box_at = 3; h.box_later = true; return true; } // whether it will listen or connect is not known yet
    if (at == 1) *b.ip = g_box.lo;
    else if (g_box.mode == BOX_BRIDGE) { if (at == 2 || port) *b.ip = g_box.eth; }
    else if (h.dgram) { *b.ip = 0; *b.port = 0; } // like a router: some port of Windows stands for it
    else *b.ip = g_box.eth;
    box_any(a);
    if (bind(h.s, (sockaddr*)a.data(), (int)a.size())) return false;
    Bytes got = box_name(h.s);
    BoxAddr g = box_addr(got);
    h.box_port = port ? port : g.port ? *g.port : 0;
    h.box_at = at;
    return true;
}
static void box_listen(HostSock& h) { // before that
    if (h.box_at && !h.box_later) return;
    h.box_later = false;
    Bytes a(h.family == 10 ? sizeof(sockaddr_in6) : sizeof(sockaddr_in));
    *(u16*)a.data() = h.family == 10 ? AF_INET6 : AF_INET;
    BoxAddr b = box_addr(a);
    *b.ip = g_box.eth;
    if (bind(h.s, (sockaddr*)a.data(), (int)a.size())) return;
    Bytes got = box_name(h.s);
    if (BoxAddr g = box_addr(got); g.port) h.box_port = *g.port;
    h.box_at = 3;
}
// The address to connect or send to. False: nobody listens there.
static bool box_to(HostSock& h, Bytes& a) {
    BoxAddr b = box_addr(a);
    if (!b.ip) return true;
    bool loop = ip_loop(*b.ip) || !*b.ip;
    if (loop || *b.ip == g_box.guest) {
        std::shared_ptr<HostSock> to;
        { std::lock_guard<std::mutex> lk(g_net_mu); to = box_find(h.dgram, *b.port, loop ? 1 : 2); }
        if (!to) return false;
        Bytes n = box_name(to->s);
        BoxAddr t = box_addr(n);
        if (!t.ip) return false;
        *b.ip = *t.ip ? *t.ip : ip4(127, 0, 0, 1);
        *b.port = *t.port;
        if (!h.dgram && !h.box_at && loop && ip_loop(*b.ip)) { // so that the other side sees where it comes from
            Bytes from(a.size());
            *(u16*)from.data() = *(u16*)a.data();
            BoxAddr f = box_addr(from);
            *f.ip = g_box.lo;
            bind(h.s, (sockaddr*)from.data(), (int)from.size());
        }
        return true;
    }
    if (g_box.mode == BOX_NAT) { if (*b.ip == g_box.gateway) *b.ip = ip4(127, 0, 0, 1); return true; }
    u32 mask = netmask(g_net_prefix);
    if (!h.dgram && !h.box_at && ((*b.ip ^ g_box.eth) & mask) == 0) { // in the local network it is known by its own address
        Bytes from(a.size());
        *(u16*)from.data() = *(u16*)a.data();
        BoxAddr f = box_addr(from);
        *f.ip = g_box.eth;
        bind(h.s, (sockaddr*)from.data(), (int)from.size());
    }
    return true;
}
// Windows sends nothing from a loopback address to another one, nor back. So a datagram between two of ours, of which one
// has the one kind and one the other, goes through a second socket of the sender; box_from knows whose it is.
static SOCKET box_other(HostSock& h, Bytes& to) {
    if (g_box.mode != BOX_BRIDGE || !h.box_at) return INVALID_SOCKET;
    Bytes a = box_name(h.s);
    BoxAddr from = box_addr(a), t = box_addr(to);
    if (!from.ip || !t.ip || !*from.ip || ip_loop(*from.ip) == ip_loop(*t.ip) || (*t.ip != g_box.eth && *t.ip != g_box.lo)) return INVALID_SOCKET;
    std::lock_guard<std::mutex> lk(g_net_mu);
    if (h.box_via == INVALID_SOCKET) {
        SOCKET s = new_socket(h.family == 10 ? AF_INET6 : AF_INET, SOCK_DGRAM, 0);
        int zero = 0;
        if (h.family == 10) setsockopt(s, IPPROTO_IPV6, IPV6_V6ONLY, (char*)&zero, sizeof zero);
        *from.ip = *t.ip;
        *from.port = 0;
        if (bind(s, (sockaddr*)a.data(), (int)a.size())) { closesocket(s); return INVALID_SOCKET; }
        h.box_via = s;
    }
    return h.box_via;
}
// An address of Windows as Android knows it. peer: of the other side, else of this one
static void box_from(const HostSock& h, bool peer, Bytes& a) {
    BoxAddr b = box_addr(a);
    if (!b.ip) return;
    if (!peer) {
        if (h.box_at == 3) *b.ip = 0;
        else if (*b.ip == g_box.lo) *b.ip = ip4(127, 0, 0, 1);
        else if (*b.ip) *b.ip = g_box.guest;
        if (h.box_port) *b.port = h.box_port;
        box_any(a);
        return;
    }
    if (*b.ip == g_box.lo && !h.dgram) { *b.ip = ip4(127, 0, 0, 1); return; }
    if (h.dgram && (ip_loop(*b.ip) || *b.ip == g_box.eth)) { // from one of ours?
        std::lock_guard<std::mutex> lk(g_net_mu);
        for (auto& i : g_socks) {
            HostSock& o = *i.second;
            if (!o.dgram || (o.family != 2 && o.family != 10)) continue;
            Bytes n = box_name(o.s);
            BoxAddr t = box_addr(n);
            if (!t.ip || *t.port != *b.port) {
                if (o.box_via == INVALID_SOCKET) continue;
                n = box_name(o.box_via);
                t = box_addr(n);
                if (!t.ip || *t.port != *b.port) continue;
            }
            *b.ip = o.box_at == 2 ? g_box.guest : ip4(127, 0, 0, 1);
            if (o.box_port) *b.port = o.box_port;
            return;
        }
    }
    if (g_box.mode == BOX_NAT && ip_loop(*b.ip)) *b.ip = *b.ip == g_box.eth ? g_box.guest : g_box.gateway;
}

static u32 multicast_ip() { return g_box.mode == BOX_SHARED ? g_net_ip : g_box.mode == BOX_BRIDGE ? g_box.eth : 0; } // the interface for it, in Windows
// How it is to be: X86DBT_NET, or for Android the file "network" beside dbt.exe: "shared", "nat", "bridge <address>".
static void box_start(bool android, const std::vector<u32>& own) { // own: the addresses that Windows has
    std::string how;
    if (const char* e = getenv("X86DBT_NET")) how = e;
    else if (android) std::getline(std::ifstream(beside_exe("network")), how);
    while (!how.empty() && isspace((u8)how.back())) how.pop_back();
    if (how.empty() || how == "shared") return;
    if (how == "nat") {
        g_box = {BOX_NAT, ip4(127, 77, 0, 1), ip4(127, 77, 0, 2), ip4(10, 0, 2, 15), ip4(10, 0, 2, 2)};
        g_net_ip = g_box.guest;
        g_net_prefix = 24;
        return;
    }
    in_addr a{};
    if (how.compare(0, 7, "bridge ") || inet_pton(AF_INET, how.c_str() + 7, &a) != 1) { fprintf(stderr, "[net] unknown: %s\n", how.c_str()); return; }
    if (std::find(own.begin(), own.end(), a.s_addr) == own.end()) { fprintf(stderr, "[net] Windows does not have the address %s, see network.ps1; Android shares that of Windows\n", how.c_str() + 7); return; }
    g_box = {BOX_BRIDGE, ip4(127, 77, 0, 1), a.s_addr, a.s_addr, 0};
    g_net_ip = a.s_addr;
}
