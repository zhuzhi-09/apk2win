// Binder between guest processes. Included by linux_proc.inc.
//
// The first process of the session is the driver: it keeps nodes, references, transactions and
// buffers of all processes. Every guest thread that uses binder has a pipe to it, served by a
// thread there, and one more pipe per opened device tells it when the process is gone. What a
// process receives lies in a section that it maps read-only, as with the real driver; the sender's
// data is read straight from its memory. The rules follow Linux's drivers/android/binder.c.

enum : u32 {
    BC_TRANSACTION = 0x40406300, BC_REPLY = 0x40406301, BC_FREE_BUFFER = 0x40086303, BC_INCREFS = 0x40046304,
    BC_ACQUIRE = 0x40046305, BC_RELEASE = 0x40046306, BC_DECREFS = 0x40046307, BC_INCREFS_DONE = 0x40106308,
    BC_ACQUIRE_DONE = 0x40106309, BC_REGISTER_LOOPER = 0x630B, BC_ENTER_LOOPER = 0x630C, BC_EXIT_LOOPER = 0x630D,
    BC_REQUEST_DEATH = 0x400C630E, BC_CLEAR_DEATH = 0x400C630F, BC_DEAD_BINDER_DONE = 0x40086310,
    BC_TRANSACTION_SG = 0x40486311, BC_REPLY_SG = 0x40486312,
    BR_TRANSACTION = 0x80407202, BR_TRANSACTION_SEC = 0x80487202, BR_REPLY = 0x80407203, BR_DEAD_REPLY = 0x7205,
    BR_TRANSACTION_COMPLETE = 0x7206, BR_INCREFS = 0x80107207, BR_ACQUIRE = 0x80107208, BR_RELEASE = 0x80107209,
    BR_DECREFS = 0x8010720A, BR_NOOP = 0x720C, BR_SPAWN_LOOPER = 0x720D, BR_DEAD_BINDER = 0x8008720F,
    BR_CLEAR_DEATH_DONE = 0x80087210, BR_FAILED_REPLY = 0x7211,
    OBJ_BINDER = 0x73622A85, OBJ_WEAK_BINDER = 0x77622A85, OBJ_HANDLE = 0x73682A85, OBJ_WEAK_HANDLE = 0x77682A85,
    OBJ_FD = 0x66642A85, OBJ_FDA = 0x66646185, OBJ_PTR = 0x70742A85,
    TF_ONE_WAY = 1, FLAG_SECURITY_CTX = 0x1000,
};
struct FlatObject { u32 type, flags; u64 binder, cookie; };
// HIDL's data stays where it is and is copied along with the transaction. Pointers to it that lie
// in such a buffer, the parent, are corrected.
struct PtrObject { u32 type, flags; u64 buffer, length, parent, parent_offset; }; // flags 1: has a parent
struct FdaObject { u32 type, pad; u64 count, parent, parent_offset; };            // descriptors in a parent
static u64 b_object_size(u32 type) { return type == OBJ_PTR ? sizeof(PtrObject) : type == OBJ_FDA ? sizeof(FdaObject) : sizeof(FlatObject); }
static const u64 RAW_FD = 1ull << 63; // in FdWire::at: a bare number, not an object
struct TransactionData { u64 target, cookie; u32 code, flags; i32 pid; u32 euid; u64 data_size, offsets_size, buffer, offsets; };
static const char SECURITY_CONTEXT[] = "u:r:su:s0"; // SELinux is permissive, see selinux_file

enum BinderOp : u32 { B_OPEN, B_THREAD, B_IOCTL, B_WRITE_READ, B_MMAP, B_POLL, B_CANCEL };
struct BinderReq { u32 op, cmd, uid, nonblock; u64 a, b, c; u32 len, fds; }; // len bytes follow, among them the descriptors
struct BinderRep { i64 ret, consumed; u32 len, fds; };
// An open file on its way to another process. The handles are those of the driver's process.
struct FdWire {
    u64 at;                       // of the object: in the sender's memory, or in the receiver's buffer
    HANDLE h, section;
    u64 memfd_size;
    i32 sock, family, desc;
    u32 acc, path_len, data_len;
    u8 dgram, append, nonblock, dir, null, zero, random, memfd, vfile, pipe, outside, fence, bpf, fuse;
    u64 id;
};

// ---- Driver ----
struct BProc; struct BThread; struct BNode; struct BTxn;
typedef std::shared_ptr<BProc> BProcP;
typedef std::shared_ptr<BThread> BThreadP;
typedef std::shared_ptr<BNode> BNodeP;
typedef std::shared_ptr<BTxn> BTxnP;
struct BDeath { u64 cookie = 0; bool dead = false, cleared = false, queued = false; };
struct BRef { u32 desc; BNodeP node; int strong = 0, weak = 0; std::shared_ptr<BDeath> death; };
struct BWork {
    enum Type { TXN, COMPLETE, NODE, DEATH, ERROR_CMD } type;
    BTxnP txn; BNodeP node; std::shared_ptr<BDeath> death; u32 cmd = 0;
};
struct BNode {
    std::weak_ptr<BProc> proc;    // empty once the owner is gone
    u64 ptr, cookie;
    u32 flags = 0;
    int internal_strong = 0, local_strong = 0, local_weak = 0;
    bool has_strong = false, has_weak = false, queued = false, has_async = false;
    std::deque<BTxnP> async_todo;
    std::set<std::pair<BProc*, u32>> refs;
};
struct BBuffer { u64 off = 0, size = 0, data_size = 0, offsets_size = 0, extra = 0; BNodeP target; bool async = false, given = false; };
struct BTxn {
    BThreadP from; BProcP to_proc; BThreadP to_thread;
    BTxnP from_parent, to_parent;
    u64 buffer = 0;               // offset in the receiver's section
    u32 code = 0, flags = 0, uid = 0;
    i32 pid = 0;
    bool reply = false, sec = false;
    std::vector<std::pair<FdWire, Bytes>> fds;
};
struct BThread {
    BProcP proc; int tid = 0;
    HANDLE ev = CreateEventA(nullptr, FALSE, FALSE, nullptr);
    std::deque<BWork> todo;
    bool process_todo = false, waiting = false, looper = false, registered = false, polls = false, dead = false;
    BTxnP stack;
    ~BThread() { CloseHandle(ev); }
};
struct BContext { BNodeP manager; };
struct BProc {
    int pid = 0; u32 dev = 0; HANDLE process = nullptr, work_ev = nullptr;
    u8* view = nullptr; u64 base = 0, size = 0, async_used = 0;
    std::map<u64, BBuffer> buffers;           // by offset
    std::map<u64, BNodeP> nodes;              // by ptr
    std::map<u32, BRef> refs;
    std::map<BNode*, u32> desc_of;
    std::map<int, BThreadP> threads;
    std::deque<BWork> todo;
    std::vector<BThread*> waiting;            // for work of the process
    u32 max_threads = 0; int requested = 0, started = 0;
    bool dead = false;
};
static std::mutex g_bmu; // guards all of the driver
static BContext g_bctx[3];
static std::map<u64, BProcP> g_bprocs;
static u64 g_next_bproc = 1;

static void b_wake_proc(BProc& p) {
    if (!p.waiting.empty()) { BThread* t = p.waiting.back(); p.waiting.pop_back(); SetEvent(t->ev); }
    else if (p.work_ev) SetEvent(p.work_ev);
}
static void b_queue(BThread& t, BWork w, bool now = true) {
    t.todo.push_back(std::move(w));
    if (!now) return;
    t.process_todo = true;
    SetEvent(t.ev);
    if (t.polls && t.proc->work_ev) SetEvent(t.proc->work_ev);
}
static void b_queue(BProc& p, BWork w) { p.todo.push_back(std::move(w)); b_wake_proc(p); }

static void b_queue_node(const BNodeP& n, BThread* t) {
    if (n->queued) return;
    n->queued = true;
    BWork w{BWork::NODE}; w.node = n;
    if (t) b_queue(*t, std::move(w), false);
    else if (BProcP p = n->proc.lock()) b_queue(*p, std::move(w));
}
static void b_inc_node(const BNodeP& n, bool strong, bool internal, BThread* t) {
    if (strong) { internal ? n->internal_strong++ : n->local_strong++; if (!n->has_strong && t) b_queue_node(n, t); }
    else { if (!internal) n->local_weak++; if (!n->has_weak && t) b_queue_node(n, t); }
}
static void b_dec_node(const BNodeP& n, bool strong, bool internal) {
    if (strong) {
        internal ? n->internal_strong-- : n->local_strong--;
        if (n->local_strong || n->internal_strong) return;
    } else {
        if (!internal) n->local_weak--;
        if (n->local_weak || !n->refs.empty()) return;
    }
    BProcP p = n->proc.lock();
    if (p && (n->has_strong || n->has_weak)) b_queue_node(n, nullptr);
    else if (p && n->refs.empty() && !n->local_strong && !n->local_weak && !n->queued) p->nodes.erase(n->ptr);
}
static void b_inc_ref(BRef& r, bool strong, BThread* t) {
    int& k = strong ? r.strong : r.weak;
    if (!k++) b_inc_node(r.node, strong, true, t);
}
static BRef& b_ref_for(BProc& p, const BNodeP& n) {
    if (auto it = p.desc_of.find(n.get()); it != p.desc_of.end()) return p.refs[it->second];
    u32 d = n == g_bctx[p.dev].manager ? 0 : 1;
    while (p.refs.count(d)) d++;
    BRef& r = p.refs[d];
    r.desc = d; r.node = n;
    p.desc_of[n.get()] = d;
    n->refs.insert({&p, d});
    return r;
}
static void b_drop_ref(BProc& p, u32 desc) {
    auto it = p.refs.find(desc);
    BRef r = it->second;
    p.refs.erase(it);
    p.desc_of.erase(r.node.get());
    r.node->refs.erase({&p, desc});
    if (r.strong) b_dec_node(r.node, true, true);
    b_dec_node(r.node, false, true);
}
static bool b_dec_ref(BProc& p, u32 desc, bool strong) {
    auto it = p.refs.find(desc);
    if (it == p.refs.end()) return false;
    BRef& r = it->second;
    if (strong) { if (!r.strong) return false; if (!--r.strong) b_dec_node(r.node, true, true); }
    else { if (!r.weak) return false; r.weak--; }
    if (!r.strong && !r.weak) b_drop_ref(p, desc);
    return true;
}

static void b_close_fd(FdWire& w) {
    if (w.h) CloseHandle(w.h);
    if (w.section) CloseHandle(w.section);
    if (w.sock) { std::lock_guard<std::mutex> lk(g_net_mu); auto& own = g_sock_owners[-1]; if (auto it = own.find(w.sock); it != own.end()) { own.erase(it); drop_ref_locked(w.sock); } }
    if (w.desc) InterlockedDecrement(&g_sh->descs[w.desc].refs);
    w = {};
}

// Gives back the references that the objects in a buffer hold, up to `count` of them.
static void b_release_objects(BProc& p, BBuffer& b, u64 count) {
    u64* offs = (u64*)(p.view + b.off + ((b.data_size + 7) & ~7ull));
    for (u64 i = 0; i < count; i++) {
        FlatObject* o = (FlatObject*)(p.view + b.off + offs[i]);
        bool strong = o->type == OBJ_BINDER || o->type == OBJ_HANDLE;
        if (o->type == OBJ_BINDER || o->type == OBJ_WEAK_BINDER) { auto it = p.nodes.find(o->binder); if (it != p.nodes.end()) { BNodeP n = it->second; b_dec_node(n, strong, false); } }
        else if (o->type == OBJ_HANDLE || o->type == OBJ_WEAK_HANDLE) b_dec_ref(p, (u32)o->binder, strong);
    }
    if (b.target) { BNodeP n = b.target; b.target = nullptr; b_dec_node(n, true, false); }
}
static void b_free_buffer(BProc& p, u64 off) {
    auto it = p.buffers.find(off);
    if (it == p.buffers.end()) return;
    BBuffer b = it->second;
    if (b.async && b.target) { // the next one-way call to the same object
        BNodeP n = b.target;
        if (n->async_todo.empty()) n->has_async = false;
        else { BWork w{BWork::TXN}; w.txn = n->async_todo.front(); n->async_todo.pop_front(); b_queue(p, std::move(w)); }
    }
    b_release_objects(p, b, b.offsets_size / 8);
    if (b.async) p.async_used -= b.size;
    p.buffers.erase(off);
}
static bool b_alloc(BProc& p, u64 size, bool async, u64* off) {
    size = std::max<u64>((size + 7) & ~7ull, 8);
    if (!p.view || size > p.size || (async && p.async_used + size > p.size / 2)) return false;
    u64 at = 0;
    for (auto& kv : p.buffers) { if (kv.first - at >= size) break; at = kv.first + kv.second.size; }
    if (at + size > p.size) return false;
    BBuffer& b = p.buffers[at];
    b.off = at; b.size = size; b.async = async;
    if (async) p.async_used += size;
    *off = at;
    return true;
}

static void b_error(BThread& t, u32 cmd) { BWork w{BWork::ERROR_CMD}; w.cmd = cmd; b_queue(t, std::move(w)); }
static void b_pop(BThread& t, const BTxnP& x) { if (t.stack == x) t.stack = x->from_parent; }
// Tells whoever waits for the answer to `t` that there will be none.
static void b_fail_reply(BTxnP t, u32 cmd) {
    for (; t && !(t->flags & TF_ONE_WAY); t = t->from_parent) {
        BThreadP from = t->from;
        if (from && !from->dead) { b_pop(*from, t); t->from = nullptr; b_error(*from, cmd); return; }
    }
}
static void b_drop_txn(BTxnP t) { // it was not delivered
    if (t->to_proc && !t->to_proc->dead) b_free_buffer(*t->to_proc, t->buffer);
    for (auto& f : t->fds) b_close_fd(f.first);
    t->fds.clear();
    if (!t->reply) b_fail_reply(t, BR_DEAD_REPLY);
}
static void b_drop_work(std::deque<BWork>& todo) {
    std::deque<BWork> q;
    q.swap(todo);
    for (auto& w : q) { if (w.type == BWork::TXN) b_drop_txn(w.txn); if (w.type == BWork::NODE) w.node->queued = false; }
}

// Translates one object of a transaction for the receiver. False: the transaction fails.
static bool b_translate(BThread& t, BProc& to, FlatObject* o) {
    BProc& p = *t.proc;
    bool strong = o->type == OBJ_BINDER || o->type == OBJ_HANDLE;
    BNodeP n;
    if (o->type == OBJ_BINDER || o->type == OBJ_WEAK_BINDER) {
        BNodeP& slot = p.nodes[o->binder];
        if (!slot) { slot = std::make_shared<BNode>(); slot->proc = t.proc; slot->ptr = o->binder; slot->cookie = o->cookie; slot->flags = o->flags; }
        if (slot->cookie != o->cookie) return false;
        n = slot;
    } else {
        auto it = p.refs.find((u32)o->binder);
        if (it == p.refs.end()) return false;
        n = it->second.node;
        if (n->proc.lock().get() == &to) { // it comes home
            o->type = strong ? OBJ_BINDER : OBJ_WEAK_BINDER;
            o->binder = n->ptr; o->cookie = n->cookie;
            b_inc_node(n, strong, false, nullptr);
            return true;
        }
    }
    BRef& r = b_ref_for(to, n);
    b_inc_ref(r, strong, &t);
    o->type = strong ? OBJ_HANDLE : OBJ_WEAK_HANDLE;
    o->binder = r.desc; o->cookie = 0;
    return true;
}

static void b_transaction(BThreadP t, const TransactionData& d, u64 extra, bool reply, u32 uid, std::vector<std::pair<FdWire, Bytes>>& fds) {
    BProc& p = *t->proc;
    BTxnP answered, x = std::make_shared<BTxn>();
    BThreadP to_thread;
    BProcP to;
    BNodeP node;
    bool oneway = !reply && (d.flags & TF_ONE_WAY);
    u32 err = BR_FAILED_REPLY;
    auto fail = [&](u32 cmd) {
        for (auto& f : x->fds) b_close_fd(f.first);
        if (reply) { b_error(*t, BR_TRANSACTION_COMPLETE); if (answered) b_fail_reply(answered, cmd); }
        else b_error(*t, cmd);
    };
    if (reply) {
        answered = t->stack;
        if (!answered || answered->to_thread != t) { b_error(*t, BR_FAILED_REPLY); return; }
        t->stack = answered->to_parent;
        to_thread = answered->from;
        if (!to_thread || to_thread->dead || to_thread->proc->dead) { answered->from = nullptr; fail(BR_DEAD_REPLY); return; }
        to = to_thread->proc;
    } else {
        if ((u32)d.target) { if (auto it = p.refs.find((u32)d.target); it != p.refs.end() && it->second.strong) node = it->second.node; else { fail(BR_FAILED_REPLY); return; } }
        else if (!(node = g_bctx[p.dev].manager)) { fail(BR_DEAD_REPLY); return; }
        to = node->proc.lock();
        if (!to || to->dead) { fail(BR_DEAD_REPLY); return; }
        if (to.get() == &p && !(u32)d.target) { fail(BR_FAILED_REPLY); return; }
        if (!oneway) for (BTxnP y = t->stack; y; y = y->from_parent) if (y->from && y->from->proc == to) to_thread = y->from; // it waits for us: calls back into the same thread
    }
    for (auto it = fds.begin(); it != fds.end();) { // those of this transaction
        if (it->first.at >= d.buffer && it->first.at < d.buffer + d.data_size) { x->fds.push_back(std::move(*it)); it = fds.erase(it); }
        else ++it;
    }
    bool sec = node && (node->flags & FLAG_SECURITY_CTX);
    u64 data = (d.data_size + 7) & ~7ull, offs = d.offsets_size, off = 0;
    extra = (extra + 7) & ~7ull;
    if (d.data_size > (64 << 20) || extra > (64 << 20) || (offs & 7) || offs > d.data_size || !b_alloc(*to, data + offs + extra + (sec ? 16 : 0), oneway, &off)) { fail(BR_FAILED_REPLY); return; }
    BBuffer& b = to->buffers[off];
    b.data_size = d.data_size; b.offsets_size = offs; b.extra = extra;
    u8* at = to->view + off;
    SIZE_T n = 0;
    bool ok = (!d.data_size || ReadProcessMemory(p.process, (void*)d.buffer, at, d.data_size, &n)) &&
              (!offs || ReadProcessMemory(p.process, (void*)d.offsets, at + data, offs, &n));
    u64 done = 0, low = 0, more = data + offs; // where the next extra buffer goes
    std::vector<u64> from(offs / 8);           // where they were at the sender
    auto parent = [&](u64 i, u64 offset, u64 size) -> u8* { // that part of an earlier buffer
        if (i >= done) return nullptr;
        PtrObject* q = (PtrObject*)(at + ((u64*)(at + data))[i]);
        return q->type == OBJ_PTR && offset <= q->length && size <= q->length - offset ? to->view + (q->buffer - to->base) + offset : nullptr;
    };
    for (; ok && done < offs / 8; done++) {
        u64 o = ((u64*)(at + data))[done];
        if (o < low || (o & 3) || o + sizeof(FlatObject) > d.data_size || o + b_object_size(*(u32*)(at + o)) > d.data_size) { ok = false; break; }
        low = o + b_object_size(*(u32*)(at + o));
        FlatObject* f = (FlatObject*)(at + o);
        if (f->type == OBJ_PTR) {
            PtrObject* q = (PtrObject*)f;
            if (q->length > data + offs + extra - more || (q->length && !ReadProcessMemory(p.process, (void*)q->buffer, at + more, q->length, &n))) { ok = false; break; }
            from[done] = q->buffer;
            q->buffer = to->base + off + more;
            more += (q->length + 7) & ~7ull;
            if (q->flags & 1) {
                u8* w = parent(q->parent, q->parent_offset, 8);
                if (!w) { ok = false; break; }
                *(u64*)w = q->buffer;
            }
            continue;
        }
        if (f->type == OBJ_FDA) {
            FdaObject* q = (FdaObject*)f;
            u8* w = q->count > 1024 ? nullptr : parent(q->parent, q->parent_offset, q->count * 4);
            if (!w) { ok = false; break; }
            for (u64 i = 0; ok && i < q->count; i++) {
                u64 was = from[q->parent] + q->parent_offset + i * 4;
                auto it = std::find_if(fds.begin(), fds.end(), [&](auto& k) { return k.first.at == was; });
                if (it == fds.end()) { ok = false; break; }
                it->first.at = RAW_FD | (u64)(w + i * 4 - to->view);
                x->fds.push_back(std::move(*it));
                fds.erase(it);
            }
            if (!ok) break;
            continue;
        }
        if (f->type == OBJ_FD) {
            FdWire* w = nullptr;
            for (auto& k : x->fds) if (k.first.at == d.buffer + o) w = &k.first;
            if (!w) { ok = false; break; }
            w->at = off + o;
        } else if (!b_translate(*t, *to, f)) { ok = false; break; }
    }
    if (!ok) {
        b_release_objects(*to, b, done);
        if (b.async) to->async_used -= b.size;
        to->buffers.erase(off);
        fail(err);
        return;
    }
    if (sec) memcpy(at + data + offs + extra, SECURITY_CONTEXT, sizeof SECURITY_CONTEXT);
    x->to_proc = to; x->buffer = off; x->code = d.code; x->flags = d.flags; x->uid = uid; x->reply = reply; x->sec = sec;
    x->pid = oneway ? 0 : p.pid;
    BWork complete{BWork::COMPLETE}, w{BWork::TXN};
    w.txn = x;
    if (reply) {
        b_queue(*t, std::move(complete));
        b_pop(*to_thread, answered);
        b_queue(*to_thread, std::move(w));
        return;
    }
    b_inc_node(node, true, false, nullptr);
    b.target = node;
    if (oneway) {
        b_queue(*t, std::move(complete));
        if (node->has_async) { node->async_todo.push_back(x); return; }
        node->has_async = true;
        b_queue(*to, std::move(w));
        return;
    }
    b_queue(*t, std::move(complete), false); // goes along with the answer
    x->from = t;
    x->from_parent = t->stack;
    t->stack = x;
    if (to_thread) b_queue(*to_thread, std::move(w)); else b_queue(*to, std::move(w));
}

static void b_queue_death(BProc& p, const std::shared_ptr<BDeath>& d) {
    if (d->queued) return;
    d->queued = true;
    BWork w{BWork::DEATH}; w.death = d;
    b_queue(p, std::move(w));
}

// Carries out the commands in [q, end) and returns how many bytes were used.
static i64 b_write(BThreadP t, const u8* q, const u8* end, u32 uid, std::vector<std::pair<FdWire, Bytes>>& fds, i64* ret) {
    BProc& p = *t->proc;
    const u8* start = q;
    while (end - q >= 4) {
        u32 cmd = *(u32*)q, size = cmd >> 16 & 0x3FFF;
        if ((u64)(end - q) < 4 + size) { *ret = -14; break; }
        const u8* a = q + 4;
        u32 h = size >= 4 ? *(u32*)a : 0;
        u64 ptr = size >= 8 ? *(u64*)a : 0;
        switch (cmd) {
        case BC_TRANSACTION: case BC_REPLY: case BC_TRANSACTION_SG: case BC_REPLY_SG: {
            TransactionData d;
            memcpy(&d, a, sizeof d);
            b_transaction(t, d, cmd == BC_TRANSACTION_SG || cmd == BC_REPLY_SG ? *(u64*)(a + sizeof d) : 0, cmd == BC_REPLY || cmd == BC_REPLY_SG, uid, fds);
            break;
        }
        case BC_FREE_BUFFER: if (ptr >= p.base && ptr < p.base + p.size) if (auto it = p.buffers.find(ptr - p.base); it != p.buffers.end() && it->second.given) b_free_buffer(p, ptr - p.base); break;
        case BC_INCREFS: case BC_ACQUIRE: {
            bool strong = cmd == BC_ACQUIRE;
            auto it = p.refs.find(h);
            if (it != p.refs.end()) b_inc_ref(it->second, strong, nullptr);
            else if (!h && g_bctx[p.dev].manager && g_bctx[p.dev].manager->proc.lock().get() != &p) b_inc_ref(b_ref_for(p, g_bctx[p.dev].manager), strong, nullptr);
            break;
        }
        case BC_RELEASE: b_dec_ref(p, h, true); break;
        case BC_DECREFS: b_dec_ref(p, h, false); break;
        case BC_INCREFS_DONE: case BC_ACQUIRE_DONE: if (auto it = p.nodes.find(ptr); it != p.nodes.end()) { BNodeP n = it->second; b_dec_node(n, cmd == BC_ACQUIRE_DONE, false); } break;
        case BC_REGISTER_LOOPER: t->registered = true; if (p.requested) { p.requested--; p.started++; } break;
        case BC_ENTER_LOOPER: t->looper = true; break;
        case BC_EXIT_LOOPER: t->looper = t->registered = false; break;
        case BC_REQUEST_DEATH: case BC_CLEAR_DEATH: {
            u64 cookie;
            memcpy(&cookie, a + 4, 8);
            auto it = p.refs.find(h);
            if (it == p.refs.end()) break;
            BRef& r = it->second;
            if (cmd == BC_REQUEST_DEATH) {
                if (r.death) break;
                r.death = std::make_shared<BDeath>();
                r.death->cookie = cookie;
                if (r.node->proc.expired()) { r.death->dead = true; b_queue_death(p, r.death); }
            } else if (r.death && r.death->cookie == cookie) {
                auto d = r.death;
                r.death = nullptr;
                d->cleared = true;
                b_queue_death(p, d);
            }
            break;
        }
        case BC_DEAD_BINDER_DONE: break;
        default: *ret = -22; return q - start;
        }
        q += 4 + size;
    }
    return q - start;
}

static bool b_takes_proc_work(BThread& t) { return !t.stack && t.todo.empty(); }
static bool b_has_work(BThread& t, bool any) { return t.process_todo || (any && !t.proc->todo.empty()); }

// Fills the read buffer. False: nothing but the leading BR_NOOP so far. `any`: the thread had
// nothing of its own to do when it came, so it also takes work of the process.
static bool b_read(BThreadP t, bool any, Bytes& out, size_t room, std::vector<std::pair<FdWire, Bytes>>& fds) {
    BProc& p = *t->proc;
    auto put = [&](u32 cmd, const void* d, size_t n) { out.insert(out.end(), (u8*)&cmd, (u8*)&cmd + 4); out.insert(out.end(), (const u8*)d, (const u8*)d + n); };
    if (out.empty()) put(BR_NOOP, nullptr, 0);
    while (room >= out.size() + 4 + 72) {
        std::deque<BWork>* q;
        if (!t->todo.empty()) q = &t->todo;
        else if (!p.todo.empty() && any) q = &p.todo;
        else { t->process_todo = false; break; }
        BWork w = std::move(q->front());
        q->pop_front();
        if (t->todo.empty()) t->process_todo = false;
        if (w.type == BWork::COMPLETE) { put(BR_TRANSACTION_COMPLETE, nullptr, 0); continue; }
        if (w.type == BWork::ERROR_CMD) { put(w.cmd, nullptr, 0); continue; }
        if (w.type == BWork::DEATH) {
            auto d = w.death;
            d->queued = false;
                    if (d->dead && !d->cleared) { put(BR_DEAD_BINDER, &d->cookie, 8); break; }
            if (d->cleared) put(BR_CLEAR_DEATH_DONE, &d->cookie, 8);
            continue;
        }
        if (w.type == BWork::NODE) {
            BNodeP n = w.node;
            n->queued = false;
            bool strong = n->internal_strong || n->local_strong, weak = !n->refs.empty() || n->local_weak || strong;
            bool had_strong = n->has_strong, had_weak = n->has_weak;
            u64 id[2] = {n->ptr, n->cookie};
            if (weak && !had_weak) { n->has_weak = true; n->local_weak++; put(BR_INCREFS, id, 16); }
            if (strong && !had_strong) { n->has_strong = true; n->local_strong++; put(BR_ACQUIRE, id, 16); }
            if (!strong && had_strong) { n->has_strong = false; put(BR_RELEASE, id, 16); }
            if (!weak && had_weak) { n->has_weak = false; put(BR_DECREFS, id, 16); }
            if (!weak && !strong) p.nodes.erase(n->ptr);
            continue;
        }
        BTxnP x = w.txn;
        BBuffer& b = p.buffers[x->buffer];
        b.given = true;
        struct { TransactionData d; u64 sec; } r{};
        if (b.target) { r.d.target = b.target->ptr; r.d.cookie = b.target->cookie; }
        r.d.code = x->code; r.d.flags = x->flags; r.d.pid = x->pid; r.d.euid = x->uid;
        r.d.data_size = b.data_size; r.d.offsets_size = b.offsets_size;
        r.d.buffer = p.base + b.off;
        r.d.offsets = r.d.buffer + ((b.data_size + 7) & ~7ull);
        r.sec = r.d.offsets + b.offsets_size + b.extra;
        put(x->reply ? BR_REPLY : x->sec ? BR_TRANSACTION_SEC : BR_TRANSACTION, &r, x->sec ? sizeof r : sizeof r.d);
        for (auto& f : x->fds) fds.push_back(std::move(f));
        x->fds.clear();
        if (!x->reply && !(x->flags & TF_ONE_WAY)) { x->to_thread = t; x->to_parent = t->stack; t->stack = x; }
        break;
    }
    if (out.size() == 4) return false;
    if (!p.requested && p.waiting.empty() && p.started < (int)p.max_threads && (t->looper || t->registered)) { // somebody has to take the next call
        p.requested++;
        u32 spawn = BR_SPAWN_LOOPER;
        memcpy(out.data(), &spawn, 4); // in place of the BR_NOOP
    }
    return true;
}

static void b_thread_gone(BThreadP t) {
    BProc& p = *t->proc;
    t->dead = true;
    p.waiting.erase(std::remove(p.waiting.begin(), p.waiting.end(), t.get()), p.waiting.end());
    BTxnP top = t->stack;
    if (top && top->to_thread == t) b_fail_reply(top, BR_DEAD_REPLY);
    for (BTxnP x = top; x;) {
        if (x->to_thread == t) { x->to_thread = nullptr; BTxnP next = x->to_parent; x->to_parent = nullptr; x = next; }
        else if (x->from == t) { x->from = nullptr; x = x->from_parent; }
        else break;
    }
    t->stack = nullptr;
    b_drop_work(t->todo);
    if (auto it = p.threads.find(t->tid); it != p.threads.end() && it->second == t) p.threads.erase(it);
    if (!p.todo.empty()) b_wake_proc(p); // it may have been woken for this
}
static void b_proc_gone(BProcP p) {
    p->dead = true;
    if (BNodeP m = g_bctx[p->dev].manager; m && m->proc.lock() == p) g_bctx[p->dev].manager = nullptr;
    while (!p->threads.empty()) b_thread_gone(BThreadP(p->threads.begin()->second));
    b_drop_work(p->todo);
    std::vector<std::pair<BProc*, std::shared_ptr<BDeath>>> deaths;
    for (auto& kv : p->nodes) {
        BNodeP n = kv.second;
        n->proc.reset();
        for (auto& r : n->refs) if (auto d = r.first->refs[r.second].death; d && r.first != p.get()) { d->dead = true; deaths.push_back({r.first, d}); }
        std::deque<BTxnP> q;
        q.swap(n->async_todo);
        for (auto& x : q) for (auto& f : x->fds) b_close_fd(f.first);
    }
    for (auto& d : deaths) b_queue_death(*d.first, d.second);
    while (!p->refs.empty()) b_drop_ref(*p, p->refs.begin()->first);
    p->nodes.clear();
    p->buffers.clear();
    if (p->view) UnmapViewOfFile(p->view);
    if (p->work_ev) CloseHandle(p->work_ev);
    CloseHandle(p->process);
    p->view = nullptr; p->work_ev = nullptr;
}

// One end of a pipe with messages of a fixed head and `len` bytes behind it.
struct BinderPipe {
    HANDLE h = INVALID_HANDLE_VALUE, ev = nullptr;
    OVERLAPPED ov{};
    bool pending = false, broken = false;
    Bytes in;                     // what came so far
    u8 chunk[16384];
    void start() {
        if (pending || broken) return;
        ov = {};
        ov.hEvent = ev;
        if (ReadFile(h, chunk, sizeof chunk, nullptr, &ov) || GetLastError() == ERROR_IO_PENDING) pending = true;
        else broken = true;
    }
    // Sleeping and being woken takes longer than most answers do. True: something came.
    bool spin(const bool* also = nullptr) {
        static const i64 limit = [] { LARGE_INTEGER f; QueryPerformanceFrequency(&f); return f.QuadPart * 40 / 1000000; }();
        LARGE_INTEGER t0, t;
        QueryPerformanceCounter(&t0);
        do {
            for (int i = 0; i < 16; i++) _mm_pause();
            if (HasOverlappedIoCompleted(&ov) || (also && *(volatile const bool*)also)) return true;
            QueryPerformanceCounter(&t);
        } while (t.QuadPart - t0.QuadPart < limit);
        return false;
    }
    void finish() { // after `ev` was set
        DWORD n = 0;
        pending = false;
        if (GetOverlappedResult(h, &ov, &n, TRUE) && n) in.insert(in.end(), chunk, chunk + n); else broken = true;
    }
    template <class H> bool ready(H* head) {
        if (in.size() < sizeof(H)) return false;
        memcpy(head, in.data(), sizeof(H));
        return in.size() >= sizeof(H) + head->len;
    }
    template <class H> Bytes take(const H& head) {
        Bytes b(in.begin() + sizeof(H), in.begin() + sizeof(H) + head.len);
        in.erase(in.begin(), in.begin() + sizeof(H) + head.len);
        return b;
    }
    bool send(const Bytes& m) {
        OVERLAPPED o{};
        o.hEvent = CreateEventA(nullptr, TRUE, FALSE, nullptr);
        DWORD n = 0;
        bool ok = (WriteFile(h, m.data(), (DWORD)m.size(), nullptr, &o) || GetLastError() == ERROR_IO_PENDING) && GetOverlappedResult(h, &o, &n, TRUE) && n == m.size();
        CloseHandle(o.hEvent);
        return ok;
    }
    void close() {
        if (pending) { CancelIoEx(h, &ov); DWORD n; GetOverlappedResult(h, &ov, &n, TRUE); pending = false; }
        if (h != INVALID_HANDLE_VALUE) CloseHandle(h);
        if (ev) CloseHandle(ev);
        h = INVALID_HANDLE_VALUE; ev = nullptr;
    }
};
static std::string binder_pipe_name() { return "\\\\.\\pipe\\x86dbt-binder-" + std::to_string(g_root_winpid); }

static void put_fds(Bytes& m, std::vector<std::pair<FdWire, Bytes>>& fds) {
    for (auto& f : fds) { m.insert(m.end(), (u8*)&f.first, (u8*)&f.first + sizeof(FdWire)); m.insert(m.end(), f.second.begin(), f.second.end()); }
}
static std::vector<std::pair<FdWire, Bytes>> get_fds(const u8* q, const u8* end, u32 count) {
    std::vector<std::pair<FdWire, Bytes>> v;
    for (; count-- && (size_t)(end - q) >= sizeof(FdWire);) {
        FdWire w;
        memcpy(&w, q, sizeof w);
        q += sizeof w;
        size_t n = std::min<size_t>(w.path_len + w.data_len, end - q);
        v.push_back({w, Bytes(q, q + n)});
        q += n;
    }
    return v;
}

static DWORD WINAPI binder_client(LPVOID arg) {
    auto pipe = std::make_unique<BinderPipe>();
    pipe->h = (HANDLE)arg;
    pipe->ev = CreateEventA(nullptr, TRUE, FALSE, nullptr);
    BProcP owned, p;              // `owned`: this is the pipe that lives as long as the process has the device open
    BThreadP t;
    BinderReq q;
    auto answer = [&](i64 ret, i64 consumed = 0, const Bytes& data = {}, u32 fds = 0) { return pipe->send(pack(BinderRep{ret, consumed, (u32)data.size(), fds}, data, {})); };
    for (;;) {
        while (!pipe->broken && !pipe->ready(&q)) { pipe->start(); if (pipe->broken) break; pipe->spin(); WaitForSingleObject(pipe->ev, INFINITE); pipe->finish(); }
        if (pipe->broken) break;
        Bytes data = pipe->take(q);
        if (q.op == B_CANCEL) continue; // crossed our answer
        if (q.op == B_OPEN) { // a: Windows process id, b: its event, c: guest process id
            owned = std::make_shared<BProc>();
            owned->process = OpenProcess(PROCESS_DUP_HANDLE | PROCESS_VM_READ, FALSE, (DWORD)q.a);
            owned->pid = (int)q.c;
            owned->dev = q.cmd;
            if (!owned->process || !DuplicateHandle(owned->process, (HANDLE)q.b, GetCurrentProcess(), &owned->work_ev, 0, FALSE, DUPLICATE_SAME_ACCESS)) { answer(-12); break; }
            u64 id;
            { std::lock_guard<std::mutex> lk(g_bmu); id = g_next_bproc++; g_bprocs[id] = owned; }
            answer((i64)id);
            continue;
        }
        if (q.op == B_THREAD) { // a: the process as numbered above, b: thread id
            std::lock_guard<std::mutex> lk(g_bmu);
            auto it = g_bprocs.find(q.a);
            if (it == g_bprocs.end()) break;
            p = it->second;
            t = std::make_shared<BThread>();
            t->proc = p;
            t->tid = (int)q.b;
            p->threads[t->tid] = t;
            continue; // no answer
        }
        if (!t) break;
        if (q.op == B_MMAP) { // a: its section, b: size, c: where it sees it
            HANDLE sec = nullptr;
            std::lock_guard<std::mutex> lk(g_bmu);
            if (!p->view && DuplicateHandle(p->process, (HANDLE)q.a, GetCurrentProcess(), &sec, 0, FALSE, DUPLICATE_SAME_ACCESS)) {
                p->view = (u8*)MapViewOfFile(sec, FILE_MAP_WRITE, 0, 0, 0);
                p->size = q.b; p->base = q.c;
                CloseHandle(sec);
            }
            if (!answer(p->view ? 0 : -12)) break;
            continue;
        }
        if (q.op == B_POLL) {
            bool work;
            { std::lock_guard<std::mutex> lk(g_bmu); t->polls = true; work = b_has_work(*t, b_takes_proc_work(*t)); }
            if (!answer(work)) break;
            continue;
        }
        if (q.op == B_IOCTL) {
            i64 r = 0;
            Bytes out = data;
            std::lock_guard<std::mutex> lk(g_bmu);
            switch (q.cmd) {
            case 0x40046205: p->max_threads = *(u32*)data.data(); break; // BINDER_SET_MAX_THREADS
            case 0x40046207: case 0x4018620D: { // BINDER_SET_CONTEXT_MGR, BINDER_SET_CONTEXT_MGR_EXT
                BContext& c = g_bctx[p->dev];
                if (c.manager) { r = -16; break; }
                BNodeP n = c.manager = std::make_shared<BNode>();
                n->proc = p;
                if (data.size() >= sizeof(FlatObject)) { auto* o = (FlatObject*)data.data(); n->ptr = o->binder; n->cookie = o->cookie; n->flags = o->flags; }
                n->local_strong = n->local_weak = 1;
                n->has_strong = n->has_weak = true;
                p->nodes[n->ptr] = n;
                break;
            }
            case 0x40046208: { BThreadP old = t; b_thread_gone(old); t = std::make_shared<BThread>(); t->proc = p; t->tid = old->tid; p->threads[t->tid] = t; break; } // BINDER_THREAD_EXIT
            case 0xC0046209: *(u32*)out.data() = 8; break;   // BINDER_VERSION
            case 0xC018620B: { // BINDER_GET_NODE_DEBUG_INFO: the next node after ptr
                u64* d = (u64*)out.data();
                auto it = p->nodes.upper_bound(d[0]);
                d[0] = d[1] = d[2] = 0;
                if (it != p->nodes.end()) { d[0] = it->first; d[1] = it->second->cookie; ((u32*)d)[4] = it->second->has_strong; ((u32*)d)[5] = it->second->has_weak; }
                break;
            }
            case 0xC018620C: { // BINDER_GET_NODE_INFO_FOR_REF
                u32* d = (u32*)out.data();
                auto it = p->refs.find(d[0]);
                if (it == p->refs.end()) { r = -22; break; }
                d[1] = it->second.node->internal_strong + it->second.node->local_strong;
                d[2] = (u32)it->second.node->refs.size() + it->second.node->local_weak;
                break;
            }
            case 0x400C620E: case 0x40046210: break;         // BINDER_FREEZE, BINDER_ENABLE_ONEWAY_SPAM_DETECTION
            case 0xC00C620F: memset(out.data() + 4, 0, 8); break; // BINDER_GET_FROZEN_INFO
            case 0xC00C6211: memset(out.data(), 0, out.size()); break; // BINDER_GET_EXTENDED_ERROR
            default: r = -22;
            }
            if (!answer(r, 0, out)) break;
            continue;
        }
        if (q.op != B_WRITE_READ) break;
        // a: size of the commands, b: room for the answers
        i64 ret = 0, used = 0;
        Bytes out;
        std::vector<std::pair<FdWire, Bytes>> fds = get_fds(data.data() + q.a, data.data() + data.size(), q.fds), given;
        bool gone = false;
        {
            std::unique_lock<std::mutex> lk(g_bmu);
            if (q.a) used = b_write(t, data.data(), data.data() + q.a, q.uid, fds, &ret);
            bool any = b_takes_proc_work(*t);
            while (!ret && q.b) {
                if (b_has_work(*t, any) && b_read(t, any, out, q.b, given)) break;
                if (b_has_work(*t, any)) continue;
                if (q.nonblock) { ret = -11; break; }
                if (any) p->waiting.push_back(t.get());
                lk.unlock();
                pipe->start();
                HANDLE hs[] = {t->ev, pipe->ev};
                if (!pipe->broken) pipe->spin(&t->process_todo);
                DWORD w = pipe->broken ? WAIT_OBJECT_0 + 1 : WaitForMultipleObjects(2, hs, FALSE, INFINITE);
                if (w == WAIT_OBJECT_0 + 1 && !pipe->broken) pipe->finish();
                lk.lock();
                p->waiting.erase(std::remove(p->waiting.begin(), p->waiting.end(), t.get()), p->waiting.end());
                BinderReq c;
                if (pipe->broken) { gone = true; break; }
                if (pipe->ready(&c)) { pipe->take(c); ret = -4; } // only B_CANCEL comes while it waits
                if (ret && !p->todo.empty()) b_wake_proc(*p);    // this one may have been woken for it
            }
        }
        for (auto& f : fds) b_close_fd(f.first); // of no transaction that went out
        if (gone) break;
        for (auto& f : given) { // into the receiver
            FdWire& w = f.first;
            HANDLE me = GetCurrentProcess();
            for (HANDLE* h : {&w.h, &w.section}) if (*h) { HANDLE n = nullptr; DuplicateHandle(me, *h, p->process, &n, 0, FALSE, DUPLICATE_SAME_ACCESS | DUPLICATE_CLOSE_SOURCE); *h = n; }
            if (w.sock) { std::lock_guard<std::mutex> lk(g_net_mu); auto& own = g_sock_owners[-1]; if (auto it = own.find(w.sock); it != own.end()) { own.erase(it); g_sock_owners[p->pid].insert(w.sock); } }
        }
        u32 n = (u32)given.size();
        size_t cmds = out.size();
        put_fds(out, given);
        BinderRep r{ret, used, (u32)out.size(), n | (u32)cmds << 8};
        if (!pipe->send(pack(r, out, {}))) break;
    }
    pipe->close();
    std::lock_guard<std::mutex> lk(g_bmu);
    if (t && !t->dead) b_thread_gone(t);
    if (owned) {
        for (auto it = g_bprocs.begin(); it != g_bprocs.end(); ++it) if (it->second == owned) { g_bprocs.erase(it); break; }
        if (owned->process) b_proc_gone(owned);
    }
    return 0;
}

static DWORD WINAPI binder_server(LPVOID arg) {
    HANDLE pipe = (HANDLE)arg, ev = CreateEventA(nullptr, TRUE, FALSE, nullptr);
    for (;;) {
        OVERLAPPED ov{};
        ov.hEvent = ev;
        DWORD n = 0;
        bool ok = ConnectNamedPipe(pipe, &ov) || GetLastError() == ERROR_PIPE_CONNECTED || (GetLastError() == ERROR_IO_PENDING && GetOverlappedResult(pipe, &ov, &n, TRUE));
        if (ok) {
            HANDLE t = CreateThread(nullptr, 256 << 10, binder_client, pipe, STACK_SIZE_PARAM_IS_A_RESERVATION, nullptr);
            if (t) CloseHandle(t); else CloseHandle(pipe);
        } else CloseHandle(pipe);
        pipe = CreateNamedPipeA(binder_pipe_name().c_str(), PIPE_ACCESS_DUPLEX | FILE_FLAG_OVERLAPPED, PIPE_TYPE_BYTE | PIPE_WAIT | PIPE_REJECT_REMOTE_CLIENTS,
                                PIPE_UNLIMITED_INSTANCES, 1 << 16, 1 << 16, 0, nullptr);
        if (pipe == INVALID_HANDLE_VALUE) return 1;
    }
}
static void start_binder_server() {
    HANDLE pipe = CreateNamedPipeA(binder_pipe_name().c_str(), PIPE_ACCESS_DUPLEX | FILE_FLAG_OVERLAPPED | FILE_FLAG_FIRST_PIPE_INSTANCE,
                                   PIPE_TYPE_BYTE | PIPE_WAIT | PIPE_REJECT_REMOTE_CLIENTS, PIPE_UNLIMITED_INSTANCES, 1 << 16, 1 << 16, 0, nullptr);
    if (pipe == INVALID_HANDLE_VALUE) return;
    if (HANDLE t = CreateThread(nullptr, 64 << 10, binder_server, pipe, 0, nullptr)) CloseHandle(t);
}

// ---- Guest side ----
struct BinderFile {
    u64 id = 0; u32 dev = 0;
    DWORD owner = GetCurrentProcessId();
    BinderPipe life;              // the driver takes the process for dead when this closes
    HANDLE work_ev = nullptr;     // work came while no thread was waiting: for poll
    std::atomic<bool> maybe{true}; // for poll: ask the driver, there may be work
    u8* view = nullptr; u64 base = 0, size = 0;
    ~BinderFile() {
        if (owner != GetCurrentProcessId()) return; // copied by fork: the handles are not ours
        life.close();
        if (work_ev) CloseHandle(work_ev);
        if (view) UnmapViewOfFile(view);
    }
};
struct BinderConn { u64 id; BinderPipe pipe; };

static bool binder_connect(BinderPipe& p) {
    for (int i = 0; i < 500; i++) {
        p.h = CreateFileA(binder_pipe_name().c_str(), GENERIC_READ | GENERIC_WRITE, 0, nullptr, OPEN_EXISTING, FILE_FLAG_OVERLAPPED, nullptr);
        if (p.h != INVALID_HANDLE_VALUE) { p.ev = CreateEventA(nullptr, TRUE, FALSE, nullptr); return true; }
        if (GetLastError() == ERROR_PIPE_BUSY) WaitNamedPipeA(binder_pipe_name().c_str(), 100); else Sleep(1);
    }
    return false;
}

// One request. A signal cancels it if `c` is given and the driver has nothing yet.
static bool binder_rpc(Ctx* c, BinderPipe& p, const BinderReq& q, const Bytes& data, BinderRep* r, Bytes* out) {
    if (!p.send(pack(q, data, {}))) return false;
    bool cancelled = false;
    while (!p.ready(r)) {
        p.start();
        if (p.broken) return false;
        HANDLE hs[] = {p.ev, c ? c->wake_ev : nullptr};
        p.spin();
        if (WaitForMultipleObjects(c && !cancelled ? 2 : 1, hs, FALSE, INFINITE) == WAIT_OBJECT_0) p.finish();
        else if (c->binder_return.exchange(false) || interrupted(c)) { cancelled = true; p.send(pack(BinderReq{B_CANCEL}, {}, {})); }
    }
    *out = p.take(*r);
    return true;
}

static BinderPipe* binder_pipe(Ctx* c, BinderFile& f) {
    if (f.owner != GetCurrentProcessId()) return nullptr;
    BinderConn*& k = c->binder[f.dev];
    if (k && (k->id != f.id || k->pipe.broken)) { k->pipe.close(); delete k; k = nullptr; }
    if (!k) {
        k = new BinderConn{f.id};
        BinderReq q{B_THREAD};
        q.a = f.id; q.b = c->tid;
        if (!binder_connect(k->pipe) || !k->pipe.send(pack(q, {}, {}))) { k->pipe.close(); delete k; k = nullptr; return nullptr; }
    }
    return &k->pipe;
}
// As Linux does when a descriptor of the driver is closed: all threads come back from it. Programs
// that end their part in this way (libbinder's stopProcess) wait for that.
static void binder_flush() {
    std::lock_guard<std::mutex> lk(g_threads_mu);
    for (Ctx* t : g_threads) if (t->binder[0] || t->binder[1] || t->binder[2]) { t->binder_return = true; SetEvent(t->wake_ev); }
}
static void close_binder_conns(Ctx* c) {
    for (auto& k : c->binder) if (k) { k->pipe.close(); delete k; k = nullptr; }
}

static int binder_device(const std::string& gp) {
    static const char* const names[] = {"binder", "hwbinder", "vndbinder"};
    for (int i = 0; i < 3; i++) if (gp == std::string("/dev/") + names[i] || gp == std::string("/dev/binderfs/") + names[i]) return i;
    return -1;
}
static bool is_android() {
    static const bool yes = GetFileAttributesA(guest_to_host("/system/bin").c_str()) != INVALID_FILE_ATTRIBUTES;
    return yes;
}

static std::shared_ptr<BinderFile> binder_open(int dev) {
    auto f = std::make_shared<BinderFile>();
    f->dev = (u32)dev;
    f->work_ev = CreateEventA(nullptr, FALSE, FALSE, nullptr);
    BinderReq q{B_OPEN, (u32)dev};
    q.a = GetCurrentProcessId(); q.b = (u64)f->work_ev; q.c = g_pid;
    BinderRep r;
    Bytes none;
    if (!binder_connect(f->life) || !binder_rpc(nullptr, f->life, q, {}, &r, &none) || r.ret <= 0) return nullptr;
    f->id = (u64)r.ret;
    return f;
}

static long long binder_mmap(Ctx* c, BinderFile& f, u64 fixed, u64 len, u64 hint) {
    BinderPipe* p = binder_pipe(c, f);
    if (!p || f.view) return -22;
    HANDLE sec = CreateFileMappingA(INVALID_HANDLE_VALUE, nullptr, PAGE_READWRITE, 0, (DWORD)len, nullptr), ours = nullptr;
    if (!sec) return -12;
    DuplicateHandle(GetCurrentProcess(), sec, GetCurrentProcess(), &ours, 0, FALSE, DUPLICATE_SAME_ACCESS);
    u64 at = map_view(sec, 0, len, FILE_MAP_READ, fixed, len, 1, false, hint, false, new_shared_key());
    f.view = (u8*)MapViewOfFile(ours, FILE_MAP_WRITE, 0, 0, 0);
    BinderReq q{B_MMAP};
    q.a = (u64)ours; q.b = len; q.c = at;
    BinderRep r{-12};
    Bytes none;
    bool ok = at && f.view && binder_rpc(nullptr, *p, q, {}, &r, &none) && !r.ret;
    CloseHandle(ours);
    if (!ok) return -12;
    f.base = at; f.size = len;
    record_vma(at, at + len, 1, "/dev/binder", VMA_SHARED);
    return (long long)at;
}

static HANDLE root_process() { // for giving it our handles
    static DWORD owner = 0;
    static HANDLE h = nullptr;
    if (owner != GetCurrentProcessId()) { h = OpenProcess(PROCESS_DUP_HANDLE, FALSE, g_root_winpid); owner = GetCurrentProcessId(); }
    return h;
}

// An eventfd that another process is to have moves to the first process (linux_event.inc), for all who have it here.
static bool move_event_locked(std::shared_ptr<EventFd> e) { // under g_fd_mu
    std::lock_guard<std::mutex> lk(e->mu);
    auto s = std::make_shared<NetSock>();
    i64 id = net_call({N_EVENT, 0, (i64)e->count, e->semaphore}).ret;
    if (id < 0) return false;
    s->id = (int)id;
    s->family = EVENT_FAMILY;
    for (auto& kv : g_fds) if (kv.second.ev == e) { kv.second.ev = nullptr; kv.second.net = s; }
    e->moved = true;
    e->count = 0;
    e->waiters.wake(); // they look again
    return true;
}

// Makes a descriptor ready for another process.
static bool pack_fd(int fd, u64 at, std::pair<FdWire, Bytes>* out) {
    std::lock_guard<std::mutex> lk(g_fd_mu);
    auto it = g_fds.find(fd);
    if (it == g_fds.end()) return false;
    FdObj& o = it->second;
    if (o.is_memfd && o.section == INVALID_HANDLE_VALUE) { // from now on both have the same memory
        u64 n = (std::max<u64>(o.memfd_size, 1) + 0xFFFF) & ~0xFFFFull;
        o.section = CreateFileMappingA(INVALID_HANDLE_VALUE, nullptr, PAGE_EXECUTE_READWRITE, (DWORD)(n >> 32), (DWORD)n, nullptr);
    }
    if (o.ev && !move_event_locked(o.ev)) return false;
    FdWire w{};
    w.at = at;
    HANDLE me = GetCurrentProcess(), root = root_process();
    HANDLE h = o.is_tty ? INVALID_HANDLE_VALUE : o.h;
    if (h != INVALID_HANDLE_VALUE) DuplicateHandle(me, h, root, &w.h, 0, FALSE, DUPLICATE_SAME_ACCESS);
    if (o.section != INVALID_HANDLE_VALUE) DuplicateHandle(me, o.section, root, &w.section, 0, FALSE, DUPLICATE_SAME_ACCESS);
    if (o.net) { w.sock = o.net->id; w.family = o.net->family; w.dgram = o.net->dgram | o.net->packet << 1; net_call({N_PASS, w.sock}); }
    if (o.desc) { w.desc = o.desc; InterlockedIncrement(&g_sh->descs[o.desc].refs); }
    w.memfd_size = o.memfd_size; w.acc = o.acc;
    w.append = o.append; w.nonblock = o.nonblock; w.dir = o.is_dir; w.null = o.is_devnull || o.is_tty || o.is_logd; w.zero = o.is_zero; w.random = o.is_random;
    w.memfd = o.is_memfd; w.vfile = o.is_vfile; w.pipe = o.is_pipe; w.outside = o.outside; w.fence = o.fence; w.bpf = o.bpf; w.fuse = o.is_fuse; w.id = o.id;
    w.path_len = (u32)o.guest_path.size(); w.data_len = (u32)o.vdata.size();
    Bytes b(o.guest_path.begin(), o.guest_path.end());
    b.insert(b.end(), o.vdata.begin(), o.vdata.end());
    *out = {w, std::move(b)};
    return true;
}
static int unpack_fd(const FdWire& w, const Bytes& b) {
    FdObj o;
    o.guest_path.assign(b.begin(), b.begin() + w.path_len);
    o.vdata.assign(b.begin() + w.path_len, b.end());
    if (w.h) o.h = w.h;
    if (w.section) o.section = w.section;
    if (w.sock) { o.net = std::make_shared<NetSock>(); o.net->id = w.sock; o.net->family = w.family; o.net->dgram = w.dgram & 1; o.net->packet = w.dgram >> 1 & 1; }
    o.desc = w.desc; o.memfd_size = w.memfd_size; o.acc = w.acc;
    o.append = w.append; o.nonblock = w.nonblock; o.is_dir = w.dir; o.is_devnull = w.null; o.is_zero = w.zero; o.is_random = w.random;
    o.is_memfd = w.memfd; o.is_vfile = w.vfile; o.is_pipe = w.pipe; o.outside = w.outside; o.fence = w.fence; o.bpf = w.bpf; o.is_fuse = w.fuse; o.id = w.id;
    o.cloexec = true;
    if (o.is_dir) o.dir_entries = list_dir(o.guest_path);
    std::lock_guard<std::mutex> lk(g_fd_mu);
    return alloc_fd_locked(std::move(o));
}

// SCM_RIGHTS, see linux_net.inc. The handles wait in the first process, too; the receiver fetches them.
static u32 pack_rights(const i32* fd, u32 n, Bytes* out) {
    std::vector<std::pair<FdWire, Bytes>> v(n);
    for (u32 i = 0; i < n; i++) if (!pack_fd(fd[i], 0, &v[i])) return 0;
    put_fds(*out, v);
    return n;
}
static std::vector<i32> unpack_rights(const Bytes& b, u32 n, bool cloexec) {
    std::vector<i32> out;
    for (auto& f : get_fds(b.data(), b.data() + b.size(), n)) {
        for (HANDLE* h : {&f.first.h, &f.first.section}) if (*h) {
            HANDLE mine = nullptr;
            DuplicateHandle(root_process(), *h, GetCurrentProcess(), &mine, 0, FALSE, DUPLICATE_SAME_ACCESS | DUPLICATE_CLOSE_SOURCE);
            *h = mine;
        }
        int fd = unpack_fd(f.first, f.second);
        if (!cloexec) { std::lock_guard<std::mutex> lk(g_fd_mu); g_fds[fd].cloexec = false; }
        out.push_back(fd);
    }
    return out;
}
static void own_rights(const Bytes& b, u32 n, int pid) { // the sockets among them
    std::lock_guard<std::mutex> lk(g_net_mu);
    auto& own = g_sock_owners[-1];
    for (auto& f : get_fds(b.data(), b.data() + b.size(), n)) if (int id = f.first.sock) if (auto it = own.find(id); it != own.end()) { own.erase(it); g_sock_owners[pid].insert(id); }
}
static void close_rights_later(Bytes&& b, u32 n) { // on a thread, as the caller may hold g_net_mu
    auto* p = new std::pair<Bytes, u32>(std::move(b), n);
    if (HANDLE t = CreateThread(nullptr, 64 << 10, [](LPVOID a) -> DWORD {
        std::unique_ptr<std::pair<Bytes, u32>> p((std::pair<Bytes, u32>*)a);
        for (auto& f : get_fds(p->first.data(), p->first.data() + p->first.size(), p->second)) b_close_fd(f.first);
        return 0;
    }, p, 0, nullptr)) CloseHandle(t);
}

// minigbm makes the rows of its buffers longer, to 64 pixels, and SwiftShader cannot draw into such.
// So whoever gets a call IAllocator.allocate2() remembers the width asked for, for CREATE_DUMB.
static void note_buffer_width(Ctx* c, const TransactionData& d) {
    static const wchar_t name[] = L"android.hardware.graphics.allocator.IAllocator";
    const u8* p = (const u8*)d.buffer;
    size_t at = 12, chars = sizeof name / 2 - 1; // policy, work source, header
    if (d.data_size < at + 4 + (chars + 1) * 2 || *(u32*)(p + at) != chars || memcmp(p + at + 4, name, chars * 2)) return;
    at += 4 + (((chars + 1) * 2 + 3) & ~3ull);
    const u32* w = (const u32*)(p + at); // BufferDescriptorInfo: present, size, byte[128] name, width, height
    if (d.data_size >= at + 12 + 128 + 8 && w[0] == 1 && w[2] == 128) c->buffer_width = w[35];
}

static std::mutex g_fda_mu;
static std::map<u64, std::vector<int>> g_fda_fds; // descriptors from an FdaObject, which end with the buffer
static void guest_close(int fd);

static long long binder_write_read(Ctx* c, BinderFile& f, BinderPipe& p, bool nonblock, u64 arg) {
    struct Bwr { u64 write_size, write_consumed, write_buffer, read_size, read_consumed, read_buffer; };
    Bwr* w = (Bwr*)arg;
    Bytes data;
    std::vector<std::pair<FdWire, Bytes>> fds;
    if (w->write_size > w->write_consumed) {
        data = guest_bytes(w->write_buffer + w->write_consumed, w->write_size - w->write_consumed);
        for (size_t i = 0; i + 4 <= data.size();) { // descriptors in transactions
            u32 cmd = *(u32*)(data.data() + i), size = cmd >> 16 & 0x3FFF;
            if (i + 4 + size > data.size()) break;
            if (cmd == BC_TRANSACTION || cmd == BC_REPLY || cmd == BC_TRANSACTION_SG || cmd == BC_REPLY_SG) {
                TransactionData d;
                memcpy(&d, data.data() + i + 4, sizeof d);
                for (u64 k = 0; k + 8 <= d.offsets_size; k += 8) {
                    u64 at = d.buffer + *(u64*)(d.offsets + k);
                    std::pair<FdWire, Bytes> x;
                    if (((FlatObject*)at)->type == OBJ_FDA) {
                        const FdaObject* q = (FdaObject*)at;
                        const PtrObject* in = q->parent < k / 8 ? (PtrObject*)(d.buffer + ((u64*)d.offsets)[q->parent]) : nullptr;
                        for (u64 i = 0; in && in->type == OBJ_PTR && i < q->count && i < 1024; i++) {
                            u64 fd = in->buffer + q->parent_offset + i * 4;
                            if (pack_fd(*(i32*)fd, fd, &x)) fds.push_back(std::move(x));
                        }
                    } else if (((FlatObject*)at)->type == OBJ_FD && pack_fd((int)((FlatObject*)at)->binder, at, &x)) fds.push_back(std::move(x));
                }
            }
            if (cmd == BC_FREE_BUFFER) {
                std::vector<int> gone;
                {
                    std::lock_guard<std::mutex> lk(g_fda_mu);
                    if (auto it = g_fda_fds.find(*(u64*)(data.data() + i + 4)); it != g_fda_fds.end()) { gone.swap(it->second); g_fda_fds.erase(it); }
                }
                for (int fd : gone) guest_close(fd);
            }
            i += 4 + size;
        }
    }
    BinderReq q{B_WRITE_READ, 0, g_cred.uid[1], nonblock};
    q.a = data.size(); q.b = w->read_size - w->read_consumed;
    q.fds = (u32)fds.size();
    put_fds(data, fds);
    q.len = (u32)data.size();
    BinderRep r;
    Bytes out;
    if (!binder_rpc(c, p, q, data, &r, &out)) return -22;
    f.maybe = true;
    w->write_consumed += r.consumed;
    size_t cmds = r.fds >> 8;
    memcpy((void*)(w->read_buffer + w->read_consumed), out.data(), cmds);
    w->read_consumed += cmds;
    u64 buffer = 0; // that came
    for (size_t i = 0; i + 4 <= cmds; i += 4 + (*(u32*)(out.data() + i) >> 16 & 0x3FFF)) {
        u32 cmd = *(u32*)(out.data() + i);
        if (cmd == BR_TRANSACTION || cmd == BR_TRANSACTION_SEC || cmd == BR_REPLY) buffer = ((TransactionData*)(out.data() + i + 4))->buffer;
    }
    for (auto& x : get_fds(out.data() + cmds, out.data() + out.size(), r.fds & 0xFF)) {
        if (x.first.at & RAW_FD) {
            int fd = unpack_fd(x.first, x.second);
            *(i32*)(f.view + (x.first.at & ~RAW_FD)) = fd;
            std::lock_guard<std::mutex> lk(g_fda_mu);
            g_fda_fds[buffer].push_back(fd);
            continue;
        }
        FlatObject* o = (FlatObject*)(f.view + x.first.at);
        o->binder = (u32)unpack_fd(x.first, x.second);
    }
    c->buffer_width = 0;
    if (cmds >= 72 && *(u32*)(out.data() + 4) == BR_TRANSACTION) note_buffer_width(c, *(TransactionData*)(out.data() + 8));
    return r.ret;
}

static long long binder_ioctl(Ctx* c, BinderFile& f, bool nonblock, u32 cmd, u64 arg) {
    BinderPipe* p = binder_pipe(c, f);
    if (!p) return -22;
    if (cmd == 0xC0306201) return binder_write_read(c, f, *p, nonblock, arg);
    if ((cmd >> 8 & 0xFF) != 'b') return -25;
    u32 size = cmd >> 16 & 0x3FFF;
    Bytes data = guest_bytes(arg, size), out;
    data.resize(size);
    BinderReq q{B_IOCTL, cmd};
    q.len = size;
    BinderRep r;
    if (!binder_rpc(nullptr, *p, q, data, &r, &out)) return -22;
    if (r.ret >= 0 && (cmd >> 30 & 2) && out.size() == size) memcpy((void*)arg, out.data(), size); // _IOR, _IOWR
    return r.ret;
}

static HANDLE binder_event(BinderFile& f) { return f.work_ev; }
static bool binder_has_work(Ctx* c, BinderFile& f) {
    if (WaitForSingleObject(f.work_ev, 0) == WAIT_OBJECT_0) f.maybe = true;
    if (!f.maybe) return false;
    BinderPipe* p = binder_pipe(c, f);
    BinderRep r;
    Bytes none;
    return f.maybe = p && binder_rpc(nullptr, *p, BinderReq{B_POLL}, {}, &r, &none) && r.ret > 0;
}
