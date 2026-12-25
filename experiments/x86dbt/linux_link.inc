// The lines between the window's process and Android: one to desktop/src/x86dbt/Desktop.java, which looks after the
// clipboard, one to the input method in ime/. Messages {type, length, data} in two rings of shared memory each. In
// Android it is the device /dev/x86dbt, which gives each of the two its line, and does not exist for anybody else.
// A read gives one whole message and waits for it; a write takes one. Text is UTF-8 with \n.

enum { LINK_IN, LINK_OUT, IME_IN, IME_OUT }; // to Android, to Windows
enum { MSG_CLIP = 1, MSG_CLIP_SECRET = 2 }; // text was copied; and is not for the history of the clipboard
enum { MSG_SCAN = 3 };                          // a file that the media library should look at, or "*"
enum { MSG_FOCUS = 10, MSG_CURSOR = 11 };       // from the input method: i32 0 nothing, 1 text, 2 a password; i32 x, top, bottom on the screen, or -1
enum { MSG_COMPOSE = 20, MSG_COMMIT = 21 };     // to it: the text that is being composed; text that is done
// Windows for apps, see linux_windows.inc and desktop/src/x86dbt/Windows.java. All i32; most begin with the number of the display.
enum { // from Android:
    MSG_WIN_OPEN = 30, // width, height, length of the package's name; package, label
    MSG_WIN_ICON = 31, // size; ARGB
    MSG_WIN_CLOSED = 32, MSG_WIN_FRONT = 33, MSG_WIN_TURN = 34 /* 1: the app wants to lie, 0: not any more */, MSG_WIN_MODE = 35 /* only: on */, MSG_WIN_HIDE = 36, MSG_WIN_SIZED = 37 /* only: width, height: of the main screen now */,
    // to Android:
    MSG_WIN_TOUCH = 40, // MotionEvent's action, x, y
    MSG_WIN_FOCUS = 41, MSG_WIN_CLOSE = 42, MSG_WIN_RESIZE = 43 /* width, height, dpi; display 0: the main screen */, MSG_WIN_CONFIG = 44 /* only: width, height, dpi of new ones; 1: always these */,
    MSG_WIN_WHEEL = 45, // x, y, delta
    MSG_WIN_SET_MODE = 46, // only: on
    MSG_WIN_SLEEP = 47, // 1: put away, 0: back
    MSG_WIN_SHADE = 48, // nothing: somebody pulls at the status bar
};
struct LinkFile { int in; };
static const char LINK_DEVICE[] = "/dev/x86dbt";
static const u64 LINK_KEY = ~0ull - 64; // for shared_futex_wait; no memory has this one

static long long shared_futex_wait(Ctx* c, volatile u32* word, u32 val, u64 key, u32 bits, DWORD timeout);
static HANDLE screen_event();
static void link_copy(LinkRing& r, u32 at, void* p, u32 n, bool put) {
    for (u32 done = 0; done < n;) {
        u32 from = (at + done) % sizeof r.data, k = std::min<u32>(n - done, sizeof r.data - from);
        if (put) memcpy(r.data + from, (u8*)p + done, k); else memcpy((u8*)p + done, r.data + from, k);
        done += k;
    }
}
// False: there is no room, as nobody reads.
static bool link_put(int way, u32 type, const void* data, u32 n) {
    LinkRing& r = g_sh->link[way];
    while (InterlockedCompareExchange(&r.mu, 1, 0)) SwitchToThread();
    u32 head[2] = {type, n}, at = (u32)r.head;
    bool fits = n <= sizeof r.data - 8 && at - (u32)r.tail <= sizeof r.data - 8 - n;
    if (fits) {
        link_copy(r, at, head, 8, true);
        link_copy(r, at + 8, (void*)data, n, true);
        MemoryBarrier();
        r.head = (LONG)(at + 8 + n);
    }
    InterlockedExchange(&r.mu, 0);
    if (fits) { if (way & 1) { if (HANDLE e = screen_event()) { SetEvent(e); CloseHandle(e); } } else shared_futex_wake(LINK_KEY - 8 * way, 1, ~0u); }
    return fits;
}
// -1: there is no message; -2: it is longer than `room` (and stays).
static long long link_get(int way, u32* type, void* data, u64 room) {
    LinkRing& r = g_sh->link[way];
    if (r.head == r.tail) return -1;
    while (InterlockedCompareExchange(&r.mu, 1, 0)) SwitchToThread();
    long long n = -1;
    if (u32 at = (u32)r.tail; at != (u32)r.head) {
        u32 head[2];
        link_copy(r, at, head, 8, false);
        n = head[1] <= room ? (long long)head[1] : -2;
        if (n >= 0) {
            *type = head[0];
            link_copy(r, at + 8, data, head[1], false);
            r.tail = (LONG)(at + 8 + head[1]);
        }
    }
    InterlockedExchange(&r.mu, 0);
    return n;
}

// ---- Pictures of the apps' displays ----
static void app_screen_free(AppScreen& s) { // from any process
    HANDLE root = OpenProcess(PROCESS_DUP_HANDLE, FALSE, g_root_winpid);
    while (InterlockedCompareExchange(&s.mu, 1, 0)) SwitchToThread();
    for (AppBuffer& b : s.buffers) {
        HANDLE h = nullptr;
        if (b.section && root && DuplicateHandle(root, b.section, GetCurrentProcess(), &h, 0, FALSE, DUPLICATE_SAME_ACCESS | DUPLICATE_CLOSE_SOURCE)) CloseHandle(h);
        b = {};
    }
    s.display = 0;
    InterlockedExchange(&s.mu, 0);
    if (root) CloseHandle(root);
}
static long long app_present(const i32* a) { // display, descriptor of the buffer, width, height, stride, format
    HANDLE section = nullptr;
    u64 id, size;
    {
        std::lock_guard<std::mutex> lk(g_fd_mu);
        auto it = g_fds.find(a[1]);
        if (it == g_fds.end() || !it->second.is_memfd || it->second.section == INVALID_HANDLE_VALUE) return -9;
        section = it->second.section; id = it->second.id; size = it->second.memfd_size;
    }
    AppScreen* s = nullptr;
    for (AppScreen& x : g_sh->apps) if (x.display == a[0]) s = &x;
    for (AppScreen& x : g_sh->apps) if (!s && !InterlockedCompareExchange(&x.display, a[0], 0)) { x.next = 0; s = &x; }
    if (!s) return -28;
    while (InterlockedCompareExchange(&s->mu, 1, 0)) SwitchToThread();
    int i = 0;
    while (i < 6 && s->buffers[i].id != id) i++;
    if (i == 6) { // there are only a few, which come again
        AppBuffer& b = s->buffers[i = (int)(s->next++ % 6)];
        HANDLE h = nullptr;
        if (b.section && DuplicateHandle(root_process(), b.section, GetCurrentProcess(), &h, 0, FALSE, DUPLICATE_SAME_ACCESS | DUPLICATE_CLOSE_SOURCE)) CloseHandle(h);
        h = nullptr;
        DuplicateHandle(GetCurrentProcess(), section, root_process(), &h, 0, FALSE, DUPLICATE_SAME_ACCESS);
        b = {id, size, h, (u32)a[2], (u32)a[3], (u32)a[4]};
    }
    s->current = i;
    s->seq = s->seq + 1;
    InterlockedExchange(&s->mu, 0);
    if (HANDLE e = screen_event()) { SetEvent(e); CloseHandle(e); }
    return 0;
}

// ---- The device ----
static std::shared_ptr<LinkFile> link_open() {
    auto f = std::make_shared<LinkFile>();
    f->in = LINK_IN;
    if (g_cred.uid[1] == 1000 || !g_cred.uid[1]) return f;
    std::ifstream list(guest_to_host("/data/system/packages.list")); // name uid ...
    for (std::string line; std::getline(list, line);) {
        if (!starts(line, "x86dbt.ime ") || (u32)atoi(line.c_str() + 11) != g_cred.uid[1]) continue;
        f->in = IME_IN;
        g_sh->link[IME_IN].tail = g_sh->link[IME_IN].head; // what an earlier one did not read
        return f;
    }
    return nullptr;
}
static bool link_ready(const LinkFile& f) { return g_sh->link[f.in].head != g_sh->link[f.in].tail; }
static long long link_read(Ctx* c, const LinkFile& f, bool nonblock, u64 buf, u64 len) { // {type, data}
    if (len < 4) return -22;
    touch_pages(buf, len);
    for (;;) {
        u32 seen = (u32)g_sh->link[f.in].head;
        long long n = link_get(f.in, (u32*)buf, (void*)(buf + 4), len - 4);
        if (n >= 0) return n + 4;
        if (n == -2) return -90;
        if (nonblock) return -11;
        if (long long e = shared_futex_wait(c, (volatile u32*)&g_sh->link[f.in].head, seen, LINK_KEY - 8 * f.in, ~0u, INFINITE); e == -4) return e;
    }
}
static long long link_write(const LinkFile& f, u64 buf, u64 len) {
    if (len < 4 || len > sizeof(LinkRing::data)) return -22;
    return link_put(f.in + 1, *(u32*)buf, (void*)(buf + 4), (u32)len - 4) ? (long long)len : -11;
}
