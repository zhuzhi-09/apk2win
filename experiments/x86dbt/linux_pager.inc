// Memory on demand. Included by linux_proc.inc.
//
// Linux gives a program memory when it touches it. Windows wants to know before, and counts it all;
// a fault that commits it later destroys data, because Windows writes the exception's record right
// below rsp, where leaf functions of the System V ABI keep some. But a debugger is told of a fault
// first, before anything is written there. So the first process is the debugger of all others: it
// commits what they touch in their lazy regions (see LazyRegion), and they never notice.
//
// Everything else goes on to the process as if there was no debugger.

static bool g_pager_trace = false;
static HANDLE g_debug_object = nullptr; // inherited, for attaching to the children of all

struct PagedProcess { HANDLE h; std::vector<LazyRegion> regions; u32 seq = 1; bool started = false; };

static bool pager_commit(HANDLE h, void* at, u64 len, u64 prot) {
    for (int i = 0; i < 3; i++) {
        if (VirtualAllocEx(h, at, len, MEM_COMMIT, win_prot(prot))) return true;
        if (GetLastError() != ERROR_COMMITMENT_LIMIT) return false;
        grow_page_file();
    }
    return false;
}
// 1: the access will work now. 0: it is not ours. -1: the list is being changed, look again.
static int pager_touch(PagedProcess& p, u64 addr, int access) { // 0 read, 1 write, 8 execute
    LazyExport x;
    SIZE_T got;
    if (!ReadProcessMemory(p.h, &g_lazy_export, &x, sizeof x, &got)) return 0;
    if (x.seq & 1) return -1;
    if (x.seq != p.seq) {
        p.regions.resize(x.n);
        if (x.n && !ReadProcessMemory(p.h, x.list, p.regions.data(), x.n * sizeof(LazyRegion), &got)) return 0;
        p.seq = x.seq;
    }
    auto r = std::upper_bound(p.regions.begin(), p.regions.end(), addr, [](u64 a, const LazyRegion& l) { return a < l.end; });
    if (r == p.regions.end() || addr < r->start || !(r->prot & (access == 1 ? 2 : access == 8 ? 4 : 7))) return 0;
    MEMORY_BASIC_INFORMATION mi;
    u64 page = addr & ~0xFFFull;
    if (!VirtualQueryEx(p.h, (void*)page, &mi, sizeof mi)) return 0;
    if (mi.State == MEM_COMMIT) { // another thread was first, or it is protected for another reason
        DWORD k = mi.Protect;
        return access == 1 ? k == PAGE_READWRITE || k == PAGE_EXECUTE_READWRITE : access == 8 ? (k & 0xF0) != 0 : (k & (PAGE_NOACCESS | PAGE_GUARD)) == 0;
    }
    if (mi.State != MEM_RESERVE) return 0;
    u64 from = std::max(page & ~0xFFFFull, r->start), to = std::min({(page & ~0xFFFFull) + 0x10000, r->end, (u64)mi.BaseAddress + mi.RegionSize});
    if (from < page && (!VirtualQueryEx(p.h, (void*)from, &mi, sizeof mi) || mi.State != MEM_RESERVE || (u64)mi.BaseAddress + mi.RegionSize < to)) from = page;
    return pager_commit(p.h, (void*)from, to - from, r->prot);
}
static DWORD pager_exception(PagedProcess& p, const DEBUG_EVENT& e) {
    const EXCEPTION_RECORD& x = e.u.Exception.ExceptionRecord;
    if (x.ExceptionCode == 0xC0000008 || x.ExceptionCode == 0xC0000235) return DBG_CONTINUE; // closing a wrong handle only raises these with a debugger
    if (x.ExceptionCode == EXCEPTION_ACCESS_VIOLATION && x.NumberParameters >= 2 && pager_touch(p, x.ExceptionInformation[1], (int)x.ExceptionInformation[0])) return DBG_CONTINUE;
    if (x.ExceptionCode == EXCEPTION_BREAKPOINT && !p.started) { p.started = true; return DBG_CONTINUE; } // ntdll greets the debugger
    // Now the record goes onto the thread's stack, which has to be there.
    if (HANDLE t = OpenThread(THREAD_GET_CONTEXT, FALSE, e.dwThreadId)) {
        CONTEXT c;
        c.ContextFlags = CONTEXT_CONTROL;
        if (GetThreadContext(t, &c)) for (u64 below : {8ull, 0x2000ull, 0x5000ull}) pager_touch(p, c.Rsp - below, 1);
        CloseHandle(t);
    }
    return DBG_EXCEPTION_NOT_HANDLED;
}
static DWORD WINAPI pager_main(LPVOID) {
    auto use = (void(NTAPI*)(HANDLE))GetProcAddress(GetModuleHandleA("ntdll.dll"), "DbgUiSetThreadDebugObject");
    use(g_debug_object);
    SetThreadPriority(GetCurrentThread(), THREAD_PRIORITY_HIGHEST);
    std::unordered_map<DWORD, PagedProcess> procs;
    for (DEBUG_EVENT e;;) {
        if (!WaitForDebugEvent(&e, INFINITE)) { Sleep(1); continue; }
        DWORD answer = DBG_CONTINUE;
        if (g_pager_trace) fprintf(stderr, "[pager] %lu.%lu event %lu %lx at %p, %llx\n", e.dwProcessId, e.dwThreadId, e.dwDebugEventCode, e.dwDebugEventCode == 1 ? e.u.Exception.ExceptionRecord.ExceptionCode : 0, e.dwDebugEventCode == 1 ? e.u.Exception.ExceptionRecord.ExceptionAddress : nullptr, e.dwDebugEventCode == 1 ? (unsigned long long)e.u.Exception.ExceptionRecord.ExceptionInformation[1] : 0);
        switch (e.dwDebugEventCode) {
        case CREATE_PROCESS_DEBUG_EVENT:
            if (e.u.CreateProcessInfo.hFile) CloseHandle(e.u.CreateProcessInfo.hFile);
            procs[e.dwProcessId].h = OpenProcess(PROCESS_VM_OPERATION | PROCESS_VM_READ | PROCESS_QUERY_INFORMATION, FALSE, e.dwProcessId);
            break;
        case LOAD_DLL_DEBUG_EVENT: if (e.u.LoadDll.hFile) CloseHandle(e.u.LoadDll.hFile); break;
        case EXIT_PROCESS_DEBUG_EVENT:
            if (auto it = procs.find(e.dwProcessId); it != procs.end()) { if (it->second.h) CloseHandle(it->second.h); procs.erase(it); }
            break;
        case EXCEPTION_DEBUG_EVENT: answer = pager_exception(procs[e.dwProcessId], e); break;
        }
        ContinueDebugEvent(e.dwProcessId, e.dwThreadId, answer);
    }
}
static void start_pager() {
    struct ObjAttr { ULONG len; HANDLE root; void* name; ULONG flags; void *sd, *qos; } oa{sizeof oa, nullptr, nullptr, 2 /* inherit */, nullptr, nullptr};
    auto create = (LONG(NTAPI*)(HANDLE*, ACCESS_MASK, void*, ULONG))GetProcAddress(GetModuleHandleA("ntdll.dll"), "NtCreateDebugObject");
    const char* env = getenv("X86DBT_PAGER");
    if (env && *env == '0') return;
    g_pager_trace = env && *env == '2';
    if (!create || create(&g_debug_object, 0x1F000F, &oa, 0) < 0) { g_debug_object = nullptr; return; }
    if (HANDLE t = CreateThread(nullptr, 256 << 10, pager_main, nullptr, STACK_SIZE_PARAM_IS_A_RESERVATION, nullptr)) CloseHandle(t);
}
// For a new process that has not run yet.
static bool pager_attach(HANDLE process) {
    static auto attach = (LONG(NTAPI*)(HANDLE, HANDLE))GetProcAddress(GetModuleHandleA("ntdll.dll"), "NtDebugActiveProcess");
    if (!g_debug_object || !attach) return false;
    LONG st = attach(process, g_debug_object);
    return st >= 0 || st == (LONG)0xC0000048; // it has the debugger of its parent already
}
