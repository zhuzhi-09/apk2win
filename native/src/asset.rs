//! AAssetManager (libandroid): the app's `assets/`, read through the Java AssetManager it hands to
//! native code. NativeBridge.readAsset / listAssets do the Java side; an opened asset is copied
//! whole into guest memory, which is what AASSET_MODE_BUFFER users (Flutter) want anyway.

use crate::cpu::{Cpu, Result};
use crate::jni::{jcall, JEnv, JObj};
use crate::runtime::Runtime;
use std::collections::HashMap;
use std::ffi::c_void;
use std::sync::atomic::{AtomicPtr, Ordering};

static READ_ASSET: AtomicPtr<c_void> = AtomicPtr::new(std::ptr::null_mut());
static LIST_ASSETS: AtomicPtr<c_void> = AtomicPtr::new(std::ptr::null_mut());

/// Caches NativeBridge's asset helpers (on the Java thread that loads the first library).
pub fn remember_bridge(env: JEnv, cls: JObj) {
    let find = |name: &[u8], sig: &[u8]| {
        let m = jcall!(env, crate::jni::GET_STATIC_METHOD_ID, fn(JObj, *const u8, *const u8) -> *mut c_void,
            cls, name.as_ptr(), sig.as_ptr());
        if m.is_null() {
            jcall!(env, crate::jni::EXCEPTION_CLEAR, fn() -> ());
        }
        m
    };
    READ_ASSET.store(find(b"readAsset\0", b"(Landroid/content/res/AssetManager;Ljava/lang/String;)[B\0"), Ordering::Release);
    LIST_ASSETS.store(find(b"listAssets\0", b"(Landroid/content/res/AssetManager;Ljava/lang/String;)[B\0"), Ordering::Release);
}

struct Asset {
    data: u64,
    len: u64,
    pos: u64,
}

struct Dir {
    names: Vec<String>,
    next: usize,
    /// The guest copy of the name returned last.
    cur: u64,
}

#[derive(Default)]
pub struct AssetState {
    /// Guest AAssetManager* -> global reference to the Java AssetManager.
    managers: HashMap<u64, JObj>,
    assets: HashMap<u64, Asset>,
    dirs: HashMap<u64, Dir>,
}

// The JObj values are global references, usable from any thread.
unsafe impl Send for AssetState {}

/// Calls a `static byte[] f(AssetManager, String)` helper; None if it returned null.
fn call_bytes(rt: &Runtime, method: &AtomicPtr<c_void>, mgr: JObj, name: &str) -> Option<Vec<u8>> {
    let (cls, m) = (crate::window::bridge_class(), method.load(Ordering::Acquire));
    if cls.is_null() || m.is_null() {
        return None;
    }
    let env = rt.jni.env;
    let mut cname = name.as_bytes().to_vec();
    cname.push(0);
    let jname = jcall!(env, crate::jni::NEW_STRING_UTF, fn(*const u8) -> JObj, cname.as_ptr());
    let args = [mgr as u64, jname as u64];
    let arr = jcall!(env, crate::jni::CALL_STATIC_METHOD + 2, fn(JObj, *mut c_void, *const u64) -> JObj,
        cls, m, args.as_ptr());
    jcall!(env, crate::jni::DELETE_LOCAL_REF, fn(JObj) -> (), jname);
    if jcall!(env, crate::jni::EXCEPTION_CHECK, fn() -> u8) != 0 {
        jcall!(env, crate::jni::EXCEPTION_CLEAR, fn() -> ());
    }
    if arr.is_null() {
        return None;
    }
    let n = jcall!(env, crate::jni::GET_ARRAY_LENGTH, fn(JObj) -> i32, arr);
    let mut out = vec![0u8; n.max(0) as usize];
    jcall!(env, crate::jni::GET_PRIM_ARRAY_REGION + 1, fn(JObj, i32, i32, *mut u8) -> (), arr, 0, n, out.as_mut_ptr());
    jcall!(env, crate::jni::DELETE_LOCAL_REF, fn(JObj) -> (), arr);
    Some(out)
}

fn guest_str(cpu: &mut dyn Cpu, p: u64) -> Result<String> {
    Ok(String::from_utf8_lossy(&cpu.read_cstr(p)?).into_owned())
}

const SEEK_SET: i64 = 0;
const SEEK_CUR: i64 = 1;
const SEEK_END: i64 = 2;

pub fn register(rt: &mut Runtime, cpu: &mut dyn Cpu) -> Result<()> {
    // (JNIEnv*, jobject assetManager)
    rt.export(cpu, "AAssetManager_fromJava", |rt, cpu| {
        let obj = rt.jni.real(cpu.x(1))?;
        if obj.is_null() {
            return Ok(0);
        }
        let env = rt.jni.env;
        for (&h, &g) in &rt.assets.managers {
            if jcall!(env, crate::jni::IS_SAME_OBJECT, fn(JObj, JObj) -> u8, g, obj) != 0 {
                return Ok(h);
            }
        }
        let g = jcall!(env, crate::jni::NEW_GLOBAL_REF, fn(JObj) -> JObj, obj);
        let h = rt.heap.alloc(cpu, 16, 16)?;
        cpu.write(h, &[0u8; 16])?;
        rt.assets.managers.insert(h, g);
        Ok(h)
    })?;
    // (mgr, const char* filename, int mode)
    rt.export(cpu, "AAssetManager_open", |rt, cpu| {
        let p = cpu.x(1);
        let name = guest_str(cpu, p)?;
        let Some(&mgr) = rt.assets.managers.get(&cpu.x(0)) else { return Ok(0) };
        let Some(bytes) = call_bytes(rt, &READ_ASSET, mgr, &name) else {
            if rt.verbose {
                eprintln!("[native] AAssetManager_open {name}: not found");
            }
            return Ok(0);
        };
        let len = bytes.len() as u64;
        let data = rt.heap.alloc(cpu, len.max(1), 16)?;
        cpu.write(data, &bytes)?;
        if rt.verbose {
            eprintln!("[native] AAssetManager_open {name}: {len} bytes at {data:#x}");
        }
        rt.assets.assets.insert(data, Asset { data, len, pos: 0 });
        Ok(data)
    })?;
    rt.export(cpu, "AAsset_close", |rt, cpu| {
        if let Some(a) = rt.assets.assets.remove(&cpu.x(0)) {
            rt.heap.free(a.data)?;
        }
        Ok(0)
    })?;
    rt.export(cpu, "AAsset_getBuffer", |rt, cpu| Ok(rt.assets.assets.get(&cpu.x(0)).map_or(0, |a| a.data)))?;
    for n in ["AAsset_getLength", "AAsset_getLength64"] {
        rt.export(cpu, n, |rt, cpu| Ok(rt.assets.assets.get(&cpu.x(0)).map_or(-1i64 as u64, |a| a.len)))?;
    }
    for n in ["AAsset_getRemainingLength", "AAsset_getRemainingLength64"] {
        rt.export(cpu, n, |rt, cpu| Ok(rt.assets.assets.get(&cpu.x(0)).map_or(-1i64 as u64, |a| a.len - a.pos)))?;
    }
    rt.export(cpu, "AAsset_isAllocated", |_, _| Ok(0))?;
    // (asset, void* buf, size_t count): bytes read, 0 at the end, negative on error
    rt.export(cpu, "AAsset_read", |rt, cpu| {
        let (h, buf, count) = (cpu.x(0), cpu.x(1), cpu.x(2));
        let Some(a) = rt.assets.assets.get_mut(&h) else { return Ok(-1i64 as u64) };
        let n = count.min(a.len - a.pos);
        let (src, pos) = (a.data + a.pos, a.pos);
        a.pos = pos + n;
        if n > 0 {
            let bytes = cpu.read_vec(src, n as usize)?;
            cpu.write(buf, &bytes)?;
        }
        Ok(n)
    })?;
    for n in ["AAsset_seek", "AAsset_seek64"] {
        rt.export(cpu, n, |rt, cpu| {
            let (off, whence) = (cpu.x(1) as i64, cpu.x(2) as i64);
            let Some(a) = rt.assets.assets.get_mut(&cpu.x(0)) else { return Ok(-1i64 as u64) };
            let base = match whence {
                SEEK_SET => 0,
                SEEK_CUR => a.pos as i64,
                SEEK_END => a.len as i64,
                _ => return Ok(-1i64 as u64),
            };
            let p = base + off;
            if p < 0 || p > a.len as i64 {
                return Ok(-1i64 as u64);
            }
            a.pos = p as u64;
            Ok(p as u64)
        })?;
    }
    // Not backed by a file: callers fall back to reading the buffer.
    for n in ["AAsset_openFileDescriptor", "AAsset_openFileDescriptor64"] {
        rt.export(cpu, n, |_, _| Ok(-1i64 as u64))?;
    }
    // (mgr, const char* dirName)
    rt.export(cpu, "AAssetManager_openDir", |rt, cpu| {
        let p = cpu.x(1);
        let name = guest_str(cpu, p)?;
        let Some(&mgr) = rt.assets.managers.get(&cpu.x(0)) else { return Ok(0) };
        let list = call_bytes(rt, &LIST_ASSETS, mgr, &name).unwrap_or_default();
        let names = String::from_utf8_lossy(&list).split('\n').filter(|s| !s.is_empty()).map(str::to_owned).collect();
        let h = rt.heap.alloc(cpu, 16, 16)?;
        cpu.write(h, &[0u8; 16])?;
        rt.assets.dirs.insert(h, Dir { names, next: 0, cur: 0 });
        Ok(h)
    })?;
    rt.export(cpu, "AAssetDir_getNextFileName", |rt, cpu| {
        let h = cpu.x(0);
        let Some(d) = rt.assets.dirs.get_mut(&h) else { return Ok(0) };
        let old = std::mem::take(&mut d.cur);
        let name = d.names.get(d.next).cloned();
        d.next += 1;
        if old != 0 {
            rt.heap.free(old)?;
        }
        let Some(name) = name else { return Ok(0) };
        let p = rt.heap.alloc(cpu, name.len() as u64 + 1, 8)?;
        let mut b = name.into_bytes();
        b.push(0);
        cpu.write(p, &b)?;
        rt.assets.dirs.get_mut(&h).unwrap().cur = p;
        Ok(p)
    })?;
    rt.export(cpu, "AAssetDir_rewind", |rt, cpu| {
        if let Some(d) = rt.assets.dirs.get_mut(&cpu.x(0)) {
            d.next = 0;
        }
        Ok(0)
    })?;
    rt.export(cpu, "AAssetDir_close", |rt, cpu| {
        if let Some(d) = rt.assets.dirs.remove(&cpu.x(0)) {
            if d.cur != 0 {
                rt.heap.free(d.cur)?;
            }
        }
        Ok(0)
    })?;
    Ok(())
}
