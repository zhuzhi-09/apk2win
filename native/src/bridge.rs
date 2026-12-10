//! Entry points called by apk2win.runtime.NativeBridge in the host JVM.

use crate::cpu::{Cpu, CpuError};
use crate::jni::{jcall, java_string, JEnv, JObj};
use crate::runtime::Runtime;
use std::cell::Cell;
use std::ffi::c_void;
use std::sync::atomic::{AtomicPtr, Ordering};
use std::sync::Mutex;

struct Native {
    cpu: Box<dyn Cpu + Send>,
    rt: Runtime,
}

/// Created on first use and never freed: guest threads keep pointers into it.
static NATIVE: AtomicPtr<Native> = AtomicPtr::new(std::ptr::null_mut());
static CREATE: Mutex<()> = Mutex::new(());

thread_local! {
    /// Calls from Java into the guest this host thread is in (nested ones count once each).
    static INSIDE: Cell<usize> = const { Cell::new(0) };
}

const FIND_CLASS: usize = 6;
const THROW_NEW: usize = 14;
const GET_ARRAY_LENGTH: usize = 171;
const GET_OBJECT_ARRAY_ELEMENT: usize = 173;
const GET_LONG_ARRAY_REGION: usize = 204;

fn throw(env: JEnv, class: &str, msg: &str) {
    let c = format!("{class}\0");
    let m = format!("{}\0", msg.replace('\0', " "));
    let cls = jcall!(env, FIND_CLASS, fn(*const u8) -> JObj, c.as_ptr());
    if !cls.is_null() {
        jcall!(env, THROW_NEW, fn(JObj, *const u8) -> i32, cls, m.as_ptr());
    }
}

fn native() -> Result<*mut Native, CpuError> {
    let p = NATIVE.load(Ordering::Acquire);
    if !p.is_null() {
        return Ok(p);
    }
    let _g = CREATE.lock().unwrap_or_else(|p| p.into_inner());
    let p = NATIVE.load(Ordering::Acquire);
    if !p.is_null() {
        return Ok(p);
    }
    let mut cpu = crate::cpu::new_cpu()?;
    let rt = Runtime::new(cpu.as_mut())?;
    let p = Box::into_raw(Box::new(Native { cpu, rt }));
    NATIVE.store(p, Ordering::Release);
    Ok(p)
}

/// Runs `f` with the runtime (created on first use) holding the guest lock, turning errors and
/// panics into Java exceptions.
fn with_native<T: Default>(env: JEnv, f: impl FnOnce(&mut Native) -> Result<T, CpuError>) -> T {
    // A call from Java made while a guest call on this thread is inside Java (native -> Java ->
    // native) is fine: that call released the lock and saved its state (Runtime::unlocked), and
    // Runtime::enter starts this one below its stack frames. Re-entry without that (INSIDE set
    // but nothing paused) would trample the running call.
    let paused = crate::runtime::paused_calls();
    if INSIDE.with(|c| c.get()) > paused {
        throw(env, "java/lang/UnsupportedOperationException",
            "apk2win: a native method was called from inside native code without going through Java");
        return T::default();
    }
    crate::jni::remember_vm(env);
    let result = std::panic::catch_unwind(std::panic::AssertUnwindSafe(|| {
        let p = native()?;
        let gil = unsafe { (*p).rt.gil.clone() };
        gil.acquire();
        // Ends the call even if `f` panics, so the lock is never left held.
        struct Leave(*mut Native);
        impl Drop for Leave {
            fn drop(&mut self) {
                INSIDE.with(|c| c.set(c.get() - 1));
                let n = unsafe { &mut *self.0 };
                n.rt.leave();
                n.rt.gil.clone().release();
                crate::threads::note(|| "back in Java".into());
            }
        }
        let _leave = Leave(p);
        let n = unsafe { &mut *p };
        INSIDE.with(|c| c.set(c.get() + 1));
        n.rt.enter(n.cpu.as_mut(), env).and_then(|_| f(n))
    }));
    match result {
        Ok(Ok(v)) => v,
        Ok(Err(e)) => {
            eprintln!("[native] error thrown to Java: {e}");
            throw(env, "java/lang/Error", &format!("apk2win native: {e}"));
            T::default()
        }
        Err(p) => {
            let msg = p.downcast_ref::<String>().cloned()
                .or_else(|| p.downcast_ref::<&str>().map(|s| s.to_string()))
                .unwrap_or_else(|| "panic".into());
            throw(env, "java/lang/Error", &format!("apk2win native panic: {msg}"));
            T::default()
        }
    }
}

/// static native void load0(String hostPath)
#[no_mangle]
pub extern "system" fn Java_apk2win_runtime_NativeBridge_load0(env: JEnv, cls: JObj, path: JObj) {
    crate::window::remember_bridge(env, cls);
    let path = java_string(env, path);
    with_native(env, |n| n.rt.load_library(n.cpu.as_mut(), std::path::Path::new(&path)))
}

/// JNI name mangling of one identifier part.
fn mangle(s: &str) -> String {
    let mut out = String::new();
    for ch in s.chars() {
        match ch {
            '/' | '.' => out.push('_'),
            '_' => out.push_str("_1"),
            ';' => out.push_str("_2"),
            '[' => out.push_str("_3"),
            c if c.is_ascii_alphanumeric() => out.push(c),
            c => {
                let mut buf = [0u16; 2];
                for u in c.encode_utf16(&mut buf) {
                    out.push_str(&format!("_0{:04x}", u));
                }
            }
        }
    }
    out
}

/// static native long find(String className, String name, String desc): guest address or 0.
#[no_mangle]
pub extern "system" fn Java_apk2win_runtime_NativeBridge_find(env: JEnv, _cls: JObj, class: JObj, name: JObj, desc: JObj) -> i64 {
    let (class, name, desc) = (java_string(env, class), java_string(env, name), java_string(env, desc));
    with_native(env, |n| {
        if let Some(&f) = n.rt.jni.natives.get(&(class.clone(), name.clone(), desc.clone())) {
            return Ok(f as i64);
        }
        let short = format!("Java_{}_{}", mangle(&class), mangle(&name));
        let params = desc.split(')').next().unwrap_or("").trim_start_matches('(');
        let long = format!("{short}__{}", mangle(params));
        for lib in &n.rt.libs {
            if let Some(&a) = lib.exports.get(&short).or_else(|| lib.exports.get(&long)) {
                return Ok(a as i64);
            }
        }
        Ok(0)
    })
}

/// Shared body of callJ/callL. `shorty` is the return type letter followed by one letter per
/// parameter (ZBCSIJFDL); `raw` holds primitive values as bits, `refs` the reference arguments.
fn call(env: JEnv, f: i64, shorty: JObj, thiz: JObj, raw: JObj, refs: JObj) -> u64 {
    let shorty = java_string(env, shorty);
    let n_raw = if raw.is_null() { 0 } else { jcall!(env, GET_ARRAY_LENGTH, fn(JObj) -> i32, raw) };
    let mut raw_vals = vec![0i64; n_raw as usize];
    if n_raw > 0 {
        jcall!(env, GET_LONG_ARRAY_REGION, fn(JObj, i32, i32, *mut i64) -> (), raw, 0, n_raw, raw_vals.as_mut_ptr());
    }
    with_native(env, |n| {
        let s = shorty.as_bytes();
        let (ret, params) = (s[0], &s[1..]);
        let mut gr = vec![n.rt.jni.env_addr, n.rt.jni.new_local(thiz)];
        let mut vr = Vec::new();
        let mut stack = Vec::new();
        for (i, &t) in params.iter().enumerate() {
            let v = raw_vals.get(i).copied().unwrap_or(0) as u64;
            match t {
                b'F' | b'D' => {
                    if vr.len() < 8 { vr.push(v) } else { stack.push(v) }
                }
                _ => {
                    let v = if t == b'L' {
                        let o = jcall!(env, GET_OBJECT_ARRAY_ELEMENT, fn(JObj, i32) -> JObj, refs, i as i32);
                        n.rt.jni.new_local(o)
                    } else {
                        v
                    };
                    if gr.len() < 8 { gr.push(v) } else { stack.push(v) }
                }
            }
        }
        let (x0, d0) = n.rt.call_full(n.cpu.as_mut(), f as u64, &gr, &vr, &stack)?;
        Ok(match ret {
            b'Z' => (x0 & 0xff != 0) as u64,
            b'B' => x0 as i8 as i64 as u64,
            b'C' => x0 & 0xffff,
            b'S' => x0 as i16 as i64 as u64,
            b'I' => x0 as i32 as i64 as u64,
            b'F' => d0 & 0xffff_ffff,
            b'D' => d0,
            b'V' => 0,
            b'L' => {
                // A guest handle: return the real reference (a new local ref for globals).
                let o = n.rt.jni.real(x0)?;
                if o.is_null() || x0 & 3 == 1 {
                    o as u64
                } else {
                    jcall!(env, 25, fn(JObj) -> JObj, o) as u64
                }
            }
            _ => x0,
        })
    })
}

/// static native long callJ(long fn, String shorty, Object thiz, long[] raw, Object[] refs)
#[no_mangle]
pub extern "system" fn Java_apk2win_runtime_NativeBridge_callJ(env: JEnv, _cls: JObj, f: i64, shorty: JObj, thiz: JObj, raw: JObj, refs: JObj) -> i64 {
    call(env, f, shorty, thiz, raw, refs) as i64
}

/// static native Object callL(long fn, String shorty, Object thiz, long[] raw, Object[] refs)
#[no_mangle]
pub extern "system" fn Java_apk2win_runtime_NativeBridge_callL(env: JEnv, _cls: JObj, f: i64, shorty: JObj, thiz: JObj, raw: JObj, refs: JObj) -> JObj {
    call(env, f, shorty, thiz, raw, refs) as *mut c_void
}

/// static native boolean waitMainLooper(int ms): waits, without the guest lock, until the Java
/// main thread's ALooper has a ready descriptor or was woken. False after `ms` without that.
#[no_mangle]
pub extern "system" fn Java_apk2win_runtime_NativeBridge_waitMainLooper(_env: JEnv, _cls: JObj, ms: i32) -> u8 {
    let deadline = std::time::Instant::now() + std::time::Duration::from_millis(ms.max(0) as u64);
    let p = NATIVE.load(Ordering::Acquire);
    if p.is_null() {
        std::thread::sleep(std::time::Duration::from_millis(ms.max(0) as u64));
        return 0;
    }
    let io = unsafe { (*p).rt.io.clone() };
    io.wait(Some(deadline), |st, now| st.main_ready(now)) as u8
}

/// static native int pollMainLooper(): runs the ready callbacks of the main thread's ALooper.
#[no_mangle]
pub extern "system" fn Java_apk2win_runtime_NativeBridge_pollMainLooper(env: JEnv, _cls: JObj) -> i32 {
    with_native(env, |n| crate::looper::poll_main(&mut n.rt, n.cpu.as_mut()))
}

/// static native void surfaceSize(long id, int w, int h): a SurfaceView's laid-out size.
#[no_mangle]
pub extern "system" fn Java_apk2win_runtime_NativeBridge_surfaceSize(_env: JEnv, _cls: JObj, id: i64, w: i32, h: i32) {
    crate::window::set_size(id, w, h);
}

/// static native long frameSeq(): changes whenever a window gets a new frame.
#[no_mangle]
pub extern "system" fn Java_apk2win_runtime_NativeBridge_frameSeq(_env: JEnv, _cls: JObj) -> i64 {
    crate::window::SEQ.load(std::sync::atomic::Ordering::Acquire) as i64
}

/// static native long frameSize(long id): (width << 32) | height of the window's latest frame, or 0.
#[no_mangle]
pub extern "system" fn Java_apk2win_runtime_NativeBridge_frameSize(_env: JEnv, _cls: JObj, id: i64) -> i64 {
    let frames = crate::window::FRAMES.lock().unwrap();
    frames.as_ref().and_then(|m| m.get(&id)).map_or(0, |f| ((f.w as i64) << 32) | f.h as i64)
}

/// static native boolean copyFrame(long id, int[] out): the latest frame's ARGB pixels.
#[no_mangle]
pub extern "system" fn Java_apk2win_runtime_NativeBridge_copyFrame(env: JEnv, _cls: JObj, id: i64, out: JObj) -> u8 {
    let frames = crate::window::FRAMES.lock().unwrap();
    let Some(f) = frames.as_ref().and_then(|m| m.get(&id)) else { return 0 };
    let len = jcall!(env, crate::jni::GET_ARRAY_LENGTH, fn(JObj) -> i32, out);
    if (len as usize) < f.pixels.len() {
        return 0;
    }
    jcall!(env, crate::jni::SET_PRIM_ARRAY_REGION + 4, fn(JObj, i32, i32, *const i32) -> (),
        out, 0, f.pixels.len() as i32, f.pixels.as_ptr());
    1
}

/// static native void mount(String guestPath, String hostPath): shows a host folder or file at a
/// fixed guest path (Robolectric's Android fonts at /system/fonts).
#[no_mangle]
pub extern "system" fn Java_apk2win_runtime_NativeBridge_mount(env: JEnv, _cls: JObj, guest: JObj, host: JObj) {
    let (guest, host) = (java_string(env, guest), java_string(env, host));
    let mut m = crate::runtime::MOUNTS.lock().unwrap();
    m.retain(|(g, _)| *g != guest);
    m.push((guest, std::path::PathBuf::from(host)));
}

