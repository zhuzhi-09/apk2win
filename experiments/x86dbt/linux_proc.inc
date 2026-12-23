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
    i64 utime, stime;          // 100 ns, with waited-for children; valid in state 2
    volatile LONG stop;        // 0 running, else the signal that stopped it
    volatile LONG stop_news;   // 1 stopped, 2 continued: not yet reported by wait4
    volatile LONG no_zombies;  // SIGCHLD ignored or SA_NOCLDWAIT: children vanish at once
};
static const int MAX_PROCS = 1024;
struct Shared {
    volatile LONG next_id;     // last pid/tid handed out
    volatile LONG fg_pgid;     // foreground process group of the terminal
    volatile LONG symlink_gen; // bumped when .wkernel-symlinks.tsv changes
    u8 termios[36];
    volatile LONG tty_lock;    // guards the two below
    LONG tty_len;              // terminal input that was read but not used yet; shared, so that
    char tty_buf[16384];       // a program finds what the shell read ahead
    ProcSlot procs[MAX_PROCS];
};
static Shared* g_sh = nullptr;
static ProcSlot* g_me = nullptr;
static DWORD g_root_winpid = 0;
static HANDLE g_sig_ev = nullptr;    // named; set by whoever sends this process a signal
static HANDLE g_wake_ev = nullptr;   // ends blocking calls of the main thread
static HANDLE g_main_thread = nullptr;
static Ctx* g_main_ctx = nullptr;
static std::mutex g_child_mu;
static std::map<int, HANDLE> g_children;
static i64 g_child_utime = 0, g_child_stime = 0;
static std::atomic<i64> g_alarm_at{0};   // GetTickCount64 of the next SIGALRM, 0 = none
static std::atomic<i64> g_alarm_every{0};
static u32 g_umask = 022;
static char g_comm[16] = "dbt";
static LONG g_symlink_gen_seen = 0;
static DWORD g_con_in_mode = 0, g_con_out_mode = 0;
static HANDLE g_con_in = INVALID_HANDLE_VALUE, g_con_out = INVALID_HANDLE_VALUE;
static UINT g_con_cp = 0, g_con_ocp = 0;
static volatile bool g_stopped = false; // the main thread waits for SIGCONT
static DWORD g_main_winid = 0;
static bool g_con_stale = false;     // cloned: the console does not know this process yet

static const long long EXEC_DONE = LLONG_MIN;  // from execve: the registers are the new program's

struct RtlUserProcessInfo { ULONG len; HANDLE process, thread; HANDLE cid[2]; u8 image[64]; };
typedef LONG(NTAPI* RtlCloneUserProcessFn)(ULONG, void*, void*, HANDLE, RtlUserProcessInfo*);
static const LONG STATUS_PROCESS_CLONED = 0x129;

static std::string sig_event_name(int pid) {
    return "Local\\x86dbt-" + std::to_string(g_root_winpid) + "-" + std::to_string(pid);
}

static ProcSlot* find_proc(int pid) {
    for (auto& p : g_sh->procs) if (p.state && p.pid == pid) return &p;
    return nullptr;
}

static ProcSlot* new_proc(int pid, int ppid, int pgid, int sid) {
    for (auto& p : g_sh->procs) {
        if (InterlockedCompareExchange(&p.state, 1, 0)) continue;
        p.pid = pid; p.ppid = ppid; p.pgid = pgid; p.sid = sid;
        p.status = 0; p.pending = 0; p.stop = 0; p.stop_news = 0; p.no_zombies = 0; p.utime = p.stime = 0;
        return &p;
    }
    return nullptr;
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
    InterlockedOr64(&p->pending, 1ll << (sig - 1));
    if (p == g_me) { SetEvent(g_sig_ev); return; }
    HANDLE e = OpenEventA(EVENT_MODIFY_STATE, FALSE, sig_event_name(p->pid).c_str());
    if (e) { SetEvent(e); CloseHandle(e); }
}

static void cpu_times(i64* u, i64* s) {
    FILETIME c, e, k, us;
    GetProcessTimes(GetCurrentProcess(), &c, &e, &k, &us);
    *u = (i64)(((u64)us.dwHighDateTime << 32) | us.dwLowDateTime);
    *s = (i64)(((u64)k.dwHighDateTime << 32) | k.dwLowDateTime);
}

static void close_host_sockets();

// Ends this process with a wait(2) status.
[[noreturn]] static void exit_proc(int status) {
    writeback_at_exit();
    fflush(stdout);
    print_stats();
    if (GetCurrentProcessId() == g_root_winpid) {
        close_host_sockets();
        if (g_con_in != INVALID_HANDLE_VALUE) { SetConsoleMode(g_con_in, g_con_in_mode); SetConsoleCP(g_con_cp); }
        if (g_con_out != INVALID_HANDLE_VALUE) { SetConsoleMode(g_con_out, g_con_out_mode); SetConsoleOutputCP(g_con_ocp); }
    }
    if (g_me) {
        for (auto& p : g_sh->procs) if (p.state && p.ppid == g_me->pid) {
            p.ppid = 1;
            if (p.state == 2) p.state = 0;
        }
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

static u64 deliver_signal_frame(Ctx* c, int sig, u64 fault_addr, u64 fault_rip, u64 fault_err, bool async);

static u64 deliverable(Ctx* c) {
    u64 p = c->tpending.load();
    if (c == g_main_ctx) p |= (u64)g_me->pending;
    return p & (~c->sigmask | (1ull << 8));
}

// The default action of SIGTSTP and friends: the main thread waits here for SIGCONT.
static void stop_here(int sig) {
    ProcSlot* parent = find_proc(g_me->ppid);
    g_stopped = true;
    InterlockedExchange(&g_me->stop, sig);
    InterlockedExchange(&g_me->stop_news, 1);
    if (parent) post_signal(parent, 17);
    while (!(g_me->pending & (1ll << 17))) WaitForSingleObject(g_wake_ev, 100); // SIGKILL: the watcher ends us
    if (g_sigactions[18].handler <= 1) InterlockedAnd64(&g_me->pending, ~(1ll << 17));
    InterlockedExchange(&g_me->stop, 0);
    InterlockedExchange(&g_me->stop_news, 2);
    g_stopped = false;
    if (parent) post_signal(parent, 17);
}

// Whether a pending signal would interrupt a blocking call (ignored ones are dropped).
static bool interrupted(Ctx* c) {
    u64 p = deliverable(c);
    while (p) {
        int sig = (int)_tzcnt_u64(p) + 1;
        p &= p - 1;
        u64 h = g_sigactions[sig].handler;
        bool stops = h == 0 && sig_default_stops(sig);
        if (stops && c == g_main_ctx && GetCurrentThreadId() == g_main_winid) {
            c->tpending.fetch_and(~(1ull << (sig - 1)));
            InterlockedAnd64(&g_me->pending, ~(1ll << (sig - 1)));
            stop_here(sig); // the call this one is in goes on afterwards
            p = deliverable(c);
            continue;
        }
        if (h > 1 || (h == 0 && !sig_default_ignored(sig))) return true;
        c->tpending.fetch_and(~(1ull << (sig - 1)));
        if (c == g_main_ctx) InterlockedAnd64(&g_me->pending, ~(1ll << (sig - 1)));
    }
    return false;
}

// Before going back to guest code at c->next_rip: runs what pending signals ask for.
// Returns the host address of a handler, or 0.
static u64 take_signal(Ctx* c) {
    while (u64 p = deliverable(c)) {
        int sig = (int)_tzcnt_u64(p) + 1;
        u64 bit = 1ull << (sig - 1);
        c->tpending.fetch_and(~bit);
        if (c == g_main_ctx) InterlockedAnd64(&g_me->pending, ~(LONG64)bit);
        u64 h = g_sigactions[sig].handler;
        if (h == 1 || (h == 0 && sig_default_ignored(sig))) continue;
        if (h == 0 && sig_default_stops(sig)) { if (c == g_main_ctx) stop_here(sig); continue; }
        if (h == 0) exit_proc(sig);
        return deliver_signal_frame(c, sig, 0, c->next_rip, 0, true);
    }
    return 0;
}

// Gets the main thread to look at its pending signals: out of a blocking host call, or out
// of translated code at a point where all guest registers are in place.
static void poke_main_thread() {
    CancelSynchronousIo(g_main_thread);
    SetEvent(g_wake_ev);
    if (SuspendThread(g_main_thread) == (DWORD)-1) return;
    CONTEXT ctx;
    ctx.ContextFlags = CONTEXT_CONTROL;
    if (GetThreadContext(g_main_thread, &ctx) && TryAcquireSRWLockShared(&g_xlate_lock)) {
        u64 pc = ctx.Rip;
        auto it = g_host_blocks.upper_bound(pc);
        if (it != g_host_blocks.begin()) {
            const BlockInfo& bi = (--it)->second;
            if (pc >= bi.host_start && pc < bi.host_end) {
                for (const auto& im : bi.insns) {
                    if (im.host_off != pc - bi.host_start) continue;
                    g_main_ctx->next_rip = bi.guest_start + im.guest_off;
                    g_main_ctx->site = 0;
                    g_main_ctx->kind = K_ASYNC;
                    ctx.Rip = THUNK;
                    SetThreadContext(g_main_thread, &ctx);
                    break;
                }
            }
        }
        ReleaseSRWLockShared(&g_xlate_lock);
    }
    ResumeThread(g_main_thread);
}

// One per process: acts on incoming signals while the main thread is busy or blocked.
static DWORD WINAPI signal_watcher(LPVOID) {
    for (;;) {
        DWORD wait = INFINITE;
        if (i64 at = g_alarm_at.load()) wait = (DWORD)std::max<i64>(0, at - (i64)GetTickCount64());
        WaitForSingleObject(g_sig_ev, wait);
        if (i64 at = g_alarm_at.load(); at && (i64)GetTickCount64() >= at) {
            i64 every = g_alarm_every.load();
            g_alarm_at.store(every ? at + every : 0);
            InterlockedOr64(&g_me->pending, 1ll << 13); // SIGALRM
        }
        for (int round = 0;; round++) {
            if (g_me->pending & (1ll << 8)) exit_proc(9);
            if (g_stopped) { SetEvent(g_wake_ev); break; }
            if (!interrupted(g_main_ctx)) break;
            u64 p = deliverable(g_main_ctx);
            bool fatal = false;
            int sig = 0;
            for (u64 q = p; q; q &= q - 1) {
                sig = (int)_tzcnt_u64(q) + 1;
                if (g_sigactions[sig].handler == 0 && !sig_default_ignored(sig) && !sig_default_stops(sig)) { fatal = true; break; }
            }
            if (fatal) exit_proc(sig);
            poke_main_thread();
            Sleep(round < 20 ? 1 : 10);
        }
    }
}

static void start_process_threads() {
    g_main_winid = GetCurrentThreadId();
    g_sig_ev = CreateEventA(nullptr, FALSE, TRUE, sig_event_name((int)g_pid).c_str()); // set: look once
    g_wake_ev = CreateEventA(nullptr, FALSE, FALSE, nullptr);
    DuplicateHandle(GetCurrentProcess(), GetCurrentThread(), GetCurrentProcess(), &g_main_thread, 0, FALSE, DUPLICATE_SAME_ACCESS);
    HANDLE t = CreateThread(nullptr, 64 << 10, signal_watcher, nullptr, 0, nullptr);
    if (t) CloseHandle(t);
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

static void init_session() {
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
    start_net_server();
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

static void sync_symlinks() {
    if (!g_sh || g_sh->symlink_gen == g_symlink_gen_seen) return;
    g_symlink_gen_seen = g_sh->symlink_gen;
    g_symlinks.clear();
    load_symlinks_tsv(g_rootfs);
}

static void save_symlinks() {
    std::string tmp = g_rootfs + "\\.wkernel-symlinks.tmp" + std::to_string(g_pid);
    {
        std::ofstream f(tmp, std::ios::binary);
        std::map<std::string, std::string> sorted(g_symlinks.begin(), g_symlinks.end());
        for (auto& kv : sorted) f << kv.first << '\t' << kv.second << '\n';
    }
    MoveFileExA(tmp.c_str(), (g_rootfs + "\\.wkernel-symlinks.tsv").c_str(), MOVEFILE_REPLACE_EXISTING);
    g_symlink_gen_seen = InterlockedIncrement(&g_sh->symlink_gen);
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

static bool path_exists(const std::string& gp) {
    return g_symlinks.count(gp) || GetFileAttributesA(guest_to_host(gp).c_str()) != INVALID_FILE_ATTRIBUTES;
}

static long long rename_path(const std::string& from, const std::string& to) {
    auto it = g_symlinks.find(from);
    if (it != g_symlinks.end()) {
        std::string target = it->second;
        DeleteFileA(guest_to_host(to).c_str());
        g_symlinks.erase(from);
        g_symlinks[to] = target;
        save_symlinks();
        return 0;
    }
    std::string hf = guest_to_host(from), ht = guest_to_host(to);
    if (!MoveFileExA(hf.c_str(), ht.c_str(), MOVEFILE_REPLACE_EXISTING)) {
        // The target may be open somewhere, which only a POSIX rename gets past.
        DWORD err = GetLastError();
        HANDLE h = CreateFileA(hf.c_str(), DELETE | SYNCHRONIZE, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE,
                               nullptr, OPEN_EXISTING, FILE_FLAG_BACKUP_SEMANTICS, nullptr);
        if (h == INVALID_HANDLE_VALUE) return win_errno(err);
        wchar_t w[1024];
        int n = MultiByteToWideChar(CP_UTF8, 0, ht.c_str(), -1, w, 1024);
        std::vector<u8> buf(sizeof(FILE_RENAME_INFO) + n * 2);
        auto* ri = (FILE_RENAME_INFO*)buf.data();
        ri->Flags = 0x1 | 0x2; // REPLACE_IF_EXISTS | POSIX_SEMANTICS
        ri->FileNameLength = (DWORD)((n - 1) * 2);
        memcpy(ri->FileName, w, (size_t)n * 2);
        BOOL ok = SetFileInformationByHandle(h, (FILE_INFO_BY_HANDLE_CLASS)22 /* FileRenameInfoEx */, ri, (DWORD)buf.size());
        if (!ok) err = GetLastError();
        CloseHandle(h);
        if (!ok) return win_errno(err);
    }
    if (g_symlinks.count(to)) { g_symlinks.erase(to); save_symlinks(); }
    // Links below a renamed directory move along.
    std::vector<std::pair<std::string, std::string>> moved;
    for (auto& kv : g_symlinks) if (kv.first.compare(0, from.size() + 1, from + "/") == 0) moved.push_back(kv);
    for (auto& kv : moved) { g_symlinks.erase(kv.first); g_symlinks[to + kv.first.substr(from.size())] = kv.second; }
    if (!moved.empty()) save_symlinks();
    return 0;
}

struct FdView {
    HANDLE h, hw;
    bool tty, pipe, append, nonblock, null, zero, random, dir, old;
    std::shared_ptr<NetSock> net;
    std::shared_ptr<EventFd> ev;
};

// What read/write/poll need, without copying the whole FdObj. `old`: sys() handles it.
static bool fd_view(int fd, FdView* v) {
    std::unique_lock<std::mutex> lk(g_fd_mu);
    auto it = g_fds.find(fd);
    if (it == g_fds.end()) return false;
    const FdObj& o = it->second;
    if (o.is_tty) {
        lk.unlock();
        use_console();
        *v = {g_con_in, g_con_out, true};
        return true;
    }
    *v = {o.h, o.hw, o.is_tty, o.is_pipe, o.append, o.nonblock, o.is_devnull, o.is_zero, o.is_random, o.is_dir,
          o.is_vfile || o.is_memfd || o.is_logd, o.net, o.ev};
    return true;
}

// Host calls fail on pages that are only committed when the guest touches them.
static void touch_pages(u64 addr, u64 len) {
    std::lock_guard<std::mutex> lk(g_vm_mu);
    for (const auto& r : g_lazy_regions) {
        u64 s = std::max(r.start, addr & ~0xFFFull), e = std::min(r.end, (addr + len + 0xFFF) & ~0xFFFull);
        for_regions(s, e, [&](u64 from, u64 to, const MEMORY_BASIC_INFORMATION& mi) {
            if (mi.State == MEM_RESERVE) VirtualAlloc((void*)from, to - from, MEM_COMMIT, win_prot(r.prot));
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

static long long read_tty(Ctx* c, u64 buf, u64 len) {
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
        // A console read cannot be cancelled, so only start one when there is something.
        if (!tty_has_key()) {
            HANDLE hs[] = {g_wake_ev, g_con_in};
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
                WaitForSingleObject(g_wake_ev, 20);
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
                WaitForSingleObject(g_wake_ev, 20);
                continue;
            }
            TtyBuf b;
            b.add(u, n);
        }
    }
}

static long long read_handle(Ctx* c, const FdView& v, u64 buf, u64 len) {
    if (!len) return 0;
    touch_pages(buf, std::min<u64>(len, 1 << 30));
    if (v.tty) return read_tty(c, buf, len);
    if (v.pipe && v.nonblock) {
        DWORD avail = 0;
        if (!PeekNamedPipe(v.h, nullptr, 0, nullptr, &avail, nullptr)) return 0;
        if (!avail) return -11;
    }
    for (;;) {
        if (v.pipe && interrupted(c)) return -4;
        DWORD n = 0;
        if (ReadFile(v.h, (void*)buf, (DWORD)std::min<u64>(len, 1 << 30), &n, nullptr)) return n;
        DWORD e = GetLastError();
        if (e == ERROR_BROKEN_PIPE || e == ERROR_HANDLE_EOF) return 0;
        if (e != ERROR_OPERATION_ABORTED || interrupted(c)) return win_errno(e);
    }
}

struct PipeLocalInfo { ULONG type, config, max_instances, instances, in_quota, read_avail, out_quota, write_avail, state, end; };

// A blocked write that a signal cancels may have been read in part, and Windows does not say
// how much. So only write what fits, and wait for room with a single byte.
static long long write_pipe(Ctx* c, HANDLE h, bool nonblock, u64 buf, u64 len) {
    typedef LONG(NTAPI* QueryFn)(HANDLE, void*, void*, ULONG, int);
    static auto query = (QueryFn)GetProcAddress(GetModuleHandleA("ntdll.dll"), "NtQueryInformationFile");
    u64 done = 0;
    while (done < len) {
        u64 want = std::min<u64>(len - done, 65536);
        PipeLocalInfo info{};
        u64 iosb[2];
        bool known = query && query(h, iosb, &info, sizeof info, 24 /* FilePipeLocalInformation */) >= 0 && info.state == 3;
        bool small = len <= 4096; // PIPE_BUF: goes in one piece
        if (known && info.write_avail < want) {
            if (nonblock && (small || !info.write_avail)) return done ? (long long)done : -11;
            if (!small) want = std::max<u64>(info.write_avail, 1);
        }
        DWORD n = 0;
        if (!WriteFile(h, (void*)(buf + done), (DWORD)want, &n, nullptr)) {
            long long e = win_errno();
            if (e == -4 && !interrupted(c)) continue;
            if (done) return (long long)done;
            if (e == -32) c->tpending.fetch_or(1ull << 12); // SIGPIPE
            return e;
        }
        done += n;
        if (done < len && interrupted(c)) break;
    }
    return (long long)done;
}

static long long write_handle(Ctx* c, const FdView& v, u64 buf, u64 len) {
    HANDLE h = v.hw != INVALID_HANDLE_VALUE ? v.hw : v.h;
    if (v.pipe && len) return write_pipe(c, h, v.nonblock, buf, len);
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
    if (v.pipe) {
        DWORD avail = 0;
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

static i64 ts_ms(u64 p) { return ((i64*)p)[0] * 1000 + (((i64*)p)[1] + 999999) / 1000000; }

static long long do_sleep(Ctx* c, i64 ms, u64 rem = 0) {
    ULONGLONG end = GetTickCount64() + (ULONGLONG)std::max<i64>(ms, 0);
    for (;;) {
        bool stop = interrupted(c);
        ULONGLONG now = GetTickCount64();
        if (stop) {
            i64 left = now < end ? (i64)(end - now) : 0;
            if (rem) { ((i64*)rem)[0] = left / 1000; ((i64*)rem)[1] = left % 1000 * 1000000; }
            return -4;
        }
        if (now >= end) return 0;
        WaitForSingleObject(g_wake_ev, (DWORD)std::min<ULONGLONG>(end - now, 1000000));
    }
}

static void close_obj(FdObj& o) {
    if (!o.is_std) {
        if (o.h != INVALID_HANDLE_VALUE) CloseHandle(o.h);
        if (o.hw != INVALID_HANDLE_VALUE) CloseHandle(o.hw);
    }
}

static FdObj dup_obj(const FdObj& o) {
    FdObj n = o;
    n.is_std = false;
    n.cloexec = false;
    HANDLE me = GetCurrentProcess();
    if (o.h != INVALID_HANDLE_VALUE) DuplicateHandle(me, o.h, me, &n.h, 0, TRUE, DUPLICATE_SAME_ACCESS);
    if (o.hw != INVALID_HANDLE_VALUE) DuplicateHandle(me, o.hw, me, &n.hw, 0, TRUE, DUPLICATE_SAME_ACCESS);
    return n;
}

static long long open_dir(const std::string& gp, bool cloexec) {
    FdObj obj;
    obj.guest_path = gp;
    obj.is_dir = true;
    obj.cloexec = cloexec;
    std::set<std::string> names;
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
    for (auto& kv : g_symlinks)
        if (kv.first.compare(0, prefix.size(), prefix) == 0 && kv.first.find('/', prefix.size()) == std::string::npos)
            names.insert("\12" + kv.first.substr(prefix.size())); // DT_LNK
    obj.dir_entries.assign(names.begin(), names.end());
    std::lock_guard<std::mutex> lk(g_fd_mu);
    return alloc_fd_locked(std::move(obj));
}

static long long do_open(int dirfd, const char* path, u64 flags) {
    const u64 O_CREAT_ = 0100, O_EXCL_ = 0200, O_TRUNC_ = 01000, O_APPEND_ = 02000, O_NONBLOCK_ = 04000,
              O_DIRECTORY_ = 0200000, O_NOFOLLOW_ = 0400000, O_CLOEXEC_ = 02000000;
    if ((flags & 020200000) == 020200000) return -95; // O_TMPFILE
    bool cloexec = (flags & O_CLOEXEC_) != 0;
    std::string gp;
    if (long long e = at_path(dirfd, path, !(flags & O_NOFOLLOW_) && !((flags & O_CREAT_) && (flags & O_EXCL_)), &gp)) return e;
    if (g_symlinks.count(gp)) return (flags & O_EXCL_) ? -17 : -40;
    if (gp == "/dev/stdin") gp = "/dev/fd/0";
    if (gp == "/dev/stdout") gp = "/dev/fd/1";
    if (gp == "/dev/stderr") gp = "/dev/fd/2";
    std::string self = "/proc/" + std::to_string(g_pid) + "/";
    if (gp.compare(0, self.size(), self) == 0) gp = "/proc/self/" + gp.substr(self.size());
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
    if (gp == "/dev/null") obj.is_devnull = true;
    else if (gp == "/dev/zero") obj.is_zero = true;
    else if (gp == "/dev/urandom" || gp == "/dev/random") obj.is_random = true;
    else if (gp == "/dev/tty") {
        if (g_con_in == INVALID_HANDLE_VALUE || g_con_out == INVALID_HANDLE_VALUE) return -6; // ENXIO
        obj.is_tty = true;
    } else if (make_virtual_file(gp, obj.vdata)) obj.is_vfile = true;
    else {
        std::string hp = guest_to_host(gp);
        DWORD attr = GetFileAttributesA(hp.c_str());
        if (attr != INVALID_FILE_ATTRIBUTES && (attr & FILE_ATTRIBUTE_DIRECTORY)) {
            if ((flags & O_CREAT_) && (flags & O_EXCL_)) return -17;
            if (flags & 3) return -21;
            return open_dir(gp, cloexec);
        }
        if (attr != INVALID_FILE_ATTRIBUTES && (flags & O_DIRECTORY_)) return -20;
        DWORD access = (flags & 3) == 0 ? GENERIC_READ : (flags & 3) == 1 ? GENERIC_WRITE | FILE_READ_ATTRIBUTES : GENERIC_READ | GENERIC_WRITE;
        DWORD disp = OPEN_EXISTING;
        if (flags & O_CREAT_) disp = (flags & O_EXCL_) ? CREATE_NEW : OPEN_ALWAYS;
        SECURITY_ATTRIBUTES sa{sizeof sa, nullptr, TRUE};
        obj.h = CreateFileA(hp.c_str(), access, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, &sa, disp,
                            FILE_ATTRIBUTE_NORMAL, nullptr);
        if (obj.h == INVALID_HANDLE_VALUE) return win_errno();
        if ((flags & O_TRUNC_) && (flags & 3)) SetEndOfFile(obj.h);
    }
    std::lock_guard<std::mutex> lk(g_fd_mu);
    return alloc_fd_locked(std::move(obj));
}

static long long file_stat(int dirfd, const char* path, u64 at_flags, LinuxStat64* st) {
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
                o.is_devnull = s.is_devnull || s.is_zero || s.is_random; o.is_vfile = s.is_vfile; o.is_memfd = s.is_memfd; o.memfd_size = s.memfd_size; o.net = s.net;
            }
        }
        memset(st, 0, sizeof *st);
        st->st_nlink = 1;
        st->st_blksize = 4096;
        if (o.is_tty) { st->st_mode = 0020620; st->st_rdev = 0x8800; st->st_ino = 3; return 0; }
        if (o.is_devnull) { st->st_mode = 0020666; st->st_rdev = 0x103; st->st_ino = 4; return 0; }
        if (o.net) { st->st_mode = 0140777; st->st_ino = 5; return 0; }
        if (o.is_pipe) { st->st_mode = 0010600; st->st_ino = (u64)o.h; return 0; }
        if (o.is_vfile) { st->st_mode = 0100444; return 0; }
        if (o.is_memfd) { st->st_mode = 0100600; st->st_size = (i64)o.memfd_size; return 0; }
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
    if (gp == "/dev/stdin") gp = "/dev/fd/0";
    if (gp == "/dev/stdout") gp = "/dev/fd/1";
    if (gp == "/dev/stderr") gp = "/dev/fd/2";
    if (gp.rfind("/dev/fd/", 0) == 0) return file_stat(atoi(gp.c_str() + 8), "", 0x1000, st);
    if (gp.rfind("/proc/self/fd/", 0) == 0) return file_stat(atoi(gp.c_str() + 14), "", 0x1000, st);
    if (gp == "/dev/tty" || gp == "/dev/zero" || gp == "/dev/urandom" || gp == "/dev/random") {
        memset(st, 0, sizeof *st);
        st->st_mode = 0020666; st->st_nlink = 1; st->st_ino = fnv1a(gp); st->st_blksize = 4096;
        return 0;
    }
    if (fill_stat(gp, !(at_flags & 0x100), st)) return 0;
    // ENOTDIR when a parent is a file: programs tell the two apart.
    size_t slash = gp.rfind('/');
    if (slash && slash != std::string::npos) {
        DWORD a = GetFileAttributesA(guest_to_host(gp.substr(0, slash)).c_str());
        if (a != INVALID_FILE_ATTRIBUTES && !(a & FILE_ATTRIBUTE_DIRECTORY)) return -20;
    }
    std::string v;
    if (gp.rfind("/proc/", 0) == 0 && make_virtual_file(gp, v)) {
        memset(st, 0, sizeof *st);
        st->st_mode = 0100444; st->st_nlink = 1; st->st_ino = fnv1a(gp); st->st_blksize = 4096;
        return 0;
    }
    return -2;
}

static u64 unix_to_ft(i64 sec, i64 nsec) { return (u64)(sec * 10000000 + nsec / 100) + 116444736000000000ull; }

#include "linux_net.inc"

// ---- fork, execve, wait ----
static long long do_fork(Ctx* c, u64 flags, u64 stack, u64 ptid, u64 ctid, u64 tls) {
    static auto clone_fn = (RtlCloneUserProcessFn)GetProcAddress(GetModuleHandleA("ntdll.dll"), "RtlCloneUserProcess");
    if (!clone_fn) return -38;
    int pid = (int)InterlockedIncrement(&g_sh->next_id);
    ProcSlot* slot = new_proc(pid, g_me->pid, g_me->pgid, g_me->sid);
    if (!slot) return -11;
    LONG parent_no_zombies = g_me->no_zombies;
    fflush(stdout);
    fflush(stderr);
    // No other thread may be inside one of our locks when the memory is copied.
    bool sockets = share_sockets(pid);
    std::mutex* locks[] = {&g_net_mu, &g_child_mu, &g_fd_mu, &g_vm_mu, &g_memfd_mu, &g_threads_mu, &g_sig_mu, &g_map_mu};
    for (auto* m : locks) m->lock();
    writeback_locked(0, ~0ull); // or both processes would write the same changes
    for (auto& kv : g_fds) {
        if (kv.second.h != INVALID_HANDLE_VALUE) SetHandleInformation(kv.second.h, HANDLE_FLAG_INHERIT, HANDLE_FLAG_INHERIT);
        if (kv.second.hw != INVALID_HANDLE_VALUE) SetHandleInformation(kv.second.hw, HANDLE_FLAG_INHERIT, HANDLE_FLAG_INHERIT);
        if (kv.second.section != INVALID_HANDLE_VALUE) SetHandleInformation(kv.second.section, HANDLE_FLAG_INHERIT, HANDLE_FLAG_INHERIT);
    }
    AcquireSRWLockExclusive(&g_xlate_lock);
    RtlUserProcessInfo pi{};
    pi.len = sizeof pi;
    LONG st = clone_fn(2 /* inherit handles */, nullptr, nullptr, nullptr, &pi);
    ReleaseSRWLockExclusive(&g_xlate_lock);
    for (auto* m : locks) m->unlock();

    if (st == STATUS_PROCESS_CLONED) {
        g_pid = (u64)pid;
        g_me = slot;
        g_main_ctx = c;
        g_threads.assign(1, c);
        g_children.clear(); // the handles belong to the parent
        g_me->no_zombies = parent_no_zombies;
        g_child_utime = g_child_stime = 0;
        g_alarm_at.store(0);
        g_con_stale = g_con_in != INVALID_HANDLE_VALUE;
        c->tid = g_pid;
        c->tpending.store(0);
        c->net_pipe = nullptr;
        c->sigwait_ev = CreateEventA(nullptr, FALSE, FALSE, nullptr);
        c->clear_child_tid = (flags & 0x00200000) ? ctid : 0;
        if (stack) c->gpr[4] = stack;
        if (flags & 0x00080000) { c->fs_base = tls; TlsSetValue(g_tls_fs_slot, (LPVOID)tls); }
        if (flags & 0x01000000) *(u32*)ctid = (u32)pid;
        st_blocks = 0; st_guest_bytes = 0; st_host_bytes = 0; st_syscalls = 0; st_xlate_ticks = 0;
        for (auto& e : st_exits) e = 0;
        start_process_threads();
        if (sockets) net_call({N_SHARE}); // connect: what this process holds goes when it ends
        return 0;
    }
    if (st < 0) {
        slot->state = 0;
        if (g_trace) fprintf(stderr, "[dbt] RtlCloneUserProcess failed: %08lx\n", (unsigned long)st);
        return -11;
    }
    CloseHandle(pi.thread);
    { std::lock_guard<std::mutex> lk(g_child_mu); g_children[pid] = pi.process; }
    if (flags & 0x00100000) *(u32*)ptid = (u32)pid;
    return pid;
}

static void release_guest_memory() {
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
    for (int depth = 0;; depth++) {
        std::string hp = guest_to_host(gp);
        DWORD attr = GetFileAttributesA(hp.c_str());
        if (attr == INVALID_FILE_ATTRIBUTES) return win_errno();
        if (attr & FILE_ATTRIBUTE_DIRECTORY) return -13;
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
    {
        std::lock_guard<std::mutex> lk(g_fd_mu);
        for (auto it = g_fds.begin(); it != g_fds.end();) {
            if (it->second.cloexec) { close_obj(it->second); it = g_fds.erase(it); }
            else ++it;
        }
    }
    for (auto& sa : g_sigactions) if (sa.handler > 1) sa = GuestSigAction{};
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
    }
    AcquireSRWLockExclusive(&g_xlate_lock);
    release_guest_memory();
    g_slabs.clear(); g_blocks.clear(); g_host_blocks.clear(); g_page_blocks.clear(); g_page_in_edges.clear();
    g_translated_pages.clear(); g_checked_ro_pages.clear(); g_rw_to_rx_pages.clear();
    for (PicSite* ps : g_pic_sites) delete ps;
    g_pic_sites.clear();
    ReleaseSRWLockExclusive(&g_xlate_lock);
    g_memfd_views.clear(); g_simple_vmas.clear(); g_lazy_regions.clear();
    g_mmap_cursor = MMAP_MIN_ADDR;
    g_mmap32_cursor = 0x10000000ull;
    g_brk_base = g_brk_cur = 0;
    memset(c->table, 0, TABLE_SIZE * sizeof(Entry));
    memset((void*)c->shadow_top, 0, 16);
    TlsSetValue(g_tls_srsp_slot, nullptr);
    c->fs_base = c->gs_base = 0;
    TlsSetValue(g_tls_fs_slot, nullptr);
    TlsSetValue(g_tls_gs_slot, nullptr);
    start_program(c, gp, execfn, av, ev);
    return EXEC_DONE;
}

static long long do_wait4(Ctx* c, int want, u32* status, u64 options, u64 rusage) {
    for (;;) {
        std::vector<HANDLE> hs{g_wake_ev};
        {
            std::lock_guard<std::mutex> lk(g_child_mu);
            for (auto it = g_children.begin(); it != g_children.end(); ++it) {
                ProcSlot* p = find_proc(it->first);
                int pgid = p ? p->pgid : 0;
                if (!(want == -1 || want == it->first || (want == 0 && pgid == g_me->pgid) || (want < -1 && pgid == -want))) continue;
                bool gone = WaitForSingleObject(it->second, 0) == WAIT_OBJECT_0;
                if (g_me->no_zombies && (gone || !p || p->state != 1)) { // nobody to report
                    CloseHandle(it->second);
                    it = g_children.erase(it);
                    if (it == g_children.end()) break;
                    --it;
                    continue;
                }
                if (p && p->state == 1 && !gone) {
                    LONG news = p->stop_news;
                    if ((news == 1 && (options & 2)) || (news == 2 && (options & 8))) { // WUNTRACED, WCONTINUED
                        InterlockedExchange(&p->stop_news, 0);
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
                else { DWORD ec = 0; GetExitCodeProcess(it->second, &ec); st = (int)((ec & 0xFF) << 8); }
                g_child_utime += u;
                g_child_stime += s;
                if (p) InterlockedExchange(&p->state, 0);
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
static bool posix_sys(Ctx* c, u64 nr, u64 a0, u64 a1, u64 a2, u64 a3, u64 a4, u64 a5, long long* ret) {
    (void)a5;
    struct Iov { u64 base, len; };
    if (net_sys(c, nr, a0, a1, a2, a3, a4, a5, ret)) return true;
#define RET(x) do { *ret = (long long)(x); return true; } while (0)
    switch (nr) {
    case 0: case 19: case 1: case 20: case 18: { // read, readv, write, writev, pwrite64
        FdView v;
        if (!fd_view((int)a0, &v)) RET(-9);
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
        if (v.ev) {
            if (cnt != 1 || iov[0].len < 8) RET(-22);
            u64* val = (u64*)iov[0].base;
            for (;;) {
                {
                    std::lock_guard<std::mutex> lk(v.ev->mu);
                    if (!rd) { v.ev->count += *val; RET(8); }
                    if (v.ev->count) { *val = v.ev->semaphore ? 1 : v.ev->count; v.ev->count -= *val; RET(8); }
                }
                if (v.nonblock) RET(-11);
                if (interrupted(c)) RET(-4);
                Sleep(1);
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
    case 2: RET(do_open(-100, (const char*)a0, a1));
    case 85: RET(do_open(-100, (const char*)a0, 01101)); // creat
    case 257: RET(do_open((int)a0, (const char*)a1, a2));
    case 3: {
        std::lock_guard<std::mutex> lk(g_fd_mu);
        auto it = g_fds.find((int)a0);
        if (it == g_fds.end()) RET(-9);
        close_obj(it->second);
        g_fds.erase(it);
        forget_epoll_locked((int)a0);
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
        RET(nr == 21 ? file_stat(-100, (const char*)a0, 0, &st) : file_stat((int)a0, (const char*)a1, 0, &st));
    }
    case 16: { // ioctl
        FdView v;
        if (!fd_view((int)a0, &v)) RET(-9);
        if (a1 == 0x541B && v.pipe) { DWORD n = 0; PeekNamedPipe(v.h, nullptr, 0, nullptr, &n, nullptr); *(u32*)a2 = n; RET(0); }
        if (a1 == 0x5421) { // FIONBIO
            std::lock_guard<std::mutex> lk(g_fd_mu);
            g_fds[(int)a0].nonblock = *(i32*)a2 != 0;
            RET(0);
        }
        if (v.net && a1 == 0x541B) {
            long long n = net_call({N_AVAIL, v.net->id}).ret;
            if (n >= 0) *(i32*)a2 = (i32)n;
            RET(n < 0 ? n : 0);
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
        // Not CreatePipe: it opens pipes relative to a handle that a cloned process lacks.
        static std::atomic<u32> serial{0};
        SECURITY_ATTRIBUTES sa{sizeof sa, nullptr, TRUE};
        std::string name = "\\\\.\\pipe\\x86dbt-" + std::to_string(GetCurrentProcessId()) + "-" + std::to_string(serial++);
        FdObj r, w;
        r.h = CreateNamedPipeA(name.c_str(), PIPE_ACCESS_INBOUND | FILE_FLAG_FIRST_PIPE_INSTANCE,
                               PIPE_TYPE_BYTE | PIPE_WAIT | PIPE_REJECT_REMOTE_CLIENTS, 1, 65536, 65536, 0, &sa);
        if (r.h == INVALID_HANDLE_VALUE) RET(-24);
        w.h = CreateFileA(name.c_str(), GENERIC_WRITE | FILE_READ_ATTRIBUTES, 0, &sa, OPEN_EXISTING, 0, nullptr);
        if (w.h == INVALID_HANDLE_VALUE) { CloseHandle(r.h); RET(-24); }
        r.is_pipe = w.is_pipe = true;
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
        case 5: *(i16*)a2 = 2; RET(0); // F_GETLK: unlocked
        case 1032: RET(65536);
        }
        RET(0);
    }
    case 73: case 74: case 75: case 162: case 306: case 221: case 187: RET(0); // flock, fsync, fdatasync, sync, syncfs, fadvise, readahead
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
        FILE_END_OF_FILE_INFO e;
        e.EndOfFile.QuadPart = (LONGLONG)a1;
        long long r = SetFileInformationByHandle(h, FileEndOfFileInfo, &e, sizeof e) ? 0 : win_errno();
        if (own) CloseHandle(h);
        RET(r);
    }
    case 285: case 326: case 40: RET(-22); // fallocate, copy_file_range, sendfile: callers fall back to plain writes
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
    case 83: case 258: { // mkdir, mkdirat
        std::string gp;
        if (long long e = nr == 83 ? at_path(-100, (const char*)a0, false, &gp) : at_path((int)a0, (const char*)a1, false, &gp)) RET(e);
        if (g_symlinks.count(gp)) RET(-17);
        RET(CreateDirectoryA(guest_to_host(gp).c_str(), nullptr) ? 0 : win_errno());
    }
    case 84: case 87: case 263: { // rmdir, unlink, unlinkat
        std::string gp;
        if (long long e = nr == 263 ? at_path((int)a0, (const char*)a1, false, &gp) : at_path(-100, (const char*)a0, false, &gp)) RET(e);
        bool dir = nr == 84 || (nr == 263 && (a2 & 0x200));
        if (g_symlinks.count(gp)) {
            if (dir) RET(-20);
            g_symlinks.erase(gp);
            save_symlinks();
            RET(0);
        }
        std::string hp = guest_to_host(gp);
        DWORD a = GetFileAttributesA(hp.c_str());
        if (a == INVALID_FILE_ATTRIBUTES) RET(win_errno());
        bool is_dir = (a & FILE_ATTRIBUTE_DIRECTORY) != 0;
        if (dir != is_dir) RET(dir ? -20 : -21);
        if (dir) for (auto& kv : g_symlinks) if (kv.first.compare(0, gp.size() + 1, gp + "/") == 0) RET(-39);
        RET((dir ? RemoveDirectoryA(hp.c_str()) : DeleteFileA(hp.c_str())) ? 0 : win_errno());
    }
    case 86: case 265: { // link, linkat
        std::string f, t;
        if (long long e = nr == 86 ? at_path(-100, (const char*)a0, false, &f) : at_path((int)a0, (const char*)a1, (a4 & 0x400) != 0, &f)) RET(e);
        if (long long e = nr == 86 ? at_path(-100, (const char*)a1, false, &t) : at_path((int)a2, (const char*)a3, false, &t)) RET(e);
        if (path_exists(t)) RET(-17);
        RET(CreateHardLinkA(guest_to_host(t).c_str(), guest_to_host(f).c_str(), nullptr) ? 0 : win_errno());
    }
    case 88: case 266: { // symlink, symlinkat
        std::string gp, target = (const char*)a0;
        if (long long e = nr == 88 ? at_path(-100, (const char*)a1, false, &gp) : at_path((int)a1, (const char*)a2, false, &gp)) RET(e);
        if (path_exists(gp)) RET(-17);
        g_symlinks[gp] = target;
        save_symlinks();
        RET(0);
    }
    case 89: case 267: { // readlink, readlinkat
        u64 path = nr == 89 ? a0 : a1, buf = nr == 89 ? a1 : a2, len = nr == 89 ? a2 : a3;
        std::string gp, target;
        if (long long e = at_path(nr == 89 ? -100 : (int)a0, (const char*)path, false, &gp)) RET(e);
        std::string self = "/proc/" + std::to_string(g_pid) + "/";
        if (gp.compare(0, self.size(), self) == 0) gp = "/proc/self/" + gp.substr(self.size());
        if (gp == "/proc/self") target = std::to_string(g_pid);
        else if (gp == "/proc/self/exe") target = g_exe_guest_path;
        else if (gp == "/proc/self/cwd") target = g_cwd;
        else if (gp == "/proc/self/root") target = "/";
        else if (gp.rfind("/proc/self/fd/", 0) == 0) {
            std::lock_guard<std::mutex> lk(g_fd_mu);
            auto it = g_fds.find(atoi(gp.c_str() + 14));
            if (it == g_fds.end()) RET(-2);
            target = it->second.is_tty ? "/dev/tty" : it->second.guest_path;
        } else {
            auto it = g_symlinks.find(gp);
            if (it == g_symlinks.end()) RET(path_exists(gp) ? -22 : -2);
            target = it->second;
        }
        size_t n = std::min<size_t>(target.size(), len);
        memcpy((void*)buf, target.data(), n);
        RET(n);
    }
    case 90: case 92: case 94: case 268: case 260: case 452: { // chmod, chown, lchown, fchmodat, fchownat, fchmodat2: no modes are kept
        LinuxStat64 st;
        bool at = nr >= 260;
        RET(file_stat(at ? (int)a0 : -100, (const char*)(at ? a1 : a0), 0x1100, &st));
    }
    case 91: case 93: { FdView v; RET(fd_view((int)a0, &v) ? 0 : -9); } // fchmod, fchown
    case 280: { // utimensat
        HANDLE h;
        bool own = a1 != 0;
        if (own) {
            std::string gp;
            if (long long e = at_path((int)a0, (const char*)a1, !(a3 & 0x100), &gp)) RET(e);
            if (g_symlinks.count(gp)) RET(0);
            h = CreateFileA(guest_to_host(gp).c_str(), FILE_WRITE_ATTRIBUTES, 7, nullptr, OPEN_EXISTING, FILE_FLAG_BACKUP_SEMANTICS, nullptr);
            if (h == INVALID_HANDLE_VALUE) RET(win_errno());
        } else {
            FdView v;
            if (!fd_view((int)a0, &v)) RET(-9);
            h = v.h;
        }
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
        if (own) CloseHandle(h);
        RET(0);
    }
    case 188: case 189: case 190: case 197: case 198: case 199: RET(-95); // set/removexattr
    case 191: case 192: case 193: RET(-61);                               // getxattr: ENODATA
    case 194: case 195: case 196: RET(0);                                 // listxattr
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
        if (o.is_dir) { if (a2 == 0) o.dir_pos = (size_t)a1; RET(o.dir_pos); }
        if (o.is_pipe || o.is_tty) RET(-29);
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
    case 435: RET(-38); // clone3: callers fall back to clone
    case 59: RET(do_execve(c, (const char*)a0, (char**)a1, (char**)a2));
    case 61: RET(do_wait4(c, (int)a0, (u32*)a1, a2, a3));
    case 60: if (c != g_main_ctx) return false; [[fallthrough]];
    case 231: exit_proc((int)(a0 & 0xFF) << 8);
    case 62: RET(do_kill((int)a0, (int)a1));
    case 200: case 234: { // tkill, tgkill
        u64 tid = nr == 200 ? a0 : a1;
        int sig = (int)(nr == 200 ? a1 : a2);
        if (sig < 0 || sig > 64) RET(-22);
        if (tid == c->tid) { if (sig) c->tpending.fetch_or(1ull << (sig - 1)); RET(0); }
        return nr == 234 ? false : (*ret = -3, true);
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
    case 128: { // rt_sigtimedwait: signals to the main thread or the process
        if (c != g_main_ctx) return false;
        u64 set = *(u64*)a0 & ~(1ull << 8);
        i64 end = a2 ? (i64)GetTickCount64() + ts_ms(a2) : -1;
        for (;;) {
            if (u64 hit = (c->tpending.load() | (u64)g_me->pending) & set) {
                int sig = (int)_tzcnt_u64(hit) + 1;
                c->tpending.fetch_and(~(1ull << (sig - 1)));
                InterlockedAnd64(&g_me->pending, ~(1ll << (sig - 1)));
                if (a1) { memset((void*)a1, 0, 128); *(i32*)a1 = sig; }
                RET(sig);
            }
            if (int sig = c->sigwait_sig.exchange(0)) { // tgkill from another thread
                if (a1) { memset((void*)a1, 0, 128); *(i32*)a1 = sig; }
                RET(sig);
            }
            if (interrupted(c)) RET(-4);
            i64 left = end < 0 ? 20 : end - (i64)GetTickCount64();
            if (left <= 0) RET(-11);
            HANDLE hs[] = {g_wake_ev, c->sigwait_ev};
            WaitForMultipleObjects(2, hs, FALSE, (DWORD)std::min<i64>(left, 20));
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
        }
        if (a2) *(u64*)a2 = old;
        RET(0);
    }
    case 127: *(u64*)a0 = (c->tpending.load() | (u64)g_me->pending) & c->sigmask; RET(0); // rt_sigpending
    case 130: case 34: { // rt_sigsuspend, pause
        if (nr == 130) {
            c->saved_mask = c->sigmask;
            c->has_saved_mask = true;
            c->sigmask = *(u64*)a0;
        }
        while (!interrupted(c)) WaitForSingleObject(g_wake_ev, 1000);
        RET(-4);
    }
    case 35: RET(do_sleep(c, ts_ms(a0), a1));
    case 230: { // clock_nanosleep
        i64 ms = ts_ms(a2);
        if (a1 & 1) { i64 now[2]; sys(c, 228, a0, (u64)now, 0, 0, 0, 0); ms -= ts_ms((u64)now); }
        RET(do_sleep(c, ms, (a1 & 1) ? 0 : a3));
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
    case 112: g_me->sid = g_me->pgid = (i32)g_pid; RET(g_pid); // setsid
    case 102: RET(g_cred.uid[0]);
    case 104: RET(g_cred.gid[0]);
    case 107: RET(g_cred.uid[1]);
    case 108: RET(g_cred.gid[1]);
    case 105: case 106: case 113: case 114: case 117: case 119: RET(set_ids(nr, (u32)a0, (u32)a1, (u32)a2));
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
        if (g_cred.uid[1]) RET(-1);
        if (a0 > 65536) RET(-22);
        g_cred.groups.assign((u32*)a1, (u32*)a1 + a0);
        RET(0);
    case 126: RET(0); // capset
    case 125: if (a1) memset((void*)a1, g_cred.uid[1] ? 0 : 0xFF, 24); RET(0); // capget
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
            if (res == 3) v[0] = 8 << 20;                 // RLIMIT_STACK
            if (res == 7) { v[0] = 1024; v[1] = 1 << 20; } // RLIMIT_NOFILE: programs close all of them
            if (res == 4) v[0] = 0;                       // RLIMIT_CORE
        }
        RET(0);
    }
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
    case 229: if (a1) { ((i64*)a1)[0] = 0; ((i64*)a1)[1] = 1; } RET(0); // clock_getres
    case 157: // prctl
        if (a0 == 15) { strncpy(g_comm, (const char*)a1, 15); RET(0); }
        if (a0 == 16) { memcpy((void*)a1, g_comm, 16); RET(0); }
        return false;
    }
    return false;
#undef RET
}
