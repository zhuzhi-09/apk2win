//! CLI entrypoint for `wkernel`: runs an ARM64 Linux shell/command directly on Windows.

use std::path::PathBuf;

use a2w_native::wkernel::{run_cli, CliConfig};

/// The host's heap allocator with an emergency reserve. Under a commit limit a Rust allocation
/// can be refused, and Rust's answer to that is aborting the whole host (every guest process
/// with it). A committed block is held back instead: on a refusal it is given up and the
/// allocation retried, so the host gets on with its work while guest memory, which fails
/// softly, runs out and the guest is OOM-killed. The block is taken back once commit allows.
mod reserve_alloc {
    use std::alloc::{GlobalAlloc, Layout, System};
    use std::ffi::c_void;
    use std::sync::atomic::{AtomicPtr, AtomicU32, Ordering};

    const RESERVE_BYTES: usize = 16 << 20;
    const MEM_COMMIT: u32 = 0x1000;
    const MEM_RESERVE: u32 = 0x2000;
    const MEM_RELEASE: u32 = 0x8000;
    const PAGE_READWRITE: u32 = 0x04;

    #[link(name = "kernel32")]
    extern "system" {
        fn VirtualAlloc(p: *mut c_void, size: usize, kind: u32, prot: u32) -> *mut c_void;
        fn VirtualFree(p: *mut c_void, size: usize, kind: u32) -> i32;
    }

    static RESERVE: AtomicPtr<c_void> = AtomicPtr::new(std::ptr::null_mut());
    /// Allocations since the reserve was given up; every 4096th tries to take it back.
    static SINCE_RELEASE: AtomicU32 = AtomicU32::new(0);

    pub fn take_reserve() -> bool {
        if !RESERVE.load(Ordering::Acquire).is_null() {
            return true;
        }
        let p = unsafe { VirtualAlloc(std::ptr::null_mut(), RESERVE_BYTES, MEM_RESERVE | MEM_COMMIT, PAGE_READWRITE) };
        if p.is_null() {
            return false;
        }
        if RESERVE.compare_exchange(std::ptr::null_mut(), p, Ordering::AcqRel, Ordering::Acquire).is_err() {
            unsafe { VirtualFree(p, 0, MEM_RELEASE) };
        }
        true
    }

    fn give_up_reserve() -> bool {
        let p = RESERVE.swap(std::ptr::null_mut(), Ordering::AcqRel);
        if p.is_null() {
            return false;
        }
        unsafe { VirtualFree(p, 0, MEM_RELEASE) };
        SINCE_RELEASE.store(0, Ordering::Relaxed);
        true
    }

    fn after_success() {
        if RESERVE.load(Ordering::Relaxed).is_null()
            && SINCE_RELEASE.fetch_add(1, Ordering::Relaxed) % 4096 == 4095
        {
            take_reserve();
        }
    }

    pub struct ReserveAlloc;

    unsafe impl GlobalAlloc for ReserveAlloc {
        unsafe fn alloc(&self, layout: Layout) -> *mut u8 {
            let mut p = System.alloc(layout);
            if p.is_null() && give_up_reserve() {
                p = System.alloc(layout);
            }
            if !p.is_null() {
                after_success();
            }
            p
        }

        unsafe fn alloc_zeroed(&self, layout: Layout) -> *mut u8 {
            let mut p = System.alloc_zeroed(layout);
            if p.is_null() && give_up_reserve() {
                p = System.alloc_zeroed(layout);
            }
            if !p.is_null() {
                after_success();
            }
            p
        }

        unsafe fn realloc(&self, ptr: *mut u8, layout: Layout, new_size: usize) -> *mut u8 {
            let mut p = System.realloc(ptr, layout, new_size);
            if p.is_null() && give_up_reserve() {
                p = System.realloc(ptr, layout, new_size);
            }
            if !p.is_null() {
                after_success();
            }
            p
        }

        unsafe fn dealloc(&self, ptr: *mut u8, layout: Layout) {
            System.dealloc(ptr, layout)
        }
    }
}

#[global_allocator]
static GLOBAL: reserve_alloc::ReserveAlloc = reserve_alloc::ReserveAlloc;

fn find_default_rootfs() -> PathBuf {
    if let Ok(env_p) = std::env::var("WKERNEL_ROOTFS") {
        let p = PathBuf::from(env_p);
        if p.is_dir() {
            return p;
        }
    }
    if let Ok(exe) = std::env::current_exe() {
        for anc in exe.ancestors() {
            let cand = anc.join("linux-rootfs");
            if cand.is_dir() {
                return cand;
            }
        }
    }
    PathBuf::from("linux-rootfs")
}

fn main() {
    reserve_alloc::take_reserve();
    // The main thread runs a guest thread too (and snapshot restore): commit its stack now,
    // while memory is plentiful, so it cannot die of a refused stack-growth commit later.
    let _ = a2w_native::wkernel::hoststack::precommit(a2w_native::wkernel::hoststack::GUEST_STACK_COMMIT);
    let mut args = std::env::args().skip(1).peekable();
    let mut rootfs: Option<PathBuf> = None;
    let mut cwd = "/root".to_string();
    let mut trace = std::env::var("WKERNEL_TRACE").is_ok_and(|v| v == "1");
    let mut env: Vec<String> = Vec::new();
    let mut cmd: Vec<String> = Vec::new();
    let mut restore: Option<PathBuf> = None;
    let mut zygote: Option<PathBuf> = None;

    while let Some(arg) = args.next() {
        match arg.as_str() {
            "--rootfs" => {
                if let Some(p) = args.next() {
                    rootfs = Some(PathBuf::from(p));
                }
            }
            "--cwd" => {
                if let Some(c) = args.next() {
                    cwd = c;
                }
            }
            "--env" => {
                if let Some(kv) = args.next() {
                    env.push(kv);
                }
            }
            "--trace" => trace = true,
            "--restore" => {
                if let Some(p) = args.next() {
                    restore = Some(PathBuf::from(p));
                }
            }
            "--zygote" => {
                if let Some(p) = args.next() {
                    zygote = Some(PathBuf::from(p));
                }
            }
            "--help" | "-h" => {
                println!("Usage: wkernel [--rootfs <dir>] [--cwd <dir>] [--env KEY=VAL]... [--trace] [--restore <snapshot>] [--zygote <snapshot>] [command [args...]]");
                println!("  --zygote: guest execve(\"/dev/wkzygote\", argv) replaces the calling process with the snapshot");
                return;
            }
            "--" => {
                cmd.extend(args);
                break;
            }
            _ => {
                cmd.push(arg);
                cmd.extend(args);
                break;
            }
        }
    }

    let rootfs = rootfs.unwrap_or_else(find_default_rootfs);
    let code = run_cli(CliConfig {
        rootfs,
        cwd,
        env,
        cmd,
        trace,
        restore,
        zygote,
    });
    std::process::exit(code);
}
