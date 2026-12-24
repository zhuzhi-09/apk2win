// What makes the window of Android a part of the Windows desktop. Included by linux_drm.inc; all of
// this runs in the display helper.

static HWND g_frame = nullptr;
static ULONGLONG g_title_until = 0; // when it is just "Android" again
static void show_title(const std::wstring& text, int seconds) {
    SetWindowTextW(g_frame, (L"Android - " + text).c_str());
    g_title_until = seconds ? GetTickCount64() + seconds * 1000 : 0;
}

// Files dropped on the window: packages get installed. android-init.c does it, and leaves its answer
// in a file "<n>.txt" beside the copy.
struct Install { int n; std::wstring name; };
static std::deque<Install> g_installs;
static const char* const INSTALL_DIR = "/data/local/tmp/install";
static std::wstring wide(const std::string& s) {
    std::wstring w(MultiByteToWideChar(CP_UTF8, 0, s.data(), (int)s.size(), nullptr, 0), 0);
    MultiByteToWideChar(CP_UTF8, 0, s.data(), (int)s.size(), w.data(), (int)w.size());
    return w;
}
static std::wstring install_file(int n, const char* ext) { return wide(guest_to_host(std::string(INSTALL_DIR) + "/" + std::to_string(n) + ext)); }

static void files_dropped(HANDLE drop) {
    static HMODULE shell = LoadLibraryA("shell32.dll"); // only here: a cloned process could not have it
    static auto query = (UINT(WINAPI*)(HANDLE, UINT, LPWSTR, UINT))GetProcAddress(shell, "DragQueryFileW");
    static auto finish = (void(WINAPI*)(HANDLE))GetProcAddress(shell, "DragFinish");
    static int next = (int)(GetTickCount64() % 100000) * 100;
    CreateDirectoryW(wide(guest_to_host(INSTALL_DIR)).c_str(), nullptr);
    for (UINT i = 0, count = query(drop, ~0u, nullptr, 0); i < count; i++) {
        std::wstring path(query(drop, i, nullptr, 0) + 1, 0);
        path.resize(query(drop, i, path.data(), (UINT)path.size()));
        std::wstring name = path.substr(path.find_last_of(L'\\') + 1);
        if (name.size() < 5 || _wcsicmp(name.c_str() + name.size() - 4, L".apk")) { show_title(L"\u53ea\u80fd\u5b89\u88c5 APK \u6587\u4ef6", 6); continue; } // only APK files can be installed
        int n = next++;
        if (!CopyFileW(path.c_str(), install_file(n, ".apk").c_str(), FALSE)) { show_title(L"\u65e0\u6cd5\u8bfb\u53d6 " + name, 8); continue; } // cannot read
        g_installs.push_back({n, name});
        ctl_push("install " + std::to_string(n));
    }
    finish(drop);
    if (!g_installs.empty()) show_title(L"\u6b63\u5728\u5b89\u88c5 " + g_installs.front().name, 0); // installing
}
static void desktop_tick() { // now and then
    static ULONGLONG last = 0;
    if (!g_window || GetTickCount64() - last < 300) return;
    last = GetTickCount64();
    if (g_title_until && last > g_title_until) { g_title_until = 0; SetWindowTextA(g_frame, "Android"); }
    if (g_installs.empty()) return;
    Install i = g_installs.front();
    std::ifstream f(std::filesystem::path(install_file(i.n, ".txt")));
    std::string answer((std::istreambuf_iterator<char>(f)), {});
    f.close();
    if (answer.find('\n') == std::string::npos) return; // not done
    DeleteFileW(install_file(i.n, ".txt").c_str());
    DeleteFileW(install_file(i.n, ".apk").c_str());
    g_installs.pop_front();
    if (answer.find("Success") != std::string::npos) show_title(L"\u5df2\u5b89\u88c5 " + i.name, 10); // installed
    else {
        show_title(L"\u5b89\u88c5\u5931\u8d25", 10); // failed
        std::wstring text = i.name + L"\n\n" + wide(answer);
        std::thread([text] { MessageBoxW(nullptr, text.c_str(), L"Android", MB_ICONWARNING | MB_SETFOREGROUND); }).detach();
    }
    if (!g_installs.empty()) show_title(L"\u6b63\u5728\u5b89\u88c5 " + g_installs.front().name, 0);
}

// ---- The window: a bar with Android's three keys below the picture ----
struct NavKey { wchar_t icon; int code; const wchar_t* tip; };
static const NavKey nav_keys[] = {{0xE72B, 158, L"Back"}, {0xE80F, 172, L"Home"}, {0xE7C4, 580, L"Recents"}}; // icons of "Segoe MDL2 Assets"; Linux' key codes
static int g_nav_over = -1, g_nav_down = -1;
static int nav_height(HWND w) { return MulDiv(40, (int)GetDpiForWindow(w), 96); }
static RECT nav_rect(HWND w, int i) {
    RECT c;
    GetClientRect(w, &c);
    int h = nav_height(w), each = std::min<int>(c.right / 3, h * 5 / 2), left = (c.right - 3 * each) / 2;
    return {left + i * each, c.bottom - h, left + (i + 1) * each, c.bottom};
}
static int nav_at(HWND w, LPARAM l) {
    POINT p{(short)LOWORD(l), (short)HIWORD(l)};
    for (int i = 0; i < 3; i++) { RECT r = nav_rect(w, i); if (PtInRect(&r, p)) return i; }
    return -1;
}
static void nav_paint(HWND w, HDC dc) {
    RECT c;
    GetClientRect(w, &c);
    c.top = c.bottom - nav_height(w);
    static HBRUSH back = CreateSolidBrush(RGB(28, 28, 32)), over = CreateSolidBrush(RGB(52, 52, 58)), down = CreateSolidBrush(RGB(76, 76, 84));
    FillRect(dc, &c, back);
    HFONT font = CreateFontW(-(c.bottom - c.top) * 2 / 5, 0, 0, 0, FW_NORMAL, 0, 0, 0, DEFAULT_CHARSET, 0, 0, CLEARTYPE_QUALITY, 0, L"Segoe MDL2 Assets");
    HGDIOBJ old = SelectObject(dc, font);
    SetBkMode(dc, TRANSPARENT);
    SetTextColor(dc, RGB(225, 225, 230));
    for (int i = 0; i < 3; i++) {
        RECT r = nav_rect(w, i);
        if (i == g_nav_down || i == g_nav_over) FillRect(dc, &r, i == g_nav_down ? down : over);
        DrawTextW(dc, &nav_keys[i].icon, 1, &r, DT_CENTER | DT_VCENTER | DT_SINGLELINE);
    }
    SelectObject(dc, old);
    DeleteObject(font);
}
static void nav_state(HWND w, int over, int down) {
    if (over == g_nav_over && down == g_nav_down) return;
    g_nav_over = over; g_nav_down = down;
    RECT c;
    GetClientRect(w, &c);
    c.top = c.bottom - nav_height(w);
    InvalidateRect(w, &c, FALSE);
}
static LRESULT CALLBACK frame_proc(HWND w, UINT m, WPARAM a, LPARAM b) {
    switch (m) {
    case WM_SIZE:
        if (g_window) MoveWindow(g_window, 0, 0, LOWORD(b), std::max(1, HIWORD(b) - nav_height(w)), TRUE);
        InvalidateRect(w, nullptr, FALSE);
        return 0;
    case WM_DPICHANGED: {
        RECT* r = (RECT*)b;
        SetWindowPos(w, nullptr, r->left, r->top, r->right - r->left, r->bottom - r->top, SWP_NOZORDER | SWP_NOACTIVATE);
        return 0;
    }
    case WM_SETFOCUS: if (g_window) SetFocus(g_window); return 0;
    case WM_ERASEBKGND: return 1;
    case WM_PAINT: { PAINTSTRUCT ps; HDC dc = BeginPaint(w, &ps); nav_paint(w, dc); EndPaint(w, &ps); return 0; }
    case WM_PRINTCLIENT: nav_paint(w, (HDC)a); return 0;
    case WM_MOUSEMOVE: {
        TRACKMOUSEEVENT t{sizeof t, TME_LEAVE, w, 0};
        TrackMouseEvent(&t);
        nav_state(w, nav_at(w, b), g_nav_down);
        return 0;
    }
    case WM_MOUSELEAVE: nav_state(w, -1, g_nav_down); return 0;
    case WM_LBUTTONDOWN:
        if (int i = nav_at(w, b); i >= 0) { SetCapture(w); nav_state(w, i, i); key(nav_keys[i].code, true); } // held down it means more to Android, too
        return 0;
    case WM_LBUTTONUP: case WM_CAPTURECHANGED:
        if (g_nav_down >= 0) { key(nav_keys[g_nav_down].code, false); nav_state(w, g_nav_over, -1); if (m == WM_LBUTTONUP) ReleaseCapture(); }
        return 0;
    case WM_DROPFILES: files_dropped((HANDLE)a); return 0;
    case WM_DESTROY: PostQuitMessage(0); return 0;
    }
    return DefWindowProcA(w, m, a, b);
}
static void make_windows() {
    HINSTANCE self = GetModuleHandleA(nullptr);
    HCURSOR arrow = LoadCursorA(nullptr, (LPCSTR)IDC_ARROW);
    WNDCLASSA f{0, frame_proc, 0, 0, self, nullptr, arrow, nullptr, nullptr, "x86dbt"}, v{CS_HREDRAW | CS_VREDRAW, screen_proc, 0, 0, self, nullptr, arrow, nullptr, nullptr, "x86dbt-view"};
    RegisterClassA(&f);
    RegisterClassA(&v);
    RECT area;
    SystemParametersInfoA(SPI_GETWORKAREA, 0, &area, 0);
    g_frame = CreateWindowExA(WS_EX_ACCEPTFILES, "x86dbt", "Android", WS_OVERLAPPEDWINDOW | WS_CLIPCHILDREN, CW_USEDEFAULT, CW_USEDEFAULT, 400, 700, nullptr, nullptr, self, nullptr);
    int bar = nav_height(g_frame);
    LONG h = std::min<LONG>(g_sh->screen.height, (area.bottom - area.top) * 9 / 10 - bar), wd = h * g_sh->screen.width / g_sh->screen.height;
    RECT r{0, 0, wd, h + bar};
    AdjustWindowRect(&r, WS_OVERLAPPEDWINDOW, FALSE);
    g_window = CreateWindowA("x86dbt-view", nullptr, WS_CHILD | WS_VISIBLE, 0, 0, wd, h, g_frame, nullptr, self, nullptr);
    SetWindowPos(g_frame, nullptr, 0, 0, r.right - r.left, r.bottom - r.top, SWP_NOMOVE | SWP_NOZORDER);
    ShowWindow(g_frame, SW_SHOW);
    SetFocus(g_window);
}
