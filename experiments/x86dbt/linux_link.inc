// The line between the window's process and desktop/src/x86dbt/Desktop.java, which has the rights of Android's
// system: messages {type, length, data} in two rings of shared memory. In Android it is the device /dev/x86dbt.
// A read gives one whole message and waits for it; a write takes one. Text is UTF-8 with \n.

enum { LINK_IN, LINK_OUT }; // to Android, to Windows
enum { MSG_CLIP = 1, MSG_CLIP_SECRET = 2 }; // text was copied; and is not for the history of the clipboard
struct LinkFile { std::mutex mu; };
static const char LINK_DEVICE[] = "/dev/x86dbt";
static const u64 LINK_KEY = ~0ull - 64; // for shared_futex_wait; no memory has this one

static long long shared_futex_wait(Ctx* c, volatile u32* word, u32 val, u64 key, u32 bits, DWORD timeout);
static void link_copy(LinkRing& r, u32 at, void* p, u32 n, bool put) {
    for (u32 done = 0; done < n;) {
        u32 from = (at + done) % sizeof r.data, k = std::min<u32>(n - done, sizeof r.data - from);
        if (put) memcpy(r.data + from, (u8*)p + done, k); else memcpy((u8*)p + done, r.data + from, k);
        done += k;
    }
}
// False: there is no room, as nobody reads.
static bool link_put(int way, u32 type, const void* data, u32 n) {
    LinkRing& r = g_sh->link[way];
    while (InterlockedCompareExchange(&r.mu, 1, 0)) SwitchToThread();
    u32 head[2] = {type, n}, at = (u32)r.head;
    bool fits = n <= sizeof r.data - 8 && at - (u32)r.tail <= sizeof r.data - 8 - n;
    if (fits) {
        link_copy(r, at, head, 8, true);
        link_copy(r, at + 8, (void*)data, n, true);
        MemoryBarrier();
        r.head = (LONG)(at + 8 + n);
    }
    InterlockedExchange(&r.mu, 0);
    if (fits && way == LINK_IN) shared_futex_wake(LINK_KEY, 1, ~0u);
    return fits;
}
// -1: there is no message; -2: it is longer than `room` (and stays).
static long long link_get(int way, u32* type, void* data, u64 room) {
    LinkRing& r = g_sh->link[way];
    if (r.head == r.tail) return -1;
    while (InterlockedCompareExchange(&r.mu, 1, 0)) SwitchToThread();
    long long n = -1;
    if (u32 at = (u32)r.tail; at != (u32)r.head) {
        u32 head[2];
        link_copy(r, at, head, 8, false);
        n = head[1] <= room ? (long long)head[1] : -2;
        if (n >= 0) {
            *type = head[0];
            link_copy(r, at + 8, data, head[1], false);
            r.tail = (LONG)(at + 8 + head[1]);
        }
    }
    InterlockedExchange(&r.mu, 0);
    return n;
}

// ---- The device ----
static std::shared_ptr<LinkFile> link_open() { // for others there is no such device
    return g_cred.uid[1] == 1000 || !g_cred.uid[1] ? std::make_shared<LinkFile>() : nullptr;
}
static bool link_ready() { return g_sh->link[LINK_IN].head != g_sh->link[LINK_IN].tail; }
static long long link_read(Ctx* c, bool nonblock, u64 buf, u64 len) { // {type, data}
    if (len < 4) return -22;
    touch_pages(buf, len);
    for (;;) {
        u32 seen = (u32)g_sh->link[LINK_IN].head;
        long long n = link_get(LINK_IN, (u32*)buf, (void*)(buf + 4), len - 4);
        if (n >= 0) return n + 4;
        if (n == -2) return -90;
        if (nonblock) return -11;
        if (long long e = shared_futex_wait(c, (volatile u32*)&g_sh->link[LINK_IN].head, seen, LINK_KEY, ~0u, INFINITE); e == -4) return e;
    }
}
static long long link_write(u64 buf, u64 len) {
    if (len < 4 || len > sizeof(LinkRing::data)) return -22;
    return link_put(LINK_OUT, *(u32*)buf, (void*)(buf + 4), (u32)len - 4) ? (long long)len : -11;
}
