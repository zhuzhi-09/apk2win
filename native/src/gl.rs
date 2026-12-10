//! EGL and OpenGL ES for guest code, on ANGLE (GLES over Direct3D 11, loaded from libEGL.dll /
//! libGLESv2.dll). Guest threads are host threads, so each host EGL context is current on the
//! same thread as the guest's. Most functions are forwarded by one generic handler: the
//! signature table (gl_sigs.rs) says which AAPCS64 registers hold the arguments, which are
//! floats and which are guest pointers. Guest memory is one host mapping (dynarmic), so a guest
//! pointer becomes a host pointer by adding the base; the GPU driver reads and writes guest
//! buffers in place.
//!
//! Window surfaces are host pbuffers of the window's size. eglSwapBuffers reads the image back
//! and posts it to the window (see window.rs); the Java side draws it over the SurfaceView.

use crate::cpu::{err, Cpu, Result};
use crate::gl_sigs::SIGS;
use crate::runtime::Runtime;
use crate::window::{self, Frame};
use std::cell::Cell;
use std::collections::HashMap;
use std::ffi::c_void;
use std::sync::OnceLock;

#[derive(Default)]
pub struct GlState {
    /// HLE index of a forwarded function -> (host function, signature, name).
    fns: HashMap<usize, (usize, &'static str, &'static str)>,
    /// Guest copies of glGetString/eglQueryString results.
    strings: HashMap<(u64, u32, u32), u64>,
    /// Buffers mapped with glMapBufferRange: (thread, target) -> mapping.
    maps: HashMap<(u32, u32), Mapping>,
    /// Guest EGLSurface handles.
    surfaces: HashMap<u64, Surface>,
    /// Guest ANativeWindow* handles.
    pub windows: HashMap<u64, window::Window>,
    display: u64,
}

struct Mapping {
    guest: u64,
    host: u64,
    len: u64,
    access: u32,
}

struct Surface {
    host: u64,
    dpy: u64,
    config: u64,
    /// The window it shows on (None: a pbuffer the guest asked for).
    window: Option<i64>,
    w: i32,
    h: i32,
}

thread_local! {
    /// The current context's GLES major version (2 or 3) on this thread.
    static ES_MAJOR: Cell<u32> = const { Cell::new(2) };
    /// Guest handles of the current draw and read surfaces on this thread.
    static CUR: Cell<(u64, u64)> = const { Cell::new((0, 0)) };
}

// --- ANGLE ------------------------------------------------------------------------------------

#[link(name = "kernel32")]
extern "system" {
    fn LoadLibraryExW(name: *const u16, file: *mut c_void, flags: u32) -> *mut c_void;
    fn GetProcAddress(module: *mut c_void, name: *const u8) -> *mut c_void;
    fn GetModuleHandleExW(flags: u32, name: *const u16, module: *mut *mut c_void) -> i32;
    fn GetModuleFileNameW(module: *mut c_void, name: *mut u16, size: u32) -> u32;
}

struct Angle {
    egl: usize,
    gles: usize,
    get_proc: usize,
}

static ANGLE: OnceLock<Option<Angle>> = OnceLock::new();

/// Directories that may hold libEGL.dll: $APK2WIN_ANGLE_DIR, else `.deps/angle` or `angle` in
/// a directory above this module (the repository when run from native/target).
fn angle_dirs() -> Vec<std::path::PathBuf> {
    let mut dirs = Vec::new();
    if let Ok(d) = std::env::var("APK2WIN_ANGLE_DIR") {
        dirs.push(d.into());
    }
    let mut module = std::ptr::null_mut();
    let mut buf = [0u16; 1024];
    unsafe {
        // GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | UNCHANGED_REFCOUNT
        if GetModuleHandleExW(6, angle_dirs as *const u16, &mut module) != 0 {
            let n = GetModuleFileNameW(module, buf.as_mut_ptr(), buf.len() as u32) as usize;
            let path = std::path::PathBuf::from(String::from_utf16_lossy(&buf[..n]));
            for dir in path.ancestors().skip(1) {
                dirs.push(dir.join(".deps").join("angle"));
                dirs.push(dir.join("angle"));
            }
        }
    }
    dirs
}

fn load_angle() -> Option<Angle> {
    let wide = |p: &std::path::Path| p.as_os_str().to_string_lossy().encode_utf16().chain([0]).collect::<Vec<u16>>();
    for dir in angle_dirs() {
        let (egl_path, gles_path) = (dir.join("libEGL.dll"), dir.join("libGLESv2.dll"));
        if !egl_path.is_file() || !gles_path.is_file() {
            continue;
        }
        // LOAD_WITH_ALTERED_SEARCH_PATH: libEGL finds libGLESv2 next to it.
        let gles = unsafe { LoadLibraryExW(wide(&gles_path).as_ptr(), std::ptr::null_mut(), 8) };
        let egl = unsafe { LoadLibraryExW(wide(&egl_path).as_ptr(), std::ptr::null_mut(), 8) };
        if egl.is_null() || gles.is_null() {
            eprintln!("[native] could not load ANGLE from {}", dir.display());
            continue;
        }
        let get_proc = unsafe { GetProcAddress(egl, b"eglGetProcAddress\0".as_ptr()) } as usize;
        if get_proc == 0 {
            continue;
        }
        eprintln!("[native] GLES: ANGLE from {}", dir.display());
        return Some(Angle { egl: egl as usize, gles: gles as usize, get_proc });
    }
    eprintln!("[native] GLES: ANGLE (libEGL.dll, libGLESv2.dll) not found; set APK2WIN_ANGLE_DIR or run native/fetch-angle.ps1");
    None
}

fn angle() -> Option<&'static Angle> {
    ANGLE.get_or_init(load_angle).as_ref()
}

impl Angle {
    fn sym(&self, name: &str) -> usize {
        let c: Vec<u8> = name.bytes().chain([0]).collect();
        unsafe {
            let mut p = GetProcAddress(self.gles as *mut c_void, c.as_ptr()) as usize;
            if p == 0 {
                p = GetProcAddress(self.egl as *mut c_void, c.as_ptr()) as usize;
            }
            if p == 0 {
                let f: unsafe extern "system" fn(*const u8) -> usize = std::mem::transmute(self.get_proc);
                p = f(c.as_ptr());
            }
            p
        }
    }
}

/// A host function by name, looked up once.
macro_rules! host {
    ($name:literal, fn($($t:ty),*) -> $r:ty) => {{
        static P: OnceLock<usize> = OnceLock::new();
        let p = *P.get_or_init(|| angle().map_or(0, |a| a.sym($name)));
        assert!(p != 0, concat!("ANGLE has no ", $name));
        #[allow(unused_unsafe)]
        let f: unsafe extern "system" fn($($t),*) -> $r = unsafe { std::mem::transmute(p) };
        f
    }};
}

// --- generic forwarding -----------------------------------------------------------------------

trait Slot {
    fn of(v: u64) -> Self;
}
impl Slot for u64 {
    fn of(v: u64) -> Self {
        v
    }
}
impl Slot for f32 {
    fn of(v: u64) -> Self {
        f32::from_bits(v as u32)
    }
}

/// Calls a Win64 function with 16 argument slots; the first four go in XMM registers where the
/// signature has floats (bits of `fmask`). Extra slots are harmless: the caller owns the stack.
unsafe fn call_t<A: Slot, B: Slot, C: Slot, D: Slot>(f: usize, a: &[u64; 16]) -> u64 {
    type F<A, B, C, D> = unsafe extern "system" fn(A, B, C, D, u64, u64, u64, u64, u64, u64, u64, u64, u64, u64, u64, u64) -> u64;
    let fp: F<A, B, C, D> = std::mem::transmute(f);
    fp(A::of(a[0]), B::of(a[1]), C::of(a[2]), D::of(a[3]), a[4], a[5], a[6], a[7], a[8], a[9], a[10], a[11], a[12], a[13], a[14], a[15])
}

unsafe fn call_host(f: usize, fmask: u8, a: &[u64; 16]) -> u64 {
    type U = u64;
    type R = f32;
    match fmask & 15 {
        0 => call_t::<U, U, U, U>(f, a),
        1 => call_t::<R, U, U, U>(f, a),
        2 => call_t::<U, R, U, U>(f, a),
        3 => call_t::<R, R, U, U>(f, a),
        4 => call_t::<U, U, R, U>(f, a),
        5 => call_t::<R, U, R, U>(f, a),
        6 => call_t::<U, R, R, U>(f, a),
        7 => call_t::<R, R, R, U>(f, a),
        8 => call_t::<U, U, U, R>(f, a),
        9 => call_t::<R, U, U, R>(f, a),
        10 => call_t::<U, R, U, R>(f, a),
        11 => call_t::<R, R, U, R>(f, a),
        12 => call_t::<U, U, R, R>(f, a),
        13 => call_t::<R, U, R, R>(f, a),
        14 => call_t::<U, R, R, R>(f, a),
        _ => call_t::<R, R, R, R>(f, a),
    }
}

fn sig_of(name: &str) -> Option<(&'static str, &'static str)> {
    SIGS.binary_search_by(|(n, _)| (*n).cmp(name)).ok().map(|i| SIGS[i])
}

/// Guest pointer to host pointer.
fn host_ptr(cpu: &dyn Cpu, p: u64) -> Result<u64> {
    if p == 0 {
        return Ok(0);
    }
    if p >= crate::cpu::GUEST_SPACE {
        return err(format!("GLES: pointer argument {p:#x} is outside guest memory"));
    }
    match cpu.host_base() {
        Some(b) => Ok(b as u64 + p),
        None => err("GLES needs the dynarmic backend"),
    }
}

/// Pointer parameters that are offsets into a bound buffer when one is bound:
/// (function, parameter index, binding to query, lowest GLES major version with that binding).
const OFFSETS: &[(&str, usize, u32, u32)] = &[
    ("glVertexAttribPointer", 5, 0x8894, 2),
    ("glVertexAttribIPointer", 4, 0x8894, 3),
    ("glDrawElements", 3, 0x8895, 2),
    ("glDrawElementsInstanced", 3, 0x8895, 2),
    ("glDrawElementsInstancedANGLE", 3, 0x8895, 2),
    ("glDrawElementsInstancedEXT", 3, 0x8895, 2),
    ("glDrawRangeElements", 5, 0x8895, 2),
    ("glDrawElementsBaseVertex", 3, 0x8895, 2),
    ("glDrawElementsBaseVertexEXT", 3, 0x8895, 2),
    ("glDrawElementsBaseVertexOES", 3, 0x8895, 2),
    ("glDrawRangeElementsBaseVertex", 5, 0x8895, 2),
    ("glDrawElementsInstancedBaseVertex", 3, 0x8895, 2),
    ("glTexImage2D", 8, 0x88EF, 3),
    ("glTexSubImage2D", 8, 0x88EF, 3),
    ("glTexImage3D", 9, 0x88EF, 3),
    ("glTexSubImage3D", 10, 0x88EF, 3),
    ("glCompressedTexImage2D", 7, 0x88EF, 3),
    ("glCompressedTexSubImage2D", 8, 0x88EF, 3),
    ("glCompressedTexImage3D", 8, 0x88EF, 3),
    ("glCompressedTexSubImage3D", 10, 0x88EF, 3),
    ("glReadPixels", 6, 0x88ED, 3),
    ("glReadnPixels", 7, 0x88ED, 3),
    ("glReadnPixelsEXT", 7, 0x88ED, 3),
    ("glReadnPixelsKHR", 7, 0x88ED, 3),
    ("glDrawArraysIndirect", 1, 0x8F43, 3),
    ("glDrawElementsIndirect", 2, 0x8F43, 3),
];

fn get_integer(pname: u32) -> i32 {
    let f = host!("glGetIntegerv", fn(u32, *mut i32) -> ());
    let mut v = 0;
    unsafe { f(pname, &mut v) };
    v
}

fn forward(rt: &mut Runtime, cpu: &mut dyn Cpu) -> Result<u64> {
    let Some(&(host, sig, name)) = rt.gl.fns.get(&rt.current) else { return Ok(0) };
    if host == 0 {
        rt.warn_once(name, || format!("GLES: {name} is not available"));
        return Ok(0);
    }
    if rt.verbose && std::env::var_os("APK2WIN_GL_TRACE").is_some() {
        let (tid, x0, x1, x2) = (rt.cur.tid, cpu.x(0), cpu.x(1), cpu.x(2));
        let key = format!("gl:{name}:{tid}");
        rt.warn_once(&key, || format!("GL t{tid} {name}({x0:#x}, {x1:#x}, {x2:#x}) [first]"));
    }
    let (ret, params) = sig.split_once(':').unwrap();
    if params.contains('c') {
        return Ok(0); // takes a guest callback: cannot be called from the host
    }
    let mut slots = [0u64; 16];
    let mut fmask = 0u8;
    let (mut ni, mut nf, mut stack) = (0usize, 0usize, cpu.sp());
    let mut keep: Vec<Vec<u64>> = Vec::new();
    let offset = OFFSETS.iter().find(|o| o.0 == name);
    for (k, kind) in params.bytes().enumerate() {
        let raw = if kind == b'f' {
            nf += 1;
            if nf <= 8 { cpu.d(nf - 1) & 0xffff_ffff } else { let v = cpu.read_u64(stack)?; stack += 8; v }
        } else {
            ni += 1;
            if ni <= 8 { cpu.x(ni - 1) } else { let v = cpu.read_u64(stack)?; stack += 8; v }
        };
        slots[k] = match kind {
            b'f' => {
                if k < 4 {
                    fmask |= 1 << k;
                }
                raw
            }
            b'p' => match offset {
                Some(&(_, at, binding, es)) if at == k && ES_MAJOR.get() >= es && get_integer(binding) != 0 => raw,
                _ => host_ptr(cpu, raw)?,
            },
            b's' => {
                let count = slots[k - 1] as u32 as usize;
                let mut v = Vec::with_capacity(count);
                for i in 0..count {
                    v.push(host_ptr(cpu, cpu.read_u64(raw + i as u64 * 8)?)?);
                }
                let p = if raw == 0 { 0 } else { v.as_ptr() as u64 };
                keep.push(v);
                p
            }
            _ => raw,
        };
    }
    let r = unsafe { call_host(host, fmask, &slots) };
    drop(keep);
    Ok(match ret {
        "v" => 0,
        "b" => r & 0xff,
        "i" => r & 0xffff_ffff,
        _ => r,
    })
}

/// Import resolution: a GLES/EGL function without its own handler gets a generic forwarder.
pub fn resolve(rt: &mut Runtime, cpu: &mut dyn Cpu, name: &str) -> Result<Option<u64>> {
    let Some((name, sig)) = sig_of(name) else { return Ok(None) };
    let host = angle().map_or(0, |a| a.sym(name));
    let addr = rt.export(cpu, name, forward)?;
    rt.gl.fns.insert(rt.hle.len() - 1, (host, sig, name));
    Ok(Some(addr))
}

// --- helpers for the hand-written functions ---------------------------------------------------

fn guest_string(rt: &mut Runtime, cpu: &mut dyn Cpu, key: (u64, u32, u32), s: &[u8]) -> Result<u64> {
    if let Some(&p) = rt.gl.strings.get(&key) {
        return Ok(p);
    }
    let p = rt.heap.alloc(cpu, s.len() as u64 + 1, 16)?;
    cpu.write(p, s)?;
    cpu.write(p + s.len() as u64, &[0])?;
    rt.gl.strings.insert(key, p);
    Ok(p)
}

unsafe fn c_bytes(p: usize) -> Vec<u8> {
    if p == 0 {
        return Vec::new();
    }
    std::ffi::CStr::from_ptr(p as *const std::ffi::c_char).to_bytes().to_vec()
}

/// Reads an EGLint attribute list (pairs ending with EGL_NONE).
fn read_attribs(cpu: &dyn Cpu, p: u64) -> Result<Vec<(i32, i32)>> {
    let mut out = Vec::new();
    if p == 0 {
        return Ok(out);
    }
    for i in 0..256u64 {
        let k = cpu.read_u32(p + i * 8)? as i32;
        if k == EGL_NONE {
            break;
        }
        out.push((k, cpu.read_u32(p + i * 8 + 4)? as i32));
    }
    Ok(out)
}

fn flat(pairs: &[(i32, i32)]) -> Vec<i32> {
    pairs.iter().flat_map(|&(k, v)| [k, v]).chain([EGL_NONE]).collect()
}

const EGL_NONE: i32 = 0x3038;
const EGL_TRUE: u64 = 1;
const EGL_WIDTH: i32 = 0x3057;
const EGL_HEIGHT: i32 = 0x3056;
const EGL_SURFACE_TYPE: i32 = 0x3033;
const EGL_NATIVE_VISUAL_ID: i32 = 0x302E;
const EGL_RED_SIZE: i32 = 0x3024;
const EGL_EXTENSIONS: u32 = 0x3055;
const EGL_CONTEXT_CLIENT_VERSION: i32 = 0x3098;
const EGL_CONTEXT_MINOR_VERSION: i32 = 0x30FB;
const EGL_DRAW: u32 = 0x3059;

/// The guest handle's host surface (handles the guest got from a generic forwarder pass as is).
fn unwrap_surface(rt: &Runtime, h: u64) -> u64 {
    rt.gl.surfaces.get(&h).map_or(h, |s| s.host)
}

fn wrap_surface(rt: &mut Runtime, cpu: &mut dyn Cpu, s: Surface) -> Result<u64> {
    let h = rt.heap.alloc(cpu, 16, 16)?;
    rt.gl.surfaces.insert(h, s);
    Ok(h)
}

fn create_pbuffer(dpy: u64, config: u64, w: i32, h: i32) -> u64 {
    let f = host!("eglCreatePbufferSurface", fn(u64, u64, *const i32) -> u64);
    let attrs = flat(&[(EGL_WIDTH, w.max(1)), (EGL_HEIGHT, h.max(1))]);
    unsafe { f(dpy, config, attrs.as_ptr()) }
}

/// Recreates a window surface's pbuffer when the window was resized.
fn follow_window_size(rt: &mut Runtime, h: u64) {
    let Some(s) = rt.gl.surfaces.get(&h) else { return };
    let Some(id) = s.window else { return };
    let (w, ht) = window::size_of(id);
    if w <= 0 || ht <= 0 || (w, ht) == (s.w, s.h) {
        return;
    }
    let (dpy, config, old) = (s.dpy, s.config, s.host);
    let new = create_pbuffer(dpy, config, w, ht);
    if new == 0 {
        return;
    }
    let (draw, read) = CUR.get();
    if draw == h || read == h {
        let ctx = unsafe { host!("eglGetCurrentContext", fn() -> u64)() };
        let mk = host!("eglMakeCurrent", fn(u64, u64, u64, u64) -> u32);
        let d = if draw == h { new } else { unwrap_surface(rt, draw) };
        let r = if read == h { new } else { unwrap_surface(rt, read) };
        unsafe { mk(dpy, d, r, ctx) };
    }
    unsafe { host!("eglDestroySurface", fn(u64, u64) -> u32)(dpy, old) };
    let s = rt.gl.surfaces.get_mut(&h).unwrap();
    s.host = new;
    s.w = w;
    s.h = ht;
}

/// Reads the current draw surface back and posts it to its window.
fn present(rt: &mut Runtime, h: u64) {
    let Some(s) = rt.gl.surfaces.get(&h) else { return };
    let (Some(id), w, ht) = (s.window, s.w, s.h) else { return };
    let es3 = ES_MAJOR.get() >= 3;
    let bind_fb = host!("glBindFramebuffer", fn(u32, u32) -> ());
    let store = host!("glPixelStorei", fn(u32, i32) -> ());
    let bind_buf = host!("glBindBuffer", fn(u32, u32) -> ());
    let read = host!("glReadPixels", fn(i32, i32, i32, i32, u32, u32, *mut u8) -> ());
    let read_target = if es3 { 0x8CA8 } else { 0x8D40 }; // GL_READ_FRAMEBUFFER / GL_FRAMEBUFFER
    let fb = get_integer(if es3 { 0x8CAA } else { 0x8CA6 }) as u32;
    let align = get_integer(0x0D05);
    let pack = if es3 { [get_integer(0x88ED), get_integer(0x0D02), get_integer(0x0D03), get_integer(0x0D04)] } else { [0; 4] };
    let mut raw = vec![0u8; (w * ht * 4) as usize];
    unsafe {
        bind_fb(read_target, 0);
        store(0x0D05, 4);
        if es3 {
            bind_buf(0x88EB, 0); // GL_PIXEL_PACK_BUFFER
            store(0x0D02, 0);
            store(0x0D03, 0);
            store(0x0D04, 0);
        }
        read(0, 0, w, ht, 0x1908, 0x1401, raw.as_mut_ptr());
        bind_fb(read_target, fb);
        store(0x0D05, align);
        if es3 {
            bind_buf(0x88EB, pack[0] as u32);
            store(0x0D02, pack[1]);
            store(0x0D03, pack[2]);
            store(0x0D04, pack[3]);
        }
    }
    let pixels = window::rgba_to_argb(&raw, w as usize, ht as usize, true);
    window::post(id, Frame { w, h: ht, pixels });
}

fn swap(rt: &mut Runtime, dpy: u64, h: u64) -> u64 {
    if rt.gl.surfaces.get(&h).is_some_and(|s| s.window.is_some()) {
        present(rt, h);
        follow_window_size(rt, h);
        return EGL_TRUE;
    }
    unsafe { host!("eglSwapBuffers", fn(u64, u64) -> u32)(dpy, unwrap_surface(rt, h)) as u64 }
}

fn display(rt: &mut Runtime, cpu: &dyn Cpu) -> u64 {
    if rt.gl.display != 0 {
        return rt.gl.display;
    }
    if std::env::var("APK2WIN_GL").is_ok_and(|v| v == "off") {
        return 0;
    }
    if cpu.host_base().is_none() {
        rt.warn_once("gl-backend", || "GLES needs the dynarmic backend; EGL reports no display".into());
        return 0;
    }
    if angle().is_none() {
        return 0;
    }
    let get = host!("eglGetPlatformDisplayEXT", fn(u32, u64, *const i32) -> u64);
    // EGL_PLATFORM_ANGLE_TYPE_ANGLE = D3D11; APK2WIN_GL=warp picks the WARP software rasterizer.
    let mut attrs = vec![0x3203, 0x3208];
    if std::env::var("APK2WIN_GL").is_ok_and(|v| v == "warp") {
        attrs.extend([0x3209, 0x320B]);
    }
    attrs.push(EGL_NONE);
    rt.gl.display = unsafe { get(0x3202, 0, attrs.as_ptr()) };
    if rt.verbose {
        eprintln!("[native] eglGetDisplay: ANGLE display {:#x}", rt.gl.display);
    }
    rt.gl.display
}

/// Extensions the guest must not see: they would need more than a pbuffer behind the window.
const HIDDEN_EGL_EXTENSIONS: &[&str] = &[
    "EGL_KHR_partial_update", "EGL_EXT_buffer_age", "EGL_KHR_swap_buffers_with_damage",
    "EGL_EXT_swap_buffers_with_damage", "EGL_ANDROID_native_fence_sync", "EGL_ANDROID_get_native_client_buffer",
    "EGL_ANDROID_image_native_buffer", "EGL_ANDROID_get_frame_timestamps",
];

pub fn register(rt: &mut Runtime, cpu: &mut dyn Cpu) -> Result<()> {
    rt.export(cpu, "eglGetDisplay", |rt, cpu| Ok(display(rt, cpu)))?;
    for n in ["eglGetPlatformDisplay", "eglGetPlatformDisplayEXT"] {
        rt.export(cpu, n, |rt, cpu| Ok(display(rt, cpu)))?;
    }
    rt.export(cpu, "eglQueryString", |rt, cpu| {
        let (dpy, name) = (cpu.x(0), cpu.x(1) as u32);
        if angle().is_none() {
            return Ok(0);
        }
        let s = unsafe { c_bytes(host!("eglQueryString", fn(u64, u32) -> usize)(dpy, name)) };
        let s = if name == EGL_EXTENSIONS {
            let kept: Vec<&str> = std::str::from_utf8(&s).unwrap_or("").split_whitespace()
                .filter(|e| !HIDDEN_EGL_EXTENSIONS.contains(e)).collect();
            kept.join(" ").into_bytes()
        } else {
            s
        };
        if s.is_empty() {
            return Ok(0);
        }
        guest_string(rt, cpu, (dpy, name, 0x10000), &s)
    })?;
    rt.export(cpu, "eglChooseConfig", |_, cpu| {
        // (dpy, attribs, configs, size, num): drop Android-only attributes ANGLE would refuse,
        // and ask for configs that can also back a pbuffer (window surfaces are pbuffers).
        let mut attrs = read_attribs(cpu, cpu.x(1))?;
        attrs.retain(|&(k, _)| k != 0x3142 && k != 0x3147); // RECORDABLE / FRAMEBUFFER_TARGET_ANDROID
        for a in attrs.iter_mut() {
            if a.0 == EGL_SURFACE_TYPE && a.1 & 4 != 0 {
                a.1 = (a.1 & !4) | 1; // WINDOW_BIT -> PBUFFER_BIT
            }
        }
        if !attrs.iter().any(|a| a.0 == EGL_SURFACE_TYPE) {
            attrs.push((EGL_SURFACE_TYPE, 1));
        }
        let flat = flat(&attrs);
        let f = host!("eglChooseConfig", fn(u64, *const i32, u64, i32, u64) -> u32);
        let (configs, num) = (host_ptr(cpu, cpu.x(2))?, host_ptr(cpu, cpu.x(4))?);
        Ok(unsafe { f(cpu.x(0), flat.as_ptr(), configs, cpu.x(3) as i32, num) } as u64)
    })?;
    rt.export(cpu, "eglGetConfigAttrib", |_, cpu| {
        let (dpy, config, attr, out) = (cpu.x(0), cpu.x(1), cpu.x(2) as i32, cpu.x(3));
        let f = host!("eglGetConfigAttrib", fn(u64, u64, i32, *mut i32) -> u32);
        let mut v = 0;
        let ok = unsafe { f(dpy, config, attr, &mut v) };
        if attr == EGL_NATIVE_VISUAL_ID && ok != 0 {
            let mut red = 8;
            unsafe { f(dpy, config, EGL_RED_SIZE, &mut red) };
            v = if red == 5 { 4 } else { 1 }; // HAL_PIXEL_FORMAT_RGB_565 / RGBA_8888
        }
        if attr == EGL_SURFACE_TYPE && ok != 0 && v & 1 != 0 {
            v |= 4; // a pbuffer config can back a window
        }
        cpu.write_u32(out, v as u32)?;
        Ok(ok as u64)
    })?;
    fn window_surface(rt: &mut Runtime, cpu: &mut dyn Cpu) -> Result<u64> {
        let (dpy, config, win) = (cpu.x(0), cpu.x(1), cpu.x(2));
        let Some(id) = window::id_of(rt, win) else {
            rt.warn_once("egl-window", || format!("eglCreateWindowSurface: {win:#x} is not an ANativeWindow"));
            return Ok(0);
        };
        let (w, h) = window::size_of(id);
        let host = create_pbuffer(dpy, config, w, h);
        if host == 0 {
            return Ok(0);
        }
        if rt.verbose {
            eprintln!("[native] eglCreateWindowSurface: window {id} ({w}x{h}) -> pbuffer {host:#x}");
        }
        wrap_surface(rt, cpu, Surface { host, dpy, config, window: Some(id), w: w.max(1), h: h.max(1) })
    }
    rt.export(cpu, "eglCreateWindowSurface", |rt, cpu| window_surface(rt, cpu))?;
    for n in ["eglCreatePlatformWindowSurface", "eglCreatePlatformWindowSurfaceEXT"] {
        rt.export(cpu, n, |rt, cpu| window_surface(rt, cpu))?;
    }
    rt.export(cpu, "eglCreatePbufferSurface", |rt, cpu| {
        let (dpy, config) = (cpu.x(0), cpu.x(1));
        let attrs = flat(&read_attribs(cpu, cpu.x(2))?);
        let f = host!("eglCreatePbufferSurface", fn(u64, u64, *const i32) -> u64);
        let host = unsafe { f(dpy, config, attrs.as_ptr()) };
        if host == 0 {
            return Ok(0);
        }
        wrap_surface(rt, cpu, Surface { host, dpy, config, window: None, w: 0, h: 0 })
    })?;
    rt.export(cpu, "eglDestroySurface", |rt, cpu| {
        let (dpy, h) = (cpu.x(0), cpu.x(1));
        let host = unwrap_surface(rt, h);
        rt.gl.surfaces.remove(&h);
        Ok(unsafe { host!("eglDestroySurface", fn(u64, u64) -> u32)(dpy, host) } as u64)
    })?;
    rt.export(cpu, "eglMakeCurrent", |rt, cpu| {
        let (dpy, draw, read, ctx) = (cpu.x(0), cpu.x(1), cpu.x(2), cpu.x(3));
        CUR.set((draw, read));
        follow_window_size(rt, draw);
        let f = host!("eglMakeCurrent", fn(u64, u64, u64, u64) -> u32);
        let ok = unsafe { f(dpy, unwrap_surface(rt, draw), unwrap_surface(rt, read), ctx) };
        if ok == 0 {
            CUR.set((0, 0));
        }
        if ctx != 0 {
            let mut v = 2;
            unsafe { host!("eglQueryContext", fn(u64, u64, i32, *mut i32) -> u32)(dpy, ctx, EGL_CONTEXT_CLIENT_VERSION, &mut v) };
            ES_MAJOR.set(v as u32);
        }
        Ok(ok as u64)
    })?;
    rt.export(cpu, "eglGetCurrentSurface", |_, cpu| {
        let (d, r) = CUR.get();
        Ok(if cpu.x(0) as u32 == EGL_DRAW { d } else { r })
    })?;
    rt.export(cpu, "eglCreateContext", |_, cpu| {
        // (dpy, config, share, attribs): only the version attributes, ANGLE refuses Android ones.
        let mut attrs = read_attribs(cpu, cpu.x(3))?;
        attrs.retain(|&(k, _)| k == EGL_CONTEXT_CLIENT_VERSION || k == EGL_CONTEXT_MINOR_VERSION);
        let flat = flat(&attrs);
        let f = host!("eglCreateContext", fn(u64, u64, u64, *const i32) -> u64);
        Ok(unsafe { f(cpu.x(0), cpu.x(1), cpu.x(2), flat.as_ptr()) })
    })?;
    rt.export(cpu, "eglQuerySurface", |rt, cpu| {
        let f = host!("eglQuerySurface", fn(u64, u64, i32, u64) -> u32);
        let out = host_ptr(cpu, cpu.x(3))?;
        Ok(unsafe { f(cpu.x(0), unwrap_surface(rt, cpu.x(1)), cpu.x(2) as i32, out) } as u64)
    })?;
    rt.export(cpu, "eglSurfaceAttrib", |rt, cpu| {
        let f = host!("eglSurfaceAttrib", fn(u64, u64, i32, i32) -> u32);
        unsafe { f(cpu.x(0), unwrap_surface(rt, cpu.x(1)), cpu.x(2) as i32, cpu.x(3) as i32) };
        Ok(EGL_TRUE)
    })?;
    for n in ["eglBindTexImage", "eglReleaseTexImage"] {
        rt.export(cpu, n, |rt, cpu| {
            let name = if rt.hle[rt.current].name == "eglBindTexImage" { "eglBindTexImage" } else { "eglReleaseTexImage" };
            let f: unsafe extern "system" fn(u64, u64, i32) -> u32 = unsafe { std::mem::transmute(angle().map_or(0, |a| a.sym(name))) };
            Ok(unsafe { f(cpu.x(0), unwrap_surface(rt, cpu.x(1)), cpu.x(2) as i32) } as u64)
        })?;
    }
    rt.export(cpu, "eglSwapBuffers", |rt, cpu| Ok(swap(rt, cpu.x(0), cpu.x(1))))?;
    for n in ["eglSwapBuffersWithDamageKHR", "eglSwapBuffersWithDamageEXT"] {
        rt.export(cpu, n, |rt, cpu| Ok(swap(rt, cpu.x(0), cpu.x(1))))?;
    }
    for n in ["eglSetDamageRegionKHR", "eglPresentationTimeANDROID", "eglSwapInterval"] {
        rt.export(cpu, n, |_, _| Ok(EGL_TRUE))?;
    }
    rt.export(cpu, "eglGetProcAddress", |rt, cpu| {
        let name = cpu.read_string(cpu.x(0))?;
        let a = rt.resolve(cpu, &name, true)?;
        if a == 0 {
            rt.warn_once(&format!("gpa:{name}"), || format!("eglGetProcAddress({name}): not available"));
        }
        Ok(a)
    })?;

    // --- GLES functions that need more than forwarding ----------------------------------------
    rt.export(cpu, "glGetString", |rt, cpu| {
        let name = cpu.x(0) as u32;
        get_string(rt, cpu, name, None)
    })?;
    rt.export(cpu, "glGetStringi", |rt, cpu| {
        let (name, i) = (cpu.x(0) as u32, cpu.x(1) as u32);
        get_string(rt, cpu, name, Some(i))
    })?;
    for n in ["glDebugMessageCallback", "glDebugMessageCallbackKHR"] {
        rt.export(cpu, n, |_, _| Ok(0))?;
    }
    for n in ["glMapBufferRange", "glMapBufferRangeEXT"] {
        rt.export(cpu, n, |rt, cpu| {
            let (target, offset, len, access) = (cpu.x(0) as u32, cpu.x(1), cpu.x(2), cpu.x(3) as u32);
            let f = host!("glMapBufferRange", fn(u32, u64, u64, u32) -> u64);
            let host = unsafe { f(target, offset, len, access) };
            map_buffer(rt, cpu, target, host, len, access)
        })?;
    }
    for n in ["glMapBufferOES", "glMapBuffer"] {
        rt.export(cpu, n, |rt, cpu| {
            let target = cpu.x(0) as u32;
            let mut size = 0;
            unsafe { host!("glGetBufferParameteriv", fn(u32, u32, *mut i32) -> ())(target, 0x8764, &mut size) };
            let host = unsafe { host!("glMapBufferOES", fn(u32, u32) -> u64)(target, 0x88B9) };
            map_buffer(rt, cpu, target, host, size as u64, 2)
        })?;
    }
    for n in ["glUnmapBuffer", "glUnmapBufferOES"] {
        rt.export(cpu, n, |rt, cpu| {
            let target = cpu.x(0) as u32;
            if let Some(m) = rt.gl.maps.remove(&(rt.cur.tid, target)) {
                // Written data goes back unless the guest flushed explicitly.
                if m.access & 2 != 0 && m.access & 0x10 == 0 {
                    let data = cpu.read_vec(m.guest, m.len as usize)?;
                    unsafe { std::ptr::copy_nonoverlapping(data.as_ptr(), m.host as *mut u8, data.len()) };
                }
                rt.heap.free(m.guest)?;
            }
            Ok(unsafe { host!("glUnmapBuffer", fn(u32) -> u8)(target) } as u64)
        })?;
    }
    for n in ["glFlushMappedBufferRange", "glFlushMappedBufferRangeEXT"] {
        rt.export(cpu, n, |rt, cpu| {
            let (target, offset, len) = (cpu.x(0) as u32, cpu.x(1), cpu.x(2));
            if let Some(m) = rt.gl.maps.get(&(rt.cur.tid, target)) {
                let n = len.min(m.len.saturating_sub(offset));
                let data = cpu.read_vec(m.guest + offset, n as usize)?;
                unsafe { std::ptr::copy_nonoverlapping(data.as_ptr(), (m.host + offset) as *mut u8, data.len()) };
            }
            unsafe { host!("glFlushMappedBufferRange", fn(u32, u64, u64) -> ())(target, offset, len) };
            Ok(0)
        })?;
    }
    Ok(())
}

fn get_string(rt: &mut Runtime, cpu: &mut dyn Cpu, name: u32, index: Option<u32>) -> Result<u64> {
    if angle().is_none() {
        return Ok(0);
    }
    let s = unsafe {
        match index {
            None => c_bytes(host!("glGetString", fn(u32) -> usize)(name)),
            Some(i) => c_bytes(host!("glGetStringi", fn(u32, u32) -> usize)(name, i)),
        }
    };
    if s.is_empty() {
        return Ok(0);
    }
    let key = (ES_MAJOR.get() as u64, name, index.unwrap_or(u32::MAX));
    guest_string(rt, cpu, key, &s)
}

/// The guest sees a mapped buffer through a copy in guest memory.
fn map_buffer(rt: &mut Runtime, cpu: &mut dyn Cpu, target: u32, host: u64, len: u64, access: u32) -> Result<u64> {
    if host == 0 || len == 0 {
        return Ok(0);
    }
    let guest = rt.heap.alloc(cpu, len, 64)?;
    // Unless the old contents are being discarded, the copy starts as the buffer's data.
    if access & (0x4 | 0x8) == 0 {
        let data = unsafe { std::slice::from_raw_parts(host as *const u8, len as usize) };
        cpu.write(guest, data)?;
    }
    rt.gl.maps.insert((rt.cur.tid, target), Mapping { guest, host, len, access });
    Ok(guest)
}
