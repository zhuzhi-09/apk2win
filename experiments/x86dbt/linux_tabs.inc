// Windows of apps as tabs of one, like those of a browser. Included by linux_windows.inc.
//
// Each app keeps its window. Those of a group have the same place, only the active one is shown, and its bar shows a tab
// for each. So a tab that is pulled out is a window at once, and nothing else has to know of tabs. An app behind another
// one sleeps after a while, as if it was put away.

struct TabGroup { std::vector<HWND> tabs; HWND active = nullptr; }; // of two and more
static std::list<TabGroup> g_groups;
static bool g_tabs_on = true;        // new apps come as tabs, else in windows of their own
static HWND g_last_front = nullptr;  // of ours, the one that was used last
static struct { HWND w = nullptr; POINT from{}; } g_tab_drag;
HWND g_drop = nullptr;               // the window that would take the one being moved
static std::string tabs_file() { return beside_exe("no-tabs"); }

static TabGroup* tabs_of(HWND w) {
    for (auto& g : g_groups) if (std::find(g.tabs.begin(), g.tabs.end(), w) != g.tabs.end()) return &g;
    return nullptr;
}
static bool tab_behind(HWND w) { TabGroup* g = tabs_of(w); return g && g->active != w; }
static std::vector<RECT> tab_rects(HWND w) { // in the bar of w
    std::vector<RECT> v;
    TabGroup* g = tabs_of(w);
    if (!g) return v;
    LONG from = 0, until = LONG_MAX;
    for (auto& i : bar_buttons(w)) if (i.first <= BAR_RECENTS) from = std::max(from, i.second.right); else until = std::min(until, i.second.left);
    from += dp(w, 4);
    until -= dp(w, 28); // to take hold of the window
    int n = (int)g->tabs.size(), each = std::clamp<int>((until - from) / n, 1, dp(w, 170));
    for (int i = 0; i < n; i++) v.push_back({from + i * each, 0, from + (i + 1) * each, bar_height(w)});
    return v;
}
static std::wstring tab_label(HWND w) {
    wchar_t title[300];
    std::wstring s(title, GetWindowTextW(w, title, 300));
    if (w != g_frame) return s;
    size_t k = s.find(L" - ");
    return k == s.npos ? L"\u4e3b\u5c4f\u5e55" : s.substr(k + 3); // the main screen, or what it is doing
}
static void tabs_paint(HWND w, HDC dc, COLORREF back, COLORREF text, int strength) {
    TabGroup* g = tabs_of(w);
    std::vector<RECT> v = tab_rects(w);
    for (size_t i = 0; i < v.size(); i++) {
        HWND t = g->tabs[i];
        RECT r = v[i], spot{r.left + dp(w, 2), dp(w, 4), r.right - dp(w, 2), r.bottom - dp(w, 4)};
        bool over = g_bar_window == w && g_bar_over == BAR_TABS + (int)i;
        if (t == g->active || over) round_rect(dc, spot, dp(w, 6), mix(back, text, t == g->active ? 14 : 7));
        int n = dp(w, 16), x = spot.left + dp(w, 8);
        bool narrow = r.right - r.left < dp(w, 60);
        if (narrow) x = (spot.left + spot.right - n) / 2;
        if (HICON icon = t == g_frame ? android_icon(n) : g_bars[t].icon) DrawIconEx(dc, x, (r.bottom - n) / 2, icon, n, n, 0, nullptr, DI_NORMAL);
        if (!narrow) put_text(dc, tab_label(t), {x + n + dp(w, 7), 0, spot.right - dp(w, 6), r.bottom}, ui_font(w, 12), mix(back, text, t == g->active ? strength : strength * 7 / 10), DT_LEFT | DT_END_ELLIPSIS);
    }
}

static void tab_state(HWND w, bool behind) { // it goes behind another one, or comes to the front
    AppWin* a = app_of(w);
    if (!a) return;
    if (behind) { if (!a->behind) a->behind = GetTickCount64(); return; }
    a->behind = 0;
    if (a->asleep) { a->asleep = false; app_send(MSG_WIN_SLEEP, {a->display, 0}); }
}
static void same_place(HWND w, HWND as, bool show) { // where the other one is, and as large
    RECT r;
    dwm_set(w, 3, 1); // no animation
    if (IsZoomed(as)) {
        WINDOWPLACEMENT p{sizeof p};
        GetWindowPlacement(as, &p);
        p.showCmd = show ? SW_SHOWMAXIMIZED : SW_HIDE;
        SetWindowPlacement(w, &p);
    } else {
        if (IsZoomed(w) || IsIconic(w)) ShowWindow(w, SW_SHOWNOACTIVATE);
        GetWindowRect(as, &r);
        SetWindowPos(w, nullptr, r.left, r.top, r.right - r.left, r.bottom - r.top, SWP_NOZORDER | SWP_NOACTIVATE | (show ? SWP_SHOWWINDOW : 0));
    }
    bool top = GetWindowLongW(as, GWL_EXSTYLE) & WS_EX_TOPMOST;
    if (top != !!(GetWindowLongW(w, GWL_EXSTYLE) & WS_EX_TOPMOST)) SetWindowPos(w, top ? HWND_TOPMOST : HWND_NOTOPMOST, 0, 0, 0, 0, SWP_NOMOVE | SWP_NOSIZE | SWP_NOACTIVATE);
    dwm_set(w, 3, 0);
}
static void hide_quietly(HWND w) { dwm_set(w, 3, 1); ShowWindow(w, SW_HIDE); dwm_set(w, 3, 0); }
static void tab_show(HWND w) {
    TabGroup* g = tabs_of(w);
    if (!g || g->active == w) return;
    HWND was = g->active;
    bool iconic = IsIconic(was);
    if (iconic) ShowWindow(was, SW_RESTORE);
    g->active = w;
    tab_state(w, false);
    same_place(w, was, true);
    SetForegroundWindow(w);
    hide_quietly(was);
    tab_state(was, true);
    bar_redraw(w);
}
// Out of its group, which goes on without it. The window itself stays as it is.
static void tab_leave(HWND w) {
    TabGroup* g = tabs_of(w);
    if (!g) return;
    size_t i = std::find(g->tabs.begin(), g->tabs.end(), w) - g->tabs.begin();
    g->tabs.erase(g->tabs.begin() + i);
    if (g->active == w) {
        HWND next = g->tabs[std::min(i, g->tabs.size() - 1)];
        g->active = next;
        tab_state(next, false);
        same_place(next, w, IsWindowVisible(w) && !IsIconic(w));
        if (IsIconic(w)) ShowWindow(next, SW_SHOWMINNOACTIVE);
        bar_redraw(next);
    } else { tab_state(w, false); bar_redraw(g->active); }
    if (g->tabs.size() < 2) g_groups.remove_if([&](TabGroup& x) { return &x == g; });
}
static void tab_join(HWND w, HWND to, int at = -1) { // w becomes a tab next to `to`, and the one that is seen
    if (w == to || (tabs_of(w) && tabs_of(w) == tabs_of(to))) return;
    tab_leave(w);
    TabGroup* g = tabs_of(to);
    if (!g) { g_groups.push_back({{to}, to}); g = &g_groups.back(); }
    if (at < 0 || at > (int)g->tabs.size()) at = (int)g->tabs.size();
    if (at == 0 && g->tabs[0] == g_frame) at = 1; // the main screen stays the first
    g->tabs.insert(w == g_frame ? g->tabs.begin() : g->tabs.begin() + at, w);
    if (AppWin* a = app_of(w)) a->upright = {};
    tab_show(w);
}
static HWND tab_home() { // where a new app goes: the window that was used last, if it is seen
    for (HWND w : {g_last_front, g_frame}) {
        if (!w || !IsWindow(w)) continue;
        TabGroup* g = tabs_of(w);
        HWND s = g ? g->active : w;
        if (IsWindowVisible(s)) return s;
    }
    for (auto& i : g_apps) if (IsWindowVisible(i.second->frame)) return i.second->frame;
    return nullptr;
}
static void app_appear(AppWin& a) { // with its first picture, or when it comes back
    HWND to = g_tabs_on && !tabs_of(a.frame) ? tab_home() : nullptr;
    if (to && to != a.frame) { tab_join(a.frame, to); return; }
    ShowWindow(a.frame, IsIconic(a.frame) ? SW_RESTORE : SW_SHOW);
    SetForegroundWindow(a.frame);
}
static void tab_out(HWND w, POINT at, bool held) { // to a window of its own, there; `held`: the mouse has it
    if (!tabs_of(w)) return;
    RECT r;
    GetWindowRect(w, &r);
    LONG cx = r.right - r.left, cy = r.bottom - r.top;
    if (IsZoomed(w)) {
        WINDOWPLACEMENT p{sizeof p};
        GetWindowPlacement(w, &p);
        cx = p.rcNormalPosition.right - p.rcNormalPosition.left; cy = p.rcNormalPosition.bottom - p.rcNormalPosition.top;
    }
    tab_leave(w);
    if (IsZoomed(w)) ShowWindow(w, SW_SHOWNOACTIVATE);
    SetWindowPos(w, HWND_TOP, at.x - dp(w, 110), at.y - bar_height(w) / 2, cx, cy, SWP_SHOWWINDOW);
    SetForegroundWindow(w);
    bar_redraw(w);
    if (!held) return;
    ReleaseCapture();
    SendMessageW(w, WM_NCLBUTTONDOWN, HTCAPTION, MAKELPARAM(at.x, at.y)); // Windows moves it from here on
}
static void tabs_away(HWND w) { // the window with all that is in it
    TabGroup* g = tabs_of(w);
    std::vector<HWND> all = g ? g->tabs : std::vector<HWND>{w};
    if (g) {
        ShowWindow(g->active, SW_HIDE);
        g_groups.remove_if([&](TabGroup& x) { return &x == g; });
        for (HWND t : all) tab_state(t, false);
    }
    for (HWND t : all) put_away(t);
}
static void tabs_mode(bool on, HWND w) { // all windows become tabs of w, or each a window again
    g_tabs_on = on;
    if (on) DeleteFileA(tabs_file().c_str()); else std::ofstream(tabs_file()) << "1";
    std::vector<HWND> all;
    if (on) {
        if (IsWindowVisible(g_frame) && g_frame != w) all.push_back(g_frame);
        for (auto& i : g_apps) if (IsWindowVisible(i.second->frame) && i.second->frame != w) all.push_back(i.second->frame);
        for (auto& g : std::list<TabGroup>(g_groups)) if (&g != tabs_of(w)) for (HWND t : g.tabs) if (t != w && tab_behind(t)) all.push_back(t);
        for (HWND t : all) tab_join(t, w);
        tab_show(w);
        return;
    }
    for (auto& g : g_groups) for (HWND t : g.tabs) if (t != w && !(&g != tabs_of(w) && t == g.active)) all.push_back(t); // one of each group stays where it is
    RECT r;
    GetWindowRect(w, &r);
    int k = 0;
    for (HWND t : all) {
        k++;
        tab_out(t, {r.left + dp(w, 110 + 34 * k), r.top + bar_height(w) / 2 + dp(w, 34 * k)}, false);
    }
    SetForegroundWindow(w);
}

// ---- The mouse ----
static void tab_menu(HWND bar, int i) {
    TabGroup* g = tabs_of(bar);
    if (!g || i >= (int)g->tabs.size()) return;
    HWND t = g->tabs[i];
    RECT r = tab_rects(bar)[i];
    POINT p{r.left + dp(bar, 170), r.bottom};
    ClientToScreen(bar, &p);
    std::vector<PopItem> v{{L"\u79fb\u5230\u65b0\u7a97\u53e3", L'\xE8A7', false, [bar, t] { RECT q; GetWindowRect(bar, &q); tab_out(t, {q.left + dp(t, 150), q.top + bar_height(t) / 2 + dp(t, 40)}, false); }}, // to a new window
                           {L"\u6536\u8d77", L'\xE70D', false, [t] { put_away(t); }}}; // put away
    if (t != g_frame) v.push_back({L"\u7ed3\u675f\u5e94\u7528", L'\xE711', true, [t] { if (AppWin* a = app_of(t)) end_app(*a); }}); // end the app
    pop_open(bar, p, v);
}
static void tab_down(HWND bar, int i, POINT p) {
    TabGroup* g = tabs_of(bar);
    if (!g || i >= (int)g->tabs.size()) return;
    HWND t = g->tabs[i];
    ClientToScreen(bar, &p);
    tab_show(t);
    SetCapture(t);
    g_tab_drag = {t, p}; // after what the window before says about its capture
}
static HWND tab_window(HWND bar, int i) { TabGroup* g = tabs_of(bar); return g && i < (int)g->tabs.size() ? g->tabs[i] : bar; }
static void tab_released() { g_tab_drag = {}; }
static bool tab_move(HWND bar, POINT p) { // false: none is held
    if (g_tab_drag.w != bar) return false;
    TabGroup* g = tabs_of(bar);
    if (!g) { g_tab_drag = {}; return false; }
    if (p.y < -dp(bar, 18) || p.y > bar_height(bar) + dp(bar, 18)) {
        g_tab_drag = {};
        ClientToScreen(bar, &p);
        tab_out(bar, p, true);
        return true;
    }
    POINT s = p;
    ClientToScreen(bar, &s);
    if (std::abs(s.x - g_tab_drag.from.x) < dp(bar, 6)) return true;
    std::vector<RECT> v = tab_rects(bar);
    int is = (int)(std::find(g->tabs.begin(), g->tabs.end(), bar) - g->tabs.begin()), to = std::clamp<int>((p.x - v[0].left) / std::max<LONG>(v[0].right - v[0].left, 1), 0, (int)v.size() - 1);
    if (to == 0 && g->tabs[0] == g_frame) to = 1;
    if (bar != g_frame && to != is) { g->tabs.erase(g->tabs.begin() + is); g->tabs.insert(g->tabs.begin() + to, bar); bar_state(bar, BAR_TABS + to, BAR_NONE); bar_redraw(bar); }
    return true;
}
static HWND drop_at(HWND w, POINT p) { // whose bar is there, under the window w that is being moved
    for (HWND h = GetWindow(w, GW_HWNDNEXT); h; h = GetWindow(h, GW_HWNDNEXT)) {
        RECT r;
        DWORD hidden = 0;
        static auto get = (HRESULT(WINAPI*)(HWND, DWORD, void*, DWORD))GetProcAddress(LoadLibraryA("dwmapi.dll"), "DwmGetWindowAttribute");
        if (!IsWindowVisible(h) || IsIconic(h) || (get && get(h, 14 /* cloaked */, &hidden, 4) >= 0 && hidden) || !GetWindowRect(h, &r) || !PtInRect(&r, p)) continue;
        if (h != g_frame && !(app_of(h) && app_of(h)->frame == h)) return nullptr; // something else is in between
        ScreenToClient(h, &p);
        return p.y >= 0 && p.y < bar_height(h) ? h : nullptr;
    }
    return nullptr;
}
static void drop_show(HWND w) { if (w == g_drop) return; HWND was = g_drop; g_drop = w; bar_redraw(was); bar_redraw(w); }
static void tab_drop(HWND w, POINT p) { // the window w was moved, and let go of there
    HWND to = g_drop;
    drop_show(nullptr);
    if (!to || !IsWindow(to)) return;
    ScreenToClient(to, &p);
    int at = -1;
    std::vector<RECT> v = tab_rects(to);
    for (size_t i = 0; i < v.size(); i++) if (p.x < (v[i].left + v[i].right) / 2) { at = (int)i; break; }
    TabGroup* g = tabs_of(w);
    HWND active = w;
    std::vector<HWND> all = g ? g->tabs : std::vector<HWND>{w};
    for (HWND t : all) { tab_join(t, to, at); if (at >= 0) at++; }
    tab_show(active);
}
