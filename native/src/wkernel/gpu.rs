//! ANGLE (Direct3D 11) EGL + OpenGL ES passthrough for `wkernel` guests.
//!
//! Guest vendor driver `/vendor/lib64/egl/libGLES_wkernel.so` exposes every symbol in
//! `crate::gl_sigs::SIGS` as a thin stub (`movz w16, #idx; svc #0x7747; ret`).
//! `process::GuestThread::run_loop` routes `svc #0x7747` here.

use crate::cpu::Cpu;
use crate::gl_sigs::SIGS;
use std::cell::Cell;
use std::collections::HashMap;
use std::ffi::{c_void, CStr};
use std::path::{Path, PathBuf};
use std::sync::{Arc, OnceLock};

use super::fb;
use super::process::{GuestThread, MMAP_MAX_ADDR, MMAP_MIN_ADDR};

pub const GPU_SVC_IMM: u32 = 0x7747;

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
const EGL_WINDOW_BIT: i32 = 4;
const EGL_PBUFFER_BIT: i32 = 1;

const WS_OVERLAPPEDWINDOW: u32 = 0x00CF_0000;
const WS_VISIBLE: u32 = 0x1000_0000;
const CW_USEDEFAULT: i32 = i32::MIN;
const WM_DESTROY: u32 = 0x0002;
const WM_PAINT: u32 = 0x000F;
const WM_CLOSE: u32 = 0x0010;
const WM_NCCREATE: u32 = 0x0081;
const WM_MOUSEMOVE: u32 = 0x0200;
const WM_LBUTTONDOWN: u32 = 0x0201;
const WM_LBUTTONUP: u32 = 0x0202;
const WM_KEYDOWN: u32 = 0x0100;
const WM_KEYUP: u32 = 0x0101;
const IDC_ARROW: usize = 32512;
const GWLP_USERDATA: i32 = -21;

#[repr(C)]
#[derive(Default, Clone, Copy)]
struct Rect {
    left: i32,
    top: i32,
    right: i32,
    bottom: i32,
}

#[repr(C)]
#[derive(Default)]
struct Point {
    x: i32,
    y: i32,
}

#[repr(C)]
#[derive(Default)]
struct Msg {
    hwnd: *mut c_void,
    message: u32,
    wparam: usize,
    lparam: isize,
    time: u32,
    pt: Point,
}

#[repr(C)]
struct WndClassW {
    style: u32,
    lpfn_wnd_proc: unsafe extern "system" fn(*mut c_void, u32, usize, isize) -> isize,
    cb_cls_extra: i32,
    cb_wnd_extra: i32,
    h_instance: *mut c_void,
    h_icon: *mut c_void,
    h_cursor: *mut c_void,
    hbr_background: *mut c_void,
    lpsz_menu_name: *const u16,
    lpsz_class_name: *const u16,
}

#[repr(C)]
struct CreateStructW {
    lp_create_params: *mut c_void,
    h_instance: *mut c_void,
    h_menu: *mut c_void,
    hwnd_parent: *mut c_void,
    cy: i32,
    cx: i32,
    y: i32,
    x: i32,
    style: i32,
    lpsz_name: *const u16,
    lpsz_class: *const u16,
    dw_ex_style: u32,
}

#[link(name = "kernel32")]
extern "system" {
    fn LoadLibraryExW(name: *const u16, file: *mut c_void, flags: u32) -> *mut c_void;
    fn GetProcAddress(module: *mut c_void, name: *const u8) -> *mut c_void;
    fn GetModuleHandleW(module_name: *const u16) -> *mut c_void;
    fn GetModuleHandleExW(flags: u32, name: *const u16, module: *mut *mut c_void) -> i32;
    fn GetModuleFileNameW(module: *mut c_void, name: *mut u16, size: u32) -> u32;
}

#[link(name = "user32")]
extern "system" {
    fn RegisterClassW(wc: *const WndClassW) -> u16;
    fn AdjustWindowRect(rect: *mut Rect, style: u32, menu: i32) -> i32;
    fn CreateWindowExW(
        ex_style: u32,
        class_name: *const u16,
        window_name: *const u16,
        style: u32,
        x: i32,
        y: i32,
        width: i32,
        height: i32,
        parent: *mut c_void,
        menu: *mut c_void,
        instance: *mut c_void,
        param: *mut c_void,
    ) -> *mut c_void;
    fn DefWindowProcW(hwnd: *mut c_void, msg: u32, wparam: usize, lparam: isize) -> isize;
    fn GetMessageW(msg: *mut Msg, hwnd: *mut c_void, min: u32, max: u32) -> i32;
    fn TranslateMessage(msg: *const Msg) -> i32;
    fn DispatchMessageW(msg: *const Msg) -> isize;
    fn PostQuitMessage(exit_code: i32);
    fn DestroyWindow(hwnd: *mut c_void) -> i32;
    fn ValidateRect(hwnd: *mut c_void, rect: *const Rect) -> i32;
    fn SetCapture(hwnd: *mut c_void) -> *mut c_void;
    fn ReleaseCapture() -> i32;
    fn LoadCursorW(instance: *mut c_void, name: *const u16) -> *mut c_void;
    fn SetWindowLongPtrW(hwnd: *mut c_void, index: i32, new_long: isize) -> isize;
    fn GetWindowLongPtrW(hwnd: *mut c_void, index: i32) -> isize;
}

struct Angle {
    egl: usize,
    gles: usize,
    get_proc: usize,
}

static ANGLE: OnceLock<Option<Angle>> = OnceLock::new();

fn angle_dirs() -> Vec<PathBuf> {
    let mut dirs = Vec::new();
    if let Ok(d) = std::env::var("APK2WIN_ANGLE_DIR") {
        dirs.push(d.into());
    }
    let mut module = std::ptr::null_mut();
    let mut buf = [0u16; 1024];
    unsafe {
        if GetModuleHandleExW(6, angle_dirs as *const u16, &mut module) != 0 {
            let n = GetModuleFileNameW(module, buf.as_mut_ptr(), buf.len() as u32) as usize;
            let path = PathBuf::from(String::from_utf16_lossy(&buf[..n]));
            for dir in path.ancestors().skip(1) {
                dirs.push(dir.join(".deps").join("angle"));
                dirs.push(dir.join("angle"));
            }
        }
    }
    dirs
}

fn load_angle() -> Option<Angle> {
    let wide = |p: &Path| {
        p.as_os_str()
            .to_string_lossy()
            .encode_utf16()
            .chain([0])
            .collect::<Vec<u16>>()
    };
    for dir in angle_dirs() {
        let (egl_path, gles_path) = (dir.join("libEGL.dll"), dir.join("libGLESv2.dll"));
        if !egl_path.is_file() || !gles_path.is_file() {
            continue;
        }
        let gles = unsafe { LoadLibraryExW(wide(&gles_path).as_ptr(), std::ptr::null_mut(), 8) };
        let egl = unsafe { LoadLibraryExW(wide(&egl_path).as_ptr(), std::ptr::null_mut(), 8) };
        if egl.is_null() || gles.is_null() {
            eprintln!("[wkgpu] could not load ANGLE from {}", dir.display());
            continue;
        }
        let get_proc = unsafe { GetProcAddress(egl, b"eglGetProcAddress\0".as_ptr()) } as usize;
        if get_proc == 0 {
            continue;
        }
        eprintln!("[wkgpu] ANGLE loaded from {}", dir.display());
        return Some(Angle {
            egl: egl as usize,
            gles: gles as usize,
            get_proc,
        });
    }
    eprintln!("[wkgpu] ANGLE (libEGL.dll, libGLESv2.dll) not found");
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
                let f: unsafe extern "system" fn(*const u8) -> usize =
                    std::mem::transmute(self.get_proc);
                p = f(c.as_ptr());
            }
            p
        }
    }
}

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

unsafe fn call_t<A: Slot, B: Slot, C: Slot, D: Slot>(f: usize, a: &[u64; 16]) -> u64 {
    type F<A, B, C, D> =
        unsafe extern "system" fn(A, B, C, D, u64, u64, u64, u64, u64, u64, u64, u64, u64, u64, u64, u64) -> u64;
    let fp: F<A, B, C, D> = std::mem::transmute(f);
    fp(
        A::of(a[0]),
        B::of(a[1]),
        C::of(a[2]),
        D::of(a[3]),
        a[4],
        a[5],
        a[6],
        a[7],
        a[8],
        a[9],
        a[10],
        a[11],
        a[12],
        a[13],
        a[14],
        a[15],
    )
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

const EGL_SYNC_FENCE: u32 = 0x30F9;
/// The handle of an already-signaled fence sync (see eglCreateSyncKHR).
const FAKE_SYNC: u64 = 0x7747_5359_4e43;

/// Private pbuffer attribute set by libwkgfx (native/guest/wkgfx.c) for offscreen targets.
const WK_EGL_OFFSCREEN: i32 = 0x7747;

const HIDDEN_EGL_EXTENSIONS: &[&str] = &[
    "EGL_KHR_partial_update",
    "EGL_EXT_buffer_age",
    "EGL_KHR_swap_buffers_with_damage",
    "EGL_EXT_swap_buffers_with_damage",
    "EGL_ANDROID_native_fence_sync",
    "EGL_ANDROID_get_native_client_buffer",
    "EGL_ANDROID_image_native_buffer",
    "EGL_ANDROID_get_frame_timestamps",
];

const SPECIAL_HANDLED: &[&str] = &[
    "eglGetDisplay",
    "eglGetPlatformDisplay",
    "eglGetPlatformDisplayEXT",
    "eglQueryString",
    "eglChooseConfig",
    "eglGetConfigAttrib",
    "eglCreateWindowSurface",
    "eglCreatePlatformWindowSurface",
    "eglCreatePlatformWindowSurfaceEXT",
    "eglCreatePbufferSurface",
    "eglDestroySurface",
    "eglMakeCurrent",
    "eglGetCurrentSurface",
    "eglCreateContext",
    "eglQuerySurface",
    "eglSurfaceAttrib",
    "eglBindTexImage",
    "eglReleaseTexImage",
    "eglSwapBuffers",
    "eglSwapBuffersWithDamageKHR",
    "eglSwapBuffersWithDamageEXT",
    "eglSetDamageRegionKHR",
    "eglPresentationTimeANDROID",
    "eglSwapInterval",
    "eglGetProcAddress",
    "glGetString",
    "glGetStringi",
    "glDebugMessageCallback",
    "glDebugMessageCallbackKHR",
    "glMapBufferRange",
    "glMapBufferRangeEXT",
    "glMapBufferOES",
    "glMapBuffer",
    "glUnmapBuffer",
    "glUnmapBufferOES",
    "glFlushMappedBufferRange",
    "glFlushMappedBufferRangeEXT",
];

thread_local! {
    static ES_MAJOR: Cell<u32> = const { Cell::new(2) };
    static CUR: Cell<(u64, u64)> = const { Cell::new((0, 0)) };
    /// This thread's current host (display, draw, read, context).
    static HOST_CUR: Cell<(u64, u64, u64, u64)> = const { Cell::new((0, 0, 0, 0)) };
}

/// Host thread that made the last GL call (under GL_LOCK).
static LAST_GL_TID: std::sync::atomic::AtomicI64 = std::sync::atomic::AtomicI64::new(0);

#[derive(Clone, Copy)]
struct GpuSurface {
    host: u64,
    w: i32,
    h: i32,
    is_hwnd: bool,
}

#[derive(Clone, Copy)]
struct BufferMapping {
    guest: u64,
    aligned_len: u64,
    host: u64,
    len: u64,
    access: u32,
}

pub struct GpuState {
    display: u64,
    arena_base: u64,
    arena_off: u64,
    arena_cap: u64,
    strings: HashMap<(u64, u32, u32), u64>,
    trampoline_base: u64,
    surfaces: HashMap<u64, GpuSurface>,
    next_surface_id: u64,
    maps: HashMap<(i32, u32), BufferMapping>,
    win_hwnd: usize,
    win_size: (i32, i32),
}

impl Default for GpuState {
    fn default() -> Self {
        Self {
            display: 0,
            arena_base: 0,
            arena_off: 0,
            arena_cap: 0,
            strings: HashMap::new(),
            trampoline_base: 0,
            surfaces: HashMap::new(),
            next_surface_id: 0x1000,
            maps: HashMap::new(),
            win_hwnd: 0,
            win_size: (0, 0),
        }
    }
}

impl GpuState {
    /// No EGL display, arena or surface has been set up yet (nothing host-side to save).
    pub fn is_idle(&self) -> bool {
        self.display == 0 && self.arena_base == 0 && self.surfaces.is_empty() && self.win_hwnd == 0
    }
}

fn wide(s: &str) -> Vec<u16> {
    s.encode_utf16().chain(std::iter::once(0)).collect()
}

unsafe extern "system" fn gpu_wnd_proc(
    hwnd: *mut c_void,
    msg: u32,
    wparam: usize,
    lparam: isize,
) -> isize {
    if msg == WM_NCCREATE {
        let cs = &*(lparam as *const CreateStructW);
        SetWindowLongPtrW(hwnd, GWLP_USERDATA, cs.lp_create_params as isize);
        return DefWindowProcW(hwnd, msg, wparam, lparam);
    }
    let ptr = GetWindowLongPtrW(hwnd, GWLP_USERDATA) as *const fb::FbState;
    if ptr.is_null() {
        return DefWindowProcW(hwnd, msg, wparam, lparam);
    }
    let fb = &*ptr;
    match msg {
        WM_PAINT => {
            ValidateRect(hwnd, std::ptr::null());
            0
        }
        WM_LBUTTONDOWN => {
            SetCapture(hwnd);
            fb.set_lbutton_down(true);
            let (x, y) = fb.scale_client_coords(hwnd, lparam);
            fb.push_window_event(hwnd as usize, fb::EVT_DOWN, x, y, 0);
            0
        }
        WM_MOUSEMOVE => {
            if fb.is_lbutton_down() {
                let (x, y) = fb.scale_client_coords(hwnd, lparam);
                fb.push_window_event(hwnd as usize, fb::EVT_MOVE, x, y, 0);
            }
            0
        }
        WM_LBUTTONUP => {
            if fb.set_lbutton_down(false) {
                ReleaseCapture();
                let (x, y) = fb.scale_client_coords(hwnd, lparam);
                fb.push_window_event(hwnd as usize, fb::EVT_UP, x, y, 0);
            }
            0
        }
        WM_KEYDOWN | WM_KEYUP => {
            // Esc / Backspace: BACK. Home: HOME.
            let code = match wparam {
                0x1B | 0x08 => 4,
                0x24 => 3,
                _ => 0,
            };
            if code != 0 {
                let kind = if msg == WM_KEYDOWN { fb::EVT_KEY_DOWN } else { fb::EVT_KEY_UP };
                fb.push_window_event(hwnd as usize, kind, 0, 0, code);
            }
            0
        }
        WM_CLOSE => {
            fb.push_window_event(hwnd as usize, fb::EVT_CLOSE, 0, 0, 0);
            DestroyWindow(hwnd);
            0
        }
        fb::WM_WK_DESTROY => {
            DestroyWindow(hwnd);
            0
        }
        WM_DESTROY => {
            SetWindowLongPtrW(hwnd, GWLP_USERDATA, 0);
            drop(Arc::from_raw(ptr));
            PostQuitMessage(0);
            0
        }
        _ => DefWindowProcW(hwnd, msg, wparam, lparam),
    }
}

fn create_gpu_window(fb: Arc<fb::FbState>, w: i32, h: i32) -> usize {
    let (tx, rx) = std::sync::mpsc::channel();
    std::thread::spawn(move || unsafe {
        let class_name = wide("WkernelGpuWindowClass");
        let title = wide("wkernel - Android GPU");
        let h_instance = GetModuleHandleW(std::ptr::null());
        let wc = WndClassW {
            style: 0,
            lpfn_wnd_proc: gpu_wnd_proc,
            cb_cls_extra: 0,
            cb_wnd_extra: 0,
            h_instance,
            h_icon: std::ptr::null_mut(),
            h_cursor: LoadCursorW(std::ptr::null_mut(), IDC_ARROW as *const u16),
            hbr_background: std::ptr::null_mut(),
            lpsz_menu_name: std::ptr::null(),
            lpsz_class_name: class_name.as_ptr(),
        };
        RegisterClassW(&wc);

        let style = WS_OVERLAPPEDWINDOW | WS_VISIBLE;
        let mut rc = Rect {
            left: 0,
            top: 0,
            right: w.max(1),
            bottom: h.max(1),
        };
        AdjustWindowRect(&mut rc, style, 0);
        let (win_x, win_y, win_w, win_h) = fb::fitted_window_rect(w, h, style);
        let raw_fb = Arc::into_raw(fb) as *mut c_void;
        let hwnd = CreateWindowExW(
            0,
            class_name.as_ptr(),
            title.as_ptr(),
            style,
            win_x,
            win_y,
            win_w,
            win_h,
            std::ptr::null_mut(),
            std::ptr::null_mut(),
            h_instance,
            raw_fb,
        );
        let _ = tx.send(hwnd as usize);
        if hwnd.is_null() {
            drop(Arc::from_raw(raw_fb as *const fb::FbState));
            return;
        }
        let mut msg = Msg::default();
        while GetMessageW(&mut msg, std::ptr::null_mut(), 0, 0) > 0 {
            TranslateMessage(&msg);
            DispatchMessageW(&msg);
        }
    });
    rx.recv().unwrap_or(0)
}

pub(crate) fn gpu_target_size() -> (i32, i32) {
    if let Ok(raw) = std::env::var("WKERNEL_GPU_SIZE") {
        let parts: Vec<&str> = raw.trim().split(['x', 'X']).collect();
        if parts.len() == 2 {
            if let (Ok(w), Ok(h)) = (parts[0].trim().parse::<i32>(), parts[1].trim().parse::<i32>())
            {
                return (w.clamp(1, 8192), h.clamp(1, 8192));
            }
        }
    }
    (540, 960)
}

fn gpu_window_mode() -> bool {
    let headless = std::env::var("WKERNEL_GPU_HEADLESS").is_ok_and(|v| v == "1")
        || std::env::var("WKERNEL_FB_HEADLESS").is_ok_and(|v| v == "1");
    !headless && std::env::var("WKERNEL_GPU_WINDOW").is_ok_and(|v| v == "1")
}

/// Host address of a guest pointer argument (shared memory included: it is not at
/// host_base + p).
fn host_ptr(cpu: &dyn Cpu, p: u64) -> Option<u64> {
    if p == 0 {
        return Some(0);
    }
    if p >= crate::cpu::GUEST_SPACE {
        return None;
    }
    cpu.host_addr(p)
}

fn get_integer(pname: u32) -> i32 {
    let f = host!("glGetIntegerv", fn(u32, *mut i32) -> ());
    let mut v = 0;
    unsafe { f(pname, &mut v) };
    v
}

unsafe fn c_bytes(p: usize) -> Vec<u8> {
    if p == 0 {
        return Vec::new();
    }
    CStr::from_ptr(p as *const std::ffi::c_char)
        .to_bytes()
        .to_vec()
}

fn read_attribs(cpu: &dyn Cpu, p: u64) -> Vec<(i32, i32)> {
    let mut out = Vec::new();
    if p == 0 {
        return out;
    }
    for i in 0..256u64 {
        let Ok(k) = cpu.read_u32(p + i * 8) else { break };
        let ki = k as i32;
        if ki == EGL_NONE {
            break;
        }
        let Ok(v) = cpu.read_u32(p + i * 8 + 4) else { break };
        out.push((ki, v as i32));
    }
    out
}

fn flat(pairs: &[(i32, i32)]) -> Vec<i32> {
    pairs
        .iter()
        .flat_map(|&(k, v)| [k, v])
        .chain([EGL_NONE])
        .collect()
}

fn alloc_guest_string(t: &mut GuestThread, key: (u64, u32, u32), s: &[u8]) -> u64 {
    if let Some(&p) = t.proc.gpu.lock().unwrap().strings.get(&key) {
        return p;
    }
    let need = (s.len() as u64 + 1 + 15) & !15;
    let addr = {
        let mut g = t.proc.gpu.lock().unwrap();
        if g.arena_base == 0 {
            let cap = 256 * 1024u64;
            let mut vm = t.proc.vm.lock().unwrap();
            let Some(base) = vm.vmas.find_free(cap, MMAP_MIN_ADDR, MMAP_MAX_ADDR) else {
                return 0;
            };
            if vm
                .map_range_allow_overlap(base, cap, 3, "[wkgpu:arena]")
                .is_err()
            {
                return 0;
            }
            g.arena_base = base;
            g.arena_cap = cap;
            g.arena_off = 0;
        }
        if g.arena_off + need > g.arena_cap {
            return 0;
        }
        let p = g.arena_base + g.arena_off;
        g.arena_off += need;
        p
    };
    if t.cpu.write(addr, s).is_err() || t.cpu.write(addr + s.len() as u64, &[0]).is_err() {
        return 0;
    }
    t.proc.gpu.lock().unwrap().strings.insert(key, addr);
    addr
}

fn ensure_trampolines(t: &mut GuestThread) -> u64 {
    let existing = t.proc.gpu.lock().unwrap().trampoline_base;
    if existing != 0 {
        return existing;
    }
    let size = ((SIGS.len() as u64 * 12) + 0xfff) & !0xfff;
    let base = {
        let mut vm = t.proc.vm.lock().unwrap();
        let Some(base) = vm.vmas.find_free(size, MMAP_MIN_ADDR, MMAP_MAX_ADDR) else {
            return 0;
        };
        if vm
            .map_range_allow_overlap(base, size, 7, "[wkgpu:tramp]")
            .is_err()
        {
            return 0;
        }
        let mut code = vec![0u8; SIGS.len() * 12];
        let svc_insn: u32 = 0xD400_0001 | (GPU_SVC_IMM << 5);
        let ret_insn: u32 = 0xD65F_03C0;
        for i in 0..SIGS.len() {
            let movz: u32 = 0x5280_0010 | (((i as u32) & 0xFFFF) << 5);
            let off = i * 12;
            code[off..off + 4].copy_from_slice(&movz.to_le_bytes());
            code[off + 4..off + 8].copy_from_slice(&svc_insn.to_le_bytes());
            code[off + 8..off + 12].copy_from_slice(&ret_insn.to_le_bytes());
        }
        if vm.space.write(base, &code).is_err() {
            return 0;
        }
        let _ = vm.protect_range(base, size, 5);
        base
    };
    t.proc.refresh_proc_snapshots();
    t.proc.gpu.lock().unwrap().trampoline_base = base;
    base
}

fn ensure_display(t: &GuestThread) -> u64 {
    let cur = t.proc.gpu.lock().unwrap().display;
    if cur != 0 {
        return cur;
    }
    if std::env::var("WKERNEL_GL").is_ok_and(|v| v == "off") {
        return 0;
    }
    if angle().is_none() {
        return 0;
    }
    let get = host!("eglGetPlatformDisplayEXT", fn(u32, u64, *const i32) -> u64);
    let mut attrs = vec![0x3203, 0x3208]; // EGL_PLATFORM_ANGLE_TYPE_D3D11_ANGLE
    if std::env::var("WKERNEL_GL").is_ok_and(|v| v == "warp") {
        attrs.extend([0x3209, 0x320B]);
    }
    attrs.push(EGL_NONE);
    let dpy = unsafe { get(0x3202, 0, attrs.as_ptr()) };
    t.proc.gpu.lock().unwrap().display = dpy;
    dpy
}

fn wrap_surface(t: &GuestThread, surf: GpuSurface) -> u64 {
    let mut g = t.proc.gpu.lock().unwrap();
    let id = g.next_surface_id;
    g.next_surface_id += 1;
    g.surfaces.insert(id, surf);
    id
}

fn unwrap_surface(t: &GuestThread, h: u64) -> u64 {
    t.proc
        .gpu
        .lock()
        .unwrap()
        .surfaces
        .get(&h)
        .map_or(h, |s| s.host)
}

/// The guest always renders at its own screen size; the window may be smaller (scaled to
/// fit the desktop). EGL_ANGLE_window_fixed_size keeps the surface at the guest size and
/// stretches it to the client area on present, instead of cropping. Without the extension,
/// a plain window surface.
fn create_fixed_window_surface(
    f: unsafe extern "system" fn(u64, u64, usize, *const i32) -> u64,
    dpy: u64,
    config: u64,
    hwnd: usize,
    w: i32,
    h: i32,
) -> u64 {
    const EGL_FIXED_SIZE_ANGLE: i32 = 0x3201;
    let fixed = flat(&[(EGL_FIXED_SIZE_ANGLE, 1), (EGL_WIDTH, w), (EGL_HEIGHT, h)]);
    let host = unsafe { f(dpy, config, hwnd, fixed.as_ptr()) };
    if host != 0 {
        return host;
    }
    let plain = [EGL_NONE];
    unsafe { f(dpy, config, hwnd, plain.as_ptr()) }
}

fn get_or_create_window(t: &GuestThread, w: i32, h: i32) -> usize {
    let existing = t.proc.gpu.lock().unwrap().win_hwnd;
    if existing != 0 {
        return existing;
    }
    let hwnd = create_gpu_window(t.proc.kernel.fb.clone(), w, h);
    if hwnd != 0 {
        t.proc.kernel.fb.set_window_owner(hwnd, t.proc.pid);
    }
    let mut g = t.proc.gpu.lock().unwrap();
    g.win_hwnd = hwnd;
    g.win_size = (w, h);
    hwnd
}

fn dump_pbuffer_bmp(path: &PathBuf, w: i32, h: i32) {
    if w <= 0 || h <= 0 {
        return;
    }
    let es3 = ES_MAJOR.get() >= 3;
    let bind_fb = host!("glBindFramebuffer", fn(u32, u32) -> ());
    let store = host!("glPixelStorei", fn(u32, i32) -> ());
    let bind_buf = host!("glBindBuffer", fn(u32, u32) -> ());
    let read = host!("glReadPixels", fn(i32, i32, i32, i32, u32, u32, *mut u8) -> ());
    let read_target = if es3 { 0x8CA8 } else { 0x8D40 };
    let fb = get_integer(if es3 { 0x8CAA } else { 0x8CA6 }) as u32;
    let align = get_integer(0x0D05);
    let pack = if es3 {
        [
            get_integer(0x88ED),
            get_integer(0x0D02),
            get_integer(0x0D03),
            get_integer(0x0D04),
        ]
    } else {
        [0; 4]
    };
    let mut raw = vec![0u8; (w as usize) * (h as usize) * 4];
    unsafe {
        bind_fb(read_target, 0);
        store(0x0D05, 4);
        if es3 {
            bind_buf(0x88EB, 0);
            store(0x0D02, 0);
            store(0x0D03, 0);
            store(0x0D04, 0);
        }
        read(0, 0, w, h, 0x1908, 0x1401, raw.as_mut_ptr());
        bind_fb(read_target, fb);
        store(0x0D05, align);
        if es3 {
            bind_buf(0x88EB, pack[0] as u32);
            store(0x0D02, pack[1]);
            store(0x0D03, pack[2]);
            store(0x0D04, pack[3]);
        }
    }
    // Flip OpenGL bottom-up RGBA into top-down BGRA for 32-bpp BMP.
    let stride = (w as usize) * 4;
    let mut bgra = vec![0u8; stride * (h as usize)];
    for y in 0..(h as usize) {
        let src_row = &raw[(h as usize - 1 - y) * stride..(h as usize - y) * stride];
        let dst_row = &mut bgra[y * stride..(y + 1) * stride];
        for (src, dst) in src_row.chunks_exact(4).zip(dst_row.chunks_exact_mut(4)) {
            dst[0] = src[2];
            dst[1] = src[1];
            dst[2] = src[0];
            dst[3] = src[3];
        }
    }
    fb::write_bmp(path, w as u32, h as u32, &bgra);
}

/// Swap interval for window surfaces: WKERNEL_FPS=60 (default, every vsync), 30 (every
/// second vsync) or 0 (no vsync, uncapped; may tear).
fn window_swap_interval() -> i32 {
    static INTERVAL: OnceLock<i32> = OnceLock::new();
    *INTERVAL.get_or_init(|| match std::env::var("WKERNEL_FPS").ok().as_deref().map(str::trim) {
        Some("0") | Some("off") => 0,
        Some("30") => 2,
        Some("20") => 3,
        _ => 1,
    })
}

fn handle_swap(t: &GuestThread, dpy: u64, h: u64) -> u64 {
    let surf = t.proc.gpu.lock().unwrap().surfaces.get(&h).copied();
    if let Some(s) = surf {
        if s.w >= 64 && s.h >= 64 && t.proc.kernel.fb.is_foreground(t.proc.pid) {
            t.proc.kernel.fb.start_autotap_if_needed();
            let dump_path = std::env::var_os("WKERNEL_GPU_DUMP")
                .filter(|v| !v.is_empty())
                .or_else(|| std::env::var_os("WKERNEL_FB_DUMP").filter(|v| !v.is_empty()));
            if let Some(dump) = dump_path {
                dump_pbuffer_bmp(&PathBuf::from(dump), s.w, s.h);
            }
        }
        if s.is_hwnd {
            // Present on vsync (no tearing; also the frame cap). Set at every swap: the guest
            // may have asked for another interval, and it binds to the current surface.
            let interval = window_swap_interval();
            if let Some(sym) = angle().map(|a| a.sym("eglSwapInterval")).filter(|&p| p != 0) {
                let f: unsafe extern "system" fn(u64, i32) -> u32 = unsafe { std::mem::transmute(sym) };
                unsafe { f(dpy, interval) };
            }
            return unsafe { host!("eglSwapBuffers", fn(u64, u64) -> u32)(dpy, s.host) } as u64;
        }
        let finish = host!("glFinish", fn() -> ());
        unsafe { finish() };
        return EGL_TRUE;
    }
    unsafe { host!("eglSwapBuffers", fn(u64, u64) -> u32)(dpy, unwrap_surface(t, h)) as u64 }
}

fn get_string(t: &mut GuestThread, name: u32, index: Option<u32>) -> u64 {
    if angle().is_none() {
        return 0;
    }
    let s = unsafe {
        match index {
            None => c_bytes(host!("glGetString", fn(u32) -> usize)(name)),
            Some(i) => c_bytes(host!("glGetStringi", fn(u32, u32) -> usize)(name, i)),
        }
    };
    if s.is_empty() {
        return 0;
    }
    let key = (ES_MAJOR.get() as u64, name, index.unwrap_or(u32::MAX));
    alloc_guest_string(t, key, &s)
}

fn map_buffer(t: &mut GuestThread, target: u32, host: u64, len: u64, access: u32) -> u64 {
    if host == 0 || len == 0 {
        return 0;
    }
    let aligned = (len + 0xfff) & !0xfff;
    let guest = {
        let mut vm = t.proc.vm.lock().unwrap();
        let Some(addr) = vm.vmas.find_free(aligned, MMAP_MIN_ADDR, MMAP_MAX_ADDR) else {
            return 0;
        };
        if vm
            .map_range_allow_overlap(addr, aligned, 3, "[wkgpu:map]")
            .is_err()
        {
            return 0;
        }
        if access & (0x4 | 0x8) == 0 {
            let data = unsafe { std::slice::from_raw_parts(host as *const u8, len as usize) };
            let _ = vm.space.write(addr, data);
        }
        addr
    };
    t.proc.refresh_proc_snapshots();
    t.proc.gpu.lock().unwrap().maps.insert(
        (t.tid, target),
        BufferMapping {
            guest,
            aligned_len: aligned,
            host,
            len,
            access,
        },
    );
    guest
}

fn handle_special(t: &mut GuestThread, name: &str, x: &[u64; 8]) -> Option<u64> {
    match name {
        "eglGetDisplay" | "eglGetPlatformDisplay" | "eglGetPlatformDisplayEXT" => {
            Some(ensure_display(t))
        }
        "eglQueryString" => {
            if angle().is_none() {
                return Some(0);
            }
            let (dpy, qname) = (x[0], x[1] as u32);
            let s = unsafe { c_bytes(host!("eglQueryString", fn(u64, u32) -> usize)(dpy, qname)) };
            let s = if qname == EGL_EXTENSIONS {
                let kept: Vec<&str> = std::str::from_utf8(&s)
                    .unwrap_or("")
                    .split_whitespace()
                    .filter(|e| !HIDDEN_EGL_EXTENSIONS.contains(e))
                    .collect();
                kept.join(" ").into_bytes()
            } else {
                s
            };
            if s.is_empty() {
                return Some(0);
            }
            Some(alloc_guest_string(t, (dpy, qname, 0x10000), &s))
        }
        "eglChooseConfig" => {
            let mut attrs = read_attribs(&t.cpu, x[1]);
            attrs.retain(|&(k, _)| k != 0x3142 && k != 0x3147);
            let want_win = gpu_window_mode();
            for a in attrs.iter_mut() {
                if a.0 == EGL_SURFACE_TYPE {
                    if want_win {
                        a.1 |= EGL_WINDOW_BIT | EGL_PBUFFER_BIT;
                    } else {
                        a.1 = (a.1 & !EGL_WINDOW_BIT) | EGL_PBUFFER_BIT;
                    }
                }
            }
            if !attrs.iter().any(|a| a.0 == EGL_SURFACE_TYPE) {
                attrs.push((
                    EGL_SURFACE_TYPE,
                    if want_win {
                        EGL_WINDOW_BIT | EGL_PBUFFER_BIT
                    } else {
                        EGL_PBUFFER_BIT
                    },
                ));
            }
            let flat = flat(&attrs);
            let f = host!("eglChooseConfig", fn(u64, *const i32, u64, i32, u64) -> u32);
            let Some(configs) = host_ptr(&t.cpu, x[2]) else { return Some(0) };
            let Some(num) = host_ptr(&t.cpu, x[4]) else { return Some(0) };
            Some(unsafe { f(x[0], flat.as_ptr(), configs, x[3] as i32, num) } as u64)
        }
        "eglGetConfigAttrib" => {
            let (dpy, config, attr, out) = (x[0], x[1], x[2] as i32, x[3]);
            let f = host!("eglGetConfigAttrib", fn(u64, u64, i32, *mut i32) -> u32);
            let mut v = 0;
            let ok = unsafe { f(dpy, config, attr, &mut v) };
            if attr == EGL_NATIVE_VISUAL_ID && ok != 0 {
                let mut red = 8;
                unsafe { f(dpy, config, EGL_RED_SIZE, &mut red) };
                v = if red == 5 { 4 } else { 1 };
            }
            if attr == EGL_SURFACE_TYPE && ok != 0 && (v & (EGL_PBUFFER_BIT | EGL_WINDOW_BIT)) != 0 {
                v |= EGL_WINDOW_BIT | EGL_PBUFFER_BIT;
            }
            let _ = t.cpu.write_u32(out, v as u32);
            Some(ok as u64)
        }
        "eglCreateWindowSurface"
        | "eglCreatePlatformWindowSurface"
        | "eglCreatePlatformWindowSurfaceEXT" => {
            let (dpy, config) = (x[0], x[1]);
            let (w, h) = gpu_target_size();
            t.proc.kernel.fb.set_dimensions(w as u32, h as u32);
            // This process now shows the screen (input without a window goes to it).
            t.proc.kernel.fb.set_foreground(t.proc.pid);
            if gpu_window_mode() {
                let hwnd = get_or_create_window(t, w, h);
                if hwnd != 0 {
                    let f = host!("eglCreateWindowSurface", fn(u64, u64, usize, *const i32) -> u64);
                    let host = create_fixed_window_surface(f, dpy, config, hwnd, w, h);
                    if host != 0 {
                        return Some(wrap_surface(
                            t,
                            GpuSurface {
                                host,
                                w,
                                h,
                                is_hwnd: true,
                            },
                        ));
                    }
                }
            }
            let f = host!("eglCreatePbufferSurface", fn(u64, u64, *const i32) -> u64);
            let attrs = flat(&[(EGL_WIDTH, w), (EGL_HEIGHT, h)]);
            let host = unsafe { f(dpy, config, attrs.as_ptr()) };
            if host == 0 {
                return Some(0);
            }
            Some(wrap_surface(
                t,
                GpuSurface {
                    host,
                    w,
                    h,
                    is_hwnd: false,
                },
            ))
        }
        "eglCreatePbufferSurface" => {
            let (dpy, config) = (x[0], x[1]);
            let mut attrs = read_attribs(&t.cpu, x[2]);
            // libwkgfx marks the pbuffers it uses for windows that are not the screen
            // (AImageReader, SurfaceTexture, ...): never present those.
            let offscreen = attrs.iter().any(|&(k, _)| k == WK_EGL_OFFSCREEN);
            attrs.retain(|&(k, _)| k != WK_EGL_OFFSCREEN);
            let mut w = 1;
            let mut h = 1;
            for &(k, v) in &attrs {
                if k == EGL_WIDTH {
                    w = v.max(1);
                } else if k == EGL_HEIGHT {
                    h = v.max(1);
                }
            }
            if !offscreen
                && gpu_window_mode()
                && w >= 64
                && h >= 64
                && t.proc.gpu.lock().unwrap().win_hwnd == 0
            {
                let hwnd = get_or_create_window(t, w, h);
                if hwnd != 0 {
                    let f = host!("eglCreateWindowSurface", fn(u64, u64, usize, *const i32) -> u64);
                    let host = create_fixed_window_surface(f, dpy, config, hwnd, w, h);
                    if host != 0 {
                        return Some(wrap_surface(
                            t,
                            GpuSurface {
                                host,
                                w,
                                h,
                                is_hwnd: true,
                            },
                        ));
                    }
                }
            }
            let f = host!("eglCreatePbufferSurface", fn(u64, u64, *const i32) -> u64);
            let flat_a = flat(&attrs);
            let host = unsafe { f(dpy, config, flat_a.as_ptr()) };
            if host == 0 {
                return Some(0);
            }
            Some(wrap_surface(
                t,
                GpuSurface {
                    host,
                    w,
                    h,
                    is_hwnd: false,
                },
            ))
        }
        "eglDestroySurface" => {
            let (dpy, h) = (x[0], x[1]);
            let host = unwrap_surface(t, h);
            t.proc.gpu.lock().unwrap().surfaces.remove(&h);
            Some(unsafe { host!("eglDestroySurface", fn(u64, u64) -> u32)(dpy, host) } as u64)
        }
        "eglMakeCurrent" => {
            let (dpy, draw, read, ctx) = (x[0], x[1], x[2], x[3]);
            CUR.set((draw, read));
            let f = host!("eglMakeCurrent", fn(u64, u64, u64, u64) -> u32);
            let hd = unwrap_surface(t, draw);
            let hr = unwrap_surface(t, read);
            let ok = unsafe { f(dpy, hd, hr, ctx) };
            if ok == 0 {
                CUR.set((0, 0));
                HOST_CUR.set((0, 0, 0, 0));
            } else {
                HOST_CUR.set((dpy, hd, hr, ctx));
            }
            if ctx != 0 {
                let mut v = 2;
                unsafe {
                    host!("eglQueryContext", fn(u64, u64, i32, *mut i32) -> u32)(
                        dpy,
                        ctx,
                        EGL_CONTEXT_CLIENT_VERSION,
                        &mut v,
                    )
                };
                ES_MAJOR.set(v as u32);
            }
            Some(ok as u64)
        }
        "eglGetCurrentSurface" => {
            let (d, r) = CUR.get();
            Some(if x[0] as u32 == EGL_DRAW { d } else { r })
        }
        "eglCreateContext" => {
            let mut attrs = read_attribs(&t.cpu, x[3]);
            attrs.retain(|&(k, _)| {
                k == EGL_CONTEXT_CLIENT_VERSION || k == EGL_CONTEXT_MINOR_VERSION
            });
            let flat_a = flat(&attrs);
            let f = host!("eglCreateContext", fn(u64, u64, u64, *const i32) -> u64);
            Some(unsafe { f(x[0], x[1], x[2], flat_a.as_ptr()) })
        }
        "eglQuerySurface" => {
            let f = host!("eglQuerySurface", fn(u64, u64, i32, u64) -> u32);
            let Some(out) = host_ptr(&t.cpu, x[3]) else { return Some(0) };
            Some(unsafe { f(x[0], unwrap_surface(t, x[1]), x[2] as i32, out) } as u64)
        }
        "eglSurfaceAttrib" => {
            let f = host!("eglSurfaceAttrib", fn(u64, u64, i32, i32) -> u32);
            unsafe { f(x[0], unwrap_surface(t, x[1]), x[2] as i32, x[3] as i32) };
            Some(EGL_TRUE)
        }
        "eglBindTexImage" | "eglReleaseTexImage" => {
            let sym = angle().map_or(0, |a| a.sym(name));
            if sym == 0 {
                return Some(0);
            }
            let f: unsafe extern "system" fn(u64, u64, i32) -> u32 =
                unsafe { std::mem::transmute(sym) };
            Some(unsafe { f(x[0], unwrap_surface(t, x[1]), x[2] as i32) } as u64)
        }
        "eglSwapBuffers"
        | "eglSwapBuffersWithDamageKHR"
        | "eglSwapBuffersWithDamageEXT" => Some(handle_swap(t, x[0], x[1])),
        "eglSetDamageRegionKHR" | "eglPresentationTimeANDROID" => Some(EGL_TRUE),
        "eglSwapInterval" => {
            if let Some(sym) = angle().map(|a| a.sym("eglSwapInterval")).filter(|&p| p != 0) {
                let f: unsafe extern "system" fn(u64, i32) -> u32 =
                    unsafe { std::mem::transmute(sym) };
                unsafe { f(x[0], x[1] as i32) };
            }
            Some(EGL_TRUE)
        }
        // ANGLE refuses fence syncs in some contexts (HWUI's surfaceless uploader context:
        // EGL_BAD_MATCH), and HWUI then drops the upload. Finish instead and hand out a sync
        // that is already signaled.
        "eglCreateSyncKHR" | "eglCreateSync" => {
            let Some(attrs) = host_ptr(&t.cpu, x[2]) else { return Some(0) };
            let r = unsafe {
                if name == "eglCreateSync" {
                    host!("eglCreateSync", fn(u64, u32, u64) -> u64)(x[0], x[1] as u32, attrs)
                } else {
                    host!("eglCreateSyncKHR", fn(u64, u32, u64) -> u64)(x[0], x[1] as u32, attrs)
                }
            };
            if r != 0 || x[1] as u32 != EGL_SYNC_FENCE {
                return Some(r);
            }
            unsafe {
                host!("eglGetError", fn() -> i32)();
                host!("glFinish", fn() -> ())();
            }
            Some(FAKE_SYNC)
        }
        "eglClientWaitSyncKHR" | "eglClientWaitSync" if x[1] == FAKE_SYNC => {
            Some(0x30F6) // EGL_CONDITION_SATISFIED
        }
        "eglWaitSyncKHR" | "eglWaitSync" | "eglDestroySyncKHR" | "eglDestroySync"
            if x[1] == FAKE_SYNC =>
        {
            Some(EGL_TRUE)
        }
        "eglGetSyncAttribKHR" | "eglGetSyncAttrib" if x[1] == FAKE_SYNC => {
            let v: u64 = match x[2] as u32 {
                0x30F1 => 0x30F2,             // EGL_SYNC_STATUS: EGL_SIGNALED
                0x30F7 => EGL_SYNC_FENCE as u64, // EGL_SYNC_TYPE
                0x30F8 => 0x30F0,             // EGL_SYNC_CONDITION: prior commands complete
                _ => return Some(0),
            };
            let ok = if name == "eglGetSyncAttrib" {
                t.cpu.write_u64(x[3], v).is_ok()
            } else {
                t.cpu.write_u32(x[3], v as u32).is_ok()
            };
            Some(ok as u64)
        }
        "eglGetProcAddress" => {
            let Ok(req) = t.cpu.read_string(x[0]) else { return Some(0) };
            let Ok(idx) = SIGS.binary_search_by(|(n, _)| (*n).cmp(req.as_str())) else {
                return Some(0);
            };
            let supported = SPECIAL_HANDLED.contains(&SIGS[idx].0)
                || angle().is_some_and(|a| a.sym(SIGS[idx].0) != 0);
            if !supported {
                return Some(0);
            }
            let tramp = ensure_trampolines(t);
            if tramp == 0 {
                return Some(0);
            }
            Some(tramp + (idx as u64) * 12)
        }
        "glGetString" => Some(get_string(t, x[0] as u32, None)),
        "glGetStringi" => Some(get_string(t, x[0] as u32, Some(x[1] as u32))),
        "glDebugMessageCallback" | "glDebugMessageCallbackKHR" => Some(0),
        "glMapBufferRange" | "glMapBufferRangeEXT" => {
            let (target, offset, len, access) = (x[0] as u32, x[1], x[2], x[3] as u32);
            let f = host!("glMapBufferRange", fn(u32, u64, u64, u32) -> u64);
            let host = unsafe { f(target, offset, len, access) };
            Some(map_buffer(t, target, host, len, access))
        }
        "glMapBufferOES" | "glMapBuffer" => {
            let target = x[0] as u32;
            let mut size = 0;
            unsafe {
                host!("glGetBufferParameteriv", fn(u32, u32, *mut i32) -> ())(
                    target, 0x8764, &mut size,
                )
            };
            let host = unsafe { host!("glMapBufferOES", fn(u32, u32) -> u64)(target, 0x88B9) };
            Some(map_buffer(t, target, host, size as u64, 2))
        }
        "glUnmapBuffer" | "glUnmapBufferOES" => {
            let target = x[0] as u32;
            let mapping = t.proc.gpu.lock().unwrap().maps.remove(&(t.tid, target));
            if let Some(m) = mapping {
                {
                    let mut vm = t.proc.vm.lock().unwrap();
                    if (m.access & 2) != 0 && (m.access & 0x10) == 0 {
                        if let Ok(data) = vm.space.read_vec(m.guest, m.len as usize) {
                            unsafe {
                                std::ptr::copy_nonoverlapping(
                                    data.as_ptr(),
                                    m.host as *mut u8,
                                    data.len(),
                                );
                            }
                        }
                    }
                    let _ = vm.unmap_range(m.guest, m.aligned_len);
                }
                t.proc.refresh_proc_snapshots();
            }
            Some(unsafe { host!("glUnmapBuffer", fn(u32) -> u8)(target) } as u64)
        }
        "glFlushMappedBufferRange" | "glFlushMappedBufferRangeEXT" => {
            let (target, offset, len) = (x[0] as u32, x[1], x[2]);
            let mapping = t.proc.gpu.lock().unwrap().maps.get(&(t.tid, target)).copied();
            if let Some(m) = mapping {
                let n = len.min(m.len.saturating_sub(offset));
                if let Ok(data) = t.cpu.read_vec(m.guest + offset, n as usize) {
                    unsafe {
                        std::ptr::copy_nonoverlapping(
                            data.as_ptr(),
                            (m.host + offset) as *mut u8,
                            data.len(),
                        );
                    }
                }
            }
            unsafe { host!("glFlushMappedBufferRange", fn(u32, u64, u64) -> ())(target, offset, len) };
            Some(0)
        }
        _ => None,
    }
}

// ---- frame-time profiling (WKERNEL_PERF=1) ----------------------------------------------
// At every swap a rendering thread reports where the time since its previous swap went:
// GL driver calls (and waiting for GL_LOCK), dynarmic block compilation, and the rest
// (running guest code, waiting).

fn perf_on() -> bool {
    static ON: OnceLock<bool> = OnceLock::new();
    *ON.get_or_init(|| std::env::var("WKERNEL_PERF").is_ok_and(|v| v == "1"))
}

#[derive(Clone, Copy, Default)]
struct FramePerf {
    gl_ns: u64,
    lock_ns: u64,
    calls: u64,
    slowest_ns: u64,
    slowest: &'static str,
}

thread_local! {
    static PERF: Cell<FramePerf> = const { Cell::new(FramePerf { gl_ns: 0, lock_ns: 0, calls: 0, slowest_ns: 0, slowest: "" }) };
    /// At this thread's previous swap: (wall clock, thread CPU ns, compile ns, compile blocks).
    static PERF_MARK: Cell<Option<(std::time::Instant, u64, u64, u64)>> = const { Cell::new(None) };
    static PERF_FRAME: Cell<u64> = const { Cell::new(0) };
}

fn thread_cpu_ns() -> u64 {
    #[link(name = "kernel32")]
    extern "system" {
        fn GetCurrentThread() -> *mut c_void;
        fn GetThreadTimes(t: *mut c_void, c: *mut u64, e: *mut u64, k: *mut u64, u: *mut u64) -> i32;
    }
    let (mut c, mut e, mut k, mut u) = (0u64, 0u64, 0u64, 0u64);
    unsafe { GetThreadTimes(GetCurrentThread(), &mut c, &mut e, &mut k, &mut u) };
    (k + u) * 100
}

fn perf_frame_done(t: &GuestThread) {
    let now = std::time::Instant::now();
    let cpu = thread_cpu_ns();
    let (cns, cblocks) = crate::dynarmic_cpu::thread_compile_stats();
    let f = PERF.replace(FramePerf::default());
    let n = PERF_FRAME.get() + 1;
    PERF_FRAME.set(n);
    thread_local! { static PH: Cell<[u64; 4]> = const { Cell::new([0; 4]) }; }
    let ph = crate::dynarmic_cpu::thread_phase_stats();
    let ph0 = PH.replace(ph);
    if ph[3] > ph0[3] {
        eprintln!(
            "[wkperf tid={}] phases: translate {:.0} passes {:.0} emit {:.0} ms, {} guest insns",
            t.tid,
            (ph[0] - ph0[0]) as f64 / 1e6,
            (ph[1] - ph0[1]) as f64 / 1e6,
            (ph[2] - ph0[2]) as f64 / 1e6,
            ph[3] - ph0[3]
        );
    }
    if let Some((t0, cpu0, cns0, cb0)) = PERF_MARK.replace(Some((now, cpu, cns, cblocks))) {
        let wall = now.duration_since(t0).as_secs_f64() * 1000.0;
        let ms = |ns: u64| ns as f64 / 1e6;
        // Only frames worth looking at: the first few and the slow ones.
        if n <= 12 || wall >= 30.0 {
            eprintln!(
                "[wkperf pid={} tid={}] frame {n}: {wall:.0} ms wall, {:.0} cpu | compile {:.0} ms ({} blocks) | gl {:.0} ms ({} calls, lock wait {:.0}, slowest {} {:.0})",
                t.proc.pid,
                t.tid,
                ms(cpu.saturating_sub(cpu0)),
                ms(cns - cns0),
                cblocks - cb0,
                ms(f.gl_ns),
                f.calls,
                ms(f.lock_ns),
                f.slowest,
                ms(f.slowest_ns),
            );
        }
    }
}

pub fn handle_hypercall(t: &mut GuestThread) -> u64 {
    if !perf_on() {
        return hypercall(t);
    }
    let start = std::time::Instant::now();
    let name = SIGS.get(t.cpu.x(16) as usize).map(|s| s.0).unwrap_or("?");
    let swap = name.starts_with("eglSwapBuffers");
    let r = hypercall(t);
    let ns = start.elapsed().as_nanos() as u64;
    let mut f = PERF.get();
    f.gl_ns += ns;
    f.calls += 1;
    if ns > f.slowest_ns {
        f.slowest_ns = ns;
        f.slowest = name;
    }
    PERF.set(f);
    if swap {
        perf_frame_done(t);
    }
    r
}

fn hypercall(t: &mut GuestThread) -> u64 {
    let (idx, x, d, sp) = {
        let cpu = &t.cpu;
        let mut xs = [0u64; 8];
        let mut ds = [0u64; 8];
        for i in 0..8 {
            xs[i] = cpu.x(i);
            ds[i] = cpu.d(i);
        }
        (cpu.x(16) as usize, xs, ds, cpu.sp())
    };

    let Some(&(name, sig)) = SIGS.get(idx) else {
        eprintln!("[wkgpu] invalid svc index {idx}");
        return 0;
    };

    // Every guest process and thread drives the same ANGLE display (one D3D11 device and
    // immediate context), which must not be used from two threads at once: HWUI's render
    // and upload threads and libwkgfx's image context run GL concurrently.
    static GL_LOCK: std::sync::Mutex<()> = std::sync::Mutex::new(());
    let lock_start = perf_on().then(std::time::Instant::now);
    let _gl = GL_LOCK.lock().unwrap_or_else(|e| e.into_inner());
    if let Some(t0) = lock_start {
        let mut f = PERF.get();
        f.lock_ns += t0.elapsed().as_nanos() as u64;
        PERF.set(f);
    }
    // ANGLE's D3D11 backend keeps one device state cache for all contexts and only
    // resynchronizes it in eglMakeCurrent. When another thread (with its own current
    // context) used the device since this one did, make this thread's context current
    // again before going on.
    // Unique per host thread (guest tids can repeat across pid namespaces).
    let tid = HOST_CUR.with(|c| c as *const _ as i64);
    if LAST_GL_TID.swap(tid, std::sync::atomic::Ordering::Relaxed) != tid && name != "eglMakeCurrent" {
        let (dpy, draw, read, ctx) = HOST_CUR.get();
        if ctx != 0 && angle().is_some() {
            let f = host!("eglMakeCurrent", fn(u64, u64, u64, u64) -> u32);
            unsafe {
                f(dpy, 0, 0, 0);
                f(dpy, draw, read, ctx);
            }
        }
    }

    static GL_TRACE: std::sync::OnceLock<bool> = std::sync::OnceLock::new();
    if *GL_TRACE.get_or_init(|| std::env::var_os("APK2WIN_GL_TRACE").is_some()) {
        eprintln!("[wkgpu tid={}] {name}({:#x}, {:#x}, {:#x})", t.tid, x[0], x[1], x[2]);
    }

    if let Some(ret) = handle_special(t, name, &x) {
        return ret;
    }

    let Some(a) = angle() else {
        return 0;
    };
    let host_fn = a.sym(name);
    if host_fn == 0 {
        return 0;
    }

    let (ret_kind, params) = sig.split_once(':').unwrap();
    if params.contains('c') {
        return 0;
    }

    let mut slots = [0u64; 16];
    let mut fmask = 0u8;
    let (mut ni, mut nf, mut stack) = (0usize, 0usize, sp);
    let mut keep: Vec<Vec<u64>> = Vec::new();
    let offset = OFFSETS.iter().find(|o| o.0 == name);
    let cpu = &t.cpu;

    for (k, kind) in params.bytes().enumerate() {
        if k >= 16 {
            break;
        }
        let raw = if kind == b'f' {
            nf += 1;
            if nf <= 8 {
                d[nf - 1] & 0xFFFF_FFFF
            } else {
                let v = cpu.read_u64(stack).unwrap_or(0);
                stack += 8;
                v
            }
        } else {
            ni += 1;
            if ni <= 8 {
                x[ni - 1]
            } else {
                let v = cpu.read_u64(stack).unwrap_or(0);
                stack += 8;
                v
            }
        };
        slots[k] = match kind {
            b'f' => {
                if k < 4 {
                    fmask |= 1 << k;
                }
                raw
            }
            b'p' => match offset {
                Some(&(_, at, binding, es))
                    if at == k && ES_MAJOR.get() >= es && get_integer(binding) != 0 =>
                {
                    raw
                }
                _ => match host_ptr(cpu, raw) {
                    Some(hp) => hp,
                    None => return 0,
                },
            },
            b's' => {
                if raw == 0 || k == 0 {
                    0
                } else {
                    let count = slots[k - 1] as u32 as usize;
                    let mut v = Vec::with_capacity(count.min(4096));
                    for i in 0..count.min(4096) {
                        let gp = cpu.read_u64(raw + (i as u64) * 8).unwrap_or(0);
                        v.push(host_ptr(cpu, gp).unwrap_or(0));
                    }
                    let ptr = v.as_ptr() as u64;
                    keep.push(v);
                    ptr
                }
            }
            _ => raw,
        };
    }

    let r = unsafe { call_host(host_fn, fmask, &slots) };
    drop(keep);
    match ret_kind {
        "v" => 0,
        "b" => r & 0xFF,
        "i" => r & 0xFFFF_FFFF,
        _ => r,
    }
}
