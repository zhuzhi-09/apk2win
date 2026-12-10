//! Emulated JNIEnv and JavaVM for guest code. Every function-table entry is a host stub that
//! translates guest handles to real JVM references and calls the real JNIEnv of the thread that
//! entered native code.

use crate::args::ArgSrc;
use crate::cpu::{err, Cpu, Result};
use crate::runtime::Runtime;
use std::collections::HashMap;
use std::ffi::c_void;

pub type JEnv = *mut c_void; // real JNIEnv*
pub type JObj = *mut c_void;

/// Calls entry `idx` of the real JNIEnv function table with the given signature.
macro_rules! jcall {
    ($env:expr, $idx:expr, fn($($t:ty),*) -> $r:ty $(, $a:expr)* ) => {{
        let env: JEnv = $env;
        #[allow(unused_unsafe)]
        unsafe {
            let table = *(env as *const *const *const c_void);
            let fp: unsafe extern "system" fn(JEnv $(, $t)*) -> $r = std::mem::transmute(*table.add($idx));
            fp(env $(, $a)*)
        }
    }};
}
pub(crate) use jcall;

// JNINativeInterface indices.
pub const GET_VERSION: usize = 4;
pub const FIND_CLASS: usize = 6;
pub const GET_SUPERCLASS: usize = 10;
pub const IS_ASSIGNABLE_FROM: usize = 11;
pub const THROW: usize = 13;
pub const THROW_NEW: usize = 14;
pub const EXCEPTION_OCCURRED: usize = 15;
pub const EXCEPTION_DESCRIBE: usize = 16;
pub const EXCEPTION_CLEAR: usize = 17;
pub const FATAL_ERROR: usize = 18;
pub const PUSH_LOCAL_FRAME: usize = 19;
pub const POP_LOCAL_FRAME: usize = 20;
pub const NEW_GLOBAL_REF: usize = 21;
pub const DELETE_GLOBAL_REF: usize = 22;
pub const DELETE_LOCAL_REF: usize = 23;
pub const IS_SAME_OBJECT: usize = 24;
pub const NEW_LOCAL_REF: usize = 25;
pub const ENSURE_LOCAL_CAPACITY: usize = 26;
pub const ALLOC_OBJECT: usize = 27;
pub const NEW_OBJECT: usize = 28; // 28..30: ..., V, A
pub const GET_OBJECT_CLASS: usize = 31;
pub const IS_INSTANCE_OF: usize = 32;
pub const GET_METHOD_ID: usize = 33;
pub const CALL_METHOD: usize = 34; // 34..63: 10 return types x (..., V, A)
pub const CALL_NONVIRTUAL_METHOD: usize = 64; // 64..93
pub const GET_FIELD_ID: usize = 94;
pub const GET_FIELD: usize = 95; // 95..103: Object, Z, B, C, S, I, J, F, D
pub const SET_FIELD: usize = 104; // 104..112
pub const GET_STATIC_METHOD_ID: usize = 113;
pub const CALL_STATIC_METHOD: usize = 114; // 114..143
pub const GET_STATIC_FIELD_ID: usize = 144;
pub const GET_STATIC_FIELD: usize = 145; // 145..153
pub const SET_STATIC_FIELD: usize = 154; // 154..162
pub const NEW_STRING: usize = 163;
pub const GET_STRING_LENGTH: usize = 164;
pub const GET_STRING_CHARS: usize = 165;
pub const RELEASE_STRING_CHARS: usize = 166;
pub const NEW_STRING_UTF: usize = 167;
pub const GET_STRING_UTF_LENGTH: usize = 168;
pub const GET_STRING_UTF_CHARS: usize = 169;
pub const RELEASE_STRING_UTF_CHARS: usize = 170;
pub const GET_ARRAY_LENGTH: usize = 171;
pub const NEW_OBJECT_ARRAY: usize = 172;
pub const GET_OBJECT_ARRAY_ELEMENT: usize = 173;
pub const SET_OBJECT_ARRAY_ELEMENT: usize = 174;
pub const NEW_PRIM_ARRAY: usize = 175; // 175..182: Z B C S I J F D
pub const GET_PRIM_ARRAY_ELEMENTS: usize = 183; // 183..190
pub const RELEASE_PRIM_ARRAY_ELEMENTS: usize = 191; // 191..198
pub const GET_PRIM_ARRAY_REGION: usize = 199; // 199..206
pub const SET_PRIM_ARRAY_REGION: usize = 207; // 207..214
pub const REGISTER_NATIVES: usize = 215;
pub const UNREGISTER_NATIVES: usize = 216;
pub const MONITOR_ENTER: usize = 217;
pub const MONITOR_EXIT: usize = 218;
pub const GET_JAVA_VM: usize = 219;
pub const GET_STRING_REGION: usize = 220;
pub const GET_STRING_UTF_REGION: usize = 221;
pub const GET_PRIMITIVE_ARRAY_CRITICAL: usize = 222;
pub const RELEASE_PRIMITIVE_ARRAY_CRITICAL: usize = 223;
pub const GET_STRING_CRITICAL: usize = 224;
pub const RELEASE_STRING_CRITICAL: usize = 225;
pub const NEW_WEAK_GLOBAL_REF: usize = 226;
pub const DELETE_WEAK_GLOBAL_REF: usize = 227;
pub const EXCEPTION_CHECK: usize = 228;
pub const NEW_DIRECT_BYTE_BUFFER: usize = 229;
pub const GET_DIRECT_BUFFER_ADDRESS: usize = 230;
pub const GET_DIRECT_BUFFER_CAPACITY: usize = 231;
pub const GET_OBJECT_REF_TYPE: usize = 232;
const TABLE_SIZE: usize = 233;

/// Return/field type order used by the Call*Method and Get/Set*Field families.
const TYPES: [u8; 10] = *b"LZBCSIJFDV";
/// Primitive array order used by New/Get/Release/Region families.
const PRIMS: [u8; 8] = *b"ZBCSIJFD";

fn prim_size(t: u8) -> u64 {
    match t {
        b'Z' | b'B' => 1,
        b'C' | b'S' => 2,
        b'I' | b'F' => 4,
        _ => 8,
    }
}

pub struct MethodInfo {
    pub real: *mut c_void,
    pub params: Vec<u8>,
    pub ret: u8,
    /// ClassLoader.loadClass(String): ART also takes "a/b/C", the JVM only "a.b.C".
    pub load_class: bool,
}

pub struct FieldInfo {
    pub real: *mut c_void,
}

#[derive(Default)]
pub struct JniState {
    /// The real JNIEnv of the thread currently running guest code.
    pub env: JEnv,
    pub env_addr: u64,
    pub vm_addr: u64,
    table_base: usize,
    vm_base: usize,
    pub locals: Vec<JObj>,
    globals: Vec<JObj>,
    free_globals: Vec<usize>,
    methods: Vec<MethodInfo>,
    method_ids: HashMap<usize, u64>,
    fields: Vec<FieldInfo>,
    field_ids: HashMap<usize, u64>,
    /// RegisterNatives: (class "a/b/C", name, signature) -> guest function.
    pub natives: HashMap<(String, String, String), u64>,
    class_get_name: Option<*mut c_void>,
    pub next_tls_key: u32,
    pub tls_values: HashMap<u32, u64>,
    /// Guest copies of Java direct buffers: (guest, host, length). Copied back and freed when
    /// the native call that asked for them returns.
    pub direct_copies: Vec<(u64, u64, u64)>,
}

const KIND_LOCAL: u64 = 1;
const KIND_GLOBAL: u64 = 2;
const KIND_WEAK: u64 = 3;

impl JniState {
    pub fn new_local(&mut self, o: JObj) -> u64 {
        if o.is_null() {
            return 0;
        }
        self.locals.push(o);
        ((self.locals.len() as u64) << 2) | KIND_LOCAL
    }

    pub fn real(&self, h: u64) -> Result<JObj> {
        if h == 0 {
            return Ok(std::ptr::null_mut());
        }
        let i = (h >> 2) as usize;
        let table = match h & 3 {
            KIND_LOCAL => &self.locals,
            KIND_GLOBAL | KIND_WEAK => &self.globals,
            _ => return err(format!("invalid JNI reference {h:#x}")),
        };
        match table.get(i.wrapping_sub(1)) {
            Some(o) if !o.is_null() => Ok(*o),
            _ => err(format!("stale or invalid JNI reference {h:#x}")),
        }
    }

    fn add_global(&mut self, o: JObj, kind: u64) -> u64 {
        if o.is_null() {
            return 0;
        }
        let i = match self.free_globals.pop() {
            Some(i) => {
                self.globals[i] = o;
                i
            }
            None => {
                self.globals.push(o);
                self.globals.len() - 1
            }
        };
        (((i + 1) as u64) << 2) | kind
    }

    pub fn method(&mut self, real: *mut c_void, sig: &str) -> u64 {
        if real.is_null() {
            return 0;
        }
        if let Some(&id) = self.method_ids.get(&(real as usize)) {
            return id;
        }
        let (params, ret) = parse_sig(sig);
        self.methods.push(MethodInfo { real, params, ret, load_class: false });
        let id = self.methods.len() as u64;
        self.method_ids.insert(real as usize, id);
        id
    }

    fn method_info(&self, id: u64) -> Result<&MethodInfo> {
        self.methods.get((id as usize).wrapping_sub(1)).map_or_else(|| err(format!("invalid jmethodID {id:#x}")), Ok)
    }

    fn field(&mut self, real: *mut c_void) -> u64 {
        if real.is_null() {
            return 0;
        }
        if let Some(&id) = self.field_ids.get(&(real as usize)) {
            return id;
        }
        self.fields.push(FieldInfo { real });
        let id = self.fields.len() as u64;
        self.field_ids.insert(real as usize, id);
        id
    }

    fn field_real(&self, id: u64) -> Result<*mut c_void> {
        self.fields.get((id as usize).wrapping_sub(1)).map(|f| f.real).map_or_else(|| err(format!("invalid jfieldID {id:#x}")), Ok)
    }

    /// "com/example/Foo" for a jclass.
    pub fn class_name(&mut self, class: JObj) -> Result<String> {
        let env = self.env;
        let get_name = match self.class_get_name {
            Some(m) => m,
            None => {
                let c = jcall!(env, FIND_CLASS, fn(*const u8) -> JObj, b"java/lang/Class\0".as_ptr());
                let m = jcall!(env, GET_METHOD_ID, fn(JObj, *const u8, *const u8) -> *mut c_void,
                    c, b"getName\0".as_ptr(), b"()Ljava/lang/String;\0".as_ptr());
                jcall!(env, DELETE_LOCAL_REF, fn(JObj) -> (), c);
                self.class_get_name = Some(m);
                m
            }
        };
        let s = jcall!(env, CALL_METHOD + 2, fn(JObj, *mut c_void, *const u64) -> JObj, class, get_name, std::ptr::null());
        let name = java_string(env, s);
        jcall!(env, DELETE_LOCAL_REF, fn(JObj) -> (), s);
        Ok(name.replace('.', "/"))
    }
}

/// Copies a java.lang.String into a Rust string (via modified UTF-8).
pub fn java_string(env: JEnv, s: JObj) -> String {
    if s.is_null() {
        return String::new();
    }
    let p = jcall!(env, GET_STRING_UTF_CHARS, fn(JObj, *mut u8) -> *const u8, s, std::ptr::null_mut());
    let bytes = unsafe { std::ffi::CStr::from_ptr(p as *const std::ffi::c_char) }.to_bytes().to_vec();
    jcall!(env, RELEASE_STRING_UTF_CHARS, fn(JObj, *const u8) -> (), s, p);
    String::from_utf8_lossy(&bytes).into_owned()
}

/// "(ILjava/lang/String;[B)V" -> (b"ILL", b'V'): one letter per parameter, L for references.
pub fn parse_sig(sig: &str) -> (Vec<u8>, u8) {
    let b = sig.as_bytes();
    let mut i = if b.first() == Some(&b'(') { 1 } else { 0 };
    let mut params = Vec::new();
    let mut ret = b'V';
    let mut in_ret = false;
    while i < b.len() {
        let c = b[i];
        if c == b')' {
            in_ret = true;
            i += 1;
            continue;
        }
        let mut t = c;
        while i < b.len() && b[i] == b'[' {
            t = b'L';
            i += 1;
        }
        if i < b.len() && b[i] == b'L' {
            t = b'L';
            while i < b.len() && b[i] != b';' {
                i += 1;
            }
        }
        i += 1;
        if in_ret {
            ret = t;
            break;
        }
        params.push(t);
    }
    (params, ret)
}

fn cstr_nul(cpu: &dyn Cpu, addr: u64) -> Result<Vec<u8>> {
    let mut v = cpu.read_cstr(addr)?;
    v.push(0);
    Ok(v)
}

pub fn setup(rt: &mut Runtime, cpu: &mut dyn Cpu) -> Result<()> {
    // Function tables: one stub per entry, all served by the same dispatcher.
    let table = rt.alloc_data(TABLE_SIZE as u64 * 8, 16);
    rt.jni.table_base = rt.hle.len();
    for i in 0..TABLE_SIZE {
        let stub = rt.add_stub(cpu, &format!("JNIEnv#{i}"), env_dispatch)?;
        cpu.write_u64(table + i as u64 * 8, if i < 4 { 0 } else { stub })?;
    }
    let env = rt.alloc_data(8, 16);
    cpu.write_u64(env, table)?;
    rt.jni.env_addr = env;

    let vm_table = rt.alloc_data(8 * 8, 16);
    rt.jni.vm_base = rt.hle.len();
    for i in 0..8 {
        let stub = rt.add_stub(cpu, &format!("JavaVM#{i}"), vm_dispatch)?;
        cpu.write_u64(vm_table + i as u64 * 8, if i < 3 { 0 } else { stub })?;
    }
    let vm = rt.alloc_data(8, 16);
    cpu.write_u64(vm, vm_table)?;
    rt.jni.vm_addr = vm;
    Ok(())
}

/// The real JavaVM, recorded by the first native call from Java (none in tests).
static JVM: std::sync::atomic::AtomicPtr<c_void> = std::sync::atomic::AtomicPtr::new(std::ptr::null_mut());

pub fn remember_vm(env: JEnv) {
    if env.is_null() || !JVM.load(std::sync::atomic::Ordering::Acquire).is_null() {
        return;
    }
    let mut vm: *mut c_void = std::ptr::null_mut();
    if jcall!(env, GET_JAVA_VM, fn(*mut *mut c_void) -> i32, &mut vm) == 0 {
        JVM.store(vm, std::sync::atomic::Ordering::Release);
    }
}

/// Calls entry `idx` of the real JavaVM's invoke interface.
fn vm_call(idx: usize, env_out: *mut JEnv) -> i32 {
    let vm = JVM.load(std::sync::atomic::Ordering::Acquire);
    if vm.is_null() {
        return -1;
    }
    unsafe {
        let table = *(vm as *const *const *const c_void);
        if idx == 5 {
            let fp: unsafe extern "system" fn(*mut c_void) -> i32 = std::mem::transmute(*table.add(idx));
            fp(vm)
        } else {
            let fp: unsafe extern "system" fn(*mut c_void, *mut JEnv, *mut c_void) -> i32 = std::mem::transmute(*table.add(idx));
            fp(vm, env_out, std::ptr::null_mut())
        }
    }
}

/// Gives a guest thread's host thread a real JNIEnv (null without a JVM). Call it without the
/// runtime lock: attaching can wait for the JVM.
pub fn attach_current_thread() -> JEnv {
    let mut env: JEnv = std::ptr::null_mut();
    vm_call(7, &mut env); // AttachCurrentThreadAsDaemon
    env
}

pub fn detach_current_thread(env: JEnv) {
    if !env.is_null() {
        vm_call(5, std::ptr::null_mut());
    }
}

fn vm_dispatch(rt: &mut Runtime, cpu: &mut dyn Cpu) -> Result<u64> {
    let i = rt.current - rt.jni.vm_base;
    match i {
        3 => Ok(0),                       // DestroyJavaVM
        4 | 7 | 6 => {                    // AttachCurrentThread(AsDaemon), GetEnv
            cpu.write_u64(cpu.x(1), rt.jni.env_addr)?;
            Ok(0)
        }
        5 => Ok(0),                       // DetachCurrentThread
        _ => err(format!("JavaVM function #{i} not supported")),
    }
}

/// Reads the arguments of a Call*/NewObject variant: `v` = 0 (...), 1 (va_list), 2 (jvalue*).
fn call_args(rt: &Runtime, cpu: &dyn Cpu, first_reg: usize, v: usize, params: &[u8]) -> Result<Vec<u64>> {
    let mut src = match v {
        0 => ArgSrc::varargs(cpu, first_reg, 0),
        1 => ArgSrc::va_list(cpu, cpu.x(first_reg))?,
        _ => ArgSrc::Array { ptr: cpu.x(first_reg) },
    };
    let mut out = Vec::with_capacity(params.len());
    for &t in params {
        let raw = src.next_jvalue(cpu, t)?;
        out.push(if t == b'L' { rt.jni.real(raw)? as u64 } else { raw });
    }
    Ok(out)
}

/// Turns a real-JNI return value (as raw bits) into the guest's x0 / d0.
fn guest_return(rt: &mut Runtime, cpu: &mut dyn Cpu, t: u8, raw: u64) -> u64 {
    match t {
        b'L' => rt.jni.new_local(raw as JObj),
        b'F' | b'D' => {
            cpu.set_d(0, raw);
            0
        }
        _ => raw,
    }
}

/// Calls the real Call<T>MethodA-style function at `idx` (whose type is `t`) and returns raw bits.
fn real_call(env: JEnv, idx: usize, t: u8, a: JObj, b: *mut c_void, c: *mut c_void, args: *const u64, nonvirtual: bool) -> u64 {
    // Each return type needs its own function-pointer type; nonvirtual calls take an extra jclass.
    macro_rules! go {
        ($r:ty, $conv:expr) => {{
            let r: $r = if nonvirtual {
                jcall!(env, idx, fn(JObj, *mut c_void, *mut c_void, *const u64) -> $r, a, b, c, args)
            } else {
                jcall!(env, idx, fn(JObj, *mut c_void, *const u64) -> $r, a, b, args)
            };
            let f: fn($r) -> u64 = $conv;
            f(r)
        }};
    }
    match t {
        b'L' => go!(JObj, |r| r as u64),
        b'Z' => go!(u8, |r| r as u64),
        b'B' => go!(i8, |r| r as i64 as u64),
        b'C' => go!(u16, |r| r as u64),
        b'S' => go!(i16, |r| r as i64 as u64),
        b'I' => go!(i32, |r| r as i64 as u64),
        b'J' => go!(i64, |r| r as u64),
        b'F' => go!(f32, |r| r.to_bits() as u64),
        b'D' => go!(f64, |r| r.to_bits()),
        _ => go!((), |_| 0),
    }
}

fn get_field_raw(env: JEnv, idx: usize, t: u8, obj: JObj, fid: *mut c_void) -> u64 {
    macro_rules! go {
        ($r:ty, $conv:expr) => {{
            let r: $r = jcall!(env, idx, fn(JObj, *mut c_void) -> $r, obj, fid);
            let f: fn($r) -> u64 = $conv;
            f(r)
        }};
    }
    match t {
        b'L' => go!(JObj, |r| r as u64),
        b'Z' => go!(u8, |r| r as u64),
        b'B' => go!(i8, |r| r as i64 as u64),
        b'C' => go!(u16, |r| r as u64),
        b'S' => go!(i16, |r| r as i64 as u64),
        b'I' => go!(i32, |r| r as i64 as u64),
        b'J' => go!(i64, |r| r as u64),
        b'F' => go!(f32, |r| r.to_bits() as u64),
        _ => go!(f64, |r| r.to_bits()),
    }
}

fn set_field_raw(env: JEnv, idx: usize, t: u8, obj: JObj, fid: *mut c_void, v: u64) {
    match t {
        b'L' => jcall!(env, idx, fn(JObj, *mut c_void, JObj) -> (), obj, fid, v as JObj),
        b'Z' | b'B' => jcall!(env, idx, fn(JObj, *mut c_void, u8) -> (), obj, fid, v as u8),
        b'C' | b'S' => jcall!(env, idx, fn(JObj, *mut c_void, u16) -> (), obj, fid, v as u16),
        b'I' => jcall!(env, idx, fn(JObj, *mut c_void, i32) -> (), obj, fid, v as i32),
        b'J' => jcall!(env, idx, fn(JObj, *mut c_void, i64) -> (), obj, fid, v as i64),
        b'F' => jcall!(env, idx, fn(JObj, *mut c_void, f32) -> (), obj, fid, f32::from_bits(v as u32)),
        _ => jcall!(env, idx, fn(JObj, *mut c_void, f64) -> (), obj, fid, f64::from_bits(v)),
    }
}

/// Element type letter of a primitive array object ("[I" -> 'I').
fn array_type(rt: &mut Runtime, arr: JObj) -> Result<u8> {
    let env = rt.jni.env;
    let cls = jcall!(env, GET_OBJECT_CLASS, fn(JObj) -> JObj, arr);
    let name = rt.jni.class_name(cls)?;
    jcall!(env, DELETE_LOCAL_REF, fn(JObj) -> (), cls);
    match name.as_bytes() {
        [b'[', t] if PRIMS.contains(t) => Ok(*t),
        _ => err(format!("not a primitive array: {name}")),
    }
}

fn copy_array_out(rt: &mut Runtime, cpu: &mut dyn Cpu, arr: JObj, t: u8, is_copy: u64) -> Result<u64> {
    let env = rt.jni.env;
    let k = PRIMS.iter().position(|&p| p == t).unwrap();
    let len = jcall!(env, GET_ARRAY_LENGTH, fn(JObj) -> i32, arr) as u64;
    let bytes = len * prim_size(t);
    let mut buf = vec![0u8; bytes as usize];
    jcall!(env, GET_PRIM_ARRAY_REGION + k, fn(JObj, i32, i32, *mut u8) -> (), arr, 0, len as i32, buf.as_mut_ptr());
    let p = rt.heap.alloc(cpu, bytes.max(1), 16)?;
    cpu.write(p, &buf)?;
    if is_copy != 0 {
        cpu.write(is_copy, &[1])?;
    }
    Ok(p)
}

fn copy_array_back(rt: &mut Runtime, cpu: &mut dyn Cpu, arr: JObj, t: u8, elems: u64, mode: u64) -> Result<u64> {
    let env = rt.jni.env;
    let k = PRIMS.iter().position(|&p| p == t).unwrap();
    if mode != 2 {
        let len = jcall!(env, GET_ARRAY_LENGTH, fn(JObj) -> i32, arr) as u64;
        let buf = cpu.read_vec(elems, (len * prim_size(t)) as usize)?;
        jcall!(env, SET_PRIM_ARRAY_REGION + k, fn(JObj, i32, i32, *const u8) -> (), arr, 0, len as i32, buf.as_ptr());
    }
    if mode != 1 {
        rt.heap.free(elems)?;
    }
    Ok(0)
}

fn env_dispatch(rt: &mut Runtime, cpu: &mut dyn Cpu) -> Result<u64> {
    let i = rt.current - rt.jni.table_base;
    let env = rt.jni.env;
    if env.is_null() {
        return err("JNI call outside a Java thread");
    }
    let regs: [u64; 8] = std::array::from_fn(|n| cpu.x(n));
    let x = move |n: usize| regs[n];
    match i {
        GET_VERSION => Ok(0x0001_0006),
        FIND_CLASS => {
            let name = cstr_nul(cpu, x(1))?;
            let c = jcall!(env, FIND_CLASS, fn(*const u8) -> JObj, name.as_ptr());
            if jni_trace() && !c.is_null() {
                eprintln!("[jni] FindClass {}", String::from_utf8_lossy(&name[..name.len() - 1]));
            }
            if c.is_null() && rt.verbose {
                eprintln!("[native] FindClass({}) failed", String::from_utf8_lossy(&name[..name.len() - 1]));
                jcall!(env, EXCEPTION_DESCRIBE, fn() -> ());
            }
            Ok(rt.jni.new_local(c))
        }
        GET_SUPERCLASS => {
            let c = jcall!(env, GET_SUPERCLASS, fn(JObj) -> JObj, rt.jni.real(x(1))?);
            Ok(rt.jni.new_local(c))
        }
        IS_ASSIGNABLE_FROM => {
            Ok(jcall!(env, IS_ASSIGNABLE_FROM, fn(JObj, JObj) -> u8, rt.jni.real(x(1))?, rt.jni.real(x(2))?) as u64)
        }
        THROW => Ok(jcall!(env, THROW, fn(JObj) -> i32, rt.jni.real(x(1))?) as i64 as u64),
        THROW_NEW => {
            let msg = if x(2) == 0 { None } else { Some(cstr_nul(cpu, x(2))?) };
            let p = msg.as_ref().map_or(std::ptr::null(), |m| m.as_ptr());
            Ok(jcall!(env, THROW_NEW, fn(JObj, *const u8) -> i32, rt.jni.real(x(1))?, p) as i64 as u64)
        }
        EXCEPTION_OCCURRED => {
            let e = jcall!(env, EXCEPTION_OCCURRED, fn() -> JObj);
            Ok(rt.jni.new_local(e))
        }
        EXCEPTION_DESCRIBE => {
            jcall!(env, EXCEPTION_DESCRIBE, fn() -> ());
            Ok(0)
        }
        EXCEPTION_CLEAR => {
            jcall!(env, EXCEPTION_CLEAR, fn() -> ());
            Ok(0)
        }
        EXCEPTION_CHECK => Ok(jcall!(env, EXCEPTION_CHECK, fn() -> u8) as u64),
        FATAL_ERROR => err(format!("FatalError: {}", cpu.read_string(x(1))?)),
        PUSH_LOCAL_FRAME | ENSURE_LOCAL_CAPACITY => Ok(0),
        POP_LOCAL_FRAME => Ok(x(1)),
        NEW_GLOBAL_REF => {
            let o = rt.jni.real(x(1))?;
            let g = jcall!(env, NEW_GLOBAL_REF, fn(JObj) -> JObj, o);
            Ok(rt.jni.add_global(g, KIND_GLOBAL))
        }
        NEW_WEAK_GLOBAL_REF => {
            let o = rt.jni.real(x(1))?;
            let g = jcall!(env, NEW_WEAK_GLOBAL_REF, fn(JObj) -> JObj, o);
            Ok(rt.jni.add_global(g, KIND_WEAK))
        }
        DELETE_GLOBAL_REF | DELETE_WEAK_GLOBAL_REF => {
            let h = x(1);
            if h != 0 && h & 3 != KIND_LOCAL {
                let o = rt.jni.real(h)?;
                let idx = if h & 3 == KIND_WEAK { DELETE_WEAK_GLOBAL_REF } else { DELETE_GLOBAL_REF };
                jcall!(env, idx, fn(JObj) -> (), o);
                let slot = (h >> 2) as usize - 1;
                rt.jni.globals[slot] = std::ptr::null_mut();
                rt.jni.free_globals.push(slot);
            }
            Ok(0)
        }
        DELETE_LOCAL_REF => Ok(0), // locals are released when the native method returns
        NEW_LOCAL_REF => {
            let o = rt.jni.real(x(1))?;
            let l = jcall!(env, NEW_LOCAL_REF, fn(JObj) -> JObj, o);
            Ok(rt.jni.new_local(l))
        }
        IS_SAME_OBJECT => Ok(jcall!(env, IS_SAME_OBJECT, fn(JObj, JObj) -> u8, rt.jni.real(x(1))?, rt.jni.real(x(2))?) as u64),
        GET_OBJECT_REF_TYPE => Ok(match x(1) & 3 {
            KIND_LOCAL => 1,
            KIND_GLOBAL => 2,
            KIND_WEAK => 3,
            _ => 0,
        }),
        ALLOC_OBJECT => {
            if jni_trace() {
                let c = rt.jni.real(x(1))?;
                eprintln!("[jni] AllocObject {}", rt.jni.class_name(c).unwrap_or_default());
            }
            let o = jcall!(env, ALLOC_OBJECT, fn(JObj) -> JObj, rt.jni.real(x(1))?);
            Ok(rt.jni.new_local(o))
        }
        n if (NEW_OBJECT..NEW_OBJECT + 3).contains(&n) => {
            let class = rt.jni.real(x(1))?;
            if jni_trace() {
                eprintln!("[jni] NewObject {}", rt.jni.class_name(class).unwrap_or_default());
            }
            let m = rt.jni.method_info(x(2))?;
            let (real, params) = (m.real, m.params.clone());
            let args = call_args(rt, cpu, 3, n - NEW_OBJECT, &params)?;
            let o = rt.unlocked(cpu, || jcall!(env, NEW_OBJECT + 2, fn(JObj, *mut c_void, *const u64) -> JObj, class, real, args.as_ptr()));
            Ok(rt.jni.new_local(o))
        }
        GET_OBJECT_CLASS => {
            let c = jcall!(env, GET_OBJECT_CLASS, fn(JObj) -> JObj, rt.jni.real(x(1))?);
            Ok(rt.jni.new_local(c))
        }
        IS_INSTANCE_OF => Ok(jcall!(env, IS_INSTANCE_OF, fn(JObj, JObj) -> u8, rt.jni.real(x(1))?, rt.jni.real(x(2))?) as u64),
        GET_METHOD_ID | GET_STATIC_METHOD_ID => {
            let (name, sig) = (cstr_nul(cpu, x(2))?, cstr_nul(cpu, x(3))?);
            let class = rt.jni.real(x(1))?;
            if class.is_null() {
                // HotSpot crashes on a null class; ART aborts with a JNI error.
                return err(format!("GetMethodID({}) on a null class", String::from_utf8_lossy(&name[..name.len() - 1])));
            }
            let real = jcall!(env, i, fn(JObj, *const u8, *const u8) -> *mut c_void, class, name.as_ptr(), sig.as_ptr());
            let sig = String::from_utf8_lossy(&sig[..sig.len() - 1]).into_owned();
            let id = rt.jni.method(real, &sig);
            if jni_trace() {
                let cn = rt.jni.class_name(class).unwrap_or_default();
                eprintln!("[jni] {} {cn}.{}{sig}{}", if i == GET_METHOD_ID { "GetMethodID" } else { "GetStaticMethodID" },
                    String::from_utf8_lossy(&name[..name.len() - 1]), if real.is_null() { " (not found)" } else { "" });
            }
            if &name[..] == b"loadClass " && sig == "(Ljava/lang/String;)Ljava/lang/Class;" && id != 0 {
                rt.jni.methods[id as usize - 1].load_class = true;
            }
            Ok(id)
        }
        GET_FIELD_ID | GET_STATIC_FIELD_ID => {
            let (name, sig) = (cstr_nul(cpu, x(2))?, cstr_nul(cpu, x(3))?);
            let class = rt.jni.real(x(1))?;
            let real = jcall!(env, i, fn(JObj, *const u8, *const u8) -> *mut c_void, class, name.as_ptr(), sig.as_ptr());
            if jni_trace() {
                let cn = rt.jni.class_name(class).unwrap_or_default();
                eprintln!("[jni] {} {cn}.{} {}{}", if i == GET_FIELD_ID { "GetFieldID" } else { "GetStaticFieldID" },
                    String::from_utf8_lossy(&name[..name.len() - 1]), String::from_utf8_lossy(&sig[..sig.len() - 1]),
                    if real.is_null() { " (not found)" } else { "" });
            }
            Ok(rt.jni.field(real))
        }
        n if (CALL_METHOD..CALL_METHOD + 30).contains(&n)
            || (CALL_NONVIRTUAL_METHOD..CALL_NONVIRTUAL_METHOD + 30).contains(&n)
            || (CALL_STATIC_METHOD..CALL_STATIC_METHOD + 30).contains(&n) =>
        {
            let (base, nonvirtual) = if n >= CALL_STATIC_METHOD {
                (CALL_STATIC_METHOD, false)
            } else if n >= CALL_NONVIRTUAL_METHOD {
                (CALL_NONVIRTUAL_METHOD, true)
            } else {
                (CALL_METHOD, false)
            };
            let t = TYPES[(n - base) / 3];
            let v = (n - base) % 3;
            let a = rt.jni.real(x(1))?;
            let (class, mid_h, first) = if nonvirtual { (rt.jni.real(x(2))?, x(3), 4) } else { (std::ptr::null_mut(), x(2), 3) };
            let m = rt.jni.method_info(mid_h)?;
            let (real, params, load_class) = (m.real, m.params.clone(), m.load_class);
            let mut args = call_args(rt, cpu, first, v, &params)?;
            if load_class && args.first().is_some_and(|&a| a != 0) {
                let name = java_string(env, args[0] as JObj);
                if name.contains('/') {
                    let c: Vec<u8> = name.replace('/', ".").bytes().chain([0]).collect();
                    args[0] = jcall!(env, NEW_STRING_UTF, fn(*const u8) -> JObj, c.as_ptr()) as u64;
                }
            }
            // Always use the jvalue ("A") variant of the real function.
            let idx = base + (n - base) / 3 * 3 + 2;
            // Java code may run for long or wait for other threads: let guest threads run meanwhile.
            let raw = rt.unlocked(cpu, || if nonvirtual {
                real_call(env, idx, t, a, class, real, args.as_ptr(), true)
            } else {
                real_call(env, idx, t, a, real, std::ptr::null_mut(), args.as_ptr(), false)
            });
            Ok(guest_return(rt, cpu, t, raw))
        }
        n if (GET_FIELD..GET_FIELD + 9).contains(&n) || (GET_STATIC_FIELD..GET_STATIC_FIELD + 9).contains(&n) => {
            let base = if n >= GET_STATIC_FIELD { GET_STATIC_FIELD } else { GET_FIELD };
            let t = TYPES[n - base];
            let raw = get_field_raw(env, n, t, rt.jni.real(x(1))?, rt.jni.field_real(x(2))?);
            Ok(guest_return(rt, cpu, t, raw))
        }
        n if (SET_FIELD..SET_FIELD + 9).contains(&n) || (SET_STATIC_FIELD..SET_STATIC_FIELD + 9).contains(&n) => {
            let base = if n >= SET_STATIC_FIELD { SET_STATIC_FIELD } else { SET_FIELD };
            let t = TYPES[n - base];
            let v = match t {
                b'F' | b'D' => cpu.d(0),
                b'L' => rt.jni.real(x(3))? as u64,
                _ => x(3),
            };
            set_field_raw(env, n, t, rt.jni.real(x(1))?, rt.jni.field_real(x(2))?, v);
            Ok(0)
        }
        NEW_STRING => {
            let len = x(2) as usize;
            let raw = cpu.read_vec(x(1), len * 2)?;
            let s = jcall!(env, NEW_STRING, fn(*const u8, i32) -> JObj, raw.as_ptr(), len as i32);
            Ok(rt.jni.new_local(s))
        }
        GET_STRING_LENGTH => Ok(jcall!(env, GET_STRING_LENGTH, fn(JObj) -> i32, rt.jni.real(x(1))?) as u64),
        GET_STRING_UTF_LENGTH => Ok(jcall!(env, GET_STRING_UTF_LENGTH, fn(JObj) -> i32, rt.jni.real(x(1))?) as u64),
        GET_STRING_CHARS | GET_STRING_CRITICAL => {
            let s = rt.jni.real(x(1))?;
            let len = jcall!(env, GET_STRING_LENGTH, fn(JObj) -> i32, s);
            let mut buf = vec![0u8; len as usize * 2 + 2];
            jcall!(env, GET_STRING_REGION, fn(JObj, i32, i32, *mut u8) -> (), s, 0, len, buf.as_mut_ptr());
            let p = rt.heap.alloc(cpu, buf.len() as u64, 16)?;
            cpu.write(p, &buf)?;
            if x(2) != 0 {
                cpu.write(x(2), &[1])?;
            }
            Ok(p)
        }
        RELEASE_STRING_CHARS | RELEASE_STRING_CRITICAL | RELEASE_STRING_UTF_CHARS => {
            rt.heap.free(x(2))?;
            Ok(0)
        }
        NEW_STRING_UTF => {
            if x(1) == 0 {
                return Ok(0);
            }
            let s = cstr_nul(cpu, x(1))?;
            let o = jcall!(env, NEW_STRING_UTF, fn(*const u8) -> JObj, s.as_ptr());
            Ok(rt.jni.new_local(o))
        }
        GET_STRING_UTF_CHARS => {
            let s = rt.jni.real(x(1))?;
            let p = jcall!(env, GET_STRING_UTF_CHARS, fn(JObj, *mut u8) -> *const u8, s, std::ptr::null_mut());
            let bytes = unsafe { std::ffi::CStr::from_ptr(p as *const std::ffi::c_char) }.to_bytes_with_nul().to_vec();
            jcall!(env, RELEASE_STRING_UTF_CHARS, fn(JObj, *const u8) -> (), s, p);
            let g = rt.heap.alloc(cpu, bytes.len() as u64, 16)?;
            cpu.write(g, &bytes)?;
            if x(2) != 0 {
                cpu.write(x(2), &[1])?;
            }
            Ok(g)
        }
        GET_STRING_REGION => {
            let len = x(3) as i32;
            let mut buf = vec![0u8; len.max(0) as usize * 2];
            jcall!(env, GET_STRING_REGION, fn(JObj, i32, i32, *mut u8) -> (), rt.jni.real(x(1))?, x(2) as i32, len, buf.as_mut_ptr());
            cpu.write(x(4), &buf)?;
            Ok(0)
        }
        GET_STRING_UTF_REGION => {
            let len = x(3) as i32;
            let mut buf = vec![0u8; len.max(0) as usize * 3 + 1];
            jcall!(env, GET_STRING_UTF_REGION, fn(JObj, i32, i32, *mut u8) -> (), rt.jni.real(x(1))?, x(2) as i32, len, buf.as_mut_ptr());
            let n = buf.iter().position(|&b| b == 0).unwrap_or(buf.len() - 1);
            cpu.write(x(4), &buf[..=n])?;
            Ok(0)
        }
        GET_ARRAY_LENGTH => Ok(jcall!(env, GET_ARRAY_LENGTH, fn(JObj) -> i32, rt.jni.real(x(1))?) as u64),
        NEW_OBJECT_ARRAY => {
            let a = jcall!(env, NEW_OBJECT_ARRAY, fn(i32, JObj, JObj) -> JObj, x(1) as i32, rt.jni.real(x(2))?, rt.jni.real(x(3))?);
            Ok(rt.jni.new_local(a))
        }
        GET_OBJECT_ARRAY_ELEMENT => {
            let o = jcall!(env, GET_OBJECT_ARRAY_ELEMENT, fn(JObj, i32) -> JObj, rt.jni.real(x(1))?, x(2) as i32);
            Ok(rt.jni.new_local(o))
        }
        SET_OBJECT_ARRAY_ELEMENT => {
            jcall!(env, SET_OBJECT_ARRAY_ELEMENT, fn(JObj, i32, JObj) -> (), rt.jni.real(x(1))?, x(2) as i32, rt.jni.real(x(3))?);
            Ok(0)
        }
        n if (NEW_PRIM_ARRAY..NEW_PRIM_ARRAY + 8).contains(&n) => {
            let a = jcall!(env, n, fn(i32) -> JObj, x(1) as i32);
            Ok(rt.jni.new_local(a))
        }
        n if (GET_PRIM_ARRAY_ELEMENTS..GET_PRIM_ARRAY_ELEMENTS + 8).contains(&n) => {
            let arr = rt.jni.real(x(1))?;
            copy_array_out(rt, cpu, arr, PRIMS[n - GET_PRIM_ARRAY_ELEMENTS], x(2))
        }
        n if (RELEASE_PRIM_ARRAY_ELEMENTS..RELEASE_PRIM_ARRAY_ELEMENTS + 8).contains(&n) => {
            let arr = rt.jni.real(x(1))?;
            copy_array_back(rt, cpu, arr, PRIMS[n - RELEASE_PRIM_ARRAY_ELEMENTS], x(2), x(3))
        }
        GET_PRIMITIVE_ARRAY_CRITICAL => {
            let arr = rt.jni.real(x(1))?;
            let t = array_type(rt, arr)?;
            copy_array_out(rt, cpu, arr, t, x(2))
        }
        RELEASE_PRIMITIVE_ARRAY_CRITICAL => {
            let arr = rt.jni.real(x(1))?;
            let t = array_type(rt, arr)?;
            copy_array_back(rt, cpu, arr, t, x(2), x(3))
        }
        n if (GET_PRIM_ARRAY_REGION..GET_PRIM_ARRAY_REGION + 8).contains(&n) => {
            let t = PRIMS[n - GET_PRIM_ARRAY_REGION];
            let len = x(3) as i32;
            let mut buf = vec![0u8; len.max(0) as usize * prim_size(t) as usize];
            jcall!(env, n, fn(JObj, i32, i32, *mut u8) -> (), rt.jni.real(x(1))?, x(2) as i32, len, buf.as_mut_ptr());
            cpu.write(x(4), &buf)?;
            Ok(0)
        }
        n if (SET_PRIM_ARRAY_REGION..SET_PRIM_ARRAY_REGION + 8).contains(&n) => {
            let t = PRIMS[n - SET_PRIM_ARRAY_REGION];
            let len = x(3) as i32;
            let buf = cpu.read_vec(x(4), len.max(0) as usize * prim_size(t) as usize)?;
            jcall!(env, n, fn(JObj, i32, i32, *const u8) -> (), rt.jni.real(x(1))?, x(2) as i32, len, buf.as_ptr());
            Ok(0)
        }
        REGISTER_NATIVES => {
            let class = rt.jni.real(x(1))?;
            let cname = rt.jni.class_name(class)?;
            let (methods, count) = (x(2), x(3));
            for k in 0..count {
                let e = methods + k * 24;
                let name = cpu.read_string(cpu.read_u64(e)?)?;
                let sig = cpu.read_string(cpu.read_u64(e + 8)?)?;
                let f = cpu.read_u64(e + 16)?;
                if rt.verbose {
                    eprintln!("[native] RegisterNatives {cname}.{name}{sig} -> {}", rt.describe(f));
                }
                rt.jni.natives.insert((cname.clone(), name, sig), f);
            }
            Ok(0)
        }
        UNREGISTER_NATIVES => {
            let cname = rt.jni.class_name(rt.jni.real(x(1))?)?;
            rt.jni.natives.retain(|k, _| k.0 != cname);
            Ok(0)
        }
        MONITOR_ENTER => {
            let o = rt.jni.real(x(1))?;
            Ok(rt.unlocked(cpu, || jcall!(env, MONITOR_ENTER, fn(JObj) -> i32, o)) as i64 as u64)
        }
        MONITOR_EXIT => Ok(jcall!(env, MONITOR_EXIT, fn(JObj) -> i32, rt.jni.real(x(1))?) as i64 as u64),
        GET_JAVA_VM => {
            cpu.write_u64(x(1), rt.jni.vm_addr)?;
            Ok(0)
        }
        NEW_DIRECT_BYTE_BUFFER => {
            // Java reads guest memory in place (dynarmic maps it in one piece).
            let Some(base) = cpu.host_base() else { return err("NewDirectByteBuffer needs the dynarmic backend") };
            let b = jcall!(env, NEW_DIRECT_BYTE_BUFFER, fn(*mut c_void, i64) -> JObj, base.wrapping_add(x(1) as usize).cast(), x(2) as i64);
            Ok(rt.jni.new_local(b))
        }
        GET_DIRECT_BUFFER_ADDRESS => {
            let buf = rt.jni.real(x(1))?;
            let host = jcall!(env, GET_DIRECT_BUFFER_ADDRESS, fn(JObj) -> *mut u8, buf) as u64;
            if host == 0 {
                return Ok(0);
            }
            let base = cpu.host_base().map_or(0, |b| b as u64);
            if base != 0 && host >= base && host - base < crate::cpu::GUEST_SPACE {
                return Ok(host - base); // made by NewDirectByteBuffer
            }
            // Java memory is outside the guest's reach: the guest works on a copy.
            let len = jcall!(env, GET_DIRECT_BUFFER_CAPACITY, fn(JObj) -> i64, buf).max(0) as u64;
            let guest = rt.heap.alloc(cpu, len.max(1), 16)?;
            cpu.write(guest, unsafe { std::slice::from_raw_parts(host as *const u8, len as usize) })?;
            rt.jni.direct_copies.push((guest, host, len));
            Ok(guest)
        }
        GET_DIRECT_BUFFER_CAPACITY => Ok(jcall!(env, GET_DIRECT_BUFFER_CAPACITY, fn(JObj) -> i64, rt.jni.real(x(1))?) as u64),
        _ => err(format!("JNI function #{i} is not supported yet")),
    }
}

/// APK2WIN_JNI_TRACE=1: log the methods and fields native code looks up.
fn jni_trace() -> bool {
    static ON: std::sync::OnceLock<bool> = std::sync::OnceLock::new();
    *ON.get_or_init(|| std::env::var_os("APK2WIN_JNI_TRACE").is_some_and(|v| v == "1"))
}