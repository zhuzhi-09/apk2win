//! In-kernel Binder driver: one `BinderDevice` per device node (`/dev/binder`,
//! `/dev/hwbinder`, `/dev/vndbinder`), shared by every process of the kernel.
//!
//! It follows the Linux driver's model closely enough for an unmodified libbinder:
//! - every open file is a binder *proc* with its own handle table, its own `mmap`ed
//!   receive buffer and its own threads;
//! - a local object (`BINDER_TYPE_BINDER`) that crosses a process boundary becomes a
//!   *node*, and the receiving proc gets a *ref* (handle) to it; handles of other
//!   processes' objects are translated between procs, fds are dup'ed into the target;
//! - `BC_TRANSACTION` copies the parcel into the target's buffer and queues it on the
//!   target proc (or, for a call back into a thread that is itself waiting for us, on
//!   that thread), `BC_REPLY` routes back along the transaction stack;
//! - one-way calls to the same node are serialised until their buffer is freed;
//! - `BR_SPAWN_LOOPER`, death notifications and `BR_DEAD_REPLY` on process exit.
//!
//! Strong/weak reference counting is reduced to "keep forever": the first time a node
//! gets a remote reference its owner receives `BR_INCREFS` + `BR_ACQUIRE` (so the
//! object stays alive), and `BR_RELEASE`/`BR_DECREFS` are never sent. That leaks the
//! object rather than freeing it early.
//!
//! Without a context manager (no `servicemanager` process) handle 0 and the handles it
//! hands out are *stubs* answered inside wkernel (see `syscall.rs`), which is what the
//! single-app mode runs on.

use std::collections::{BTreeMap, HashMap, VecDeque};
use std::sync::{Arc, Condvar, Mutex, MutexGuard};
use std::time::Duration;

use crate::dynarmic_cpu::DynarmicSpace;

pub const BC_TRANSACTION: u32 = 0x4040_6300;
pub const BC_REPLY: u32 = 0x4040_6301;
pub const BC_ACQUIRE_RESULT: u32 = 0x4004_6302;
pub const BC_FREE_BUFFER: u32 = 0x4008_6303;
pub const BC_INCREFS: u32 = 0x4004_6304;
pub const BC_ACQUIRE: u32 = 0x4004_6305;
pub const BC_RELEASE: u32 = 0x4004_6306;
pub const BC_DECREFS: u32 = 0x4004_6307;
pub const BC_INCREFS_DONE: u32 = 0x4010_6308;
pub const BC_ACQUIRE_DONE: u32 = 0x4010_6309;
pub const BC_REGISTER_LOOPER: u32 = 0x0000_630b;
pub const BC_ENTER_LOOPER: u32 = 0x0000_630c;
pub const BC_EXIT_LOOPER: u32 = 0x0000_630d;
pub const BC_REQUEST_DEATH_NOTIFICATION: u32 = 0x400c_630e;
pub const BC_CLEAR_DEATH_NOTIFICATION: u32 = 0x400c_630f;
pub const BC_DEAD_BINDER_DONE: u32 = 0x4008_6310;
pub const BC_TRANSACTION_SG: u32 = 0x4048_6311;
pub const BC_REPLY_SG: u32 = 0x4048_6312;

pub const BR_TRANSACTION: u32 = 0x8040_7202;
pub const BR_REPLY: u32 = 0x8040_7203;
pub const BR_DEAD_REPLY: u32 = 0x7205;
pub const BR_TRANSACTION_COMPLETE: u32 = 0x7206;
pub const BR_INCREFS: u32 = 0x8010_7207;
pub const BR_ACQUIRE: u32 = 0x8010_7208;
pub const BR_NOOP: u32 = 0x720c;
pub const BR_SPAWN_LOOPER: u32 = 0x720d;
pub const BR_DEAD_BINDER: u32 = 0x8008_720f;
pub const BR_CLEAR_DEATH_NOTIFICATION_DONE: u32 = 0x8008_7210;
pub const BR_FAILED_REPLY: u32 = 0x7211;

pub const TF_ONE_WAY: u32 = 0x1;

pub const BINDER_TYPE_BINDER: u32 = 0x7362_2a85;
pub const BINDER_TYPE_WEAK_BINDER: u32 = 0x7762_2a85;
pub const BINDER_TYPE_HANDLE: u32 = 0x7368_2a85;
pub const BINDER_TYPE_WEAK_HANDLE: u32 = 0x7768_2a85;
pub const BINDER_TYPE_FD: u32 = 0x6664_2a85;

const LOOPER_REGISTERED: u32 = 1;
const LOOPER_ENTERED: u32 = 2;
const LOOPER_EXITED: u32 = 4;

// ---------------------------------------------------------------------------------------
// Device state
// ---------------------------------------------------------------------------------------

pub struct BinderDevice {
    pub path: String,
    inner: Mutex<DevInner>,
    cv: Condvar,
}

#[derive(Default)]
struct DevInner {
    procs: HashMap<u64, BProc>,
    nodes: HashMap<u64, Node>,
    next_node: u64,
    next_proc: u64,
    context_mgr: Option<u64>,
}

struct Node {
    owner: u64,
    ptr: u64,
    cookie: u64,
    /// The owner was told (`BR_INCREFS` + `BR_ACQUIRE`) that someone holds a ref.
    acquired: bool,
    async_busy: bool,
    async_todo: VecDeque<Work>,
}

#[derive(Clone, PartialEq)]
enum RefTarget {
    Node(u64),
    /// Answered inside wkernel (single-app mode): the service name.
    Stub(String),
}

struct Buf {
    len: u64,
    async_node: Option<u64>,
}

struct Death {
    handle: u32,
    cookie: u64,
    node: Option<u64>,
}

#[derive(Clone)]
enum WorkKind {
    Plain,
    /// A transaction for this proc; a sync one is remembered on the receiving
    /// thread's stack so that its `BC_REPLY` finds the way back.
    Txn {
        from_proc: u64,
        from_tid: i32,
        oneway: bool,
    },
    /// `BR_REPLY` / `BR_DEAD_REPLY` / `BR_FAILED_REPLY`: ends a read like a transaction.
    Reply,
}

#[derive(Clone)]
struct Work {
    bytes: Vec<u8>,
    kind: WorkKind,
}

impl Work {
    fn cmd(cmd: u32) -> Self {
        Work {
            bytes: cmd.to_le_bytes().to_vec(),
            kind: WorkKind::Plain,
        }
    }
    fn reply_cmd(cmd: u32) -> Self {
        Work {
            bytes: cmd.to_le_bytes().to_vec(),
            kind: WorkKind::Reply,
        }
    }
}

#[derive(Clone, Copy)]
enum Frame {
    /// This thread sent a sync transaction to `to` and waits for the reply.
    Out { to: u64 },
    /// This thread is handling a sync transaction from `(from_proc, from_tid)`.
    In { from_proc: u64, from_tid: i32 },
}

#[derive(Default)]
struct BThread {
    todo: VecDeque<Work>,
    stack: Vec<Frame>,
    looper: u32,
    waiting_for_proc: bool,
}

struct BProc {
    pid: i32,
    space: Option<DynarmicSpace>,
    mmap: Option<(u64, u64)>,
    bufs: BTreeMap<u64, Buf>,
    refs: HashMap<u32, RefTarget>,
    next_handle: u32,
    local_nodes: HashMap<u64, u64>,
    todo: VecDeque<Work>,
    threads: HashMap<i32, BThread>,
    max_threads: u32,
    requested_threads: u32,
    started_threads: u32,
    deaths: Vec<Death>,
}

impl BProc {
    fn new(pid: i32) -> Self {
        BProc {
            pid,
            space: None,
            mmap: None,
            bufs: BTreeMap::new(),
            refs: HashMap::new(),
            next_handle: 1,
            local_nodes: HashMap::new(),
            todo: VecDeque::new(),
            threads: HashMap::new(),
            max_threads: 0,
            requested_threads: 0,
            started_threads: 0,
            deaths: Vec::new(),
        }
    }

    fn ref_for(&mut self, target: RefTarget) -> u32 {
        if let Some((&h, _)) = self.refs.iter().find(|(_, t)| **t == target) {
            return h;
        }
        let h = self.next_handle;
        self.next_handle += 1;
        self.refs.insert(h, target);
        h
    }

    /// First-fit allocation in the receive buffer; returns the guest address.
    fn alloc(&mut self, size: u64, async_node: Option<u64>) -> Option<u64> {
        let (base, len) = self.mmap?;
        let need = ((size.max(8)) + 7) & !7;
        let mut cur = 0u64;
        for (&off, b) in &self.bufs {
            if off.saturating_sub(cur) >= need {
                break;
            }
            cur = cur.max(off + ((b.len + 7) & !7));
        }
        if cur + need > len {
            return None;
        }
        self.bufs.insert(cur, Buf { len: need, async_node });
        Some(base + cur)
    }

    fn has_work(&self) -> bool {
        !self.todo.is_empty() || self.threads.values().any(|t| !t.todo.is_empty())
    }
}

impl BinderDevice {
    pub fn new(path: &str) -> Arc<Self> {
        Arc::new(BinderDevice {
            path: path.to_string(),
            inner: Mutex::new(DevInner {
                next_node: 1,
                next_proc: 1,
                ..Default::default()
            }),
            cv: Condvar::new(),
        })
    }

    fn lock(&self) -> MutexGuard<'_, DevInner> {
        self.inner.lock().unwrap_or_else(|p| p.into_inner())
    }

    /// Releases every proc that process `pid` opened (it exited).
    pub fn process_exited(&self, pid: i32) {
        let ids: Vec<u64> = self
            .lock()
            .procs
            .iter()
            .filter(|(_, p)| p.pid == pid)
            .map(|(&id, _)| id)
            .collect();
        for id in ids {
            self.release(id);
        }
    }

    fn release(&self, proc_id: u64) {
        let mut d = self.lock();
        let Some(dead) = d.procs.remove(&proc_id) else {
            return;
        };
        // Callers waiting on a reply from this proc get BR_DEAD_REPLY.
        let mut waiting: Vec<(u64, i32)> = Vec::new();
        for th in dead.threads.values() {
            for f in &th.stack {
                if let Frame::In { from_proc, from_tid } = f {
                    waiting.push((*from_proc, *from_tid));
                }
            }
        }
        for w in dead.todo.iter().chain(dead.threads.values().flat_map(|t| t.todo.iter())) {
            if let WorkKind::Txn {
                from_proc,
                from_tid,
                oneway: false,
            } = w.kind
            {
                waiting.push((from_proc, from_tid));
            }
        }
        for (fp, ft) in waiting {
            if let Some(p) = d.procs.get_mut(&fp) {
                if let Some(th) = p.threads.get_mut(&ft) {
                    if matches!(th.stack.last(), Some(Frame::Out { to }) if *to == proc_id) {
                        th.stack.pop();
                    }
                    th.todo.push_back(Work::reply_cmd(BR_DEAD_REPLY));
                }
            }
        }
        // Its nodes die: notify everyone who asked.
        let dead_nodes: Vec<u64> = d
            .nodes
            .iter()
            .filter(|(_, n)| n.owner == proc_id)
            .map(|(&id, _)| id)
            .collect();
        for nid in &dead_nodes {
            d.nodes.remove(nid);
        }
        if d.context_mgr.is_some_and(|c| dead_nodes.contains(&c)) {
            d.context_mgr = None;
        }
        for p in d.procs.values_mut() {
            let mut fired = Vec::new();
            p.deaths.retain(|dn| {
                if dn.node.is_some_and(|n| dead_nodes.contains(&n)) {
                    fired.push(dn.cookie);
                    false
                } else {
                    true
                }
            });
            for cookie in fired {
                let mut b = BR_DEAD_BINDER.to_le_bytes().to_vec();
                b.extend_from_slice(&cookie.to_le_bytes());
                p.todo.push_back(Work {
                    bytes: b,
                    kind: WorkKind::Plain,
                });
            }
        }
        drop(d);
        self.cv.notify_all();
    }
}

// ---------------------------------------------------------------------------------------
// One open file
// ---------------------------------------------------------------------------------------

/// What an open `/dev/*binder` fd refers to: one proc on one device.
pub struct BinderState {
    pub path: String,
    pub dev: Arc<BinderDevice>,
    pub proc_id: u64,
    pub pid: i32,
}

impl Drop for BinderState {
    fn drop(&mut self) {
        self.dev.release(self.proc_id);
    }
}

/// Result of resolving the target of a `BC_TRANSACTION`.
pub enum Route {
    /// Queued for a real binder proc.
    Sent,
    /// No real object behind this handle: answer it in wkernel. `None` is the
    /// stub servicemanager (handle 0 without a context manager).
    Stub(Option<String>),
    /// Failed; queue this `BR_*` for the sender.
    Fail(u32),
}

/// A parsed `binder_transaction_data`.
pub struct Txn {
    pub handle: u32,
    pub code: u32,
    pub flags: u32,
    pub data: Vec<u8>,
    pub offsets: Vec<u64>,
}

impl BinderState {
    pub fn open(dev: Arc<BinderDevice>, path: String, pid: i32) -> Self {
        let proc_id = {
            let mut d = dev.lock();
            let id = d.next_proc;
            d.next_proc += 1;
            d.procs.insert(id, BProc::new(pid));
            id
        };
        BinderState {
            path,
            dev,
            proc_id,
            pid,
        }
    }

    fn with<R>(&self, f: impl FnOnce(&mut BProc) -> R) -> Option<R> {
        let mut d = self.dev.lock();
        d.procs.get_mut(&self.proc_id).map(f)
    }

    // --- API used by the in-kernel stub services ----------------------------------------

    /// Handle (in this proc) for the stub service `name`.
    pub fn service_handle(&self, name: &str) -> u32 {
        self.with(|p| p.ref_for(RefTarget::Stub(name.to_string())))
            .unwrap_or(0)
    }

    pub fn service_name(&self, handle: u32) -> Option<String> {
        self.with(|p| match p.refs.get(&handle) {
            Some(RefTarget::Stub(n)) => Some(n.clone()),
            _ => None,
        })
        .flatten()
    }

    pub fn alloc(&self, size: u64) -> Option<u64> {
        self.with(|p| p.alloc(size, None)).flatten()
    }

    pub fn push_cmd(&self, tid: i32, cmd: u32) {
        let kind = if matches!(cmd, BR_DEAD_REPLY | BR_FAILED_REPLY) {
            WorkKind::Reply
        } else {
            WorkKind::Plain
        };
        self.push_work(
            tid,
            Work {
                bytes: cmd.to_le_bytes().to_vec(),
                kind,
            },
        );
    }

    /// Queues raw `BR_*` bytes for thread `tid` (a stub's `BR_REPLY`).
    pub fn push_bytes(&self, tid: i32, bytes: &[u8]) {
        let kind = if bytes.len() >= 4
            && u32::from_le_bytes(bytes[0..4].try_into().unwrap()) == BR_REPLY
        {
            WorkKind::Reply
        } else {
            WorkKind::Plain
        };
        self.push_work(
            tid,
            Work {
                bytes: bytes.to_vec(),
                kind,
            },
        );
    }

    fn push_work(&self, tid: i32, w: Work) {
        self.with(|p| p.threads.entry(tid).or_default().todo.push_back(w));
        self.dev.cv.notify_all();
    }

    // --- driver entry points ------------------------------------------------------------

    pub fn set_mmap(&self, base: u64, len: u64, space: DynarmicSpace) {
        self.with(|p| {
            p.mmap = Some((base, len));
            p.space = Some(space);
            p.bufs.clear();
        });
    }

    pub fn set_max_threads(&self, n: u32) {
        self.with(|p| p.max_threads = n);
    }

    pub fn become_context_manager(&self) -> Result<(), i64> {
        let mut d = self.dev.lock();
        if let Some(c) = d.context_mgr {
            if d.nodes.get(&c).is_some_and(|n| n.owner != self.proc_id) {
                return Err(-16); // EBUSY
            }
            return Ok(());
        }
        let id = d.next_node;
        d.next_node += 1;
        d.nodes.insert(
            id,
            Node {
                owner: self.proc_id,
                ptr: 0,
                cookie: 0,
                acquired: true,
                async_busy: false,
                async_todo: VecDeque::new(),
            },
        );
        if let Some(p) = d.procs.get_mut(&self.proc_id) {
            p.local_nodes.insert(0, id);
        }
        d.context_mgr = Some(id);
        Ok(())
    }

    pub fn thread_exit(&self, tid: i32) {
        let mut d = self.dev.lock();
        let Some(th) = d.procs.get_mut(&self.proc_id).and_then(|p| p.threads.remove(&tid)) else {
            return;
        };
        for f in th.stack {
            if let Frame::In { from_proc, from_tid } = f {
                if let Some(t) = d
                    .procs
                    .get_mut(&from_proc)
                    .and_then(|p| p.threads.get_mut(&from_tid))
                {
                    if matches!(t.stack.last(), Some(Frame::Out { .. })) {
                        t.stack.pop();
                    }
                    t.todo.push_back(Work::reply_cmd(BR_DEAD_REPLY));
                }
            }
        }
        drop(d);
        self.dev.cv.notify_all();
    }

    /// Small `BC_*` commands that need no data from guest memory.
    pub fn simple_cmd(&self, tid: i32, cmd: u32, payload: &[u8]) {
        let u32_at = |o: usize| u32::from_le_bytes(payload[o..o + 4].try_into().unwrap());
        let u64_at = |o: usize| u64::from_le_bytes(payload[o..o + 8].try_into().unwrap());
        let mut guard = self.dev.lock();
        let d = &mut *guard;
        match cmd {
            BC_FREE_BUFFER if payload.len() >= 8 => {
                let ptr = u64_at(0);
                let Some(p) = d.procs.get_mut(&self.proc_id) else { return };
                let Some((base, _)) = p.mmap else { return };
                let Some(buf) = p.bufs.remove(&ptr.wrapping_sub(base)) else { return };
                if let Some(nid) = buf.async_node {
                    // Let the next one-way call to that node through.
                    if let Some(n) = d.nodes.get_mut(&nid) {
                        match n.async_todo.pop_front() {
                            Some(w) => p.todo.push_back(w),
                            None => n.async_busy = false,
                        }
                    }
                }
            }
            BC_ENTER_LOOPER | BC_REGISTER_LOOPER | BC_EXIT_LOOPER => {
                let Some(p) = d.procs.get_mut(&self.proc_id) else { return };
                if cmd == BC_REGISTER_LOOPER {
                    p.requested_threads = p.requested_threads.saturating_sub(1);
                    p.started_threads += 1;
                }
                let th = p.threads.entry(tid).or_default();
                th.looper |= match cmd {
                    BC_ENTER_LOOPER => LOOPER_ENTERED,
                    BC_REGISTER_LOOPER => LOOPER_REGISTERED,
                    _ => LOOPER_EXITED,
                };
            }
            BC_REQUEST_DEATH_NOTIFICATION | BC_CLEAR_DEATH_NOTIFICATION if payload.len() >= 12 => {
                let handle = u32_at(0);
                let cookie = u64_at(4);
                let node = {
                    let Some(p) = d.procs.get(&self.proc_id) else { return };
                    match p.refs.get(&handle) {
                        Some(RefTarget::Node(n)) => Some(*n),
                        Some(RefTarget::Stub(_)) => None,
                        None if handle == 0 => d.context_mgr,
                        None => None,
                    }
                };
                let alive = node.is_some_and(|n| d.nodes.contains_key(&n));
                let Some(p) = d.procs.get_mut(&self.proc_id) else { return };
                if cmd == BC_REQUEST_DEATH_NOTIFICATION {
                    if node.is_some() && !alive {
                        let mut b = BR_DEAD_BINDER.to_le_bytes().to_vec();
                        b.extend_from_slice(&cookie.to_le_bytes());
                        p.todo.push_back(Work {
                            bytes: b,
                            kind: WorkKind::Plain,
                        });
                    } else {
                        p.deaths.push(Death {
                            handle,
                            cookie,
                            node,
                        });
                    }
                } else {
                    p.deaths.retain(|dn| !(dn.handle == handle && dn.cookie == cookie));
                    let mut b = BR_CLEAR_DEATH_NOTIFICATION_DONE.to_le_bytes().to_vec();
                    b.extend_from_slice(&cookie.to_le_bytes());
                    p.threads.entry(tid).or_default().todo.push_back(Work {
                        bytes: b,
                        kind: WorkKind::Plain,
                    });
                }
            }
            // Reference counting is "keep forever" (see the module docs).
            _ => {}
        }
        drop(guard);
        self.dev.cv.notify_all();
    }

    /// Where a transaction on `handle` goes: a real proc (its pid) or a stub.
    pub fn resolve(&self, handle: u32) -> Result<(u64, i32), Route> {
        let d = self.dev.lock();
        let p = d.procs.get(&self.proc_id).ok_or(Route::Fail(BR_DEAD_REPLY))?;
        let node = match p.refs.get(&handle) {
            Some(RefTarget::Node(n)) => *n,
            Some(RefTarget::Stub(name)) => return Err(Route::Stub(Some(name.clone()))),
            None if handle == 0 => match d.context_mgr {
                Some(c) => c,
                None => return Err(Route::Stub(None)),
            },
            None => return Err(Route::Fail(BR_FAILED_REPLY)),
        };
        let n = d.nodes.get(&node).ok_or(Route::Fail(BR_DEAD_REPLY))?;
        let owner = d.procs.get(&n.owner).ok_or(Route::Fail(BR_DEAD_REPLY))?;
        Ok((n.owner, owner.pid))
    }

    /// Target proc and pid of the reply this thread owes, if any.
    pub fn reply_target(&self, tid: i32) -> Option<(u64, i32)> {
        let d = self.dev.lock();
        let p = d.procs.get(&self.proc_id)?;
        match p.threads.get(&tid)?.stack.last()? {
            Frame::In { from_proc, .. } => d.procs.get(from_proc).map(|fp| (*from_proc, fp.pid)),
            Frame::Out { .. } => None,
        }
    }

    /// `BC_TRANSACTION` / `BC_REPLY` to a real proc. Fds in `txn` must already have
    /// been dup'ed into the target (`fd_map` maps sender fd -> target fd).
    pub fn transact(
        &self,
        tid: i32,
        sender_euid: u32,
        is_reply: bool,
        mut txn: Txn,
        fd_map: &HashMap<i32, i32>,
    ) -> Result<(), u32> {
        let mut guard = self.dev.lock();
        let d = &mut *guard;
        let src = self.proc_id;
        let oneway = !is_reply && (txn.flags & TF_ONE_WAY) != 0;

        // Target proc, target thread (if fixed) and target node.
        let (target, target_tid, node) = if is_reply {
            let th = d
                .procs
                .get_mut(&src)
                .and_then(|p| p.threads.get_mut(&tid))
                .ok_or(BR_FAILED_REPLY)?;
            match th.stack.pop() {
                Some(Frame::In { from_proc, from_tid }) => (from_proc, Some(from_tid), None),
                other => {
                    if let Some(f) = other {
                        th.stack.push(f);
                    }
                    return Err(BR_FAILED_REPLY);
                }
            }
        } else {
            let p = d.procs.get(&src).ok_or(BR_DEAD_REPLY)?;
            let nid = match p.refs.get(&txn.handle) {
                Some(RefTarget::Node(n)) => *n,
                None if txn.handle == 0 => d.context_mgr.ok_or(BR_DEAD_REPLY)?,
                _ => return Err(BR_FAILED_REPLY),
            };
            let n = d.nodes.get(&nid).ok_or(BR_DEAD_REPLY)?;
            // A call back into a proc whose thread is waiting on us goes to that thread.
            let fixed = if oneway {
                None
            } else {
                p.threads.get(&tid).and_then(|th| {
                    th.stack.iter().rev().find_map(|f| match f {
                        Frame::In { from_proc, from_tid } if *from_proc == n.owner => {
                            Some(*from_tid)
                        }
                        _ => None,
                    })
                })
            };
            (n.owner, fixed, Some(nid))
        };
        if !d.procs.contains_key(&target) {
            return Err(BR_DEAD_REPLY);
        }

        // Translate objects into the target's view.
        let mut acquire_work: Vec<Work> = Vec::new();
        for &off in &txn.offsets {
            let o = off as usize;
            if o + 24 > txn.data.len() {
                return Err(BR_FAILED_REPLY);
            }
            let ty = u32::from_le_bytes(txn.data[o..o + 4].try_into().unwrap());
            match ty {
                BINDER_TYPE_BINDER | BINDER_TYPE_WEAK_BINDER => {
                    let ptr = u64::from_le_bytes(txn.data[o + 8..o + 16].try_into().unwrap());
                    let cookie = u64::from_le_bytes(txn.data[o + 16..o + 24].try_into().unwrap());
                    let nid = match d.procs.get(&src).and_then(|p| p.local_nodes.get(&ptr)) {
                        Some(&n) => n,
                        None => {
                            let n = d.next_node;
                            d.next_node += 1;
                            d.nodes.insert(
                                n,
                                Node {
                                    owner: src,
                                    ptr,
                                    cookie,
                                    acquired: false,
                                    async_busy: false,
                                    async_todo: VecDeque::new(),
                                },
                            );
                            if let Some(p) = d.procs.get_mut(&src) {
                                p.local_nodes.insert(ptr, n);
                            }
                            n
                        }
                    };
                    if target == src {
                        continue;
                    }
                    if let Some(n) = d.nodes.get_mut(&nid) {
                        if !n.acquired {
                            n.acquired = true;
                            for c in [BR_INCREFS, BR_ACQUIRE] {
                                let mut b = c.to_le_bytes().to_vec();
                                b.extend_from_slice(&n.ptr.to_le_bytes());
                                b.extend_from_slice(&n.cookie.to_le_bytes());
                                acquire_work.push(Work {
                                    bytes: b,
                                    kind: WorkKind::Plain,
                                });
                            }
                        }
                    }
                    let h = d.procs.get_mut(&target).unwrap().ref_for(RefTarget::Node(nid));
                    let new_ty = if ty == BINDER_TYPE_BINDER {
                        BINDER_TYPE_HANDLE
                    } else {
                        BINDER_TYPE_WEAK_HANDLE
                    };
                    txn.data[o..o + 4].copy_from_slice(&new_ty.to_le_bytes());
                    txn.data[o + 8..o + 16].copy_from_slice(&(h as u64).to_le_bytes());
                    txn.data[o + 16..o + 24].copy_from_slice(&0u64.to_le_bytes());
                }
                BINDER_TYPE_HANDLE | BINDER_TYPE_WEAK_HANDLE => {
                    let h = u32::from_le_bytes(txn.data[o + 8..o + 12].try_into().unwrap());
                    let rt = match d.procs.get(&src).and_then(|p| p.refs.get(&h)) {
                        Some(r) => r.clone(),
                        None if h == 0 => match d.context_mgr {
                            Some(c) => RefTarget::Node(c),
                            None => RefTarget::Stub("servicemanager".into()),
                        },
                        None => return Err(BR_FAILED_REPLY),
                    };
                    match rt {
                        RefTarget::Node(nid) => {
                            let n = d.nodes.get(&nid).ok_or(BR_DEAD_REPLY)?;
                            if n.owner == target {
                                // Back home: the owner sees its own object again.
                                let (ptr, cookie) = (n.ptr, n.cookie);
                                let new_ty = if ty == BINDER_TYPE_HANDLE {
                                    BINDER_TYPE_BINDER
                                } else {
                                    BINDER_TYPE_WEAK_BINDER
                                };
                                txn.data[o..o + 4].copy_from_slice(&new_ty.to_le_bytes());
                                txn.data[o + 8..o + 16].copy_from_slice(&ptr.to_le_bytes());
                                txn.data[o + 16..o + 24].copy_from_slice(&cookie.to_le_bytes());
                            } else {
                                let nh = d.procs.get_mut(&target).unwrap().ref_for(RefTarget::Node(nid));
                                txn.data[o + 8..o + 16].copy_from_slice(&(nh as u64).to_le_bytes());
                            }
                        }
                        RefTarget::Stub(name) => {
                            let nh = d.procs.get_mut(&target).unwrap().ref_for(RefTarget::Stub(name));
                            txn.data[o + 8..o + 16].copy_from_slice(&(nh as u64).to_le_bytes());
                        }
                    }
                }
                BINDER_TYPE_FD => {
                    let fd = u32::from_le_bytes(txn.data[o + 8..o + 12].try_into().unwrap()) as i32;
                    let nfd = *fd_map.get(&fd).ok_or(BR_FAILED_REPLY)?;
                    txn.data[o + 8..o + 12].copy_from_slice(&(nfd as u32).to_le_bytes());
                }
                _ => return Err(BR_FAILED_REPLY),
            }
        }

        // Copy data + offsets into the target's receive buffer.
        let data_len = (txn.data.len() as u64 + 7) & !7;
        let offs_bytes: Vec<u8> = txn.offsets.iter().flat_map(|o| o.to_le_bytes()).collect();
        let tp = d.procs.get_mut(&target).unwrap();
        let async_node = if oneway { node } else { None };
        let buf = tp
            .alloc(data_len + offs_bytes.len() as u64, async_node)
            .ok_or(BR_FAILED_REPLY)?;
        let space = tp.space.clone().ok_or(BR_FAILED_REPLY)?;
        if (!txn.data.is_empty() && space.write(buf, &txn.data).is_err())
            || (!offs_bytes.is_empty() && space.write(buf + data_len, &offs_bytes).is_err())
        {
            return Err(BR_FAILED_REPLY);
        }

        let mut rec = Vec::with_capacity(68);
        rec.extend_from_slice(&(if is_reply { BR_REPLY } else { BR_TRANSACTION }).to_le_bytes());
        let (nptr, ncookie) = node
            .and_then(|n| d.nodes.get(&n))
            .map(|n| (n.ptr, n.cookie))
            .unwrap_or((0, 0));
        rec.extend_from_slice(&nptr.to_le_bytes());
        rec.extend_from_slice(&ncookie.to_le_bytes());
        rec.extend_from_slice(&txn.code.to_le_bytes());
        rec.extend_from_slice(&txn.flags.to_le_bytes());
        rec.extend_from_slice(&(if oneway { 0 } else { self.pid }).to_le_bytes());
        rec.extend_from_slice(&sender_euid.to_le_bytes());
        rec.extend_from_slice(&(txn.data.len() as u64).to_le_bytes());
        rec.extend_from_slice(&(offs_bytes.len() as u64).to_le_bytes());
        rec.extend_from_slice(&buf.to_le_bytes());
        rec.extend_from_slice(&(if offs_bytes.is_empty() { 0 } else { buf + data_len }).to_le_bytes());

        let work = Work {
            bytes: rec,
            kind: if is_reply {
                WorkKind::Reply
            } else {
                WorkKind::Txn {
                    from_proc: src,
                    from_tid: tid,
                    oneway,
                }
            },
        };
        if is_reply {
            let th = tp.threads.entry(target_tid.unwrap()).or_default();
            if matches!(th.stack.last(), Some(Frame::Out { .. })) {
                th.stack.pop();
            }
            th.todo.push_back(work);
        } else if oneway {
            let nid = node.unwrap();
            let n = d.nodes.get_mut(&nid).unwrap();
            if n.async_busy {
                n.async_todo.push_back(work);
            } else {
                n.async_busy = true;
                d.procs.get_mut(&target).unwrap().todo.push_back(work);
            }
        } else {
            match target_tid {
                Some(t) => tp.threads.entry(t).or_default().todo.push_back(work),
                None => tp.todo.push_back(work),
            }
        }

        let sp = d.procs.get_mut(&src).ok_or(BR_DEAD_REPLY)?;
        let me = sp.threads.entry(tid).or_default();
        me.todo.extend(acquire_work);
        me.todo.push_back(Work::cmd(BR_TRANSACTION_COMPLETE));
        if !is_reply && !oneway {
            me.stack.push(Frame::Out { to: target });
        }
        drop(guard);
        self.dev.cv.notify_all();
        Ok(())
    }

    /// Fills the read buffer for thread `tid`. Blocks (polling `interrupted` every
    /// 20 ms) while there is nothing to read; `Err` is the errno to return.
    pub fn read(
        &self,
        tid: i32,
        cap: usize,
        already: usize,
        interrupted: &dyn Fn() -> Option<i64>,
    ) -> Result<Vec<u8>, i64> {
        let mut out: Vec<u8> = Vec::new();
        let mut d = self.dev.lock();
        loop {
            let p = d.procs.get_mut(&self.proc_id).ok_or(-9i64)?;
            let th = p.threads.entry(tid).or_default();
            let for_proc = th.stack.is_empty()
                && th.todo.is_empty()
                && (th.looper & (LOOPER_ENTERED | LOOPER_REGISTERED)) != 0;
            if !th.todo.is_empty() || (for_proc && !p.todo.is_empty()) {
                th.waiting_for_proc = false;
                break;
            }
            if let Some(e) = interrupted() {
                if let Some(th) = d
                    .procs
                    .get_mut(&self.proc_id)
                    .and_then(|p| p.threads.get_mut(&tid))
                {
                    th.waiting_for_proc = false;
                }
                return Err(e);
            }
            th.waiting_for_proc = for_proc;
            d = self
                .dev
                .cv
                .wait_timeout(d, Duration::from_millis(20))
                .unwrap_or_else(|p| p.into_inner())
                .0;
        }

        let p = d.procs.get_mut(&self.proc_id).ok_or(-9i64)?;
        if already == 0 && cap >= 4 {
            out.extend_from_slice(&BR_NOOP.to_le_bytes());
        }
        loop {
            let room = cap.saturating_sub(already + out.len());
            let th = p.threads.get_mut(&tid).unwrap();
            let from_thread = !th.todo.is_empty();
            let for_proc = th.stack.is_empty() && (th.looper & (LOOPER_ENTERED | LOOPER_REGISTERED)) != 0;
            let next_len = if from_thread {
                th.todo.front().map(|w| w.bytes.len())
            } else if for_proc {
                p.todo.front().map(|w| w.bytes.len())
            } else {
                None
            };
            let Some(len) = next_len else { break };
            if len > room {
                break;
            }
            let w = if from_thread {
                th.todo.pop_front().unwrap()
            } else {
                p.todo.pop_front().unwrap()
            };
            out.extend_from_slice(&w.bytes);
            let th = p.threads.get_mut(&tid).unwrap();
            match w.kind {
                WorkKind::Plain => continue,
                WorkKind::Reply => break,
                WorkKind::Txn {
                    from_proc,
                    from_tid,
                    oneway,
                } => {
                    if !oneway {
                        th.stack.push(Frame::In { from_proc, from_tid });
                    }
                    break;
                }
            }
        }

        // Ask for another looper thread when nobody else is left to take proc work.
        let th = p.threads.get(&tid).unwrap();
        if (th.looper & (LOOPER_ENTERED | LOOPER_REGISTERED)) != 0
            && p.requested_threads == 0
            && p.started_threads < p.max_threads
            && !p.threads.iter().any(|(&t, x)| t != tid && x.waiting_for_proc)
            && already == 0
            && out.len() >= 4
        {
            p.requested_threads += 1;
            out[0..4].copy_from_slice(&BR_SPAWN_LOOPER.to_le_bytes());
        }
        Ok(out)
    }

    pub fn poll_readable(&self) -> bool {
        self.with(|p| p.has_work()).unwrap_or(false)
    }

    // --- snapshot support ---------------------------------------------------------------

    /// State of a proc that only talks to stubs, for zygote snapshots. `Err` when it
    /// holds anything that cannot be rebuilt (refs to other procs, queued work).
    pub fn snapshot(&self) -> Result<ProcSnapshot, String> {
        let d = self.dev.lock();
        let p = d.procs.get(&self.proc_id).ok_or("binder proc already released")?;
        if p.has_work() || p.threads.values().any(|t| !t.stack.is_empty()) {
            return Err("binder has transactions in flight".into());
        }
        let mut stubs = Vec::new();
        for (&h, r) in &p.refs {
            match r {
                RefTarget::Stub(n) => stubs.push((h, n.clone())),
                RefTarget::Node(_) => return Err("binder holds refs to other processes".into()),
            }
        }
        if d.context_mgr.is_some_and(|c| d.nodes.get(&c).is_some_and(|n| n.owner == self.proc_id)) {
            return Err("process is the binder context manager".into());
        }
        Ok(ProcSnapshot {
            mmap: p.mmap,
            bufs: p.bufs.iter().map(|(&o, b)| (o, b.len)).collect(),
            stubs,
            next_handle: p.next_handle,
            max_threads: p.max_threads,
            loopers: p.threads.iter().map(|(&t, th)| (t, th.looper)).collect(),
            started_threads: p.started_threads,
        })
    }

    pub fn restore(&self, s: &ProcSnapshot, space: Option<DynarmicSpace>) {
        self.with(|p| {
            p.mmap = s.mmap;
            p.space = if s.mmap.is_some() { space } else { None };
            p.bufs = s
                .bufs
                .iter()
                .map(|&(o, len)| (o, Buf { len, async_node: None }))
                .collect();
            p.refs = s
                .stubs
                .iter()
                .map(|(h, n)| (*h, RefTarget::Stub(n.clone())))
                .collect();
            p.next_handle = s.next_handle;
            p.max_threads = s.max_threads;
            p.started_threads = s.started_threads;
            for &(t, looper) in &s.loopers {
                p.threads.entry(t).or_default().looper = looper;
            }
        });
    }
}

impl BinderState {
    /// After an in-place snapshot restore the threads run under new (global) tids: move the
    /// per-thread state (looper registration) recorded under the snapshot tids.
    pub fn remap_tids(&self, map: &std::collections::HashMap<i32, i32>) {
        self.with(|p| {
            let old = std::mem::take(&mut p.threads);
            for (t, th) in old {
                p.threads.insert(*map.get(&t).unwrap_or(&t), th);
            }
        });
    }
}

pub struct ProcSnapshot {
    pub mmap: Option<(u64, u64)>,
    pub bufs: Vec<(u64, u64)>,
    pub stubs: Vec<(u32, String)>,
    pub next_handle: u32,
    pub max_threads: u32,
    pub loopers: Vec<(i32, u32)>,
    pub started_threads: u32,
}
