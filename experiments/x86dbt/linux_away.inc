// Apps whose window was put away, and the icon beside the clock that has them: a click shows them as cards in two
// columns, each with its last picture. Included by linux_windows.inc.

#include <shellapi.h> // the types; the functions are loaded here only
static HICON android_icon(int n) { // ours: a phone on green
    BITMAPINFO bi{{sizeof(BITMAPINFOHEADER), n, -n, 1, 32, BI_RGB}};
    u32* px = nullptr;
    HDC dc = CreateCompatibleDC(nullptr);
    HBITMAP color = CreateDIBSection(nullptr, &bi, DIB_RGB_COLORS, (void**)&px, nullptr, 0), mask = CreateBitmap(n, n, 1, 1, nullptr);
    HGDIOBJ old = SelectObject(dc, color);
    round_rect(dc, {0, 0, n, n}, n * 9 / 32, RGB(24, 160, 96));
    round_rect(dc, {n * 10 / 32, n * 6 / 32, n * 22 / 32, n * 26 / 32}, std::max(1, n * 3 / 32), RGB(255, 255, 255));
    round_rect(dc, {n * 12 / 32, n * 9 / 32, n * 20 / 32, n * 21 / 32}, 1, RGB(24, 160, 96));
    GdiFlush();
    SelectObject(dc, old);
    DeleteDC(dc);
    ICONINFO ii{TRUE, 0, 0, mask, color};
    HICON i = CreateIconIndirect(&ii);
    DeleteObject(color);
    DeleteObject(mask);
    return i;
}

static const UINT TRAY_MESSAGE = WM_APP + 1;
static bool g_tray = false;
static bool tray(DWORD what, const std::wstring& hint = L"") {
    static auto notify = (BOOL(WINAPI*)(DWORD, NOTIFYICONDATAW*))GetProcAddress(LoadLibraryA("shell32.dll"), "Shell_NotifyIconW");
    static HICON icon = android_icon(GetSystemMetrics(SM_CXSMICON) * 2);
    NOTIFYICONDATAW d{sizeof d};
    d.hWnd = g_frame;
    d.uID = 1;
    d.uFlags = NIF_MESSAGE | NIF_ICON | NIF_TIP | NIF_SHOWTIP;
    d.uCallbackMessage = TRAY_MESSAGE;
    d.hIcon = icon;
    wcscpy_s(d.szTip, L"Android");
    if (!hint.empty()) {
        d.uFlags |= NIF_INFO;
        wcscpy_s(d.szInfoTitle, L"Android");
        wcsncpy_s(d.szInfo, hint.c_str(), _TRUNCATE);
        d.dwInfoFlags = NIIF_NOSOUND | NIIF_RESPECT_QUIET_TIME;
    }
    return notify && notify(what, &d);
}
static void tray_show() { // also when Explorer starts again
    g_tray = tray(NIM_ADD);
    static auto allow = (BOOL(WINAPI*)(HWND, UINT, DWORD, void*))GetProcAddress(GetModuleHandleA("user32.dll"), "ChangeWindowMessageFilterEx");
    if (allow) allow(g_frame, RegisterWindowMessageA("TaskbarCreated"), 1, nullptr);
}
static void tray_remove() { if (g_tray) tray(NIM_DELETE); g_tray = false; }

// ---- The cards ----
struct Cards {
    HWND w = nullptr;
    int scroll = 0, height = 0;   // of all cards
    int over = 0, over_end = 0;   // displays; the button at the foot is -1 to -3
    struct Card { int display; RECT all, end; };
    std::vector<Card> cards;
    ULONGLONG closed = 0;
};
static Cards g_cards;
static const int CARDS_WIDTH = 348, CARDS_HEAD = 46, CARDS_FOOT = 50, CARD_LABEL = 36, CARDS_EDGE = 14, CARDS_GAP = 10;
static void bring_back(AppWin& a);
static void show_main() {
    if (tab_behind(g_frame)) { tab_show(g_frame); return; }
    if (HWND to = g_tabs_on && !IsWindowVisible(g_frame) ? tab_home() : nullptr; to && to != g_frame) { tab_join(g_frame, to); return; }
    ShowWindow(g_frame, IsIconic(g_frame) ? SW_RESTORE : SW_SHOW);
    SetForegroundWindow(g_frame);
}
static std::vector<AppWin*> apps_away() { // the last one first
    std::vector<AppWin*> v;
    for (auto& i : g_apps) if (i.second->away && !i.second->closing) v.push_back(i.second.get());
    std::sort(v.begin(), v.end(), [](AppWin* x, AppWin* y) { return x->away > y->away; });
    return v;
}
static void cards_place(HWND w) { // each below the shorter column
    g_cards.cards.clear();
    int wide = (dp(w, CARDS_WIDTH) - 2 * dp(w, CARDS_EDGE) - dp(w, CARDS_GAP)) / 2, y[2] = {};
    for (AppWin* a : apps_away()) {
        int k = y[1] < y[0], h = a->shot_w ? std::clamp<int>(MulDiv(wide, a->shot_h, a->shot_w), dp(w, 70), dp(w, 236)) : dp(w, 120);
        RECT r{dp(w, CARDS_EDGE) + k * (wide + dp(w, CARDS_GAP)), y[k], 0, y[k] + h + dp(w, CARD_LABEL)};
        r.right = r.left + wide;
        g_cards.cards.push_back({a->display, r, {r.right - dp(w, 42), r.bottom - dp(w, CARD_LABEL), r.right, r.bottom}});
        y[k] = r.bottom + dp(w, CARDS_GAP);
    }
    g_cards.height = std::max(y[0], y[1]);
}
static int cards_room(HWND w) { RECT c; GetClientRect(w, &c); return c.bottom - dp(w, CARDS_HEAD + CARDS_FOOT); }
static void cards_fit(HWND w) {
    cards_place(w);
    MONITORINFO mi{sizeof mi};
    GetMonitorInfoA(MonitorFromWindow(w, MONITOR_DEFAULTTONEAREST), &mi);
    int cx = dp(w, CARDS_WIDTH), room = std::min<int>(g_cards.cards.empty() ? dp(w, 76) : g_cards.height, (mi.rcWork.bottom - mi.rcWork.top) * 3 / 4), cy = room + dp(w, CARDS_HEAD + CARDS_FOOT);
    SetWindowPos(w, HWND_TOPMOST, mi.rcWork.right - cx - dp(w, 12), mi.rcWork.bottom - cy - dp(w, 12), cx, cy, SWP_NOACTIVATE);
    g_cards.scroll = std::clamp(g_cards.scroll, 0, std::max(0, g_cards.height - room));
    InvalidateRect(w, nullptr, FALSE);
}
static RECT cards_button(HWND w, int i) { // -1: the main screen, -2: end all, -3: shut down
    RECT c;
    GetClientRect(w, &c);
    int y = c.bottom - dp(w, CARDS_FOOT - 8), h = dp(w, 32);
    if (i == -1) return {dp(w, CARDS_EDGE), y, dp(w, CARDS_EDGE + 116), y + h};
    if (i == -2) return {dp(w, CARDS_EDGE + 124), y, dp(w, CARDS_EDGE + 124 + 88), y + h};
    return {c.right - dp(w, CARDS_EDGE + 40), y, c.right - dp(w, CARDS_EDGE), y + h};
}
static HBITMAP card_picture(AppWin& a, int cx, int cy) { // of that size: the upper part
    if (a.card && a.card_w == cx && a.card_h == cy) return a.card;
    if (a.card) DeleteObject(a.card);
    a.card = nullptr;
    if (!a.shot_w) return nullptr;
    BITMAPINFO to{{sizeof(BITMAPINFOHEADER), cx, -cy, 1, 32, BI_RGB}}, from{{sizeof(BITMAPINFOHEADER), a.shot_w, a.shot_h, 1, 32, BI_RGB}}; // OpenGL's has the lowest row first
    void* px = nullptr;
    HDC dc = CreateCompatibleDC(nullptr);
    a.card = CreateDIBSection(nullptr, &to, DIB_RGB_COLORS, &px, nullptr, 0);
    a.card_w = cx; a.card_h = cy;
    HGDIOBJ old = SelectObject(dc, a.card);
    SetStretchBltMode(dc, HALFTONE);
    SetBrushOrgEx(dc, 0, 0, nullptr);
    int rows = std::min<int>(a.shot_h, MulDiv(a.shot_w, cy, cx));
    StretchDIBits(dc, 0, 0, cx, cy, 0, a.shot_h - rows, a.shot_w, rows, a.shot.data(), &from, DIB_RGB_COLORS, SRCCOPY);
    SelectObject(dc, old);
    DeleteDC(dc);
    return a.card;
}
static void cards_paint(HWND w, HDC to) {
    RECT c;
    GetClientRect(w, &c);
    Offscreen o(to, c);
    bool light = windows_is_light();
    COLORREF back = light ? RGB(243, 243, 245) : RGB(32, 32, 35), card = light ? RGB(255, 255, 255) : RGB(48, 48, 53), text = light ? RGB(26, 26, 28) : RGB(238, 238, 241), dim = mix(back, text, 60);
    HBRUSH b = CreateSolidBrush(back);
    FillRect(o.dc, &c, b);
    int top = dp(w, CARDS_HEAD), foot = c.bottom - dp(w, CARDS_FOOT);
    for (auto& k : g_cards.cards) {
        if (!g_apps.count(k.display)) continue;
        AppWin& a = *g_apps[k.display];
        RECT r = k.all, e = k.end;
        OffsetRect(&r, 0, top - g_cards.scroll);
        OffsetRect(&e, 0, top - g_cards.scroll);
        if (r.bottom < top || r.top > foot) continue;
        bool over = g_cards.over == k.display;
        round_rect(o.dc, r, dp(w, 11), over ? mix(card, text, 9) : card);
        RECT pic{r.left, r.top, r.right, r.bottom - dp(w, CARD_LABEL)};
        if (HBITMAP p = card_picture(a, pic.right - pic.left, pic.bottom - pic.top)) round_rect(o.dc, pic, dp(w, 11), 0, 255, p, false);
        int n = dp(w, 17), x = r.left + dp(w, 9), y = pic.bottom + (dp(w, CARD_LABEL) - n) / 2;
        if (a.icon) DrawIconEx(o.dc, x, y, a.icon, n, n, 0, nullptr, DI_NORMAL);
        put_text(o.dc, a.label, {x + n + dp(w, 7), pic.bottom, e.left, r.bottom}, ui_font(w, 12), text, DT_LEFT | DT_END_ELLIPSIS);
        put_text(o.dc, L"\u7ed3\u675f", e, ui_font(w, 12), g_cards.over_end == k.display ? RED : dim, DT_CENTER); // end
    }
    RECT head{0, 0, c.right, top}, low{0, foot, c.right, c.bottom};
    FillRect(o.dc, &head, b);
    FillRect(o.dc, &low, b);
    DeleteObject(b);
    put_text(o.dc, L"\u540e\u53f0\u5e94\u7528", {dp(w, CARDS_EDGE + 2), dp(w, 2), c.right, top}, ui_font(w, 14, false, true), text, DT_LEFT); // apps in the background
    if (g_cards.cards.empty()) put_text(o.dc, L"\u6ca1\u6709\u6536\u8d77\u7684\u5e94\u7528", {0, top, c.right, foot}, ui_font(w, 13), dim, DT_CENTER); // none
    auto button = [&](int i, const wchar_t* label) {
        RECT r = cards_button(w, i);
        round_rect(o.dc, r, dp(w, 8), mix(back, text, g_cards.over == i ? 16 : 8));
        put_text(o.dc, label, r, ui_font(w, 12), text, DT_CENTER);
    };
    button(-1, L"\u5b89\u5353\u4e3b\u5c4f\u5e55"); // the main screen
    if (!g_cards.cards.empty()) button(-2, L"\u5168\u90e8\u7ed3\u675f"); // end all
    RECT r = cards_button(w, -3);
    round_rect(o.dc, r, dp(w, 8), g_cards.over == -3 ? RED : mix(back, RED, 16));
    put_text(o.dc, L"\xE7E8", r, ui_font(w, 14, true), g_cards.over == -3 ? RGB(255, 255, 255) : RED, DT_CENTER);
}
static void end_app(AppWin& a) {
    a.closing = true;
    tab_leave(a.frame);
    ShowWindow(a.frame, SW_HIDE);
    app_send(MSG_WIN_CLOSE, {a.display});
}
static void cards_close() { if (g_cards.w) DestroyWindow(g_cards.w); }
static LRESULT CALLBACK cards_proc(HWND w, UINT m, WPARAM a, LPARAM b) {
    POINT p{(short)LOWORD(b), (short)HIWORD(b)};
    auto find = [&](bool& end) {
        end = false;
        for (int i : {-1, -2, -3}) if (RECT r = cards_button(w, i); PtInRect(&r, p) && (i != -2 || !g_cards.cards.empty())) return i;
        RECT c;
        GetClientRect(w, &c);
        if (p.y < dp(w, CARDS_HEAD) || p.y >= c.bottom - dp(w, CARDS_FOOT)) return 0;
        POINT q{p.x, p.y - dp(w, CARDS_HEAD) + g_cards.scroll};
        for (auto& k : g_cards.cards) if (PtInRect(&k.all, q)) { end = PtInRect(&k.end, q); return k.display; }
        return 0;
    };
    auto look = [&](int over, int end) { if (over != g_cards.over || end != g_cards.over_end) { g_cards.over = over; g_cards.over_end = end; InvalidateRect(w, nullptr, FALSE); } };
    bool end;
    switch (m) {
    case WM_ERASEBKGND: return 1;
    case WM_PAINT: { PAINTSTRUCT ps; HDC dc = BeginPaint(w, &ps); cards_paint(w, dc); EndPaint(w, &ps); return 0; }
    case WM_PRINTCLIENT: cards_paint(w, (HDC)a); return 0;
    case WM_MOUSEMOVE: {
        TRACKMOUSEEVENT t{sizeof t, TME_LEAVE, w, 0};
        TrackMouseEvent(&t);
        int i = find(end);
        look(i, end ? i : 0);
        return 0;
    }
    case WM_MOUSELEAVE: look(0, 0); return 0;
    case WM_MOUSEWHEEL:
        g_cards.scroll = std::clamp(g_cards.scroll - MulDiv((short)HIWORD(a), dp(w, 90), 120), 0, std::max(0, g_cards.height - cards_room(w)));
        InvalidateRect(w, nullptr, FALSE);
        return 0;
    case WM_LBUTTONUP: case WM_MBUTTONUP: {
        int i = find(end);
        if (m == WM_MBUTTONUP) end = i > 0;
        if (i > 0 && g_apps.count(i)) {
            if (end) { end_app(*g_apps[i]); cards_fit(w); }
            else { cards_close(); bring_back(*g_apps[i]); }
        } else if (i == -1) { cards_close(); show_main(); }
        else if (i == -2) { for (AppWin* x : apps_away()) end_app(*x); cards_fit(w); }
        else if (i == -3) { cards_close(); power_menu(nullptr); }
        return 0;
    }
    case WM_KEYDOWN: if (a == VK_ESCAPE) DestroyWindow(w); return 0;
    case WM_ACTIVATE: if (LOWORD(a) == WA_INACTIVE && !getenv("X86DBT_FRONT")) PostMessageW(w, WM_CLOSE, 0, 0); return 0;
    case WM_DESTROY: if (g_cards.w == w) { g_cards.w = nullptr; g_cards.closed = GetTickCount64(); } return 0;
    }
    return DefWindowProcW(w, m, a, b);
}
static void cards_open() {
    if (g_cards.w) { cards_close(); return; }
    if (GetTickCount64() - g_cards.closed < 250) return; // the click on the icon has just closed it
    g_cards.w = floating_window(L"x86dbt-cards", cards_proc, nullptr);
    g_cards.scroll = g_cards.over = g_cards.over_end = 0;
    cards_fit(g_cards.w);
    ShowWindow(g_cards.w, SW_SHOW);
    SetForegroundWindow(g_cards.w);
}
static void cards_changed() { if (g_cards.w) cards_fit(g_cards.w); }

// ---- Away and back ----
static void put_away(HWND w) {
    if (!g_tray) tray_show();
    if (!g_tray) { ShowWindow(w, SW_MINIMIZE); return; } // nowhere to find it again
    AppWin* a = app_of(w);
    if (a) {
        if (a->away) return;
        app_paint(*a, true);
        a->away = GetTickCount64();
        app_send(MSG_WIN_SLEEP, {a->display, 1});
    }
    TabGroup* g = tabs_of(w);
    HWND next = g && g->active == w ? w : nullptr;
    tab_leave(w);
    if (next) next = tab_home();
    ShowWindow(w, SW_HIDE);
    if (next && next != w) SetForegroundWindow(next);
    cards_changed();
    std::string told = beside_exe("tray-hint"); // once is enough
    if (GetFileAttributesA(told.c_str()) == INVALID_FILE_ATTRIBUTES && tray(NIM_MODIFY, (a ? a->label : std::wstring(L"Android")) + L" \u8fd8\u5728\u540e\u53f0\uff0c\u70b9\u8fd9\u4e2a\u56fe\u6807\u53ef\u4ee5\u627e\u56de\u6216\u7ed3\u675f")) std::ofstream(told) << "1"; // still there, click here to get it back or to end it
}
static void bring_back(AppWin& a) {
    if (a.away) app_send(MSG_WIN_SLEEP, {a.display, 0});
    a.away = 0;
    a.shot.clear();
    a.shot.shrink_to_fit();
    a.shot_w = 0;
    if (a.card) { DeleteObject(a.card); a.card = nullptr; }
    app_appear(a);
    cards_changed();
}
