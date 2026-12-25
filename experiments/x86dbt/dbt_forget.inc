// Most code runs once, when a program starts; its translation, and what the translator keeps about it, would stay
// for as long as the program runs: 150 MB for Android's system server. Translating a block again takes 2 us. So when
// a process is quiet and has enough of it, everything is forgotten that it has translated itself, and what is still
// in use comes back. What it shares with the zygote stays. Included by dbt.cpp.
//
// A thread may be in the old code, and code has jumps to code. So first all ways into the old code are cut, also those
// from old to old: a thread there comes to dispatch() at the end of its block. Every thread notes there that it has
// seen the new state (Ctx::code_epoch). When all have, the memory goes.

static std::atomic<u32> g_code_epoch{0};
static thread_local u64 t_wanted = 0;        // the guest address of the last lookup_or_translate
static u64 own_code_size() { u64 n = 0; for (auto& s : g_slabs) if (!s.frozen) n += (u64)(s.cur - s.base); return n; } // under g_xlate_lock

// On the way out of dispatch(), or when a thread starts: `h` is the translation of t_wanted.
static u64 into_code(Ctx* c, u64 h) {
    for (;;) {
        c->in_code.store(1);
        u32 e = g_code_epoch.load();
        if (c->code_epoch == e) return h;
        c->in_code.store(0);
        c->code_epoch = e;
        TlsSetValue(g_tls_srsp_slot, nullptr); // the return that the last call expects may be old code
        h = lookup_or_translate(t_wanted);
    }
}

static void forget_code() {
    AcquireSRWLockExclusive(&g_xlate_lock);
    if (!g_retired.slabs.empty() || g_slabs.empty() || !g_pool.can_turn()) { ReleaseSRWLockExclusive(&g_xlate_lock); return; }
    auto old = [](u64 host) { for (auto& s : g_slabs) if (!s.frozen && host >= (u64)s.base && host < (u64)s.end) return true; return false; };
    auto goes = [](u64 guest) { return BlockSet::find_in(g_blocks.slots, guest) != nullptr; };
    // The direct jumps. Behind a jump's stub is where it leads.
    for (auto& page : g_page_in_edges.now) for (const InEdge& e : page.second) patch_rel32(e.site(), e.stub());
    for (auto& page : g_page_in_edges.old) for (const InEdge& e : page.second) {
        i32 now;
        memcpy(&now, e.site(), 4);
        if ((u64)e.site() + 4 + (i64)now == e.stub()) continue;
        if (goes(((DirectData*)(e.stub() + DIRECT_STUB_DATA))->next)) patch_rel32(e.site(), e.stub());
    }
    // The indirect ones. A slot of shared code keeps its target, and has to be found again.
    std::vector<std::pair<u64, PicUse>> keep;
    auto cut = [&](const auto& map, bool now) {
        for (auto& page : map) for (const PicUse& u : page.second) {
            u64 g = page.first + u.off, there, zero = 0;
            u8* at = u.site->base + u.site->imm[u.slot];
            bool site_goes = old((u64)u.site->base);
            if (now && !site_goes) keep.push_back({page.first, u});
            memcpy(&there, at, 8);
            if (there == g && (site_goes || goes(g))) memcpy(at, &zero, 8);
        }
    };
    cut(g_page_pics.now, true);
    cut(g_page_pics.old, false);
    for (u64 i = 0; i < TABLE_SIZE; i++) if (old(g_table[i])) g_table[i] = (u64)&g_no_block[1];
    for (auto it = g_pads.begin(); it != g_pads.end();) {
        bool mine = old((u64)it->first.slab);
        if (mine || old(it->first.target)) it = g_pads.erase(it); else ++it;
    }
    g_parked.clear();
    // The tables: the pool goes on somewhere else.
    std::vector<u64> written(g_translated_pages.now.begin(), g_translated_pages.now.end()), read_only(g_checked_ro_pages.now.begin(), g_checked_ro_pages.now.end());
    auto with_all = [](auto f) { f(g_blocks.slots); f(g_page_blocks.now); f(g_page_in_edges.now); f(g_page_pics.now); f(g_translated_pages.now); f(g_checked_ro_pages.now); };
    std::vector<CodeSlab> stay;
    for (auto& s : g_slabs) (s.frozen ? stay : g_retired.slabs).push_back(std::move(s));
    // What is empty in `old` has a little memory all the same, and that may be from here.
    auto with_old = [&](auto f) { f(g_page_blocks.old); f(g_page_in_edges.old); f(g_page_pics.old); f(g_translated_pages.old); f(g_checked_ro_pages.old); };
    with_all([](auto& x) { std::destroy_at(&x); });
    bool empty[5];
    int k = 0;
    with_old([&](auto& x) { if ((empty[k++] = x.empty())) std::destroy_at(&x); });
    g_retired.pool = g_pool.fresh;
    g_retired.pool_end = g_pool.committed;
    g_pool.turn();
    with_all([](auto& x) { std::construct_at(&x); });
    k = 0;
    with_old([&](auto& x) { if (empty[k++]) std::construct_at(&x); });
    g_slabs.swap(stay);
    g_blocks.used = 0;
    for (u64 p : written) g_translated_pages.now.insert(p);
    for (u64 p : read_only) g_checked_ro_pages.now.insert(p);
    for (auto& k : keep) g_page_pics.add(k.first, k.second);
    g_pic_sites = nullptr;
    g_pic_count = 0;
    g_code_epoch.fetch_add(1);
    ReleaseSRWLockExclusive(&g_xlate_lock);
}

// Gives the memory back when no thread is in the old code any more. False: later.
static bool drop_retired() {
    u32 e = g_code_epoch.load();
    {
        std::lock_guard<std::mutex> lk(g_threads_mu);
        for (Ctx* c : g_threads) if (c->in_code.load() && c->code_epoch != e) return false;
    }
    AcquireSRWLockExclusive(&g_xlate_lock);
    Retired r = std::move(g_retired);
    g_retired = {};
    ReleaseSRWLockExclusive(&g_xlate_lock);
    for (auto& s : r.slabs) VirtualFree(s.base, 0, MEM_RELEASE);
    if (r.pool_end > r.pool) VirtualFree(r.pool, (size_t)(r.pool_end - r.pool), MEM_DECOMMIT);
    r.slabs.clear(); // their lists were in the pool too, and the pool must still know that this part is not in use
    AcquireSRWLockExclusive(&g_xlate_lock);
    g_pool.turned();
    ReleaseSRWLockExclusive(&g_xlate_lock);
    return true;
}

// Called by the watcher of the process; returns after how many microseconds again, or -1: when there is more code.
static const bool g_forget_always = [] { const char* e = getenv("X86DBT_FORGET"); return e && *e == '2'; }(); // for tests: all the time, busy or not
static const u64 FORGET_FROM = g_forget_always ? 4 << 10 : 1536 << 10; // less than this is not worth it
static std::atomic<bool> g_code_grows{false};    // set at that size, for the watcher
static bool g_code_is_for_children = false;      // the zygote: every app begins with what it has
static i64 tend_code() {
    static const bool off = getenv("X86DBT_FORGET") && *getenv("X86DBT_FORGET") == '0', tell = getenv("X86DBT_EXIT") != nullptr;
    static u64 last_size = 0, last_cpu = 0, kept = 0;
    static ULONGLONG last_look = 0, next = 0;
    static u32 pause = 30000; // between two times
    if (off || g_code_is_for_children) return -1;
    if (!g_retired.slabs.empty()) return drop_retired() ? 5000000 : g_forget_always ? 1000 : 20000;
    if (g_forget_always) { Sleep(20); forget_code(); static std::atomic<u32> n{0}; if (tell && ++n % 20 == 0) fprintf(stderr, "[dbt] process %llu has forgotten its code %u times\n", (unsigned long long)g_pid, n.load()); return 1000; }
    if (!g_code_grows) return -1;
    ULONGLONG now = GetTickCount64();
    if (now - last_look < 4500) return 5000000;
    AcquireSRWLockShared(&g_xlate_lock);
    u64 size = own_code_size();
    ReleaseSRWLockShared(&g_xlate_lock);
    FILETIME a, b, k, u;
    GetProcessTimes(GetCurrentProcess(), &a, &b, &k, &u);
    u64 cpu = ((u64)k.dwHighDateTime << 32 | k.dwLowDateTime) + ((u64)u.dwHighDateTime << 32 | u.dwLowDateTime);
    bool quiet = last_look && size - std::min(size, last_size) < (32 << 10) && cpu - last_cpu < (now - last_look) * 10000 / 20; // 5 % of a processor
    if (!kept && now < next) kept = size; // what came back soon after the last time is in use
    last_size = size; last_cpu = cpu; last_look = now;
    if (!quiet || now < next || size < kept + FORGET_FROM) return quiet && now >= next ? 20000000 : 5000000;
    forget_code();
    if (tell) fprintf(stderr, "[dbt] process %llu (%s) forgets %llu KB of code\n", (unsigned long long)g_pid, g_comm, (unsigned long long)size >> 10);
    g_code_grows = false;
    next = now + pause;
    pause = std::min<u32>(pause * 2, 600000);
    kept = 0;
    last_look = 0;
    return 20000;
}
