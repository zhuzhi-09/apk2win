// The input methods of Windows, for the text fields of Android. Included by linux_desktop.inc; runs in the display
// helper. The other half is ime/src/x86dbt/ime/Ime.java, which says what has the focus and where the cursor is.
// What is being composed appears in the field itself; only the list of candidates is a window of Windows.
// Keys that the input method does not take go to Android as those of a keyboard, as always.

static int g_ime_focus = 0;               // 0 nothing, 1 text, 2 a password
static RECT g_ime_cursor = {-1, 0, 0, 0}; // on Android's screen: left, top, bottom; left < 0: not known
static bool g_ime_inline = false;         // the app shows what is being composed
static bool g_composing = false;
static HWND g_ime_window = nullptr;       // the one with the keyboard: the main screen or an app
static bool app_map(HWND w, RECT* r, SIZE* size, POINT* tapped); // see linux_windows.inc

struct Imm { // loaded here, as a cloned process could not have it
    HMODULE lib = LoadLibraryA("imm32.dll");
#define IMM_FN(name) decltype(&::name) name = (decltype(&::name))GetProcAddress(lib, #name)
    IMM_FN(ImmGetContext); IMM_FN(ImmReleaseContext); IMM_FN(ImmGetCompositionStringW); IMM_FN(ImmAssociateContextEx);
    IMM_FN(ImmSetCandidateWindow); IMM_FN(ImmSetCompositionWindow); IMM_FN(ImmNotifyIME);
#undef IMM_FN
};
static Imm& imm() { static Imm i; return i; }

static void ime_send(u32 type, const std::wstring& text) {
    std::string s(WideCharToMultiByte(CP_UTF8, 0, text.data(), (int)text.size(), nullptr, 0, nullptr, nullptr), 0);
    WideCharToMultiByte(CP_UTF8, 0, text.data(), (int)text.size(), s.data(), (int)s.size(), nullptr, nullptr);
    link_put(IME_IN, type, s.data(), (u32)s.size());
}
static RECT ime_cursor() { // in the window
    RECT r;
    SIZE size{g_main.w, g_main.h};
    RECT f = touch_frame();
    POINT tapped{(g_tapped.x - f.left) * g_main.w / std::max<LONG>(f.right - f.left, 1), (g_tapped.y - f.top) * g_main.h / std::max<LONG>(f.bottom - f.top, 1)};
    if (g_tapped.x < 0) tapped = g_tapped;
    if (!app_map(g_ime_window, &r, &size, &tapped)) GetClientRect(g_ime_window, &r);
    LONG sw = std::max<LONG>(size.cx, 1), sh = std::max<LONG>(size.cy, 1);
    RECT at = g_ime_cursor;
    if (at.left < 0 && tapped.x >= 0) at = {std::max<LONG>(tapped.x - 40, 0), tapped.y - 24, 0, tapped.y + 24}; // the app does not say: probably where the user tapped
    if (at.left < 0) return {r.left + 16, r.bottom - 60, r.left + 18, r.bottom - 36};
    LONG x = r.left + at.left * (r.right - r.left) / sw;
    return {x, r.top + at.top * (r.bottom - r.top) / sh, x + 2, r.top + at.bottom * (r.bottom - r.top) / sh};
}
static void ime_place() {
    HIMC c = imm().ImmGetContext(g_ime_window);
    if (!c) return;
    RECT r = ime_cursor();
    COMPOSITIONFORM f{CFS_POINT, {r.left, r.top}, {}};
    CANDIDATEFORM l{0, CFS_EXCLUDE, {r.left, r.bottom}, r};
    imm().ImmSetCompositionWindow(c, &f);
    imm().ImmSetCandidateWindow(c, &l);
    imm().ImmReleaseContext(g_ime_window, c);
}
static void ime_window(HWND w) { // this one has the keyboard now
    g_ime_window = w;
    imm().ImmAssociateContextEx(w, nullptr, g_ime_focus == 1 ? IACE_DEFAULT : 0);
}
static void ime_from_android(u32 type, const i32* v, size_t n) {
    if (!g_ime_window) return;
    if (type == MSG_FOCUS && n >= 1) {
        if (v[0] != 1 && g_composing) {
            if (HIMC c = imm().ImmGetContext(g_ime_window)) { imm().ImmNotifyIME(c, NI_COMPOSITIONSTR, CPS_CANCEL, 0); imm().ImmReleaseContext(g_ime_window, c); }
            g_composing = false;
        }
        if (v[0] != g_ime_focus) { g_ime_cursor.left = -1; g_ime_inline = false; }
        g_ime_focus = v[0];
        // Without a text field the keys are for the app, and passwords are typed as they are.
        imm().ImmAssociateContextEx(g_ime_window, nullptr, g_ime_focus == 1 ? IACE_DEFAULT : 0);
    }
    if (type == MSG_CURSOR && n >= 3) { // x < 0: the app knows of such things, but does not say where
        g_ime_inline = true;
        g_ime_cursor = {v[0], v[1], 0, v[2]};
        ime_place();
    }
}
static std::wstring ime_text(HIMC c, DWORD what) {
    LONG n = imm().ImmGetCompositionStringW(c, what, nullptr, 0);
    std::wstring s(n > 0 ? n / 2 : 0, 0);
    if (n > 0) imm().ImmGetCompositionStringW(c, what, s.data(), n);
    return s;
}

// True: done with this message, *result is the answer.
static bool ime_message(HWND w, UINT m, WPARAM a, LPARAM b, LRESULT* result) {
    static bool taken[512] = {};   // keys that went to the input method: Android did not see them go down
    static wchar_t half = 0;       // of a character beyond the first 65536
    static bool packet = false;    // text from the emoji panel and the like comes as WM_CHAR of a key that does not exist
    static bool shown = false;     // Windows shows the composition itself
    *result = 0;
    switch (m) {
    case WM_KEYDOWN: case WM_SYSKEYDOWN: {
        if (a == VK_PACKET) { packet = true; return true; }
        packet = false;
        UINT key = b >> 16 & 0x1FF;
        taken[key] = a == VK_PROCESSKEY;
        return taken[key];
    }
    case WM_KEYUP: case WM_SYSKEYUP: {
        if (a == VK_PACKET) return true;
        UINT key = b >> 16 & 0x1FF;
        bool was = taken[key];
        taken[key] = false;
        return was;
    }
    case WM_CHAR:
        if (!packet) return true; // the key itself went to Android
        if (IS_HIGH_SURROGATE(a)) half = (wchar_t)a;
        else {
            std::wstring s;
            if (IS_LOW_SURROGATE(a) && half) s = half;
            half = 0;
            ime_send(MSG_COMMIT, s + (wchar_t)a);
        }
        return true;
    case WM_IME_STARTCOMPOSITION:
        // An app that says nothing of its cursor does not show either what is being composed (a terminal): then Windows does.
        shown = !g_ime_inline;
        ime_place();
        if (shown) *result = DefWindowProcW(w, m, a, b);
        return true;
    case WM_IME_COMPOSITION: {
        HIMC c = imm().ImmGetContext(w);
        if (!c) return true;
        if (b & GCS_RESULTSTR) if (std::wstring s = ime_text(c, GCS_RESULTSTR); !s.empty()) { ime_send(MSG_COMMIT, s); g_composing = false; }
        if (shown) *result = DefWindowProcW(w, m, a, b);
        else if ((b & GCS_COMPSTR) || !b) {
            std::wstring s = b ? ime_text(c, GCS_COMPSTR) : std::wstring();
            if (!s.empty() || g_composing) ime_send(MSG_COMPOSE, s);
            g_composing = !s.empty();
        }
        imm().ImmReleaseContext(w, c);
        return true;
    }
    case WM_IME_ENDCOMPOSITION:
        if (g_composing) ime_send(MSG_COMPOSE, L"");
        g_composing = false;
        if (shown) *result = DefWindowProcW(w, m, a, b);
        return true;
    case WM_IME_CHAR: return true; // sent already
    case WM_IME_REQUEST:
        if (a == IMR_QUERYCHARPOSITION && b) {
            auto* p = (IMECHARPOSITION*)b;
            RECT r = ime_cursor(), all;
            p->pt = {r.left, r.top};
            p->cLineHeight = (UINT)std::max<LONG>(r.bottom - r.top, 1);
            GetClientRect(w, &all);
            MapWindowPoints(w, nullptr, (POINT*)&all, 2);
            p->rcDocument = all;
            ClientToScreen(w, &p->pt);
            *result = 1;
            return true;
        }
        return false;
    }
    return false;
}
