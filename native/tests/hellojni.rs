//! Loads the hellojni sample's arm64 library and calls a function that needs no JVM.

use a2w_native::cpu::Cpu;
use a2w_native::runtime::Runtime;
use a2w_native::unicorn_cpu::UnicornCpu;
use std::path::Path;

#[test]
fn load_and_call_fib() {
    let so = Path::new(env!("CARGO_MANIFEST_DIR")).join("../samples/hellojni/build/lib/arm64-v8a/libhellojni.so");
    if !so.is_file() {
        eprintln!("skipped: build samples/hellojni first");
        return;
    }
    let mut cpu = UnicornCpu::new().unwrap();
    let mut rt = Runtime::new(&mut cpu).unwrap();
    rt.skip_jni_onload = true;
    rt.load_library(&mut cpu, &so).unwrap();
    let lib = rt.lib_by_name("libhellojni.so").unwrap();
    let fib = *lib.exports.get("Java_com_example_hellojni_MainActivity_fib").unwrap();
    assert_eq!(rt.call(&mut cpu, fib, &[0, 0, 20]).unwrap(), 6765);
    let t = std::time::Instant::now();
    assert_eq!(rt.call(&mut cpu, fib, &[0, 0, 30]).unwrap(), 832040);
    eprintln!("fib(30) under Unicorn: {:?}", t.elapsed());
    let _ = cpu.sp();
}
