// timer_create and its family: times that end with a signal. Included by linux_proc.inc; signal_watcher fires them.
struct PosixTimer { int clock, notify, sig, tid; u64 value; i64 at = 0, every = 0; }; // now_us() of the next expiry, 0 = off
static std::map<int, PosixTimer> g_timers; // of this process; a fork starts with none
static std::mutex g_timer_mu;
static int g_next_timer = 0;
static i64 ts_us(u64 ts); // linux_net.inc

static i64 next_timer() { // us until the next one, -1: none
    std::lock_guard<std::mutex> lk(g_timer_mu);
    i64 at = 0;
    for (auto& kv : g_timers) if (kv.second.at && (!at || kv.second.at < at)) at = kv.second.at;
    return at ? std::max<i64>(at - now_us(), 0) : -1;
}
static void fire_timers() {
    std::vector<PosixTimer> due;
    {
        std::lock_guard<std::mutex> lk(g_timer_mu);
        i64 now = now_us();
        for (auto& kv : g_timers) {
            PosixTimer& t = kv.second;
            if (!t.at || t.at > now) continue;
            due.push_back(t);
            t.at = t.every ? t.at + ((now - t.at) / t.every + 1) * t.every : 0;
        }
    }
    for (PosixTimer& t : due) {
        if (t.notify == 1 || !t.sig) continue; // SIGEV_NONE
        if (t.notify == 4) { // SIGEV_THREAD_ID, which is also how libraries make SIGEV_THREAD
            std::lock_guard<std::mutex> lk(g_threads_mu);
            for (Ctx* c : g_threads) if (c->tid == (u64)t.tid) { c->timer_value = t.value; c->timer_sig = t.sig; c->tpending.fetch_or(1ull << (t.sig - 1)); SetEvent(c->wake_ev); }
        } else InterlockedOr64(&g_me->pending, 1ll << (t.sig - 1));
    }
}
static bool timer_sys(Ctx* c, u64 nr, u64 a0, u64 a1, u64 a2, u64 a3, long long* ret) {
    auto done = [&](long long r) { *ret = r; return true; };
    if (nr == 222) { // timer_create(clock, event, id)
        PosixTimer t{(int)a0, 0, 14, 0, 0};
        if (a1) { t.value = *(u64*)a1; t.sig = ((i32*)a1)[2]; t.notify = ((i32*)a1)[3]; t.tid = ((i32*)a1)[4]; }
        if ((t.notify != 0 && t.notify != 1 && t.notify != 4) || t.sig < 0 || t.sig > 64) return done(-22);
        std::lock_guard<std::mutex> lk(g_timer_mu);
        int id = g_next_timer++;
        if (!a1) t.value = (u64)id;
        g_timers[id] = t;
        *(i32*)a2 = id;
        return done(0);
    }
    i64 clock = 0;
    std::unique_lock<std::mutex> lk(g_timer_mu);
    auto it = g_timers.find((int)a0);
    if (it == g_timers.end()) return done(-22);
    PosixTimer& t = it->second;
    if (nr == 223 || nr == 224) { // timer_settime(id, flags, new, old), timer_gettime(id, now)
        if (i64* old = (i64*)(nr == 223 ? a3 : a1)) {
            i64 left = t.at ? std::max<i64>(t.at - now_us(), 1) : 0;
            old[0] = t.every / 1000000; old[1] = t.every % 1000000 * 1000; old[2] = left / 1000000; old[3] = left % 1000000 * 1000;
        }
        if (nr == 224) return done(0);
        if (!a2) return done(-22);
        i64 first = ts_us(a2 + 16);
        t.every = ts_us(a2);
        if (first && (a1 & 1)) { i64 ts[2]; sys(c, 228, (u64)(i64)t.clock, (u64)ts, 0, 0, 0, 0); clock = ts_us((u64)ts); first = std::max<i64>(first - clock, 1); }
        t.at = first ? now_us() + first : 0;
        lk.unlock();
        SetEvent(g_sig_ev);
        return done(0);
    }
    if (nr == 226) g_timers.erase(it); // timer_delete
    return done(0);                    // timer_getoverrun: 0
}
