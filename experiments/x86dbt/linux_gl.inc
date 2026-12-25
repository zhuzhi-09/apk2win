// OpenGL ES for guests, done by the graphics card. Included by linux_proc.inc.
//
// The guest's driver (gl-driver.c) writes commands into rings (gl-protocol.h). Here the display
// helper works them off with ANGLE, which draws with Direct3D 11: a cloned process could not. Each
// guest thread has a thread of its own here. Graphics buffers are textures of the card, known by
// the number that their descriptors have in all processes; their memory is only filled or read if
// the CPU is to use it. ANGLE's libraries lie beside dbt.exe; without them Android draws on the CPU.
#include <d3d11.h>
#include "gl-protocol.h"

static std::string beside_exe(const char* name) {
    char path[MAX_PATH];
    GetModuleFileNameA(nullptr, path, MAX_PATH);
    return std::string(path).substr(0, std::string(path).find_last_of('\\') + 1) + name;
}
static bool gl_wanted() { // for the guest's properties
    const char* e = getenv("X86DBT_GL");
    return !(e && *e == '0') && GetFileAttributesA(beside_exe("libGLESv2.dll").c_str()) != INVALID_FILE_ATTRIBUTES && GetFileAttributesA(beside_exe("libEGL.dll").c_str()) != INVALID_FILE_ATTRIBUTES;
}

// ---- In the guest's process ----
static HANDLE gl_event() { return sig_event(-1000001, true); } // tells the helper of a new ring
static HANDLE helper_process() {
    static DWORD owner = 0;
    static HANDLE h = nullptr;
    if (owner != GetCurrentProcessId()) { h = OpenProcess(PROCESS_DUP_HANDLE | SYNCHRONIZE, FALSE, g_sh->helper_pid); owner = GetCurrentProcessId(); }
    return h;
}
static long long gl_open() { // a ring for this thread
    for (int i = 0; !g_sh->gl_state && i < 1000; i++) Sleep(10);
    HANDLE helper = helper_process(), me = GetCurrentProcess();
    if (g_sh->gl_state != 1 || !helper) return -19;
    HANDLE sec = CreateFileMappingA(INVALID_HANDLE_VALUE, nullptr, PAGE_READWRITE, 0, sizeof(GlRing), nullptr);
    GlRing* r = sec ? (GlRing*)MapViewOfFile(sec, FILE_MAP_ALL_ACCESS, 0, 0, 0) : nullptr;
    if (!r) { if (sec) CloseHandle(sec); return -12; }
    HANDLE a = CreateEventA(nullptr, FALSE, FALSE, nullptr), b = CreateEventA(nullptr, FALSE, FALSE, nullptr);
    r->host_ev = (u64)a; r->guest_ev = (u64)b;
    for (;;) for (GlOpen& o : g_sh->gl_open) {
        if (InterlockedCompareExchange(&o.state, 1, 0)) { if (&o == &g_sh->gl_open[MAX_GL_OPEN - 1]) Sleep(1); continue; }
        o.winpid = GetCurrentProcessId();
        bool ok = DuplicateHandle(me, sec, helper, &o.section, 0, FALSE, DUPLICATE_SAME_ACCESS) && DuplicateHandle(me, a, helper, &o.host_ev, 0, FALSE, DUPLICATE_SAME_ACCESS) &&
                  DuplicateHandle(me, b, helper, &o.guest_ev, 0, FALSE, DUPLICATE_SAME_ACCESS);
        CloseHandle(sec);
        if (!ok) { InterlockedExchange(&o.state, 0); UnmapViewOfFile(r); CloseHandle(a); CloseHandle(b); return -19; }
        InterlockedExchange(&o.state, 2);
        if (HANDLE e = gl_event()) { SetEvent(e); CloseHandle(e); }
        return (long long)r;
    }
}
static long long gl_signal(GlRing* r, bool wait) {
    if (!wait) { SetEvent((HANDLE)r->host_ev); return 0; }
    HANDLE h[] = {(HANDLE)r->guest_ev, helper_process()};
    return WaitForMultipleObjects(2, h, FALSE, 1000) == WAIT_OBJECT_0 + 1 ? -19 : 0;
}
static void gl_close(GlRing* r) {
    CloseHandle((HANDLE)r->host_ev);
    CloseHandle((HANDLE)r->guest_ev);
    UnmapViewOfFile(r);
}
static long long gl_share(int fd, GlShare* out) { // a graphics buffer, for GLC_IMPORT
    std::lock_guard<std::mutex> lk(g_fd_mu);
    auto it = g_fds.find(fd);
    if (it == g_fds.end() || !it->second.is_memfd || it->second.section == INVALID_HANDLE_VALUE) return -22;
    HANDLE h = nullptr;
    if (!DuplicateHandle(GetCurrentProcess(), it->second.section, helper_process(), &h, 0, FALSE, DUPLICATE_SAME_ACCESS)) return -19;
    *out = {it->second.id, (u64)h, it->second.memfd_size};
    return 0;
}

// ---- In the helper ----
typedef void *EglHandle;
static struct Egl {
    void* (*eglGetProcAddress)(const char*);
    EglHandle (*eglGetPlatformDisplayEXT)(u32, void*, const i32*);
    u32 (*eglInitialize)(EglHandle, i32*, i32*);
    u32 (*eglChooseConfig)(EglHandle, const i32*, EglHandle*, i32, i32*);
    EglHandle (*eglCreateContext)(EglHandle, EglHandle, EglHandle, const i32*);
    u32 (*eglDestroyContext)(EglHandle, EglHandle);
    u32 (*eglMakeCurrent)(EglHandle, EglHandle, EglHandle, EglHandle);
    EglHandle (*eglCreatePbufferSurface)(EglHandle, EglHandle, const i32*);
    EglHandle (*eglCreateWindowSurface)(EglHandle, EglHandle, HWND, const i32*);
    u32 (*eglDestroySurface)(EglHandle, EglHandle);
    u32 (*eglSwapBuffers)(EglHandle, EglHandle);
    u32 (*eglSwapInterval)(EglHandle, i32);
    i32 (*eglGetError)();
    EglHandle (*eglCreateImageKHR)(EglHandle, EglHandle, u32, void*, const i32*);
    u32 (*eglDestroyImageKHR)(EglHandle, EglHandle);
    u32 (*eglQueryDisplayAttribEXT)(EglHandle, i32, i64*);
    u32 (*eglQueryDeviceAttribEXT)(EglHandle, i32, i64*);
    void (*eglSetBlobCacheFuncsANDROID)(EglHandle, void (*)(const void*, i64, const void*, i64), i64 (*)(const void*, i64, void*, i64));
    void (*glEGLImageTargetTexture2DOES)(u32, void*);
    void (*glEGLImageTargetRenderbufferStorageOES)(u32, void*);
    void (*glReadPixels)(i32, i32, i32, i32, u32, u32, void*);
    void (*glVertexAttribPointer)(u32, i32, u32, u8, i32, const void*);
    void (*glVertexAttribIPointer)(u32, i32, u32, i32, const void*);
    void* (*glMapBufferRange)(u32, i64, i64, u32);
    u8 (*glUnmapBuffer)(u32);
    const char* (*glGetString)(u32);
    void (*glBindBuffer)(u32, u32);
    void (*glFlush)();
    void (*glViewport)(i32, i32, i32, i32);
    void (*glDrawArrays)(u32, i32, i32);
    void (*glClear)(u32);
    void (*glClearColor)(float, float, float, float);
    u32 (*glCreateShader)(u32);
    void (*glShaderSource)(u32, i32, const char* const*, const i32*);
    void (*glCompileShader)(u32);
    u32 (*glCreateProgram)();
    void (*glAttachShader)(u32, u32);
    void (*glLinkProgram)(u32);
    void (*glUseProgram)(u32);
    void (*glGenTextures)(i32, u32*);
    void (*glBindTexture)(u32, u32);
    void (*glTexParameteri)(u32, u32, i32);
    void (*glDeleteTextures)(i32, const u32*);
    void (*glGetIntegerv)(u32, i32*);
    u8 (*glIsEnabled)(u32);
    void (*glEnable)(u32);
    void (*glDisable)(u32);
    void (*glGenFramebuffers)(i32, u32*);
    void (*glGenRenderbuffers)(i32, u32*);
    void (*glBindFramebuffer)(u32, u32);
    void (*glBindRenderbuffer)(u32, u32);
    void (*glFramebufferRenderbuffer)(u32, u32, u32, u32);
    void (*glBlitFramebuffer)(i32, i32, i32, i32, i32, i32, i32, i32, u32, u32);
    void (*glBlitFramebufferNV)(i32, i32, i32, i32, i32, i32, i32, i32, u32, u32);
    void (*glRenderbufferStorage)(u32, u32, i32, i32);
} egl;
static EglHandle g_dpy = nullptr, g_configs[4];  // RGBA 8888 without and with depth and stencil; for the window; with 4 samples
static ID3D11Device* g_d3d = nullptr;
static ID3D11DeviceContext* g_d3d_ctx = nullptr;

// ANGLE keeps one state for the card and only looks at which context it belongs to when one is made
// current. So the threads take turns, and each makes its context current again when its turn comes.
static std::mutex g_turn_mu;
static std::atomic<int> g_turn_waiters{0};
static const void* g_turn_last = nullptr;
// ANGLE does not take it well when an image or a surface goes while another thread draws, as when an app ends. So what
// is not needed any more waits for the next one who has the turn.
struct GlDead { EglHandle image, surface; ID3D11Texture2D *tex, *staging; };
static std::mutex g_dead_mu;
static std::vector<GlDead> g_dead;
static void gl_bury(const GlDead& d) {
    if (!d.image && !d.surface && !d.tex && !d.staging) return;
    std::lock_guard<std::mutex> lk(g_dead_mu);
    g_dead.push_back(d);
}
static void gl_clean_up() { // with the turn
    std::vector<GlDead> dead;
    { std::lock_guard<std::mutex> lk(g_dead_mu); if (g_dead.empty()) return; dead.swap(g_dead); }
    for (auto& d : dead) {
        if (d.image) egl.eglDestroyImageKHR(g_dpy, d.image);
        if (d.surface) egl.eglDestroySurface(g_dpy, d.surface);
        if (d.staging) d.staging->Release();
        if (d.tex) d.tex->Release();
    }
}
struct GlTurn {
    bool held = false;
    bool take(const void* who) { // true: another one was here in between
        if (held) return false;
        g_turn_waiters++;
        g_turn_mu.lock();
        g_turn_waiters--;
        held = true;
        gl_clean_up();
        bool other = g_turn_last != who;
        g_turn_last = who;
        return other;
    }
    void give() { if (held) { held = false; g_turn_mu.unlock(); } }
    ~GlTurn() { give(); }
};

struct GlBuffer {
    u64 id = 0, usage = 0, size = 0, hash = 0;
    u32 width = 0, height = 0, stride = 0, format = 0, bpp = 4;
    // What ANGLE takes no such texture for is RGBA on the card: 565, 888, and the three planes of a video.
    bool wide = false, yuv = false;
    u64 u = 0, v = 0; u32 y_row = 0, c_row = 0, c_step = 0;
    Bytes rgba;
    bool whole() const { // is all of it inside the memory
        if (!yuv) return (u64)stride * bpp * height <= size;
        u64 last = (u64)(height - 1) / 2 * c_row + (u64)(width - 1) / 2 * c_step;
        return y_row >= width && (u64)y_row * height <= size && u < size && v < size && std::max(u, v) + last < size;
    }
    HANDLE section = nullptr;
    u8* view = nullptr;
    std::atomic<int> refs{0};
    ID3D11Texture2D *tex = nullptr, *staging = nullptr;
    EglHandle image = nullptr;
    std::mutex mu;
    bool cpu_reads() const { return usage & 0xF; }
    bool cpu_writes() const { return usage & 0xF0; }
    ~GlBuffer() {
        gl_bury({image, nullptr, tex, staging});
        if (view) UnmapViewOfFile(view);
        if (section) CloseHandle(section);
    }
};
typedef std::shared_ptr<GlBuffer> BufferRef;
static std::mutex g_buffers_mu;
static std::map<u64, BufferRef> g_buffers;

struct GlContext {
    EglHandle x = nullptr;
    std::set<BufferRef> written, read; // by the CPU: textures to refresh; to copy to memory after drawing
    bool drawn = false, fresh = true;  // since the last flush
    Bytes client[16];                  // vertex arrays from the guest's memory
    int version = 0;
    u32 fbo = 0, rb = 0;               // for copy_flipped
    u32 one_fbo = 0, one_rb = 0, one_w = 0, one_h = 0; // the same, for a picture with samples
};
struct GlSurface { // a picture of its own; that of a window is copied into the window's buffer when it is done
    int config = 0;                    // of g_configs
    u32 width = 0, height = 0;
    EglHandle own = nullptr;
    std::map<u64, BufferRef> buffers;  // of the window
    bool resize(u32 w, u32 h) {
        i32 at[] = {0x3057, (i32)w, 0x3056, (i32)h, 0x3038};
        EglHandle n = egl.eglCreatePbufferSurface(g_dpy, g_configs[config], at);
        if (!n) return false;
        gl_bury({nullptr, own, nullptr, nullptr}); // EGL keeps it while it is current
        own = n; width = w; height = h;
        return true;
    }
    ~GlSurface() { gl_bury({nullptr, own, nullptr, nullptr}); for (auto& b : buffers) b.second->refs--; }
};
struct GlProcess { // what goes with a guest's process
    HANDLE h = nullptr;
    int rings = 0;
    std::mutex mu;
    std::set<GlContext*> contexts;
    std::set<GlSurface*> surfaces;
    std::map<u64, int> imports;
};
static std::mutex g_gl_procs_mu;
static std::map<DWORD, std::shared_ptr<GlProcess>> g_gl_procs;

struct GlCall {
    u32 fn; u8* base; u64* a; u64 ret;
    HANDLE process;
    struct Out { int slot; u64 cap; u32 unit; bool remote; Bytes data; };
    std::vector<Out> outs;
    std::vector<Bytes> ins;
    std::vector<const char*> strings;
    const void* in(int i) {
        u64 v = a[i], n = a[i + 1];
        if (n == GL_RAW) return (const void*)v;
        if (n & GL_INLINE) return base + v;
        if (!(n & GL_REMOTE)) return nullptr;
        ins.emplace_back((size_t)GL_LEN(n));
        SIZE_T got = 0;
        ReadProcessMemory(process, (void*)v, ins.back().data(), ins.back().size(), &got);
        return ins.back().data();
    }
    u64 len(int i) { return GL_LEN(a[i + 1]); }
    void* out(int i, int unit) { // the functions write into a pattern, so that it shows how much they wrote
        if (!a[i]) return nullptr;
        u64 cap = GL_LEN(a[i + 1]);
        bool remote = a[i + 1] & GL_REMOTE;
        outs.push_back({i, cap, unit ? (u32)unit : 4u, remote, Bytes((size_t)(cap ? cap : 2048) + 8, 0xA5)});
        return outs.back().data.data();
    }
    float f(int i) { float v; memcpy(&v, a + i, 4); return v; }
    void reply(GlRing* r) {
        std::sort(outs.begin(), outs.end(), [](const Out& x, const Out& y) { return x.slot < y.slot; });
        u32 pos = 0;
        for (Out& o : outs) {
            u64 n = o.cap ? o.cap : 2048;
            while (n && o.data[(size_t)n - 1] == 0xA5) n--;
            n = (n + o.unit - 1) / o.unit * o.unit;
            if (o.cap && n > o.cap) n = o.cap;
            if (o.remote) { SIZE_T done; WriteProcessMemory(process, (void*)a[o.slot], o.data.data(), (size_t)n, &done); continue; }
            if (pos + 8 + n > GL_REPLY) n = 0;
            u32 next = pos + 8 + (((u32)n + 7) & ~7u);
            memcpy(r->reply + pos, &n, 4);
            memcpy(r->reply + pos + 4, &next, 4);
            memcpy(r->reply + pos + 8, o.data.data(), (size_t)n);
            pos = next;
        }
    }
};
static const char* const* strs(GlCall& c, int i, i32 n) {
    const char* p = (const char*)c.in(i);
    for (i32 k = 0; k < n; k++) { c.strings.push_back(p); p += strlen(p) + 1; }
    return c.strings.data();
}
#include "out/gl-host.inc"
static u8 g_gl_kind[GL_FUNCTIONS]; // 1 draws, 2 flushes

static DXGI_FORMAT dxgi_format(u32 f, u32* bpp) {
    *bpp = 4;
    switch (f) {
    case 1: case 2: return DXGI_FORMAT_R8G8B8A8_UNORM;
    case 3: *bpp = 3; return DXGI_FORMAT_R8G8B8A8_UNORM;
    case 4: *bpp = 2; return DXGI_FORMAT_R8G8B8A8_UNORM;
    case 0x11: case 0x23: case 0x32315659: *bpp = 1; return DXGI_FORMAT_R8G8B8A8_UNORM;
    case 5: return DXGI_FORMAT_B8G8R8A8_UNORM;
    case 0x16: *bpp = 8; return DXGI_FORMAT_R16G16B16A16_FLOAT;
    case 0x2B: return DXGI_FORMAT_R10G10B10A2_UNORM;
    case 0x38: *bpp = 1; return DXGI_FORMAT_R8_UNORM;
    }
    return DXGI_FORMAT_UNKNOWN;
}
static u64 content_hash(const u8* p, size_t n) {
    u64 h[4] = {n, 1, 2, 3};
    for (size_t i = 0; i + 32 <= n; i += 32) for (int k = 0; k < 4; k++) { u64 v; memcpy(&v, p + i + k * 8, 8); h[k] = (h[k] ^ v) * 0x9E3779B97F4A7C15ull; h[k] ^= h[k] >> 29; }
    return h[0] ^ _rotl64(h[1], 13) ^ _rotl64(h[2], 29) ^ _rotl64(h[3], 43);
}
// Video: BT.601, from 720 lines on BT.709, both from 16 to 235, as video players take it when nothing else is said.
static void yuv_to_rgba(const GlBuffer& b, u8* to) {
    struct K { int rv, gu, gv, bu; };
    const K k = b.height >= 720 ? K{115, 14, 34, 135} : K{102, 25, 52, 129}; // of 64
    const __m128i zero = _mm_setzero_si128(), y0 = _mm_set1_epi16(16), c0 = _mm_set1_epi16(128), yk = _mm_set1_epi16(75), half = _mm_set1_epi16(32), full = _mm_set1_epi8(-1),
                  rv = _mm_set1_epi16((short)k.rv), gu = _mm_set1_epi16((short)k.gu), gv = _mm_set1_epi16((short)k.gv), bu = _mm_set1_epi16((short)k.bu);
    std::vector<u8> cu(b.width / 2 + 16), cv(b.width / 2 + 16);
    for (u32 y = 0; y < b.height; y++, to += (size_t)b.width * 4) {
        const u8 *l = b.view + (size_t)y * b.y_row, *pu = b.view + b.u + (size_t)(y / 2) * b.c_row, *pv = b.view + b.v + (size_t)(y / 2) * b.c_row;
        if (!(y & 1)) for (u32 x = 0; x < (b.width + 1) / 2; x++) { cu[x] = pu[(size_t)x * b.c_step]; cv[x] = pv[(size_t)x * b.c_step]; }
        for (u32 x = 0; x < b.width; x += 8) {
            u8 last[8] = {};
            const u8* p = l + x;
            if (x + 8 > b.width) { memcpy(last, p, b.width - x); p = last; }
            __m128i Y = _mm_sub_epi16(_mm_unpacklo_epi8(_mm_loadl_epi64((const __m128i*)p), zero), y0);
            __m128i U = _mm_cvtsi32_si128(*(const int*)(cu.data() + x / 2)), V = _mm_cvtsi32_si128(*(const int*)(cv.data() + x / 2));
            U = _mm_sub_epi16(_mm_unpacklo_epi8(_mm_unpacklo_epi8(U, U), zero), c0);
            V = _mm_sub_epi16(_mm_unpacklo_epi8(_mm_unpacklo_epi8(V, V), zero), c0);
            Y = _mm_add_epi16(_mm_mullo_epi16(Y, yk), half); // 255 / 219
            __m128i r = _mm_srai_epi16(_mm_adds_epi16(Y, _mm_mullo_epi16(V, rv)), 6);
            __m128i g = _mm_srai_epi16(_mm_subs_epi16(_mm_subs_epi16(Y, _mm_mullo_epi16(U, gu)), _mm_mullo_epi16(V, gv)), 6);
            __m128i bl = _mm_srai_epi16(_mm_adds_epi16(Y, _mm_mullo_epi16(U, bu)), 6);
            __m128i rg = _mm_unpacklo_epi8(_mm_packus_epi16(r, r), _mm_packus_epi16(g, g)), ba = _mm_unpacklo_epi8(_mm_packus_epi16(bl, bl), full);
            __m128i out[2] = {_mm_unpacklo_epi16(rg, ba), _mm_unpackhi_epi16(rg, ba)};
            memcpy(to + (size_t)x * 4, out, (size_t)std::min(8u, b.width - x) * 4);
        }
    }
}
static void widen(GlBuffer& b) { // into b.rgba
    b.rgba.resize((size_t)b.width * b.height * 4);
    if (b.yuv) return yuv_to_rgba(b, b.rgba.data());
    for (u32 y = 0; y < b.height; y++) {
        const u8* p = b.view + (size_t)y * b.stride * b.bpp;
        u32* to = (u32*)b.rgba.data() + (size_t)y * b.width;
        if (b.bpp == 3) for (u32 x = 0; x < b.width; x++, p += 3) to[x] = p[0] | p[1] << 8 | p[2] << 16 | 0xFF000000;
        else for (u32 x = 0; x < b.width; x++) {
            u32 c = ((const u16*)p)[x], r = c >> 11, g = c >> 5 & 63, l = c & 31;
            to[x] = (r << 3 | r >> 2) | (g << 2 | g >> 4) << 8 | (l << 3 | l >> 2) << 16 | 0xFF000000;
        }
    }
}
static void to_card(GlBuffer& b) { // what the CPU wrote
    std::lock_guard<std::mutex> lk(b.mu);
    if (!b.view || !b.tex) return;
    u32 pitch = b.stride * b.bpp;
    if (!b.whole()) return;
    u64 h = b.yuv ? content_hash(b.view, (size_t)std::min<u64>(b.size, (u64)b.y_row * b.height * 3 / 2)) : content_hash(b.view, (size_t)pitch * b.height);
    if (h == b.hash) return;
    b.hash = h;
    if (b.wide) { widen(b); g_d3d_ctx->UpdateSubresource(b.tex, 0, nullptr, b.rgba.data(), b.width * 4, 0); return; }
    g_d3d_ctx->UpdateSubresource(b.tex, 0, nullptr, b.view, pitch, 0);
}
static bool from_card(GlBuffer& b, u8* to, u32 pitch) {
    std::lock_guard<std::mutex> lk(b.mu);
    if (!b.tex || b.yuv) return false;
    if (!b.staging) {
        D3D11_TEXTURE2D_DESC d;
        b.tex->GetDesc(&d);
        d.Usage = D3D11_USAGE_STAGING; d.BindFlags = 0; d.CPUAccessFlags = D3D11_CPU_ACCESS_READ; d.MiscFlags = 0;
        if (FAILED(g_d3d->CreateTexture2D(&d, nullptr, &b.staging))) return false;
    }
    g_d3d_ctx->CopyResource(b.staging, b.tex);
    D3D11_MAPPED_SUBRESOURCE m;
    if (FAILED(g_d3d_ctx->Map(b.staging, 0, D3D11_MAP_READ, 0, &m))) return false;
    for (u32 y = 0; y < b.height; y++) {
        const u8* p = (u8*)m.pData + (size_t)y * m.RowPitch;
        u8* q = to + (size_t)y * pitch;
        if (!b.wide) memcpy(q, p, (size_t)b.width * b.bpp);
        else if (b.bpp == 3) for (u32 x = 0; x < b.width; x++, p += 4, q += 3) { q[0] = p[0]; q[1] = p[1]; q[2] = p[2]; }
        else for (u32 x = 0; x < b.width; x++, p += 4) ((u16*)q)[x] = (u16)((p[0] >> 3) << 11 | (p[1] >> 2) << 5 | p[2] >> 3);
    }
    g_d3d_ctx->Unmap(b.staging, 0);
    return true;
}
static void to_memory(GlBuffer& b) {
    u32 pitch = b.stride * b.bpp;
    if (!b.view || (u64)pitch * b.height > b.size || !from_card(b, b.view, pitch)) return;
    if (b.cpu_writes()) b.hash = content_hash(b.view, (size_t)pitch * b.height);
}
static BufferRef find_buffer(u64 id) {
    std::lock_guard<std::mutex> lk(g_buffers_mu);
    auto it = g_buffers.find(id);
    return it == g_buffers.end() ? nullptr : it->second;
}
static BufferRef import_buffer(u64 id, HANDLE section, u64 size, u32 w, u32 h, u32 stride, u32 format, u64 usage, const u64* planes = nullptr) { // takes the handle
    std::lock_guard<std::mutex> lk(g_buffers_mu);
    auto it = g_buffers.find(id);
    if (it != g_buffers.end()) { CloseHandle(section); return it->second; }
    auto b = std::make_shared<GlBuffer>();
    b->id = id; b->section = section; b->size = size; b->width = w; b->height = h; b->stride = stride ? stride : w; b->format = format; b->usage = usage;
    DXGI_FORMAT f = dxgi_format(format, &b->bpp);
    D3D11_TEXTURE2D_DESC d{w, h, 1, 1, f, {1, 0}, D3D11_USAGE_DEFAULT, D3D11_BIND_RENDER_TARGET | D3D11_BIND_SHADER_RESOURCE, 0, 0};
    b->wide = format == 3 || format == 4;
    if (b->bpp == 1 && f == DXGI_FORMAT_R8G8B8A8_UNORM) b->wide = b->yuv = true;
    if (b->yuv && planes) {
        b->u = planes[0]; b->v = planes[1]; b->y_row = (u32)planes[2]; b->c_row = (u32)planes[3]; b->c_step = (u32)planes[4];
    }
    if (f == DXGI_FORMAT_UNKNOWN) { // surfaceflinger ends, and Android with it, if there is nothing to show
        fprintf(stderr, "[gl] a buffer of format %x stays black\n", format);
        d.Format = f = DXGI_FORMAT_R8G8B8A8_UNORM;
        b->yuv = true;
    }
    if (FAILED(g_d3d->CreateTexture2D(&d, nullptr, &b->tex))) { fprintf(stderr, "[gl] no texture for a buffer of %u x %u, format %x\n", w, h, format); return nullptr; }
    static const i32 none[] = {0x3038};
    b->image = egl.eglCreateImageKHR(g_dpy, nullptr, 0x3484 /* EGL_D3D11_TEXTURE_ANGLE */, b->tex, none);
    if (!b->image) { fprintf(stderr, "[gl] no image for a buffer, format %x: %x\n", format, egl.eglGetError()); return nullptr; }
    if (b->cpu_reads() || b->cpu_writes()) b->view = (u8*)map_buffer(section, size);
    if (g_trace) fprintf(stderr, "[gl] buffer %llu: %u x %u, format %x, usage %llx\n", (unsigned long long)id, w, h, format, (unsigned long long)usage);
    if (b->cpu_writes()) to_card(*b);
    g_buffers[id] = b;
    return b;
}
static void release_buffer(u64 id) { if (BufferRef b = find_buffer(id)) b->refs--; }
// A buffer can go when nobody has it any more: no image, no surface, and no handle but ours.
static void collect_buffers() {
    struct { ULONG attr, access, handles, pointers, rest[10]; } i;
    typedef LONG(NTAPI* QueryFn)(HANDLE, int, void*, ULONG, ULONG*);
    static auto query = (QueryFn)GetProcAddress(GetModuleHandleA("ntdll.dll"), "NtQueryObject");
    GlTurn turn;
    turn.take(nullptr);
    std::vector<BufferRef> gone;
    std::lock_guard<std::mutex> lk(g_buffers_mu);
    for (auto it = g_buffers.begin(); it != g_buffers.end();) {
        GlBuffer& b = *it->second;
        if (b.refs <= 0 && query(b.section, 0, &i, sizeof i, nullptr) >= 0 && i.handles <= 1) { gone.push_back(it->second); it = g_buffers.erase(it); } else ++it;
    }
}

struct GlThread {
    GlRing* r;
    HANDLE host_ev, guest_ev;
    std::shared_ptr<GlProcess> p;
    GlContext* ctx = nullptr;
    GlSurface *draw = nullptr, *read = nullptr;
};
static void before_draw(GlThread& t) {
    t.ctx->drawn = true;
    if (!t.ctx->fresh) return;
    t.ctx->fresh = false;
    for (auto& b : t.ctx->written) to_card(*b);
}
static void flushed(GlThread& t) { // others may look at what was drawn
    egl.glFlush();
    if (!t.ctx) return;
    t.ctx->fresh = true;
    if (!t.ctx->drawn) return;
    t.ctx->drawn = false;
    for (auto it = t.ctx->read.begin(); it != t.ctx->read.end();) {
        if ((*it)->refs <= 0) { it = t.ctx->read.erase(it); continue; }
        to_memory(**it);
        ++it;
    }
    for (auto it = t.ctx->written.begin(); it != t.ctx->written.end();) if ((*it)->refs <= 0) it = t.ctx->written.erase(it); else ++it;
}
static bool current(GlThread& t) {
    EglHandle d = t.draw ? t.draw->own : nullptr, r = t.read ? t.read->own : nullptr;
    return egl.eglMakeCurrent(g_dpy, d, r ? r : d, t.ctx ? t.ctx->x : nullptr);
}
// X86DBT_GLSTAT=1: where the time goes, every second.
static bool g_gl_stat = false;
static struct { std::atomic<u64> ticks, count; } g_gl_times[1200]; // by function; 1100: changes of turn, 1101: waiting for one, 1102: replies
static u64 gl_ticks() { LARGE_INTEGER t; QueryPerformanceCounter(&t); return (u64)t.QuadPart; }
struct GlTimer {
    u32 what; u64 at;
    GlTimer(u32 w) : what(w), at(g_gl_stat ? gl_ticks() : 0) {}
    ~GlTimer() { if (at && what < 1200) { g_gl_times[what].ticks += gl_ticks() - at; g_gl_times[what].count++; } }
};
static void gl_print_times() {
    LARGE_INTEGER f;
    QueryPerformanceFrequency(&f);
    std::vector<std::pair<u64, int>> v;
    u64 all = 0;
    for (int i = 0; i < 1200; i++) if (u64 t = g_gl_times[i].ticks.exchange(0)) { v.push_back({t, i}); if (i < 1100) all += t; }
    std::sort(v.rbegin(), v.rend());
    std::string line;
    char b[128];
    for (size_t i = 0; i < v.size() && i < 14; i++) {
        int k = v[i].second;
        snprintf(b, sizeof b, " %s %.1f/%llu", k < GL_FUNCTIONS ? gl_names[k] : k == 1100 ? "TURN" : k == 1101 ? "WAIT" : ("#" + std::to_string(k)).c_str(), v[i].first * 1e3 / f.QuadPart, (unsigned long long)g_gl_times[k].count.load());
        line += b;
    }
    for (auto& t : g_gl_times) t.count = 0;
    if (!v.empty()) fprintf(stderr, "[glstat] %.0f ms:%s\n", all * 1e3 / f.QuadPart, line.c_str());
}
static void again(GlThread& t) { GlTimer s(1100); egl.eglMakeCurrent(g_dpy, nullptr, nullptr, nullptr); if (t.ctx) current(t); }

// OpenGL's first row is the lowest one, Android's the top one.
static void copy_flipped(GlThread& t, GlSurface& s, GlBuffer& b) {
    i32 draw = 0, read = 0, rb = 0;
    egl.glGetIntegerv(0x8CA6, &draw);
    egl.glGetIntegerv(0x8CAA, &read);
    egl.glGetIntegerv(0x8CA7, &rb);
    bool scissor = egl.glIsEnabled(0x0C11);
    if (!t.ctx->fbo) { egl.glGenFramebuffers(1, &t.ctx->fbo); egl.glGenRenderbuffers(1, &t.ctx->rb); }
    egl.glBindRenderbuffer(0x8D41, t.ctx->rb);
    egl.glEGLImageTargetRenderbufferStorageOES(0x8D41, b.image);
    egl.glBindFramebuffer(0x8CA8, 0);
    egl.glBindFramebuffer(0x8CA9, t.ctx->fbo);
    egl.glFramebufferRenderbuffer(0x8CA9, 0x8CE0, 0x8D41, t.ctx->rb);
    if (scissor) egl.glDisable(0x0C11);
    i32 w = (i32)b.width, h = (i32)b.height;
    auto blit = t.ctx->version < 3 ? egl.glBlitFramebufferNV : egl.glBlitFramebuffer;
    if (s.config == 3) { // samples can only be merged as the picture is, without turning or scaling it
        GlContext& c = *t.ctx;
        if (!c.one_fbo) { egl.glGenFramebuffers(1, &c.one_fbo); egl.glGenRenderbuffers(1, &c.one_rb); }
        egl.glBindFramebuffer(0x8CA9, c.one_fbo);
        if (c.one_w != s.width || c.one_h != s.height) {
            egl.glBindRenderbuffer(0x8D41, c.one_rb);
            egl.glRenderbufferStorage(0x8D41, 0x8058, (i32)s.width, (i32)s.height);
            egl.glFramebufferRenderbuffer(0x8CA9, 0x8CE0, 0x8D41, c.one_rb);
            c.one_w = s.width; c.one_h = s.height;
        }
        blit(0, 0, (i32)s.width, (i32)s.height, 0, 0, (i32)s.width, (i32)s.height, 0x4000, 0x2600);
        egl.glBindFramebuffer(0x8CA8, c.one_fbo);
        egl.glBindFramebuffer(0x8CA9, c.fbo);
    }
    blit(0, 0, (i32)s.width, (i32)s.height, 0, h, w, 0, 0x4000, 0x2600);
    if (scissor) egl.glEnable(0x0C11);
    egl.glBindFramebuffer(0x8CA9, (u32)draw);
    egl.glBindFramebuffer(0x8CA8, (u32)read);
    egl.glBindRenderbuffer(0x8D41, (u32)rb);
}
static void gl_command(GlThread& t, GlCall& c) {
    u64* a = c.a;
    switch (c.fn) {
    case GLC_CREATE_CONTEXT: {
        i32 at[] = {0x3098, (i32)a[1], 0x3038};
        EglHandle x = egl.eglCreateContext(g_dpy, nullptr, a[0] ? ((GlContext*)a[0])->x : nullptr, at);
        if (!x) { fprintf(stderr, "[gl] no context: %x\n", egl.eglGetError()); return; }
        auto* n = new GlContext;
        n->x = x;
        n->version = (int)a[1];
        std::lock_guard<std::mutex> lk(t.p->mu);
        t.p->contexts.insert(n);
        c.ret = (u64)n;
        return;
    }
    case GLC_DESTROY_CONTEXT: {
        auto* x = (GlContext*)a[0];
        std::lock_guard<std::mutex> lk(t.p->mu);
        if (!t.p->contexts.erase(x)) return;
        egl.eglDestroyContext(g_dpy, x->x); // EGL keeps it while it is current
        again(t);
        if (t.ctx != x) delete x;           // else a small leak
        return;
    }
    case GLC_MAKE_CURRENT:
        if (t.ctx) flushed(t);
        t.ctx = (GlContext*)a[0]; t.draw = (GlSurface*)a[1]; t.read = (GlSurface*)a[2];
        c.ret = current(t);
        if (!c.ret) fprintf(stderr, "[gl] make current: %x\n", egl.eglGetError());
        return;
    case GLC_CREATE_SURFACE: {
        auto* s = new GlSurface;
        s->config = a[2] == 2 ? 3 : a[2] ? 1 : 0;
        if (a[0] && !s->resize((u32)a[0], (u32)a[1])) { delete s; return; }
        std::lock_guard<std::mutex> lk(t.p->mu);
        t.p->surfaces.insert(s);
        c.ret = (u64)s;
        return;
    }
    case GLC_DESTROY_SURFACE: {
        auto* s = (GlSurface*)a[0];
        std::lock_guard<std::mutex> lk(t.p->mu);
        if (t.draw == s || t.read == s) { t.draw = t.read = nullptr; current(t); }
        if (t.p->surfaces.erase(s)) delete s;
        return;
    }
    case GLC_SURFACE_SIZE: {
        auto* s = (GlSurface*)a[0];
        bool here = t.draw == s || t.read == s;
        if (here) { flushed(t); egl.eglMakeCurrent(g_dpy, nullptr, nullptr, nullptr); }
        c.ret = s->resize((u32)a[1], (u32)a[2]);
        if (here) c.ret &= (u64)current(t);
        return;
    }
    case GLC_SURFACE_BUFFER:
        if (BufferRef b = find_buffer(a[1])) ((GlSurface*)a[0])->buffers.emplace(a[1], b); // with the reference of the import
        return;
    case GLC_SWAP: {
        auto* s = (GlSurface*)a[0];
        auto it = s->buffers.find(a[1]);
        if (it == s->buffers.end() || t.draw != s || !t.ctx) { flushed(t); return; }
        copy_flipped(t, *s, *it->second);
        flushed(t);
        if (it->second->cpu_reads()) to_memory(*it->second);
        return;
    }
    case GLC_SURFACE_FORGET: {
        auto* s = (GlSurface*)a[0];
        auto it = s->buffers.find(a[1]);
        if (it == s->buffers.end()) return;
        it->second->refs--;
        s->buffers.erase(it);
        return;
    }
    case GLC_FLUSH: flushed(t); return;
    case GLC_IMPORT: {
        BufferRef b = import_buffer(a[0], (HANDLE)a[1], a[2], (u32)a[3], (u32)a[4], (u32)a[5], (u32)a[6], a[7], a + 8);
        if (b) b->refs++;
        c.ret = b != nullptr;
        return;
    }
    case GLC_RELEASE: release_buffer(a[0]); return;
    case GLC_IMAGE_TARGET: {
        BufferRef b = a[1] ? find_buffer(a[1]) : nullptr;
        EglHandle img = b ? b->image : (EglHandle)a[2];
        if (!img || !t.ctx) return;
        if (a[3]) egl.glEGLImageTargetRenderbufferStorageOES((u32)a[0], img); else egl.glEGLImageTargetTexture2DOES((u32)a[0], img);
        if (b && b->cpu_writes()) { t.ctx->written.insert(b); t.ctx->fresh = true; }
        if (b && b->cpu_reads()) t.ctx->read.insert(b);
        return;
    }
    case GLC_CREATE_IMAGE: {
        i32 at[] = {0x30BC, (i32)a[2], 0x3038};
        c.ret = t.ctx ? (u64)egl.eglCreateImageKHR(g_dpy, t.ctx->x, (u32)a[0], (void*)a[1], at) : 0;
        return;
    }
    case GLC_DESTROY_IMAGE: egl.eglDestroyImageKHR(g_dpy, (EglHandle)a[0]); return;
    case GLC_ATTRIB:
        if (a[5]) egl.glVertexAttribIPointer((u32)a[0], (i32)a[1], (u32)a[2], (i32)a[4], (void*)a[6]);
        else egl.glVertexAttribPointer((u32)a[0], (i32)a[1], (u32)a[2], (u8)a[3], (i32)a[4], (void*)a[6]);
        return;
    case GLC_ATTRIB_DATA: {
        if (!t.ctx || a[0] > 15) return;
        Bytes& d = t.ctx->client[a[0]];
        const u8* p = (const u8*)c.in(8);
        d.assign(p, p + c.len(8));
        const u8* at = d.data() - a[6]; // where the first vertex would be
        egl.glBindBuffer(0x8892, 0);
        if (a[5]) egl.glVertexAttribIPointer((u32)a[0], (i32)a[1], (u32)a[2], (i32)a[4], at);
        else egl.glVertexAttribPointer((u32)a[0], (i32)a[1], (u32)a[2], (u8)a[3], (i32)a[4], at);
        egl.glBindBuffer(0x8892, (u32)a[7]);
        return;
    }
    case GLC_READ_BUFFER: {
        void* to = c.out(3, 1);
        if (void* p = egl.glMapBufferRange((u32)a[0], (i64)a[1], (i64)a[2], 1)) { memcpy(to, p, (size_t)a[2]); egl.glUnmapBuffer((u32)a[0]); c.ret = 1; }
        return;
    }
    case GLC_WRITE_BUFFER: {
        const void* from = c.in(4);
        u32 flags = 2 | ((u32)a[3] & (8 | 0x20)) | 4; // write, the range is new; the buffer is, unsynchronized
        if (a[3] & 0x10) flags &= ~8u;                // flushed in parts: keep the others
        if (void* p = egl.glMapBufferRange((u32)a[0], (i64)a[1], (i64)a[2], flags)) { memcpy(p, from, (size_t)a[2]); egl.glUnmapBuffer((u32)a[0]); }
        return;
    }
    case GLC_READ_PIXELS: egl.glReadPixels((i32)a[0], (i32)a[1], (i32)a[2], (i32)a[3], (u32)a[4], (u32)a[5], a[7] ? c.out(7, 1) : (void*)a[6]); return;
    case GLC_STRING: { char* to = (char*)c.out(1, 1); const char* s = egl.glGetString((u32)a[0]); if (to) snprintf(to, (size_t)c.len(1), "%s", s ? s : ""); return; }
    default:
        if (!t.ctx) return; // the functions need one
        if (c.fn >= (u32)GL_FUNCTIONS) return;
        if (g_gl_kind[c.fn] == 1) before_draw(t);
        gl_forward(c);
        if (g_gl_kind[c.fn] == 2) flushed(t);
    }
}
static int gl_crash(EXCEPTION_POINTERS* e, u32 fn) {
    static std::atomic<int> told{0};
    void* at = e->ExceptionRecord->ExceptionAddress;
    HMODULE m = nullptr;
    char name[MAX_PATH] = "?";
    if (GetModuleHandleExA(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT, (LPCSTR)at, &m)) GetModuleFileNameA(m, name, MAX_PATH);
    if (told++ < 20) fprintf(stderr, "[gl] %s failed: %lx at %s+%llx, address %llx\n", fn < (u32)GL_FUNCTIONS ? gl_names[fn] : "a command", e->ExceptionRecord->ExceptionCode, strrchr(name, '\\') ? strrchr(name, '\\') + 1 : name,
                             (unsigned long long)((u64)at - (u64)m), (unsigned long long)e->ExceptionRecord->ExceptionInformation[1]);
    return EXCEPTION_EXECUTE_HANDLER;
}
static bool guarded(GlThread& t, GlCall& c) { // a mistake of one program must not take the others with it
    __try { gl_command(t, c); return true; } __except (gl_crash(GetExceptionInformation(), c.fn)) { return false; }
}
static void gl_thread(GlOpen o) {
    GlThread t;
    t.r = (GlRing*)MapViewOfFile(o.section, FILE_MAP_ALL_ACCESS, 0, 0, 0);
    CloseHandle(o.section);
    t.host_ev = o.host_ev; t.guest_ev = o.guest_ev;
    {
        std::lock_guard<std::mutex> lk(g_gl_procs_mu);
        auto& p = g_gl_procs[o.winpid];
        if (!p) { p = std::make_shared<GlProcess>(); p->h = OpenProcess(PROCESS_VM_READ | PROCESS_VM_WRITE | PROCESS_VM_OPERATION | SYNCHRONIZE, FALSE, o.winpid); }
        p->rings++;
        t.p = p;
    }
    HANDLE hs[] = {t.host_ev, t.p->h};
    GlRing* r = t.r;
    bool ended = !r || !t.p->h;
    unsigned done = 0;
    GlTurn turn;
    ULONGLONG since = 0;
    while (!ended) {
        u32 tail = r->tail;
        for (int i = 0; r->head == tail; i++) {
            if (g_turn_waiters) turn.give();
            if (i < 2000) { _mm_pause(); continue; }
            turn.give();
            r->sleeping = 1;
            MemoryBarrier();
            if (r->head == tail && WaitForMultipleObjects(2, hs, FALSE, 2000) == WAIT_OBJECT_0 + 1) { ended = true; break; }
            r->sleeping = 0;
        }
        if (ended) break;
        u8* at = r->data + tail % GL_RING;
        u32 fn = ((u32*)at)[0], size = ((u32*)at)[1];
        if (fn == GL_SKIP) { r->tail = tail + size; continue; }
        if (size < 8 || size > GL_RING - tail % GL_RING) { fprintf(stderr, "[gl] a broken ring\n"); r->dead = 1; break; }
        GlCall c{fn & ~GL_SYNC, at, (u64*)(at + 8), 0, t.p->h};
        if (c.fn == GLC_BYE) break;
        if (turn.held && g_turn_waiters && GetTickCount64() - since > 15) { turn.give(); SwitchToThread(); }
        if (!turn.held) { bool other; { GlTimer s(1101); other = turn.take(&t); } if (other) again(t); since = GetTickCount64(); }
        GlTimer timer(c.fn);
        if (!guarded(t, c)) { c.ret = 0; g_turn_last = nullptr; }
        if (fn & GL_SYNC) {
            c.reply(r);
            r->ret = c.ret;
        }
        InterlockedExchange((volatile LONG*)&r->tail, (LONG)(tail + size));
        if (fn & GL_SYNC) {
            InterlockedExchange((volatile LONG*)&r->done, (LONG)++done);
            if (r->waiting) SetEvent(t.guest_ev);
        }
    }
    turn.take(&t);
    g_turn_last = nullptr;
    egl.eglMakeCurrent(g_dpy, nullptr, nullptr, nullptr);
    if (r) UnmapViewOfFile(r);
    CloseHandle(t.host_ev);
    CloseHandle(t.guest_ev);
    std::lock_guard<std::mutex> lk(g_gl_procs_mu);
    bool dead = !t.p->h || WaitForSingleObject(t.p->h, 0) == WAIT_OBJECT_0;
    if (--t.p->rings || !dead) return;
    for (GlSurface* s : t.p->surfaces) delete s;
    for (GlContext* x : t.p->contexts) { egl.eglDestroyContext(g_dpy, x->x); delete x; }
    if (t.p->h) CloseHandle(t.p->h);
    g_gl_procs.erase(o.winpid);
}

// Compiled shaders are kept in a file: Direct3D takes long to make them.
static std::mutex g_blobs_mu;
static std::map<std::string, std::string> g_blobs;
static u64 g_blobs_size = 0;
static void blob_set(const void* k, i64 kn, const void* v, i64 vn) {
    std::lock_guard<std::mutex> lk(g_blobs_mu);
    std::string key((const char*)k, (size_t)kn);
    if (g_blobs.count(key) || g_blobs_size > (64u << 20)) return;
    g_blobs[key].assign((const char*)v, (size_t)vn);
    g_blobs_size += kn + vn;
    std::ofstream f(beside_exe("gl-cache.bin"), std::ios::binary | std::ios::app);
    u32 n[2] = {(u32)kn, (u32)vn};
    std::string all((char*)n, 8);
    all += key; all.append((const char*)v, (size_t)vn);
    f.write(all.data(), (std::streamsize)all.size());
}
static i64 blob_get(const void* k, i64 kn, void* v, i64 vn) {
    std::lock_guard<std::mutex> lk(g_blobs_mu);
    auto it = g_blobs.find(std::string((const char*)k, (size_t)kn));
    if (it == g_blobs.end()) return 0;
    if ((i64)it->second.size() <= vn) memcpy(v, it->second.data(), it->second.size());
    return (i64)it->second.size();
}
static void load_blobs() {
    std::ifstream f(beside_exe("gl-cache.bin"), std::ios::binary);
    u32 n[2];
    while (f.read((char*)n, 8) && n[0] < (1u << 20) && n[1] < (32u << 20)) {
        std::string k(n[0], 0), v(n[1], 0);
        if (!f.read(k.data(), n[0]) || !f.read(v.data(), n[1])) break;
        g_blobs_size += n[0] + n[1];
        g_blobs[k] = v;
    }
}

static bool gl_start() {
    if (!gl_wanted()) return false;
    SetDllDirectoryA(beside_exe("").c_str());
    HMODULE he = LoadLibraryA(beside_exe("libEGL.dll").c_str()), hg = LoadLibraryA(beside_exe("libGLESv2.dll").c_str());
    if (!he || !hg) return false;
    egl.eglGetProcAddress = (decltype(egl.eglGetProcAddress))GetProcAddress(he, "eglGetProcAddress");
    auto find = [&](const char* n) { void* p = (void*)GetProcAddress(hg, n); if (!p) p = (void*)GetProcAddress(he, n); return p ? p : egl.eglGetProcAddress(n); };
    static const char* const names[] = {"eglGetPlatformDisplayEXT", "eglInitialize", "eglChooseConfig", "eglCreateContext", "eglDestroyContext", "eglMakeCurrent", "eglCreatePbufferSurface",
        "eglCreateWindowSurface", "eglDestroySurface", "eglSwapBuffers", "eglSwapInterval", "eglGetError", "eglCreateImageKHR", "eglDestroyImageKHR",
        "eglQueryDisplayAttribEXT", "eglQueryDeviceAttribEXT", "eglSetBlobCacheFuncsANDROID", "glEGLImageTargetTexture2DOES", "glEGLImageTargetRenderbufferStorageOES", "glReadPixels",
        "glVertexAttribPointer", "glVertexAttribIPointer", "glMapBufferRange", "glUnmapBuffer", "glGetString", "glBindBuffer", "glFlush", "glViewport", "glDrawArrays", "glClear", "glClearColor",
        "glCreateShader", "glShaderSource", "glCompileShader", "glCreateProgram", "glAttachShader", "glLinkProgram", "glUseProgram", "glGenTextures", "glBindTexture", "glTexParameteri", "glDeleteTextures",
        "glGetIntegerv", "glIsEnabled", "glEnable", "glDisable", "glGenFramebuffers", "glGenRenderbuffers", "glBindFramebuffer", "glBindRenderbuffer", "glFramebufferRenderbuffer",
        "glBlitFramebuffer", "glBlitFramebufferNV", "glRenderbufferStorage"};
    static_assert(sizeof egl == (sizeof names / sizeof *names + 1) * sizeof(void*));
    void** to = (void**)&egl + 1; // in the order of the structure
    for (const char* n : names) if (!(*to++ = find(n))) { fprintf(stderr, "[gl] ANGLE has no %s\n", n); return false; }
    for (int i = 0; i < GL_FUNCTIONS; i++) {
        std::string f = gl_names[i];
        g_gl[i] = find(gl_names[i]);
        g_gl_kind[i] = f.rfind("glDrawBuffers", 0) == 0 ? 0 : f.rfind("glDraw", 0) == 0 || f == "glClear" || f.rfind("glClearBuffer", 0) == 0 || f == "glBlitFramebuffer" ? 1 : f == "glFlush" || f == "glFinish" ? 2 : 0;
    }
    static const i32 d3d[] = {0x3203, 0x3208, 0x3038}; // ANGLE's platform type: D3D11
    g_dpy = egl.eglGetPlatformDisplayEXT(0x3202, nullptr, d3d);
    if (!g_dpy || !egl.eglInitialize(g_dpy, nullptr, nullptr)) { fprintf(stderr, "[gl] no Direct3D 11: %x\n", egl.eglGetError()); return false; }
    i32 n = 0;
    for (int i = 0; i < 4; i++) {
        i32 a[] = {0x3024, 8, 0x3023, 8, 0x3022, 8, 0x3021, 8, 0x3025, i % 2 ? 24 : 0, 0x3026, i % 2 ? 8 : 0, 0x3033, i == 2 ? 4 : 1, 0x3040, 0x40, 0x3031, i == 3 ? 4 : 0, 0x3032, i == 3, 0x3038};
        if (!egl.eglChooseConfig(g_dpy, a, &g_configs[i], 1, &n) || !n) { fprintf(stderr, "[gl] no config\n"); return false; }
    }
    i64 dev = 0, d3 = 0;
    if (!egl.eglQueryDisplayAttribEXT(g_dpy, 0x322C, &dev) || !egl.eglQueryDeviceAttribEXT((EglHandle)dev, 0x33A1, &d3) || !d3) { fprintf(stderr, "[gl] no device\n"); return false; }
    g_d3d = (ID3D11Device*)d3;
    g_d3d->GetImmediateContext(&g_d3d_ctx);
    static const GUID mt_id = {0x9B7E4E00, 0x342C, 0x4106, {0xA1, 0x9F, 0x4F, 0x27, 0x04, 0xF6, 0x89, 0xF0}}; // ID3D10Multithread
    struct Mt : IUnknown { virtual void STDMETHODCALLTYPE Enter() = 0; virtual void STDMETHODCALLTYPE Leave() = 0; virtual BOOL STDMETHODCALLTYPE SetMultithreadProtected(BOOL) = 0; }* mt = nullptr;
    if (SUCCEEDED(g_d3d_ctx->QueryInterface(mt_id, (void**)&mt)) && mt) { mt->SetMultithreadProtected(TRUE); mt->Release(); }
    load_blobs();
    egl.eglSetBlobCacheFuncsANDROID(g_dpy, blob_set, blob_get);
    return true;
}
static void gl_main() { // a thread of the helper
    HANDLE e = gl_event();
    g_gl_stat = getenv("X86DBT_GLSTAT") != nullptr;
    InterlockedExchange(&g_sh->gl_state, gl_start() ? 1 : -1);
    if (g_sh->gl_state < 0) return;
    for (ULONGLONG last = 0;;) {
        WaitForSingleObject(e, 500);
        for (GlOpen& o : g_sh->gl_open) if (o.state == 2) { std::thread(gl_thread, o).detach(); InterlockedExchange(&o.state, 0); }
        if (GetTickCount64() - last > 1000) { last = GetTickCount64(); collect_buffers(); if (g_gl_stat) gl_print_times(); }
    }
}

// ---- The screen ----
static BufferRef screen_buffer(int i) { // the texture of a framebuffer
    ScreenFb& f = g_sh->screen.fbs[i];
    if (g_sh->gl_state != 1 || !f.id) return nullptr;
    if (BufferRef b = find_buffer(f.id)) return b;
    HANDLE h = nullptr; // nobody drew into it with the card
    if (!DuplicateHandle(g_source, f.section, GetCurrentProcess(), &h, 0, FALSE, DUPLICATE_SAME_ACCESS)) return nullptr;
    return import_buffer(f.id, h, f.size, f.width, f.height, f.pitch / 4, f.format == 0x34324258 || f.format == 0x34324241 ? 1 : 5, 0x33);
}
static Bytes g_shot;
static const u8* screen_from_card(int i) { // for pictures; as wide as the framebuffer's pitch
    BufferRef b = screen_buffer(i);
    ScreenFb& f = g_sh->screen.fbs[i];
    if (!b || b->bpp != 4 || b->cpu_writes()) return nullptr; // the memory is right
    g_shot.resize((size_t)f.pitch * f.height);
    return from_card(*b, g_shot.data(), f.pitch) ? g_shot.data() : nullptr;
}
static EglHandle g_show_ctx = nullptr, g_show_surf = nullptr; // of the thread of the windows; the surface is the one it drew to last
static COLORREF bar_color_of(HWND w); // see linux_frame.inc
// Shows a texture in a window, whose surface is *own. `top` gets a row of pixels near the upper edge, `all` everything.
// `part`: nothing outside of it.
static bool gl_draw(HWND w, RECT r, const BufferRef& b, EglHandle* own, std::vector<u32>* top = nullptr, std::vector<u32>* all = nullptr, const RECT* part = nullptr) {
    static auto scissor = (void (*)(i32, i32, i32, i32))egl.eglGetProcAddress("glScissor");

    static u32 tex = 0;
    EglHandle &ctx = g_show_ctx, &surf = *own;
    GlTurn turn;
    bool other = turn.take(&ctx);
    static const i32 at[] = {0x3098, 3, 0x3038}, none[] = {0x3038};
    if (!surf && !(surf = egl.eglCreateWindowSurface(g_dpy, g_configs[2], w, none))) { fprintf(stderr, "[gl] no surface: %x\n", egl.eglGetError()); return false; }
    if (!ctx) {
        ctx = egl.eglCreateContext(g_dpy, nullptr, nullptr, at);
        if (!ctx || !egl.eglMakeCurrent(g_dpy, surf, surf, ctx)) { fprintf(stderr, "[gl] no window: %x\n", egl.eglGetError()); g_sh->gl_state = -2; return false; }
        static const char* const src[] = {
            "#version 300 es\nout vec2 uv;void main(){vec2 p=vec2(gl_VertexID&1,gl_VertexID>>1);uv=vec2(p.x,1.0-p.y);gl_Position=vec4(p*2.0-1.0,0,1);}",
            "#version 300 es\nprecision highp float;in vec2 uv;out vec4 o;uniform sampler2D t;void main(){o=vec4(texture(t,uv).rgb,1);}"};
        u32 p = egl.glCreateProgram();
        for (int k = 0; k < 2; k++) { u32 s = egl.glCreateShader(k ? 0x8B30 : 0x8B31); egl.glShaderSource(s, 1, &src[k], nullptr); egl.glCompileShader(s); egl.glAttachShader(p, s); }
        egl.glLinkProgram(p);
        egl.glUseProgram(p);
    } else if (other || g_show_surf != surf) { egl.eglMakeCurrent(g_dpy, nullptr, nullptr, nullptr); egl.eglMakeCurrent(g_dpy, surf, surf, ctx); }
    if (g_show_surf != surf) egl.eglSwapInterval(g_dpy, 0); // the desktop's composer shows whole pictures
    g_show_surf = surf;
    if (b->cpu_writes()) to_card(*b);
    RECT c;
    GetClientRect(w, &c);
    if (c.right < 1 || c.bottom < 1) return true;
    egl.glGenTextures(1, &tex);
    egl.glBindTexture(0x0DE1, tex);
    egl.glEGLImageTargetTexture2DOES(0x0DE1, b->image);
    for (u32 p : {0x2800u, 0x2801u}) egl.glTexParameteri(0x0DE1, p, 0x2601);
    for (u32 p : {0x2802u, 0x2803u}) egl.glTexParameteri(0x0DE1, p, 0x812F);
    egl.glViewport(0, 0, c.right, c.bottom);
    COLORREF back = bar_color_of(GetParent(w));
    egl.glClearColor(GetRValue(back) / 255.f, GetGValue(back) / 255.f, GetBValue(back) / 255.f, 1);
    egl.glClear(0x4000);
    if (part) { egl.glEnable(0x0C11); scissor(part->left, c.bottom - part->bottom, part->right - part->left, part->bottom - part->top); }
    egl.glViewport(r.left, c.bottom - r.bottom, r.right - r.left, r.bottom - r.top);
    if (!part || part->right > part->left) egl.glDrawArrays(5, 0, 4);
    if (part) egl.glDisable(0x0C11);
    egl.glDeleteTextures(1, &tex);
    if (top) { top->resize(c.right); egl.glReadPixels(0, std::max(0L, c.bottom - std::max(0L, r.top) - 3), c.right, 1, 0x1908, 0x1401, top->data()); }
    if (all) { all->resize((size_t)c.right * c.bottom); egl.glReadPixels(0, 0, c.right, c.bottom, 0x1908, 0x1401, all->data()); }
    egl.eglSwapBuffers(g_dpy, surf);
    return true;
}
static bool bar_wants_color(HWND w); // see linux_frame.inc
static void bar_color(HWND w, const std::vector<u32>& row);
static RECT screen_part(const RECT& r); // see linux_drm.inc
static bool gl_show(HWND w, RECT r) { // the main screen
    static EglHandle surf = nullptr;
    // The boot animation is as large as the monitor. As soon as Android gives the main screen the size that its window had
    // last time, only a corner of the animation would be left. So its last good picture stays until it is over.
    static RECT last;
    static ULONGLONG since = 0;
    if (g_sh->boot_picture != 2) since = 0;
    else if (EqualRect(&last, &r)) { if (!since) since = GetTickCount64(); if (GetTickCount64() - since < 30000) return true; }
    last = r;
    int i = g_sh->screen.fb - 1;
    BufferRef b = i >= 0 ? screen_buffer(i) : nullptr;
    std::vector<u32> top;
    HWND frame = GetParent(w);
    RECT part = g_curtain_until ? RECT{} : screen_part(r);
    bool done = b && gl_draw(w, r, b, &surf, bar_wants_color(frame) && !g_curtain_until ? &top : nullptr, nullptr, &part);
    bar_color(frame, top);
    return done;
}
static void gl_forget(EglHandle surf) { // its window goes
    GlTurn turn;
    turn.take(&g_show_ctx);
    if (g_show_surf == surf) { egl.eglMakeCurrent(g_dpy, nullptr, nullptr, nullptr); g_show_surf = nullptr; }
    egl.eglDestroySurface(g_dpy, surf);
    g_turn_last = nullptr; // nobody's context has been made current: the next one has to, or it draws with the state of who was here before
}
