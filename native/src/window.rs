//! ANativeWindow (libandroid / libnativewindow). A window is a Java `Surface` of a `SurfaceView`;
//! the Java side (GlSurfaces) assigns it an id, reports its size and draws the frames posted
//! here over the view. Frames come from EGL (`gl::swap_buffers` reads the rendered image back)
//! or from software rendering (`ANativeWindow_lock` / `ANativeWindow_unlockAndPost`).

use crate::cpu::{Cpu, Result};
use crate::jni::{jcall, JEnv, JObj};
use crate::runtime::Runtime;
use std::collections::HashMap;
use std::ffi::c_void;
use std::sync::atomic::{AtomicPtr, AtomicU64, Ordering};
use std::sync::Mutex;

/// A posted frame: opaque 0xAARRGGBB pixels, top row first.
pub struct Frame {
    pub w: i32,
    pub h: i32,
    pub pixels: Vec<i32>,
}

/// Window sizes as laid out on the Java side, by window id.
pub static SIZES: Mutex<Option<HashMap<i64, (i32, i32)>>> = Mutex::new(None);
/// The latest frame of each window.
pub static FRAMES: Mutex<Option<HashMap<i64, Frame>>> = Mutex::new(None);
/// Bumped for every posted frame, so the Java side knows when to redraw.
pub static SEQ: AtomicU64 = AtomicU64::new(0);

/// NativeBridge (a global reference) and its static `long surfaceId(Surface)`, cached on the Java
/// thread that loads the first library: guest threads' FindClass could not see app classes.
static BRIDGE: AtomicPtr<c_void> = AtomicPtr::new(std::ptr::null_mut());
static SURFACE_ID: AtomicPtr<c_void> = AtomicPtr::new(std::ptr::null_mut());

pub fn remember_bridge(env: JEnv, cls: JObj) {
    if !BRIDGE.load(Ordering::Acquire).is_null() {
        return;
    }
    let m = jcall!(env, crate::jni::GET_STATIC_METHOD_ID, fn(JObj, *const u8, *const u8) -> *mut c_void,
        cls, b"surfaceId\0".as_ptr(), b"(Landroid/view/Surface;)J\0".as_ptr());
    if m.is_null() {
        jcall!(env, crate::jni::EXCEPTION_CLEAR, fn() -> ());
        return;
    }
    let g = jcall!(env, crate::jni::NEW_GLOBAL_REF, fn(JObj) -> JObj, cls);
    SURFACE_ID.store(m, Ordering::Release);
    BRIDGE.store(g, Ordering::Release);
}

pub fn size_of(id: i64) -> (i32, i32) {
    SIZES.lock().unwrap().as_ref().and_then(|m| m.get(&id).copied()).unwrap_or((0, 0))
}

pub fn set_size(id: i64, w: i32, h: i32) {
    SIZES.lock().unwrap().get_or_insert_with(HashMap::new).insert(id, (w, h));
}

pub fn post(id: i64, frame: Frame) {
    FRAMES.lock().unwrap().get_or_insert_with(HashMap::new).insert(id, frame);
    SEQ.fetch_add(1, Ordering::Release);
}

/// A guest `ANativeWindow*`.
pub struct Window {
    pub id: i64,
    /// From setBuffersGeometry: 0 means the window's own size / RGBA_8888.
    buf_w: i32,
    buf_h: i32,
    format: i32,
    /// The buffer handed out by ANativeWindow_lock.
    locked: Option<(u64, i32, i32, i32)>,
}

const WINDOW_FORMAT_RGBA_8888: i32 = 1;
const WINDOW_FORMAT_RGBX_8888: i32 = 2;
const WINDOW_FORMAT_RGB_565: i32 = 4;

impl Window {
    pub fn size(&self) -> (i32, i32) {
        let (w, h) = size_of(self.id);
        (if self.buf_w > 0 { self.buf_w } else { w }, if self.buf_h > 0 { self.buf_h } else { h })
    }
}

fn window<'a>(rt: &'a mut Runtime, h: u64) -> Option<&'a mut Window> {
    rt.gl.windows.get_mut(&h)
}

/// The window id of a guest `ANativeWindow*`, for eglCreateWindowSurface.
pub fn id_of(rt: &Runtime, h: u64) -> Option<i64> {
    rt.gl.windows.get(&h).map(|w| w.id)
}

pub fn register(rt: &mut Runtime, cpu: &mut dyn Cpu) -> Result<()> {
    rt.export(cpu, "ANativeWindow_fromSurface", |rt, cpu| {
        let surface = rt.jni.real(cpu.x(1))?;
        let (cls, m) = (BRIDGE.load(Ordering::Acquire), SURFACE_ID.load(Ordering::Acquire));
        if surface.is_null() || cls.is_null() {
            return Ok(0);
        }
        let env = rt.jni.env;
        let args = [surface as u64];
        let id = jcall!(env, crate::jni::CALL_STATIC_METHOD + 6 * 3 + 2, fn(JObj, *mut c_void, *const u64) -> i64,
            cls, m, args.as_ptr());
        if let Some((&h, _)) = rt.gl.windows.iter().find(|(_, w)| w.id == id) {
            return Ok(h);
        }
        let h = rt.heap.alloc(cpu, 64, 16)?;
        cpu.write(h, &[0u8; 64])?;
        rt.gl.windows.insert(h, Window { id, buf_w: 0, buf_h: 0, format: WINDOW_FORMAT_RGBA_8888, locked: None });
        if rt.verbose {
            let (w, h2) = size_of(id);
            eprintln!("[native] ANativeWindow_fromSurface: window {h:#x} = surface {id} ({w}x{h2})");
        }
        Ok(h)
    })?;
    for n in ["ANativeWindow_acquire", "ANativeWindow_release"] {
        rt.export(cpu, n, |_, _| Ok(0))?;
    }
    rt.export(cpu, "ANativeWindow_getWidth", |rt, cpu| Ok(window(rt, cpu.x(0)).map_or(-22i64, |w| w.size().0 as i64) as u64))?;
    rt.export(cpu, "ANativeWindow_getHeight", |rt, cpu| Ok(window(rt, cpu.x(0)).map_or(-22i64, |w| w.size().1 as i64) as u64))?;
    rt.export(cpu, "ANativeWindow_getFormat", |rt, cpu| Ok(window(rt, cpu.x(0)).map_or(-22i64, |w| w.format as i64) as u64))?;
    rt.export(cpu, "ANativeWindow_setBuffersGeometry", |rt, cpu| {
        let (w, h, f) = (cpu.x(1) as i32, cpu.x(2) as i32, cpu.x(3) as i32);
        let Some(win) = window(rt, cpu.x(0)) else { return Ok(-22i64 as u64) };
        win.buf_w = w;
        win.buf_h = h;
        if f != 0 {
            win.format = f;
        }
        Ok(0)
    })?;
    for n in ["ANativeWindow_setBuffersTransform", "ANativeWindow_setBuffersDataSpace", "ANativeWindow_setFrameRate",
        "ANativeWindow_setFrameRateWithChangeStrategy", "ANativeWindow_tryAllocateBuffers", "ANativeWindow_getBuffersDataSpace"]
    {
        rt.export(cpu, n, |_, _| Ok(0))?;
    }
    // (window, ANativeWindow_Buffer* out, ARect* inOutDirtyBounds)
    rt.export(cpu, "ANativeWindow_lock", |rt, cpu| {
        let (h, out) = (cpu.x(0), cpu.x(1));
        let Some(win) = window(rt, h) else { return Ok(-22i64 as u64) };
        let (w, ht) = win.size();
        if w <= 0 || ht <= 0 {
            return Ok(-22i64 as u64);
        }
        let bpp = if win.format == WINDOW_FORMAT_RGB_565 { 2 } else { 4 };
        let format = win.format;
        let len = (w * ht * bpp) as u64;
        let old = win.locked.take();
        let bits = match old {
            Some((p, ow, oh, ob)) if (ow * oh * ob) as u64 >= len => p,
            Some((p, ..)) => {
                rt.heap.free(p)?;
                rt.heap.alloc(cpu, len, 64)?
            }
            None => rt.heap.alloc(cpu, len, 64)?,
        };
        window(rt, h).unwrap().locked = Some((bits, w, ht, bpp));
        let mut b = [0u8; 48];
        b[0..4].copy_from_slice(&w.to_le_bytes());
        b[4..8].copy_from_slice(&ht.to_le_bytes());
        b[8..12].copy_from_slice(&w.to_le_bytes()); // stride, in pixels
        b[12..16].copy_from_slice(&format.to_le_bytes());
        b[16..24].copy_from_slice(&bits.to_le_bytes());
        cpu.write(out, &b)?;
        Ok(0)
    })?;
    rt.export(cpu, "ANativeWindow_unlockAndPost", |rt, cpu| {
        let Some(win) = window(rt, cpu.x(0)) else { return Ok(-22i64 as u64) };
        let Some((bits, w, h, bpp)) = win.locked else { return Ok(-22i64 as u64) };
        let id = win.id;
        let raw = cpu.read_vec(bits, (w * h * bpp) as usize)?;
        let pixels = if bpp == 2 {
            raw.chunks_exact(2)
                .map(|c| {
                    let v = u16::from_le_bytes([c[0], c[1]]) as i32;
                    let (r, g, b) = ((v >> 11) & 31, (v >> 5) & 63, v & 31);
                    (0xff << 24) | ((r * 255 / 31) << 16) | ((g * 255 / 63) << 8) | (b * 255 / 31)
                })
                .collect()
        } else {
            rgba_to_argb(&raw, w as usize, h as usize, false)
        };
        post(id, Frame { w, h, pixels });
        Ok(0)
    })?;
    let _ = WINDOW_FORMAT_RGBX_8888;
    Ok(())
}

/// RGBA bytes to opaque ARGB ints; `flip` turns GL's bottom-up rows the right way round.
pub fn rgba_to_argb(raw: &[u8], w: usize, h: usize, flip: bool) -> Vec<i32> {
    let mut out = vec![0i32; w * h];
    for y in 0..h {
        let src = &raw[(if flip { h - 1 - y } else { y }) * w * 4..][..w * 4];
        let dst = &mut out[y * w..][..w];
        for (d, s) in dst.iter_mut().zip(src.chunks_exact(4)) {
            *d = (0xff << 24) | ((s[0] as i32) << 16) | ((s[1] as i32) << 8) | s[2] as i32;
        }
    }
    out
}
