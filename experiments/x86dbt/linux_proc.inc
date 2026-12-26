// Linux processes, signals between them, terminals and the file calls a shell needs.
// Included by dbt.cpp in front of sys(), which asks posix_sys() first.
//
// Each guest process is a Windows process. fork() is RtlCloneUserProcess: the NT kernel
// clones the address space copy-on-write, so memory, inherited handles and the translated
// code are all there in the child. execve() happens inside the process: guest memory and
// translations are dropped and the new program is loaded. Pids, exit statuses, process
// groups and pending signals live in a section every process of the session shares.

// ---- Shared process table ----
struct ProcSlot {
    volatile LONG state;       // 0 free, 1 running, 2 exited and not yet waited for
    i32 pid, ppid, pgid, sid;
    i32 status;                // wait(2) status
    volatile LONG64 pending;   // signals sent to the process
    volatile LONG sender;      // who sent the last one
    i64 utime, stime;          // 100 ns, with waited-for children; valid in state 2
    volatile LONG stop;        // 0 running, else the signal that stopped it
    volatile LONG stop_news;   // 1 stopped, 2 continued: not yet reported by wait4
    volatile LONG no_zombies;  // SIGCHLD ignored or SA_NOCLDWAIT: children vanish at once
    volatile DWORD winpid;     // 0 until the process is up
    u32 uid[3], gid[3];        // real, effective, saved
    volatile DWORD main_winid; // Windows id of the main thread
    volatile LONG paged;       // see linux_pager.inc
    volatile LONG oom_adj;     // /proc/<pid>/oom_score_adj; for lmkd
    volatile LONG ctty;        // the terminal of its session: 1 + n for /dev/pts/<n>, else 0
};
struct ThreadSlot {            // every thread but the main ones, for /proc/<pid>/task
    volatile LONG pid;         // 0 free, -1 being filled in
    i32 tid;
    DWORD winid;
    char comm[16];
};
static const int MAX_THREADS = 8192;
static const int MAX_PROCS = 1024;
struct ProcName {              // for /proc/<pid>
    char comm[16], exe[128];
    u32 cmd_len;
    char cmd[348];
    u64 args, args_end;        // where they are in the process's memory: it may write another name there
    char label[88];            // for SELinux, as set by the process; empty: that of su
};
struct FileDesc {              // an open file description, for flock: which dup and fork share
    volatile LONG refs;        // descriptors in all processes, 0 = slot free
    volatile LONG lock;        // 0 none, 1 shared, 2 exclusive
    u64 ino;
};
static const int MAX_DESCS = 16384;
struct FutexWait {             // a futex wait in shared memory, which WaitOnAddress only knows within a process
    volatile LONG state;       // 0 free, 1 being filled in, 2 waiting, 3 woken
    LONG pid;
    u32 bits;                  // of FUTEX_WAIT_BITSET
    u64 key;
};
static const int MAX_FUTEX_WAITS = 1024;
struct ScreenFb { volatile LONG used; u32 width, height, format, pitch, offset; u64 size, id; HANDLE section; }; // handle of the first process
static const int MAX_FBS = 64;
static const int MAX_BPF = 1024;
struct BpfSlot { HANDLE section; u32 kind; volatile LONG lock; u32 uid, gid; };
struct InputEvent { i64 us; u16 type, code; i32 value; };
static const int INPUT_RING = 1024;
struct InputRing { volatile LONG mu, head; InputEvent ev[INPUT_RING]; }; // see linux_input.inc
struct Screen { u32 width, height; volatile LONG fb, seq; ScreenFb fbs[MAX_FBS]; }; // see linux_drm.inc
struct GlOpen { volatile LONG state; DWORD winpid; HANDLE section, host_ev, guest_ev; }; // a new ring for the helper: 0 free, 1 being filled in, 2 ready
static const int MAX_GL_OPEN = 32;
struct SoundRing { volatile LONG run, format; volatile ULONGLONG alive; u32 rate, channels; volatile LONG64 written, played; u8 data[256 << 10]; }; // frames since the start; see linux_sound.inc
static const int MAX_PTYS = 256;
struct LinkRing { volatile LONG mu, head, tail; u8 data[1 << 20]; }; // see linux_link.inc
struct AppBuffer { u64 id, size; HANDLE section; u32 width, height, stride; }; // handle of the first process
struct AppScreen { volatile LONG display, mu, seq; int current; u32 next; AppBuffer buffers[6]; }; // see linux_windows.inc
struct MemfdSeals { volatile LONG64 id; volatile LONG seals, no_access; };
struct PipeWait { volatile LONG64 id; volatile LONG ev, pid; }; // someone polls this pipe, see pipe_changed
struct Shared {
    PipeWait pipe_waits[256]; volatile LONG pipe_waiters, poll_events;
    MemfdSeals memfds[4096];   // by the id, of those that have any; see memfd_may
    SoundRing sound;
    AppScreen apps[32];
    LinkRing link[4];
    Screen screen;
    DWORD helper_pid;          // Windows' number of the process with the window
    volatile LONG maps_lock, maps_pid; u32 maps_len; HANDLE maps_section; // /proc/<pid>/maps: a process answers for itself, see answer_maps
    volatile LONG boot_picture; // of the boot animation: 1 it runs, 2 and is out of place by now, see gl_show; 0 none
    volatile LONG gl_state;    // see linux_gl.inc: 0 not known yet, 1 the graphics card draws, below 0 it does not
    GlOpen gl_open[MAX_GL_OPEN];
    volatile LONG next_id;     // last pid/tid handed out
    volatile LONG logd_up;     // see write_log
    volatile LONG fuse_next, fuse_gone, fuse_greeted[64]; // see linux_fuse.inc
    volatile LONG booted;      // Android is up, and can be asked to shut down
    volatile LONG fg_pgid;     // foreground process group of the terminal
    volatile LONG pty_pgrp[MAX_PTYS]; // and of the pseudo terminals, see linux_pty.inc
    volatile float load[3];    // see load_sampler
    u8 termios[36];
    volatile LONG tty_lock;    // guards the two below
    LONG tty_len;              // terminal input that was read but not used yet; shared, so that
    char tty_buf[16384];       // a program finds what the shell read ahead
    ProcSlot procs[MAX_PROCS];
    volatile LONG thread_top;  // one past the highest slot used
    ThreadSlot threads[MAX_THREADS];
    ProcName names[MAX_PROCS]; // same index as procs
    volatile LONG desc_hint, desc_top; // next slot to try, one past the highest used
    volatile LONG flock_mu;
    FileDesc descs[MAX_DESCS];
    volatile LONG64 next_key;  // see SharedView
    volatile LONG prop_mu;     // writers of the Android properties
    volatile LONG ctl_head, ctl_tail; char ctl[32][128]; // "ctl." properties, for android-init.c; under prop_mu
    volatile LONG bpf_top; BpfSlot bpf[MAX_BPF]; // see linux_bpf.inc
    InputRing input[2];        // see linux_input.inc
    volatile LONG futex_top;   // one past the highest slot used
    FutexWait futexes[MAX_FUTEX_WAITS];
};
static Shared* g_sh = nullptr;
static ProcSlot* g_me = nullptr;
static DWORD g_root_winpid = 0;
static HANDLE g_sig_ev = nullptr;    // named; set by whoever sends this process a signal
static Ctx* g_main_ctx = nullptr;
static std::mutex g_child_mu;
static std::map<int, HANDLE> g_children;
static i64 g_child_utime = 0, g_child_stime = 0;
static std::atomic<i64> g_alarm_at{0};   // GetTickCount64 of the next SIGALRM, 0 = none
static std::atomic<i64> g_alarm_every{0};
static u32 g_umask = 022;
static void wake_watcher() { if (g_sig_ev) SetEvent(g_sig_ev); }
struct LinkLog {               // shared by all sessions on one rootfs
    volatile LONG64 size;      // valid bytes of the symlink file
    u64 base;                  // its size when `tail` was empty
    char tail[(4 << 20) - 16]; // what was appended since; after that readers go to the file
};
static LinkLog* g_link_log = nullptr;
static HANDLE g_links_mu = nullptr;
static PSECURITY_DESCRIPTOR g_owner_sd = nullptr; // full access for the owner, see set_up_new_dir
static DWORD g_con_in_mode = 0, g_con_out_mode = 0;
static HANDLE g_con_in = INVALID_HANDLE_VALUE, g_con_out = INVALID_HANDLE_VALUE;
static UINT g_con_cp = 0, g_con_ocp = 0;
static volatile bool g_stopped = false; // all threads wait for SIGCONT
static std::atomic<Ctx*> g_exec_ctx{nullptr}; // it is in execve: the other threads have to go
static bool g_con_stale = false;     // cloned: the console does not know this process yet

static const long long EXEC_DONE = LLONG_MIN;  // from execve: the registers are the new program's

struct RtlUserProcessInfo { ULONG len; HANDLE process, thread; HANDLE cid[2]; u8 image[64]; };
typedef LONG(NTAPI* RtlCloneUserProcessFn)(ULONG, void*, void*, HANDLE, RtlUserProcessInfo*);
static const LONG STATUS_PROCESS_CLONED = 0x129;

// The event that tells process `pid` to look at its signals. CreateEvent and OpenEvent look
// names up below a directory handle that a cloned process lacks, so this gives the full path.
static HANDLE sig_event(int pid, bool create) {
    struct UStr { USHORT len, max; wchar_t* p; };
    struct ObjAttr { ULONG len; HANDLE root; UStr* name; ULONG flags; void *sd, *qos; };
    typedef LONG(NTAPI* CreateFn)(HANDLE*, ACCESS_MASK, ObjAttr*, int, BOOLEAN);
    typedef LONG(NTAPI* OpenFn)(HANDLE*, ACCESS_MASK, ObjAttr*);
    static HMODULE nt = GetModuleHandleA("ntdll.dll");
    static auto create_fn = (CreateFn)GetProcAddress(nt, "NtCreateEvent");
    static auto open_fn = (OpenFn)GetProcAddress(nt, "NtOpenEvent");
    static DWORD session = [] { DWORD id = 0; ProcessIdToSessionId(GetCurrentProcessId(), &id); return id; }();
    wchar_t path[128];
    int n = session ? swprintf(path, 128, L"\\Sessions\\%lu\\BaseNamedObjects\\x86dbt-%lu-%d", session, g_root_winpid, pid)
                    : swprintf(path, 128, L"\\BaseNamedObjects\\x86dbt-%lu-%d", g_root_winpid, pid);
    UStr name{(USHORT)(n * 2), (USHORT)(n * 2 + 2), path};
    ObjAttr oa{sizeof oa, nullptr, &name, 0x40 | (create ? 0x80u : 0u), nullptr, nullptr}; // case-insensitive, open if there
    HANDLE h = nullptr;
    LONG st = create ? create_fn(&h, EVENT_ALL_ACCESS, &oa, 1 /* auto-reset */, TRUE) : open_fn(&h, EVENT_MODIFY_STATE, &oa);
    return st >= 0 ? h : nullptr;
}

static ProcSlot* find_proc(int pid) {
    for (auto& p : g_sh->procs) if (p.state && p.pid == pid) return &p;
    return nullptr;
}

static ProcSlot* new_proc(int pid, int ppid, int pgid, int sid) {
    for (auto& p : g_sh->procs) {
        if (InterlockedCompareExchange(&p.state, 1, 0)) continue;
        p.pid = pid; p.ppid = ppid; p.pgid = pgid; p.sid = sid;
        p.status = 0; p.pending = 0; p.stop = 0; p.stop_news = 0; p.no_zombies = 0; p.winpid = p.main_winid = 0; p.utime = p.stime = 0;
        p.oom_adj = g_me ? g_me->oom_adj : 0;
        p.ctty = g_me ? g_me->ctty : 0;
        memcpy(p.uid, g_cred.uid, sizeof p.uid); memcpy(p.gid, g_cred.gid, sizeof p.gid);
        return &p;
    }
    return nullptr;
}

static Ctx* cur_ctx() { return (Ctx*)TlsGetValue(g_tls_ctx_slot); }

static void register_thread(Ctx* c, DWORD winid) {
    for (int i = 1; i < MAX_THREADS; i++) {
        ThreadSlot& t = g_sh->threads[i];
        if (t.pid || InterlockedCompareExchange(&t.pid, -1, 0)) continue;
        t.tid = (i32)c->tid;
        t.winid = winid;
        memcpy(t.comm, c->comm, sizeof t.comm);
        for (LONG top; (top = g_sh->thread_top) <= i;) InterlockedCompareExchange(&g_sh->thread_top, i + 1, top);
        InterlockedExchange(&t.pid, (LONG)g_pid);
        c->thread_slot = i;
        return;
    }
}

static void unregister_threads(int pid) { // of a process that is gone
    for (LONG i = 1; i < g_sh->thread_top; i++) InterlockedCompareExchange(&g_sh->threads[i].pid, 0, pid);
}

static void free_futex_waits(int pid) {
    for (LONG i = 0; i < g_sh->futex_top; i++)
        if (g_sh->futexes[i].pid == pid && g_sh->futexes[i].state) InterlockedExchange(&g_sh->futexes[i].state, 0);
}

static bool sig_default_ignored(int s) { return s == 17 || s == 18 || s == 23 || s == 28; }
static bool sig_default_stops(int s) { return s >= 19 && s <= 22; }

// Input read ahead from the terminal, shared by the session.
struct TtyBuf {
    TtyBuf() { while (InterlockedCompareExchange(&g_sh->tty_lock, (LONG)GetCurrentProcessId(), 0)) Sleep(0); }
    ~TtyBuf() { InterlockedExchange(&g_sh->tty_lock, 0); }
    void add(const char* p, size_t n) {
        n = std::min(n, sizeof g_sh->tty_buf - g_sh->tty_len);
        memcpy(g_sh->tty_buf + g_sh->tty_len, p, n);
        g_sh->tty_len += (LONG)n;
    }
    size_t take(void* to, size_t n, bool line) { // in line mode at most one line
        // Converted only now: what the shell read ahead in raw mode may go to a program in line mode.
        if (((u32*)g_sh->termios)[0] & 0x100) std::replace(g_sh->tty_buf, g_sh->tty_buf + g_sh->tty_len, '\r', '\n'); // ICRNL
        n = std::min<size_t>(n, g_sh->tty_len);
        if (line) if (auto* nl = (const char*)memchr(g_sh->tty_buf, '\n', n)) n = nl - g_sh->tty_buf + 1;
        memcpy(to, g_sh->tty_buf, n);
        g_sh->tty_len -= (LONG)n;
        memmove(g_sh->tty_buf, g_sh->tty_buf + n, g_sh->tty_len);
        return n;
    }
    void clear() { g_sh->tty_len = 0; }
};

static void post_signal(ProcSlot* p, int sig) {
    if (sig == 18) InterlockedAnd64(&p->pending, ~(0xFll << 18)); // SIGCONT and the stop signals cancel each other
    if (sig_default_stops(sig)) InterlockedAnd64(&p->pending, ~(1ll << 17));
    p->sender = g_me->pid;
    InterlockedOr64(&p->pending, 1ll << (sig - 1));
    if (p == g_me) { SetEvent(g_sig_ev); return; }
    HANDLE e = sig_event(p->pid, false);
    if (e) { SetEvent(e); CloseHandle(e); }
}

// The rest of a siginfo from another process: si_pid, si_uid, and of a child how it ended. The zygote tells the system.
static void sender_info(i32* si, int sig, int sender) {
    ProcSlot* p = find_proc(sender);
    si[4] = sender;
    si[5] = p ? (i32)p->uid[0] : 0;
    if (sig != 17 || !p) return;
    int st = p->status;
    si[2] = p->state == 2 ? (st & 0x7F ? 2 : 1) : p->stop_news == 2 ? 6 : p->stop ? 5 : 1; // CLD_KILLED, CLD_EXITED, CLD_CONTINUED, CLD_STOPPED
    si[6] = st & 0x7F ? st & 0x7F : st >> 8 & 0xFF;
}

static void cpu_times(i64* u, i64* s) {
    FILETIME c, e, k, us;
    GetProcessTimes(GetCurrentProcess(), &c, &e, &k, &us);
    *u = (i64)(((u64)us.dwHighDateTime << 32) | us.dwLowDateTime);
    *s = (i64)(((u64)k.dwHighDateTime << 32) | k.dwLowDateTime);
}

static void close_host_sockets();
static void drop_file_locks();

// Ends this process with a wait(2) status.
// Windows tells nobody when there is something in a pipe, so whoever polls one is put down in g_sh->pipe_waits, with the
// number of its event (see poll_event), and who has written, read or closed looks there. Pipes from outside have no id.
static HANDLE sig_event(int pid, bool create);
static const u64 INPUT_NEWS = 1, DRM_NEWS = 2; // ids like those of pipes, for our own devices
static const int POLL_EVENTS = -100000; // names of these events, for sig_event
static struct { std::mutex mu; std::map<LONG, HANDLE> known; } g_poll_events; // of other threads and processes
static int pipe_wait(u64 id, int ev) { // the place, or -1: no room
    for (int i = 0; i < (int)std::size(g_sh->pipe_waits); i++) {
        PipeWait& w = g_sh->pipe_waits[i];
        if (w.pid || InterlockedCompareExchange(&w.pid, (LONG)g_pid, 0)) continue;
        w.ev = ev;
        InterlockedIncrement(&g_sh->pipe_waiters);
        InterlockedExchange64(&w.id, (i64)id);
        return i;
    }
    return -1;
}
static void pipe_wait_over(int i) {
    PipeWait& w = g_sh->pipe_waits[i];
    if (InterlockedExchange64(&w.id, 0)) InterlockedDecrement(&g_sh->pipe_waiters);
    InterlockedExchange(&w.pid, 0);
}
static void free_pipe_waits(int pid) { for (int i = 0; g_sh->pipe_waiters > 0 && i < (int)std::size(g_sh->pipe_waits); i++) if (g_sh->pipe_waits[i].pid == pid) pipe_wait_over(i); }
static void pipe_changed(u64 id) {
    if (!id || g_sh->pipe_waiters <= 0) return;
    for (PipeWait& w : g_sh->pipe_waits) {
        if (w.id != (i64)id) continue;
        LONG ev = w.ev;
        std::lock_guard<std::mutex> lk(g_poll_events.mu);
        if (g_poll_events.known.size() > 200) { for (auto& k : g_poll_events.known) if (k.second) CloseHandle(k.second); g_poll_events.known.clear(); }
        HANDLE& h = g_poll_events.known[ev];
        if (!h) h = sig_event(ev, false);
        if (h) SetEvent(h);
    }
}
static void pipes_at_exit() { // who waits for the end of one hears of it now
    std::vector<u64> ids;
    std::unique_lock<std::mutex> lk(g_fd_mu, std::try_to_lock);
    if (!lk) return;
    // Closed in any case, also when nobody waits yet: who begins to after this looks, and has to see the end then.
    for (auto& f : g_fds) if (f.second.is_pipe && f.second.id) { CloseHandle(f.second.h); f.second.h = INVALID_HANDLE_VALUE; ids.push_back(f.second.id); }
    lk.unlock();
    for (u64 id : ids) pipe_changed(id);
}

[[noreturn]] static void exit_proc(int status) {
    if (g_me && getenv("X86DBT_EXIT")) fprintf(stderr, "[dbt] %llu blocks in %.0f ms, pages written to %llu in %.0f ms, blocks taken back %llu\n[dbt] process %d (%s), thread %s: %s %d\n", (unsigned long long)st_blocks, qpc_ms(st_xlate_ticks), (unsigned long long)st_jit_inval, qpc_ms(st_inval_ticks), (unsigned long long)st_taken_back, g_me->pid, g_sh->names[g_me - g_sh->procs].comm, cur_ctx() ? cur_ctx()->comm : "?", status & 0x7F ? "ended by signal" : "exits with", status & 0x7F ? status & 0x7F : status >> 8);
    writeback_at_exit();
    fflush(stdout);
    print_stats();
    drop_file_locks(); // before the parent hears of it: it may take the same lock next
    if (GetCurrentProcessId() == g_root_winpid) {
        close_host_sockets();
        if (g_con_in != INVALID_HANDLE_VALUE) { SetConsoleMode(g_con_in, g_con_in_mode); SetConsoleCP(g_con_cp); }
        if (g_con_out != INVALID_HANDLE_VALUE) { SetConsoleMode(g_con_out, g_con_out_mode); SetConsoleOutputCP(g_con_ocp); }
    }
    if (g_me) {
        unregister_threads(g_me->pid);
        free_futex_waits(g_me->pid);
        free_pipe_waits(g_me->pid);
        pipes_at_exit();
        for (auto& p : g_sh->procs) // the slot may be getting a new owner this moment
            if (p.state && InterlockedCompareExchange((volatile LONG*)&p.ppid, 1, g_me->pid) == g_me->pid && p.state == 2) p.state = 0;
        i64 u, s;
        cpu_times(&u, &s);
        g_me->utime = u + g_child_utime;
        g_me->stime = s + g_child_stime;
        g_me->status = status;
        ProcSlot* parent = find_proc(g_me->ppid);
        if (parent && parent->state == 1 && !parent->no_zombies) {
            InterlockedExchange(&g_me->state, 2);
            post_signal(parent, 17);
        } else {
            InterlockedExchange(&g_me->state, 0);
            if (parent) post_signal(parent, 17);
        }
    }
    // Not ExitProcess: DLL detach code does not expect to run in a cloned process.
    TerminateProcess(GetCurrentProcess(), (status & 0x7F) ? 128 + (status & 0x7F) : (status >> 8) & 0xFF);
    for (;;) Sleep(INFINITE);
}

static const u64 UNBLOCKABLE = 1ull << 8 | 1ull << 18; // SIGKILL and SIGSTOP

static u64 deliver_signal_frame(Ctx* c, int sig, u64 fault_addr, u64 fault_rip, u64 fault_err, int sender);

// Signals sent to the process go to the main thread, or if that blocks them to any other that
// does not. Only the main thread looks at the ones that stop or do nothing.
static u64 process_signals(Ctx* c) {
    u64 p = (u64)g_me->pending;
    if (c == g_main_ctx || !p) return p;
    u64 out = 0;
    for (p &= g_main_ctx->sigmask; p; p &= p - 1) {
        int sig = (int)_tzcnt_u64(p) + 1;
        u64 h = g_sigactions[sig].handler;
        if (h > 1 || (h == 0 && !sig_default_ignored(sig) && !sig_default_stops(sig))) out |= 1ull << (sig - 1);
    }
    return out;
}

static u64 deliverable(Ctx* c) {
    return (c->tpending.load() | process_signals(c)) & (~c->sigmask | UNBLOCKABLE);
}

// Takes one pending signal off the list; false if another thread was faster.
static bool claim_signal(Ctx* c, int sig, int* sender = nullptr) {
    u64 bit = 1ull << (sig - 1);
    if (sender) *sender = -(int)g_pid;
    if (c->tpending.fetch_and(~bit) & bit) return true;
    if (sender) *sender = g_me->sender ? (int)g_me->sender : 1;
    return (process_signals(c) & bit) && ((u64)InterlockedAnd64(&g_me->pending, ~(LONG64)bit) & bit);
}

// For programs that ask for signals instead of having a handler (sigtimedwait, signalfd): takes one of `set` that waits for
// this thread or the process. 0: none; else its number, and `si` is its siginfo.
static u64 queued(Ctx* c) { return c->tpending.load() | (u64)g_me->pending; }
static int take_queued(Ctx* c, u64 set, i32 (&si)[32]) {
    while (u64 hit = queued(c) & set) {
        int sig = (int)_tzcnt_u64(hit) + 1;
        u64 bit = 1ull << (sig - 1);
        bool own = (c->tpending.fetch_and(~bit) & bit) != 0;
        int from = sig;
        bool timer = own && c->timer_sig.compare_exchange_strong(from, 0);
        int sender = g_me->sender;
        if (!own && !((u64)InterlockedAnd64(&g_me->pending, ~(LONG64)bit) & bit)) continue; // another thread was faster
        memset(si, 0, sizeof si);
        si[0] = sig;
        if (timer) { si[2] = -2; ((u64*)si)[3] = c->timer_value; } // SI_TIMER
        else if (own) { si[2] = -6; si[4] = (i32)g_pid; si[5] = (i32)g_me->uid[0]; } // SI_TKILL
        else sender_info(si, sig, sender);
        return sig;
    }
    return 0;
}
static struct { std::mutex mu; Waiters waiters; } g_signal_fds; // who polls or reads a signalfd; the watcher wakes them
static long long signalfd_read(Ctx* c, u64 set, u64 buf, u64 len) { // struct signalfd_siginfo has another order
    if (len < 128) return -22;
    u64 done = 0;
    for (i32 si[32]; done + 128 <= len && take_queued(c, set, si); done += 128) {
        i32 out[32] = {si[0], si[1], si[2]};
        if (si[2] == -2) { out[11] = si[6]; memcpy(&out[12], &si[6], 8); }
        else { out[3] = si[4]; out[4] = si[5]; if (si[0] == 17) out[10] = si[6]; }
        memcpy((void*)(buf + done), out, 128);
    }
    return done ? (long long)done : -11;
}

static bool must_leave(Ctx* c) { // for another thread's execve
    Ctx* e = g_exec_ctx.load();
    return e && e != c;
}

// SIGSTOP and friends: every thread stops by itself where it looks at signals anyway, so none
// holds a lock meanwhile. The watcher brings them there. One in a blocking call may stay in it.
static void park(Ctx* c) {
    c->parked = true;
    while (g_stopped && !must_leave(c)) WaitForSingleObject(c->wake_ev, 100);
    c->parked = false;
}

// The default action of SIGTSTP and friends: the main thread waits here for SIGCONT.
static void stop_here(Ctx* c, int sig) {
    auto others = [&](bool wake) {
        bool running = false;
        std::lock_guard<std::mutex> lk(g_threads_mu);
        for (Ctx* t : g_threads) {
            if (t == c) continue;
            if (wake) SetEvent(t->wake_ev);
            running |= !t->parked;
        }
        return running;
    };
    ProcSlot* parent = find_proc(g_me->ppid);
    c->parked = true;
    g_stopped = true;
    SetEvent(g_sig_ev);
    for (int i = 0; i < 10 && !must_leave(c) && others(false); i++) Sleep(1);
    InterlockedExchange(&g_me->stop, sig);
    InterlockedExchange(&g_me->stop_news, 1);
    if (parent) post_signal(parent, 17);
    while (!(g_me->pending & (1ll << 17)) && !must_leave(c)) WaitForSingleObject(c->wake_ev, 100); // SIGKILL: the watcher ends us
    bool leave = must_leave(c);
    if (!leave && g_sigactions[18].handler <= 1) InterlockedAnd64(&g_me->pending, ~(1ll << 17));
    InterlockedExchange(&g_me->stop, 0);
    InterlockedExchange(&g_me->stop_news, 2);
    if (parent) post_signal(parent, 17);
    c->parked = false;
    g_stopped = false;
    others(true);
    // The thread that is main now goes on with the stop, unless SIGCONT has come already.
    for (LONG64 p = g_me->pending; leave && !(p & (1ll << 17));) {
        LONG64 seen = InterlockedCompareExchange64(&g_me->pending, p | (1ll << (sig - 1)), p);
        if (seen == p) break;
        p = seen;
    }
}

// Whether a pending signal would interrupt a blocking call (ignored ones are dropped). Called
// by the thread itself and by the signal watcher.
static bool interrupted(Ctx* c) {
    if (must_leave(c)) return true;
    if (g_stopped && c != g_main_ctx && cur_ctx() == c) park(c);
    for (u64 p = deliverable(c); p; p &= p - 1) {
        int sig = (int)_tzcnt_u64(p) + 1;
        u64 h = g_sigactions[sig].handler;
        if (h == 0 && sig_default_stops(sig)) {
            if (c != g_main_ctx) { // stopping is the main thread's job
                if (claim_signal(c, sig)) post_signal(g_me, sig);
                continue;
            }
            if (cur_ctx() != c) return true;
            if (claim_signal(c, sig)) stop_here(c, sig); // the call this one is in goes on afterwards
            return interrupted(c);
        }
        if (h > 1 || (h == 0 && !sig_default_ignored(sig))) return true;
        if (sig == 18 && cur_ctx() != c) continue; // the thread may be about to stop and need it
        claim_signal(c, sig);
    }
    return false;
}

// Ends the calling guest thread, which is not the last one.
[[noreturn]] static void leave_thread(Ctx* c) {
    if (c->thread_slot) InterlockedExchange(&g_sh->threads[c->thread_slot].pid, 0);
    if (c->clear_child_tid) {
        *(volatile u32*)c->clear_child_tid = 0;
        WakeByAddressAll((void*)c->clear_child_tid);
    }
    free_ctx(c);
    if (Ctx* e = g_exec_ctx.load()) SetEvent(e->wake_ev);
    // The thread-detach code of DLLs does not expect to run in a cloned process.
    if (GetCurrentProcessId() != g_root_winpid) TerminateThread(GetCurrentThread(), 0);
    ExitThread(0);
}

// Before going back to guest code at c->next_rip: runs what pending signals ask for.
// Returns the host address of a handler, or 0.
static u64 take_signal(Ctx* c) {
    if (g_stopped && c != g_main_ctx) park(c);
    if (must_leave(c)) leave_thread(c);
    while (u64 p = deliverable(c)) {
        int sig = (int)_tzcnt_u64(p) + 1;
        int sender;
        if (!claim_signal(c, sig, &sender)) continue;
        u64 h = g_sigactions[sig].handler;
        if (h == 1 || (h == 0 && sig_default_ignored(sig))) continue;
        if (h == 0 && sig_default_stops(sig)) {
            if (c == g_main_ctx) stop_here(c, sig);
            else { // the main thread stops the process; do not run on before it has
                post_signal(g_me, sig);
                u64 bit = 1ull << (sig - 1);
                bool blocked = (g_main_ctx->sigmask & bit & ~UNBLOCKABLE) != 0;
                ULONGLONG end = GetTickCount64() + 5000, taken = end; // on a busy machine it may need a while
                while (!blocked && !g_stopped && !must_leave(c)) {
                    ULONGLONG now = GetTickCount64();
                    if (!((u64)g_me->pending & bit)) taken = std::min(taken, now + 200); // dropped for a SIGCONT, or just about to stop
                    if (now >= taken) break;
                    WaitForSingleObject(c->wake_ev, 5);
                }
                park(c);
            }
            if (must_leave(c)) leave_thread(c);
            continue;
        }
        if (h == 0) exit_proc(sig);
        return deliver_signal_frame(c, sig, 0, c->next_rip, 0, sender);
    }
    return 0;
}

// Before execve: ends the other threads. The caller becomes the main thread.
static void end_other_threads(Ctx* c) {
    bool others, late;
    {
        std::lock_guard<std::mutex> lk(g_threads_mu);
        late = g_exec_ctx.load() != nullptr;
        others = !late && g_threads.size() > 1;
        if (others) {
            // The old main thread goes like the others, but whoever read g_main_ctx a moment
            // ago may still use what it points at.
            if (g_main_ctx != c) g_old_main = g_main_ctx;
            g_main_ctx = c;
            g_exec_ctx = c;
        }
    }
    if (late) leave_thread(c); // another thread called execve first
    if (others) {
        auto alone = [] { std::lock_guard<std::mutex> lk(g_threads_mu); return g_threads.size() == 1; };
        SetEvent(g_sig_ev);
        for (ULONGLONG end = GetTickCount64() + 5000; !alone() && GetTickCount64() < end;) WaitForSingleObject(c->wake_ev, 5);
        std::lock_guard<std::mutex> lk(g_threads_mu);
        for (Ctx* t : g_threads) if (t != c && t->thread) TerminateThread(t->thread, 0); // stuck in a host call
        g_threads.assign(1, c);
        unregister_threads((int)g_pid);
        g_exec_ctx = nullptr;
    }
    if (Ctx* old = g_old_main) {
        { std::lock_guard<std::mutex> lk(g_threads_mu); g_old_main = nullptr; } // the watcher is done with it, too
        free_ctx(old);
    }
    c->thread_slot = 0;
    c->tid = g_pid;
    g_main_ctx = c;
    g_me->main_winid = GetCurrentThreadId();
}

// A child that died without saying so (killed from outside, out of memory) gets its status and
// SIGCHLD from here: dash waits for the signal, not in wait4.
static void check_children() {
    std::lock_guard<std::mutex> lk(g_child_mu);
    for (auto& kv : g_children) {
        ProcSlot* p = find_proc(kv.first);
        if (!p || p->state != 1 || WaitForSingleObject(kv.second, 0) != WAIT_OBJECT_0) continue;
        DWORD code = 0;
        GetExitCodeProcess(kv.second, &code);
        fprintf(stderr, "[dbt] process %d was ended from outside or by Windows, code %lx\n", kv.first, code);
        p->status = 9;
        if (InterlockedCompareExchange(&p->state, 2, 1) == 1) post_signal(g_me, 17);
    }
}

// Gets a thread to look at its pending signals: out of a blocking host call, or out of
// translated code at a point where all guest registers are in place. Needs g_threads_mu.
static void poke_thread(Ctx* c) {
    if (!c->thread) return;
    if (c->cancellable) CancelSynchronousIo(c->thread);
    SetEvent(c->wake_ev);
    if (c->poll_ev) SetEvent(c->poll_ev);
    if (void* at = c->futex_addr.load()) {
        c->futex_poked = true;
        WakeByAddressAll(at);
    }
    if (SuspendThread(c->thread) == (DWORD)-1) return;
    // It may hold the heap lock now: nothing here may allocate.
    CONTEXT ctx;
    ctx.ContextFlags = CONTEXT_CONTROL;
    if (GetThreadContext(c->thread, &ctx) && TryAcquireSRWLockShared(&g_xlate_lock)) {
        u64 pc = ctx.Rip;
        if (const BlockHead* b = block_at(pc)) {
            for (int i = 0; i < b->insns; i++) {
                const InsnMap im = b->insn(i);
                if (im.host_off != pc - b->host()) continue;
                c->next_rip = b->guest + im.guest_off;
                c->site = 0;
                c->kind = K_ASYNC;
                ctx.Rip = THUNK;
                SetThreadContext(c->thread, &ctx);
                break;
            }
        }
        ReleaseSRWLockShared(&g_xlate_lock);
    }
    ResumeThread(c->thread);
}

// One per process: acts on incoming signals while the guest's threads are busy or blocked.
static bool make_virtual_file(const std::string& gp, std::string& out);
static const u32 MAPS_MAX = 4 << 20;
static void answer_maps() { // another process reads our /proc/<pid>/maps
    std::string out;
    make_virtual_file("/proc/self/maps", out);
    HANDLE h = g_sh->maps_section;
    if (void* p = MapViewOfFile(h, FILE_MAP_WRITE, 0, 0, 0)) {
        g_sh->maps_len = (u32)std::min<size_t>(out.size(), MAPS_MAX);
        memcpy(p, out.data(), g_sh->maps_len);
        UnmapViewOfFile(p);
    }
    CloseHandle(h);
    InterlockedExchange(&g_sh->maps_pid, 0);
}
static bool ask_maps(ProcSlot* p, std::string& out) {
    for (int i = 0; InterlockedCompareExchange(&g_sh->maps_lock, (LONG)g_pid, 0); i++) { if (i > 200) return false; Sleep(5); }
    bool ok = false;
    HANDLE sec = CreateFileMappingA(INVALID_HANDLE_VALUE, nullptr, PAGE_READWRITE, 0, MAPS_MAX, nullptr), there = nullptr;
    HANDLE proc = OpenProcess(PROCESS_DUP_HANDLE, FALSE, p->winpid), ev = sig_event(p->pid, false);
    if (sec && proc && ev && DuplicateHandle(GetCurrentProcess(), sec, proc, &there, 0, FALSE, DUPLICATE_SAME_ACCESS)) {
        g_sh->maps_section = there;
        InterlockedExchange(&g_sh->maps_pid, p->pid);
        SetEvent(ev);
        for (int i = 0; i < 400 && g_sh->maps_pid; i++) Sleep(5);
        ok = !InterlockedExchange(&g_sh->maps_pid, 0);
        if (ok) if (void* v = MapViewOfFile(sec, FILE_MAP_READ, 0, 0, 0)) { out.assign((char*)v, g_sh->maps_len); UnmapViewOfFile(v); }
    }
    for (HANDLE h : {sec, proc, ev}) if (h) CloseHandle(h);
    InterlockedExchange(&g_sh->maps_lock, 0);
    return ok;
}
#include "linux_timers.inc"
static DWORD WINAPI signal_watcher(LPVOID) {
    for (;;) {
        if (g_sh->maps_pid == (LONG)g_pid) answer_maps();
        i64 wait = next_timer();
        if (i64 at = g_alarm_at.load()) { i64 us = std::max<i64>(0, at - (i64)GetTickCount64()) * 1000; wait = wait < 0 ? us : std::min(wait, us); }
        if (i64 us = tend_code(); us >= 0) wait = wait < 0 ? us : std::min(wait, us);
        HANDLE hs[2] = {g_sig_ev, nullptr};
        wait_us(hs, 1, wait);
        fire_timers();
        if (i64 at = g_alarm_at.load(); at && (i64)GetTickCount64() >= at) {
            i64 every = g_alarm_every.load();
            g_alarm_at.store(every ? at + every : 0);
            InterlockedOr64(&g_me->pending, 1ll << 13); // SIGALRM
        }
        { std::lock_guard<std::mutex> lk(g_signal_fds.mu); g_signal_fds.waiters.wake(); }
        for (int round = 0;; round++) {
            if (g_me->pending & (1ll << 8)) exit_proc(9);
            bool busy = false;
            if (g_stopped) {
                std::lock_guard<std::mutex> lk(g_threads_mu);
                if (g_me->pending & (1ll << 17)) { SetEvent(g_main_ctx->wake_ev); break; }
                for (Ctx* c : g_threads) if (!c->parked || must_leave(c)) { poke_thread(c); busy = true; }
            }
            if (g_stopped) {
                if (!busy || round > 300) break;
                Sleep(round < 20 ? 1 : 10);
                continue;
            }
            int fatal = 0;
            {
                std::lock_guard<std::mutex> lk(g_threads_mu);
                for (Ctx* c : g_threads) {
                    if (!interrupted(c)) continue;
                    for (u64 q = deliverable(c); q; q &= q - 1) {
                        int sig = (int)_tzcnt_u64(q) + 1;
                        if (g_sigactions[sig].handler == 0 && !sig_default_ignored(sig) && !sig_default_stops(sig)) fatal = sig;
                    }
                    if (fatal) break;
                    poke_thread(c);
                    busy = true;
                }
            }
            if (fatal) exit_proc(fatal);
            if (!busy) break;
            // Mostly a busy thread was not at the start of a guest instruction: soon it will be.
            if (round < 10) for (int i = 0; i < 1000; i++) _mm_pause();
            else Sleep(round < 30 ? 1 : 10);
        }
    }
}

static void start_process_threads() { // called on the main thread
    g_code_grows = g_code_is_for_children = false; // of the parent
    g_me->winpid = GetCurrentProcessId();
    g_me->main_winid = GetCurrentThreadId();
    g_sig_ev = sig_event((int)g_pid, true); // starts set: look once
    if (!g_sig_ev) die("cannot create the signal event of process %llu", (unsigned long long)g_pid);
    DuplicateHandle(GetCurrentProcess(), GetCurrentThread(), GetCurrentProcess(), &g_main_ctx->thread, 0, FALSE, DUPLICATE_SAME_ACCESS);
    HANDLE t = CreateThread(nullptr, 64 << 10, signal_watcher, nullptr, 0, nullptr);
    if (!t) return;
    SetThreadPriority(t, THREAD_PRIORITY_HIGHEST); // it sleeps mostly, and signals should arrive on a busy machine too
    CloseHandle(t);
}

static void signal_group(int pgid, int sig) {
    for (auto& p : g_sh->procs) if (p.state == 1 && p.pgid == pgid) post_signal(&p, sig);
}

static BOOL WINAPI on_console_ctrl(DWORD type) {
    if (type != CTRL_C_EVENT && type != CTRL_BREAK_EVENT) return FALSE;
    if (GetCurrentProcessId() != g_root_winpid) return TRUE; // attached children get it too
    FlushConsoleInputBuffer(g_con_in); // as Linux does without NOFLSH
    { TtyBuf b; b.clear(); }
    signal_group(g_sh->fg_pgid, type == CTRL_C_EVENT ? 2 : 3);
    return TRUE;
}

static void start_net_server();
static DWORD WINAPI memory_guard(LPVOID);
static DWORD WINAPI load_sampler(LPVOID);

// ---- Terminal ----
static bool open_console() {
    SECURITY_ATTRIBUTES sa{sizeof sa, nullptr, FALSE};
    g_con_in = CreateFileA("CONIN$", GENERIC_READ | GENERIC_WRITE, FILE_SHARE_READ | FILE_SHARE_WRITE, &sa, OPEN_EXISTING, 0, nullptr);
    g_con_out = CreateFileA("CONOUT$", GENERIC_READ | GENERIC_WRITE, FILE_SHARE_READ | FILE_SHARE_WRITE, &sa, OPEN_EXISTING, 0, nullptr);
    return g_con_in != INVALID_HANDLE_VALUE && g_con_out != INVALID_HANDLE_VALUE;
}

// The console serves only processes connected to it, and cloning does not connect: a child
// attaches (about 2 ms) when it first touches the terminal.
static void use_console() {
    static std::mutex mu;
    std::lock_guard<std::mutex> lk(mu);
    if (!g_con_stale) return;
    g_con_stale = false;
    FreeConsole();
    if (!AttachConsole(g_root_winpid) || !open_console())
        if (g_trace) fprintf(stderr, "[dbt] cannot attach to the console (%lu)\n", GetLastError());
}

static u32& tio(int i) { return ((u32*)g_sh->termios)[i]; } // 0 iflag, 1 oflag, 2 cflag, 3 lflag

static void apply_termios() {
    use_console();
    if (g_con_in == INVALID_HANDLE_VALUE) return;
    DWORD m = ENABLE_EXTENDED_FLAGS;
    if (tio(3) & 1) m |= ENABLE_PROCESSED_INPUT;                 // ISIG
    if (tio(3) & 2) {                                            // ICANON
        m |= ENABLE_LINE_INPUT | ENABLE_PROCESSED_INPUT;
        if (tio(3) & 8) m |= ENABLE_ECHO_INPUT;                  // ECHO
    } else {
        m |= ENABLE_VIRTUAL_TERMINAL_INPUT;
    }
    SetConsoleMode(g_con_in, m);
}

// Windows makes no event of Ctrl+Z. While a program runs that does not read the terminal, this
// looks for the key; read_tty() handles the other case.
static DWORD WINAPI suspend_key_watcher(LPVOID) {
    for (;;) {
        Sleep(50);
        u8 key = g_sh->termios[17 + 10]; // VSUSP
        if (!(tio(3) & 1) || !key) continue; // ISIG
        INPUT_RECORD rec[64];
        DWORD n = 0;
        if (!PeekConsoleInputW(g_con_in, rec, 64, &n)) continue;
        for (DWORD i = 0; i < n; i++) {
            if (rec[i].EventType != KEY_EVENT || !rec[i].Event.KeyEvent.bKeyDown || rec[i].Event.KeyEvent.uChar.UnicodeChar != key) continue;
            ReadConsoleInputW(g_con_in, rec, i + 1, &n);
            signal_group(g_sh->fg_pgid, 20);
            break;
        }
    }
}
static void open_links();
static void set_up_shm(bool first);
static bool is_android();
static void start_binder_server();
static void load_vulkan();
static void start_pager();
static void find_heap_lock();
static void start_display(HANDLE section);

static void init_session() {
    open_links();
    ConvertStringSecurityDescriptorToSecurityDescriptorA("D:(A;;FA;;;OW)", SDDL_REVISION_1, &g_owner_sd, nullptr);
    HANDLE sec = CreateFileMappingA(INVALID_HANDLE_VALUE, nullptr, PAGE_READWRITE, 0, sizeof(Shared), nullptr);
    g_sh = sec ? (Shared*)MapViewOfFile(sec, FILE_MAP_ALL_ACCESS, 0, 0, 0) : nullptr;
    if (!g_sh) die("cannot map the process table (%lu)", GetLastError());
    g_root_winpid = GetCurrentProcessId();
    g_sh->next_id = (LONG)g_pid;
    g_sh->fg_pgid = (LONG)g_pid;
    g_me = new_proc((int)g_pid, 1, (int)g_pid, (int)g_pid);
    // Everything ends with the first process. Not inherited, so only it holds the job open.
    if (HANDLE job = CreateJobObjectA(nullptr, nullptr)) {
        JOBOBJECT_EXTENDED_LIMIT_INFORMATION li{};
        li.BasicLimitInformation.LimitFlags = JOB_OBJECT_LIMIT_KILL_ON_JOB_CLOSE;
        SetInformationJobObject(job, JobObjectExtendedLimitInformation, &li, sizeof li);
        AssignProcessToJobObject(job, GetCurrentProcess());
    }
    find_heap_lock();
    start_net_server();
    if (HANDLE t = CreateThread(nullptr, 64 << 10, memory_guard, nullptr, STACK_SIZE_PARAM_IS_A_RESERVATION, nullptr)) CloseHandle(t);
    if (is_android()) {
        start_binder_server();
        start_pager();
        load_vulkan();
        // As large as the monitor; Android uses as much of it as its window has, see MainSize.
        DEVMODEW mode{};
        mode.dmSize = sizeof mode;
        bool known = EnumDisplaySettingsW(nullptr, ENUM_CURRENT_SETTINGS, &mode) && mode.dmPelsWidth >= 800 && mode.dmPelsHeight >= 600;
        if (const char* e = getenv("X86DBT_SCREEN")) if (unsigned w, h; sscanf(e, "%ux%u", &w, &h) == 2) { mode.dmPelsWidth = w; mode.dmPelsHeight = h; known = true; } // for tests
        g_sh->screen.width = known ? std::min<u32>(mode.dmPelsWidth, 2560) & ~1 : 1920;
        g_sh->screen.height = known ? std::min<u32>(mode.dmPelsHeight, 1600) & ~1 : 1080;
        start_display(sec);
    }
    if (HANDLE t = CreateThread(nullptr, 64 << 10, load_sampler, nullptr, 0, nullptr)) CloseHandle(t);
    tio(0) = 0x0500; tio(1) = 0x0005; tio(2) = 0x00BF; tio(3) = 0x8A3B;
    static const u8 cc[19] = {3, 28, 127, 21, 4, 0, 1, 0, 17, 19, 26, 0, 18, 15, 23, 22, 0, 0, 0};
    memcpy(g_sh->termios + 17, cc, sizeof cc);
    bool tty = false;
    for (int fd = 0; fd < 3; fd++) tty |= g_fds[fd].is_tty;
    if (!tty || !open_console()) return;
    if (GetConsoleMode(g_con_in, &g_con_in_mode)) {
        g_con_cp = GetConsoleCP();
        SetConsoleCP(CP_UTF8);
        SetConsoleCtrlHandler(nullptr, FALSE); // the starter may have had Ctrl+C ignored
        SetConsoleCtrlHandler(on_console_ctrl, TRUE);
        apply_termios();
        if (HANDLE t = CreateThread(nullptr, 64 << 10, suspend_key_watcher, nullptr, 0, nullptr)) CloseHandle(t);
    }
    if (GetConsoleMode(g_con_out, &g_con_out_mode)) {
        g_con_ocp = GetConsoleOutputCP();
        SetConsoleOutputCP(CP_UTF8);
        SetConsoleMode(g_con_out, g_con_out_mode | ENABLE_PROCESSED_OUTPUT | ENABLE_VIRTUAL_TERMINAL_PROCESSING);
    }
}

// ---- Files ----
static long long win_errno(DWORD e = GetLastError()) {
    switch (e) {
    case ERROR_FILE_NOT_FOUND: case ERROR_PATH_NOT_FOUND: case ERROR_INVALID_NAME: case ERROR_BAD_PATHNAME: return -2;
    case ERROR_INVALID_HANDLE: return -9;
    case ERROR_NOT_ENOUGH_MEMORY: case ERROR_COMMITMENT_LIMIT: return -12;
    case ERROR_ACCESS_DENIED: case ERROR_SHARING_VIOLATION: case ERROR_LOCK_VIOLATION: return -13;
    case ERROR_NOACCESS: case ERROR_INVALID_USER_BUFFER: return -14;
    case ERROR_FILE_EXISTS: case ERROR_ALREADY_EXISTS: return -17;
    case ERROR_DIRECTORY: return -20;
    case ERROR_DISK_FULL: return -28;
    case ERROR_BROKEN_PIPE: case ERROR_NO_DATA: return -32;
    case ERROR_FILENAME_EXCED_RANGE: return -36;
    case ERROR_DIR_NOT_EMPTY: return -39;
    case ERROR_OPERATION_ABORTED: return -4;
    default: return -5;
    }
}

static void sync_symlinks_locked() {
    if (!g_link_log) return;
    u64 size = (u64)g_link_log->size, base = g_link_log->base; // not more: another process may be appending right now
    if (size <= g_links_read) return;
    // Not from the file if possible: opening it right after a change makes virus scanners read it all.
    if (g_links_read < base || size - base > sizeof g_link_log->tail) { load_symlinks_tsv(g_rootfs, size); return; }
    apply_symlink_lines(std::string(g_link_log->tail + (g_links_read - base), (size_t)(size - g_links_read)));
    g_links_read = size;
}

static void sync_symlinks() {
    if (g_link_log && (u64)g_link_log->size == *(volatile u64*)&g_links_read) return;
    std::lock_guard<std::mutex> lk(g_links_sync);
    sync_symlinks_locked();
}

// Changes to the symlinks: one process at a time, starting from what the others did, written
// by appending to the file. Rewriting it each time made packages with many links slow.
struct LinkEdit {
    std::string log;
    LinkEdit() { g_links_sync.lock(); WaitForSingleObject(g_links_mu, INFINITE); sync_symlinks_locked(); }
    void set(const std::string& path, const std::string& target) { g_symlinks.set(path, target); log += path + "\t" + target + "\n"; }
    void del(const std::string& path) { g_symlinks.erase(path); log += path + "\t\n"; }
    ~LinkEdit() {
        if (!log.empty()) {
            HANDLE h = CreateFileA((g_rootfs + "\\.wkernel-symlinks.tsv").c_str(), FILE_APPEND_DATA | SYNCHRONIZE,
                                   FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, nullptr, OPEN_ALWAYS, 0, nullptr);
            DWORD n = 0;
            if (h == INVALID_HANDLE_VALUE || !WriteFile(h, log.data(), (DWORD)log.size(), &n, nullptr) || n != log.size())
                fprintf(stderr, "[dbt] cannot save symlinks (%lu)\n", GetLastError());
            if (h != INVALID_HANDLE_VALUE) CloseHandle(h);
            if (g_link_log) {
                u64 at = g_links_read - g_link_log->base;
                if (at + n <= sizeof g_link_log->tail) memcpy(g_link_log->tail + at, log.data(), n);
                InterlockedExchange64(&g_link_log->size, (LONG64)(g_links_read + n));
            }
            g_links_read += n;
        }
        ReleaseMutex(g_links_mu);
        g_links_sync.unlock();
    }
};

// Joins the other sessions that use this rootfs. The first one also cleans the file up.
static void open_links() {
    if (g_rootfs.empty()) return;
    std::string low = g_rootfs;
    for (char& ch : low) ch = (char)tolower((u8)ch);
    std::string name = "Local\\x86dbt-links-" + std::to_string(fnv1a(low));
    SECURITY_ATTRIBUTES sa{sizeof sa, nullptr, TRUE};
    g_links_mu = CreateMutexA(&sa, FALSE, (name + "-mu").c_str());
    WaitForSingleObject(g_links_mu, INFINITE);
    HANDLE sec = CreateFileMappingA(INVALID_HANDLE_VALUE, &sa, PAGE_READWRITE, 0, sizeof(LinkLog), name.c_str());
    bool first = GetLastError() != ERROR_ALREADY_EXISTS;
    if (sec) g_link_log = (LinkLog*)MapViewOfFile(sec, FILE_MAP_ALL_ACCESS, 0, 0, 0);
    g_symlinks.map.clear();
    g_links_read = 0;
    size_t lines = load_symlinks_tsv(g_rootfs);
    std::string file = g_rootfs + "\\.wkernel-symlinks.tsv", tmp = g_rootfs + "\\.wkernel-symlinks.tmp";
    if (first && lines) {
        std::ifstream f(file, std::ios::binary);
        f.seekg(-1, std::ios::end);
        if (f.get() != '\n' || lines > g_symlinks.map.size()) {
            f.close();
            std::string all;
            for (auto& kv : g_symlinks.below("")) all += kv.first + "\t" + kv.second + "\n";
            std::ofstream o(tmp, std::ios::binary);
            o << all;
            o.close();
            if (o && MoveFileExA(tmp.c_str(), file.c_str(), MOVEFILE_REPLACE_EXISTING)) g_links_read = all.size();
        }
    }
    if (g_link_log && first) { g_link_log->base = g_links_read; g_link_log->size = (LONG64)g_links_read; }
    set_up_shm(first);
    ReleaseMutex(g_links_mu);
}

// ---- Modes ----
static bool set_lx(HANDLE h, std::initializer_list<std::pair<const char*, u32>> values) {
    typedef LONG(NTAPI* Fn)(HANDLE, void*, void*, ULONG);
    static auto set_ea = (Fn)GetProcAddress(GetModuleHandleA("ntdll.dll"), "NtSetEaFile");
    struct Ea { ULONG next; u8 flags, name_len; u16 value_len; char name[7]; u8 value[4]; u8 pad; } ea[3] = {};
    static_assert(offsetof(Ea, value) == 15 && sizeof(Ea) == 20, "the value follows the name");
    ULONG n = 0;
    for (auto& v : values) {
        if (n) ea[n - 1].next = sizeof(Ea);
        ea[n].name_len = 6;
        ea[n].value_len = 4;
        memcpy(ea[n].name, v.first, 7);
        memcpy(ea[n++].value, &v.second, 4);
    }
    void* iosb[2];
    LONG st = set_ea(h, iosb, ea, n * sizeof(Ea));
    if (st < 0 && g_trace) fprintf(stderr, "[dbt] cannot set a mode or owner: %08lx\n", (unsigned long)st);
    return st >= 0;
}
static void set_mode(HANDLE h, u32 mode) { set_lx(h, {{"$LXMOD", mode}}); }
static void set_mode_new(HANDLE h, u32 mode) { // of a new file: it belongs to who makes it
    if (g_cred.uid[1] || g_cred.gid[1]) set_lx(h, {{"$LXMOD", mode}, {"$LXUID", g_cred.uid[1]}, {"$LXGID", g_cred.gid[1]}});
    else set_mode(h, mode);
}

// NTFS takes "Foo" and "foo" for the same name unless a directory says otherwise, and packages
// like linux-libc-dev have both.
static LONG set_case_sensitive(HANDLE h) {
    typedef LONG(NTAPI* Fn)(HANDLE, void*, void*, ULONG, int);
    static auto set_info = (Fn)GetProcAddress(GetModuleHandleA("ntdll.dll"), "NtSetInformationFile");
    ULONG on = 1;
    void* iosb[2];
    return set_info(h, iosb, &on, sizeof on, 71 /* FileCaseSensitiveInformation */);
}

static void set_up_new_dir(const std::string& hp, u32 mode) {
    HANDLE h = CreateFileA(hp.c_str(), FILE_WRITE_ATTRIBUTES | FILE_WRITE_EA | READ_CONTROL | WRITE_DAC | SYNCHRONIZE,
                           7, nullptr, OPEN_EXISTING, FILE_FLAG_BACKUP_SEMANTICS, nullptr);
    if (h == INVALID_HANDLE_VALUE) {
        if (g_trace) fprintf(stderr, "[dbt] cannot set up %s (%lu)\n", hp.c_str(), GetLastError());
        return;
    }
    LONG st = set_case_sensitive(h);
    alignas(8) u8 sd[4096];
    DWORD n = 0;
    if ((ULONG)st == 0xC0000022 && g_owner_sd && GetKernelObjectSecurity(h, DACL_SECURITY_INFORMATION, sd, sizeof sd, &n)) {
        // It takes the right to delete children, which inherited "Modify" permissions leave
        // out. We own the new directory: have the right for a moment, then put things back.
        if (SetKernelObjectSecurity(h, DACL_SECURITY_INFORMATION, g_owner_sd)) {
            st = set_case_sensitive(h);
            SetSecurityDescriptorControl(sd, SE_DACL_AUTO_INHERIT_REQ, SE_DACL_AUTO_INHERIT_REQ);
            SetKernelObjectSecurity(h, DACL_SECURITY_INFORMATION, sd);
        }
    }
    if (st < 0 && g_trace) fprintf(stderr, "[dbt] no case-sensitive directories: %08lx\n", (unsigned long)st);
    set_mode_new(h, 0040000 | mode);
    CloseHandle(h);
}

static bool gl_wanted();
#include "linux_android.inc"

// /dev/shm of a normal Linux: a directory for all, empty after each start.
static void join_storage();
static void set_up_shm(bool first) {
    if (GetFileAttributesA(guest_to_host("/usr/bin").c_str()) == INVALID_FILE_ATTRIBUTES) { // Android has none
        if (first) { write_properties(); join_storage(); }
        return;
    }
    if (std::map<std::string, std::string> none; first) windows_network(none);
    std::string dir = guest_to_host("/dev/shm");
    CreateDirectoryA(guest_to_host("/dev").c_str(), nullptr);
    if (CreateDirectoryA(dir.c_str(), nullptr)) set_up_new_dir(dir, 01777);
    else if (first) {
        WIN32_FIND_DATAA fd;
        HANDLE f = FindFirstFileA((dir + "\\*").c_str(), &fd);
        if (f == INVALID_HANDLE_VALUE) return;
        do {
            if (!(fd.dwFileAttributes & (FILE_ATTRIBUTE_DIRECTORY | FILE_ATTRIBUTE_REPARSE_POINT))) DeleteFileA((dir + "\\" + fd.cFileName).c_str());
        } while (FindNextFileA(f, &fd));
        FindClose(f);
    }
}

// Absolute guest path of (dirfd, path), symlinks resolved except, if asked, the last one.
static long long at_path(int dirfd, const char* path, bool follow, std::string* out) {
    std::string p(path ? path : "");
    if (p.empty()) return -2;
    if (p[0] != '/' && dirfd != -100) {
        std::lock_guard<std::mutex> lk(g_fd_mu);
        auto it = g_fds.find(dirfd);
        if (it == g_fds.end()) return -9;
        p = it->second.guest_path + "/" + p;
    }
    sync_symlinks();
    *out = resolve_guest_path(p, follow);
    return 0;
}

// A handle for changing attributes of (fd) or (dirfd, path); *link: it is a symlink, which has none.
static long long open_meta(int fd, const char* path, bool follow, DWORD access, HANDLE* out, bool* link) {
    std::string gp;
    *link = false;
    if (path && *path) {
        if (long long e = at_path(fd, path, follow, &gp)) return e;
    } else {
        std::lock_guard<std::mutex> lk(g_fd_mu);
        auto it = g_fds.find(fd);
        if (it == g_fds.end()) return -9;
        if (it->second.h != INVALID_HANDLE_VALUE) {
            // Anew: the descriptor may be open for reading only.
            *out = ReOpenFile(it->second.h, access, 7, FILE_FLAG_BACKUP_SEMANTICS);
            return *out == INVALID_HANDLE_VALUE ? win_errno() : 0;
        }
        gp = it->second.guest_path;
    }
    if (g_symlinks.has(gp)) { *link = true; return 0; }
    *out = CreateFileA(guest_to_host(gp).c_str(), access, 7, nullptr, OPEN_EXISTING, FILE_FLAG_BACKUP_SEMANTICS, nullptr);
    return *out == INVALID_HANDLE_VALUE ? win_errno() : 0;
}

static long long file_stat(int dirfd, const char* path, u64 at_flags, LinuxStat64* st);

static long long do_chmod(int fd, const char* path, bool follow, u32 mode) {
    HANDLE h;
    bool link;
    if (long long e = open_meta(fd, path, follow, FILE_READ_ATTRIBUTES | FILE_WRITE_EA, &h, &link)) {
        LinuxStat64 st; // /dev/null, a pipe and so on
        return path && *path ? (file_stat(fd, path, follow ? 0 : 0x100, &st) ? e : 0) : e == -9 ? e : 0;
    }
    if (link) return -95;
    BY_HANDLE_FILE_INFORMATION bi;
    bool dir = GetFileInformationByHandle(h, &bi) && (bi.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY);
    set_mode(h, (dir ? 0040000 : bi.dwFileAttributes & FILE_ATTRIBUTE_SYSTEM ? 0010000 : 0100000) | (mode & 07777));
    CloseHandle(h);
    return 0;
}

// Extended attributes "user.*" are extended attributes for NTFS, too. Those have names without case and no empty
// values, so the value begins with the name as it was. Android's installd notes in one where an app has its data.
static std::vector<u8> ea_entry(const std::string& name, const std::string* value) {
    std::string key = "LX." + name, v = value ? std::string(1, (char)name.size()) + name + *value : "";
    std::vector<u8> b(8 + key.size() + 1 + v.size() + 3);
    b[5] = (u8)key.size();
    *(u16*)&b[6] = (u16)v.size();
    memcpy(&b[8], key.c_str(), key.size() + 1);
    memcpy(&b[8 + key.size() + 1], v.data(), v.size());
    return b;
}
static bool ea_all(HANDLE h, std::map<std::string, std::string>* out) {
    typedef LONG(NTAPI* Fn)(HANDLE, void*, void*, ULONG, BOOLEAN, void*, ULONG, ULONG*, BOOLEAN);
    static auto query = (Fn)GetProcAddress(GetModuleHandleA("ntdll.dll"), "NtQueryEaFile");
    alignas(4) thread_local static u8 b[66000];
    void* iosb[2] = {};
    if (query(h, iosb, b, sizeof b, FALSE, nullptr, 0, nullptr, TRUE) < 0 || !(ULONG_PTR)iosb[1]) return false;
    for (u32 at = 0;;) {
        u32 next = *(u32*)&b[at], n = b[at + 5], vn = *(u16*)&b[at + 6];
        const u8* v = &b[at + 8 + n + 1];
        if (n > 3 && !_strnicmp((char*)&b[at + 8], "LX.", 3) && vn > 1 && v[0] < vn) (*out)[std::string((char*)v + 1, v[0])] = std::string((char*)v + 1 + v[0], vn - 1 - v[0]);
        if (!next) return true;
        at += next;
    }
}
static long long do_xattr(u64 nr, u64 a0, u64 a1, u64 a2, u64 a3, u64 a4) { // 188 to 199: set, get, list, remove; each for a path, a path without following a link, a descriptor
    int op = (int)(nr - 188) / 3, how = (int)(nr - 188) % 3;
    std::string name = op == 2 ? "" : (const char*)a1;
    if (op != 2 && (name.size() <= 5 || name.size() > 240 || name.compare(0, 5, "user."))) return op == 1 ? -61 : -95;
    HANDLE h;
    bool link;
    if (long long e = open_meta(how == 2 ? (int)a0 : -100, how == 2 ? nullptr : (const char*)a0, how == 0, FILE_READ_EA | (op == 0 || op == 3 ? FILE_WRITE_EA : 0), &h, &link)) return e;
    if (link) return op == 2 ? 0 : op == 1 ? -61 : -1;
    std::map<std::string, std::string> all;
    ea_all(h, &all);
    auto it = all.find(name);
    long long ret = 0;
    auto give = [&](const std::string& s, u64 to, u64 size) -> long long {
        if (size && size < s.size()) return -34;
        if (size) memcpy((void*)to, s.data(), s.size());
        return (long long)s.size();
    };
    if (op == 1) ret = it == all.end() ? -61 : give(it->second, a2, a3);
    else if (op == 2) {
        std::string s;
        for (auto& kv : all) s += kv.first + '\0';
        ret = give(s, a1, a2);
    } else if (op == 3 && it == all.end()) ret = -61;
    else if (op == 0 && a4 == 1 && it != all.end()) ret = -17;
    else if (op == 0 && a4 == 2 && it == all.end()) ret = -61;
    else if (op == 0 && a3 > 32000) ret = -7;
    else {
        typedef LONG(NTAPI* Fn)(HANDLE, void*, void*, ULONG);
        static auto set_ea = (Fn)GetProcAddress(GetModuleHandleA("ntdll.dll"), "NtSetEaFile");
        std::string v = op == 0 ? std::string((const char*)a2, a3) : "";
        std::vector<u8> b = ea_entry(name, op == 0 ? &v : nullptr);
        void* iosb[2];
        if (set_ea(h, iosb, b.data(), (ULONG)b.size()) < 0) ret = -28;
    }
    CloseHandle(h);
    return ret;
}

static long long do_chown(int fd, const char* path, bool follow, u32 uid, u32 gid) {
    LinuxStat64 st;
    if (long long e = file_stat(fd, path && *path ? path : "", (follow ? 0 : 0x100) | 0x1000, &st)) return e;
    if (uid == ~0u) uid = st.st_uid;
    if (gid == ~0u) gid = st.st_gid;
    if (uid == st.st_uid && gid == st.st_gid) return 0;
    if (!has_cap(CAP_CHOWN_) && (uid != st.st_uid || (st.st_uid != g_cred.uid[1]))) return -1;
    HANDLE h;
    bool link;
    if (open_meta(fd, path, follow, FILE_READ_ATTRIBUTES | FILE_WRITE_EA, &h, &link) || link) return 0; // a device, a socket, a symlink: no owner is kept
    set_lx(h, {{"$LXUID", uid}, {"$LXGID", gid}});
    CloseHandle(h);
    return 0;
}

static bool path_exists(const std::string& gp) {
    return g_symlinks.has(gp) || GetFileAttributesA(guest_to_host(gp).c_str()) != INVALID_FILE_ATTRIBUTES;
}

// Mounts are only said to be made. After one of a tmpfs a program makes everything anew that it wants to
// have there (the zygote does, to hide the data of other apps), and does not expect the old things.
static std::set<std::string> g_tmpfs;
static bool under_tmpfs(const std::string& gp) {
    for (const std::string& m : g_tmpfs) if (gp.rfind(m, 0) == 0) return true;
    return false;
}

static bool has_links_below(const std::string& gp) {
    return !g_symlinks.below(gp + "/").empty();
}

static DWORD host_rename(const std::string& hf, const std::string& ht) { // 0: done, else the error
    if (MoveFileExA(hf.c_str(), ht.c_str(), MOVEFILE_REPLACE_EXISTING)) return 0;
    // The target may be open somewhere, which only a POSIX rename gets past.
    DWORD err = GetLastError();
    HANDLE h = CreateFileA(hf.c_str(), DELETE | SYNCHRONIZE, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE,
                           nullptr, OPEN_EXISTING, FILE_FLAG_BACKUP_SEMANTICS, nullptr);
    if (h == INVALID_HANDLE_VALUE) return err;
    std::vector<wchar_t> w(ht.size() + 1);
    int n = MultiByteToWideChar(CP_UTF8, 0, ht.c_str(), -1, w.data(), (int)w.size());
    std::vector<u8> buf(sizeof(FILE_RENAME_INFO) + n * 2);
    auto* ri = (FILE_RENAME_INFO*)buf.data();
    ri->Flags = 0x1 | 0x2; // REPLACE_IF_EXISTS | POSIX_SEMANTICS
    ri->FileNameLength = (DWORD)((n - 1) * 2);
    memcpy(ri->FileName, w.data(), (size_t)n * 2);
    BOOL ok = SetFileInformationByHandle(h, (FILE_INFO_BY_HANDLE_CLASS)22 /* FileRenameInfoEx */, ri, (DWORD)buf.size());
    err = ok ? 0 : GetLastError();
    CloseHandle(h);
    return err;
}
// Windows does not rename a directory while something in it is open; the files themselves it does.
// (Android renames the directory of a new app while it has the package open.)
static DWORD move_dir(const std::string& hf, const std::string& ht, u32 mode) {
    if (CreateDirectoryA(ht.c_str(), nullptr)) {
        set_up_new_dir(ht, mode);
        LinuxStat64 st{};
        HANDLE h = stat_by_name(hf, &st) == 1 ? CreateFileA(ht.c_str(), FILE_WRITE_EA, 7, nullptr, OPEN_EXISTING, FILE_FLAG_BACKUP_SEMANTICS, nullptr) : INVALID_HANDLE_VALUE;
        if (h != INVALID_HANDLE_VALUE) { set_lx(h, {{"$LXUID", st.st_uid}, {"$LXGID", st.st_gid}}); CloseHandle(h); }
    } else if (GetLastError() != ERROR_ALREADY_EXISTS) return GetLastError();
    std::vector<std::pair<std::string, bool>> in;
    WIN32_FIND_DATAA d;
    HANDLE f = FindFirstFileA((hf + "\\*").c_str(), &d);
    if (f == INVALID_HANDLE_VALUE) return GetLastError();
    do if (strcmp(d.cFileName, ".") && strcmp(d.cFileName, "..")) in.push_back({d.cFileName, (d.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) != 0}); while (FindNextFileA(f, &d));
    FindClose(f);
    for (auto& [name, dir] : in) {
        std::string a = hf + "\\" + name, b = ht + "\\" + name;
        DWORD e = host_rename(a, b);
        if (e && dir) e = move_dir(a, b, 0755);
        if (e) return e;
    }
    if (!RemoveDirectoryA(hf.c_str())) { // the directory itself is open: gone once that ends
        HANDLE h = CreateFileA(hf.c_str(), DELETE | SYNCHRONIZE, 7, nullptr, OPEN_EXISTING, FILE_FLAG_BACKUP_SEMANTICS, nullptr);
        if (h == INVALID_HANDLE_VALUE) return 0;
        ULONG flags = 0x1 | 0x2; // DELETE, POSIX_SEMANTICS
        SetFileInformationByHandle(h, (FILE_INFO_BY_HANDLE_CLASS)21 /* FileDispositionInfoEx */, &flags, sizeof flags);
        CloseHandle(h);
    }
    return 0;
}
static long long rename_path(const std::string& from, const std::string& to) {
    std::string hf = guest_to_host(from), ht = guest_to_host(to);
    DWORD fa = GetFileAttributesA(hf.c_str()), ta = GetFileAttributesA(ht.c_str());
    bool from_link = g_symlinks.has(from), to_link = g_symlinks.has(to);
    if (!from_link && fa == INVALID_FILE_ATTRIBUTES) return -2;
    if (from == to) return 0;
    bool fdir = !from_link && (fa & FILE_ATTRIBUTE_DIRECTORY), tdir = !to_link && ta != INVALID_FILE_ATTRIBUTES && (ta & FILE_ATTRIBUTE_DIRECTORY);
    if (tdir && !fdir) return -21;
    if (fdir && !tdir && (to_link || ta != INVALID_FILE_ATTRIBUTES)) return -20;
    if (fdir && to.compare(0, from.size() + 1, from + "/") == 0) return -22;
    if (tdir && has_links_below(to)) return -39;
    if (from_link) {
        LinkEdit le;
        std::string target;
        if (!g_symlinks.get(from, &target)) return -2;
        DeleteFileA(ht.c_str());
        le.del(from);
        le.set(to, target);
        return 0;
    }
    if (DWORD err = host_rename(hf, ht)) {
        if (!fdir || err != ERROR_ACCESS_DENIED) return win_errno(err);
        LinuxStat64 st;
        if (!fill_stat(from, false, &st)) return win_errno(err);
        if (DWORD e = move_dir(hf, ht, st.st_mode & 07777)) return win_errno(e);
    }
    if (!to_link && !(fdir && has_links_below(from))) return 0;
    LinkEdit le;
    if (g_symlinks.has(to)) le.del(to);
    // Links below a renamed directory move along.
    for (auto& kv : g_symlinks.below(from + "/")) { le.del(kv.first); le.set(to + kv.first.substr(from.size()), kv.second); }
    return 0;
}

struct FdView {
    HANDLE h, hw;
    bool tty, pipe, append, nonblock, null, zero, random, dir, old, outside;
    std::shared_ptr<NetSock> net;
    std::shared_ptr<EventFd> ev;
    std::shared_ptr<BinderFile> binder;
    std::shared_ptr<TimerFd> timer;
    std::shared_ptr<DrmFile> drm;
    std::shared_ptr<struct InputFile> input;
    bool fence;
    u64 id;
    int pidfd;
    std::shared_ptr<struct SoundFile> snd;
    std::shared_ptr<struct LinkFile> link;
    bool fuse;
    std::shared_ptr<struct Inotify> notify;
    std::shared_ptr<std::atomic<u64>> signals;
};

static std::shared_ptr<DrmFile> drm_open(bool card);
static std::shared_ptr<SoundFile> sound_open(const std::string& gp);
static std::shared_ptr<struct LinkFile> link_open();
static u64 fuse_open();
static long long app_present(const i32* a);
static bool fuse_ready(u64 id);
static long long fuse_read(Ctx* c, u64 id, bool nonblock, u64 buf, u64 len);
static void fuse_mount(Ctx* c, const char* at, bool on);
static bool link_ready(const struct LinkFile& f);
static long long link_read(Ctx* c, const struct LinkFile& f, bool nonblock, u64 buf, u64 len);
static long long link_write(const struct LinkFile& f, u64 buf, u64 len);
static long long sound_ioctl(Ctx* c, SoundFile& f, bool nonblock, u32 op, u64 arg);
static const char DMA_HEAP[] = "/dev/dma_heap/system"; // where the codecs get their buffers
static long long dma_heap_ioctl(int fd, u64 arg);
static bool drm_has_event(DrmFile& f);
static std::shared_ptr<InputFile> input_open(const std::string& gp);
static bool input_ready(InputFile& f);
static long long input_read(InputFile& f, u64 buf, u64 len);
static long long input_write(InputFile& f, u64 buf, u64 len);
static long long input_ioctl(InputFile& f, u32 cmd, u64 arg);
static long long drm_read(DrmFile& f, u64 buf, u64 len);
static void start_display(HANDLE section);
static bool net_is_silent(const NetSock& s);
static bool notify_ready(struct Inotify& n);
static u32 notify_bytes(struct Inotify& n);
static long long notify_take(struct Inotify& n, u64 buf, u64 len);
static bool net_has_reply(NetSock& s);
static bool binder_has_work(Ctx* c, BinderFile& f);
static HANDLE binder_event(BinderFile& f);
static int binder_device(const std::string& gp);
static std::shared_ptr<BinderFile> binder_open(int dev);

// What read/write/poll need, without copying the whole FdObj. `old`: sys() handles it.
static bool fd_view(int fd, FdView* v) {
    std::unique_lock<std::mutex> lk(g_fd_mu);
    auto it = g_fds.find(fd);
    if (it == g_fds.end()) return false;
    const FdObj& o = it->second;
    if (o.is_tty) {
        bool nonblock = o.nonblock;
        lk.unlock();
        use_console();
        *v = {g_con_in, g_con_out, true};
        v->nonblock = nonblock;
        return true;
    }
    *v = {o.h, o.hw, o.is_tty, o.is_pipe, o.append, o.nonblock, o.is_devnull, o.is_zero, o.is_random, o.is_dir,
          o.is_vfile || o.is_memfd || o.is_logd, o.outside, o.net, o.ev, o.binder, o.timer, o.drm, o.input, o.fence, o.id, o.pidfd, o.snd, o.link, o.is_fuse, o.notify, o.signals};
    return true;
}

// Host calls fail on pages that are only committed when the guest touches them.
static void touch_pages(u64 addr, u64 len) {
    std::lock_guard<std::mutex> lk(g_vm_mu);
    for (const auto& r : g_lazy_regions) {
        u64 s = std::max(r.start, addr & ~0xFFFull), e = std::min(r.end, (addr + len + 0xFFF) & ~0xFFFull);
        for_regions(s, e, [&](u64 from, u64 to, const MEMORY_BASIC_INFORMATION& mi) {
            DWORD old;
            if (mi.State == MEM_RESERVE) VirtualAlloc((void*)from, to - from, MEM_COMMIT, win_prot(r.prot));
            else if ((r.prot & 2) && mi.State == MEM_COMMIT && mi.Type == MEM_MAPPED && (mi.Protect == PAGE_READONLY || mi.Protect == PAGE_EXECUTE_READ)) VirtualProtect((void*)from, to - from, (r.prot & 4) ? PAGE_EXECUTE_WRITECOPY : PAGE_WRITECOPY, &old);
        });
    }
}

// Whether a key that produces input is waiting; drops everything else at the front.
static bool tty_has_key() {
    INPUT_RECORD rec[32];
    DWORD n = 0;
    while (PeekConsoleInputW(g_con_in, rec, 32, &n) && n) {
        for (DWORD i = 0; i < n; i++) {
            if (rec[i].EventType != KEY_EVENT || !rec[i].Event.KeyEvent.bKeyDown) continue;
            WORD vk = rec[i].Event.KeyEvent.wVirtualKeyCode;
            bool modifier = (vk >= VK_SHIFT && vk <= VK_MENU) || vk == VK_CAPITAL || vk == VK_LWIN || vk == VK_RWIN ||
                            vk == VK_NUMLOCK || vk == VK_SCROLL;
            if (rec[i].Event.KeyEvent.uChar.UnicodeChar || !modifier) return true;
        }
        ReadConsoleInputW(g_con_in, rec, n, &n);
    }
    return false;
}

// Whether a line-mode read would come back at once: Enter or Ctrl+D is among the waiting keys.
static bool tty_has_line() {
    std::vector<INPUT_RECORD> rec(4096);
    DWORD n = 0;
    if (!PeekConsoleInputW(g_con_in, rec.data(), (DWORD)rec.size(), &n)) return false;
    for (DWORD i = 0; i < n; i++)
        if (rec[i].EventType == KEY_EVENT && rec[i].Event.KeyEvent.bKeyDown &&
            (rec[i].Event.KeyEvent.uChar.UnicodeChar == L'\r' || rec[i].Event.KeyEvent.uChar.UnicodeChar == 4)) return true;
    return false;
}

static long long read_tty(Ctx* c, u64 buf, u64 len, bool nonblock) {
    for (;;) {
        if (interrupted(c)) return -4;
        bool canon = (tio(3) & 2) != 0;
        if (g_me->pgid != g_sh->fg_pgid && g_me->sid == g_sh->procs[0].sid) {
            // Only the foreground group may read; the others stop until they are in front.
            if (g_sigactions[21].handler == 1 || (c->sigmask & (1ull << 20))) return -5;
            signal_group(g_me->pgid, 21);
            continue;
        }
        {
            TtyBuf b;
            if (g_sh->tty_len) return (long long)b.take((void*)buf, len, canon);
        }
        // apt empties the keyboard buffer this way before it starts dpkg.
        if (nonblock && !(canon ? tty_has_line() : tty_has_key())) return -11;
        // A console read cannot be cancelled, so only start one when there is something.
        if (!tty_has_key()) {
            HANDLE hs[] = {c->wake_ev, g_con_in};
            WaitForMultipleObjects(2, hs, FALSE, 1000);
            continue;
        }
        SetLastError(0);
        if (canon) {
            // Line mode. The console returns early on Ctrl+D, which ends the input when the
            // line is empty and otherwise passes on what was typed so far.
            wchar_t w[4096];
            CONSOLE_READCONSOLE_CONTROL ctl{sizeof ctl, 0, (1u << 4) | (1u << 26), 0};
            DWORD n = 0;
            BOOL ok = ReadConsoleW(g_con_in, w, 4096, &n, &ctl);
            if (!ok || GetLastError() == ERROR_OPERATION_ABORTED || !n) {
                // Ctrl+C or a signal: it arrives in a moment.
                WaitForSingleObject(c->wake_ev, 20);
                continue;
            }
            DWORD k = 0;
            bool eof = false;
            if ((tio(3) & 1) && wmemchr(w, 26, n)) { // Ctrl+Z
                signal_group(g_sh->fg_pgid, 20);
                continue;
            }
            for (DWORD i = 0; i < n && !eof; i++) {
                if (w[i] == 4) eof = true;
                else if (w[i] != L'\r') w[k++] = w[i];
            }
            if (eof && !k) return 0;
            char u[4096 * 3];
            int m = WideCharToMultiByte(CP_UTF8, 0, w, (int)k, u, sizeof u, nullptr, nullptr);
            TtyBuf b;
            b.add(u, m);
        } else {
            char u[256];
            DWORD n = 0;
            if (!ReadFile(g_con_in, u, sizeof u, &n, nullptr) || !n) {
                WaitForSingleObject(c->wake_ev, 20);
                continue;
            }
            TtyBuf b;
            b.add(u, n);
        }
    }
}

// ReadFile or WriteFile on a pipe, until it is done or a signal comes (ERROR_OPERATION_ABORTED).
// Guest pipes are asynchronous: on a synchronous one a waiting read holds up everything else that
// is done with the pipe, in all processes that have it, even a look at how much is in it.
// Those from outside may be synchronous; there poke_thread() cancels the call.
static bool pipe_io(Ctx* c, HANDLE h, bool write, void* buf, DWORD len, DWORD* n) {
    if (!c->io_ev) c->io_ev = CreateEventA(nullptr, TRUE, FALSE, nullptr);
    OVERLAPPED ov{};
    ov.hEvent = c->io_ev;
    *n = 0;
    c->cancellable = true;
    BOOL ok = write ? WriteFile(h, buf, len, nullptr, &ov) : ReadFile(h, buf, len, nullptr, &ov);
    DWORD e = ok ? 0 : GetLastError();
    c->cancellable = false;
    if (ok || e == ERROR_IO_PENDING) {
        HANDLE hs[] = {c->io_ev, c->wake_ev};
        // Another reader was faster if a read of what was there has to wait.
        if (!ok && ((!write && len) || WaitForMultipleObjects(2, hs, FALSE, INFINITE) != WAIT_OBJECT_0)) CancelIoEx(h, &ov);
        ok = GetOverlappedResult(h, &ov, n, TRUE);
        e = ok ? 0 : GetLastError();
    }
    SetLastError(e);
    return ok != 0;
}

static long long read_handle(Ctx* c, const FdView& v, u64 buf, u64 len) {
    if (!len) return 0;
    if (v.tty) { touch_pages(buf, std::min<u64>(len, 1 << 16)); return read_tty(c, buf, std::min<u64>(len, 1 << 16), v.nonblock); }
    if (!v.pipe && len > 1 << 20) { // in parts: each must be touched first, and a huge buffer may stay unused
        long long tot = 0;
        while (len) {
            u64 part = std::min<u64>(len, 1 << 20);
            long long r = read_handle(c, v, buf, part);
            if (r < 0) return tot ? tot : r;
            tot += r; buf += r; len -= r;
            if (r < (long long)part) break;
        }
        return tot;
    }
    len = std::min<u64>(len, 1 << 20);
    touch_pages(buf, len);
    for (;;) {
        if (v.pipe && interrupted(c)) return -4;
        DWORD n = 0, want = (DWORD)std::min<u64>(len, 1 << 30);
        if (v.pipe) {
            // A waiting read takes room from the writers as if its buffer were data, which a
            // non-blocking writer sees as a full pipe. One of 0 bytes ends when there is data.
            DWORD avail = 0;
            if (PeekNamedPipe(v.h, nullptr, 0, nullptr, &avail, nullptr)) want = std::min(want, avail);
            else if (v.nonblock || GetLastError() == ERROR_BROKEN_PIPE) return 0;
            if (v.nonblock && !avail) return -11;
        }
        BOOL ok = v.pipe ? pipe_io(c, v.h, false, (void*)buf, want, &n) : ReadFile(v.h, (void*)buf, want, &n, nullptr);
        DWORD e = GetLastError();
        if (ok && !want) continue;
        if (ok && v.pipe) pipe_changed(v.id); // there is room again
        if (ok) return n;
        if (e == ERROR_BROKEN_PIPE || e == ERROR_HANDLE_EOF) return 0;
        if (e != ERROR_OPERATION_ABORTED || interrupted(c)) return win_errno(e);
    }
}

struct PipeLocalInfo { ULONG type, config, max_instances, instances, in_quota, read_avail, out_quota, write_avail, state, end; };

static bool pipe_info(HANDLE h, PipeLocalInfo* info) {
    typedef LONG(NTAPI* QueryFn)(HANDLE, void*, void*, ULONG, int);
    static auto query = (QueryFn)GetProcAddress(GetModuleHandleA("ntdll.dll"), "NtQueryInformationFile");
    u64 iosb[2];
    return query && query(h, iosb, info, sizeof *info, 24 /* FilePipeLocalInformation */) >= 0;
}

// A blocked write that a signal cancels may have been read in part, and Windows does not say
// how much. So only write what fits, and wait for room with a single byte.
// `outside`: a reader there may wait with a large buffer, which looks like a full pipe.
static long long write_pipe(Ctx* c, HANDLE h, bool nonblock, bool outside, u64 id, u64 buf, u64 len) {
    u64 done = 0;
    while (done < len) {
        u64 want = std::min<u64>(len - done, 65536);
        PipeLocalInfo info{};
        bool known = pipe_info(h, &info) && info.state == 3;
        bool small = len <= 4096; // PIPE_BUF: goes in one piece
        if (known && info.write_avail < want) {
            if (nonblock && !outside && (small || !info.write_avail)) return done ? (long long)done : -11;
            if (!small) want = std::max<u64>(info.write_avail, 1);
        }
        DWORD n = 0;
        touch_pages(buf + done, want);
        bool ok = pipe_io(c, h, true, (void*)(buf + done), (DWORD)want, &n);
        DWORD err = GetLastError();
        if (!ok) {
            long long e = win_errno(err);
            if (e == -4 && !interrupted(c)) continue;
            if (done) return (long long)done;
            if (e == -32) c->tpending.fetch_or(1ull << 12); // SIGPIPE
            return e;
        }
        done += n;
        pipe_changed(id);
        if (done < len && interrupted(c)) break;
    }
    return (long long)done;
}

static long long write_handle(Ctx* c, const FdView& v, u64 buf, u64 len) {
    HANDLE h = v.hw != INVALID_HANDLE_VALUE ? v.hw : v.h;
    if (v.pipe && len) return write_pipe(c, h, v.nonblock, v.outside, v.id, buf, len);
    OVERLAPPED end{};
    end.Offset = end.OffsetHigh = 0xFFFFFFFF;
    DWORD n = 0;
    touch_pages(buf, std::min<u64>(len, 1 << 30));
    if (!WriteFile(h, (void*)buf, (DWORD)std::min<u64>(len, 1 << 30), &n, v.append ? &end : nullptr)) {
        long long e = win_errno();
        if (e == -32) c->tpending.fetch_or(1ull << 12); // SIGPIPE
        return e;
    }
    return n;
}

static int poll_fd(int fd, int events) {
    FdView v;
    if (fd < 0) return 0;
    if (!fd_view(fd, &v)) return 0x20; // POLLNVAL
    int r = events & 4;                // POLLOUT
    if (v.ev) {
        std::lock_guard<std::mutex> lk(v.ev->mu);
        return r | (v.ev->count ? events & 1 : 0);
    }
    if (v.fence) return events & 1;
    if (v.pidfd) { ProcSlot* p = find_proc(v.pidfd); return !p || p->state != 1 ? events & 1 : 0; }
    if (v.drm) return r | (drm_has_event(*v.drm) ? events & 1 : 0);
    if (v.input) return r | (input_ready(*v.input) ? events & 1 : 0);
    if (v.fuse) return r | (fuse_ready(v.id) ? events & 1 : 0);
    if (v.link) return r | (link_ready(*v.link) ? events & 1 : 0);
    if (v.net && net_is_silent(*v.net)) return r | (net_has_reply(*v.net) ? events & 1 : 0);
    if (v.binder) return r | (binder_has_work(cur_ctx(), *v.binder) ? events & 1 : 0);
    if (v.notify) return notify_ready(*v.notify) ? events & 1 : 0;
    if (v.signals) return queued(cur_ctx()) & *v.signals ? events & 1 : 0;
    if (v.timer) {
        std::lock_guard<std::mutex> lk(v.timer->mu);
        return v.timer->at && now_us() >= v.timer->at ? events & 1 : 0;
    }
    if (v.pipe) {
        DWORD avail = 0;
        PipeLocalInfo info{};
        if ((r || !v.outside) && pipe_info(v.hw != INVALID_HANDLE_VALUE ? v.hw : v.h, &info)) {
            if (info.state != 3 && (r || !info.end)) r |= 8; // POLLERR: nobody reads any more
            else if (!v.outside && info.write_avail < std::min<ULONG>(4096, info.out_quota)) r = 0;
        }
        if (!PeekNamedPipe(v.h, nullptr, 0, nullptr, &avail, nullptr)) {
            if (GetLastError() == ERROR_BROKEN_PIPE) return r | 0x10; // POLLHUP
        } else if (avail) r |= events & 1;
        return r;
    }
    if (v.tty) {
        if (g_sh->tty_len) return r | (events & 1);
        if (tty_has_key()) r |= events & 1;
        return r;
    }
    return r | (events & 1);
}

static int poll_now(int fd, int events); // see linux_net.inc
// splice and sendfile: from one descriptor to another. `off_in`, `off_out`: 0, or where the position is that moves instead of the file's.
static long long copy_between(Ctx* c, int in, u64 off_in, int out, u64 off_out, u64 len, bool nonblock) {
    FdView v;
    if (!fd_view(in, &v) || !fd_view(out, &v)) return -9;
    // What was read has to be written, so first there must be room.
    if (int ready = nonblock || v.nonblock ? poll_now(out, 4) : 4; !ready) return -11;
    std::vector<u8> room((size_t)std::min<u64>(len, 1 << 16));
    if (room.empty()) return 0;
    if (nonblock && !poll_now(in, 1)) return -11;
    long long n = off_in ? sys(c, 17, in, (u64)room.data(), room.size(), *(u64*)off_in, 0, 0) : sys(c, 0, in, (u64)room.data(), room.size(), 0, 0, 0);
    if (n <= 0) return n;
    for (long long done = 0; done < n;) {
        long long k = off_out ? sys(c, 18, out, (u64)room.data() + done, (u64)(n - done), *(u64*)off_out + done, 0, 0) : sys(c, 1, out, (u64)room.data() + done, (u64)(n - done), 0, 0, 0);
        if (k == -11 || k == -4) { Sleep(1); if (g_exec_ctx || g_me->state != 1) return k; continue; }
        if (k < 0) return done ? done : k;
        done += k;
    }
    if (off_in) *(u64*)off_in += n;
    if (off_out) *(u64*)off_out += n;
    return n;
}

// Runs `ready` until it returns non-zero, the time is over (0) or a signal comes (-EINTR).
template <class F> static long long wait_for(Ctx* c, i64 timeout_ms, F ready) {
    i64 end = timeout_ms < 0 ? -1 : (i64)GetTickCount64() + timeout_ms;
    for (int round = 0;; round++) {
        if (long long r = ready()) return r;
        if (interrupted(c)) return -4;
        i64 left = end < 0 ? 5 : end - (i64)GetTickCount64();
        if (end >= 0 && left <= 0) return 0;
        WaitForSingleObject(c->wake_ev, (DWORD)std::min<i64>(left, round < 50 ? 1 : 5));
    }
}

static i64 ts_us(u64 p) { return whole_seconds(((i64*)p)[0]) * 1000000 + (((i64*)p)[1] + 999) / 1000; }
static i64 ts_ms(u64 p) { return whole_seconds(((i64*)p)[0]) * 1000 + (((i64*)p)[1] + 999999) / 1000000; }

static long long do_sleep(Ctx* c, i64 us, u64 rem = 0) {
    i64 end = now_us() + std::max<i64>(us, 0);
    for (;;) {
        bool stop = interrupted(c);
        i64 left = std::max<i64>(end - now_us(), 0);
        if (stop) {
            if (rem) { ((i64*)rem)[0] = left / 1000000; ((i64*)rem)[1] = left % 1000000 * 1000; }
            return -4;
        }
        if (!left) return 0;
        HANDLE hs[2] = {c->wake_ev};
        wait_us(hs, 1, left);
    }
}

// ---- File locks ----
// fcntl locks belong to a process and a file: byte ranges far behind any data, locked with
// LockFileEx, so they also work between sessions. All calls hold g_fd_mu.
struct PosixLock { u64 ino; i64 start, end; bool excl; HANDLE h; };
static std::vector<PosixLock> g_locks;
static const i64 LOCK_BASE = 1ll << 62, LOCK_END = 1ll << 61;

static u64 ino_of(HANDLE h) {
    BY_HANDLE_FILE_INFORMATION bi;
    return GetFileInformationByHandle(h, &bi) ? ((u64)bi.nFileIndexHigh << 32) | bi.nFileIndexLow : 0;
}

static bool host_lock(HANDLE h, i64 start, i64 end, bool excl) {
    OVERLAPPED ov{};
    u64 at = (u64)(LOCK_BASE + start), len = (u64)(end - start);
    ov.Offset = (DWORD)at; ov.OffsetHigh = (DWORD)(at >> 32);
    return LockFileEx(h, LOCKFILE_FAIL_IMMEDIATELY | (excl ? LOCKFILE_EXCLUSIVE_LOCK : 0), 0, (DWORD)len, (DWORD)(len >> 32), &ov) != 0;
}

static void host_unlock(const PosixLock& l) {
    OVERLAPPED ov{};
    u64 at = (u64)(LOCK_BASE + l.start), len = (u64)(l.end - l.start);
    ov.Offset = (DWORD)at; ov.OffsetHigh = (DWORD)(at >> 32);
    UnlockFileEx(l.h, 0, (DWORD)len, (DWORD)(len >> 32), &ov);
}

// type: 0 read, 1 write, 2 unlock. The new state replaces what the process had in the range.
static bool set_lock(HANDLE h, u64 ino, i64 start, i64 end, int type) {
    std::vector<PosixLock> old, keep;
    for (auto& l : g_locks) (l.ino == ino && l.start < end && start < l.end ? old : keep).push_back(l);
    for (auto& l : old) host_unlock(l);
    if (type != 2 && !host_lock(h, start, end, type == 1)) {
        for (auto& l : old) host_lock(l.h, l.start, l.end, l.excl);
        return false;
    }
    for (auto& l : old) { // what sticks out on either side stays locked
        PosixLock a = l, b = l;
        a.end = start; b.start = end;
        for (auto& p : {a, b}) if (p.start < p.end && host_lock(p.h, p.start, p.end, p.excl)) keep.push_back(p);
    }
    if (type != 2) keep.push_back({ino, start, end, type == 1, h});
    g_locks.swap(keep);
    return true;
}

static void release_desc(FdObj& o) {
    if (!o.desc) return;
    FileDesc& d = g_sh->descs[o.desc];
    if (d.refs == 1) d.lock = 0;
    InterlockedDecrement(&d.refs);
    o.desc = 0;
}

static void drop_file_locks() {
    bool mine = false; // the signal watcher may be ending the process while the main thread has it
    for (int i = 0; i < 50 && !(mine = g_fd_mu.try_lock()); i++) Sleep(1);
    if (!mine) return;
    for (auto& l : g_locks) host_unlock(l);
    if (g_sh) for (auto& kv : g_fds) release_desc(kv.second);
    g_locks.clear();
    g_fd_mu.unlock();
}

// Locks on a BPF map, which Android's network daemons take to be the only ones to write to it.
// In the slot: -pid is one writer, n are n readers. type: 0 read, 1 write, 2 none.
static bool bpf_lock(FdObj& o, int type) {
    volatile LONG& l = g_sh->bpf[o.id].lock;
    const LONG me = -(LONG)g_pid;
    if (o.bpf_lock == 2) InterlockedCompareExchange(&l, 0, me);
    else if (o.bpf_lock) InterlockedDecrement(&l);
    o.bpf_lock = 0;
    if (type == 2) return true;
    for (LONG v = l;; ) {
        if (v < 0) { // unless the writer is gone
            ProcSlot* p = find_proc(-v);
            if (p && p->state == 1) return false;
            InterlockedCompareExchange(&l, 0, v);
            v = l;
            continue;
        }
        if (type && v) return false;
        LONG was = InterlockedCompareExchange(&l, type ? me : v + 1, v);
        if (was == v) break;
        v = was;
    }
    o.bpf_lock = type ? 2 : 1;
    return true;
}
static void close_obj(FdObj& o) {
    if (o.bpf_lock) bpf_lock(o, 2);
    if (o.section != INVALID_HANDLE_VALUE) CloseHandle(o.section);
    release_desc(o);
    if (!g_locks.empty() && o.h != INVALID_HANDLE_VALUE && !o.is_pipe) // closing any descriptor of a file ends its locks
        if (u64 ino = ino_of(o.h)) set_lock(o.h, ino, 0, LOCK_END, 2);
    if (!o.is_std) {
        if (o.h != INVALID_HANDLE_VALUE) CloseHandle(o.h);
        if (o.hw != INVALID_HANDLE_VALUE) CloseHandle(o.hw);
    }
    if (o.is_pipe) pipe_changed(o.id);
}

static FdObj dup_obj(const FdObj& o) {
    FdObj n = o;
    n.is_std = false;
    n.cloexec = false;
    n.bpf_lock = 0;
    if (n.desc) InterlockedIncrement(&g_sh->descs[n.desc].refs);
    HANDLE me = GetCurrentProcess();
    if (o.section != INVALID_HANDLE_VALUE) DuplicateHandle(me, o.section, me, &n.section, 0, TRUE, DUPLICATE_SAME_ACCESS);
    if (o.h != INVALID_HANDLE_VALUE) DuplicateHandle(me, o.h, me, &n.h, 0, TRUE, DUPLICATE_SAME_ACCESS);
    if (o.hw != INVALID_HANDLE_VALUE) DuplicateHandle(me, o.hw, me, &n.hw, 0, TRUE, DUPLICATE_SAME_ACCESS);
    return n;
}

static void track_desc(FdObj& o) {
    for (int i = 0; i < MAX_DESCS; i++) {
        LONG s = InterlockedIncrement(&g_sh->desc_hint) & (MAX_DESCS - 1);
        FileDesc& d = g_sh->descs[s];
        if (!s || d.refs || InterlockedCompareExchange(&d.refs, 1, 0)) continue;
        d.lock = 0;
        for (LONG top; (top = g_sh->desc_top) <= s;) InterlockedCompareExchange(&g_sh->desc_top, s + 1, top);
        o.desc = (int)s;
        return;
    }
}

static long long do_flock(Ctx* c, int fd, int op) {
    HANDLE h;
    int desc;
    {
        std::lock_guard<std::mutex> lk(g_fd_mu);
        auto it = g_fds.find(fd);
        if (it == g_fds.end()) return -9;
        h = it->second.h; desc = it->second.desc;
    }
    if (!desc) return 0; // a directory or device
    FileDesc& d = g_sh->descs[desc];
    LONG want = (op & 3) == 1 ? 1 : 2;
    if (op & 8) { d.lock = 0; return 0; }
    d.ino = ino_of(h);
    long long r = wait_for(c, (op & 4) ? 0 : -1, [&]() -> long long {
        while (InterlockedCompareExchange(&g_sh->flock_mu, 1, 0)) SwitchToThread();
        bool busy = false;
        for (LONG i = 1; i < g_sh->desc_top && !busy; i++) {
            FileDesc& o = g_sh->descs[i];
            busy = i != desc && o.refs > 0 && o.lock && o.ino == d.ino && (o.lock == 2 || want == 2);
        }
        if (!busy) d.lock = want;
        g_sh->flock_mu = 0;
        return !busy;
    });
    return r == 1 ? 0 : r == 0 ? -11 : r;
}

static long long do_fcntl_lock(Ctx* c, int fd, u64 cmd, u64 arg) {
    struct Flock { i16 type, whence; i64 start, len; i32 pid; };
    auto* fl = (Flock*)arg;
    bool get = cmd == 5 || cmd == 36, wait = cmd == 7 || cmd == 38;
    if (fl->type < 0 || fl->type > 2) return -22;
    auto attempt = [&]() -> long long { // 1 done, 0 busy
        std::lock_guard<std::mutex> lk(g_fd_mu);
        auto it = g_fds.find(fd);
        if (it == g_fds.end()) return -9;
        FdObj& o = it->second;
        u64 ino = o.h == INVALID_HANDLE_VALUE || o.is_pipe ? 0 : ino_of(o.h);
        if (!ino) { if (get) fl->type = 2; return 1; }
        LARGE_INTEGER base{}, zero{};
        if (fl->whence == 1) SetFilePointerEx(o.h, zero, &base, FILE_CURRENT);
        if (fl->whence == 2) GetFileSizeEx(o.h, &base);
        i64 a = base.QuadPart + fl->start, b = fl->len ? a + fl->len : LOCK_END;
        if (fl->len < 0) std::swap(a, b);
        if (a < 0 || b <= a || b > LOCK_END) return -22;
        if (!get) return set_lock(o.h, ino, a, b, fl->type);
        for (auto& l : g_locks) if (l.ino == ino && l.start < b && a < l.end) { fl->type = 2; return 1; }
        if (host_lock(o.h, a, b, fl->type == 1)) { host_unlock({ino, a, b, false, o.h}); fl->type = 2; }
        else { fl->type = 1; fl->pid = -1; } // held by a process we do not know
        return 1;
    };
    long long r = wait_for(c, wait ? -1 : 0, attempt);
    return r == 1 ? 0 : r == 0 ? -11 : r;
}

// ---- /proc/<pid> ----
// Which thread a path below /proc/<pid>/task means.
struct TaskRef {
    bool task = false;             // one thread, not the whole process
    ThreadSlot* thread = nullptr;  // null: the main thread
};

static ProcSlot* proc_of(const std::string& gp, std::string* rest, TaskRef* ref = nullptr) {
    if (gp.compare(0, 6, "/proc/") != 0) return nullptr;
    size_t end = std::min(gp.find('/', 6), gp.size());
    std::string id = gp.substr(6, end - 6);
    *rest = gp.substr(end);
    ProcSlot* p = nullptr;
    if (id == "self") p = g_me;
    else if (!id.empty() && id.size() <= 9 && id.find_first_not_of("0123456789") == std::string::npos) p = find_proc(atoi(id.c_str()));
    if (!p || rest->compare(0, 6, "/task/") != 0) return p;
    // task/<tid>/x looks like x of the process
    size_t stop = std::min(rest->find('/', 6), rest->size());
    std::string tid = rest->substr(6, stop - 6);
    if (tid.empty() || tid.size() > 9 || tid.find_first_not_of("0123456789") != std::string::npos) return p;
    int want = atoi(tid.c_str());
    ThreadSlot* found = nullptr;
    if (want != p->pid) {
        for (LONG i = 1; i < g_sh->thread_top && !found; i++)
            if (g_sh->threads[i].pid == p->pid && g_sh->threads[i].tid == want) found = &g_sh->threads[i];
        if (!found) return p; // no such file
    }
    if (ref) *ref = {true, found};
    rest->erase(0, stop);
    return p;
}

static std::vector<int> threads_of(const ProcSlot* p) {
    std::vector<int> v{p->pid};
    for (LONG i = 1; i < g_sh->thread_top; i++) if (g_sh->threads[i].pid == p->pid) v.push_back(g_sh->threads[i].tid);
    return v;
}

static void set_thread_name(Ctx* c, const char* name) {
    strncpy(c->comm, name, 15);
    if (c->thread_slot) memcpy(g_sh->threads[c->thread_slot].comm, c->comm, 16);
    else memcpy(g_sh->names[g_me - g_sh->procs].comm, c->comm, 16);
}

static DWORD cpu_count() {
    SYSTEM_INFO si;
    GetSystemInfo(&si);
    return si.dwNumberOfProcessors;
}

// Directories that exist only here; the entries carry their d_type in front, like FdObj's.
static bool sys_dir(const std::string& gp, std::vector<std::string>* names);
static bool sysctl_dir(const std::string& gp, std::vector<std::string>* names);
static bool starts(const std::string& s, const char* with);
static std::string map_name(const SimpleVma& v); // these: see linux_access.inc
static bool map_file(const std::string& name, std::string* target, u64* prot);
static bool virtual_dir(const std::string& gp, std::vector<std::string>* names) {
    std::vector<std::string> v = {"\4.", "\4.."};
    std::string rest;
    if (ProcSlot* p = proc_of(gp, &rest)) {
        if (rest.empty()) {
            for (const char* n : {"\4attr", "\10auxv", "\10cgroup", "\10clear_refs", "\10cmdline", "\10comm", "\10coredump_filter", "\10cpuset", "\12cwd", "\10environ", "\12exe", "\4fd", "\4fdinfo", "\10io", "\10limits", "\10loginuid", "\4map_files", "\10maps", "\10mem",
                                  "\10mountinfo", "\10mounts", "\10mountstats", "\4net", "\4ns", "\10oom_adj", "\10oom_score", "\10oom_score_adj", "\10pagemap", "\10personality", "\12root", "\10sched", "\10schedstat", "\10sessionid", "\10smaps", "\10smaps_rollup", "\10stack",
                                  "\10stat", "\10statm", "\10status", "\10syscall", "\4task", "\10timens_offsets", "\10timerslack_ns", "\10wchan"}) v.push_back(n);
        } else if (rest == "/task") for (int tid : threads_of(p)) v.push_back("\4" + std::to_string(tid));
        else if (rest == "/fd" || rest == "/fdinfo") {
            if (p != g_me) return true; // it is there; what is in it only the process knows
            std::lock_guard<std::mutex> lk(g_fd_mu);
            for (auto& kv : g_fds) v.push_back((rest == "/fd" ? "\12" : "\10") + std::to_string(kv.first));
        } else if (rest == "/ns") for (const char* n : {"\12cgroup", "\12mnt", "\12net", "\12time", "\12uts"}) v.push_back(n);
        else if (rest == "/attr") for (const char* n : {"\10current", "\10exec", "\10fscreate", "\10keycreate", "\10prev", "\10sockcreate"}) v.push_back(n);
        else if (rest == "/net") for (const char* n : {"\10arp", "\10dev", "\10if_inet6", "\10ipv6_route", "\10route", "\10tcp", "\10tcp6", "\10udp", "\10udp6", "\10unix"}) v.push_back(n);
        else if (rest == "/map_files") {
            if (!names || p != g_me) return true;
            std::lock_guard<std::mutex> lk(g_vm_mu);
            for (const SimpleVma& m : g_simple_vmas) if (m.ino) v.push_back("\12" + map_name(m));
        } else return false;
    } else if (gp == "/proc/sys" || starts(gp, "/proc/sys/")) {
        if (!sysctl_dir(gp, &v)) return false;
    } else if (is_android() && (gp == "/proc/bus" || gp == "/proc/asound")) v.push_back(gp == "/proc/bus" ? "\4input" : "\10cards");
    else if (is_android() && (gp == "/dev/dma_heap" || gp == "/dev/dri")) for (const char* n : {"\2system", "\2card0", "\2renderD128"}) { if ((n[1] == 's') == (gp == "/dev/dma_heap")) v.push_back(n); }
    else if (!sys_dir(gp, &v)) return false; // htop counts the CPUs there
    if (names) names->swap(v);
    return true;
}

static void publish_args() {
    if (!g_sh || !g_me) return;
    ProcName& n = g_sh->names[g_me - g_sh->procs];
    n.args = g_args; n.args_end = g_args_end;
}
// The arguments as they are now: Android's apps, and others, put their own name there.
static bool current_args(ProcSlot* p, const ProcName& n, std::string& out) {
    u64 len = n.args_end - n.args;
    if (!n.args || !len || len > 65536) return false;
    std::string s((size_t)len, 0);
    if (p == g_me) memcpy(s.data(), (void*)n.args, (size_t)len);
    else {
        HANDLE h = OpenProcess(PROCESS_VM_READ, FALSE, p->winpid);
        SIZE_T got = 0;
        bool ok = h && ReadProcessMemory(h, (void*)n.args, s.data(), s.size(), &got) && got == s.size();
        if (h) CloseHandle(h);
        if (!ok) return false;
    }
    out.swap(s);
    return true;
}
static void publish_name(const std::vector<std::string>& args) {
    ProcName& n = g_sh->names[g_me - g_sh->procs];
    memcpy(n.comm, g_comm, sizeof n.comm);
    memcpy(g_main_ctx->comm, g_comm, sizeof g_comm);
    snprintf(n.exe, sizeof n.exe, "%s", g_exe_guest_path.c_str());
    std::string all;
    for (auto& a : args) all.append(a.c_str(), a.size() + 1);
    n.cmd_len = (u32)std::min(all.size(), sizeof n.cmd);
    memcpy(n.cmd, all.data(), n.cmd_len);
}

static i64 boot_time() { // FILETIME
    FILETIME now;
    GetSystemTimeAsFileTime(&now);
    return (i64)(((u64)now.dwHighDateTime << 32) | now.dwLowDateTime) - (i64)GetTickCount64() * 10000;
}

struct ProcUsage { i64 utime = 0, stime = 0, start = 0; u64 size = 0, rss = 0; };

// CPU time (100 ns), start (clock ticks after boot) and memory (bytes) from Windows.
static ProcUsage proc_usage(ProcSlot* p) {
    ProcUsage u;
    u.utime = p->utime; // of a zombie
    u.stime = p->stime;
    if (p->state != 1 || !p->winpid) return u;
    HANDLE h = OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION, FALSE, p->winpid);
    if (!h) return u;
    auto val = [](FILETIME t) { return (i64)(((u64)t.dwHighDateTime << 32) | t.dwLowDateTime); };
    FILETIME c, e, k, us;
    if (GetProcessTimes(h, &c, &e, &k, &us)) {
        u.utime = val(us);
        u.stime = val(k);
        u.start = std::max<i64>(0, (val(c) - boot_time()) / 100000);
    }
    PROCESS_MEMORY_COUNTERS_EX m{};
    m.cb = sizeof m;
    if (K32GetProcessMemoryInfo(h, (PROCESS_MEMORY_COUNTERS*)&m, sizeof m)) { u.size = std::max(m.PrivateUsage, m.WorkingSetSize); u.rss = m.WorkingSetSize; }
    CloseHandle(h);
    return u;
}

// CPU time in ns of a process or thread: CLOCK_PROCESS_CPUTIME_ID, CLOCK_THREAD_CPUTIME_ID, or what
// pthread_getcpuclockid makes of an id. Windows' times go in steps of 15.6 ms, its cycles do not.
static i64 cpu_clock(i32 clock) {
    static const double per_ns = [] {
        LARGE_INTEGER f, a, b;
        QueryPerformanceFrequency(&f);
        QueryPerformanceCounter(&a);
        u64 t = __rdtsc();
        do QueryPerformanceCounter(&b); while (b.QuadPart - a.QuadPart < f.QuadPart / 500); // 2 ms
        return (double)(__rdtsc() - t) / ((double)(b.QuadPart - a.QuadPart) * 1e9 / (double)f.QuadPart);
    }();
    int id = clock < 0 ? ~(clock >> 3) : 0;
    bool thread = clock == 3 || (clock < 0 && (clock & 4));
    ULONG64 cycles = 0;
    if (thread) {
        HANDLE h = nullptr;
        if (id && (u64)id != cur_ctx()->tid) {
            std::lock_guard<std::mutex> lk(g_threads_mu);
            for (Ctx* t : g_threads) if (t->tid == (u64)id && t->thread) DuplicateHandle(GetCurrentProcess(), t->thread, GetCurrentProcess(), &h, 0, FALSE, DUPLICATE_SAME_ACCESS);
            if (!h) return -1;
        }
        QueryThreadCycleTime(h ? h : GetCurrentThread(), &cycles);
        if (h) CloseHandle(h);
    } else if (!id || (u64)id == g_pid) QueryProcessCycleTime(GetCurrentProcess(), &cycles);
    else {
        std::string rest;
        ProcSlot* p = proc_of("/proc/" + std::to_string(id), &rest);
        if (!p) return -1;
        ProcUsage u = proc_usage(p);
        return (u.utime + u.stime) * 100;
    }
    return (i64)((double)cycles / per_ns);
}

struct CpuTimes { i64 idle, kernel, user, dpc, irq; ULONG irqs; }; // kernel includes the other three but user

static std::vector<CpuTimes> cpu_usage() {
    typedef LONG(NTAPI* QueryFn)(int, void*, ULONG, ULONG*);
    static auto query = (QueryFn)GetProcAddress(GetModuleHandleA("ntdll.dll"), "NtQuerySystemInformation");
    SYSTEM_INFO si;
    GetSystemInfo(&si);
    std::vector<CpuTimes> v(si.dwNumberOfProcessors);
    if (!query || query(8 /* SystemProcessorPerformanceInformation */, v.data(), (ULONG)(v.size() * sizeof(CpuTimes)), nullptr) < 0) v.assign(v.size(), CpuTimes{});
    return v;
}

// Windows has no load average. This is the number of busy CPUs, averaged over 1, 5 and 15
// minutes the way Linux does it. Runs in the first process.
static DWORD WINAPI load_sampler(LPVOID) {
    i64 idle0 = 0, all0 = 0;
    for (bool first = true;; Sleep(first ? 500 : 5000)) {
        i64 idle = 0, all = 0;
        std::vector<CpuTimes> v = cpu_usage();
        for (auto& c : v) { idle += c.idle; all += c.kernel + c.user; }
        if (all0 && all > all0) {
            float busy = (float)v.size() * (1.0f - (float)(idle - idle0) / (float)(all - all0));
            static const float keep[3] = {0.9200f, 0.9835f, 0.9945f}; // exp(-5s/1min) ...
            for (int i = 0; i < 3; i++) g_sh->load[i] = first ? busy : g_sh->load[i] * keep[i] + busy * (1 - keep[i]);
            first = false;
        }
        idle0 = idle; all0 = all;
    }
}

static bool virtual_dir(const std::string& gp, std::vector<std::string>* names);
#include "linux_access.inc"
#include "linux_procfs.inc"
static bool proc_file(const std::string& gp, std::string& out) {
    if (system_file(gp, out)) return true;
    if (gp == "/proc/stat") {
        std::vector<CpuTimes> v = cpu_usage();
        CpuTimes sum{};
        for (auto& c : v) { sum.idle += c.idle; sum.kernel += c.kernel; sum.user += c.user; sum.dpc += c.dpc; sum.irq += c.irq; }
        auto line = [&](const std::string& name, const CpuTimes& c) {
            const i64 t[] = {c.user, 0, std::max<i64>(0, c.kernel - c.idle - c.dpc - c.irq), c.idle, 0, c.irq, c.dpc, 0, 0, 0};
            out += name;
            for (i64 x : t) out += " " + std::to_string(x / 100000);
            out += "\n";
        };
        line("cpu ", sum);
        for (size_t i = 0; i < v.size(); i++) line("cpu" + std::to_string(i), v[i]);
        out += "btime " + std::to_string((boot_time() - 116444736000000000ll) / 10000000) + "\nprocesses " + std::to_string(g_sh->next_id) +
               "\nprocs_running 1\nprocs_blocked 0\n";
        return true;
    }
    if (gp == "/proc/config.gz" && is_android()) { // packed: CONFIG_VMAP_STACK=y, _ANDROID_BINDER_IPC, _BPF_SYSCALL, _BPF_JIT
        static const u8 gz[] = {31,139,8,0,0,0,0,0,2,10,115,246,247,115,243,116,143,15,243,117,12,136,15,14,113,116,246,182,173,228,114,134,136,57,250,185,4,249,123,186,196,59,121,250,185,184,6,197,123,6,56,35,228,156,2,220,226,131,35,131,157,29,125,124,80,5,189,60,67,128,2,0,245,164,122,153,86,0,0,0};
        out.assign((const char*)gz, sizeof gz);
        return true;
    }
    if (gp == "/proc/sys/kernel/random/boot_id") {
        char buf[64];
        snprintf(buf, sizeof buf, "%08lx-0000-4000-8000-%012llx\n", g_root_winpid, (unsigned long long)boot_time() & 0xFFFFFFFFFFFFull);
        out = buf;
        return true;
    }
    if (gp == "/proc/loadavg") {
        int n = 0;
        for (auto& p : g_sh->procs) n += p.state != 0;
        char buf[128];
        snprintf(buf, sizeof buf, "%.2f %.2f %.2f 1/%d %ld\n", g_sh->load[0], g_sh->load[1], g_sh->load[2], n, g_sh->next_id);
        out = buf;
        return true;
    }
    if (sys_file(gp, &out)) return true;
    std::string rest;
    TaskRef ref;
    ProcSlot* p = proc_of(gp, &rest, &ref);
    if (!p) return false;
    int id = ref.thread ? ref.thread->tid : p->pid;
    const char* comm = ref.thread ? ref.thread->comm : g_sh->names[p - g_sh->procs].comm;
    const ProcName& n = g_sh->names[p - g_sh->procs];
    bool zombie = p->state == 2;
    char buf[1024];
    ProcUsage u;
    if ((rest == "/maps" || rest == "/smaps") && p != g_me) return ask_maps(p, out);
    if (process_file(p, rest, out) || (rest.rfind("/net/", 0) == 0 && system_file("/proc" + rest, out))) return true;
    if (rest == "/stat" || rest == "/statm" || rest == "/status") {
        u = proc_usage(p);
        if (ref.task) if (HANDLE h = OpenThread(THREAD_QUERY_LIMITED_INFORMATION, FALSE, ref.thread ? ref.thread->winid : p->main_winid)) {
            FILETIME c, e, k, us;
            if (GetThreadTimes(h, &c, &e, &k, &us)) {
                auto val = [](FILETIME t) { return (i64)(((u64)t.dwHighDateTime << 32) | t.dwLowDateTime); };
                u.utime = val(us);
                u.stime = val(k);
                u.start = std::max<i64>(0, (val(c) - boot_time()) / 100000);
            }
            CloseHandle(h);
        }
    }
    if (rest == "/stat") {
        // Field 28 is startstack, which bionic looks up in /proc/self/maps.
        snprintf(buf, sizeof buf, "%d (%.15s) %c %d %d %d %d %ld 4194304 100 0 0 0 %lld %lld 0 0 20 0 %d 0 %lld %llu %llu 18446744073709551615 0 0 %llu 0 0 0 0 0 0 0 0 0 0 17 0 0 0 0 0 0\n",
                 id, comm, zombie ? 'Z' : p->stop ? 'T' : p == g_me ? 'R' : 'S', p->ppid, p->pgid, p->sid, p->ctty ? 34815 + (int)p->ctty : is_android() ? 0 : 34816, p->ctty ? g_sh->pty_pgrp[p->ctty - 1] : is_android() ? -1 : g_sh->fg_pgid,
                 (long long)u.utime / 100000, (long long)u.stime / 100000, (int)threads_of(p).size(), (long long)u.start, (unsigned long long)u.size,
                 (unsigned long long)u.rss / 4096, (unsigned long long)(STACK_TOP - 4096));
    } else if (rest == "/statm") {
        snprintf(buf, sizeof buf, "%llu %llu 0 0 0 %llu 0\n", (unsigned long long)u.size / 4096, (unsigned long long)u.rss / 4096, (unsigned long long)u.size / 4096);
    } else if (rest == "/status") {
        snprintf(buf, sizeof buf, "Name:\t%.15s\nUmask:\t%04o\nState:\t%s\nTgid:\t%d\nNgid:\t0\nPid:\t%d\nPPid:\t%d\nTracerPid:\t0\nUid:\t%u\t%u\t%u\t%u\nGid:\t%u\t%u\t%u\t%u\n",
                 comm, g_umask, zombie ? "Z (zombie)" : p->stop ? "T (stopped)" : p == g_me ? "R (running)" : "S (sleeping)", p->pid, id, p->ppid,
                 p->uid[0], p->uid[1], p->uid[2], p->uid[1], p->gid[0], p->gid[1], p->gid[2], p->gid[1]);
        out = buf + status_rest(p, (int)threads_of(p).size(), u.size, u.rss);
        return true;
    } else if (rest == "/io") {
        IO_COUNTERS io{};
        if (HANDLE h = p->state == 1 && p->winpid ? OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION, FALSE, p->winpid) : nullptr) {
            GetProcessIoCounters(h, &io);
            CloseHandle(h);
        }
        snprintf(buf, sizeof buf, "rchar: %llu\nwchar: %llu\nsyscr: %llu\nsyscw: %llu\nread_bytes: %llu\nwrite_bytes: %llu\ncancelled_write_bytes: 0\n",
                 io.ReadTransferCount, io.WriteTransferCount, io.ReadOperationCount, io.WriteOperationCount, io.ReadTransferCount, io.WriteTransferCount);
    } else if (rest == "/comm") {
        snprintf(buf, sizeof buf, "%.15s\n", comm);
    } else if (rest == "/cmdline") {
        if (!zombie && current_args(p, n, out)) return true;
        out.assign(n.cmd, zombie ? 0 : n.cmd_len);
        return true;
    } else return false;
    out = buf;
    return true;
}

// The kernel makes the content of these files when they are read from the start.
static void refresh_vfile(FdObj& o) {
    std::string now;
    if (o.guest_path.compare(0, 6, "/proc/") == 0 && (proc_file(o.guest_path, now) || make_virtual_file(o.guest_path, now))) o.vdata.swap(now);
}

static std::vector<std::string> list_dir(const std::string& gp) {
    std::set<std::string> names;
    if (std::vector<std::string> v; virtual_dir(gp, &v)) return v;
    if (gp == "/proc") {
        for (auto& p : g_sh->procs) if (p.state && (p.uid[0] == g_cred.uid[0] || sees_all_processes())) names.insert("\4" + std::to_string(p.pid));
        for (const char* n : {"\4sys", "\12self", "\12thread-self", "\12net", "\12mounts", "\10cpuinfo", "\10meminfo", "\10stat", "\10uptime", "\10version", "\10loadavg", "\10filesystems", "\10vmstat", "\10swaps", "\10devices", "\10misc", "\10modules", "\10partitions",
                              "\10diskstats", "\10cmdline", "\10interrupts", "\10softirqs", "\10schedstat", "\10buddyinfo", "\10locks", "\10kallsyms"}) names.insert(n);
    }
    WIN32_FIND_DATAA fd;
    HANDLE fh = FindFirstFileA((guest_to_host(gp) + "\\*").c_str(), &fd);
    if (fh != INVALID_HANDLE_VALUE) {
        do {
            std::string n = host_name_to_guest(fd.cFileName);
            if (n.rfind(".wkernel-symlinks", 0) == 0) continue;
            names.insert(((fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) ? "\4" : "\10") + n); // DT_DIR / DT_REG
        } while (FindNextFileA(fh, &fd));
        FindClose(fh);
    }
    std::string prefix = gp == "/" ? "/" : gp + "/";
    for (auto& kv : g_symlinks.below(prefix))
        if (kv.first.find('/', prefix.size()) == std::string::npos)
            names.insert("\12" + kv.first.substr(prefix.size())); // DT_LNK
    return {names.begin(), names.end()};
}

static long long open_dir(const std::string& gp, bool cloexec) {
    FdObj obj;
    obj.guest_path = gp;
    obj.is_dir = true;
    obj.cloexec = cloexec;
    obj.dir_entries = list_dir(gp);
    std::lock_guard<std::mutex> lk(g_fd_mu);
    return alloc_fd_locked(std::move(obj));
}

// Windows does not shorten a file that is mapped, as those in /dev/shm may be: it reads as zeros
// from there on, but keeps its size.
static long long set_file_size(HANDLE h, u64 size) {
    FILE_END_OF_FILE_INFO e;
    e.EndOfFile.QuadPart = (LONGLONG)size;
    if (SetFileInformationByHandle(h, FileEndOfFileInfo, &e, sizeof e)) return 0;
    DWORD err = GetLastError();
    LARGE_INTEGER have;
    if (err != ERROR_USER_MAPPED_FILE || !GetFileSizeEx(h, &have)) return win_errno(err);
    std::vector<u8> zeros(65536);
    for (u64 at = size, n; at < (u64)have.QuadPart; at += n) {
        n = std::min<u64>(zeros.size(), (u64)have.QuadPart - at);
        if (file_at(h, true, (u64)zeros.data(), n, at) != n) return -5;
    }
    return 0;
}

static int pts_number(const std::string& gp) { // of /dev/pts/<n>, or -2
    if (!starts(gp, "/dev/pts/") || gp.size() < 10 || gp.size() > 12 || gp.find_first_not_of("0123456789", 9) != std::string::npos) return -2;
    return atoi(gp.c_str() + 9);
}
static long long pty_open(int n, bool noctty, FdObj* o);
static bool is_fifo(const NetSock& s);
static bool is_event(const NetSock& s);
static bool may_write(u64 addr, u64 len);
static long long fifo_open_guest(HANDLE h, u32 acc, bool nonblock, FdObj* o);
static long long pty_ioctl_guest(const std::shared_ptr<NetSock>& s, u32 op, u64 arg);
static bool pty_stat(const std::string& gp, LinuxStat64* st) { // the same for the name as for a descriptor: ttyname() compares
    int n = gp == "/dev/ptmx" || gp == "/dev/pts/ptmx" ? -1 : pts_number(gp);
    if (n < -1) return false;
    if (n < 0) { memset(st, 0, sizeof *st); st->st_mode = 0666; st->st_nlink = 1; st->st_blksize = 4096; st->st_ino = fnv1a("/dev/ptmx"); }
    else if (!fill_stat(gp, true, st)) return false;
    st->st_mode = 0020000 | (st->st_mode & 0777);
    st->st_rdev = n < 0 ? 0x502 : 0x8800 + n;
    return true;
}
static long long do_open(int dirfd, const char* path, u64 flags, u64 mode) {
    const u64 O_CREAT_ = 0100, O_EXCL_ = 0200, O_TRUNC_ = 01000, O_APPEND_ = 02000, O_NONBLOCK_ = 04000,
              O_DIRECTORY_ = 0200000, O_NOFOLLOW_ = 0400000, O_CLOEXEC_ = 02000000;
    if ((flags & 020200000) == 020200000) { // O_TMPFILE: a file without a name. It has one here, until it is closed; linkat may give it another
        std::string dir;
        if (long long e = at_path(dirfd, path, true, &dir)) return e;
        DWORD attr = GetFileAttributesA(guest_to_host(dir).c_str());
        if (attr == INVALID_FILE_ATTRIBUTES) return -2;
        if (!(attr & FILE_ATTRIBUTE_DIRECTORY)) return -20;
        if (!(flags & 3)) return -22;
        u64 id;
        random_bytes((u8*)&id, 8);
        char name[32];
        snprintf(name, sizeof name, "/.#%016llx", (unsigned long long)id);
        FdObj o;
        o.guest_path = dir + name;
        o.cloexec = (flags & O_CLOEXEC_) != 0;
        o.acc = (u32)(flags & 3);
        o.append = (flags & O_APPEND_) != 0;
        SECURITY_ATTRIBUTES sa{sizeof sa, nullptr, TRUE};
        o.h = CreateFileA(guest_to_host(o.guest_path).c_str(), GENERIC_READ | GENERIC_WRITE | DELETE, 7, &sa, CREATE_NEW, FILE_ATTRIBUTE_NORMAL | FILE_FLAG_DELETE_ON_CLOSE, nullptr);
        if (o.h == INVALID_HANDLE_VALUE) return win_errno();
        set_mode_new(o.h, 0100000 | ((u32)mode & 07777 & ~g_umask));
        track_desc(o);
        std::lock_guard<std::mutex> lk(g_fd_mu);
        return alloc_fd_locked(std::move(o));
    }
    bool cloexec = (flags & O_CLOEXEC_) != 0;
    std::string gp;
    if (long long e = at_path(dirfd, path, !(flags & O_NOFOLLOW_) && !((flags & O_CREAT_) && (flags & O_EXCL_)), &gp)) return e;
    if (g_symlinks.has(gp)) return (flags & O_EXCL_) ? -17 : -40;
    if (gp == "/proc/net" || gp.rfind("/proc/net/", 0) == 0) gp = "/proc/self" + gp.substr(5);
    if (gp == "/proc/thread-self") gp = "/proc/self";
    if (gp.rfind("/proc/thread-self/", 0) == 0) gp = "/proc/self/task/" + std::to_string(cur_ctx()->tid) + gp.substr(17);
    if (is_app()) {
        if (long long e = app_denied(gp, SEE | READ)) return e;
        if (long long e = app_denied(gp, LIST)) if (virtual_dir(gp, nullptr) || (GetFileAttributesA(guest_to_host(gp).c_str()) & (FILE_ATTRIBUTE_DIRECTORY | 0x80000000)) == FILE_ATTRIBUTE_DIRECTORY) return e;
    }
    if (gp == "/dev/stdin") gp = "/dev/fd/0";
    if (gp == "/dev/stdout") gp = "/dev/fd/1";
    if (gp == "/dev/stderr") gp = "/dev/fd/2";
    std::string self = "/proc/" + std::to_string(g_pid) + "/";
    if (gp.compare(0, self.size(), self) == 0) gp = "/proc/self/" + gp.substr(self.size());
    std::string rest;
    if (gp == "/proc/self/map_files" && !g_dumpable && g_cred.uid[1]) return -13; // it is root's then
    if (virtual_dir(gp, nullptr)) return (flags & 3) ? -21 : open_dir(gp, cloexec);
    if (ProcSlot* p = proc_of(gp, &rest)) {
        if (rest == "/exe") gp = g_sh->names[p - g_sh->procs].exe;
        else if (rest == "/root") return do_open(-100, "/", flags, mode);
        else if (rest == "/cwd" && p == g_me) return do_open(-100, g_cwd.c_str(), flags, mode);
        else if (starts(rest, "/ns/") && proc_link(p, rest, nullptr)) return is_app() ? -13 : -2;
        else if (std::string to; starts(rest, "/map_files/") && proc_link(p, rest, &to)) return g_cred.uid[1] ? -1 : do_open(-100, to.c_str(), flags, mode);
    }
    int from = -1;
    if (gp.rfind("/dev/fd/", 0) == 0) from = atoi(gp.c_str() + 8);
    if (gp.rfind("/proc/self/fd/", 0) == 0) from = atoi(gp.c_str() + 14);
    FdObj obj;
    obj.guest_path = gp;
    obj.cloexec = cloexec;
    obj.acc = (u32)(flags & 3);
    obj.append = (flags & O_APPEND_) != 0;
    obj.nonblock = (flags & O_NONBLOCK_) != 0;
    if (from >= 0) {
        std::lock_guard<std::mutex> lk(g_fd_mu);
        auto it = g_fds.find(from);
        if (it == g_fds.end()) return -2;
        FdObj d = dup_obj(it->second);
        d.cloexec = cloexec;
        return alloc_fd_locked(std::move(d));
    }
    if (gp == "/dev/pts/ptmx") gp = "/dev/ptmx";
    if (int pts = gp == "/dev/ptmx" ? -1 : gp == "/dev/tty" && g_me->ctty ? g_me->ctty - 1 : pts_number(gp); pts >= -1) {
        if (long long e = pty_open(pts, (flags & 0400) != 0, &obj)) return e;
        obj.guest_path = pts < 0 ? "/dev/ptmx" : "/dev/pts/" + std::to_string(pts);
    } else if (gp == "/dev/null") obj.is_devnull = true;
    else if (gp == "/proc/self/mem" || gp == "/proc/self/pagemap") obj.is_mem = true; // see mem_sys
    else if (gp == "/dev/zero") obj.is_zero = true;
    else if (gp == "/dev/urandom" || gp == "/dev/random") obj.is_random = true;
    else if (gp == "/dev/tty") {
        if (g_con_in == INVALID_HANDLE_VALUE || g_con_out == INVALID_HANDLE_VALUE) return -6; // ENXIO
        obj.is_tty = true;
    } else if (is_android() && obj.acc && gp.compare(0, 10, "/proc/sys/") == 0) { // settings of the kernel
        obj.is_devnull = true;
    } else if (is_android() && gp == "/dev/kmsg") { // the kernel's log goes where ours goes
        if (!DuplicateHandle(GetCurrentProcess(), GetStdHandle(STD_ERROR_HANDLE), GetCurrentProcess(), &obj.h, 0, FALSE, DUPLICATE_SAME_ACCESS)) { obj.h = INVALID_HANDLE_VALUE; obj.is_devnull = true; }
        obj.append = false;
    } else if (is_android() && gp.compare(0, 11, "/dev/ashmem") == 0) {
        obj.is_memfd = true;
        obj.id = new_shared_key();
    } else if (is_android() && gp == DMA_HEAP) obj.is_devnull = true; // see dma_heap_ioctl
    else if (is_android() && gp.compare(0, 9, "/dev/snd/") == 0) { if (getenv("X86DBT_MISSING")) fprintf(stderr, "[dbt] sound: open %s\n", gp.c_str()); if (!(obj.snd = sound_open(gp))) return -2; }
    else if (is_android() && (gp == "/dev/dri/card0" || gp == "/dev/dri/renderD128")) obj.drm = drm_open(gp == "/dev/dri/card0");
    else if (is_android() && gp == "/dev/fuse") { obj.is_fuse = true; obj.id = fuse_open(); }
    else if (is_android() && gp == "/dev/x86dbt") { if (!(obj.link = link_open())) return -2; }
    else if (is_android() && gp.compare(0, 16, "/dev/input/event") == 0) { if (!(obj.input = input_open(gp))) return -19; }
    else if (int dev = binder_device(gp); dev >= 0 && is_android()) {
        if (!(obj.binder = binder_open(dev))) return -12;
    } else if (selinux_file(gp, obj.vdata)) (flags & 3 && !written_vfile(gp) ? obj.is_devnull : obj.is_vfile) = true; // any context will do
    else if ((gp.compare(0, 15, "/sys/fs/cgroup/") == 0 || (is_android() && (starts(gp, "/dev/cpuset/") || starts(gp, "/dev/cpuctl/") || starts(gp, "/dev/memcg/") || starts(gp, "/dev/blkio/")))) && !path_exists(gp) && path_exists(gp.substr(0, gp.rfind('/')))) {
        // The control files that a cgroup has. There is nothing to control: writes are accepted.
        std::string file = gp.substr(gp.rfind('/') + 1);
        if (file.find('.') == std::string::npos && (gp[1] == 's' || (file != "tasks" && file != "cpus" && file != "mems"))) return -2;
        if (flags & 3) obj.is_devnull = true;
        else { obj.is_vfile = true; if (file == "cgroup.events") obj.vdata = "populated 0\nfrozen 0\n"; }
    } else if (proc_file(gp, obj.vdata) || make_virtual_file(gp, obj.vdata)) obj.is_vfile = true;
    else {
        std::string hp = guest_to_host(gp);
        DWORD attr = GetFileAttributesA(hp.c_str());
        if (attr != INVALID_FILE_ATTRIBUTES && (attr & FILE_ATTRIBUTE_DIRECTORY)) {
            if ((flags & O_CREAT_) && (flags & O_EXCL_)) return -17;
            if (flags & 3) return -21;
            return open_dir(gp, cloexec);
        }
        if (attr != INVALID_FILE_ATTRIBUTES && (flags & O_DIRECTORY_)) return -20;
        if (attr != INVALID_FILE_ATTRIBUTES && (attr & FILE_ATTRIBUTE_SYSTEM) && (flags & (O_CREAT_ | O_EXCL_)) != (O_CREAT_ | O_EXCL_)) { // a named pipe
            HANDLE h = CreateFileA(hp.c_str(), FILE_READ_ATTRIBUTES, 7, nullptr, OPEN_EXISTING, 0, nullptr);
            if (h == INVALID_HANDLE_VALUE) return win_errno();
            long long e = fifo_open_guest(h, obj.acc, obj.nonblock, &obj);
            CloseHandle(h);
            if (e) return e;
            std::lock_guard<std::mutex> lk(g_fd_mu);
            return alloc_fd_locked(std::move(obj));
        }
        DWORD access = (flags & 3) == 0 ? GENERIC_READ : (flags & 3) == 1 ? GENERIC_WRITE | FILE_READ_ATTRIBUTES | FILE_READ_EA : GENERIC_READ | GENERIC_WRITE;
        DWORD disp = OPEN_EXISTING;
        if (flags & O_CREAT_) disp = (flags & O_EXCL_) ? CREATE_NEW : OPEN_ALWAYS;
        SECURITY_ATTRIBUTES sa{sizeof sa, nullptr, TRUE};
        obj.h = CreateFileA(hp.c_str(), access, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, &sa, disp,
                            FILE_ATTRIBUTE_NORMAL, nullptr);
        DWORD err = GetLastError();
        if (obj.h == INVALID_HANDLE_VALUE) return win_errno(err);
        if ((flags & O_CREAT_) && err != ERROR_ALREADY_EXISTS) {
            u32 m = 0100000 | ((u32)mode & 07777 & ~g_umask);
            if ((flags & 3) != 0) set_mode_new(obj.h, m);
            else if (HANDLE w = ReOpenFile(obj.h, FILE_WRITE_EA, 7, 0); w != INVALID_HANDLE_VALUE) { set_mode_new(w, m); CloseHandle(w); }
        }
        if ((flags & O_TRUNC_) && (flags & 3)) set_file_size(obj.h, 0);
        track_desc(obj);
    }
    std::lock_guard<std::mutex> lk(g_fd_mu);
    return alloc_fd_locked(std::move(obj));
}

// The slot that a path below /sys/fs/bpf stands for, or 0. Android checks who owns these.
static u32 pinned_bpf(int dirfd, const char* path) {
    std::string gp;
    if (!g_sh->bpf_top || !path || !*path || at_path(dirfd, path, false, &gp) || gp.compare(0, 12, "/sys/fs/bpf/")) return 0;
    std::ifstream f(guest_to_host(gp), std::ios::binary);
    DWORD root = 0;
    u32 id = 0;
    return f && f >> root >> id && root == g_root_winpid && id < MAX_BPF ? id : 0;
}
static const char CLATD[] = "/apex/com.android.tethering/bin/for-system/clatd"; // system_server aborts if this is not as it should be
static long long file_stat_any(int dirfd, const char* path, u64 at_flags, LinuxStat64* st);
static long long file_stat(int dirfd, const char* path, u64 at_flags, LinuxStat64* st) {
    long long r = file_stat_any(dirfd, path, at_flags, st);
    if (u32 id = r ? 0 : pinned_bpf(dirfd, path)) { st->st_uid = g_sh->bpf[id].uid; st->st_gid = g_sh->bpf[id].gid; }
    if (size_t n = r || !is_android() || !path ? 0 : strlen(path); n >= sizeof CLATD - 7 && !strncmp(path, CLATD, n)) { // AID_CLAT, AID_SYSTEM
        st->st_uid = 1029;
        st->st_gid = n == sizeof CLATD - 1 ? 1029 : 1000;
    }
    return r;
}
static long long file_stat_any(int dirfd, const char* path, u64 at_flags, LinuxStat64* st) {
    if ((at_flags & 0x1000) && (!path || !*path)) { // AT_EMPTY_PATH
        FdObj o;
        {
            std::lock_guard<std::mutex> lk(g_fd_mu);
            if (dirfd == -100) o.guest_path = g_cwd;
            else {
                auto it = g_fds.find(dirfd);
                if (it == g_fds.end()) return -9;
                const FdObj& s = it->second;
                o.h = s.h; o.guest_path = s.guest_path; o.is_tty = s.is_tty; o.is_pipe = s.is_pipe; o.is_dir = s.is_dir;
                o.is_devnull = s.is_devnull || s.is_zero || s.is_random; o.is_vfile = s.is_vfile; o.is_memfd = s.is_memfd; o.id = s.id; o.memfd_size = s.memfd_size; o.net = s.net;
            }
        }
        memset(st, 0, sizeof *st);
        st->st_nlink = 1;
        st->st_blksize = 4096;
        if (o.is_dir && virtual_dir(o.guest_path, nullptr)) { st->st_mode = 0040555; st->st_ino = fnv1a(o.guest_path); return 0; }
        if (o.is_tty) { st->st_mode = 0020620; st->st_rdev = 0x8800; st->st_ino = 3; return 0; }
        if (o.is_devnull) { st->st_mode = 0020666; st->st_rdev = 0x103; st->st_ino = 4; return 0; }
        if (o.net && pty_stat(o.guest_path, st)) return 0;
        if (o.net && is_fifo(*o.net)) return file_stat(-100, o.guest_path.c_str(), 0, st);
        if (o.net && is_event(*o.net)) { st->st_mode = 0600; st->st_ino = 6; return 0; }
        if (o.net) { st->st_mode = 0140777; st->st_ino = 5; return 0; }
        if (o.is_pipe) { st->st_mode = 0010600; st->st_ino = (u64)o.h; return 0; }
        if (o.is_vfile) {
            if (LinuxStat64 named; !file_stat(-100, o.guest_path.c_str(), 0, &named)) { *st = named; return 0; }
            st->st_mode = 0100444; st->st_ino = fnv1a(o.guest_path); // its process is gone by now
            return 0;
        }
        if (o.is_memfd) { st->st_mode = 0100600; st->st_size = (i64)o.memfd_size; st->st_ino = o.id; return 0; }
        if (!o.is_dir && o.h != INVALID_HANDLE_VALUE && stat_handle(o.h, st)) return 0; // the name may be another file's by now
        if (!o.guest_path.empty() && o.guest_path.rfind("/dev/std", 0) != 0 && fill_stat(o.guest_path, true, st)) {
            LARGE_INTEGER sz;
            if (!o.is_dir && GetFileSizeEx(o.h, &sz)) { st->st_size = sz.QuadPart; st->st_blocks = (sz.QuadPart + 511) / 512; }
            return 0;
        }
        LARGE_INTEGER sz{}; // redirected standard handle, or the file is gone by now
        GetFileSizeEx(o.h, &sz);
        st->st_mode = 0100644; st->st_dev = 1; st->st_ino = (u64)o.h; st->st_size = sz.QuadPart;
        return 0;
    }
    std::string gp;
    if (long long e = at_path(dirfd, path, !(at_flags & 0x100), &gp)) return e;
    if (is_app()) if (long long e = app_denied(gp, SEE)) return e;
    if (is_android() && (gp == "/proc/self" || gp == "/proc/thread-self" || gp == "/proc/net" || gp == "/proc/mounts")) {
        if (at_flags & 0x100) { memset(st, 0, sizeof *st); st->st_mode = 0120777; st->st_nlink = 1; st->st_ino = fnv1a(gp); st->st_blksize = 4096; return 0; }
        gp = gp == "/proc/net" ? "/proc/self/net" : gp == "/proc/mounts" ? "/proc/self/mounts" : "/proc/self";
    }
    if (gp.rfind("/proc/thread-self/", 0) == 0) gp = "/proc/self/task/" + std::to_string(cur_ctx()->tid) + gp.substr(17);
    if (gp == "/dev/stdin") gp = "/dev/fd/0";
    if (gp == "/dev/stdout") gp = "/dev/fd/1";
    if (gp == "/dev/stderr") gp = "/dev/fd/2";
    if (gp.rfind("/dev/fd/", 0) == 0) return file_stat(atoi(gp.c_str() + 8), "", 0x1000, st);
    if (gp.rfind("/proc/self/fd/", 0) == 0) return file_stat(atoi(gp.c_str() + 14), "", 0x1000, st);
    if (pty_stat(gp, st)) return 0;
    if (gp == "/dev/tty") { // the same as fstat says of a terminal descriptor: ttyname() compares
        memset(st, 0, sizeof *st);
        st->st_nlink = 1; st->st_blksize = 4096;
        st->st_mode = 0020620; st->st_rdev = 0x8800; st->st_ino = 3;
        return 0;
    }
    if (std::string v; selinux_file(gp, v)) {
        memset(st, 0, sizeof *st);
        st->st_mode = 0100666; st->st_nlink = 1; st->st_ino = fnv1a(gp); st->st_blksize = 4096; st->st_size = (i64)v.size();
        return 0;
    }
    if (gp == "/dev/zero" || gp == "/dev/urandom" || gp == "/dev/random" || ((binder_device(gp) >= 0 || gp.compare(0, 9, "/dev/dri/") == 0 || gp.compare(0, 11, "/dev/ashmem") == 0 || gp.compare(0, 16, "/dev/input/event") == 0 || gp == "/dev/kmsg" || gp == "/dev/fuse" || gp == DMA_HEAP || gp == "/dev/snd/pcmC0D0p" || gp == "/dev/snd/controlC0") && is_android())) {
        memset(st, 0, sizeof *st);
        if (gp.compare(0, 9, "/dev/dri/") == 0 && gp != "/dev/dri/card0" && gp != "/dev/dri/renderD128") return -2;
        st->st_rdev = gp == "/dev/dri/card0" ? 226 << 8 : gp == "/dev/dri/renderD128" ? 226 << 8 | 128 : 0;
        st->st_mode = 0020666; st->st_nlink = 1; st->st_ino = fnv1a(gp); st->st_blksize = 4096;
        return 0;
    }
    std::string rest;
    bool vdir = virtual_dir(gp, nullptr);
    if (ProcSlot* p = proc_of(gp, &rest); vdir || (p && proc_link(p, rest, nullptr))) {
        if (!vdir && !(at_flags & 0x100) && rest == "/root") return file_stat(-100, "/", 0, st);
        if (!vdir && !(at_flags & 0x100) && rest == "/cwd") return file_stat(-100, g_cwd.c_str(), 0, st);
        if (vdir || (at_flags & 0x100) || rest != "/exe") {
            memset(st, 0, sizeof *st);
            st->st_mode = vdir ? (rest == "/fd" || rest == "/map_files" ? 0040500 : gp[1] == 's' ? 0040755 : 0040555) : 0120777; st->st_nlink = 1; st->st_ino = fnv1a(gp); st->st_blksize = 4096;
            if (p) { st->st_uid = p->uid[1]; st->st_gid = p->gid[1]; }
            if (u64 prot; starts(rest, "/map_files/") && map_file(rest.substr(11), nullptr, &prot)) { st->st_mode = 0120400 | (prot & 2 ? 0200 : 0); st->st_size = 64; }
            return 0;
        }
        gp = g_sh->names[p - g_sh->procs].exe;
    }
    if (fill_stat(gp, !(at_flags & 0x100), st)) return 0;
    // ENOTDIR when a parent is a file: programs tell the two apart.
    size_t slash = gp.rfind('/');
    if (slash && slash != std::string::npos) {
        DWORD a = GetFileAttributesA(guest_to_host(gp.substr(0, slash)).c_str());
        if (a != INVALID_FILE_ATTRIBUTES && !(a & FILE_ATTRIBUTE_DIRECTORY)) return -20;
    }
    std::string v;
    ProcSlot* owner = proc_of(gp, &rest);
    bool big = owner && (rest == "/smaps" || rest == "/smaps_rollup" || rest == "/mem" || rest == "/pagemap"); // not made just to say that it is there
    if (big || gp == "/proc/self/maps" || gp == "/proc/100/maps" || ((gp.rfind("/proc/", 0) == 0 || gp.rfind("/sys/", 0) == 0) && (proc_file(gp, v) || make_virtual_file(gp, v)))) {
        memset(st, 0, sizeof *st);
        if (owner) { st->st_uid = owner->uid[1]; st->st_gid = owner->gid[1]; }
        st->st_mode = 0100000 | (rest == "/mem" ? 0600 : rest == "/pagemap" || rest == "/auxv" || rest == "/environ" || rest == "/stack" || rest == "/syscall" || rest == "/mountstats" || rest == "/personality" ? 0400 : rest == "/oom_score_adj" || rest == "/oom_adj" || rest == "/comm" || rest == "/sched" ? 0644 : 0444); st->st_nlink = 1; st->st_ino = fnv1a(gp); st->st_blksize = 4096;
        return 0;
    }
    return -2;
}

// statfs, fstatfs: what kind of file system a name or a descriptor is on. The numbers are those of a real phone.
static long long fs_stat(bool by_name, u64 what, u64* sf) {
    std::string gp;
    u64 type = 0;
    if (by_name) {
        LinuxStat64 st;
        if (long long e = file_stat(-100, (const char*)what, 0, &st)) return e;
        if (long long e = at_path(-100, (const char*)what, true, &gp)) return e;
    } else {
        std::lock_guard<std::mutex> lk(g_fd_mu);
        auto it = g_fds.find((int)what);
        if (it == g_fds.end()) return -9;
        const FdObj& o = it->second;
        gp = o.guest_path;
        type = o.is_memfd ? 0x01021994 : o.is_pipe ? 0x50495045 : o.net && !is_fifo(*o.net) && !is_event(*o.net) && !starts(gp, "/dev/") ? 0x534F434B : 0; // TMPFS_MAGIC, PIPEFS_MAGIC, SOCKFS_MAGIC
    }
    static const struct { const char* at; u64 magic; } kinds[] = {{"/sys/fs/selinux", 0xF97CFF8C}, {"/sys/fs/bpf", 0xCAFE4A11}, {"/sys/fs/cgroup", 0x63677270}, {"/sys", 0x62656572}, {"/proc", 0x9FA0}, {"/dev/pts", 0x1CD1}, {"/dev", 0x01021994}};
    for (auto& k : kinds) if (size_t n = strlen(k.at); !type && !gp.compare(0, n, k.at) && (gp.size() == n || gp[n] == '/')) type = k.magic;
    memset(sf, 0, 120);
    sf[0] = type ? type : 0xEF53; // EXT4_SUPER_MAGIC
    sf[1] = sf[9] = 4096; // f_bsize, f_frsize
    sf[8] = 255;          // f_namelen
    if (!type) {
        ULARGE_INTEGER avail{}, total{}; // apt looks at this before it installs
        GetDiskFreeSpaceExA(g_rootfs.empty() ? nullptr : g_rootfs.c_str(), &avail, &total, nullptr);
        sf[2] = total.QuadPart / 4096;         // f_blocks
        sf[3] = sf[4] = avail.QuadPart / 4096; // f_bfree, f_bavail
        sf[5] = 100000;   // f_files
        sf[6] = 50000;    // f_ffree
    } else if (type == 0x01021994) { // as big as half of the memory, as Linux makes it
        MEMORYSTATUSEX m{sizeof m};
        GlobalMemoryStatusEx(&m);
        sf[2] = sf[5] = m.ullTotalPhys / 8192;
        sf[3] = sf[4] = sf[6] = std::min<u64>(sf[2], m.ullAvailPhys / 4096);
    }
    return 0;
}

static u64 unix_to_ft(i64 sec, i64 nsec) { return (u64)(sec * 10000000 + nsec / 100) + 116444736000000000ull; }

#include "linux_net.inc"
#include "linux_binder.inc"
#include "linux_input.inc"
#include "linux_sound.inc"
#include "linux_bpf.inc"
#include "linux_link.inc"
#include "linux_fuse.inc"
#include "linux_drm.inc"
#include "linux_vulkan.inc"

// ---- Futexes in shared memory ----
static u64 new_shared_key() { return (u64)InterlockedIncrement64(&g_sh->next_key) << 40; } // ids of files have the top bit

// What may no longer be done with a memfd: the seals (F_ADD_SEALS), and with ashmem's own call the kinds of access.
// Chromium gives a process memory that it may only read, and gives up when the kernel does not say so.
static MemfdSeals& memfd_entry(u64 id) { return g_sh->memfds[(id >> 40) % std::size(g_sh->memfds)]; }
static void seal_memfd(u64 id, u32 seals, u32 no_access) {
    MemfdSeals& m = memfd_entry(id);
    if (InterlockedExchange64(&m.id, (i64)id) != (i64)id) { m.seals = 0; m.no_access = 0; } // the place of one long gone
    InterlockedOr(&m.seals, (LONG)seals);
    InterlockedOr(&m.no_access, (LONG)no_access);
}
static void seal_memfd(u64 id, u32 seals) { seal_memfd(id, seals, 0); }
static u32 memfd_seals(u64 id) { MemfdSeals& m = memfd_entry(id); return m.id == (i64)id ? (u32)m.seals : 0; }
static u32 memfd_may(u64 id) { // as PROT_*
    MemfdSeals& m = memfd_entry(id);
    if (m.id != (i64)id) return 7;
    return 7 & ~(u32)m.no_access & ~((m.seals & 0x18) ? 2u : 0); // F_SEAL_WRITE, F_SEAL_FUTURE_WRITE
}

static HANDLE g_futex_ev[MAX_FUTEX_WAITS]; // this process's handles of the slots' events

static HANDLE futex_event(int slot) {
    HANDLE h = g_futex_ev[slot];
    if (h) return h;
    h = sig_event(-1 - slot, true);
    if (HANDLE other = InterlockedCompareExchangePointer(&g_futex_ev[slot], h, nullptr)) { CloseHandle(h); return other; }
    return h;
}

// Names the word at `addr` for all processes that map the memory; 0: it is private.
static u64 shared_futex_key(u64 addr) {
    {
        std::lock_guard<std::mutex> lk(g_map_mu);
        for (auto& v : g_shared_views) if (addr >= v.lo && addr < v.hi) return v.key + (addr - v.base);
    }
    std::lock_guard<std::mutex> lk(g_memfd_mu); // Android's message queues wake each other in these
    for (auto& v : g_memfd_views) if (v.id && addr >= v.base && addr < v.base + v.len) return v.id + v.off + (addr - v.base);
    return 0;
}

static long long shared_futex_wait(Ctx* c, volatile u32* word, u32 val, u64 key, u32 bits, DWORD timeout) {
    int slot = 0;
    while (slot < MAX_FUTEX_WAITS && InterlockedCompareExchange(&g_sh->futexes[slot].state, 1, 0)) slot++;
    if (slot == MAX_FUTEX_WAITS) { Sleep(1); return 0; } // as if woken: the caller checks and comes back
    for (LONG top; (top = g_sh->futex_top) <= slot;) InterlockedCompareExchange(&g_sh->futex_top, slot + 1, top);
    FutexWait& f = g_sh->futexes[slot];
    HANDLE hs[] = {futex_event(slot), c->wake_ev};
    ResetEvent(hs[0]);
    f.pid = (LONG)g_pid;
    f.key = key;
    f.bits = bits;
    InterlockedExchange(&f.state, 2);
    ULONGLONG end = GetTickCount64() + timeout;
    long long r;
    for (;;) {
        // Looked at anew now and then: a process may have been killed before it could wake us.
        if (*word != val) { r = -11; break; }
        if (interrupted(c)) { r = -4; break; }
        ULONGLONG now = GetTickCount64();
        if (timeout != INFINITE && now >= end) { r = -110; break; }
        DWORD ms = timeout == INFINITE ? 1000 : (DWORD)std::min<ULONGLONG>(end - now, 1000);
        if (WaitForMultipleObjects(2, hs, FALSE, ms) == WAIT_OBJECT_0) { r = 0; break; }
    }
    if (r && InterlockedCompareExchange(&f.state, 1, 2) == 3) { // woken after all
        WaitForSingleObject(hs[0], 1000);
        r = 0;
    }
    InterlockedExchange(&f.state, 0);
    return r;
}

static long long shared_futex_wake(u64 key, u32 count, u32 bits) {
    MemoryBarrier();
    u32 n = 0;
    for (LONG i = 0; i < g_sh->futex_top && n < count; i++) {
        FutexWait& f = g_sh->futexes[i];
        if (f.state != 2 || f.key != key || !(f.bits & bits)) continue;
        ProcSlot* p = find_proc(f.pid);
        bool gone = !p || p->state != 1;
        if (InterlockedCompareExchange(&f.state, gone ? 0 : 3, 2) != 2 || gone) continue;
        SetEvent(futex_event(i));
        n++;
    }
    return n;
}

// ---- fork, execve, wait ----
#include "linux_pager.inc"
struct XlateLock { // for std::lock
    void lock() { AcquireSRWLockExclusive(&g_xlate_lock); }
    bool try_lock() { return TryAcquireSRWLockExclusive(&g_xlate_lock) != 0; }
    void unlock() { ReleaseSRWLockExclusive(&g_xlate_lock); }
};

// Threads of the parent may have been waiting when the memory was copied. Their entries in the lists
// of waiters (in ntdll, and in the locks themselves) come along, and then a wake-up goes to a thread
// that this process does not have, while one of its own goes on waiting. So this forgets them all.
// The process has only one thread yet, so no lock is held.
static size_t g_heap_lock_at = 0; // where a heap has its critical section, 0 = not known
static void find_heap_lock() {
    u8* h = (u8*)GetProcessHeap();
    if (!HeapLock(h)) return;
    for (size_t i = 0x40; i < 0x800 && !g_heap_lock_at; i += 8) {
        auto* cs = (CRITICAL_SECTION*)(h + i);
        if (cs->OwningThread == (HANDLE)(uintptr_t)GetCurrentThreadId() && cs->RecursionCount == 1) g_heap_lock_at = i;
    }
    HeapUnlock(h);
}
static void forget_waiters() {
    // WakeByAddressAll does not reach all entries of the old list (in a test one clone in four still lost
    // a wake-up). So whoever finds one of these locks taken goes on trying, for longer than anybody has
    // it, instead of getting into the list. (Without the flags in the count Windows leaves it as it is.)
    auto fresh = [](CRITICAL_SECTION* cs) { cs->LockCount = -1; cs->RecursionCount = 0; cs->OwningThread = nullptr; cs->LockSemaphore = nullptr; cs->SpinCount = 0x00FFFFFF; WakeByAddressAll(cs); };
    u8* peb = (u8*)__readgsqword(0x60);
    fresh(*(CRITICAL_SECTION**)(peb + 0x38));  // FastPebLock
    fresh(*(CRITICAL_SECTION**)(peb + 0x110)); // LoaderLock
    u8** heaps = *(u8***)(peb + 0xF0);
    for (DWORD i = 0; g_heap_lock_at && i < *(DWORD*)(peb + 0xE8); i++) if (*(u32*)(heaps[i] + 0x10) == 0xFFEEFFEE) fresh((CRITICAL_SECTION*)(heaps[i] + g_heap_lock_at));
    for (Ctx* t : g_threads) if (void* at = t->futex_addr.load()) WakeByAddressAll(at);
    InitializeSRWLock(&g_xlate_lock);
    for (std::mutex* m : {&g_net_mu, &g_child_mu, &g_fd_mu, &g_vm_mu, &g_memfd_mu, &g_threads_mu, &g_sig_mu, &g_map_mu, &g_view_mu, &g_hole_mu, &g_renew_mu, &g_small_mu, &g_links_sync, &g_fda_mu, &g_drm_mu, &g_vk_names_mu, &g_timer_mu}) new (m) std::mutex;
    g_timers.clear();
    new (&g_symlinks.mu) decltype(g_symlinks.mu);
    kept_after_fork();
    new (&g_signal_fds.mu) std::mutex;
    g_signal_fds.waiters.list.clear();
    new (&g_poll_events.mu) std::mutex;
    g_poll_events.known.clear(); // these handles are the parent's
}

static long long do_fork(Ctx* c, u64 flags, u64 stack, u64 ptid, u64 ctid, u64 tls) {
    static auto clone_fn = (RtlCloneUserProcessFn)GetProcAddress(GetModuleHandleA("ntdll.dll"), "RtlCloneUserProcess");
    if (!clone_fn) return -38;
    if (static bool shared = false; g_paged && !shared && g_is_zygote) {
        shared = true;
        static const char* e = getenv("X86DBT_SHARE");
        if (!e || *e != '0') share_memory();
        g_code_is_for_children = true;
    }
    int pid = (int)InterlockedIncrement(&g_sh->next_id);
    ProcSlot* slot = new_proc(pid, g_me->pid, g_me->pgid, g_me->sid);
    if (!slot) return -11;
    LONG parent_no_zombies = g_me->no_zombies;
    g_sh->names[slot - g_sh->procs] = g_sh->names[g_me - g_sh->procs];
    memcpy(g_sh->names[slot - g_sh->procs].comm, c->comm, 16);
    fflush(stdout);
    fflush(stderr);
    // No other thread may be inside one of our locks when the memory is copied.
    bool sockets = share_sockets(pid);
    // Taken all at once: the translator and faults in guest memory take some of them in other orders.
    XlateLock xlate;
    std::unique_lock<std::mutex> sync(g_links_sync); // may wait for another process, so before the rest
    std::lock(xlate, g_net_mu, g_child_mu, g_fd_mu, g_vm_mu, g_memfd_mu, g_threads_mu, g_sig_mu, g_map_mu, g_view_mu, g_hole_mu, g_renew_mu, g_small_mu, g_symlinks.mu, g_notify_mu);
    writeback_locked(0, ~0ull); // or both processes would write the same changes
    for (auto& kv : g_fds) {
        if (kv.second.h != INVALID_HANDLE_VALUE) SetHandleInformation(kv.second.h, HANDLE_FLAG_INHERIT, HANDLE_FLAG_INHERIT);
        if (kv.second.hw != INVALID_HANDLE_VALUE) SetHandleInformation(kv.second.hw, HANDLE_FLAG_INHERIT, HANDLE_FLAG_INHERIT);
        if (kv.second.section != INVALID_HANDLE_VALUE) SetHandleInformation(kv.second.section, HANDLE_FLAG_INHERIT, HANDLE_FLAG_INHERIT);
        if (kv.second.desc) InterlockedIncrement(&g_sh->descs[kv.second.desc].refs); // the child's
    }
    RtlUserProcessInfo pi{};
    pi.len = sizeof pi;
    LONG st = clone_fn(2 | (g_debug_object ? 1 : 0) /* inherit handles; suspended */, nullptr, nullptr, nullptr, &pi);
    if (st >= 0 && st != STATUS_PROCESS_CLONED && g_debug_object) {
        slot->paged = pager_attach(pi.process);
        ResumeThread(pi.thread);
    }
    xlate.unlock();
    for (std::mutex* m : {&g_net_mu, &g_child_mu, &g_fd_mu, &g_vm_mu, &g_memfd_mu, &g_threads_mu, &g_sig_mu, &g_map_mu, &g_view_mu, &g_hole_mu, &g_renew_mu, &g_small_mu}) m->unlock();
    g_symlinks.mu.unlock();
    g_notify_mu.unlock();
    sync.unlock();

    if (st == STATUS_PROCESS_CLONED) {
        forget_waiters();
        t_timer = nullptr;
        g_fine_clock = 0;
        g_edge_waiters.list.clear();
        notify_after_fork();
        for (auto& kv : g_fds) { if (kv.second.ev) { new (&kv.second.ev->mu) std::mutex; kv.second.ev->waiters.list.clear(); } if (kv.second.timer) { new (&kv.second.timer->mu) std::mutex; kv.second.timer->waiters.list.clear(); } }
        // The console handle in the process parameters is not inherited, and its number may mean
        // a pipe here before long: Windows talks to it whenever a thread starts, which then hung.
        *(HANDLE*)(*(u8**)(__readgsqword(0x60) + 0x20) + 0x10) = nullptr; // Peb->ProcessParameters->ConsoleHandle
        g_pid = (u64)pid;
        g_me = slot;
        g_paged = slot->paged != 0;
        g_main_ctx = c;
        g_threads.assign(1, c);
        g_children.clear(); // the handles belong to the parent
        g_me->no_zombies = parent_no_zombies;
        g_locks.clear();    // and so do fcntl locks
        for (auto& kv : g_fds) kv.second.bpf_lock = 0;
        g_child_utime = g_child_stime = 0;
        g_watch_lost = true;
        g_alarm_at.store(0);
        g_con_stale = g_con_in != INVALID_HANDLE_VALUE;
        c->tid = g_pid;
        c->tpending.store(0);
        c->net_pipe = nullptr;
        c->net_owed = 0;
        c->io_ev = nullptr;
        c->poll_ev = c->poll_ev_there = nullptr;
        memset(c->binder, 0, sizeof c->binder); // the parent's
        c->wake_ev = CreateEventA(nullptr, FALSE, FALSE, nullptr);
        c->thread_slot = 0;
        c->futex_addr = nullptr;
        g_exec_ctx = nullptr;
        g_old_main = nullptr;
        g_stopped = false;
        c->parked = false;
        memset(g_futex_ev, 0, sizeof g_futex_ev); // not inherited
        c->clear_child_tid = (flags & 0x00200000) ? ctid : 0;
        if (stack) c->gpr[4] = stack;
        if (flags & 0x00080000) { c->fs_base = tls; TlsSetValue(g_tls_fs_slot, (LPVOID)tls); }
        if ((flags & 0x01000000) && may_write(ctid, 4)) *(u32*)ctid = (u32)pid; // Linux does not mind if it cannot
        for (Swap& x : g_swaps) { x.from = x.to = 0; x.owner = 0; }
        st_blocks = 0; st_guest_bytes = 0; st_host_bytes = 0; st_syscalls = 0; st_xlate_ticks = 0;
        for (auto& e : st_exits) e = 0;
        start_process_threads();
        if (sockets) net_call({N_SHARE}); // connect: what this process holds goes when it ends
        return 0;
    }
    if (st < 0) {
        slot->state = 0;
        for (auto& kv : g_fds) if (kv.second.desc) InterlockedDecrement(&g_sh->descs[kv.second.desc].refs);
        if (g_trace) fprintf(stderr, "[dbt] RtlCloneUserProcess failed: %08lx\n", (unsigned long)st);
        return -11;
    }
    CloseHandle(pi.thread);
    { std::lock_guard<std::mutex> lk(g_child_mu); g_children[pid] = pi.process; }
    if ((flags & 0x00100000) && may_write(ptid, 4)) *(u32*)ptid = (u32)pid;
    return pid;
}

// The first process ends the session before it takes the last memory from the other programs of the PC.
static DWORD WINAPI memory_guard(LPVOID) {
    for (int low = 0;; Sleep(100)) {
        if (commit_left() < (1536ull << 20) && grow_page_file()) continue;
        low = commit_left() < (400ull << 20) ? low + 1 : 0;
        if (low < 10) continue;
        fprintf(stderr, "[dbt] Windows is nearly out of memory (%llu MB left): this session ends\n", commit_left() >> 20);
        TerminateProcess(GetCurrentProcess(), 137);
    }
}

static void release_guest_memory() {
    g_watch_lost = false;
    static const u64 ranges[][2] = {{0x10000, 0x100000000ull}, {0x0000555000000000ull, 0x0000680000000000ull}};
    for (auto& r : ranges) {
        for (u64 a = r[0]; a < r[1];) {
            MEMORY_BASIC_INFORMATION mi;
            if (!VirtualQuery((void*)a, &mi, sizeof mi)) break;
            u64 next = (u64)mi.BaseAddress + mi.RegionSize;
            if (mi.State != MEM_FREE && (u64)mi.AllocationBase != 0x7FFE0000ull) {
                if (mi.Type == MEM_MAPPED) UnmapViewOfFile(mi.AllocationBase);
                else if (mi.Type == MEM_PRIVATE) VirtualFree(mi.AllocationBase, 0, MEM_RELEASE);
            }
            a = next;
        }
    }
}

static long long do_execve(Ctx* c, const char* path, char** argv, char** envp) {
    std::string gp;
    if (long long e = at_path(-100, path, true, &gp)) return e;
    std::vector<std::string> av, ev;
    for (; argv && *argv; argv++) av.push_back(*argv);
    for (; envp && *envp; envp++) ev.push_back(*envp);
    std::string execfn = path;
    if (std::string rest; ProcSlot* p = proc_of(gp, &rest)) if (rest == "/exe") gp = g_sh->names[p - g_sh->procs].exe;
    for (int depth = 0;; depth++) {
        std::string hp = guest_to_host(gp);
        DWORD attr = GetFileAttributesA(hp.c_str());
        if (attr == INVALID_FILE_ATTRIBUTES) return win_errno();
        LinuxStat64 fst;
        if ((attr & FILE_ATTRIBUTE_DIRECTORY) || (fill_stat(gp, true, &fst) && !(fst.st_mode & 0111))) return -13;
        char head[256] = {};
        HANDLE h = CreateFileA(hp.c_str(), GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, nullptr, OPEN_EXISTING, 0, nullptr);
        if (h == INVALID_HANDLE_VALUE) return win_errno();
        DWORD n = 0;
        ReadFile(h, head, sizeof head - 1, &n, nullptr);
        CloseHandle(h);
        if (n >= 20 && !memcmp(head, "\x7f" "ELF", 4)) {
            if (*(u16*)(head + 18) != 62) return -8;
            break;
        }
        if (n < 2 || head[0] != '#' || head[1] != '!' || depth > 3) return -8; // ENOEXEC
        std::string line(head + 2, strcspn(head + 2, "\n"));
        size_t b = line.find_first_not_of(" \t"), e = line.find_first_of(" \t", b);
        if (b == std::string::npos) return -8;
        std::string interp = line.substr(b, e == std::string::npos ? e : e - b), arg;
        if (e != std::string::npos) {
            size_t ab = line.find_first_not_of(" \t", e), ae = line.find_last_not_of(" \t\r");
            if (ab != std::string::npos) arg = line.substr(ab, ae - ab + 1);
        }
        std::vector<std::string> nv{interp};
        if (!arg.empty()) nv.push_back(arg);
        nv.push_back(execfn);
        for (size_t i = 1; i < av.size(); i++) nv.push_back(av[i]);
        av.swap(nv);
        execfn = interp;
        if (long long err = at_path(-100, interp.c_str(), true, &gp)) return err;
    }

    // From here on there is no way back.
    end_other_threads(c);
    {
        std::lock_guard<std::mutex> lk(g_fd_mu);
        for (auto it = g_fds.begin(); it != g_fds.end();) {
            if (it->second.cloexec) { close_obj(it->second); it = g_fds.erase(it); }
            else ++it;
        }
    }
    for (auto& sa : g_sigactions) sa = GuestSigAction{sa.handler == 1 ? 1ull : 0}; // what is ignored stays so; the rest of it goes, too: Berberis looks at what the restorer of an old handler points to
    c->altstack_sp = c->altstack_size = 0;
    c->altstack_flags = 0;
    c->clear_child_tid = 0;
    g_cred.uid[2] = g_cred.uid[1];
    g_cred.gid[2] = g_cred.gid[1];
    {
        std::lock_guard<std::mutex> lk(g_map_mu);
        writeback_locked(0, ~0ull);
        g_file_maps.clear();
        g_shared_views.clear(); // unmapped with everything else
        g_file_views.clear();
    }
    AcquireSRWLockExclusive(&g_xlate_lock);
    release_guest_memory();
    g_caps[0] = g_caps[1] = g_cred.uid[1] ? g_ambient : ALL_CAPS;
    g_caps[2] = g_ambient;
    g_keep_caps = false;
    g_dumpable = 1;
    g_slabs.clear(); g_pads.clear(); g_slab_holes.clear(); g_parked.clear(); g_rw_to_rx_pages.clear();
    g_retired = {};
    forget_all_code();
    g_code_grows = false;
    ReleaseSRWLockExclusive(&g_xlate_lock);
    for (auto& v : g_memfd_views) { if (v.alias) UnmapViewOfFile(v.alias); CloseHandle(v.section); }
    g_memfd_views.clear(); g_simple_vmas.clear(); remove_lazy_range(0, ~0ull);
    g_small_at = g_small_end = 0;
    g_mmap_cursor = MMAP_MIN_ADDR;
    g_mmap32_cursor = 0x10000000ull;
    g_low_unmapped.clear(); g_low_full_until = 0;
    g_brk_base = g_brk_cur = 0;
    clear_table();
    TlsSetValue(g_tls_srsp_slot, nullptr);
    c->fs_base = c->gs_base = 0;
    TlsSetValue(g_tls_fs_slot, nullptr);
    TlsSetValue(g_tls_gs_slot, nullptr);
    start_program(c, gp, execfn, av, ev);
    return EXEC_DONE;
}

// `keep`: WNOWAIT, the child can be waited for again.
static long long do_wait4(Ctx* c, int want, u32* status, u64 options, u64 rusage, bool keep = false) {
    for (;;) {
        std::vector<HANDLE> hs{c->wake_ev};
        {
            std::lock_guard<std::mutex> lk(g_child_mu);
            for (auto it = g_children.begin(); g_me->no_zombies && it != g_children.end();) { // nobody to report
                ProcSlot* p = find_proc(it->first);
                if (p && p->state == 1 && WaitForSingleObject(it->second, 0) != WAIT_OBJECT_0) { ++it; continue; }
                CloseHandle(it->second);
                it = g_children.erase(it);
            }
            for (auto it = g_children.begin(); it != g_children.end(); ++it) {
                ProcSlot* p = find_proc(it->first);
                int pgid = p ? p->pgid : 0;
                if (!(want == -1 || want == it->first || (want == 0 && pgid == g_me->pgid) || (want < -1 && pgid == -want))) continue;
                bool gone = WaitForSingleObject(it->second, 0) == WAIT_OBJECT_0;
                if (p && p->state == 1 && !gone) {
                    LONG news = p->stop_news;
                    if ((news == 1 && (options & 2)) || (news == 2 && (options & 8))) { // WUNTRACED, WCONTINUED
                        if (!keep) InterlockedExchange(&p->stop_news, 0);
                        if (status) *status = news == 1 ? (u32)(p->stop << 8 | 0x7F) : 0xFFFF;
                        return it->first;
                    }
                }
                if (!gone && !(p && p->state == 2)) {
                    if (hs.size() < MAXIMUM_WAIT_OBJECTS) hs.push_back(it->second);
                    continue;
                }
                int st = 0;
                i64 u = 0, s = 0;
                if (p && p->state == 2) { st = p->status; u = p->utime; s = p->stime; }
                else st = 9; // it did not get to exit_proc, see check_children
                if (keep) { if (status) *status = (u32)st; return it->first; }
                g_child_utime += u;
                g_child_stime += s;
                if (p) { if (st == 9) { unregister_threads(p->pid); free_futex_waits(p->pid); free_pipe_waits(p->pid); } InterlockedExchange(&p->state, 0); }
                int pid = it->first;
                CloseHandle(it->second);
                g_children.erase(it);
                if (status) *status = (u32)st;
                if (rusage) {
                    memset((void*)rusage, 0, 144);
                    i64* r = (i64*)rusage;
                    r[0] = u / 10000000; r[1] = u % 10000000 / 10;
                    r[2] = s / 10000000; r[3] = s % 10000000 / 10;
                }
                return pid;
            }
        }
        if (hs.size() == 1) return -10; // ECHILD
        if (options & 1) return 0;      // WNOHANG
        if (interrupted(c)) return -4;
        // The table says a child is done slightly before its process is gone.
        WaitForMultipleObjects((DWORD)hs.size(), hs.data(), FALSE, 20);
    }
}

static long long do_kill(int pid, int sig) {
    if (sig < 0 || sig > 64) return -22;
    int hits = 0;
    for (auto& p : g_sh->procs) {
        if (p.state == 0) continue;
        if (!(pid > 0 ? p.pid == pid : pid == 0 ? p.pgid == g_me->pgid : pid == -1 ? &p != g_me : p.pgid == -pid)) continue;
        hits++;
        if (sig && p.state == 1) post_signal(&p, sig);
    }
    return hits ? 0 : -3;
}

// ---- System calls ----
// ---- Reading and writing memfds ----
static u64 section_size(HANDLE h) {
    typedef LONG(NTAPI * Query)(HANDLE, int, void*, SIZE_T, SIZE_T*);
    static const Query query = (Query)(void*)GetProcAddress(GetModuleHandleA("ntdll.dll"), "NtQuerySection");
    struct { void* base; ULONG attributes; LARGE_INTEGER size; } i{};
    return h == INVALID_HANDLE_VALUE || query(h, 0, &i, sizeof i, nullptr) < 0 ? 0 : (u64)i.size.QuadPart;
}
static void section_copy(HANDLE h, u64 off, void* p, size_t n, bool write) {
    for (u8* b = (u8*)p; n;) {
        u64 base = off & ~0xFFFFull;
        size_t k = std::min<size_t>(n, (size_t)(base + (16u << 20) - off));
        u8* v = (u8*)MapViewOfFile(h, write ? FILE_MAP_WRITE : FILE_MAP_READ, (DWORD)(base >> 32), (DWORD)base, (SIZE_T)(off - base) + k);
        if (!v) return;
        if (write && p) memcpy(v + (off - base), b, k); else if (!write) memcpy(b, v + (off - base), k);
        UnmapViewOfFile(v);
        b += k; off += k; n -= k;
    }
}
// Makes room for `size` bytes. A larger section takes over the contents, but views of the old one stay behind.
static bool memfd_room_locked(FdObj& o, u64 size) {
    u64 have = section_size(o.section);
    if (have && have >= size) return true;
    u64 n = (std::max<u64>(size, 1) + 0xFFFF) & ~0xFFFFull;
    HANDLE h = CreateFileMappingA(INVALID_HANDLE_VALUE, nullptr, PAGE_EXECUTE_READWRITE, (DWORD)(n >> 32), (DWORD)n, nullptr);
    if (!h) return false;
    if (have) {
        std::vector<u8> t(1 << 16);
        for (u64 at = 0, all = std::min(have, o.memfd_size); at < all; at += t.size()) {
            size_t k = (size_t)std::min<u64>(t.size(), all - at);
            section_copy(o.section, at, t.data(), k, false);
            section_copy(h, at, t.data(), k, true);
        }
        CloseHandle(o.section);
    }
    o.section = h;
    return true;
}
static bool memfd_sys(u64 nr, u64 a0, u64 a1, u64 a2, u64 a3, long long* ret) {
    std::lock_guard<std::mutex> lk(g_fd_mu);
    auto it = g_fds.find((int)a0);
    if (it == g_fds.end() || !it->second.is_memfd) return false;
    FdObj& o = it->second;
    if (nr == 77) { // ftruncate
        if ((i64)a1 < 0) { *ret = -22; return true; }
        if (!memfd_room_locked(o, a1)) { *ret = -12; return true; }
        if (a1 < o.memfd_size) {
            std::vector<u8> zero((size_t)std::min<u64>(std::min(o.memfd_size, section_size(o.section)) - a1, 1 << 20));
            for (u64 at = a1, end = std::min(o.memfd_size, section_size(o.section)); at < end; at += zero.size()) section_copy(o.section, at, zero.data(), (size_t)std::min<u64>(zero.size(), end - at), true);
        }
        o.memfd_size = a1;
        *ret = 0;
        return true;
    }
    bool write = nr == 1 || nr == 18 || nr == 20, vec = nr == 19 || nr == 20, at_pos = nr != 17 && nr != 18;
    u64 one[2] = {a1, a2}, *v = vec ? (u64*)a1 : one, pos = at_pos ? o.memfd_pos : a3, total = 0;
    for (u64 i = 0; i < (vec ? a2 : 1); i++) {
        u64 p = v[i * 2], n = v[i * 2 + 1], at = pos + total;
        if (!write) n = at < o.memfd_size ? std::min(n, o.memfd_size - at) : 0;
        if (!n) continue;
        if (!memfd_room_locked(o, write ? at + n : o.memfd_size)) { *ret = total ? (long long)total : -12; return true; }
        touch_pages(p, n);
        section_copy(o.section, at, (void*)p, (size_t)n, write);
        total += n;
        if (write) o.memfd_size = std::max(o.memfd_size, at + n);
    }
    if (at_pos) o.memfd_pos += total;
    *ret = (long long)total;
    return true;
}

// /proc/self/mem: the process's memory by address. pagemap: nobody but root is told where pages are, so zeros.
static bool mem_sys(u64 nr, u64 a0, u64 a1, u64 a2, u64 a3, long long* ret) {
    std::lock_guard<std::mutex> lk(g_fd_mu);
    auto it = g_fds.find((int)a0);
    if (it == g_fds.end() || !it->second.is_mem) return false;
    FdObj& o = it->second;
    auto done = [&](long long r) { *ret = r; return true; };
    if (nr == 8) { // lseek
        if (a2 > 1) return done(-22);
        o.memfd_pos = a2 ? o.memfd_pos + a1 : a1;
        return done((long long)o.memfd_pos);
    }
    u64 at = nr == 17 || nr == 18 ? a3 : o.memfd_pos, n = 0;
    if (o.guest_path == "/proc/self/pagemap") { if (nr & 1 && nr != 17) return done(-1); memset((void*)a1, 0, (size_t)a2); n = a2; }
    else while (n < a2) { // in pieces, as some of it may not be there
        u64 k = std::min<u64>(a2 - n, 4096 - ((at + n) & 4095));
        SIZE_T got = 0;
        SimpleVma v;
        BOOL ok = nr == 0 || nr == 17 ? ReadProcessMemory(GetCurrentProcess(), (void*)(at + n), (void*)(a1 + n), k, &got) : WriteProcessMemory(GetCurrentProcess(), (void*)(at + n), (void*)(a1 + n), k, &got);
        if (!ok && (nr == 0 || nr == 17) && find_vma(at + n, &v) && v.prot & 1) { memset((void*)(a1 + n), 0, (size_t)k); ok = TRUE; } // no memory yet: zeros
        if (!ok) break;
        n += k;
    }
    if (!n && a2) return done(-5);
    if (nr < 2) o.memfd_pos += n;
    return done((long long)n);
}

// May the program itself write to all of it?
static bool may_write(u64 addr, u64 len) {
    for (u64 at = addr, end = addr + len; at < end;) {
        SimpleVma v;
        if (find_vma(at, &v)) {
            if (!(v.prot & 2)) return false;
            at = v.end;
            continue;
        }
        MEMORY_BASIC_INFORMATION mi; // not on the list: at least there is something
        if (!VirtualQuery((void*)at, &mi, sizeof mi) || mi.State == MEM_FREE) return false;
        at = (at & ~0xFFFull) + 0x1000;
    }
    return true;
}
// Does a system call have an address for its answer where it cannot be put? Those with one of a fixed size, apart from
// those that are asked for all the time. Chromium's processes end if getrlimit() writes to read-only memory.
static bool bad_answer(u64 nr, u64 a0, u64 a1, u64 a2, u64 a3) {
    u64 at = 0, len = 0;
    switch (nr) {
    case 97: at = a1; len = 16; break;             // getrlimit
    case 302: if (a3) { at = a3; len = 16; } break; // prlimit64
    case 63: at = a0; len = 390; break;            // uname
    case 98: at = a1; len = 144; break;            // getrusage
    case 99: at = a0; len = 112; break;            // sysinfo
    case 100: if (a0) { at = a0; len = 32; } break; // times
    case 22: case 293: at = a0; len = 8; break;    // pipe, pipe2
    case 318: at = a0; len = a1; break;            // getrandom
    case 4: case 5: case 6: at = a1; len = 144; break; // stat, fstat, lstat
    case 262: at = a2; len = 144; break;           // newfstatat
    }
    return len && !may_write(at, len);
}

static bool posix_sys(Ctx* c, u64 nr, u64 a0, u64 a1, u64 a2, u64 a3, u64 a4, u64 a5, long long* ret) {
    if (bad_answer(nr, a0, a1, a2, a3)) { *ret = -14; return true; }
    (void)a5;
    struct Iov { u64 base, len; };
    if ((nr <= 1 || nr == 8 || nr == 17 || nr == 18) && mem_sys(nr, a0, a1, a2, a3, ret)) return true;
    if (net_sys(c, nr, a0, a1, a2, a3, a4, a5, ret)) return true;
    if ((nr <= 1 || (nr >= 17 && nr <= 20) || nr == 77) && memfd_sys(nr, a0, a1, a2, a3, ret)) return true;
#define RET(x) do { *ret = (long long)(x); return true; } while (0)
    switch (nr) {
    case 0: case 19: case 1: case 20: case 18: { // read, readv, write, writev, pwrite64
        FdView v;
        if (!fd_view((int)a0, &v)) RET(-9);
        if (v.old && nr == 1) { // pthread_setname_np writes /proc/self/task/<tid>/comm
            std::string path, rest;
            { std::lock_guard<std::mutex> lk(g_fd_mu); FdObj& o = g_fds[(int)a0]; if (o.is_vfile) path = o.guest_path; }
            if (path.size() > 13 && path.compare(path.size() - 13, 13, "/attr/current") == 0) set_label((const char*)a1, (size_t)a2);
            if (written_vfile(path) || (!path.empty() && write_proc_file(path, std::string((const char*)a1, (size_t)std::min<u64>(a2, 64))))) RET(a2);
            TaskRef ref;
            if (!path.empty() && proc_of(path, &rest, &ref) == g_me && rest == "/comm") {
                std::string name((const char*)a1, (size_t)std::min<u64>(a2, 15));
                while (!name.empty() && name.back() == '\n') name.pop_back();
                std::lock_guard<std::mutex> lk(g_threads_mu);
                for (Ctx* t : g_threads) if (t->tid == (ref.thread ? (u64)ref.thread->tid : g_pid)) set_thread_name(t, name.c_str());
                RET(a2);
            }
        }
        if (v.old) return false;
        if (nr == 18) {
            OVERLAPPED ov{};
            ov.Offset = (DWORD)a3; ov.OffsetHigh = (DWORD)(a3 >> 32);
            LARGE_INTEGER zero{}, pos;
            SetFilePointerEx(v.h, zero, &pos, FILE_CURRENT);
            DWORD n = 0;
            touch_pages(a1, a2);
            BOOL ok = WriteFile(v.h, (void*)a1, (DWORD)a2, &n, &ov);
            long long e = ok ? n : win_errno();
            SetFilePointerEx(v.h, pos, nullptr, FILE_BEGIN);
            RET(e);
        }
        bool rd = nr == 0 || nr == 19;
        Iov one{a1, a2};
        Iov* iov = nr < 2 ? &one : (Iov*)a1;
        u64 cnt = nr < 2 ? 1 : a2;
        if (rd && v.dir) RET(-21);
        if (v.net) {
            Bytes d, from;
            if (!rd) {
                for (u64 i = 0; i < cnt; i++) d.insert(d.end(), (u8*)iov[i].base, (u8*)iov[i].base + iov[i].len);
                RET(net_send(c, v.net, v.nonblock, d, 0, {}));
            }
            u64 total = 0, off = 0;
            for (u64 i = 0; i < cnt; i++) total += iov[i].len;
            long long n = net_recv(c, v.net, v.nonblock, total, 0, &d, &from);
            for (u64 i = 0; i < cnt && off < d.size(); i++) {
                u64 k = std::min<u64>(iov[i].len, d.size() - off);
                memcpy((void*)iov[i].base, d.data() + off, k);
                off += k;
            }
            RET(n);
        }
        if (v.fuse) {
            u64 all = 0;
            for (u64 i = 0; i < cnt; i++) all += iov[i].len;
            RET(rd ? fuse_read(c, v.id, v.nonblock, iov[0].base, iov[0].len) : (long long)all);
        }
        if (v.link) RET(rd ? link_read(c, *v.link, v.nonblock, iov[0].base, iov[0].len) : link_write(*v.link, iov[0].base, iov[0].len));
        if (v.input) {
            if (!rd) RET(input_write(*v.input, iov[0].base, iov[0].len));
            for (;;) {
                long long n = input_read(*v.input, iov[0].base, iov[0].len);
                if (n != -11 || v.nonblock) RET(n);
                if (interrupted(c)) RET(-4);
                Sleep(2);
            }
        }
        if (v.drm) { long long n = rd ? drm_read(*v.drm, iov[0].base, iov[0].len) : -22; RET(n); }
        if (v.notify) {
            if (!rd) RET(-9);
            for (;;) {
                long long n = notify_take(*v.notify, iov[0].base, iov[0].len);
                if (n != -11 || v.nonblock) RET(n);
                if (interrupted(c)) RET(-4);
                std::vector<PollItem> one{{(int)a0, 1, 0}};
                poll_round(one, -1);
            }
        }
        if (v.signals) {
            if (!rd) RET(-22);
            for (;;) {
                long long n = signalfd_read(c, *v.signals, iov[0].base, iov[0].len);
                if (n != -11 || v.nonblock) RET(n);
                if (interrupted(c)) RET(-4);
                std::vector<PollItem> one{{(int)a0, 1, 0}};
                poll_round(one, -1);
            }
        }
        if (v.timer) {
            if (!rd || iov[0].len < 8) RET(-22);
            for (;;) {
                {
                    std::lock_guard<std::mutex> lk(v.timer->mu);
                    i64 now = now_us(), &at = v.timer->at;
                    if (at && now >= at) {
                        i64 n = v.timer->every ? 1 + (now - at) / v.timer->every : 1;
                        at = v.timer->every ? at + n * v.timer->every : 0;
                        *(i64*)iov[0].base = n;
                        RET(8);
                    }
                }
                if (v.nonblock) RET(-11);
                if (interrupted(c)) RET(-4);
                std::vector<PollItem> one{{(int)a0, 1, 0}};
                poll_round(one, -1);
            }
        }
        if (v.ev) {
            if (cnt != 1 || iov[0].len < 8) RET(-22);
            u64* val = (u64*)iov[0].base;
            for (;;) {
                {
                    std::unique_lock<std::mutex> lk(v.ev->mu);
                    if (v.ev->moved) { lk.unlock(); return posix_sys(c, nr, a0, a1, a2, a3, a4, a5, ret); } // another process has it, too
                    if (!rd) { v.ev->count += *val; v.ev->waiters.wake(); RET(8); }
                    if (v.ev->count) { *val = v.ev->semaphore ? 1 : v.ev->count; v.ev->count -= *val; RET(8); }
                }
                if (v.nonblock) RET(-11);
                if (interrupted(c)) RET(-4);
                std::vector<PollItem> one{{(int)a0, 1, 0}};
                poll_round(one, -1);
            }
        }
        long long tot = 0;
        for (u64 i = 0; i < cnt; i++) {
            long long r;
            if (v.null) r = rd ? 0 : (long long)iov[i].len;
            else if (v.zero) { if (rd) memset((void*)iov[i].base, 0, iov[i].len); r = (long long)iov[i].len; }
            else if (v.random) { r = rd ? sys(c, 318, iov[i].base, iov[i].len, 0, 0, 0, 0) : (long long)iov[i].len; }
            else r = rd ? read_handle(c, v, iov[i].base, iov[i].len) : write_handle(c, v, iov[i].base, iov[i].len);
            if (r < 0) RET(tot ? tot : r);
            tot += r;
            if (r < (long long)iov[i].len) break;
        }
        RET(tot);
    }
    case 17: { // pread64: ReadFile with an offset also moves the file pointer
        FdView v;
        if (!fd_view((int)a0, &v)) RET(-9);
        if (v.old) {
            std::lock_guard<std::mutex> lk(g_fd_mu);
            FdObj& o = g_fds[(int)a0];
            if (o.is_vfile) {
                if (!a3) refresh_vfile(o);
                size_t n = a3 < o.vdata.size() ? std::min<size_t>((size_t)a2, o.vdata.size() - (size_t)a3) : 0;
                memcpy((void*)a1, o.vdata.data() + (n ? a3 : 0), n);
                RET(n);
            }
        }
        if (v.old || v.null || v.zero) return false;
        if (v.pipe || v.tty) RET(-29);
        touch_pages(a1, a2);
        LARGE_INTEGER zero{}, pos;
        SetFilePointerEx(v.h, zero, &pos, FILE_CURRENT);
        OVERLAPPED ov{};
        ov.Offset = (DWORD)a3; ov.OffsetHigh = (DWORD)(a3 >> 32);
        DWORD n = 0;
        BOOL ok = ReadFile(v.h, (void*)a1, (DWORD)a2, &n, &ov);
        long long r = ok ? n : (GetLastError() == ERROR_HANDLE_EOF ? 0 : win_errno());
        SetFilePointerEx(v.h, pos, nullptr, FILE_BEGIN);
        RET(r);
    }
    case 2: RET(do_open(-100, (const char*)a0, a1, a2));
    case 85: RET(do_open(-100, (const char*)a0, 01101, a1)); // creat
    case 257: RET(do_open((int)a0, (const char*)a1, a2, a3));
    case 3: {
        bool driver;
        {
            std::lock_guard<std::mutex> lk(g_fd_mu);
            auto it = g_fds.find((int)a0);
            if (it == g_fds.end()) RET(-9);
            driver = it->second.binder != nullptr;
            close_obj(it->second);
            g_fds.erase(it);
            forget_epoll_locked((int)a0);
        }
        if (driver) binder_flush();
        RET(0);
    }
    case 436: { // close_range
        std::lock_guard<std::mutex> lk(g_fd_mu);
        for (auto it = g_fds.begin(); it != g_fds.end();) {
            if ((u64)it->first < a0 || (u64)it->first > a1) { ++it; continue; }
            if (a2 & 4) { it->second.cloexec = true; ++it; continue; }
            close_obj(it->second);
            forget_epoll_locked(it->first);
            it = g_fds.erase(it);
        }
        RET(0);
    }
    case 4: RET(file_stat(-100, (const char*)a0, 0, (LinuxStat64*)a1));
    case 5: RET(file_stat((int)a0, "", 0x1000, (LinuxStat64*)a1));
    case 6: RET(file_stat(-100, (const char*)a0, 0x100, (LinuxStat64*)a1));
    case 262: RET(file_stat((int)a0, (const char*)a1, a3, (LinuxStat64*)a2));
    case 332: { // statx
        LinuxStat64 st;
        if (long long e = file_stat((int)a0, (const char*)a1, a2, &st)) RET(e);
        u8* x = (u8*)a4;
        memset(x, 0, 256);
        *(u32*)(x + 0) = 0x7FF; *(u32*)(x + 4) = 4096;
        *(u32*)(x + 16) = (u32)st.st_nlink; *(u16*)(x + 28) = (u16)st.st_mode;
        *(u64*)(x + 32) = st.st_ino; *(u64*)(x + 40) = (u64)st.st_size; *(u64*)(x + 48) = (u64)st.st_blocks;
        const i64 t[4][2] = {{st.st_atime, st.st_atime_nsec}, {st.st_mtime, st.st_mtime_nsec}, {st.st_ctime, st.st_ctime_nsec}, {st.st_mtime, st.st_mtime_nsec}};
        for (int i = 0; i < 4; i++) { // atime, btime, ctime, mtime
            *(i64*)(x + 64 + i * 16) = t[i][0]; *(u32*)(x + 72 + i * 16) = (u32)t[i][1];
        }
        *(u32*)(x + 128) = (u32)(st.st_rdev >> 8); *(u32*)(x + 132) = (u32)(st.st_rdev & 0xFF);
        *(u32*)(x + 140) = 1;
        RET(0);
    }
    case 21: case 269: case 439: { // access, faccessat
        LinuxStat64 st;
        if (long long e = nr == 21 ? file_stat(-100, (const char*)a0, 0, &st) : file_stat((int)a0, (const char*)a1, 0, &st)) RET(e);
        int mode = (int)(nr == 21 ? a1 : a2);
        if ((mode & 2) && is_android() && g_cred.uid[1]) { // an app checks that nobody could have changed its code
            std::string gp;
            at_path(nr == 21 ? -100 : (int)a0, (const char*)(nr == 21 ? a0 : a1), true, &gp);
            for (const char* d : {"/system/", "/system_ext/", "/product/", "/vendor/", "/apex/"}) if (gp.compare(0, strlen(d), d) == 0) RET(-30);
            if (g_cred.uid[1] != 1000 && gp.compare(0, 10, "/data/app/") == 0) RET(-13);
        }
        if ((mode & 4) && is_app()) {
            std::string gp;
            at_path(nr == 21 ? -100 : (int)a0, (const char*)(nr == 21 ? a0 : a1), true, &gp);
            if (long long e = app_denied(gp, (st.st_mode & 0170000) == 0040000 ? LIST : READ)) RET(e);
        }
        RET((mode & 1) && !(st.st_mode & 0111) ? -13 : 0); // root may read and write anything
    }
    case 16: { // ioctl
        FdView v;
        if (!fd_view((int)a0, &v)) RET(-9);
        if ((a1 >> 8 & 0xFF) == 0x77) { // ashmem, which memfds understand on Android's kernels, too
            std::lock_guard<std::mutex> lk(g_fd_mu);
            FdObj& o = g_fds[(int)a0];
            if (!o.is_memfd) RET(-25);
            switch (a1 & 0xFF) {
            case 1: o.guest_path = "/dev/ashmem/" + std::string((const char*)a2, strnlen((const char*)a2, 255)); RET(0);
            case 2: strncpy((char*)a2, o.guest_path.c_str(), 255); RET(0);
            case 3: o.memfd_size = a2; RET(0);
            case 4: RET(o.memfd_size);
            case 5: if (~memfd_may(o.id) & (u32)a2 & 7) RET(-22); seal_memfd(o.id, 0, ~(u32)a2 & 7); RET(0); // only ever less
            case 6: RET(memfd_may(o.id));
            }
            RET(0); // pinning
        }
        if (v.fence) RET(fence_ioctl(v.id, (u32)a1, a2));
        if (v.drm) RET(drm_ioctl(*v.drm, (u32)a1, a2));
        if (v.input) RET(input_ioctl(*v.input, (u32)a1, a2));
        if (v.snd) { long long e = sound_ioctl(c, *v.snd, v.nonblock, (u32)a1, a2); if (e && getenv("X86DBT_MISSING")) fprintf(stderr, "[dbt] sound: %llx -> %lld\n", (unsigned long long)a1, e); RET(e); }
        if (a1 == 0x40086200 || a1 == 0x40046201 || a1 == 0x40086201) RET(0); // DMA_BUF_IOCTL_SYNC, DMA_BUF_SET_NAME
        if (v.null && a1 == 0xC0184800) RET(dma_heap_ioctl((int)a0, a2));
        if (v.binder) RET(binder_ioctl(c, *v.binder, v.nonblock, (u32)a1, a2));
        if (a1 == 0x541B && v.notify) { *(u32*)a2 = notify_bytes(*v.notify); RET(0); }
        if (a1 == 0x541B && v.pipe) { DWORD n = 0; PeekNamedPipe(v.h, nullptr, 0, nullptr, &n, nullptr); *(u32*)a2 = n; RET(0); }
        if (a1 == 0x5421) { // FIONBIO
            std::lock_guard<std::mutex> lk(g_fd_mu);
            g_fds[(int)a0].nonblock = *(i32*)a2 != 0;
            RET(0);
        }
        if (v.link && a1 == 0x5801) RET(app_present((i32*)a2));
        if (v.fuse && (u32)a1 == 0x8004E500) { // FUSE_DEV_IOC_CLONE: another descriptor for the same mount
            std::lock_guard<std::mutex> lk(g_fd_mu);
            auto it = g_fds.find((int)*(u32*)a2);
            if (it == g_fds.end() || !it->second.is_fuse) RET(-22);
            g_fds[(int)a0].id = it->second.id;
            RET(0);
        }
        if (v.net && v.net->family >= PTY_FAMILY) RET(pty_ioctl_guest(v.net, (u32)a1, a2));
        if (v.net && a1 >= 0x8910 && a1 <= 0x8933) RET(is_android() ? interface_ioctl((u32)a1, a2) : -25);
        if (v.net && a1 == 0x541B) {
            long long n = net_call({N_AVAIL, v.net->id}).ret;
            if (n >= 0) *(i32*)a2 = (i32)n;
            RET(n < 0 ? n : 0);
        }
        // Project numbers for quotas, and flags for files to inherit them. vold makes the directories of the apps on the
        // shared storage, and gives up without. There are no quotas: nobody asks for the numbers again.
        if (is_android() && (v.dir || (v.h != INVALID_HANDLE_VALUE && !v.tty && !v.pipe && !v.old)))
            switch ((u32)a1) {
            case 0x801C581F: touch_pages(a2, 28); memset((void*)a2, 0, 28); RET(0); // FS_IOC_FSGETXATTR
            case 0x80086601: *(u32*)a2 = 0; RET(0);                                 // FS_IOC_GETFLAGS
            case 0x401C5820: case 0x40086602: RET(0);                               // FSSETXATTR, SETFLAGS
            }
        if (!v.tty) RET(-25);
        switch (a1) {
        case 0x5401: memcpy((void*)a2, g_sh->termios, 36); RET(0);
        case 0x5402: case 0x5403: case 0x5404: 
            memcpy(g_sh->termios, (void*)a2, 36);
            apply_termios();
            if (a1 == 0x5404) { // TCSETSF drops unread input
                TtyBuf b;
                b.clear();
                FlushConsoleInputBuffer(g_con_in);
            }
            RET(0);
        case 0x540F: *(i32*)a2 = g_sh->fg_pgid; RET(0);
        case 0x5410: g_sh->fg_pgid = *(i32*)a2; RET(0);
        case 0x5413: { // TIOCGWINSZ
            CONSOLE_SCREEN_BUFFER_INFO bi{};
            u16* w = (u16*)a2;
            w[0] = 24; w[1] = 80; w[2] = w[3] = 0;
            if (GetConsoleScreenBufferInfo(g_con_out, &bi)) {
                w[0] = (u16)(bi.srWindow.Bottom - bi.srWindow.Top + 1);
                w[1] = (u16)(bi.srWindow.Right - bi.srWindow.Left + 1);
            }
            RET(0);
        }
        case 0x5414: RET(0);
        }
        RET(-25);
    }
    case 22: case 293: { // pipe, pipe2
        if (nr == 293 && (a1 & 0xffffffff & ~02044000ull)) RET(-22);
        // Not CreatePipe: it opens pipes relative to a handle that a cloned process lacks.
        static std::atomic<u32> serial{0};
        SECURITY_ATTRIBUTES sa{sizeof sa, nullptr, TRUE};
        std::string name = "\\\\.\\pipe\\x86dbt-" + std::to_string(GetCurrentProcessId()) + "-" + std::to_string(serial++);
        FdObj r, w;
        r.h = CreateNamedPipeA(name.c_str(), PIPE_ACCESS_INBOUND | FILE_FLAG_FIRST_PIPE_INSTANCE | FILE_FLAG_OVERLAPPED,
                               PIPE_TYPE_BYTE | PIPE_WAIT | PIPE_REJECT_REMOTE_CLIENTS, 1, 65536, 65536, 0, &sa);
        if (r.h == INVALID_HANDLE_VALUE) RET(-24);
        w.h = CreateFileA(name.c_str(), GENERIC_WRITE | FILE_READ_ATTRIBUTES, 0, &sa, OPEN_EXISTING, FILE_FLAG_OVERLAPPED, nullptr);
        if (w.h == INVALID_HANDLE_VALUE) { CloseHandle(r.h); RET(-24); }
        r.is_pipe = w.is_pipe = true;
        r.id = w.id = new_shared_key();
        r.guest_path = w.guest_path = "pipe:[1]";
        w.acc = 1;
        u64 fl = nr == 293 ? a1 : 0;
        r.cloexec = w.cloexec = (fl & 02000000) != 0;
        r.nonblock = w.nonblock = (fl & 04000) != 0;
        std::lock_guard<std::mutex> lk(g_fd_mu);
        ((i32*)a0)[0] = alloc_fd_locked(std::move(r));
        ((i32*)a0)[1] = alloc_fd_locked(std::move(w));
        RET(0);
    }
    case 32: case 33: case 292: { // dup, dup2, dup3
        if (nr == 292 && (a2 & 0xffffffff & ~02000000ull)) RET(-22);
        std::lock_guard<std::mutex> lk(g_fd_mu);
        auto it = g_fds.find((int)a0);
        if (it == g_fds.end()) RET(-9);
        int dst = (int)a1;
        if (nr != 32 && dst == (int)a0) RET(nr == 33 ? dst : -22);
        FdObj n = dup_obj(it->second);
        if (nr == 32) RET(alloc_fd_locked(std::move(n)));
        n.cloexec = nr == 292 && (a2 & 02000000);
        auto old = g_fds.find(dst);
        if (old != g_fds.end()) { close_obj(old->second); forget_epoll_locked(dst); }
        g_fds[dst] = std::move(n);
        RET(dst);
    }
    case 72: { // fcntl
        if ((a1 == 6 || a1 == 7 || a1 == 37 || a1 == 38) && is_android()) {
            std::lock_guard<std::mutex> lk(g_fd_mu);
            auto it = g_fds.find((int)a0);
            if (it != g_fds.end() && it->second.bpf) RET(bpf_lock(it->second, *(short*)a2) ? 0 : -11);
        }
        if ((a1 >= 5 && a1 <= 7) || (a1 >= 36 && a1 <= 38)) RET(do_fcntl_lock(c, (int)a0, a1, a2));
        std::lock_guard<std::mutex> lk(g_fd_mu);
        auto it = g_fds.find((int)a0);
        if (it == g_fds.end()) RET(-9);
        FdObj& o = it->second;
        switch (a1) {
        case 0: case 1030: { FdObj n = dup_obj(o); n.cloexec = a1 == 1030; RET(alloc_fd_locked(std::move(n), (int)a2)); }
        case 1: RET(o.cloexec ? 1 : 0);
        case 2: o.cloexec = (a2 & 1) != 0; RET(0);
        case 3: RET((o.is_tty ? 2 : o.acc) | (o.append ? 02000 : 0) | (o.nonblock ? 04000 : 0));
        case 4: o.append = (a2 & 02000) != 0; o.nonblock = (a2 & 04000) != 0; RET(0);
        case 1032: RET(65536);
        case 1033: // F_ADD_SEALS
            if (!o.is_memfd) RET(-22);
            if (memfd_seals(o.id) & 1) RET(-1); // F_SEAL_SEAL
            seal_memfd(o.id, (u32)a2);
            RET(0);
        case 1034: RET(o.is_memfd ? memfd_seals(o.id) : -22);
        }
        RET(0);
    }
    case 73: RET(do_flock(c, (int)a0, (int)a1));
    case 74: case 75: case 162: case 306: case 221: case 187: case 277: RET(0); // fsync, fdatasync, sync, syncfs, fadvise, readahead
    case 76: case 77: { // truncate, ftruncate
        HANDLE h;
        bool own = nr == 76;
        if (own) {
            std::string gp;
            if (long long e = at_path(-100, (const char*)a0, true, &gp)) RET(e);
            h = CreateFileA(guest_to_host(gp).c_str(), GENERIC_WRITE, 7, nullptr, OPEN_EXISTING, 0, nullptr);
            if (h == INVALID_HANDLE_VALUE) RET(win_errno());
        } else {
            FdView v;
            if (!fd_view((int)a0, &v)) RET(-9);
            if (v.old) return false;
            h = v.h;
        }
        long long r = set_file_size(h, a1);
        if (own) CloseHandle(h);
        RET(r);
    }
    case 326: RET(-22); // copy_file_range: callers fall back to plain writes
    case 40: RET(copy_between(c, (int)a1, a2, (int)a0, 0, a3, false)); // sendfile(out, in, offset, n)
    case 275: RET(copy_between(c, (int)a0, a1, (int)a2, a3, a4, (a5 & 2) != 0)); // splice(in, offset, out, offset, n, flags)
    case 285: { // fallocate
        FdView v;
        if (!fd_view((int)a0, &v)) RET(-9);
        LARGE_INTEGER sz;
        if ((a1 & ~1ull) || v.old || v.pipe || v.tty || !GetFileSizeEx(v.h, &sz)) RET(-95);
        if ((a1 & 1) || sz.QuadPart >= (LONGLONG)(a2 + a3)) RET(0);
        sz.QuadPart = (LONGLONG)(a2 + a3);
        RET(SetFileInformationByHandle(v.h, FileEndOfFileInfo, &sz, sizeof sz) ? 0 : win_errno());
    }
    case 80: case 81: { // chdir, fchdir
        std::string gp;
        if (nr == 80) { if (long long e = at_path(-100, (const char*)a0, true, &gp)) RET(e); }
        else {
            std::lock_guard<std::mutex> lk(g_fd_mu);
            auto it = g_fds.find((int)a0);
            if (it == g_fds.end()) RET(-9);
            gp = it->second.guest_path;
        }
        DWORD a = GetFileAttributesA(guest_to_host(gp).c_str());
        if (a == INVALID_FILE_ATTRIBUTES) RET(-2);
        if (!(a & FILE_ATTRIBUTE_DIRECTORY)) RET(-20);
        g_cwd = gp;
        RET(0);
    }
    case 82: case 264: case 316: { // rename, renameat, renameat2
        std::string f, t;
        if (long long e = nr == 82 ? at_path(-100, (const char*)a0, false, &f) : at_path((int)a0, (const char*)a1, false, &f)) RET(e);
        if (long long e = nr == 82 ? at_path(-100, (const char*)a1, false, &t) : at_path((int)a2, (const char*)a3, false, &t)) RET(e);
        if (nr == 316 && (a4 & 1) && path_exists(t)) RET(-17); // RENAME_NOREPLACE
        if (nr == 316 && (a4 & ~1ull)) RET(-22);
        RET(rename_path(f, t));
    }
    case 133: case 259: { // mknod, mknodat
        std::string gp;
        if (long long e = nr == 133 ? at_path(-100, (const char*)a0, false, &gp) : at_path((int)a0, (const char*)a1, false, &gp)) RET(e);
        u32 mode = (u32)(nr == 133 ? a1 : a2), type = mode & 0170000;
        if (g_symlinks.has(gp) || path_exists(gp)) RET(-17);
        if (type == 0020000 || type == 0060000) RET(-1); // devices
        if (type && type != 0100000 && type != 0010000 && type != 0140000) RET(-22);
        HANDLE h = CreateFileA(guest_to_host(gp).c_str(), GENERIC_READ | GENERIC_WRITE, 7, nullptr, CREATE_NEW, type == 0010000 ? FILE_ATTRIBUTE_SYSTEM : FILE_ATTRIBUTE_NORMAL, nullptr);
        if (h == INVALID_HANDLE_VALUE) RET(win_errno());
        set_mode_new(h, (type ? type : 0100000) | (mode & 07777 & ~g_umask));
        CloseHandle(h);
        RET(0);
    }
    case 83: case 258: { // mkdir, mkdirat
        std::string gp;
        if (long long e = nr == 83 ? at_path(-100, (const char*)a0, false, &gp) : at_path((int)a0, (const char*)a1, false, &gp)) RET(e);
        if (g_symlinks.has(gp)) RET(-17);
        std::string hp = guest_to_host(gp);
        if (!CreateDirectoryA(hp.c_str(), nullptr)) RET(win_errno() == -17 && under_tmpfs(gp) ? 0 : win_errno());
        set_up_new_dir(hp, (u32)(nr == 83 ? a1 : a2) & 07777 & ~g_umask);
        RET(0);
    }
    case 84: case 87: case 263: { // rmdir, unlink, unlinkat
        std::string gp;
        if (long long e = nr == 263 ? at_path((int)a0, (const char*)a1, false, &gp) : at_path(-100, (const char*)a0, false, &gp)) RET(e);
        bool dir = nr == 84 || (nr == 263 && (a2 & 0x200));
        if (g_symlinks.has(gp)) {
            if (dir) RET(-20);
            LinkEdit().del(gp);
            RET(0);
        }
        std::string hp = guest_to_host(gp);
        DWORD a = GetFileAttributesA(hp.c_str());
        if (a == INVALID_FILE_ATTRIBUTES) RET(win_errno());
        bool is_dir = (a & FILE_ATTRIBUTE_DIRECTORY) != 0;
        if (dir != is_dir) RET(dir ? -20 : -21);
        if (dir && has_links_below(gp)) RET(-39);
        RET((dir ? RemoveDirectoryA(hp.c_str()) : DeleteFileA(hp.c_str())) ? 0 : win_errno());
    }
    case 86: case 265: { // link, linkat
        std::string f, t;
        if (long long e = nr == 86 ? at_path(-100, (const char*)a0, false, &f) : at_path((int)a0, (const char*)a1, (a4 & 0x400) != 0, &f)) RET(e);
        if (long long e = nr == 86 ? at_path(-100, (const char*)a1, false, &t) : at_path((int)a2, (const char*)a3, false, &t)) RET(e);
        if (path_exists(t)) RET(-17);
        if (nr == 265 && a1) { // a file that is open, see O_TMPFILE
            std::string p((const char*)a1), self = "/proc/" + std::to_string(g_pid) + "/fd/";
            int fd = p.empty() && (a4 & 0x1000) ? (int)a0 : p.rfind("/proc/self/fd/", 0) == 0 ? atoi(p.c_str() + 14) : p.rfind(self, 0) == 0 ? atoi(p.c_str() + self.size()) : -1;
            std::lock_guard<std::mutex> lk(g_fd_mu);
            if (auto it = g_fds.find(fd); it != g_fds.end()) f = it->second.guest_path;
        }
        if (std::string target; g_symlinks.get(f, &target)) { // another name for a symlink: a copy does
            LinkEdit().set(t, target);
            RET(0);
        }
        RET(CreateHardLinkA(guest_to_host(t).c_str(), guest_to_host(f).c_str(), nullptr) ? 0 : win_errno());
    }
    case 88: case 266: { // symlink, symlinkat
        std::string gp, target = (const char*)a0;
        if (long long e = nr == 88 ? at_path(-100, (const char*)a1, false, &gp) : at_path((int)a1, (const char*)a2, false, &gp)) RET(e);
        if (target.empty()) RET(-2);
        LinkEdit le;
        if (path_exists(gp)) { std::string old; RET(under_tmpfs(gp) && g_symlinks.get(gp, &old) && old == target ? 0 : -17); }
        size_t up = gp.rfind('/');
        if (up && GetFileAttributesA(guest_to_host(gp.substr(0, up)).c_str()) == INVALID_FILE_ATTRIBUTES) RET(-2);
        le.set(gp, target);
        RET(0);
    }
    case 137: case 138: RET(fs_stat(nr == 137, a0, (u64*)a1)); // statfs, fstatfs
    case 89: case 267: { // readlink, readlinkat
        u64 path = nr == 89 ? a0 : a1, buf = nr == 89 ? a1 : a2, len = nr == 89 ? a2 : a3;
        std::string gp, target;
        if (long long e = at_path(nr == 89 ? -100 : (int)a0, (const char*)path, false, &gp)) RET(e);
        if (is_app()) if (long long e = app_denied(gp, SEE)) RET(e);
        std::string self = "/proc/" + std::to_string(g_pid) + "/";
        if (gp.compare(0, self.size(), self) == 0) gp = "/proc/self/" + gp.substr(self.size());
        if (gp == "/proc/self") target = std::to_string(g_pid);
        else if (gp == "/proc/thread-self") target = std::to_string(g_pid) + "/task/" + std::to_string(c->tid);
        else if (gp == "/proc/net") target = "self/net";
        else if (gp == "/proc/mounts") target = "self/mounts";
        else if (gp == "/proc/self/exe") target = g_exe_guest_path;
        else if (std::string rest; proc_of(gp, &rest) && proc_link(proc_of(gp, &rest), rest, &target)) {}
        else if (gp.rfind("/proc/self/fd/", 0) == 0) {
            std::lock_guard<std::mutex> lk(g_fd_mu);
            auto it = g_fds.find(atoi(gp.c_str() + 14));
            if (it == g_fds.end()) RET(-2);
            target = it->second.is_tty ? "/dev/tty" : it->second.guest_path;
        } else {
            if (!g_symlinks.get(gp, &target)) RET(path_exists(gp) ? -22 : -2);
        }
        size_t n = std::min<size_t>(target.size(), len);
        memcpy((void*)buf, target.data(), n);
        RET(n);
    }
    case 90: RET(do_chmod(-100, (const char*)a0, true, (u32)a1)); // chmod
    case 91: RET(do_chmod((int)a0, nullptr, true, (u32)a1));      // fchmod
    case 268: case 452: RET(do_chmod((int)a0, (const char*)a1, nr == 268 || !(a3 & 0x100), (u32)a2)); // fchmodat, fchmodat2
    case 92: case 94: case 260: { // chown, lchown, fchownat
        bool at = nr >= 260;
        if (u32 id = pinned_bpf(at ? (int)a0 : -100, (const char*)(at ? a1 : a0))) {
            u32 u = (u32)(at ? a2 : a1), g = (u32)(at ? a3 : a2);
            if (u != ~0u) g_sh->bpf[id].uid = u;
            if (g != ~0u) g_sh->bpf[id].gid = g;
        }
        RET(do_chown(at ? (int)a0 : -100, (const char*)(at ? a1 : a0), at ? !(a4 & 0x100) : nr == 92, (u32)(at ? a2 : a1), (u32)(at ? a3 : a2)));
    }
    case 93: { FdView v; RET(fd_view((int)a0, &v) ? do_chown((int)a0, nullptr, true, (u32)a1, (u32)a2) : -9); } // fchown
    case 280: { // utimensat
        HANDLE h;
        bool link;
        if (long long e = open_meta((int)a0, (const char*)a1, !(a3 & 0x100), FILE_WRITE_ATTRIBUTES, &h, &link)) RET(e);
        if (link) RET(0);
        FILETIME now, ft[2];
        GetSystemTimeAsFileTime(&now);
        FILETIME* use[2] = {&ft[0], &ft[1]};
        for (int i = 0; i < 2; i++) {
            i64 ns = a2 ? ((i64*)a2)[i * 2 + 1] : 0x3FFFFFFF;
            if (ns == 0x3FFFFFFF) ft[i] = now;         // UTIME_NOW
            else if (ns == 0x3FFFFFFE) use[i] = nullptr; // UTIME_OMIT
            else { u64 t = unix_to_ft(((i64*)a2)[i * 2], ns); ft[i] = {(DWORD)t, (DWORD)(t >> 32)}; }
        }
        SetFileTime(h, nullptr, use[0], use[1]);
        CloseHandle(h);
        RET(0);
    }
    case 321: RET(is_android() ? bpf_call((u32)a0, a1, (u32)a2) : -1);
    case 188: case 189: case 190: // setxattr; Android labels its files for SELinux, which never looks at them here
        if (is_android() && (!strncmp((const char*)a1, "security.", 9) || !strncmp((const char*)a1, "system.posix_acl_", 17))) RET(0);
        RET(do_xattr(nr, a0, a1, a2, a3, a4));
    case 194: case 195: case 196: case 197: case 198: case 199: RET(do_xattr(nr, a0, a1, a2, a3, a4)); // listxattr, removexattr
    case 191: case 192: case 193: { // getxattr
        std::string label = "u:object_r:unlabeled:s0", gp;
        if (!is_android() || strcmp((const char*)a1, "security.selinux")) RET(do_xattr(nr, a0, a1, a2, a3, a4));
        if (nr != 193 && !at_path(-100, (const char*)a0, true, &gp) && gp.compare(0, 11, "/sys/fs/bpf") == 0) // labelled by directory
            label = "u:object_r:fs_bpf" + (gp.size() > 12 ? "_" + gp.substr(12, gp.find('/', 12) - 12) : "") + ":s0";
        if (gp == CLATD) label = "u:object_r:clatd_exec:s0";
        else if (gp.compare(0, 6, "/apex/") == 0 || gp.compare(0, 8, "/system/") == 0) label = "u:object_r:system_file:s0";
        if (a3 && a3 <= label.size()) RET(-34);
        if (a3) memcpy((void*)a2, label.c_str(), label.size() + 1);
        RET(label.size() + 1);
    }
    case 95: { u32 old = g_umask; g_umask = (u32)a0 & 0777; RET(old); }
    case 217: { // getdents64: entries carry their d_type in front
        std::lock_guard<std::mutex> lk(g_fd_mu);
        auto it = g_fds.find((int)a0);
        if (it == g_fds.end()) RET(-9);
        FdObj& o = it->second;
        if (!o.is_dir) RET(-20);
        u8* out = (u8*)a1;
        size_t pos = 0;
        for (; o.dir_pos < o.dir_entries.size(); o.dir_pos++) {
            const std::string& e = o.dir_entries[o.dir_pos];
            size_t len = e.size() - 1, rec = (19 + len + 1 + 7) & ~7ull;
            if (pos + rec > a2) { if (!pos) RET(-22); break; }
            *(u64*)(out + pos) = fnv1a(o.guest_path + e);
            *(i64*)(out + pos + 8) = (i64)o.dir_pos + 1;
            *(u16*)(out + pos + 16) = (u16)rec;
            out[pos + 18] = (u8)e[0];
            memcpy(out + pos + 19, e.c_str() + 1, len + 1);
            pos += rec;
        }
        RET(pos);
    }
    case 8: { // lseek
        std::lock_guard<std::mutex> lk(g_fd_mu);
        auto it = g_fds.find((int)a0);
        if (it == g_fds.end()) RET(-9);
        FdObj& o = it->second;
        if (o.is_dir) { if (a2 == 0) { if (!a1) o.dir_entries = list_dir(o.guest_path); o.dir_pos = (size_t)a1; } RET(o.dir_pos); }
        if (o.is_pipe || o.is_tty) RET(-29);
        if (o.is_vfile && a2 == 0 && a1 == 0) refresh_vfile(o); // top keeps /proc/stat open and starts over
        if (o.is_vfile) { if (a2 == 0) o.vpos = std::min<size_t>((size_t)a1, o.vdata.size()); RET(o.vpos); }
        if (o.is_devnull || o.is_zero || o.is_random) RET(0);
        if (o.is_memfd) return false;
        if (a2 > 2) RET(-22); // SEEK_DATA / SEEK_HOLE
        if (GetFileType(o.h) != FILE_TYPE_DISK) RET(-29);
        LARGE_INTEGER d, p;
        d.QuadPart = (LONGLONG)a1;
        RET(SetFilePointerEx(o.h, d, &p, (DWORD)a2) ? p.QuadPart : -22);
    }

    case 12: { // brk
        std::lock_guard<std::mutex> lk(g_vm_mu);
        if (!g_brk_base) {
            g_brk_base = (u64)VirtualAlloc((void*)0x0000555580000000ull, 256 << 20, MEM_RESERVE, PAGE_NOACCESS);
            if (!g_brk_base) RET(-12);
            g_brk_cur = g_brk_base;
        }
        if (a0 < g_brk_base || a0 > g_brk_base + (256 << 20)) RET(g_brk_cur);
        u64 from = (g_brk_cur + 0xFFF) & ~0xFFFull, to = (a0 + 0xFFF) & ~0xFFFull;
        if (to > from && !VirtualAlloc((void*)from, to - from, MEM_COMMIT, PAGE_READWRITE)) RET(g_brk_cur);
        if (a0 < g_brk_cur) memset((void*)a0, 0, g_brk_cur - a0); // growing again must show zeros
        g_brk_cur = a0;
        RET(g_brk_cur);
    }

    case 57: case 58: RET(do_fork(c, 0, 0, 0, 0, 0)); // fork, vfork
    case 56:
        if (a0 & 0x00010000) return false; // CLONE_THREAD
        RET(do_fork(c, a0, a1, a2, a3, a4));
    case 222: case 223: case 224: case 225: case 226: return timer_sys(c, nr, a0, a1, a2, a3, ret);
    case 164: RET(a0 || g_cred.uid[1] ? -1 : 0); // settimeofday: the time is that of Windows, a time zone is nothing here
    case 27: { // mincore: what is committed is in memory
        if (a0 & 0xFFF) RET(-22);
        for (u64 at = a0, end = a0 + a1; at < end;) {
            MEMORY_BASIC_INFORMATION mi;
            if (!VirtualQuery((void*)at, &mi, sizeof mi) || mi.State == MEM_FREE) RET(-12);
            u64 to = std::min<u64>(end, (u64)mi.BaseAddress + mi.RegionSize);
            for (; at < to; at += 4096) ((u8*)a2)[(at - a0) >> 12] = mi.State == MEM_COMMIT;
        }
        RET(0);
    }
    case 434: { // pidfd_open
        ProcSlot* p = find_proc((int)a0);
        if (!p) RET(-3);
        FdObj o;
        o.pidfd = (int)a0;
        o.guest_path = "anon_inode:[pidfd]";
        o.cloexec = true;
        o.nonblock = (a1 & 04000) != 0;
        std::lock_guard<std::mutex> lk(g_fd_mu);
        RET(alloc_fd_locked(std::move(o)));
    }
    case 424: case 448: { // pidfd_send_signal; process_mrelease: its memory goes with it
        FdView v;
        if (!fd_view((int)a0, &v)) RET(-9);
        if (!v.pidfd) RET(-9);
        RET(nr == 448 ? 0 : do_kill(v.pidfd, (int)a1));
    }
    case 310: case 311: { // process_vm_readv, process_vm_writev(pid, local, n, remote, n, flags)
        ProcSlot* p = find_proc((int)a0);
        if (!p || p->state != 1) RET(-3);
        if (a5) RET(-22);
        if (g_cred.uid[1] && p->uid[0] != g_cred.uid[1]) RET(-1);
        bool self = p == g_me;
        HANDLE h = self ? GetCurrentProcess() : OpenProcess(PROCESS_VM_READ | PROCESS_VM_WRITE | PROCESS_VM_OPERATION, FALSE, p->winpid);
        if (!h) RET(-1);
        auto* l = (Iov*)a1; auto* r = (Iov*)a3;
        u64 li = 0, ri = 0, lo = 0, ro = 0, n = 0;
        while (li < a2 && ri < a4) {
            if (lo == l[li].len) { li++; lo = 0; continue; }
            if (ro == r[ri].len) { ri++; ro = 0; continue; }
            u64 at = r[ri].base + ro, k = std::min<u64>({l[li].len - lo, r[ri].len - ro, 4096 - (at & 4095)}); // some of the other's pages may not be there
            SIZE_T got = 0;
            SimpleVma v;
            BOOL ok = nr == 310 ? ReadProcessMemory(h, (void*)at, (void*)(l[li].base + lo), k, &got) : WriteProcessMemory(h, (void*)at, (void*)(l[li].base + lo), k, &got);
            if (!ok && nr == 310 && self && find_vma(at, &v) && v.prot & 1) { memset((void*)(l[li].base + lo), 0, (size_t)k); ok = TRUE; } // no memory yet: zeros
            if (!ok) break;
            lo += k; ro += k; n += k;
        }
        if (!self) CloseHandle(h);
        RET(n || li >= a2 || ri >= a4 ? (long long)n : -14);
    }
    case 435: RET(-38); // clone3: callers fall back to clone
    case 59: RET(do_execve(c, (const char*)a0, (char**)a1, (char**)a2));
    case 61: RET(do_wait4(c, (int)a0, (u32*)a1, a2, a3));
    case 247: { // waitid(P_ALL 0, P_PID 1, P_PGID 2; id, siginfo, options, rusage)
        if (a0 > 3) RET(-22);
        FdView v;
        if (a0 == 3 && (!fd_view((int)a1, &v) || !v.pidfd)) RET(-9); // P_PIDFD
        u32 st = 0;
        int want = a0 == 3 ? v.pidfd : a0 == 0 ? -1 : a0 == 1 ? (int)a1 : a1 ? -(int)a1 : 0;
        long long pid = do_wait4(c, want, &st, a3 & 11, a4, (a3 & 0x01000000) != 0);
        if (pid < 0) RET(pid);
        if (i32* si = (i32*)a2) {
            memset(si, 0, 128);
            if (pid) {
                int sig = st & 0x7F;
                si[0] = 17;
                si[2] = st == 0xFFFF ? 6 : sig == 0x7F ? 5 : sig ? 2 : 1; // CLD_CONTINUED, STOPPED, KILLED, EXITED
                si[4] = (i32)pid;
                si[6] = st == 0xFFFF ? 18 : sig == 0x7F || !sig ? st >> 8 & 0xFF : sig;
            }
        }
        RET(0);
    }
    case 60: // exit ends the thread; the process lives until the last one is gone
        if (c != g_main_ctx) leave_thread(c);
        for (;;) {
            if (must_leave(c)) leave_thread(c);
            // Signals go to the others, but stopping the process is still this thread's job.
            u64 stops = 0;
            for (int s = 19; s <= 22; s++) if (!g_sigactions[s].handler) stops |= 1ull << (s - 1);
            c->sigmask = ~stops;
            interrupted(c);
            { std::lock_guard<std::mutex> lk(g_threads_mu); if (g_threads.size() == 1) break; }
            if (c->clear_child_tid) { *(volatile u32*)c->clear_child_tid = 0; WakeByAddressAll((void*)c->clear_child_tid); c->clear_child_tid = 0; }
            WaitForSingleObject(c->wake_ev, 20);
        }
        [[fallthrough]];
    case 231:
        if (getenv("X86DBT_EXIT") && is_android()) {
            std::string way; // the libraries on the stack
            SimpleVma v;
            u64* sp = (u64*)c->gpr[4];
            u64 top = find_vma(c->gpr[4], &v) ? v.end : STACK_TOP;
            for (int i = 0; i < 400 && (u64)(sp + i) < top && way.size() < 500; i++) if (sp[i] >> 40 && find_vma(sp[i], &v) && v.prot & 4) { char b[160]; snprintf(b, sizeof b, " %s+%llx", v.label.substr(v.label.rfind('/') + 1).c_str(), (unsigned long long)(sp[i] - v.start + v.off)); way += b; }
            fprintf(stderr, "[dbt] exit call %llu(%llx) from%s\n", (unsigned long long)nr, (unsigned long long)a0, way.c_str());
        }
        exit_proc((int)(a0 & 0xFF) << 8);
    case 62: RET(do_kill((int)a0, (int)a1));
    case 129: // rt_sigqueueinfo
        if (is_android() && a1 == 35) RET(-3); // "dump your stacks": that takes ptrace, and would end the process
        RET(do_kill((int)a0, (int)a1));
    case 200: case 234: case 297: { // tkill, tgkill, rt_tgsigqueueinfo
        int tid = (int)(nr == 200 ? a0 : a1), sig = (int)(nr == 200 ? a1 : a2);
        if (sig < 0 || sig > 64) RET(-22);
        if (sig == 35 && is_android()) RET(-3);
        // The translator for arm64 raises the signals of guest instructions that trap. A handler expects to be told of
        // the instruction then (TRAP_BRKPT), not of a kill. What the guest itself raises comes through syscall().
        if (nr == 297 && sig == 5 && is_android()) { // (SIGILL with such a code it takes for a fault of its own)
            SimpleVma v;
            u64* sp = (u64*)c->gpr[4];
            u64 top = find_vma(c->gpr[4], &v) ? v.end : STACK_TOP;
            for (int i = 1; i < 32 && (u64)(sp + i) < top && !c->trap_sig; i++) if (sp[i] >> 40 && find_vma(sp[i], &v) && v.prot & 4 && v.label.find("/libberberis_") != std::string::npos) c->trap_sig = sig;
            if (find_vma(sp[0], &v) && v.prot & 4 && v.label.find("/libberberis_") != std::string::npos) c->trap_sig = 0;
        }
        if (nr == 200 || a0 == g_pid) {
            std::lock_guard<std::mutex> lk(g_threads_mu);
            for (Ctx* t : g_threads) {
                if (t->tid != (u64)tid) continue;
                if (sig) t->tpending.fetch_or(1ull << (sig - 1));
                if (sig && t != c) SetEvent(g_sig_ev);
                RET(0);
            }
        }
        if ((nr == 200 || a0 == (u64)tid) && find_proc(tid) && tid != (int)g_pid) RET(do_kill(tid, sig)); // the main thread of another process
        RET(-3);
    }
    case 202: { // futex: the waits, which signals must be able to end
        int op = (int)(a1 & 0x7F);
        if (u64 key = (a1 & 0x80) ? 0 : shared_futex_key(a0)) { // not FUTEX_PRIVATE_FLAG
            if (op == 0 || op == 9) RET(shared_futex_wait(c, (volatile u32*)a0, (u32)a2, key, op == 9 ? (u32)a5 : ~0u, futex_timeout(op, (a1 & 0x100) != 0, a3)));
            if (op == 1 || op == 10) RET(shared_futex_wake(key, (u32)a2, op == 10 ? (u32)a5 : ~0u));
            if (op == 4 && *(volatile u32*)a0 != (u32)a5) RET(-11);
            if (op == 3 || op == 4) RET(shared_futex_wake(key, ~0u, ~0u)); // requeue: they check and wait again
        }
        if (op != 0 && op != 9) return false;
        c->futex_poked = false;
        c->futex_addr = (void*)a0;
        if (interrupted(c)) { c->futex_addr = nullptr; RET(-4); }
        static thread_local bool inside = false;
        if (inside) return false;
        inside = true;
        long long r = sys(c, nr, a0, a1, a2, a3, a4, a5);
        inside = false;
        c->futex_addr = nullptr;
        if (r == 0 && c->futex_poked && interrupted(c)) r = -4;
        RET(r);
    }
    case 13: { // rt_sigaction
        int sig = (int)a0;
        if (sig < 1 || sig > 64 || (a1 && (sig == 9 || sig == 19))) RET(-22);
        std::lock_guard<std::mutex> lk(g_sig_mu);
        GuestSigAction old = g_sigactions[sig];
        if (a1) memcpy(&g_sigactions[sig], (const void*)a1, sizeof(GuestSigAction));
        if (a2) memcpy((void*)a2, &old, sizeof old);
        if (a1 && sig == 17) g_me->no_zombies = g_sigactions[17].handler == 1 || (g_sigactions[17].flags & 2);
        RET(0);
    }
    case 128: { // rt_sigtimedwait: signals to this thread or the process
        u64 set = *(u64*)a0 & ~UNBLOCKABLE;
        i64 end = a2 ? (i64)GetTickCount64() + ts_ms(a2) : -1;
        for (;;) {
            i32 si[32];
            if (int sig = take_queued(c, set, si)) {
                if (a1) memcpy((void*)a1, si, sizeof si);
                RET(sig);
            }
            if (interrupted(c)) RET(-4);
            i64 left = end < 0 ? 20 : end - (i64)GetTickCount64();
            if (left <= 0) RET(-11);
            WaitForSingleObject(c->wake_ev, (DWORD)std::min<i64>(left, 20));
        }
    }
    case 14: { // rt_sigprocmask
        u64 old = c->sigmask;
        if (a1) {
            u64 set = *(const u64*)a1;
            if (a0 == 0) c->sigmask |= set;
            else if (a0 == 1) c->sigmask &= ~set;
            else if (a0 == 2) c->sigmask = set;
            else RET(-22);
            c->sigmask &= ~UNBLOCKABLE;
        }
        if (a2) *(u64*)a2 = old;
        RET(0);
    }
    case 127: *(u64*)a0 = (c->tpending.load() | (u64)g_me->pending) & c->sigmask; RET(0); // rt_sigpending
    case 130: case 34: { // rt_sigsuspend, pause
        if (nr == 130) {
            c->saved_mask = c->sigmask;
            c->has_saved_mask = true;
            c->sigmask = *(u64*)a0 & ~UNBLOCKABLE;
        }
        while (!interrupted(c)) if (WaitForSingleObject(c->wake_ev, 1000) == WAIT_TIMEOUT) check_children();
        RET(-4);
    }
    case 35: RET(do_sleep(c, ts_us(a0), a1));
    case 230: { // clock_nanosleep
        i64 us = ts_us(a2);
        if (a1 & 1) { i64 now[2]; sys(c, 228, a0, (u64)now, 0, 0, 0, 0); us -= ts_us((u64)now); }
        RET(do_sleep(c, us, (a1 & 1) ? 0 : a3));
    }
    case 37: case 38: case 36: { // alarm, setitimer, getitimer
        if (nr != 37 && a0 != 0) RET(nr == 36 ? 0 : -22); // only ITIMER_REAL
        i64 left = g_alarm_at.load() ? std::max<i64>(1, g_alarm_at.load() - (i64)GetTickCount64()) : 0;
        i64* old = (i64*)(nr == 38 ? a2 : nr == 36 ? a1 : 0);
        if (old) { old[0] = g_alarm_every / 1000; old[1] = g_alarm_every % 1000 * 1000; old[2] = left / 1000; old[3] = left % 1000 * 1000; }
        if (nr == 36) RET(0);
        i64* nv = (i64*)a1;
        i64 at = nr == 37 ? (i64)(u32)a0 * 1000 : nv ? nv[2] * 1000 + (nv[3] + 999) / 1000 : 0;
        g_alarm_every = nr == 38 && nv ? nv[0] * 1000 + (nv[1] + 999) / 1000 : 0;
        g_alarm_at = at ? (i64)GetTickCount64() + at : 0;
        SetEvent(g_sig_ev);
        RET(nr == 37 ? (left + 999) / 1000 : 0);
    }

    case 39: RET(g_pid);
    case 110: RET(g_me->ppid);
    case 111: RET(g_me->pgid);
    case 121: case 124: { // getpgid, getsid
        ProcSlot* p = a0 ? find_proc((int)a0) : g_me;
        RET(!p ? -3 : nr == 121 ? p->pgid : p->sid);
    }
    case 109: { // setpgid
        ProcSlot* p = a0 ? find_proc((int)a0) : g_me;
        if (!p) RET(-3);
        p->pgid = a1 ? (i32)a1 : p->pid;
        RET(0);
    }
    case 112: g_me->ctty = 0; g_me->sid = g_me->pgid = (i32)g_pid; RET(g_pid); // setsid
    case 102: RET(g_cred.uid[0]);
    case 104: RET(g_cred.gid[0]);
    case 107: RET(g_cred.uid[1]);
    case 108: RET(g_cred.gid[1]);
    case 105: case 106: case 113: case 114: case 117: case 119: {
        long long r = set_ids(nr, (u32)a0, (u32)a1, (u32)a2);
        memcpy(g_me->uid, g_cred.uid, sizeof g_me->uid);
        memcpy(g_me->gid, g_cred.gid, sizeof g_me->gid);
        RET(r);
    }
    case 118: case 120: { // getresuid, getresgid
        const u32* id = nr == 118 ? g_cred.uid : g_cred.gid;
        *(u32*)a0 = id[0]; *(u32*)a1 = id[1]; *(u32*)a2 = id[2];
        RET(0);
    }
    case 122: RET(g_cred.uid[1]); // setfsuid, setfsgid: return the old one
    case 123: RET(g_cred.gid[1]);
    case 115: { // getgroups
        size_t n = g_cred.groups.size();
        if (a0 && a0 < n) RET(-22);
        if (a0 && n) memcpy((void*)a1, g_cred.groups.data(), n * 4);
        RET(n);
    }
    case 116: // setgroups
        if (!has_cap(CAP_SETGID_)) RET(-1);
        if (a0 > 65536) RET(-22);
        g_cred.groups.assign((u32*)a1, (u32*)a1 + a0);
        RET(0);
    case 0x7747: c->vk_last = a0; RET(vk_call(a0, (const u64*)a1, a2 != 0));                       // see linux_vulkan.inc
    case 0x774A: RET(make_fence());
    case 0x774B: RET(gl_open());                           // these: see linux_gl.inc
    case 0x774C: RET(gl_signal((GlRing*)a0, a1 != 0));
    case 0x774D: RET(gl_share((int)a0, (GlShare*)a1));
    case 0x774E: gl_close((GlRing*)a0); RET(0);
    case 0x7749: { // the next request to init (buffer, size, ms)
        i64 end = (i64)GetTickCount64() + (i64)a2;
        for (;;) {
            LONG at = g_sh->ctl_tail;
            if (at != g_sh->ctl_head) { strncpy((char*)a0, g_sh->ctl[at % 32], (size_t)a1); g_sh->ctl_tail = at + 1; RET(strlen((char*)a0)); }
            if (interrupted(c)) RET(-4);
            i64 left = end - (i64)GetTickCount64();
            if (left <= 0) RET(0);
            WaitForSingleObject(c->wake_ev, (DWORD)std::min<i64>(left, 20));
        }
    }
    case 0x7748: {
        u64 fn = g_vk_proc ? g_vk_proc(a0, (const char*)a1) : 0;
        std::lock_guard<std::mutex> lk(g_vk_names_mu);
        if (fn) g_vk_names[fn] = (const char*)a1;
        RET(fn);
    }
    // Scheduling is left to Windows.
    case 140: RET(20);                                     // getpriority: 20 - nice
    case 141: case 142: case 144: case 203: case 314: case 251: RET(0); // setpriority, sched_setparam, sched_setscheduler, sched_setaffinity, sched_setattr, ioprio_set
    case 143: if (a1) *(i32*)a1 = 0; RET(0);               // sched_getparam
    case 145: case 252: RET(0);                            // sched_getscheduler, ioprio_get
    case 146: RET(a0 == 1 || a0 == 2 ? 99 : 0);            // sched_get_priority_max
    case 147: RET(a0 == 1 || a0 == 2 ? 1 : 0);             // sched_get_priority_min
    case 126: // capset: low and high halves of the three
        for (int i = 0; a1 && i < 3; i++) g_caps[i] = (((u32*)a1)[i] | (u64)((u32*)a1)[i + 3] << 32) & ALL_CAPS;
        RET(0);
    // The zygote gives every app its own view of the mounts. There is one for all here.
    case 165:
        if (!g_cred.uid[1] && a1 && a2 && !strcmp((const char*)a2, "tmpfs")) g_tmpfs.insert(std::string((const char*)a1) + "/");
        if (!g_cred.uid[1] && a1 && ((a2 && !strcmp((const char*)a2, "fuse")) || ((a3 & 0x1000) && a0 && !strcmp((const char*)a0, "/data/media")))) fuse_mount(c, (const char*)a1, true);
        RET(has_cap(CAP_SYS_ADMIN_) ? 0 : -1);
    case 166: if (!g_cred.uid[1] && a0) fuse_mount(c, (const char*)a0, false); RET(has_cap(CAP_SYS_ADMIN_) ? 0 : -1);
    case 272: case 308: RET(has_cap(CAP_SYS_ADMIN_) ? 0 : -1); // mount, umount2, unshare, setns
    case 125: for (int i = 0; a1 && i < 3; i++) { ((u32*)a1)[i] = (u32)g_caps[i]; ((u32*)a1)[i + 3] = (u32)(g_caps[i] >> 32); } RET(0); // capget
    case 135: RET(0); // personality
    case 98: case 100: { // getrusage, times
        i64 u, s;
        cpu_times(&u, &s);
        if (nr == 100) {
            if (a0) { i64* t = (i64*)a0; t[0] = u / 100000; t[1] = s / 100000; t[2] = g_child_utime / 100000; t[3] = g_child_stime / 100000; }
            RET(GetTickCount64() / 10);
        }
        if ((i32)a0 == -1) { u = g_child_utime; s = g_child_stime; }
        memset((void*)a1, 0, 144);
        i64* r = (i64*)a1;
        r[0] = u / 10000000; r[1] = u % 10000000 / 10; r[2] = s / 10000000; r[3] = s % 10000000 / 10;
        RET(0);
    }
    case 97: case 302: { // getrlimit, prlimit64
        u64 out = nr == 97 ? a1 : a3, res = nr == 97 ? a0 : a1;
        if (out) {
            u64* v = (u64*)out;
            v[0] = v[1] = ~0ull;
            if (res == 3) v[0] = g_stack_size;            // RLIMIT_STACK
            if (res == 7) { v[0] = 1024; v[1] = 1 << 20; } // RLIMIT_NOFILE: programs close all of them
            if (is_android() && res == 7) v[0] = v[1] = 32768;
            if (is_android() && res == 8) v[0] = v[1] = 65536;
            if (is_android() && (res == 6 || res == 11)) v[0] = v[1] = 31852;
            if (res == 4) v[0] = 0;                       // RLIMIT_CORE
        }
        RET(0);
    }
    case 149: case 150: case 151: case 152: case 325: RET(0); // mlock, munlock, mlockall, munlockall, mlock2
    case 160: RET(0); // setrlimit
    case 99: { // sysinfo
        MEMORYSTATUSEX ms{sizeof ms};
        GlobalMemoryStatusEx(&ms);
        memset((void*)a0, 0, 112);
        u64* s = (u64*)a0;
        s[0] = GetTickCount64() / 1000; s[4] = ms.ullTotalPhys; s[5] = ms.ullAvailPhys;
        *(u16*)(a0 + 80) = 1; *(u32*)(a0 + 104) = 1;
        RET(0);
    }
    case 201: { i64 tv[2]; sys(c, 96, (u64)tv, 0, 0, 0, 0, 0); if (a0) *(i64*)a0 = tv[0]; RET(tv[0]); } // time
    case 204: { // sched_getaffinity
        if (a1 < 8) RET(-22);
        DWORD_PTR p = 1, s = 1;
        GetProcessAffinityMask(GetCurrentProcess(), &p, &s);
        *(u64*)a2 = p;
        RET(8);
    }
    case 309: if (a0) *(u32*)a0 = GetCurrentProcessorNumber(); if (a1) *(u32*)a1 = 0; RET(0); // getcpu
    case 229: if (a1) { ((i64*)a1)[0] = 0; ((i64*)a1)[1] = 1; } RET(0); // clock_getres
    case 157: // prctl
        if (a0 == 15) { set_thread_name(c, (const char*)a1); RET(0); }
        if (a0 == 16) { memcpy((void*)a1, c->comm, 16); RET(0); }
        if (a0 == 0x53564D41 && a1 == 0) { // PR_SET_VMA_ANON_NAME: for /proc/<pid>/maps
            std::string name = a4 ? "[anon:" + std::string((const char*)a4) + "]" : "";
            u64 end = (a2 + a3 + 0xFFF) & ~0xFFFull;
            std::lock_guard<std::mutex> lk(g_vm_mu);
            for (size_t i = split_vma(a2), j = split_vma(end); i < j; i++) if (g_simple_vmas[i].kind == VMA_ANON) g_simple_vmas[i].label = name;
            RET(0);
        }
        if (a0 == 3) RET(g_dumpable);
        if (a0 == 4) { if (a1 > 1) RET(-22); g_dumpable = a1; RET(0); }
        if (a0 == 8) { g_keep_caps = a1 != 0; RET(0); }
        if (a0 == 7) RET(g_keep_caps);
        if (a0 == 47) { // PR_CAP_AMBIENT: is it set, raise, lower, clear all
            if (a1 == 4) { g_ambient = 0; RET(0); }
            if (a1 < 1 || a1 > 4 || a2 > 40) RET(-22);
            if (a1 == 1) RET(g_ambient >> a2 & 1);
            if (a1 == 2 && !(g_caps[1] & g_caps[2] & 1ull << a2)) RET(-1);
            g_ambient = a1 == 2 ? g_ambient | 1ull << a2 : g_ambient & ~(1ull << a2);
            RET(0);
        }
        if (a0 == 23 || a0 == 24) RET(a1 > 40 ? -22 : a0 == 23); // PR_CAPBSET_READ, PR_CAPBSET_DROP: until there are no more
        return false;
    }
    return false;
#undef RET
}
