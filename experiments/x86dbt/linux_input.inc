// Android's input devices: /dev/input/event0 is a touch screen, event1 a keyboard. The window's
// process (linux_drm.inc) puts what the user does into g_sh->input; programs may write events, too.

enum { IN_TOUCH, IN_KEYS };
struct InputFile { // of one open()
    int dev;
    std::mutex mu;
    LONG at;                // the next event to read
    bool monotonic = false; // EVIOCSCLOCKID
};

static void put_input(int dev, u16 type, u16 code, i32 value) {
    InputRing& r = g_sh->input[dev];
    while (InterlockedCompareExchange(&r.mu, 1, 0)) SwitchToThread();
    LARGE_INTEGER f, n;
    QueryPerformanceFrequency(&f);
    QueryPerformanceCounter(&n);
    r.ev[r.head % INPUT_RING] = {n.QuadPart / f.QuadPart * 1000000 + n.QuadPart % f.QuadPart * 1000000 / f.QuadPart, type, code, value};
    r.head = r.head + 1;
    InterlockedExchange(&r.mu, 0);
    if (!type) pipe_changed(INPUT_NEWS); // EV_SYN: that was all of it
}

static std::shared_ptr<InputFile> input_open(const std::string& gp) {
    int dev = gp == "/dev/input/event0" ? IN_TOUCH : gp == "/dev/input/event1" ? IN_KEYS : -1;
    if (dev < 0) return nullptr;
    auto f = std::make_shared<InputFile>();
    f->dev = dev;
    f->at = g_sh->input[dev].head;
    return f;
}
static bool input_ready(InputFile& f) {
    std::lock_guard<std::mutex> lk(f.mu);
    return f.at != g_sh->input[f.dev].head;
}
static long long input_read(InputFile& f, u64 buf, u64 len) {
    struct Event { i64 sec, usec; u16 type, code; i32 value; };
    if (len < sizeof(Event)) return -22;
    std::lock_guard<std::mutex> lk(f.mu);
    InputRing& r = g_sh->input[f.dev];
    LONG head = r.head;
    if (head - f.at > INPUT_RING) f.at = head - INPUT_RING / 2;
    Event* e = (Event*)buf;
    u64 n = 0;
    FILETIME ft;
    GetSystemTimePreciseAsFileTime(&ft);
    LARGE_INTEGER q, now;
    QueryPerformanceFrequency(&q);
    QueryPerformanceCounter(&now);
    i64 real = f.monotonic ? 0 : (i64)((((u64)ft.dwHighDateTime << 32 | ft.dwLowDateTime) - 116444736000000000ull) / 10) - (now.QuadPart / q.QuadPart * 1000000 + now.QuadPart % q.QuadPart * 1000000 / q.QuadPart);
    for (; f.at != head && (n + 1) * sizeof(Event) <= len; n++, f.at++) {
        const InputEvent& x = r.ev[f.at % INPUT_RING];
        e[n] = {(x.us + real) / 1000000, (x.us + real) % 1000000, x.type, x.code, x.value};
    }
    return n ? (long long)(n * sizeof(Event)) : -11;
}
static long long input_write(InputFile& f, u64 buf, u64 len) {
    struct Event { i64 sec, usec; u16 type, code; i32 value; };
    for (u64 i = 0; (i + 1) * sizeof(Event) <= len; i++) { const Event& e = ((Event*)buf)[i]; put_input(f.dev, e.type, e.code, e.value); }
    return (long long)(len / sizeof(Event) * sizeof(Event));
}
static long long input_ioctl(InputFile& f, u32 cmd, u64 arg) {
    if ((cmd >> 8 & 0xFF) != 'E') return -25;
    u32 nr = cmd & 0xFF, len = cmd >> 16 & 0x3FFF;
    u8* p = (u8*)arg;
    bool touch = f.dev == IN_TOUCH;
    auto text = [&](const char* s) { u32 n = std::min<u32>(len, (u32)strlen(s) + 1); memcpy(p, s, n); return (long long)n; };
    auto bits = [&](std::initializer_list<int> on) {
        u8 b[96] = {};
        for (int i : on) b[i / 8] |= 1 << (i % 8);
        u32 n = std::min<u32>(len, sizeof b);
        memcpy(p, b, n);
        return (long long)n;
    };
    enum { SLOT = 0x2F, X = 0x35, Y = 0x36, ID = 0x39 };
    if (nr >= 0x40 && nr < 0x80 && (cmd >> 30) == 2) { // EVIOCGABS: value, min, max, fuzz, flat, resolution
        i32 max = !touch ? -1 : nr - 0x40 == SLOT ? 9 : nr - 0x40 == X ? (i32)g_sh->screen.width - 1 : nr - 0x40 == Y ? (i32)g_sh->screen.height - 1 : nr - 0x40 == ID ? 65535 : -1;
        if (max < 0) return -22;
        i32 v[6] = {0, 0, max, 0, 0, 0};
        memcpy(p, v, std::min<u32>(len, sizeof v));
        return 0;
    }
    if (nr >= 0x20 && nr < 0x40) switch (nr - 0x20) { // EVIOCGBIT
    case 0: return touch ? bits({0, 1, 3}) : bits({0, 1});
    case 1: {
        if (touch) return bits({0x14A}); // BTN_TOUCH
        u8 b[96] = {};
        for (int i = 1; i < 249; i++) b[i / 8] |= 1 << (i % 8); b[580 / 8] |= 1 << (580 % 8); // recent apps
        u32 n = std::min<u32>(len, sizeof b);
        memcpy(p, b, n);
        return n;
    }
    case 3: return touch ? bits({SLOT, X, Y, ID}) : bits({});
    default: return bits({});
    }
    switch (nr) {
    case 0x01: *(i32*)p = 0x010001; return 0;
    case 0x02: { u16 id[4] = {6, 0x7864, (u16)(f.dev + 1), 1}; memcpy(p, id, 8); return 0; } // BUS_VIRTUAL
    case 0x06: return text(touch ? "x86dbt touch screen" : "x86dbt keyboard");
    case 0x07: return text(touch ? "x86dbt/input0" : "x86dbt/input1");
    case 0x08: return -2;
    case 0x09: return touch ? bits({1}) : bits({}); // INPUT_PROP_DIRECT
    case 0x18: case 0x19: case 0x1A: case 0x1B: return bits({});
    case 0x0A: // EVIOCGMTSLOTS: nobody touches it, which is an ID of -1. Android asks again whenever the screen's size changes.
        if (len > 4) memset(p + 4, *(u32*)p == ID ? 0xFF : 0, len - 4);
        return 0;
    case 0xA0: f.monotonic = *(i32*)p != 0; return 0;
    case 0x90: case 0x91: return 0;
    }
    return -22;
}

// ---- In the window's process ----
static bool g_touching = false;
static POINT g_tapped = {-1, -1}; // where a finger came down last
static void touch(int x, int y, int state) { // 1 down, 2 move, 0 up
    static int id = 0;
    x = std::clamp(x, 0, (int)g_sh->screen.width - 1);
    y = std::clamp(y, 0, (int)g_sh->screen.height - 1);
    if (state == 1) g_tapped = {x, y};
    if (state == 1) { put_input(IN_TOUCH, 3, 0x2F, 0); put_input(IN_TOUCH, 3, 0x39, ++id & 0xFFFF); }
    if (state) { put_input(IN_TOUCH, 3, 0x35, x); put_input(IN_TOUCH, 3, 0x36, y); }
    if (state == 1) put_input(IN_TOUCH, 1, 0x14A, 1);
    if (state == 0) { put_input(IN_TOUCH, 3, 0x39, -1); put_input(IN_TOUCH, 1, 0x14A, 0); }
    put_input(IN_TOUCH, 0, 0, 0);
    g_touching = state != 0;
}
static void key(int code, bool down) { put_input(IN_KEYS, 1, (u16)code, down); put_input(IN_KEYS, 0, 0, 0); }
static int key_code(LPARAM l) { // Linux has the scan codes of the PC keyboard, except for the later keys
    int s = l >> 16 & 0xFF;
    if (s == 1) return 158; // Esc is "back"
    if (!(l >> 24 & 1)) return s;
    switch (s) {
    case 0x1C: return 96; case 0x1D: return 97; case 0x35: return 98; case 0x38: return 100;
    case 0x47: return 102; case 0x48: return 103; case 0x49: return 104; case 0x4B: return 105;
    case 0x4D: return 106; case 0x4F: return 107; case 0x50: return 108; case 0x51: return 109;
    case 0x52: return 110; case 0x53: return 111; case 0x5B: return 125; case 0x5D: return 139;
    }
    return 0;
}

// The wheel is a finger that moves up or down where the mouse is.
static int g_wheel_left = 0, g_wheel_x = 0, g_wheel_y = 0;
static bool g_wheeling = false;
static RECT touch_frame();
static void wheel_step(HWND w) {
    if (!g_wheeling) { g_wheeling = true; touch(g_wheel_x, g_wheel_y, 1); return; }
    int step = std::clamp(g_wheel_left, -26, 26);
    RECT f = touch_frame();
    if (!step || g_wheel_y + step < f.top + 1 || g_wheel_y + step > f.bottom - 2) {
        touch(g_wheel_x, g_wheel_y, 0);
        g_wheeling = false;
        g_wheel_left = 0;
        KillTimer(w, 1);
        return;
    }
    g_wheel_left -= step;
    touch(g_wheel_x, g_wheel_y += step, 2);
}
// The right button is a finger that stays: that is where apps have their menus. The finger goes when the button does,
// but not before it was long enough.
struct LongPress { HWND w = nullptr; ULONGLONG until = 0; bool released = false; std::function<void()> up; };
static LongPress g_long;
static const UINT_PTR LONG_TIMER = 2;
static void long_press(HWND w, std::function<void()> down, std::function<void()> up) {
    if (g_long.w) return;
    g_long = {w, GetTickCount64() + 620, false, std::move(up)};
    down();
    SetCapture(w);
    SetTimer(w, LONG_TIMER, 30, nullptr);
}
static bool long_press_message(HWND w, UINT m, WPARAM a) { // true: done
    if (g_long.w != w) return false;
    if (m == WM_RBUTTONUP || m == WM_CAPTURECHANGED) { g_long.released = true; if (m == WM_RBUTTONUP) ReleaseCapture(); return true; }
    if (m == WM_LBUTTONDOWN || m == WM_MOUSEMOVE || m == WM_LBUTTONUP) return true; // one finger at a time
    if (m != WM_TIMER || a != LONG_TIMER) return false;
    if (!g_long.released || GetTickCount64() < g_long.until) return true;
    KillTimer(w, LONG_TIMER);
    g_long.w = nullptr;
    g_long.up();
    return true;
}
// A pull at the status bar opens the notifications, but Android has to be told that this one may: see Windows.java. The
// finger comes down when it knows.
static const UINT_PTR BAR_TIMER = 3;
static bool g_bar_waits = false;
static POINT g_bar_pull;
static void shade_wanted(); // see linux_windows.inc
static bool input_message(HWND w, UINT m, WPARAM a, LPARAM l) {
    if (!g_sh->screen.width) return false;
    auto at = [&](POINT p, int* x, int* y) {
        RECT f = touch_frame(), c;
        GetClientRect(w, &c);
        *x = f.left + (int)((double)p.x * (f.right - f.left) / std::max<LONG>(c.right, 1));
        *y = f.top + (int)((double)p.y * (f.bottom - f.top) / std::max<LONG>(c.bottom, 1));
        return PtInRect(&c, p) != 0;
    };
    int x, y;
    POINT p{(short)LOWORD(l), (short)HIWORD(l)};
    if (long_press_message(w, m, a)) return true;
    switch (m) {
    case WM_LBUTTONDOWN:
        if (g_wheeling || !at(p, &x, &y)) return true;
        SetCapture(w);
        if (p.y < MulDiv(26, GetDpiForWindow(w), 96)) { g_bar_waits = true; g_bar_pull = {x, y}; shade_wanted(); SetTimer(w, BAR_TIMER, 60, nullptr); }
        else touch(x, y, 1);
        return true;
    case WM_MOUSEMOVE:
        if (g_touching && !g_wheeling) { at(p, &x, &y); touch(x, y, 2); }
        return true;
    case WM_LBUTTONUP: case WM_CAPTURECHANGED:
        if (g_bar_waits) { g_bar_waits = false; KillTimer(w, BAR_TIMER); touch(g_bar_pull.x, g_bar_pull.y, 1); }
        if (g_touching && !g_wheeling) { at(p, &x, &y); touch(x, y, 0); if (m == WM_LBUTTONUP) ReleaseCapture(); }
        return true;
    case WM_RBUTTONDOWN:
        if (!g_wheeling && !g_touching && at(p, &x, &y)) long_press(w, [x, y] { touch(x, y, 1); }, [x, y] { touch(x, y, 0); });
        return true;
    case WM_RBUTTONUP: return true;
    case WM_XBUTTONDOWN: case WM_XBUTTONUP: if (HIWORD(a) == XBUTTON1) key(158, m == WM_XBUTTONDOWN); return true; // the button for "back" at the side
    case WM_MBUTTONDOWN: case WM_MBUTTONUP: key(172, m == WM_MBUTTONDOWN); return true; // home
    case WM_MOUSEWHEEL:
        ScreenToClient(w, &p);
        if (g_touching && !g_wheeling) return true;
        if (!g_wheeling) { if (!at(p, &g_wheel_x, &g_wheel_y)) return true; SetTimer(w, 1, 10, nullptr); }
        g_wheel_left += (short)HIWORD(a) * 116 / WHEEL_DELTA;
        return true;
    case WM_TIMER:
        if (a == BAR_TIMER) { KillTimer(w, BAR_TIMER); if (g_bar_waits) { g_bar_waits = false; touch(g_bar_pull.x, g_bar_pull.y, 1); } return true; }
        wheel_step(w);
        return true;
    case WM_KEYDOWN: case WM_KEYUP: case WM_SYSKEYDOWN: case WM_SYSKEYUP:
        if (m == WM_SYSKEYDOWN && a == VK_F4) return false;
        // Android's keys with Alt: left = back, Home = home, R = recents.
        if (int k = a == VK_LEFT ? 158 : a == VK_HOME ? 172 : a == 'R' ? 580 : 0; k && (m == WM_SYSKEYDOWN || m == WM_SYSKEYUP)) {
            if (m == WM_SYSKEYDOWN && !(l >> 30 & 1)) { key(56, false); key(k, true); key(k, false); }
            return true;
        }
        if (int k = key_code(l)) { bool down = m == WM_KEYDOWN || m == WM_SYSKEYDOWN; if (!down || !(l >> 30 & 1)) key(k, down); }
        return true;
    }
    return false;
}
