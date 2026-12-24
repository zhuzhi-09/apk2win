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
    ULONGLONG resized = 0;     // the display follows when this is a moment ago
    bool sizing = false, closing = false;
    RECT upright = {};         // where the window was before the app wanted to lie
    POINT tapped = {-1, -1};
};
static std::map<int, std::unique_ptr<AppWin>> g_apps; // by display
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
static void app_paint(AppWin& a) {
    AppScreen* s = app_screen(a.display);
    if (!s || g_sh->gl_state != 1) return;
    a.seen = s->seq;
    BufferRef b = app_picture(*s);
    if (!b) return;
    RECT c;
    GetClientRect(a.view, &c);
    if (gl_draw(a.view, c, b, &a.surface)) a.shown = b;
    if (!IsWindowVisible(a.frame) && !a.closing) { ShowWindow(a.frame, SW_SHOW); SetForegroundWindow(a.frame); }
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

static void app_config() { // what a new window is like: that of a phone, one unit of Android is 1/96 inch
    UINT dpi = GetDpiForWindow(g_frame);
    RECT area;
    SystemParametersInfoA(SPI_GETWORKAREA, 0, &area, 0);
    int h = std::min<int>(MulDiv(800, dpi, 96), (area.bottom - area.top) * 85 / 100 - nav_height(g_frame)), w = std::min<int>(MulDiv(412, dpi, 96), h);
    app_send(MSG_WIN_CONFIG, {w & ~1, h & ~1, MulDiv(160, dpi, 96)});
}
static void app_fit(AppWin& a, int w, int h) { // the window around a display of this size
    RECT r{0, 0, w, h + nav_height(a.frame)};
    AdjustWindowRectExForDpi(&r, WS_OVERLAPPEDWINDOW, FALSE, 0, GetDpiForWindow(a.frame));
    SetWindowPos(a.frame, nullptr, 0, 0, r.right - r.left, r.bottom - r.top, SWP_NOMOVE | SWP_NOZORDER | SWP_NOACTIVATE);
}

static LRESULT CALLBACK app_frame_proc(HWND w, UINT m, WPARAM p, LPARAM l) {
    AppWin* a = app_of(w);
    if (!a) return DefWindowProcW(w, m, p, l);
    switch (m) {
    case WM_SIZE:
        if (p == SIZE_MINIMIZED) return 0;
        MoveWindow(a->view, 0, 0, LOWORD(l), std::max(1, HIWORD(l) - nav_height(w)), TRUE);
        InvalidateRect(w, nullptr, FALSE);
        a->resized = GetTickCount64();
        return 0;
    case WM_ENTERSIZEMOVE: a->sizing = true; return 0;
    case WM_EXITSIZEMOVE: a->sizing = false; return 0;
    case WM_GETMINMAXINFO: { UINT d = GetDpiForWindow(w); ((MINMAXINFO*)l)->ptMinTrackSize = {MulDiv(240, d, 96), MulDiv(280, d, 96)}; return 0; }
    case WM_DPICHANGED: {
        RECT* r = (RECT*)l;
        SetWindowPos(w, nullptr, r->left, r->top, r->right - r->left, r->bottom - r->top, SWP_NOZORDER | SWP_NOACTIVATE);
        a->w = 0; // also when it has the same size
        a->resized = GetTickCount64();
        return 0;
    }
    case WM_ACTIVATE: if (LOWORD(p) != WA_INACTIVE) app_send(MSG_WIN_FOCUS, {a->display}); break;
    case WM_SETFOCUS: SetFocus(a->view); return 0;
    case WM_CLOSE: // as when it is swiped away on a phone
        a->closing = true;
        ShowWindow(w, SW_HIDE);
        app_send(MSG_WIN_CLOSE, {a->display});
        return 0;
    }
    if (LRESULT r; nav_message(w, m, p, l, &r)) return r;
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
    case WM_RBUTTONDOWN: SetFocus(w); break; // and the key "back", below
    }
    // The keyboard is one for all displays: Android gives the keys to the one with the focus.
    if ((m >= WM_KEYFIRST && m <= WM_KEYLAST) || m == WM_RBUTTONDOWN || m == WM_RBUTTONUP || m == WM_MBUTTONDOWN || m == WM_MBUTTONUP) if (input_message(w, m, p, l)) return 0;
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
    std::unique_ptr<AppWin> a = std::move(it->second);
    g_apps.erase(it);
    if (AppScreen* s = app_screen(display)) app_screen_free(*s);
    if (a->surface) gl_forget(a->surface);
    if (g_ime_window == a->view) ime_window(g_window);
    DestroyWindow(a->frame);
    if (a->icon) DestroyIcon(a->icon);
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
    SendMessageW(a.frame, WM_SETICON, ICON_BIG, (LPARAM)icon);
    SendMessageW(a.frame, WM_SETICON, ICON_SMALL, (LPARAM)icon);
}

static void app_turn(AppWin& a, bool lying) {
    bool was = a.upright.right > a.upright.left;
    if (lying == was || IsZoomed(a.frame)) return;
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

static const UINT APP_MODE_ITEM = 0x1010; // in the menu of the main window's title bar
static void app_message(u32 type, const u8* data, size_t n) { // from Android
    const i32* v = (const i32*)data;
    AppWin* a = n >= 4 && g_apps.count(v[0]) ? g_apps[v[0]].get() : nullptr;
    switch (type) {
    case MSG_WIN_OPEN:
        if (n >= 16 && v[3] >= 0 && 16 + (size_t)v[3] <= n) app_open(v[0], v[1], v[2], std::string((const char*)data + 16, v[3]), std::string((const char*)data + 16 + v[3], n - 16 - v[3]));
        break;
    case MSG_WIN_ICON: if (a && n >= 8 + (size_t)v[1] * v[1] * 4) app_icon(*a, (const u32*)(data + 8), v[1]); break;
    case MSG_WIN_CLOSED: if (n >= 4) app_gone(v[0]); break;
    case MSG_WIN_FRONT: if (a && IsWindowVisible(a->frame)) { if (IsIconic(a->frame)) ShowWindow(a->frame, SW_RESTORE); SetForegroundWindow(a->frame); } break;
    case MSG_WIN_TURN: if (a && n >= 8) app_turn(*a, v[1] != 0); break;
    case MSG_WIN_HIDE: if (a) ShowWindow(a->frame, SW_MINIMIZE); break; // "back" in its first screen
    case MSG_WIN_MODE:
        g_app_mode = n >= 4 && v[0];
        CheckMenuItem(GetSystemMenu(g_frame, FALSE), APP_MODE_ITEM, g_app_mode ? MF_CHECKED : MF_UNCHECKED);
        app_config();
        break;
    }
}
static void app_tick() {
    for (auto& i : g_apps) {
        AppWin& a = *i.second;
        AppScreen* s = app_screen(a.display);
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
