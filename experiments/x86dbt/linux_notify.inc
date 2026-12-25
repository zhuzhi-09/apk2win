// inotify, for everything but Android (which gets one that never has news, see linux_net.inc). Included by linux_net.inc.
//
// Windows tells of changes in a directory to whoever has it open, but a directory cannot be renamed while something below
// it is open. So there is one handle, of the root directory, for all that is below; a thread of the process reads it and
// gives each change to the watches of its path. It also sees what other processes do, and programs of Windows.
//
// What differs from Linux:
//  - Windows does not tell when a file is opened, read or closed. IN_CLOSE_WRITE comes when a new or changed file has been
//    left alone for CLOSE_QUIET ms; IN_OPEN, IN_ACCESS and IN_CLOSE_NOWRITE never come.
//  - IN_ATTRIB comes only when a watched file is deleted. A new time (touch) is IN_MODIFY.
//  - Symbolic links are not files here: making or deleting one is not noticed.
//  - After a fork both processes have the news, each for itself. In Linux whoever reads first takes it from the other.
enum : u32 {
    IN_MODIFY_ = 2, IN_ATTRIB_ = 4, IN_CLOSE_WRITE_ = 8, IN_MOVED_FROM_ = 0x40, IN_MOVED_TO_ = 0x80, IN_CREATE_ = 0x100, IN_DELETE_ = 0x200,
    IN_DELETE_SELF_ = 0x400, IN_MOVE_SELF_ = 0x800, IN_Q_OVERFLOW_ = 0x4000, IN_IGNORED_ = 0x8000, IN_ONLYDIR_ = 0x01000000, IN_DONT_FOLLOW_ = 0x02000000,
    IN_MASK_CREATE_ = 0x10000000, IN_MASK_ADD_ = 0x20000000, IN_ISDIR_ = 0x40000000, IN_ONESHOT_ = 0x80000000
};
static const i64 CLOSE_QUIET = 100;
struct Inotify {
    struct Watch { int wd; u32 mask; };
    struct Event { int wd; u32 mask, cookie; std::string name; size_t size() const { return 16 + (name.empty() ? 0 : (name.size() + 16) & ~15ull); } };
    std::unordered_map<std::string, Watch> watches; // by path
    std::deque<Event> events;
    int next = 0;
    Waiters waiters;
    void put(int wd, u32 mask, u32 cookie, const std::string& name) {
        if (!events.empty()) if (const Event& l = events.back(); l.wd == wd && l.mask == mask && l.cookie == cookie && l.name == name) return; // as Linux does it
        if (events.size() > 16384) return;
        if (events.size() == 16384) events.push_back({-1, IN_Q_OVERFLOW_, 0, ""});
        else events.push_back({wd, mask, cookie, name});
        waiters.wake();
    }
};
static std::mutex g_notify_mu; // for all here
static struct {
    HANDLE thread = nullptr, ask = nullptr, done = nullptr; // ask: take what there is so far, and say `done`
    bool works = false;
    std::vector<std::weak_ptr<Inotify>> all;
    std::map<std::string, i64> written; // since when a file has not been changed, for IN_CLOSE_WRITE
    u32 cookie = 0;
    struct { std::string path; bool dir = false; i64 id = 0, at = 0; } lost; // Windows tells of a move to another directory as an end and a beginning
} g_notify;
static std::mutex g_notify_ask_mu; // one asks at a time

// Whether someone waits for IN_CLOSE_WRITE of this file; asked when it changes, so that what was before a watch is not told of.
static bool notify_wants_close(const std::string& path);
template <class F> static void each_inotify(F f) { // g_notify_mu held
    auto& v = g_notify.all;
    for (size_t i = 0; i < v.size();) if (auto n = v[i].lock()) { f(*n); i++; } else v.erase(v.begin() + i);
}
static void notify_at(const std::string& path, u32 what, u32 cookie, const std::string& name) {
    each_inotify([&](Inotify& n) {
        auto w = n.watches.find(path);
        if (w == n.watches.end() || !(w->second.mask & what & 0xFFF)) return;
        n.put(w->second.wd, what, cookie, name);
        if (w->second.mask & IN_ONESHOT_) { n.put(w->second.wd, IN_IGNORED_, 0, ""); n.watches.erase(w); }
    });
}
static void notify_both(const std::string& path, u32 what, u32 cookie = 0) { // for the directory that it is in
    size_t s = path.rfind('/');
    notify_at(s ? path.substr(0, s) : "/", what, cookie, path.substr(s + 1));
}
static bool notify_wants_close(const std::string& path) {
    bool yes = false;
    std::string in = path.substr(0, std::max<size_t>(path.rfind('/'), 1));
    each_inotify([&](Inotify& n) { for (const std::string* p : {&path, (const std::string*)&in}) if (auto w = n.watches.find(*p); w != n.watches.end()) yes |= (w->second.mask & IN_CLOSE_WRITE_) != 0; });
    return yes;
}
static void notify_gone(const std::string& path, bool dir) {
    if (!dir) notify_at(path, IN_ATTRIB_, 0, "");
    notify_at(path, IN_DELETE_SELF_, 0, "");
    each_inotify([&](Inotify& n) { if (auto w = n.watches.find(path); w != n.watches.end()) { n.put(w->second.wd, IN_IGNORED_, 0, ""); n.watches.erase(w); } });
}
static void notify_moved(const std::string& from, const std::string& to, bool dir) {
    u32 cookie = ++g_notify.cookie, d = dir ? IN_ISDIR_ : 0;
    notify_both(from, IN_MOVED_FROM_ | d, cookie);
    notify_both(to, IN_MOVED_TO_ | d, cookie);
    notify_at(from, IN_MOVE_SELF_, 0, "");
    each_inotify([&](Inotify& n) { // a watch stays with its file
        std::vector<std::pair<std::string, Inotify::Watch>> moved;
        for (auto w = n.watches.begin(); w != n.watches.end();)
            if (w->first == from || (dir && w->first.size() > from.size() && w->first[from.size()] == '/' && !w->first.compare(0, from.size(), from))) { moved.push_back({to + w->first.substr(from.size()), w->second}); w = n.watches.erase(w); }
            else ++w;
        for (auto& m : moved) n.watches[m.first] = m.second;
    });
    if (auto w = g_notify.written.find(from); w != g_notify.written.end()) { g_notify.written[to] = w->second; g_notify.written.erase(from); }
}

struct ChangeInfo { // FILE_NOTIFY_EXTENDED_INFORMATION
    DWORD next, action;
    LARGE_INTEGER created, modified, changed, accessed, allocated, size;
    DWORD attributes, tag;
    LARGE_INTEGER id, parent;
    DWORD name_bytes;
    WCHAR name[1];
};
static void notify_lost() { // nothing came back under another name: it was deleted
    if (g_notify.lost.path.empty()) return;
    std::string s;
    s.swap(g_notify.lost.path);
    notify_gone(s, g_notify.lost.dir);
    notify_both(s, IN_DELETE_ | (g_notify.lost.dir ? IN_ISDIR_ : 0));
    g_notify.written.erase(s);
}
static const i64 LOST_FOR = 10000; // us
static void notify_read(const u8* p, DWORD n) {
    std::lock_guard<std::mutex> lk(g_notify_mu);
    if (!n) { each_inotify([](Inotify& i) { i.put(-1, IN_Q_OVERFLOW_, 0, ""); }); return; } // there was too much
    std::string from;
    for (;;) {
        auto* c = (const ChangeInfo*)p;
        std::string s(c->name_bytes * 2, 0);
        s.resize(WideCharToMultiByte(CP_UTF8, 0, c->name, c->name_bytes / 2, s.data(), (int)s.size(), nullptr, nullptr));
        std::replace(s.begin(), s.end(), '\\', '/');
        s = "/" + host_name_to_guest(s);
        bool dir = c->attributes & FILE_ATTRIBUTE_DIRECTORY;
        u32 d = dir ? IN_ISDIR_ : 0;
        if (c->action == FILE_ACTION_ADDED && !g_notify.lost.path.empty() && g_notify.lost.id == c->id.QuadPart) {
            std::string was;
            was.swap(g_notify.lost.path);
            notify_moved(was, s, dir);
            if (!c->next) break;
            p += c->next;
            continue;
        }
        if (c->action != FILE_ACTION_MODIFIED) notify_lost();
        switch (c->action) {
        case FILE_ACTION_ADDED: notify_both(s, IN_CREATE_ | d); if (!dir && notify_wants_close(s)) g_notify.written[s] = now_us(); break;
        case FILE_ACTION_REMOVED: g_notify.lost = {s, dir, c->id.QuadPart, now_us()}; break;
        case FILE_ACTION_MODIFIED: // of a directory: something in it, which is told of by itself
            if (dir) break;
            notify_both(s, IN_MODIFY_);
            notify_at(s, IN_MODIFY_, 0, "");
            if (notify_wants_close(s)) g_notify.written[s] = now_us();
            break;
        case FILE_ACTION_RENAMED_OLD_NAME: from = s; break;
        case FILE_ACTION_RENAMED_NEW_NAME: if (!from.empty()) notify_moved(from, s, dir); from.clear(); break;
        }
        if (!c->next) break;
        p += c->next;
    }
}
static DWORD notify_closed(bool all = false) { // tells of the files that are left alone now; ms until the next
    std::lock_guard<std::mutex> lk(g_notify_mu);
    i64 now = now_us(), left = -1;
    if (!g_notify.lost.path.empty()) {
        if (all || now >= g_notify.lost.at + LOST_FOR) notify_lost();
        else left = g_notify.lost.at + LOST_FOR - now;
    }
    for (auto w = g_notify.written.begin(); w != g_notify.written.end();) {
        i64 rest = w->second + CLOSE_QUIET * 1000 - now;
        if (rest > 0) { left = left < 0 ? rest : std::min(left, rest); ++w; continue; }
        notify_both(w->first, IN_CLOSE_WRITE_);
        notify_at(w->first, IN_CLOSE_WRITE_, 0, "");
        w = g_notify.written.erase(w);
    }
    return left < 0 ? INFINITE : (DWORD)(left / 1000 + 1);
}
static DWORD WINAPI notify_thread(void*) {
    static auto changes = (BOOL(WINAPI*)(HANDLE, void*, DWORD, BOOL, DWORD, DWORD*, OVERLAPPED*, void*, int))GetProcAddress(GetModuleHandleA("kernel32.dll"), "ReadDirectoryChangesExW");
    HANDLE ask = g_notify.ask, done = g_notify.done;
    HANDLE root = CreateFileW(std::filesystem::u8path(g_rootfs + "\\").c_str(), FILE_LIST_DIRECTORY, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, nullptr, OPEN_EXISTING, FILE_FLAG_BACKUP_SEMANTICS | FILE_FLAG_OVERLAPPED, nullptr);
    const DWORD SIZE = 256 << 10;
    u8* two = (u8*)VirtualAlloc(nullptr, SIZE * 2, MEM_COMMIT | MEM_RESERVE, PAGE_READWRITE);
    OVERLAPPED io{};
    io.hEvent = CreateEventA(nullptr, TRUE, FALSE, nullptr);
    int which = 0;
    auto arm = [&] {
        ResetEvent(io.hEvent);
        return changes && changes(root, two + which * SIZE, SIZE, TRUE, FILE_NOTIFY_CHANGE_FILE_NAME | FILE_NOTIFY_CHANGE_DIR_NAME | FILE_NOTIFY_CHANGE_SIZE | FILE_NOTIFY_CHANGE_LAST_WRITE, nullptr, &io, nullptr, 2 /* ReadDirectoryNotifyExtendedInformation */);
    };
    bool works = root != INVALID_HANDLE_VALUE && two && arm();
    if (!works) fprintf(stderr, "[dbt] no news of changed files (%lu)\n", GetLastError());
    g_notify.works = works;
    SetEvent(done);
    while (works) {
        HANDLE hs[] = {io.hEvent, ask}; // the first comes first
        DWORD k = WaitForMultipleObjects(2, hs, FALSE, notify_closed()), n = 0;
        if (k == WAIT_OBJECT_0 + 1) { notify_closed(true); SetEvent(done); continue; }
        if (k != WAIT_OBJECT_0) continue;
        bool ok = GetOverlappedResult(root, &io, &n, FALSE);
        const u8* got = two + which * SIZE;
        which ^= 1;
        works = arm();
        notify_read(got, ok ? n : 0);
    }
    std::lock_guard<std::mutex> lk(g_notify_ask_mu); // nobody waits for it any more
    g_notify.works = false;
    SetEvent(done);
    return 0;
}
// Whatever has happened until now is not for a watch that is made after this.
static bool notify_sync() {
    std::lock_guard<std::mutex> lk(g_notify_ask_mu);
    if (!g_notify.thread) {
        g_notify.ask = CreateEventA(nullptr, FALSE, FALSE, nullptr);
        g_notify.done = CreateEventA(nullptr, FALSE, FALSE, nullptr);
        g_notify.thread = CreateThread(nullptr, 256 << 10, notify_thread, nullptr, STACK_SIZE_PARAM_IS_A_RESERVATION, nullptr);
        if (!g_notify.thread) return false;
    } else if (g_notify.works) SetEvent(g_notify.ask);
    else return false;
    WaitForSingleObject(g_notify.done, 5000);
    return g_notify.works;
}
static void notify_awake() { if (!g_notify.thread) notify_sync(); } // in a forked child, when it looks at what it has from its parent
static void notify_after_fork() { // the parent has the thread and the handles
    new (&g_notify_mu) std::mutex;
    new (&g_notify_ask_mu) std::mutex;
    g_notify.thread = g_notify.ask = g_notify.done = nullptr;
    g_notify.works = false;
    each_inotify([](Inotify& n) { n.waiters.list.clear(); });
}
static bool notify_ready(Inotify& n) { std::lock_guard<std::mutex> lk(g_notify_mu); return !n.events.empty(); }
static u32 notify_bytes(Inotify& n) { std::lock_guard<std::mutex> lk(g_notify_mu); size_t s = 0; for (auto& e : n.events) s += e.size(); return (u32)s; }
static long long notify_take(Inotify& n, u64 buf, u64 len) { // read()
    std::lock_guard<std::mutex> lk(g_notify_mu);
    if (n.events.empty()) return -11;
    u64 at = 0;
    for (; !n.events.empty() && at + n.events.front().size() <= len; n.events.pop_front()) {
        const auto& e = n.events.front();
        u32 head[4] = {(u32)e.wd, e.mask, e.cookie, (u32)e.size() - 16};
        memset((void*)(buf + at), 0, e.size());
        memcpy((void*)(buf + at), head, 16);
        memcpy((void*)(buf + at + 16), e.name.data(), e.name.size());
        at += e.size();
    }
    return at ? (long long)at : -22;
}
static long long notify_add(Inotify& n, const char* path, u32 mask) {
    std::string gp;
    if (!(mask & 0xFFF)) return -22;
    if ((mask & IN_MASK_ADD_) && (mask & IN_MASK_CREATE_)) return -22;
    if (long long e = at_path(-100, path, !(mask & IN_DONT_FOLLOW_), &gp)) return e;
    LinuxStat64 st;
    if (long long e = file_stat(-100, gp.c_str(), mask & IN_DONT_FOLLOW_ ? 0x100 : 0, &st)) return e;
    if ((mask & IN_ONLYDIR_) && (st.st_mode & 0170000) != 0040000) return -20;
    while (gp.size() > 1 && gp.back() == '/') gp.pop_back();
    if (!notify_sync()) return -28;
    std::lock_guard<std::mutex> lk(g_notify_mu);
    auto w = n.watches.find(gp);
    if (w == n.watches.end()) return n.watches[gp] = {++n.next, mask & (0xFFF | IN_ONESHOT_)}, n.next;
    if (mask & IN_MASK_CREATE_) return -17;
    w->second.mask = (mask & (0xFFF | IN_ONESHOT_)) | (mask & IN_MASK_ADD_ ? w->second.mask : 0);
    return w->second.wd;
}
static long long notify_remove(Inotify& n, int wd) {
    std::lock_guard<std::mutex> lk(g_notify_mu);
    for (auto w = n.watches.begin(); w != n.watches.end(); ++w) if (w->second.wd == wd) { n.watches.erase(w); n.put(wd, IN_IGNORED_, 0, ""); return 0; }
    return -22;
}
static bool notify_sys(u64 nr, u64 a0, u64 a1, u64 a2, long long* ret) {
    auto done = [&](long long r) { *ret = r; return true; };
    if (nr == 253 || nr == 294) {
        u64 fl = nr == 294 ? a0 : 0;
        if (fl & ~02004000ull) return done(-22);
        FdObj o;
        o.notify = std::make_shared<Inotify>();
        o.nonblock = (fl & 04000) != 0;
        o.cloexec = (fl & 02000000) != 0;
        o.guest_path = "anon_inode:inotify";
        { std::lock_guard<std::mutex> lk(g_notify_mu); g_notify.all.push_back(o.notify); }
        std::lock_guard<std::mutex> lk(g_fd_mu);
        return done(alloc_fd_locked(std::move(o)));
    }
    std::shared_ptr<Inotify> n;
    {
        std::lock_guard<std::mutex> lk(g_fd_mu);
        auto it = g_fds.find((int)a0);
        if (it == g_fds.end()) return done(-9);
        n = it->second.notify;
    }
    if (!n) return done(-22);
    if (nr == 254) return done(a1 ? notify_add(*n, (const char*)a1, (u32)a2) : -14);
    return done(notify_remove(*n, (int)a1));
}
