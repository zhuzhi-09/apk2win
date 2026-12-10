//! Loads the hellojni sample's arm64 library and calls a function that needs no JVM, on every
//! CPU backend.

use a2w_native::cpu::Cpu;
use a2w_native::runtime::Runtime;
use std::path::{Path, PathBuf};

fn sample() -> Option<PathBuf> {
    let so = Path::new(env!("CARGO_MANIFEST_DIR")).join("../samples/hellojni/build/lib/arm64-v8a/libhellojni.so");
    if so.is_file() {
        Some(so)
    } else {
        eprintln!("skipped: build samples/hellojni first");
        None
    }
}

fn fib_on(cpu: &mut dyn Cpu, so: &Path, backend: &str) {
    let root = Path::new(env!("CARGO_MANIFEST_DIR")).join("../rootfs");
    let mut rt = Runtime::new_with_fs_root(cpu, root).unwrap();
    rt.skip_jni_onload = true;
    rt.load_library(cpu, so).unwrap();
    let lib = rt.lib_by_name("libhellojni.so").unwrap();
    let fib = *lib.exports.get("Java_com_example_hellojni_MainActivity_fib").unwrap();
    assert_eq!(rt.call(cpu, fib, &[0, 0, 20]).unwrap(), 6765);
    let t = std::time::Instant::now();
    assert_eq!(rt.call(cpu, fib, &[0, 0, 30]).unwrap(), 832040);
    eprintln!("fib(30) under {backend}: {:?}", t.elapsed());
}

/// Bionic's pthread_setspecific reads the thread object from `[TPIDR_EL0 + 8]` and stores key
/// data at `thread + 0xe8`. If the runtime's bootstrap is wrong (for example a self-referential
/// slot 1), libc's `__pthread_internal_add` zeroes that pointer and every later pthread
/// key access faults, so pin the layout down here.
fn check_bionic_thread_layout(cpu: &mut dyn Cpu, backend: &str) {
    let root = Path::new(env!("CARGO_MANIFEST_DIR")).join("../rootfs");
    let rt = Runtime::new_with_fs_root(cpu, root).unwrap();
    let tls = cpu.tpidr();
    let thread = cpu.read_u64(tls + 8).unwrap();
    assert_ne!(thread, 0, "{backend}: TLS slot 1 (thread) must not be zero");
    assert_ne!(thread, tls, "{backend}: TLS slot 1 must point at pthread_internal_t, not at the slot array");
    assert_eq!(cpu.read_u64(thread + 0xb0).unwrap(), tls, "{backend}: thread->tls must be where TPIDR_EL0 points");
    // Deliberately not the pid, so bionic takes its stack bounds from the thread structure.
    let tid = cpu.read_u32(thread + 0x10).unwrap();
    assert!(tid != 0 && tid != std::process::id(), "{backend}: thread->tid = {tid}");
    assert_eq!(cpu.read_u32(thread + 0x14).unwrap(), std::process::id(), "{backend}: cached pid");
    assert_eq!(cpu.read_u64(tls).unwrap(), tls, "{backend}: TLS_SLOT_SELF");
    // key_data[] must start empty; libc allocates keys after this.
    for i in 0..4u64 {
        assert_eq!(cpu.read_u64(thread + 0xe8 + i * 16).unwrap(), 0, "{backend}: key_data seq must start zeroed");
    }
    drop(rt);
}

#[cfg(feature = "unicorn")]
#[test]
fn bionic_thread_layout_unicorn() {
    let mut cpu = a2w_native::unicorn_cpu::UnicornCpu::new().unwrap();
    check_bionic_thread_layout(&mut cpu, "Unicorn");
}

#[cfg(feature = "dynarmic")]
#[test]
fn bionic_thread_layout_dynarmic() {
    let mut cpu = a2w_native::dynarmic_cpu::DynarmicCpu::new().unwrap();
    check_bionic_thread_layout(&mut cpu, "dynarmic");
}

#[cfg(feature = "unicorn")]
#[test]
fn fib_unicorn() {
    let Some(so) = sample() else { return };
    let mut cpu = a2w_native::unicorn_cpu::UnicornCpu::new().unwrap();
    fib_on(&mut cpu, &so, "Unicorn");
}

#[cfg(feature = "dynarmic")]
#[test]
fn fib_dynarmic() {
    let Some(so) = sample() else { return };
    let mut cpu = a2w_native::dynarmic_cpu::DynarmicCpu::new().unwrap();
    fib_on(&mut cpu, &so, "dynarmic");
}

/// Guest pthreads: four workers contend on a mutex, pass a token round with a condvar, exit and
/// are joined. `apk2win_threads` returns the counter plus 1 000 000 when the ring order held.
fn threads_on(cpu: &mut dyn Cpu, so: &Path, backend: &str) {
    let root = Path::new(env!("CARGO_MANIFEST_DIR")).join("../rootfs");
    let mut rt = Runtime::new_with_fs_root(cpu, root).unwrap();
    rt.skip_jni_onload = true;
    let gil = rt.gil.clone();
    gil.acquire();
    rt.enter(cpu, std::ptr::null_mut()).unwrap();
    rt.load_library(cpu, so).unwrap();
    let f = *rt.lib_by_name("libhellojni.so").unwrap().exports.get("apk2win_threads").unwrap();
    let t = std::time::Instant::now();
    let r = rt.call(cpu, f, &[4]).unwrap() as i64;
    eprintln!("threads(4) under {backend}: {r} in {:?}", t.elapsed());
    assert_eq!(r, 1_040_000, "{backend}");
    // Every worker has been joined; the last ones may still be leaving their host threads.
    let deadline = std::time::Instant::now() + std::time::Duration::from_secs(5);
    while rt.live_threads.load(std::sync::atomic::Ordering::SeqCst) != 0 {
        assert!(std::time::Instant::now() < deadline, "{backend}: threads did not finish");
        rt.sleep(cpu, std::time::Duration::from_millis(1));
    }
    gil.release();
}

#[cfg(feature = "dynarmic")]
#[test]
fn threads_dynarmic() {
    let Some(so) = sample() else { return };
    let mut cpu = a2w_native::dynarmic_cpu::DynarmicCpu::new().unwrap();
    threads_on(&mut cpu, &so, "dynarmic");
}

/// Unicorn cannot be driven from several host threads, so it refuses to start guest threads;
/// pthread_create then fails and the sample reports step -2 instead of hanging or crashing.
#[cfg(feature = "unicorn")]
#[test]
fn threads_unicorn_refused() {
    let Some(so) = sample() else { return };
    let mut cpu = a2w_native::unicorn_cpu::UnicornCpu::new().unwrap();
    let root = Path::new(env!("CARGO_MANIFEST_DIR")).join("../rootfs");
    let mut rt = Runtime::new_with_fs_root(&mut cpu, root).unwrap();
    rt.skip_jni_onload = true;
    rt.load_library(&mut cpu, &so).unwrap();
    let f = *rt.lib_by_name("libhellojni.so").unwrap().exports.get("apk2win_threads").unwrap();
    assert_eq!(rt.call(&mut cpu, f, &[4]).unwrap() as i64, -6);
}

/// timerfd + ALooper callback on a thread, eventfd + epoll across threads, a pipe, ALooper_wake.
#[cfg(feature = "dynarmic")]
#[test]
fn io_dynarmic() {
    let Some(so) = sample() else { return };
    let mut cpu = a2w_native::dynarmic_cpu::DynarmicCpu::new().unwrap();
    let cpu: &mut dyn Cpu = &mut cpu;
    let root = Path::new(env!("CARGO_MANIFEST_DIR")).join("../rootfs");
    let mut rt = Runtime::new_with_fs_root(cpu, root).unwrap();
    rt.skip_jni_onload = true;
    let gil = rt.gil.clone();
    gil.acquire();
    rt.enter(cpu, std::ptr::null_mut()).unwrap();
    rt.load_library(cpu, &so).unwrap();
    let f = *rt.lib_by_name("libhellojni.so").unwrap().exports.get("apk2win_io").unwrap();
    assert_eq!(rt.call(cpu, f, &[]).unwrap() as i64, 15);
    let deadline = std::time::Instant::now() + std::time::Duration::from_secs(5);
    while rt.live_threads.load(std::sync::atomic::Ordering::SeqCst) != 0 {
        assert!(std::time::Instant::now() < deadline, "threads did not finish");
        rt.sleep(cpu, std::time::Duration::from_millis(1));
    }
    gil.release();
}

/// EGL pbuffer + GLES 2 on ANGLE: shaders, a client-side vertex array, a buffer offset, readback.
#[cfg(feature = "dynarmic")]
#[test]
fn gl_dynarmic() {
    let Some(so) = sample() else { return };
    let mut cpu = a2w_native::dynarmic_cpu::DynarmicCpu::new().unwrap();
    let cpu: &mut dyn Cpu = &mut cpu;
    let root = Path::new(env!("CARGO_MANIFEST_DIR")).join("../rootfs");
    let mut rt = Runtime::new_with_fs_root(cpu, root).unwrap();
    rt.skip_jni_onload = true;
    let gil = rt.gil.clone();
    gil.acquire();
    rt.enter(cpu, std::ptr::null_mut()).unwrap();
    rt.load_library(cpu, &so).unwrap();
    let f = *rt.lib_by_name("libhellojni.so").unwrap().exports.get("apk2win_gl").unwrap();
    assert_eq!(rt.call(cpu, f, &[]).unwrap() as i64, 15);
    gil.release();
}
