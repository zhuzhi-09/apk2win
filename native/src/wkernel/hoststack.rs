//! Host thread stacks under commit pressure.
//!
//! A Windows thread stack is reserved up front but committed a page at a time as it grows
//! (through the guard page). When the host refuses that commit (process or system commit
//! limit reached) the thread dies of STATUS_STACK_OVERFLOW and takes the whole of wkernel
//! with it. Guest threads therefore commit a fixed slice of their stack when they start,
//! where a refusal can still be handled (the guest process is killed, as Linux's OOM killer
//! would), and only grow beyond it in the rare deep case.

use std::ffi::c_void;
use std::sync::atomic::{AtomicUsize, Ordering};

#[repr(C)]
struct MemoryBasicInformation {
    base_address: *mut c_void,
    allocation_base: *mut c_void,
    allocation_protect: u32,
    partition_id: u16,
    region_size: usize,
    state: u32,
    protect: u32,
    kind: u32,
}

extern "system" {
    fn GetCurrentThreadStackLimits(low: *mut usize, high: *mut usize);
    fn VirtualQuery(addr: *const c_void, info: *mut MemoryBasicInformation, len: usize) -> usize;
    fn VirtualAlloc(addr: *mut c_void, size: usize, kind: u32, protect: u32) -> *mut c_void;
}

const MEM_COMMIT: u32 = 0x1000;
const PAGE_READWRITE: u32 = 0x04;
const PAGE_GUARD: u32 = 0x100;
const PAGE: usize = 4096;

/// Stack committed when a guest thread starts.
pub const GUEST_STACK_COMMIT: usize = 256 * 1024; // deepest seen: 164 KiB

/// Bytes of the current thread's stack that are committed (from the top), and the address
/// of the guard page below them (0 if none).
fn committed() -> (usize, usize, usize, usize) {
    let (mut low, mut high) = (0usize, 0usize);
    unsafe { GetCurrentThreadStackLimits(&mut low, &mut high) };
    let mut addr = high;
    let mut guard = 0;
    while addr > low {
        let mut mbi: MemoryBasicInformation = unsafe { std::mem::zeroed() };
        if unsafe { VirtualQuery((addr - 1) as *const c_void, &mut mbi, std::mem::size_of_val(&mbi)) } == 0 {
            break;
        }
        if mbi.state != MEM_COMMIT {
            break;
        }
        if mbi.protect & PAGE_GUARD != 0 {
            guard = mbi.base_address as usize;
            break;
        }
        addr = mbi.base_address as usize;
    }
    (low, high, high - addr, guard)
}

/// Commits the top `bytes` of the current thread's stack and moves its guard page below
/// them. False when the host refused (out of memory).
pub fn precommit(bytes: usize) -> bool {
    let (low, high, have, guard) = committed();
    if have >= bytes || guard == 0 {
        return true;
    }
    let target = high - bytes;
    // Keep some reserve below for the guard page and Windows' own stack guarantee.
    if target < low + 16 * PAGE {
        return true;
    }
    unsafe {
        // Everything from the target up to (and including) the old guard page.
        let len = guard + PAGE - target;
        if VirtualAlloc(target as *mut c_void, len, MEM_COMMIT, PAGE_READWRITE).is_null() {
            return false;
        }
        // The new guard page right below, so deeper growth works as before.
        if VirtualAlloc((target - PAGE) as *mut c_void, PAGE, MEM_COMMIT, PAGE_READWRITE | PAGE_GUARD).is_null() {
            return false;
        }
        // NT_TIB.StackLimit, which the guard-page handler keeps at the lowest committed
        // address: exception unwinding rejects frames below it (fail-fast otherwise).
        let teb: usize;
        std::arch::asm!("mov {}, gs:[0x30]", out(reg) teb, options(nostack, readonly, preserves_flags));
        *((teb + 0x10) as *mut usize) = target;
    }
    true
}

/// With WKERNEL_STACKSTAT set: reports when a guest thread's committed stack reaches a new
/// maximum (to size GUEST_STACK_COMMIT).
pub fn report_depth() {
    static ON: std::sync::OnceLock<bool> = std::sync::OnceLock::new();
    if !*ON.get_or_init(|| std::env::var_os("WKERNEL_STACKSTAT").is_some()) {
        return;
    }
    static MAX: AtomicUsize = AtomicUsize::new(0);
    let (_, _, have, _) = committed();
    if have > MAX.load(Ordering::Relaxed) + 16 * 1024 {
        MAX.fetch_max(have, Ordering::Relaxed);
        eprintln!(
            "[stackstat] {} committed {} KiB",
            std::thread::current().name().unwrap_or("?"),
            have / 1024
        );
    }
}
