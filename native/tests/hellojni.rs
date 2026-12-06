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
