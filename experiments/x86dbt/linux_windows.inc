// Windows of their own for the apps of Android. desktop/src/x86dbt/Windows.java gives each app a display, and hands
// over its pictures with an ioctl of /dev/x86dbt; here, in the display helper, each display is a window. The
// pictures are textures of the graphics card already, nothing is copied. Included by linux_desktop.inc.

struct AppWin {
    int display = 0;
    HWND frame = nullptr, view = nullptr;
    void* surface = nullptr;   // of EGL
    BufferRef shown;           // kept while it may be on the screen
    LONG seen = 0;
    int w = 0, h = 0;          // of the display
    std::string package;
    std::wstring label;
    HICON icon = nullptr;
    SIZE painted{};            // the view's size then
    ULONGLONG resized = 0;     // the display follows when this is a moment ago
    bool sizing = false, closing = false;
    RECT upright = {};         // where the window was before the app wanted to lie
    POINT tapped = {-1, -1};
    ULONGLONG behind = 0;      // since when another tab is in front of it, see linux_tabs.inc
    bool asleep = false;       // its display is, because of that
    ULONGLONG away = 0;        // since when it is put away, see linux_away.inc; its last picture, as BGRA, and that for its card
    std::vector<u32> shot;
    int shot_w = 0, shot_h = 0, card_w = 0, card_h = 0;
    HBITMAP card = nullptr;
};
static std::map<int, std::unique_ptr<AppWin>> g_apps; // by display
static void app_appear(AppWin& a); // see linux_tabs.inc
static bool g_main_sizing = false, g_main_quick = false;
static SIZE g_main_told = {}; // the size that it was asked to have
static int g_app_mode = -1;                          // -1: Android has not said yet
static void app_send(u32 type, std::initializer_list<i32> v) { link_put(LINK_IN, type, v.begin(), (u32)v.size() * 4); }
static AppWin* app_of(HWND w) {
    for (auto& a : g_apps) if (a.second->frame == w || a.second->view == w) return a.second.get();
    return nullptr;
}
static bool own_window(HWND w) { DWORD p = 0; return w && GetWindowThreadProcessId(w, &p) && p == GetCurrentProcessId(); }

static bool app_map(HWND w, RECT* r, SIZE* size, POINT* tapped) { // for the input method: where the display is in this window
    AppWin* a = app_of(w);
    if (!a) return false;
    GetClientRect(a->view, r);
    *size = {a->w, a->h};
    *tapped = a->tapped;
    return true;
}

static AppScreen* app_screen(int display) {
    for (AppScreen& s : g_sh->apps) if (s.display == display) return &s;
    return nullptr;
}
static BufferRef app_picture(AppScreen& s) {
    while (InterlockedCompareExchange(&s.mu, 1, 0)) SwitchToThread();
    AppBuffer b = s.buffers[s.current];
    BufferRef r = b.id ? find_buffer(b.id) : nullptr;
    HANDLE h = nullptr;
    if (!r && b.id) DuplicateHandle(g_source, b.section, GetCurrentProcess(), &h, 0, FALSE, DUPLICATE_SAME_ACCESS);
    InterlockedExchange(&s.mu, 0);
    return r ? r : h ? import_buffer(b.id, h, b.size, b.width, b.height, b.stride, 1, 0x33) : nullptr; // not drawn by the card
}
static void app_paint(AppWin& a, bool keep = false) { // `keep`: also as a.shot
    AppScreen* s = app_screen(a.display);
    if (!s || g_sh->gl_state != 1) return;
    a.seen = s->seq;
    BufferRef b = app_picture(*s);
    if (!b) return;
    RECT c;
    GetClientRect(a.view, &c);
    RECT at = c;
    double sx = (double)c.right / std::max<u32>(b->width, 1), sy = (double)c.bottom / std::max<u32>(b->height, 1);
    if (sx > sy * 1.1 || sy > sx * 1.1) { // the app has not followed the window yet: never out of proportion
        LONG w = lround(b->width * std::min(sx, sy)), h = lround(b->height * std::min(sx, sy));
        at = {(c.right - w) / 2, 0, (c.right - w) / 2 + w, h};
    }
    if (a.painted.cx != c.right || a.painted.cy != c.bottom) { // the surface takes the window's new size only after a picture
        a.painted = {c.right, c.bottom};
        if (a.surface) gl_draw(a.view, at, b, &a.surface);
    }
    std::vector<u32> top;
    if (gl_draw(a.view, at, b, &a.surface, bar_wants_color(a.frame) ? &top : nullptr, keep ? &a.shot : nullptr)) a.shown = b;
    bar_color(a.frame, top);
    if (keep && !a.shot.empty()) {
        a.shot_w = c.right; a.shot_h = c.bottom;
        for (u32& x : a.shot) x = (x & 0xFF00FF00) | (x >> 16 & 255) | (x & 255) << 16;
    }
    if (!IsWindowVisible(a.frame) && !a.closing && !a.away && !a.behind) app_appear(a);
}

// Windows shows each app on its own in the taskbar.
static void app_identity(HWND w, const std::string& package) {
    static const GUID store = {0x886D8EEB, 0x8CF2, 0x4446, {0x8D, 0x02, 0xCD, 0xBA, 0x1D, 0xBD, 0xCF, 0x99}}; // IPropertyStore
    struct Key { GUID set; DWORD id; } key = {{0x9F4C2855, 0x9F79, 0x4B39, {0xA8, 0xD0, 0xE1, 0xD4, 0x2D, 0xE1, 0xD5, 0xF3}}, 5}; // PKEY_AppUserModel_ID
    struct Store : IUnknown {
        virtual HRESULT STDMETHODCALLTYPE GetCount(DWORD*) = 0; virtual HRESULT STDMETHODCALLTYPE GetAt(DWORD, Key*) = 0; virtual HRESULT STDMETHODCALLTYPE GetValue(const Key&, PROPVARIANT*) = 0;
        virtual HRESULT STDMETHODCALLTYPE SetValue(const Key&, const PROPVARIANT&) = 0; virtual HRESULT STDMETHODCALLTYPE Commit() = 0;
    }* s = nullptr;
    static auto get = (HRESULT(WINAPI*)(HWND, const GUID&, void**))GetProcAddress(LoadLibraryA("shell32.dll"), "SHGetPropertyStoreForWindow");
    if (!get || FAILED(get(w, store, (void**)&s)) || !s) return;
    std::wstring id = L"x86dbt." + wide(package);
    PROPVARIANT v{};
    v.vt = VT_LPWSTR;
    v.pwszVal = id.data();
    s->SetValue(key, v);
    s->Commit();
    s->Release();
}

static void end_app(AppWin& a);
#include "linux_tabs.inc"
#include "linux_away.inc"
// What a new window is like: a tab has the size of its group, else it is that of a phone. One unit of Android is 1/96
// inch. An app that starts with another size than it gets at once draws everything twice, and some are confused by it.
static void app_config(bool always = true) {
    static std::vector<int> told;
    auto say = [&](std::vector<int> v) { if (always || v != told) { told = v; link_put(LINK_IN, MSG_WIN_CONFIG, v.data(), (u32)v.size() * 4); } };
    UINT dpi = GetDpiForWindow(g_frame);
    if (HWND home = g_tabs_on ? tab_home() : nullptr) {
        RECT c;
        GetClientRect(home, &c);
        int w = c.right & ~1, h = (c.bottom - bar_height(home)) & ~1;
        if (IsIconic(home)) { // what it will have when it is back; without a size no app would get a tab
            WINDOWPLACEMENT p{sizeof p};
            GetWindowPlacement(home, &p);
            SIZE around = frame_size(home, 0, 0);
            RECT n = p.rcNormalPosition;
            if (MONITORINFO mi{sizeof mi}; (p.flags & WPF_RESTORETOMAXIMIZED) && GetMonitorInfoA(MonitorFromRect(&n, MONITOR_DEFAULTTONEAREST), &mi)) n = mi.rcWork;
            w = (n.right - n.left - around.cx) & ~1, h = (n.bottom - n.top - around.cy) & ~1;
        }
        if (w < 100 || h < 100) return;
        return say({w, h, MulDiv(160, GetDpiForWindow(home), 96), 1});
    }
    RECT area;
    SystemParametersInfoA(SPI_GETWORKAREA, 0, &area, 0);
    int h = std::min<int>(MulDiv(800, dpi, 96), (area.bottom - area.top) * 85 / 100 - bar_height(g_frame)), w = std::min<int>(MulDiv(412, dpi, 96), h);
    say({w & ~1, h & ~1, MulDiv(160, dpi, 96), 0});
}
static void app_fit(AppWin& a, int w, int h) { // the window around a display of this size
    SIZE all = frame_size(a.frame, w, h);
    SetWindowPos(a.frame, nullptr, 0, 0, all.cx, all.cy, SWP_FRAMECHANGED | SWP_NOMOVE | SWP_NOZORDER | SWP_NOACTIVATE);
}

static LRESULT CALLBACK app_frame_proc(HWND w, UINT m, WPARAM p, LPARAM l) {
    AppWin* a = app_of(w);
    if (!a) return DefWindowProcW(w, m, p, l);
    switch (m) {
    case WM_SIZE:
        if (p == SIZE_MINIMIZED) return 0;
        MoveWindow(a->view, 0, bar_height(w), LOWORD(l), std::max(1, HIWORD(l) - bar_height(w)), TRUE);
        InvalidateRect(w, nullptr, FALSE);
        a->resized = GetTickCount64();
        return 0;
    case WM_ENTERSIZEMOVE: a->sizing = true; return 0;
    case WM_EXITSIZEMOVE: { a->sizing = false; POINT c; GetCursorPos(&c); tab_drop(w, c); return 0; }
    case WM_APP + 3: { POINT c{(short)LOWORD(l), (short)HIWORD(l)}; drop_show(drop_at(w, c)); if (p) tab_drop(w, c); return 0; } // for tests: as if the mouse had moved it there
    case WM_MOVING: { POINT c; GetCursorPos(&c); drop_show(drop_at(w, c)); return FALSE; }
    case WM_GETMINMAXINFO: { UINT d = GetDpiForWindow(w); ((MINMAXINFO*)l)->ptMinTrackSize = {MulDiv(240, d, 96), MulDiv(280, d, 96)}; return 0; }
    case WM_DPICHANGED: {
        RECT* r = (RECT*)l;
        SetWindowPos(w, nullptr, r->left, r->top, r->right - r->left, r->bottom - r->top, SWP_NOZORDER | SWP_NOACTIVATE);
        a->w = 0; // also when it has the same size
        a->resized = GetTickCount64();
        return 0;
    }
    case WM_ACTIVATE: if (LOWORD(p) != WA_INACTIVE) { g_last_front = w; app_send(MSG_WIN_FOCUS, {a->display}); } break;
    case WM_SETFOCUS: SetFocus(a->view); return 0;
    case WM_CLOSE: tabs_away(w); return 0; // Alt+F4, or from the taskbar
    }
    if (LRESULT r; bar_message(w, m, p, l, &r)) return r;
    return DefWindowProcW(w, m, p, l);
}
static LRESULT CALLBACK app_view_proc(HWND w, UINT m, WPARAM p, LPARAM l) {
    static bool touching = false;
    AppWin* a = app_of(w);
    if (!a) return DefWindowProcW(w, m, p, l);
    if (LRESULT r; ime_message(w, m, p, l, &r)) return r;
    POINT at{(short)LOWORD(l), (short)HIWORD(l)};
    auto touch_app = [&](int action) {
        RECT c;
        GetClientRect(w, &c);
        int x = std::clamp<int>(MulDiv(at.x, a->w, std::max<LONG>(c.right, 1)), 0, a->w - 1), y = std::clamp<int>(MulDiv(at.y, a->h, std::max<LONG>(c.bottom, 1)), 0, a->h - 1);
        if (!action) a->tapped = {x, y};
        app_send(MSG_WIN_TOUCH, {a->display, action, x, y});
    };
    if (long_press_message(w, m, p)) return 0;
    switch (m) {
    case WM_PAINT: { PAINTSTRUCT ps; BeginPaint(w, &ps); app_paint(*a); EndPaint(w, &ps); return 0; }
    case WM_ERASEBKGND: return 1;
    case WM_SETFOCUS: ime_window(w); return 0;
    case WM_LBUTTONDOWN: SetFocus(w); SetCapture(w); touching = true; touch_app(0); return 0;
    case WM_MOUSEMOVE: if (touching) touch_app(2); return 0;
    case WM_LBUTTONUP: case WM_CAPTURECHANGED:
        if (touching) { touching = false; touch_app(m == WM_LBUTTONUP ? 1 : 3); if (m == WM_LBUTTONUP) ReleaseCapture(); }
        return 0;
    case WM_MOUSEWHEEL: {
        ScreenToClient(w, &at);
        RECT c;
        GetClientRect(w, &c);
        if (PtInRect(&c, at)) app_send(MSG_WIN_WHEEL, {a->display, MulDiv(at.x, a->w, std::max<LONG>(c.right, 1)), MulDiv(at.y, a->h, std::max<LONG>(c.bottom, 1)), (short)HIWORD(p)});
        return 0;
    }
    case WM_RBUTTONDOWN: {
        SetFocus(w);
        if (touching) return 0;
        int display = a->display;
        long_press(w, [&] { touch_app(0); }, [w, display, at] { // the app may be gone by then
            AppWin* a = app_of(w);
            if (!a || a->display != display) return;
            RECT c;
            GetClientRect(w, &c);
            app_send(MSG_WIN_TOUCH, {display, 1, MulDiv(at.x, a->w, std::max<LONG>(c.right, 1)), MulDiv(at.y, a->h, std::max<LONG>(c.bottom, 1))});
        });
        return 0;
    }
    case WM_RBUTTONUP: return 0;
    }
    // The keyboard is one for all displays: Android gives the keys to the one with the focus.
    if ((m >= WM_KEYFIRST && m <= WM_KEYLAST) || m == WM_XBUTTONDOWN || m == WM_XBUTTONUP || m == WM_MBUTTONDOWN || m == WM_MBUTTONUP) if (input_message(w, m, p, l)) return 0;
    return DefWindowProcW(w, m, p, l);
}

static void app_open(int display, int w, int h, const std::string& package, const std::string& label) {
    static bool known = false;
    HINSTANCE self = GetModuleHandleA(nullptr);
    if (!known) {
        known = true;
        HCURSOR arrow = LoadCursorA(nullptr, (LPCSTR)IDC_ARROW);
        WNDCLASSW f{0, app_frame_proc, 0, 0, self, nullptr, arrow, nullptr, nullptr, L"x86dbt-app"}, v{0, app_view_proc, 0, 0, self, nullptr, arrow, nullptr, nullptr, L"x86dbt-appview"};
        RegisterClassW(&f);
        RegisterClassW(&v);
    }
    auto a = std::make_unique<AppWin>();
    a->display = display;
    a->w = w; a->h = h;
    a->package = package;
    a->label = wide(label);
    AppWin* p = a.get();
    g_apps[display] = std::move(a);
    p->frame = CreateWindowExW(0, L"x86dbt-app", p->label.c_str(), WS_OVERLAPPEDWINDOW | WS_CLIPCHILDREN, CW_USEDEFAULT, CW_USEDEFAULT, 400, 700, nullptr, nullptr, self, nullptr);
    p->view = CreateWindowW(L"x86dbt-appview", nullptr, WS_CHILD | WS_VISIBLE, 0, 0, w, h, p->frame, nullptr, self, nullptr);
    app_identity(p->frame, package);
    app_fit(*p, w, h); // it is shown with the first picture
    RECT r, area; // Windows puts each a little further down, and does not mind when it reaches below the taskbar
    GetWindowRect(p->frame, &r);
    MONITORINFO mi{sizeof mi};
    if (GetMonitorInfoA(MonitorFromWindow(p->frame, MONITOR_DEFAULTTONEAREST), &mi)) {
        area = mi.rcWork;
        int x = std::max(area.left, std::min(r.left, area.right - (r.right - r.left))), y = std::max(area.top, std::min(r.top, area.bottom - (r.bottom - r.top)));
        if (x != r.left || y != r.top) SetWindowPos(p->frame, nullptr, x, y, 0, 0, SWP_NOSIZE | SWP_NOZORDER | SWP_NOACTIVATE);
    }
    imm().ImmAssociateContextEx(p->view, nullptr, 0);
}
static void app_gone(int display) {
    auto it = g_apps.find(display);
    if (it == g_apps.end()) return;
    tab_leave(it->second->frame);
    if (g_last_front == it->second->frame) g_last_front = nullptr;
    if (g_drop == it->second->frame) g_drop = nullptr;
    std::unique_ptr<AppWin> a = std::move(it->second);
    g_apps.erase(it);
    if (AppScreen* s = app_screen(display)) app_screen_free(*s);
    if (a->surface) gl_forget(a->surface);
    if (g_ime_window == a->view) ime_window(g_window);
    g_bars.erase(a->frame);
    DestroyWindow(a->frame);
    if (a->icon) DestroyIcon(a->icon);
    if (a->card) DeleteObject(a->card);
    cards_changed();
}
static void app_icon(AppWin& a, const u32* argb, int n) {
    BITMAPINFO bi{{sizeof(BITMAPINFOHEADER), n, -n, 1, 32, BI_RGB}};
    void* bits = nullptr;
    HBITMAP color = CreateDIBSection(nullptr, &bi, DIB_RGB_COLORS, &bits, nullptr, 0), mask = CreateBitmap(n, n, 1, 1, nullptr);
    if (color && bits) memcpy(bits, argb, (size_t)n * n * 4);
    ICONINFO ii{TRUE, 0, 0, mask, color};
    HICON icon = color ? CreateIconIndirect(&ii) : nullptr;
    if (color) DeleteObject(color);
    if (mask) DeleteObject(mask);
    if (!icon) return;
    if (a.icon) DestroyIcon(a.icon);
    a.icon = icon;
    g_bars[a.frame].icon = icon;
    bar_redraw(a.frame);
    SendMessageW(a.frame, WM_SETICON, ICON_BIG, (LPARAM)icon);
    SendMessageW(a.frame, WM_SETICON, ICON_SMALL, (LPARAM)icon);
}

static void app_turn(AppWin& a, bool lying) {
    bool was = a.upright.right > a.upright.left;
    if (lying == was || IsZoomed(a.frame) || tabs_of(a.frame)) return;
    if (!lying) {
        SetWindowPos(a.frame, nullptr, a.upright.left, a.upright.top, a.upright.right - a.upright.left, a.upright.bottom - a.upright.top, SWP_NOZORDER | SWP_NOACTIVATE);
        a.upright = {};
        return;
    }
    RECT c, r;
    GetClientRect(a.view, &c);
    if (c.right >= c.bottom) return;
    GetWindowRect(a.frame, &r);
    a.upright = r;
    MONITORINFO mi{sizeof mi};
    GetMonitorInfoA(MonitorFromWindow(a.frame, MONITOR_DEFAULTTONEAREST), &mi);
    LONG more_w = r.right - r.left - c.right, more_h = r.bottom - r.top - c.bottom, room = mi.rcWork.right - mi.rcWork.left;
    LONG w = std::min<LONG>(c.bottom * 5 / 4, room * 9 / 10 - more_w), h = w * 9 / 16; // as a video
    LONG x = std::clamp<LONG>((r.left + r.right - w - more_w) / 2, mi.rcWork.left, mi.rcWork.right - w - more_w), y = std::max<LONG>(mi.rcWork.top, std::min<LONG>(r.top, mi.rcWork.bottom - h - more_h));
    SetWindowPos(a.frame, nullptr, x, y, w + more_w, h + more_h, SWP_NOZORDER | SWP_NOACTIVATE);
}

static const UINT APP_MODE_ITEM = 0x1010;
static void shade_wanted() { app_send(MSG_WIN_SHADE, {}); }
static void bar_menu(HWND w) {
    bool top = GetWindowLongW(w, GWL_EXSTYLE) & WS_EX_TOPMOST;
    std::vector<PopItem> v{{L"\u59cb\u7ec8\u7f6e\u9876", top ? L'\xE73E' : L'\0', false, [w, top] { SetWindowPos(w, top ? HWND_NOTOPMOST : HWND_TOPMOST, 0, 0, 0, 0, SWP_NOMOVE | SWP_NOSIZE); }}}; // always on top
    v.push_back({L"\u6807\u7b7e\u9875\u6a21\u5f0f", g_tabs_on ? L'\xE73E' : L'\0', false, [w] { tabs_mode(!g_tabs_on, w); }}); // tabs, or a window for each
    if (tabs_of(w)) v.push_back({L"\u79fb\u5230\u65b0\u7a97\u53e3", L'\xE8A7', false, [w] { RECT q; GetWindowRect(w, &q); tab_out(w, {q.left + dp(w, 150), q.top + bar_height(w) / 2 + dp(w, 40)}, false); }}); // to a new window
    if (w == g_frame) v.push_back({L"\u6bcf\u4e2a\u5e94\u7528\u4e00\u4e2a\u7a97\u53e3", g_app_mode == 1 ? L'\xE73E' : L'\0', false, [] { app_send(MSG_WIN_SET_MODE, {g_app_mode == 1 ? 0 : 1}); }}); // each app in a window of its own
    else v.push_back({L"\u7ed3\u675f\u5e94\u7528", L'\xE711', true, [w] { if (AppWin* a = app_of(w)) end_app(*a); }}); // end the app
    pop_open(w, bar_below(w, BAR_MENU), v);
}
static void power_menu(HWND w) { // null: from the cards
    std::vector<PopItem> v;
    if (g_closing) v.push_back({L"\u5f3a\u5236\u7ed3\u675f", L'\xE7E8', true, [] { end_session(); }}); // end it at once
    else {
        v.push_back({L"\u5173\u673a", L'\xE7E8', true, [] { show_main(); shut_down(false); }});
        v.push_back({L"\u91cd\u65b0\u542f\u52a8", L'\xE777', false, [] { show_main(); shut_down(true); }});
    }
    POINT p;
    if (w) p = bar_below(w, BAR_POWER); else { GetCursorPos(&p); p.x += dp(g_frame, 20); p.y -= dp(g_frame, 80); }
    pop_open(w ? w : g_frame, p, v);
}
static void app_message(u32 type, const u8* data, size_t n) { // from Android
    const i32* v = (const i32*)data;
    AppWin* a = n >= 4 && g_apps.count(v[0]) ? g_apps[v[0]].get() : nullptr;
    switch (type) {
    case MSG_WIN_OPEN:
        if (n >= 16 && v[3] >= 0 && 16 + (size_t)v[3] <= n) app_open(v[0], v[1], v[2], std::string((const char*)data + 16, v[3]), std::string((const char*)data + 16 + v[3], n - 16 - v[3]));
        break;
    case MSG_WIN_ICON: if (a && n >= 8 + (size_t)v[1] * v[1] * 4) app_icon(*a, (const u32*)(data + 8), v[1]); break;
    case MSG_WIN_CLOSED: if (n >= 4) app_gone(v[0]); break;
    case MSG_WIN_FRONT: if (a && a->away) bring_back(*a); else if (a && a->behind) tab_show(a->frame); else if (a && IsWindowVisible(a->frame)) { if (IsIconic(a->frame)) ShowWindow(a->frame, SW_RESTORE); SetForegroundWindow(a->frame); } break;
    case MSG_WIN_TURN: if (a && n >= 8) app_turn(*a, v[1] != 0); break;
    case MSG_WIN_SIZED:
        if (n >= 8 && v[0] > 0 && v[1] > 0) {
            g_main.w = v[0]; g_main.h = v[1];
            std::ofstream(main_size_file()) << v[0] << ' ' << v[1] << '\n';
            InvalidateRect(g_window, nullptr, FALSE);
            if (g_curtain_until) g_curtain_until = GetTickCount64() + 420;
        }
        break;
    case MSG_WIN_HIDE: if (a) put_away(a->frame); break; // "back" in its first screen
    case MSG_WIN_MODE:
        g_app_mode = n >= 4 && v[0];
        g_main.changed = 1; // tell it, whatever it has
        g_main_told = {};
        app_config();
        break;
    }
}
// While Android arranges its main screen anew one would see all of it; a plain color is nicer, see gl_show.
static void curtain(bool on) {
    g_curtain_until = on ? GetTickCount64() + 1500 /* should Android not answer */ : 0;
    InvalidateRect(g_window, nullptr, FALSE);
    UpdateWindow(g_window);
}
static void main_tick() { // Android's main screen follows its window
    if (g_curtain_until && GetTickCount64() > g_curtain_until) curtain(false);
    if (!g_main.changed || g_main_sizing || g_app_mode < 0 || GetTickCount64() - g_main.changed < (g_main_quick ? 0 : 120) || IsIconic(g_frame) || !IsWindowVisible(g_frame)) return;
    g_main.changed = 0;
    g_main_quick = false;
    RECT c;
    GetClientRect(g_window, &c);
    double less = std::max({1.0, (double)c.right / g_sh->screen.width, (double)c.bottom / g_sh->screen.height}); // on a larger monitor: the same proportions, scaled up
    int w = std::clamp<int>((int)(c.right / less) & ~1, 200, g_sh->screen.width), h = std::clamp<int>((int)(c.bottom / less) & ~1, 200, g_sh->screen.height);
    if (w == g_main_told.cx && h == g_main_told.cy) return;
    if (g_main_told.cx) curtain(true); // not at the start
    g_main_told = {w, h};
    app_send(MSG_WIN_RESIZE, {0, w, h, (int)(GetDpiForWindow(g_frame) * 160 / 96 / less)});
}
static void app_tick() {
    main_tick();
    if (g_app_mode >= 0) app_config(false);
    for (auto& i : g_apps) {
        AppWin& a = *i.second;
        AppScreen* s = app_screen(a.display);
        if (a.away) continue;
        if (a.behind) {
            if (!a.asleep && GetTickCount64() - a.behind > 3000) { a.asleep = true; app_send(MSG_WIN_SLEEP, {a.display, 1}); }
            continue;
        }
        if (s && s->seq != a.seen && !IsIconic(a.frame)) app_paint(a);
        if (!a.resized || a.sizing || GetTickCount64() - a.resized < 80) continue;
        a.resized = 0;
        RECT c;
        GetClientRect(a.view, &c);
        int w = std::max<int>(c.right & ~1, 2), h = std::max<int>(c.bottom & ~1, 2);
        if (IsIconic(a.frame) || (w == a.w && h == a.h)) continue;
        a.w = w; a.h = h;
        app_send(MSG_WIN_RESIZE, {a.display, w, h, MulDiv(160, GetDpiForWindow(a.frame), 96)});
    }
}
