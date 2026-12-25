// A display and graphics memory as the Linux DRM has them. Included by linux_proc.inc.
//
// /dev/dri/card0 is a mode setting device with one screen, renderD128 only gives out buffers. The
// buffers are "dumb" ones, sections like those of memfds, so that Android's own minigbm and
// composer work with them. What is shown goes to a helper, `dbt.exe --display`: an ordinary
// Windows process with the window, because cloned processes cannot have one.

struct Gem { HANDLE section; u64 size, id; };
struct DrmFile {
    bool card = false;
    std::mutex mu;
    std::map<u32, Gem> gems;
    u32 next = 1;
    std::deque<std::array<u8, 32>> events;
    DWORD owner = GetCurrentProcessId();
    ~DrmFile() { if (owner == GetCurrentProcessId()) for (auto& g : gems) CloseHandle(g.second.section); }
};
enum : u32 { OBJ_CONNECTOR = 40, OBJ_ENCODER, OBJ_CRTC, OBJ_PLANE };
struct DrmProp { const char* name; u32 flags, objs; }; // objs: bit 0 connector, 1 crtc, 2 plane
static const DrmProp drm_props[] = { // ids are the index + 1; flags: 2 range, 4 immutable, 8 enum, 16 blob, 64 object, 128 signed range
    {"type", 8 | 4, 4}, {"FB_ID", 64, 4}, {"CRTC_ID", 64, 5}, {"CRTC_X", 128, 4}, {"CRTC_Y", 128, 4}, {"CRTC_W", 2, 4}, {"CRTC_H", 2, 4},
    {"SRC_X", 2, 4}, {"SRC_Y", 2, 4}, {"SRC_W", 2, 4}, {"SRC_H", 2, 4}, {"IN_FENCE_FD", 128, 4}, {"ACTIVE", 2, 2}, {"MODE_ID", 16, 2},
    {"OUT_FENCE_PTR", 2, 2}, {"EDID", 16 | 4, 1}, {"DPMS", 8, 1},
};
static const int DRM_PROPS = sizeof drm_props / sizeof *drm_props;
static std::mutex g_drm_mu;
static std::map<u32, Bytes> g_drm_blobs;

static u32 make_fence() { // a sync file that is signalled already
    FdObj o;
    o.fence = true;
    LARGE_INTEGER f, t;
    QueryPerformanceFrequency(&f);
    QueryPerformanceCounter(&t);
    o.id = (u64)(t.QuadPart / f.QuadPart * 1000000000 + t.QuadPart % f.QuadPart * 1000000000 / f.QuadPart);
    o.guest_path = "anon_inode:sync_file";
    o.cloexec = true;
    std::lock_guard<std::mutex> lk(g_fd_mu);
    return (u32)alloc_fd_locked(std::move(o));
}
static long long fence_ioctl(u64 time, u32 cmd, u64 arg) {
    if (cmd == 0xC0383E04) { // SYNC_IOC_FILE_INFO
        struct Info { char name[32]; i32 status; u32 flags, num, pad; u64 fences; }* i = (Info*)arg;
        struct Fence { char obj[32], driver[32]; i32 status; u32 flags; u64 time; }* f = (Fence*)i->fences;
        if (i->num && f) { memset(f, 0, sizeof *f); strcpy(f->obj, "x86dbt"); strcpy(f->driver, "x86dbt"); f->status = 1; f->time = time; }
        strcpy(i->name, "x86dbt");
        i->status = 1; i->num = 1;
        return 0;
    }
    if (cmd == 0xC0303E03) { *(i32*)(arg + 36) = (i32)make_fence(); return 0; } // SYNC_IOC_MERGE
    return -25;
}

static Bytes drm_edid(u32 w, u32 h) {
    Bytes e(128);
    static const u8 head[] = {0, 255, 255, 255, 255, 255, 255, 0, 0x60, 0x38, 1, 0, 1, 0, 0, 0, 1, 34, 1, 4, 0xA5, 7, 13, 0x78, 0x22, 0xEE, 0x95, 0xA3, 0x54, 0x4C, 0x99, 0x26, 0x0F, 0x50, 0x54};
    memcpy(e.data(), head, sizeof head);
    for (int i = 38; i < 54; i++) e[i] = 1;
    u32 ht = w + 160, vt = h + 30, clock = ht * vt * 60 / 10000;
    u8 d[18] = {(u8)clock, (u8)(clock >> 8), (u8)w, 160, (u8)(w >> 8 << 4), (u8)h, 30, (u8)(h >> 8 << 4), 48, 32, 0x35, 0, 68, 121, 0, 0, 0, 0x1E};
    memcpy(e.data() + 54, d, 18);
    static const u8 name[18] = {0, 0, 0, 0xFC, 0, 'x', '8', '6', 'd', 'b', 't', '\n', ' ', ' ', ' ', ' ', ' ', ' '};
    memcpy(e.data() + 72, name, 18);
    e[90 + 3] = e[108 + 3] = 0x10;
    u8 sum = 0;
    for (int i = 0; i < 127; i++) sum += e[i];
    e[127] = (u8)(0 - sum);
    return e;
}
static void drm_mode(u8* m) { // struct drm_mode_modeinfo
    u32 w = g_sh->screen.width, h = g_sh->screen.height;
    memset(m, 0, 68);
    u16 t[] = {(u16)w, (u16)(w + 48), (u16)(w + 80), (u16)(w + 160), 0, (u16)h, (u16)(h + 3), (u16)(h + 13), (u16)(h + 30), 0};
    *(u32*)m = (w + 160) * (h + 30) * 60 / 1000;
    memcpy(m + 4, t, 20);
    *(u32*)(m + 24) = 60;
    *(u32*)(m + 32) = 0x48; // preferred, by the driver
    snprintf((char*)m + 36, 32, "%ux%u", w, h);
}

static std::shared_ptr<DrmFile> drm_open(bool card) { auto f = std::make_shared<DrmFile>(); f->card = card; return f; }
static bool drm_has_event(DrmFile& f) { std::lock_guard<std::mutex> lk(f.mu); return !f.events.empty(); }
static long long drm_read(DrmFile& f, u64 buf, u64 len) {
    std::lock_guard<std::mutex> lk(f.mu);
    if (f.events.empty()) return -11;
    if (len < 32) return -22;
    memcpy((void*)buf, f.events.front().data(), 32);
    f.events.pop_front();
    return 32;
}
static HANDLE screen_event() { return sig_event(-1000000, true); } // tells the helper to look
static void drm_show(u32 fb) {
    if (!fb || fb > MAX_FBS || !g_sh->screen.fbs[fb - 1].id) return;
    g_sh->screen.fb = (LONG)fb;
    InterlockedIncrement(&g_sh->screen.seq);
    if (HANDLE e = screen_event()) { SetEvent(e); CloseHandle(e); }
}
static void drm_flip_event(DrmFile& f, u64 user) {
    struct { u32 type, len; u64 user; u32 sec, usec, seq, crtc; } e{2, 32, user, 0, 0, (u32)g_sh->screen.seq, OBJ_CRTC};
    u64 ms = GetTickCount64();
    e.sec = (u32)(ms / 1000); e.usec = (u32)(ms % 1000 * 1000);
    std::array<u8, 32> a;
    memcpy(a.data(), &e, 32);
    { std::lock_guard<std::mutex> lk(f.mu);
      f.events.push_back(a); }
    pipe_changed(DRM_NEWS);
}

static u32 drm_add_gem(DrmFile& f, HANDLE section, u64 size, u64 id) {
    std::lock_guard<std::mutex> lk(f.mu);
    for (auto& g : f.gems) if (g.second.id == id) { CloseHandle(section); return g.first; } // one handle per buffer
    f.gems[f.next] = {section, size, id};
    return f.next++;
}
static bool drm_gem(DrmFile& f, u32 handle, Gem* g) {
    std::lock_guard<std::mutex> lk(f.mu);
    auto it = f.gems.find(handle);
    if (it == f.gems.end()) return false;
    *g = it->second;
    return true;
}
static bool drm_map(DrmFile& f, u64 off, FdObj* o) { // the offset names the buffer, see MAP_DUMB
    Gem g;
    if (!drm_gem(f, (u32)(off >> 40), &g)) return false;
    o->is_memfd = true; o->section = g.section; o->memfd_size = g.size;
    return true;
}
// DMA_HEAP_IOCTL_ALLOC: a buffer as a descriptor, for any process to map.
static long long dma_heap_ioctl(int fd, u64 arg) {
    struct Alloc { u64 len; u32 fd, fd_flags; u64 heap_flags; }* a = (Alloc*)arg;
    if (!a) return -14;
    if (!a->len || a->fd || a->heap_flags) return -22;
    std::lock_guard<std::mutex> lk(g_fd_mu);
    auto it = g_fds.find(fd);
    if (it == g_fds.end()) return -9;
    if (it->second.guest_path != DMA_HEAP) return -25;
    u64 size = (a->len + 0xFFF) & ~0xFFFull;
    FdObj o;
    SECURITY_ATTRIBUTES sa{sizeof sa, nullptr, TRUE};
    HANDLE sec = CreateFileMappingA(INVALID_HANDLE_VALUE, &sa, PAGE_EXECUTE_READWRITE, (DWORD)(size >> 32), (DWORD)size, nullptr);
    if (!sec) return -12;
    o.section = sec;
    o.is_memfd = true; o.memfd_size = size; o.id = new_shared_key();
    o.guest_path = "/dmabuf:";
    o.acc = a->fd_flags & 3;
    o.cloexec = (a->fd_flags & 02000000) != 0;
    a->fd = (u32)alloc_fd_locked(std::move(o));
    return 0;
}
static void put_u32s(u64 to, u32* count, std::initializer_list<u32> v) {
    if (to && *count >= v.size()) memcpy((void*)to, v.begin(), v.size() * 4);
    *count = (u32)v.size();
}
static u64 drm_prop_value(u32 obj, int p) {
    std::string n = drm_props[p].name;
    Screen& s = g_sh->screen;
    if (n == "type") return 1; // primary
    if (n == "FB_ID") return s.fb;
    if (n == "CRTC_ID") return OBJ_CRTC;
    if (n == "CRTC_W") return s.width;
    if (n == "CRTC_H") return s.height;
    if (n == "SRC_W") return (u64)s.width << 16;
    if (n == "SRC_H") return (u64)s.height << 16;
    if (n == "IN_FENCE_FD") return ~0ull;
    if (n == "ACTIVE") return 1;
    if (n == "MODE_ID") return 1;
    if (n == "EDID") return 2;
    (void)obj;
    return 0;
}

static long long drm_ioctl(DrmFile& f, u32 cmd, u64 arg) {
    u32* a = (u32*)arg;
    u64* q = (u64*)arg;
    if ((cmd >> 8 & 0xFF) != 'd') return -25;
    Screen& s = g_sh->screen;
    switch (cmd & 0xFF) {
    case 0x00: { // DRM_IOCTL_VERSION
        struct V { i32 major, minor, patch; u64 name_len, name, date_len, date, desc_len, desc; }* v = (V*)arg;
        const char* name = f.card ? "virtio_gpu" : "vkms"; // the composer insists on the one, with the other minigbm takes dumb buffers
        v->major = 1; v->minor = v->patch = 0;
        auto put = [](u64& len, u64 to, const char* x) { if (to && len) memcpy((void*)to, x, std::min<u64>(len, strlen(x))); len = strlen(x); };
        put(v->name_len, v->name, name); put(v->date_len, v->date, "20260101"); put(v->desc_len, v->desc, "x86dbt display");
        return 0;
    }
    case 0x0C: // GET_CAP
        q[1] = q[0] == 1 || q[0] == 6 || q[0] == 0x12 ? 1 : q[0] == 5 ? 3 : q[0] == 8 || q[0] == 9 ? 64 : q[0] == 3 ? 24 : 0; // dumb, monotonic, crtc in event; prime; cursor; depth
        return 0;
    case 0x0D: case 0x02: case 0x11: case 0x1E: case 0x1F: return 0; // SET_CLIENT_CAP, GET_MAGIC, AUTH_MAGIC, SET_MASTER, DROP_MASTER
    case 0x09: { // GEM_CLOSE
        std::lock_guard<std::mutex> lk(f.mu);
        auto it = f.gems.find(a[0]);
        if (it == f.gems.end()) return -22;
        CloseHandle(it->second.section);
        f.gems.erase(it);
        return 0;
    }
    case 0x2D: { // PRIME_HANDLE_TO_FD
        Gem g;
        if (!drm_gem(f, a[0], &g)) return -2;
        FdObj o;
        o.is_memfd = true;
        o.memfd_size = g.size;
        o.id = g.id;
        o.guest_path = "/dmabuf:";
        o.acc = 2;
        o.cloexec = true;
        DuplicateHandle(GetCurrentProcess(), g.section, GetCurrentProcess(), &o.section, 0, TRUE, DUPLICATE_SAME_ACCESS);
        std::lock_guard<std::mutex> lk(g_fd_mu);
        a[2] = (u32)alloc_fd_locked(std::move(o));
        return 0;
    }
    case 0x2E: { // PRIME_FD_TO_HANDLE
        HANDLE sec = nullptr;
        u64 size, id;
        {
            std::lock_guard<std::mutex> lk(g_fd_mu);
            auto it = g_fds.find((int)a[2]);
            if (it == g_fds.end() || !it->second.is_memfd || it->second.section == INVALID_HANDLE_VALUE) return -22;
            DuplicateHandle(GetCurrentProcess(), it->second.section, GetCurrentProcess(), &sec, 0, TRUE, DUPLICATE_SAME_ACCESS);
            size = it->second.memfd_size; id = it->second.id;
        }
        a[0] = drm_add_gem(f, sec, size, id);
        return 0;
    }
    case 0xB2: { // CREATE_DUMB: height, width, bpp, flags, handle, pitch, size
        if (g_trace) fprintf(stderr, "[dbt] dumb buffer %u x %u, %u bits, asked for %u\n", a[1], a[0], a[2], cur_ctx()->buffer_width);
        // Exactly: SwiftShader has its rows like this, too. But pictures of videos (8 bits) need the room: apps write YV12
        // with rows of a multiple of 16 for the colours, as Android says, and that would be more than there is.
        u32 want = cur_ctx()->buffer_width, pitch = (want && a[2] != 8 && a[1] == ((want + 63) & ~63u) ? want : a[1]) * ((a[2] + 7) / 8);
        u64 size = ((u64)pitch * a[0] + 0xFFF) & ~0xFFFull;
        SECURITY_ATTRIBUTES sa{sizeof sa, nullptr, TRUE};
        HANDLE sec = CreateFileMappingA(INVALID_HANDLE_VALUE, &sa, PAGE_EXECUTE_READWRITE | SEC_RESERVE, (DWORD)(size >> 32), (DWORD)size, nullptr);
        if (!sec) return -12;
        a[4] = drm_add_gem(f, sec, size, new_shared_key());
        a[5] = pitch;
        q[3] = size;
        return 0;
    }
    case 0xB3: q[1] = (u64)a[0] << 40; return 0; // MAP_DUMB
    case 0xB4: { std::lock_guard<std::mutex> lk(f.mu); auto it = f.gems.find(a[0]); if (it != f.gems.end()) { CloseHandle(it->second.section); f.gems.erase(it); } return 0; } // DESTROY_DUMB
    }
    if (!f.card) return -22;
    switch (cmd & 0xFF) {
    case 0xA0: // GETRESOURCES
        a[8] = 0;
        put_u32s(q[1], a + 9, {OBJ_CRTC});
        put_u32s(q[2], a + 10, {OBJ_CONNECTOR});
        put_u32s(q[3], a + 11, {OBJ_ENCODER});
        a[12] = a[14] = 1; a[13] = a[15] = 8192;
        return 0;
    case 0xA1: a[4] = s.fb; a[5] = a[6] = 0; a[7] = 0; a[8] = 1; drm_mode((u8*)(a + 9)); return 0; // GETCRTC
    case 0xA2: drm_show(a[4]); return 0; // SETCRTC
    case 0xA6: a[1] = 5; a[2] = OBJ_CRTC; a[3] = 1; a[4] = 0; return 0; // GETENCODER
    case 0xA7: { // GETCONNECTOR
        if (q[1] && a[8]) drm_mode((u8*)q[1]);
        a[8] = 1;
        std::vector<u32> ids; std::vector<u64> vals;
        for (int i = 0; i < DRM_PROPS; i++) if (drm_props[i].objs & 1) { ids.push_back(i + 1); vals.push_back(drm_prop_value(OBJ_CONNECTOR, i)); }
        if (q[2] && a[9] >= ids.size()) { memcpy((void*)q[2], ids.data(), ids.size() * 4); memcpy((void*)q[3], vals.data(), vals.size() * 8); }
        a[9] = (u32)ids.size();
        put_u32s(q[0], a + 10, {OBJ_ENCODER});
        a[11] = OBJ_ENCODER; a[13] = 15; a[14] = 1; a[15] = 1; a[16] = 68; a[17] = 121; a[18] = 1; // virtual, connected, 68 x 121 mm
        return 0;
    }
    case 0xAA: { // GETPROPERTY
        u32 id = a[4];
        if (!id || id > (u32)DRM_PROPS) return -2;
        const DrmProp& p = drm_props[id - 1];
        a[5] = p.flags;
        strncpy((char*)(a + 6), p.name, 32);
        struct Enum { u64 v; char n[32]; };
        static const Enum type[] = {{0, "Overlay"}, {1, "Primary"}, {2, "Cursor"}}, dpms[] = {{0, "On"}, {3, "Off"}};
        const Enum* e = id == 1 ? type : dpms;
        u32 n = p.flags & 8 ? (id == 1 ? 3 : 2) : 0, vals = p.flags & (2 | 128) ? 2 : n;
        if (q[0] && a[14] >= vals) for (u32 i = 0; i < vals; i++) ((u64*)q[0])[i] = n ? e[i].v : i ? (p.flags & 128 ? 0x7FFFFFFF : ~0ull) : (p.flags & 128 ? (u64)-0x80000000ll : 0);
        if (n && q[1] && a[15] >= n) memcpy((void*)q[1], e, n * sizeof(Enum));
        a[14] = vals; a[15] = n;
        return 0;
    }
    case 0xAC: { // GETPROPBLOB
        Bytes b;
        if (a[0] == 1) { b.resize(68); drm_mode(b.data()); }
        else if (a[0] == 2) b = drm_edid(s.width, s.height);
        else { std::lock_guard<std::mutex> lk(g_drm_mu); auto it = g_drm_blobs.find(a[0]); if (it == g_drm_blobs.end()) return -2; b = it->second; }
        if (q[1] && a[1] >= b.size()) memcpy((void*)q[1], b.data(), b.size());
        a[1] = (u32)b.size();
        return 0;
    }
    case 0xBD: { std::lock_guard<std::mutex> lk(g_drm_mu); static u32 next = 100; a[3] = next++; g_drm_blobs[a[3]] = guest_bytes(q[0], a[2]); return 0; } // CREATEPROPBLOB
    case 0xBE: { std::lock_guard<std::mutex> lk(g_drm_mu); g_drm_blobs.erase(a[0]); return 0; } // DESTROYPROPBLOB
    case 0xB5: put_u32s(q[0], a + 2, {OBJ_PLANE}); return 0; // GETPLANERESOURCES
    case 0xB6: // GETPLANE
        a[1] = OBJ_CRTC; a[2] = s.fb; a[3] = 1; a[4] = 0;
        put_u32s(q[3], a + 5, {0x34325258, 0x34325241, 0x34324258, 0x34324241}); // XR24, AR24, XB24, AB24
        return 0;
    case 0xB9: { // OBJ_GETPROPERTIES
        u32 bit = a[5] == OBJ_CONNECTOR ? 1 : a[5] == OBJ_CRTC ? 2 : a[5] == OBJ_PLANE ? 4 : 0;
        std::vector<u32> ids; std::vector<u64> vals;
        for (int i = 0; i < DRM_PROPS; i++) if (drm_props[i].objs & bit) { ids.push_back(i + 1); vals.push_back(drm_prop_value(a[5], i)); }
        if (q[0] && a[4] >= ids.size()) { memcpy((void*)q[0], ids.data(), ids.size() * 4); memcpy((void*)q[1], vals.data(), vals.size() * 8); }
        a[4] = (u32)ids.size();
        return 0;
    }
    case 0xB8: { // ADDFB2: fb, width, height, format, flags, handles[4], pitches[4], offsets[4]
        Gem g;
        if (!drm_gem(f, a[5], &g)) return -2;
        for (int i = 0; i < MAX_FBS; i++) {
            ScreenFb& b = s.fbs[i];
            if (InterlockedCompareExchange(&b.used, 1, 0)) continue;
            b.width = a[1]; b.height = a[2]; b.format = a[3]; b.pitch = a[9]; b.offset = a[13]; b.size = g.size;
            HANDLE h = nullptr;
            DuplicateHandle(GetCurrentProcess(), g.section, root_process(), &h, 0, FALSE, DUPLICATE_SAME_ACCESS); // the helper takes it from there
            b.section = h;
            b.id = g.id;
            a[0] = i + 1;
            return 0;
        }
        return -12;
    }
    case 0xAF: { // RMFB
        u32 i = a[0] - 1;
        if (i >= MAX_FBS || !s.fbs[i].used) return -2;
        HANDLE h = nullptr;
        if (DuplicateHandle(root_process(), s.fbs[i].section, GetCurrentProcess(), &h, 0, FALSE, DUPLICATE_SAME_ACCESS | DUPLICATE_CLOSE_SOURCE)) CloseHandle(h);
        s.fbs[i].id = 0;
        InterlockedExchange(&s.fbs[i].used, 0);
        return 0;
    }
    case 0xB0: drm_show(a[1]); if (a[2] & 1) drm_flip_event(f, q[2]); return 0; // PAGE_FLIP
    case 0xB1: drm_show(a[0]); return 0; // DIRTYFB
    case 0xB7: drm_show(a[2]); return 0; // SETPLANE
    case 0xBC: { // ATOMIC: flags, count_objs, objs, count_props, props, values, reserved, user_data
        u32 fb = 0;
        u32 *objs = (u32*)q[1], *counts = (u32*)q[2], *props = (u32*)q[3];
        u64* vals = (u64*)q[4];
        for (u32 o = 0, k = 0; o < a[1]; o++) for (u32 i = 0; i < counts[o]; i++, k++) {
            if (!props[k] || props[k] > (u32)DRM_PROPS) return -22;
            std::string n = drm_props[props[k] - 1].name;
            if (objs[o] == OBJ_PLANE && n == "FB_ID") fb = (u32)vals[k];
            if (n == "OUT_FENCE_PTR" && vals[k] && !(a[0] & 0x100)) *(i32*)vals[k] = (i32)make_fence();
        }
        if (a[0] & 0x100) return 0; // TEST_ONLY
        drm_show(fb);
        if (a[0] & 1) drm_flip_event(f, q[6]);
        return 0;
    }
    }
    if (g_trace) fprintf(stderr, "[dbt] unknown DRM ioctl %x\n", cmd);
    return -22;
}

// ---- The helper with the window ----
static LRESULT CALLBACK screen_proc(HWND w, UINT m, WPARAM a, LPARAM b);
// Android's main screen is as large as its window, in the middle of a larger picture. The size is kept for the next time.
struct MainSize { int w = 0, h = 0; ULONGLONG changed = 0; }; // what Android has; when the window became another size
static MainSize g_main;
static ULONGLONG g_curtain_until = 0; // see curtain
static std::string main_size_file() { return guest_to_host("/data/local/tmp/x86dbt-size"); }
static HWND g_window = nullptr; // with the picture; its parent, g_frame, has the bar
static void tray_remove();
struct ScreenView { u64 id = 0; void* p = nullptr; };
static ScreenView g_views[MAX_FBS];
static void* map_buffer(HANDLE section, u64 size) { // it has no memory before the CPU uses it
    void* p = MapViewOfFile(section, FILE_MAP_WRITE, 0, 0, 0);
    if (p && !VirtualAlloc(p, (SIZE_T)size, MEM_COMMIT, PAGE_READWRITE)) { UnmapViewOfFile(p); p = nullptr; }
    return p;
}
static HANDLE g_source = nullptr; // the process that has the handles
#include "linux_gl.inc"

static const u8* screen_pixels(int i) {
    ScreenFb& b = g_sh->screen.fbs[i];
    ScreenView& v = g_views[i];
    if (v.id != b.id) {
        if (v.p) UnmapViewOfFile(v.p);
        v = {};
        HANDLE h = nullptr;
        if (DuplicateHandle(g_source, b.section, GetCurrentProcess(), &h, 0, FALSE, DUPLICATE_SAME_ACCESS)) { v.p = map_buffer(h, b.size); CloseHandle(h); }
        if (v.p) v.id = b.id;
    }
    return v.p ? (const u8*)v.p + b.offset : nullptr;
}
struct ScreenInfo { BITMAPINFOHEADER h; DWORD masks[3]; };
static ScreenInfo screen_info(const ScreenFb& b) {
    ScreenInfo i{};
    i.h = {sizeof i.h, (LONG)(b.pitch / 4), -(LONG)b.height, 1, 32, BI_BITFIELDS};
    bool rgba = b.format == 0x34324258 || b.format == 0x34324241; // XB24, AB24
    i.masks[0] = rgba ? 0xFF : 0xFF0000; i.masks[1] = 0xFF00; i.masks[2] = rgba ? 0xFF0000 : 0xFF;
    return i;
}
static void save_screen(const char* path) { // as a BMP file
    int i = g_sh->screen.fb - 1;
    if (i < 0) return;
    ScreenFb& b = g_sh->screen.fbs[i];
    const u8* p = screen_from_card(i);
    if (!p) p = screen_pixels(i);
    if (!p) return;
    ScreenInfo info = screen_info(b);
    BITMAPFILEHEADER h{0x4D42, 0, 0, 0, sizeof h + sizeof info};
    h.bfSize = h.bfOffBits + b.pitch * b.height;
    std::string tmp = std::string(path) + ".tmp";
    std::ofstream f(tmp, std::ios::binary);
    f.write((char*)&h, sizeof h);
    f.write((char*)&info, sizeof info);
    f.write((const char*)p, (std::streamsize)b.pitch * b.height);
    f.close();
    MoveFileExA(tmp.c_str(), path, MOVEFILE_REPLACE_EXISTING);
}
#include "linux_desktop.inc"
static int display_main(char** argv) { // section, event name's process id, rootfs
    g_rootfs = argv[2];
    g_sh = (Shared*)MapViewOfFile((HANDLE)strtoull(argv[0], nullptr, 10), FILE_MAP_ALL_ACCESS, 0, 0, 0);
    g_root_winpid = strtoul(argv[1], nullptr, 10);
    g_source = OpenProcess(PROCESS_DUP_HANDLE | SYNCHRONIZE, FALSE, g_root_winpid);
    if (!g_sh || !g_source) return 1;
    std::thread(gl_main).detach();
    std::thread(media_watcher).detach();
    if (HANDLE t = CreateThread(nullptr, 0, sound_thread, getenv("X86DBT_SHOT") ? (void*)1 : nullptr, 0, nullptr)) CloseHandle(t);
    const char* shot = getenv("X86DBT_SHOT"); // instead of a window: the picture goes to this file
    HANDLE hs[] = {screen_event(), g_source};
    LONG seen = 0;
    ULONGLONG saved = 0;
    if (shot) for (;;) {
        DWORD w = WaitForMultipleObjects(2, hs, FALSE, 500);
        if (w == WAIT_OBJECT_0 + 1) return 0;
        media_tick();
        if (seen != g_sh->screen.seq && GetTickCount64() - saved > 400) { seen = g_sh->screen.seq; saved = GetTickCount64(); save_screen(shot); }
    }
    SetProcessDpiAwarenessContext(DPI_AWARENESS_CONTEXT_PER_MONITOR_AWARE_V2);
    for (;;) {
        DWORD w = MsgWaitForMultipleObjects(2, hs, FALSE, 100, QS_ALLINPUT);
        if (w == WAIT_OBJECT_0 + 1) { tray_remove(); return 0; }
        if (seen != g_sh->screen.seq) {
            seen = g_sh->screen.seq;
            if (!g_window) {
                make_windows();
            }
            InvalidateRect(g_window, nullptr, FALSE);
            UpdateWindow(g_window);
        }
        desktop_tick();
        link_tick();
        for (MSG m; PeekMessageW(&m, nullptr, 0, 0, PM_REMOVE);) {
            if (m.message == WM_QUIT) { end_session(); return 0; }
            TranslateMessage(&m);
            DispatchMessageW(&m);
        }
    }
}
// Where Android's main screen is in the picture: in the middle, one to one (see project in Windows.java). Touches go by
// what is really shown, not by the size that Android itself would have scaled it to.
static RECT touch_frame() {
    LONG pw = g_sh->screen.width, ph = g_sh->screen.height, w = std::clamp<LONG>(g_main.w, 1, pw), h = std::clamp<LONG>(g_main.h, 1, ph);
    return {(pw - w) / 2, (ph - h) / 2, (pw - w) / 2 + w, (ph - h) / 2 + h};
}
static RECT screen_rect() { // where the whole picture would be, so that Android's part of it fills the window
    RECT c;
    GetClientRect(g_window, &c);
    LONG pw = g_sh->screen.width, ph = g_sh->screen.height, w = std::clamp<LONG>(g_main.w, 1, pw), h = std::clamp<LONG>(g_main.h, 1, ph);
    double sx = (double)c.right / w, sy = (double)c.bottom / h;
    if (sx > sy * 1.01 || sy > sx * 1.01) sx = sy = std::min(sx, sy); // it has not followed the window yet: never out of proportion
    double x = (pw - w) / 2 * sx - (c.right - w * sx) / 2, y = (ph - h) / 2 * sy;
    return {-lround(x), -lround(y), lround(pw * sx - x), lround(ph * sy - y)};
}
static RECT screen_part(const RECT& r) { // of that, what Android draws on
    LONG pw = g_sh->screen.width, ph = g_sh->screen.height, w = std::clamp<LONG>(g_main.w, 1, pw), h = std::clamp<LONG>(g_main.h, 1, ph);
    double s = (double)(r.right - r.left) / pw, t = (double)(r.bottom - r.top) / ph;
    LONG x = r.left + lround((pw - w) / 2 * s), y = r.top + lround((ph - h) / 2 * t);
    return {x, y, x + lround(w * s), y + lround(h * t)};
}
static LRESULT CALLBACK screen_proc(HWND w, UINT m, WPARAM a, LPARAM b) {
    if (m == WM_LBUTTONDOWN || m == WM_RBUTTONDOWN) SetFocus(w);
    if (m == WM_SETFOCUS) ime_window(w);
    if (LRESULT r; ime_message(w, m, a, b, &r)) return r;
    if (input_message(w, m, a, b)) return 0;
    switch (m) {
    case WM_PAINT: case WM_PRINTCLIENT: { // the latter: into a picture
        PAINTSTRUCT ps;
        HDC dc = m == WM_PAINT ? BeginPaint(w, &ps) : (HDC)a;
        int i = g_sh->screen.fb - 1;
        g_window = w;
        RECT r = screen_rect(), c;
        if (m == WM_PAINT && gl_show(w, r)) { EndPaint(w, &ps); return 0; }
        const u8* p = i >= 0 ? screen_from_card(i) : nullptr;
        if (!p && i >= 0) p = screen_pixels(i);
        GetClientRect(w, &c);
        if (p) {
            ScreenFb& f = g_sh->screen.fbs[i];
            ScreenInfo info = screen_info(f);
            SetStretchBltMode(dc, HALFTONE);
            StretchDIBits(dc, r.left, r.top, r.right - r.left, r.bottom - r.top, 0, 0, f.width, f.height, p, (BITMAPINFO*)&info, DIB_RGB_COLORS, SRCCOPY);
            ExcludeClipRect(dc, r.left, r.top, r.right, r.bottom);
        }
        FillRect(dc, &c, (HBRUSH)GetStockObject(BLACK_BRUSH));
        if (m == WM_PAINT) EndPaint(w, &ps);
        return 0;
    }
    }
    return DefWindowProcW(w, m, a, b);
}
static void start_display(HANDLE section) {
    char exe[MAX_PATH], cmd[3 * MAX_PATH];
    GetModuleFileNameA(nullptr, exe, MAX_PATH);
    SetHandleInformation(section, HANDLE_FLAG_INHERIT, HANDLE_FLAG_INHERIT);
    snprintf(cmd, sizeof cmd, "\"%s\" --display %llu %lu \"%s\"", exe, (unsigned long long)section, GetCurrentProcessId(), g_rootfs.c_str());
    STARTUPINFOA si{sizeof si};
    si.dwFlags = STARTF_USESTDHANDLES; // for messages
    DuplicateHandle(GetCurrentProcess(), GetStdHandle(STD_ERROR_HANDLE), GetCurrentProcess(), &si.hStdError, 0, TRUE, DUPLICATE_SAME_ACCESS);
    si.hStdOutput = si.hStdError;
    PROCESS_INFORMATION pi;
    if (CreateProcessA(exe, cmd, nullptr, nullptr, TRUE, CREATE_NO_WINDOW, nullptr, nullptr, &si, &pi)) {
        g_sh->helper_pid = pi.dwProcessId;
        CloseHandle(pi.hThread); CloseHandle(pi.hProcess); }
    else g_sh->gl_state = -1;
    if (si.hStdError) CloseHandle(si.hStdError);
    SetHandleInformation(section, HANDLE_FLAG_INHERIT, 0);
}
