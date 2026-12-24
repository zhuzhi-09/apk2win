// What makes the window of Android a part of the Windows desktop. Included by linux_drm.inc; all of
// this runs in the display helper.

#include "linux_media.inc"

static HWND g_frame = nullptr;
static ULONGLONG g_title_until = 0; // when it is just "Android" again
static void show_title(const std::wstring& text, int seconds) {
    SetWindowTextW(g_frame, (L"Android - " + text).c_str());
    g_title_until = seconds ? GetTickCount64() + seconds * 1000 : 0;
}

// Closing the window shuts Android down, so that the apps can save what they have. android-init.c ends the session
// when that is done. Who closes it again, or an Android that does not answer, gets the hard way.
static ULONGLONG g_closing = 0;
static void end_session() { TerminateProcess(OpenProcess(PROCESS_TERMINATE, FALSE, g_root_winpid), 0); }
static void close_window() {
    if (g_closing || !g_sh->booted) { end_session(); return; }
    g_closing = GetTickCount64();
    show_title(L"\u6b63\u5728\u5173\u673a\uff0c\u518d\u70b9\u4e00\u6b21\u5173\u95ed\u5f3a\u5236\u7ed3\u675f", 0); // shutting down; close again to end it at once
    ctl_push("shutdown window");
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
    if (g_closing && last - g_closing > 20000) end_session();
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

// ---- The clipboard ----
// Text goes both ways, but only while somebody uses the window. When it comes to the front it brings along what
// was copied elsewhere; what is copied in between stays outside, and so does what a password manager marks as
// not for others. What an app of Android copies in the background does not replace the clipboard of Windows.
static DWORD g_clip_seen = 0;       // GetClipboardSequenceNumber of what Android knows
static ULONGLONG g_front_until = 0; // when the window was last in front
static const size_t CLIP_MAX = 300000; // characters: what Android can pass on
static bool own_window(HWND w);
static bool in_front() {
    static bool always = getenv("X86DBT_FRONT") != nullptr; // for tests
    if (always || own_window(GetForegroundWindow())) g_front_until = GetTickCount64() + 3000; // an app may take a moment
    return GetTickCount64() < g_front_until;
}
static bool open_clipboard() { // another program may have it open just now
    for (int i = 0; i < 10; i++) { if (OpenClipboard(g_frame)) return true; Sleep(10); }
    return false;
}
static bool clip_flag(const char* name, bool zero) { // is it there; or, there and 0
    UINT f = RegisterClipboardFormatA(name);
    if (!IsClipboardFormatAvailable(f)) return false;
    if (!zero) return true;
    HANDLE h = GetClipboardData(f);
    DWORD* p = h && GlobalSize(h) >= 4 ? (DWORD*)GlobalLock(h) : nullptr;
    bool r = p && !*p;
    if (p) GlobalUnlock(h);
    return r;
}
static void clip_to_android() {
    DWORD now = GetClipboardSequenceNumber();
    if (now == g_clip_seen || !IsClipboardFormatAvailable(CF_UNICODETEXT)) return;
    if (!open_clipboard()) return; // the next time
    g_clip_seen = GetClipboardSequenceNumber();
    std::wstring text;
    if (!clip_flag("ExcludeClipboardContentFromMonitorProcessing", false) && !clip_flag("Clipboard Viewer Ignore", false) && !clip_flag("CanIncludeInClipboardHistory", true)) {
        HANDLE h = GetClipboardData(CF_UNICODETEXT);
        if (const wchar_t* p = h ? (const wchar_t*)GlobalLock(h) : nullptr) { text.assign(p, wcsnlen(p, GlobalSize(h) / 2)); GlobalUnlock(h); }
    }
    CloseClipboard();
    text.erase(std::remove(text.begin(), text.end(), L'\r'), text.end());
    if (text.empty()) return;
    if (text.size() > CLIP_MAX) { show_title(L"\u526a\u8d34\u677f\u5185\u5bb9\u592a\u957f\uff0c\u6ca1\u6709\u4f20\u5165", 6); return; } // too long, not passed on
    std::string s(WideCharToMultiByte(CP_UTF8, 0, text.data(), (int)text.size(), nullptr, 0, nullptr, nullptr), 0);
    WideCharToMultiByte(CP_UTF8, 0, text.data(), (int)text.size(), s.data(), (int)s.size(), nullptr, nullptr);
    link_put(LINK_IN, MSG_CLIP, s.data(), (u32)s.size());
}
static void clip_from_android(const std::string& s, bool secret) {
    if (!in_front()) return;
    std::wstring text;
    for (wchar_t ch : wide(s)) { if (ch == L'\n') text += L'\r'; text += ch; }
    auto give = [](UINT format, const void* p, size_t n) {
        HGLOBAL h = GlobalAlloc(GMEM_MOVEABLE, n);
        if (!h) return;
        memcpy(GlobalLock(h), p, n);
        GlobalUnlock(h);
        if (!SetClipboardData(format, h)) GlobalFree(h);
    };
    if (!open_clipboard()) return;
    EmptyClipboard();
    give(CF_UNICODETEXT, text.c_str(), (text.size() + 1) * 2);
    if (secret) {
        DWORD no = 0;
        for (const char* f : {"ExcludeClipboardContentFromMonitorProcessing", "CanIncludeInClipboardHistory", "CanUploadToCloudClipboard"}) give(RegisterClipboardFormatA(f), &no, 4);
    }
    CloseClipboard();
    g_clip_seen = GetClipboardSequenceNumber(); // Android has it
}

#include "linux_ime.inc"
static void app_message(u32 type, const u8* data, size_t n); // see linux_windows.inc
static void app_tick();
static void link_tick() { // what Android says
    media_tick();
    static std::vector<u8> room(sizeof(LinkRing::data));
    u32 type;
    for (long long n; (n = link_get(LINK_OUT, &type, room.data(), room.size())) >= 0;)
        if (type >= MSG_WIN_OPEN && type <= MSG_WIN_HIDE) app_message(type, room.data(), (size_t)n);
        else if (type == MSG_CLIP || type == MSG_CLIP_SECRET) clip_from_android(std::string((char*)room.data(), (size_t)n), type == MSG_CLIP_SECRET);
    for (long long n; (n = link_get(IME_OUT, &type, room.data(), room.size())) >= 0;) ime_from_android(type, (const i32*)room.data(), (size_t)n / 4);
    app_tick();
    if (g_frame && in_front() && (own_window(GetForegroundWindow()) || getenv("X86DBT_FRONT"))) clip_to_android();
}

// ---- The window: a bar with Android's three keys below the picture ----
struct NavKey { wchar_t icon; int code; const wchar_t* tip; };
static const NavKey nav_keys[] = {{0xE72B, 158, L"Back"}, {0xE80F, 172, L"Home"}, {0xE7C4, 580, L"Recents"}}; // icons of "Segoe MDL2 Assets"; Linux' key codes
static int g_nav_over = -1, g_nav_down = -1;
static int nav_count(HWND w) { return w == g_frame ? 3 : 1; } // the window of an app has only "back"
static int nav_height(HWND w) { return MulDiv(40, (int)GetDpiForWindow(w), 96); }
static RECT nav_rect(HWND w, int i) {
    RECT c;
    GetClientRect(w, &c);
    int h = nav_height(w), n = nav_count(w), each = std::min<int>(c.right / n, h * 5 / 2), left = (c.right - n * each) / 2;
    return {left + i * each, c.bottom - h, left + (i + 1) * each, c.bottom};
}
static int nav_at(HWND w, LPARAM l) {
    POINT p{(short)LOWORD(l), (short)HIWORD(l)};
    for (int i = 0; i < nav_count(w); i++) { RECT r = nav_rect(w, i); if (PtInRect(&r, p)) return i; }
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
    static HWND last = nullptr; // where the mouse is, or was
    POINT at;
    if (GetCursorPos(&at)) if (HWND over_it = WindowFromPoint(at); over_it) last = over_it;
    for (int i = 0; i < nav_count(w); i++) {
        RECT r = nav_rect(w, i);
        if (last == w && (i == g_nav_down || i == g_nav_over)) FillRect(dc, &r, i == g_nav_down ? down : over);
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
static bool nav_message(HWND w, UINT m, WPARAM a, LPARAM b, LRESULT* result) { // of a window with the bar; true: done
    *result = m == WM_ERASEBKGND;
    switch (m) {
    case WM_ERASEBKGND: return true;
    case WM_PAINT: { PAINTSTRUCT ps; HDC dc = BeginPaint(w, &ps); nav_paint(w, dc); EndPaint(w, &ps); return true; }
    case WM_PRINTCLIENT: nav_paint(w, (HDC)a); return true;
    case WM_MOUSEMOVE: {
        TRACKMOUSEEVENT t{sizeof t, TME_LEAVE, w, 0};
        TrackMouseEvent(&t);
        nav_state(w, nav_at(w, b), g_nav_down);
        return true;
    }
    case WM_MOUSELEAVE: nav_state(w, -1, g_nav_down); return true;
    case WM_LBUTTONDOWN:
        if (int i = nav_at(w, b); i >= 0) { SetCapture(w); nav_state(w, i, i); key(nav_keys[i].code, true); } // held down it means more to Android, too
        return true;
    case WM_LBUTTONUP: case WM_CAPTURECHANGED:
        if (g_nav_down >= 0) { key(nav_keys[g_nav_down].code, false); nav_state(w, g_nav_over, -1); if (m == WM_LBUTTONUP) ReleaseCapture(); }
        return true;
    }
    return false;
}
#include "linux_windows.inc"
static LRESULT CALLBACK frame_proc(HWND w, UINT m, WPARAM a, LPARAM b) {
    switch (m) {
    case WM_SIZE:
        if (g_window) MoveWindow(g_window, 0, 0, LOWORD(b), std::max(1, HIWORD(b) - nav_height(w)), TRUE);
        InvalidateRect(w, nullptr, FALSE);
        return 0;
    case WM_DPICHANGED: {
        RECT* r = (RECT*)b;
        SetWindowPos(w, nullptr, r->left, r->top, r->right - r->left, r->bottom - r->top, SWP_NOZORDER | SWP_NOACTIVATE);
        app_config();
        return 0;
    }
    case WM_ACTIVATE: if (LOWORD(a) != WA_INACTIVE && !g_apps.empty()) app_send(MSG_WIN_FOCUS, {0}); break;
    case WM_SETFOCUS: if (g_window) SetFocus(g_window); return 0;
    case WM_SYSCOMMAND: if ((a & 0xFFF0) == APP_MODE_ITEM) { app_send(MSG_WIN_SET_MODE, {g_app_mode == 1 ? 0 : 1}); return 0; } break;
    case WM_DROPFILES: files_dropped((HANDLE)a); return 0;
    case WM_CLOSE: close_window(); return 0;
    case WM_DESTROY: PostQuitMessage(0); return 0;
    }
    if (LRESULT r; nav_message(w, m, a, b, &r)) return r;
    return DefWindowProcW(w, m, a, b);
}
static void make_windows() {
    HINSTANCE self = GetModuleHandleA(nullptr);
    HCURSOR arrow = LoadCursorA(nullptr, (LPCSTR)IDC_ARROW);
    WNDCLASSW f{0, frame_proc, 0, 0, self, nullptr, arrow, nullptr, nullptr, L"x86dbt"}, v{CS_HREDRAW | CS_VREDRAW, screen_proc, 0, 0, self, nullptr, arrow, nullptr, nullptr, L"x86dbt-view"};
    RegisterClassW(&f);
    RegisterClassW(&v);
    RECT area;
    SystemParametersInfoA(SPI_GETWORKAREA, 0, &area, 0);
    g_frame = CreateWindowExW(WS_EX_ACCEPTFILES, L"x86dbt", L"Android", WS_OVERLAPPEDWINDOW | WS_CLIPCHILDREN, CW_USEDEFAULT, CW_USEDEFAULT, 400, 700, nullptr, nullptr, self, nullptr);
    int bar = nav_height(g_frame);
    LONG h = std::min<LONG>(g_sh->screen.height, (area.bottom - area.top) * 9 / 10 - bar), wd = h * g_sh->screen.width / g_sh->screen.height;
    RECT r{0, 0, wd, h + bar};
    AdjustWindowRect(&r, WS_OVERLAPPEDWINDOW, FALSE);
    g_window = CreateWindowW(L"x86dbt-view", nullptr, WS_CHILD | WS_VISIBLE, 0, 0, wd, h, g_frame, nullptr, self, nullptr);
    SetWindowPos(g_frame, nullptr, 0, 0, r.right - r.left, r.bottom - r.top, SWP_NOMOVE | SWP_NOZORDER);
    ShowWindow(g_frame, SW_SHOW);
    HMENU menu = GetSystemMenu(g_frame, FALSE);
    AppendMenuW(menu, MF_SEPARATOR, 0, nullptr);
    AppendMenuW(menu, MF_STRING, APP_MODE_ITEM, L"\u6bcf\u4e2a\u5e94\u7528\u4e00\u4e2a\u7a97\u53e3"); // each app in a window of its own
    SetFocus(g_window);
    g_ime_window = g_window;
    imm().ImmAssociateContextEx(g_window, nullptr, 0); // until there is a text field
}
