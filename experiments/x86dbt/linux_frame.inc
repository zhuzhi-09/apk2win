// The windows' own looks: a bar with Android's keys and the buttons of the window, in the color that the picture has at
// its top; menus; and the icon beside the clock with the apps that were put away. Included by linux_desktop.inc; all
// of this runs in the display helper.
//
// There is no "x": the arrow down puts a window away. Its app stops, as with the key "home", and is back at once.

static HICON android_icon(int n); // see linux_away.inc

// ---- Smooth shapes: GDI+, loaded only here, because a cloned process could not have it ----
struct GdiPlus {
    template <class F> static F get(const char* n) { static HMODULE m = LoadLibraryA("gdiplus.dll"); return (F)GetProcAddress(m, n); }
    bool ok = false;
#define GP(name, ...) int(WINAPI* name)(__VA_ARGS__) = get<int(WINAPI*)(__VA_ARGS__)>(#name)
    GP(GdiplusStartup, ULONG_PTR*, const void*, void*); GP(GdipCreateFromHDC, HDC, void**); GP(GdipDeleteGraphics, void*); GP(GdipSetSmoothingMode, void*, int); GP(GdipSetPixelOffsetMode, void*, int);
    GP(GdipCreatePath, int, void**); GP(GdipDeletePath, void*); GP(GdipAddPathArcI, void*, int, int, int, int, float, float); GP(GdipClosePathFigure, void*);
    GP(GdipCreateSolidFill, DWORD, void**); GP(GdipFillPath, void*, void*, void*); GP(GdipDeleteBrush, void*);
    GP(GdipCreateBitmapFromHBITMAP, HBITMAP, HPALETTE, void**); GP(GdipCreateTexture, void*, int, void**); GP(GdipTranslateTextureTransform, void*, float, float, int); GP(GdipDisposeImage, void*);
#undef GP
    GdiPlus() {
        struct { UINT32 version; void* debug; BOOL a, b; } in{1, nullptr, FALSE, FALSE};
        ULONG_PTR token;
        ok = GdiplusStartup && GdipTranslateTextureTransform && !GdiplusStartup(&token, &in, nullptr);
    }
};
static GdiPlus& gdip() { static GdiPlus g; return g; }
static DWORD argb(COLORREF c, int a = 255) { return (DWORD)a << 24 | GetRValue(c) << 16 | GetGValue(c) << 8 | GetBValue(c); }
// A rectangle with round corners (`bottom`: also the lower ones), of a color, or with a picture of its size.
static void round_rect(HDC dc, RECT r, int radius, COLORREF c, int alpha = 255, HBITMAP picture = nullptr, bool bottom = true) {
    GdiPlus& g = gdip();
    void *gr = nullptr, *path = nullptr, *brush = nullptr, *image = nullptr;
    if (!g.ok || g.GdipCreateFromHDC(dc, &gr)) { HBRUSH b = CreateSolidBrush(c); FillRect(dc, &r, b); DeleteObject(b); return; }
    g.GdipSetSmoothingMode(gr, 4);
    g.GdipSetPixelOffsetMode(gr, 4);
    g.GdipCreatePath(0, &path);
    int d = std::max(1, std::min<int>(radius * 2, std::min(r.right - r.left, r.bottom - r.top))), low = bottom ? d : 1;
    g.GdipAddPathArcI(path, r.left, r.top, d, d, 180, 90);
    g.GdipAddPathArcI(path, r.right - d, r.top, d, d, 270, 90);
    g.GdipAddPathArcI(path, r.right - low, r.bottom - low, low, low, 0, 90);
    g.GdipAddPathArcI(path, r.left, r.bottom - low, low, low, 90, 90);
    g.GdipClosePathFigure(path);
    if (picture && !g.GdipCreateBitmapFromHBITMAP(picture, nullptr, &image) && !g.GdipCreateTexture(image, 4 /* clamp */, &brush)) g.GdipTranslateTextureTransform(brush, (float)r.left, (float)r.top, 0);
    if (!brush) g.GdipCreateSolidFill(argb(c, alpha), &brush);
    g.GdipFillPath(gr, brush, path);
    g.GdipDeleteBrush(brush);
    if (image) g.GdipDisposeImage(image);
    g.GdipDeletePath(path);
    g.GdipDeleteGraphics(gr);
}

// ---- Drawing ----
static const COLORREF RED = RGB(229, 72, 77);
static int dp(HWND w, int n) { return MulDiv(n, (int)GetDpiForWindow(w), 96); }
static HFONT ui_font(HWND w, int size, bool icons = false, bool bold = false) { // kept: there are few
    static std::map<std::tuple<int, bool, bool>, HFONT> fonts;
    HFONT& f = fonts[{dp(w, size), icons, bold}];
    if (!f) {
        static const bool fluent = [] {
            bool there = false;
            HDC dc = GetDC(nullptr);
            EnumFontFamiliesW(dc, L"Segoe Fluent Icons", [](const LOGFONTW*, const TEXTMETRICW*, DWORD, LPARAM p) { *(bool*)p = true; return 0; }, (LPARAM)&there);
            ReleaseDC(nullptr, dc);
            return there;
        }();
        f = CreateFontW(-dp(w, size), 0, 0, 0, bold ? FW_SEMIBOLD : FW_NORMAL, 0, 0, 0, DEFAULT_CHARSET, 0, 0, CLEARTYPE_QUALITY, 0, icons ? fluent ? L"Segoe Fluent Icons" : L"Segoe MDL2 Assets" : L"Microsoft YaHei UI");
    }
    return f;
}
static SIZE put_text(HDC dc, const std::wstring& s, RECT r, HFONT f, COLORREF c, UINT how) {
    HGDIOBJ old = SelectObject(dc, f);
    SetBkMode(dc, TRANSPARENT);
    SetTextColor(dc, c);
    DrawTextW(dc, s.data(), (int)s.size(), &r, how | DT_VCENTER | DT_SINGLELINE | DT_NOPREFIX);
    SIZE z{};
    GetTextExtentPoint32W(dc, s.data(), (int)s.size(), &z);
    SelectObject(dc, old);
    return z;
}
static COLORREF mix(COLORREF a, COLORREF b, int percent) { // of b
    auto m = [&](int x, int y) { return x + (y - x) * percent / 100; };
    return RGB(m(GetRValue(a), GetRValue(b)), m(GetGValue(a), GetGValue(b)), m(GetBValue(a), GetBValue(b)));
}
static bool is_light(COLORREF c) { return GetRValue(c) * 299 + GetGValue(c) * 587 + GetBValue(c) * 114 > 150000; }
static bool windows_is_light() { // as Windows has it for apps
    DWORD v = 1, n = sizeof v;
    RegGetValueA(HKEY_CURRENT_USER, "Software\\Microsoft\\Windows\\CurrentVersion\\Themes\\Personalize", "AppsUseLightTheme", RRF_RT_REG_DWORD, nullptr, &v, &n);
    return v != 0;
}
struct Offscreen { // so that nothing flickers
    HDC to, dc; RECT r; HBITMAP b; HGDIOBJ old;
    Offscreen(HDC t, RECT rect) : to(t), dc(CreateCompatibleDC(t)), r(rect), b(CreateCompatibleBitmap(t, std::max<int>(1, r.right - r.left), std::max<int>(1, r.bottom - r.top))) { old = SelectObject(dc, b); SetViewportOrgEx(dc, -r.left, -r.top, nullptr); }
    ~Offscreen() { SetViewportOrgEx(dc, 0, 0, nullptr); BitBlt(to, r.left, r.top, r.right - r.left, r.bottom - r.top, dc, 0, 0, SRCCOPY); SelectObject(dc, old); DeleteObject(b); DeleteDC(dc); }
};
static void dwm_set(HWND w, DWORD what, DWORD value) {
    static auto set = (HRESULT(WINAPI*)(HWND, DWORD, const void*, DWORD))GetProcAddress(LoadLibraryA("dwmapi.dll"), "DwmSetWindowAttribute");
    if (set) set(w, what, &value, sizeof value);
}

// ---- A menu ----
struct PopItem { std::wstring text; wchar_t icon; bool danger; std::function<void()> act; };
struct Pop { HWND w = nullptr; std::vector<PopItem> items; int over = -1; };
static Pop g_pop;
static const int POP_ROW = 34, POP_EDGE = 5;
static LRESULT CALLBACK pop_proc(HWND w, UINT m, WPARAM a, LPARAM b) {
    auto at = [&](LPARAM l) { int y = (short)HIWORD(l) - dp(w, POP_EDGE), i = y < 0 ? -1 : y / dp(w, POP_ROW); RECT c; GetClientRect(w, &c); return (short)LOWORD(l) < 0 || (short)LOWORD(l) >= c.right || i >= (int)g_pop.items.size() ? -1 : i; };
    auto choose = [&](int i) {
        std::function<void()> act = i >= 0 ? g_pop.items[i].act : nullptr;
        DestroyWindow(w);
        if (act) act();
    };
    switch (m) {
    case WM_ERASEBKGND: return 1;
    case WM_PAINT: case WM_PRINTCLIENT: {
        PAINTSTRUCT ps;
        HDC to = m == WM_PAINT ? BeginPaint(w, &ps) : (HDC)a;
        RECT c;
        GetClientRect(w, &c);
        {
            Offscreen o(to, c);
            bool light = windows_is_light();
            COLORREF back = light ? RGB(249, 249, 249) : RGB(44, 44, 48), text = light ? RGB(28, 28, 28) : RGB(240, 240, 242);
            HBRUSH br = CreateSolidBrush(back);
            FillRect(o.dc, &c, br);
            DeleteObject(br);
            for (int i = 0; i < (int)g_pop.items.size(); i++) {
                RECT r{dp(w, POP_EDGE), dp(w, POP_EDGE + i * POP_ROW), c.right - dp(w, POP_EDGE), dp(w, POP_EDGE + (i + 1) * POP_ROW)};
                if (i == g_pop.over) round_rect(o.dc, r, dp(w, 5), mix(back, g_pop.items[i].danger ? RED : text, g_pop.items[i].danger ? 18 : 9));
                COLORREF col = g_pop.items[i].danger ? RED : text;
                RECT ic{r.left + dp(w, 8), r.top, r.left + dp(w, 28), r.bottom}, tx{r.left + dp(w, 36), r.top, r.right, r.bottom};
                if (g_pop.items[i].icon) put_text(o.dc, std::wstring(1, g_pop.items[i].icon), ic, ui_font(w, 14, true), col, DT_CENTER);
                put_text(o.dc, g_pop.items[i].text, tx, ui_font(w, 13), col, DT_LEFT);
            }
        }
        if (m == WM_PAINT) EndPaint(w, &ps);
        return 0;
    }
    case WM_MOUSEMOVE: {
        TRACKMOUSEEVENT t{sizeof t, TME_LEAVE, w, 0};
        TrackMouseEvent(&t);
        if (int i = at(b); i != g_pop.over) { g_pop.over = i; InvalidateRect(w, nullptr, FALSE); }
        return 0;
    }
    case WM_MOUSELEAVE: g_pop.over = -1; InvalidateRect(w, nullptr, FALSE); return 0;
    case WM_LBUTTONUP: if (int i = at(b); i >= 0) choose(i); return 0;
    case WM_KEYDOWN: {
        int n = (int)g_pop.items.size();
        if (a == VK_ESCAPE) DestroyWindow(w);
        else if (a == VK_RETURN) choose(g_pop.over);
        else if (a == VK_DOWN || a == VK_UP) { g_pop.over = (g_pop.over < 0 && a == VK_UP ? n - 1 : g_pop.over + (a == VK_DOWN ? 1 : n - 1)) % n; InvalidateRect(w, nullptr, FALSE); }
        return 0;
    }
    case WM_ACTIVATE: if (LOWORD(a) == WA_INACTIVE && !getenv("X86DBT_FRONT")) PostMessageW(w, WM_CLOSE, 0, 0); return 0;
    case WM_DESTROY: if (g_pop.w == w) g_pop.w = nullptr; return 0;
    }
    return DefWindowProcW(w, m, a, b);
}
static HWND floating_window(const wchar_t* name, WNDPROC proc, HWND owner) {
    HINSTANCE self = GetModuleHandleA(nullptr);
    WNDCLASSW c{CS_DROPSHADOW, proc, 0, 0, self, nullptr, LoadCursorA(nullptr, (LPCSTR)IDC_ARROW), nullptr, nullptr, name};
    RegisterClassW(&c); // or it is there already
    HWND w = CreateWindowExW(WS_EX_TOOLWINDOW | WS_EX_TOPMOST, name, L"", WS_POPUP, 0, 0, 10, 10, owner, nullptr, self, nullptr);
    dwm_set(w, 33, 2); // round corners
    return w;
}
static void pop_open(HWND owner, POINT right_top, std::vector<PopItem> items) { // on the screen
    if (g_pop.w) DestroyWindow(g_pop.w);
    HWND w = floating_window(L"x86dbt-menu", pop_proc, owner);
    g_pop = {w, std::move(items), -1};
    HDC dc = GetDC(w);
    int wide = 0;
    for (auto& i : g_pop.items) wide = std::max<int>(wide, put_text(dc, i.text, {}, ui_font(owner, 13), 0, DT_NOCLIP | DT_CALCRECT).cx);
    ReleaseDC(w, dc);
    int cx = wide + dp(owner, 36 + 2 * POP_EDGE + 20), cy = dp(owner, 2 * POP_EDGE + POP_ROW * (int)g_pop.items.size());
    MONITORINFO mi{sizeof mi};
    GetMonitorInfoA(MonitorFromPoint(right_top, MONITOR_DEFAULTTONEAREST), &mi);
    int x = std::clamp<int>(right_top.x - cx, mi.rcWork.left, mi.rcWork.right - cx), y = std::clamp<int>(right_top.y, mi.rcWork.top, mi.rcWork.bottom - cy);
    SetWindowPos(w, HWND_TOPMOST, x, y, cx, cy, SWP_SHOWWINDOW);
    SetForegroundWindow(w);
}

// ---- The bar ----
enum BarItem { BAR_NONE = -1, BAR_BACK, BAR_HOME, BAR_RECENTS, BAR_POWER, BAR_MENU, BAR_MIN, BAR_MAX, BAR_AWAY, BAR_TABS = 100 /* and on: the tabs, see linux_tabs.inc */ };
static const wchar_t bar_icons[] = {0xE72B, 0xE80F, 0xE7C4, 0xE7E8, 0xE712, 0xE921, 0xE922, 0xE70D};
static const int bar_keys[] = {158, 172, 580}; // Linux' key codes
static HWND g_bar_window = nullptr; // where the mouse is
static int g_bar_over = BAR_NONE, g_bar_down = BAR_NONE;
struct BarLook { COLORREF color = RGB(28, 28, 32), next = 0; ULONGLONG looked = 0; HICON icon = nullptr; };
static std::map<HWND, BarLook> g_bars;
static void put_away(HWND w);     // see linux_windows.inc
static void tabs_away(HWND w);    // see linux_tabs.inc
static std::vector<RECT> tab_rects(HWND w);
static void tabs_paint(HWND w, HDC dc, COLORREF back, COLORREF text, int strength);
static void tab_down(HWND bar, int i, POINT p);
static bool tab_move(HWND bar, POINT p);
static void tab_menu(HWND bar, int i);
static HWND tab_window(HWND bar, int i);
static void tab_released();
extern HWND g_drop;
static void bar_menu(HWND w);
static void power_menu(HWND w);
static int bar_height(HWND w) { return dp(w, 36); }
static std::vector<std::pair<int, RECT>> bar_buttons(HWND w) {
    RECT c;
    GetClientRect(w, &c);
    bool main = w == g_frame;
    std::vector<int> left = main ? std::vector<int>{BAR_BACK, BAR_HOME, BAR_RECENTS} : std::vector<int>{BAR_BACK}, right{BAR_AWAY, BAR_MAX, BAR_MIN, BAR_MENU};
    if (main) right.push_back(BAR_POWER);
    int h = bar_height(w), each = std::min<int>(dp(w, main ? 38 : 40), c.right / (int)(left.size() + right.size() + 1)), x = 0;
    std::vector<std::pair<int, RECT>> v;
    for (int i : left) { v.push_back({i, {x, 0, x + each, h}}); x += each; }
    x = c.right;
    for (int i : right) { v.push_back({i, {x - each, 0, x, h}}); x -= each; }
    return v;
}
static int bar_at(HWND w, POINT p) {
    for (auto& i : bar_buttons(w)) if (PtInRect(&i.second, p)) return i.first;
    std::vector<RECT> tabs = tab_rects(w);
    for (size_t i = 0; i < tabs.size(); i++) if (PtInRect(&tabs[i], p)) return BAR_TABS + (int)i;
    return BAR_NONE;
}
static void bar_paint(HWND w, HDC to) {
    RECT c;
    GetClientRect(w, &c);
    c.bottom = bar_height(w);
    Offscreen o(to, c);
    BarLook& look = g_bars[w];
    bool front = GetActiveWindow() == w || g_pop.w;
    COLORREF back = look.color, text = is_light(back) ? RGB(24, 24, 26) : RGB(236, 236, 240), dim = mix(back, text, front ? 88 : 50);
    HBRUSH b = CreateSolidBrush(back);
    FillRect(o.dc, &c, b);
    DeleteObject(b);
    LONG from = 0, until = c.right;
    for (auto& i : bar_buttons(w)) {
        RECT r = i.second;
        if (i.first <= BAR_RECENTS) from = std::max(from, r.right); else until = std::min(until, r.left);
        bool over = g_bar_window == w && g_bar_over == i.first, down = g_bar_window == w && g_bar_down == i.first, power = i.first == BAR_POWER;
        RECT spot{r.left + dp(w, 3), r.top + dp(w, 4), r.right - dp(w, 3), r.bottom - dp(w, 4)};
        if (over || down) round_rect(o.dc, spot, dp(w, 6), power ? RED : mix(back, text, down ? 20 : 11));
        wchar_t icon = i.first == BAR_MAX && IsZoomed(w) ? 0xE923 : bar_icons[i.first];
        bool small = i.first == BAR_MIN || i.first == BAR_MAX;
        put_text(o.dc, std::wstring(1, icon), r, ui_font(w, small ? 11 : 14, true), power ? over || down ? RGB(255, 255, 255) : RED : dim, DT_CENTER);
    }
    if (g_drop == w) { // it would take the window that is being moved over it
        RECT all{from + dp(w, 2), dp(w, 3), until - dp(w, 2), c.bottom - dp(w, 3)};
        round_rect(o.dc, all, dp(w, 7), RGB(76, 139, 245), 90);
    }
    if (!tab_rects(w).empty()) { tabs_paint(w, o.dc, back, text, front ? 88 : 50); return; }
    if (look.icon) {
        int n = dp(w, 18);
        from += dp(w, 4);
        if (from + n <= until) DrawIconEx(o.dc, from, (c.bottom - n) / 2, w == g_frame ? android_icon(n) : look.icon, n, n, 0, nullptr, DI_NORMAL);
        from += n;
    }
    wchar_t title[300];
    int n = GetWindowTextW(w, title, 300);
    std::wstring s(title, n);
    if (size_t k = s.find(L" - "); w == g_frame && k != s.npos) s = s.substr(k + 3); // what it is doing
    put_text(o.dc, s, {from + dp(w, 8), 0, until - dp(w, 4), c.bottom}, ui_font(w, 13), dim, DT_LEFT | DT_END_ELLIPSIS);
}
static void bar_redraw(HWND w) {
    RECT c;
    if (!w || !GetClientRect(w, &c)) return;
    c.bottom = bar_height(w);
    InvalidateRect(w, &c, FALSE);
}
static void bar_state(HWND w, int over, int down) {
    if (w == g_bar_window && over == g_bar_over && down == g_bar_down) return;
    if (g_bar_window != w) bar_redraw(g_bar_window);
    g_bar_window = w; g_bar_over = over; g_bar_down = down;
    bar_redraw(w);
}
static COLORREF bar_color_of(HWND w) { return g_bars[w].color; }
static bool bar_wants_color(HWND w) { return GetTickCount64() - g_bars[w].looked > 300; }
static void bar_color(HWND w, const std::vector<u32>& row) { // the topmost pixels of the picture, as RGBA
    if (row.empty()) return;
    auto near_to = [](u32 a, u32 b, int d) { for (int s = 0; s < 24; s += 8) if (std::abs((int)(a >> s & 255) - (int)(b >> s & 255)) > d) return false; return true; };
    u32 best = 0;
    size_t most = 0;
    for (int k = 1; k < 10; k += 2) {
        u32 x = row[row.size() * k / 10];
        size_t n = std::count_if(row.begin(), row.end(), [&](u32 y) { return near_to(x, y, 10); });
        if (n > most) { most = n; best = x; }
    }
    if (most * 2 < row.size()) { // a photo
        u64 s[3] = {};
        for (u32 x : row) for (int i = 0; i < 3; i++) s[i] += x >> i * 8 & 255;
        best = (u32)(s[0] / row.size() | s[1] / row.size() << 8 | s[2] / row.size() << 16);
    }
    BarLook& l = g_bars[w];
    l.looked = GetTickCount64();
    COLORREF c = best & 0xFFFFFF; // the same order
    bool again = near_to(c, l.next, 8); // twice in a row, or it would flicker while something goes by
    l.next = c;
    if (!again || near_to(c, l.color, 3)) return;
    l.color = c;
    dwm_set(w, 34, mix(c, is_light(c) ? 0 : RGB(255, 255, 255), 14)); // the thin line around the window
    bar_redraw(w);
}
static SIZE frame_edges(HWND w) { // of what Windows still has around the window, and nobody sees: to take hold of it
    UINT d = GetDpiForWindow(w);
    int pad = GetSystemMetricsForDpi(SM_CXPADDEDBORDER, d);
    return {GetSystemMetricsForDpi(SM_CXFRAME, d) + pad, GetSystemMetricsForDpi(SM_CYFRAME, d) + pad};
}
static SIZE frame_size(HWND w, int cx, int cy) { SIZE e = frame_edges(w); return {cx + 2 * e.cx, cy + bar_height(w) + e.cy}; } // around a picture of this size
static bool bar_message(HWND w, UINT m, WPARAM a, LPARAM b, LRESULT* result) { // of a window with the bar; true: done
    *result = 0;
    POINT p{(short)LOWORD(b), (short)HIWORD(b)};
    switch (m) {
    case WM_NCCALCSIZE: {
        if (!a) return false;
        RECT& r = ((NCCALCSIZE_PARAMS*)b)->rgrc[0];
        SIZE e = frame_edges(w);
        r.left += e.cx; r.right -= e.cx; r.bottom -= e.cy;
        if (IsZoomed(w)) r.top += e.cy; // else it would be above the screen
        return true;
    }
    case WM_NCHITTEST: {
        RECT c;
        GetClientRect(w, &c);
        ScreenToClient(w, &p);
        if (!PtInRect(&c, p)) return false;
        if (p.y < dp(w, 4) && !IsZoomed(w)) *result = p.x < dp(w, 10) ? HTTOPLEFT : p.x >= c.right - dp(w, 10) ? HTTOPRIGHT : HTTOP;
        else if (p.y >= bar_height(w)) *result = HTCLIENT;
        else { int i = bar_at(w, p); *result = i == BAR_MAX ? HTMAXBUTTON /* so Windows offers its layouts */ : i == BAR_NONE ? HTCAPTION : HTCLIENT; }
        return true;
    }
    case WM_NCACTIVATE: *result = DefWindowProcW(w, m, a, -1); bar_redraw(w); return true;
    case WM_SETTEXT: *result = DefWindowProcW(w, m, a, b); bar_redraw(w); return true;
    case WM_NCMOUSEMOVE: {
        bar_state(w, a == HTMAXBUTTON ? BAR_MAX : BAR_NONE, a == HTMAXBUTTON ? g_bar_down : BAR_NONE);
        TRACKMOUSEEVENT t{sizeof t, TME_LEAVE | TME_NONCLIENT, w, 0};
        TrackMouseEvent(&t);
        return false;
    }
    case WM_NCMOUSELEAVE: bar_state(w, BAR_NONE, BAR_NONE); return false;
    case WM_NCLBUTTONDOWN: case WM_NCLBUTTONDBLCLK: if (a != HTMAXBUTTON) return false; bar_state(w, BAR_MAX, BAR_MAX); return true;
    case WM_NCLBUTTONUP:
        if (a != HTMAXBUTTON) return false;
        if (g_bar_down == BAR_MAX) ShowWindow(w, IsZoomed(w) ? SW_RESTORE : SW_MAXIMIZE);
        bar_state(w, BAR_NONE, BAR_NONE);
        return true;
    case WM_NCRBUTTONDOWN: return a == HTCAPTION || a == HTMAXBUTTON;
    case WM_NCRBUTTONUP: if (a != HTCAPTION && a != HTMAXBUTTON) return false; bar_menu(w); return true;
    case WM_ERASEBKGND: *result = 1; return true;
    case WM_PAINT: { PAINTSTRUCT ps; HDC dc = BeginPaint(w, &ps); bar_paint(w, dc); EndPaint(w, &ps); return true; }
    case WM_PRINTCLIENT: bar_paint(w, (HDC)a); return true;
    case WM_MOUSEMOVE: {
        TRACKMOUSEEVENT t{sizeof t, TME_LEAVE, w, 0};
        TrackMouseEvent(&t);
        if (!(a & MK_LBUTTON)) tab_released();
        else if (tab_move(w, p)) return true;
        bar_state(w, bar_at(w, p), g_bar_window == w ? g_bar_down : BAR_NONE);
        return true;
    }
    case WM_MBUTTONUP: if (int i = bar_at(w, p); i >= BAR_TABS) put_away(tab_window(w, i - BAR_TABS)); return true;
    case WM_RBUTTONUP: if (int i = bar_at(w, p); i >= BAR_TABS) tab_menu(w, i - BAR_TABS); return true;
    case WM_MOUSELEAVE: bar_state(w, BAR_NONE, g_bar_window == w ? g_bar_down : BAR_NONE); return true;
    case WM_LBUTTONDOWN:
        if (int i = bar_at(w, p); i >= BAR_TABS) tab_down(w, i - BAR_TABS, p);
        else if (i != BAR_NONE) { SetCapture(w); bar_state(w, i, i); if (i <= BAR_RECENTS) key(bar_keys[i], true); } // held down it means more to Android, too
        return true;
    case WM_LBUTTONUP: case WM_CAPTURECHANGED: {
        tab_released();
        int i = g_bar_window == w ? g_bar_down : BAR_NONE;
        if (i == BAR_NONE) { if (m == WM_LBUTTONUP && GetCapture() == w) ReleaseCapture(); return true; }
        bool hit = m == WM_LBUTTONUP && bar_at(w, p) == i;
        bar_state(w, m == WM_LBUTTONUP ? bar_at(w, p) : BAR_NONE, BAR_NONE);
        if (i <= BAR_RECENTS) key(bar_keys[i], false);
        if (m == WM_LBUTTONUP) ReleaseCapture();
        if (!hit) return true;
        if (i == BAR_MIN) ShowWindow(w, SW_MINIMIZE);
        if (i == BAR_AWAY) tabs_away(w);
        if (i == BAR_MENU) bar_menu(w);
        if (i == BAR_POWER) power_menu(w);
        return true;
    }
    }
    return false;
}
static POINT bar_below(HWND w, int item) { // where its menu goes
    POINT p{};
    for (auto& i : bar_buttons(w)) if (i.first == item) p = {i.second.right, i.second.bottom};
    ClientToScreen(w, &p);
    return p;
}
