//! `/dev/wkfb`: zero-virtualization framebuffer & input device backed by a native Win32 window.

use std::collections::{HashMap, VecDeque};
use std::ffi::c_void;
use std::path::PathBuf;
use std::sync::{Arc, Condvar, Mutex};
use std::time::Duration;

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
const IDC_ARROW: usize = 32512;
const GWLP_USERDATA: i32 = -21;
const BI_RGB: u32 = 0;
const DIB_RGB_COLORS: u32 = 0;
const SRCCOPY: u32 = 0x00CC_0020;
const HALFTONE: i32 = 4;

thread_local! {
    static CURRENT_PROCESS: std::cell::Cell<i32> = const { std::cell::Cell::new(0) };
}

/// Record which process the calling (guest) thread belongs to; input reads use it.
pub fn set_current_process(pid: i32) {
    CURRENT_PROCESS.with(|c| c.set(pid));
}

fn current_process() -> i32 {
    CURRENT_PROCESS.with(|c| c.get())
}

pub const EVT_DOWN: u32 = 0;
pub const EVT_MOVE: u32 = 1;
pub const EVT_UP: u32 = 2;
pub const EVT_KEY_DOWN: u32 = 3;
pub const EVT_CLOSE: u32 = 4;

/// Posted to a GPU window whose process exited: its window thread destroys it (without
/// sending EVT_CLOSE back, the process is gone already). WM_APP + 1.
pub(crate) const WM_WK_DESTROY: u32 = 0x8001;
pub const EVT_KEY_UP: u32 = 5;
/// The reader's window is on screen again (the one in front of it went away): redraw.
pub const EVT_RESUME: u32 = 6;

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
struct PaintStruct {
    hdc: *mut c_void,
    erase: i32,
    rc_paint: Rect,
    restore: i32,
    inc_update: i32,
    rgb_reserved: [u8; 32],
}

impl Default for PaintStruct {
    fn default() -> Self {
        Self {
            hdc: std::ptr::null_mut(),
            erase: 0,
            rc_paint: Rect::default(),
            restore: 0,
            inc_update: 0,
            rgb_reserved: [0u8; 32],
        }
    }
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

#[repr(C)]
struct BitmapInfoHeader {
    bi_size: u32,
    bi_width: i32,
    bi_height: i32,
    bi_planes: u16,
    bi_bit_count: u16,
    bi_compression: u32,
    bi_size_image: u32,
    bi_xpels_per_meter: i32,
    bi_ypels_per_meter: i32,
    bi_clr_used: u32,
    bi_clr_important: u32,
}

#[link(name = "kernel32")]
extern "system" {
    fn GetModuleHandleW(module_name: *const u16) -> *mut c_void;
}

#[link(name = "user32")]
extern "system" {
    fn RegisterClassW(wc: *const WndClassW) -> u16;
    fn AdjustWindowRect(rect: *mut Rect, style: u32, menu: i32) -> i32;
    fn SystemParametersInfoW(action: u32, param: u32, pv: *mut c_void, win_ini: u32) -> i32;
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
    fn PostMessageW(hwnd: *mut c_void, msg: u32, wparam: usize, lparam: isize) -> i32;
    fn InvalidateRect(hwnd: *mut c_void, rect: *const Rect, erase: i32) -> i32;
    fn BeginPaint(hwnd: *mut c_void, ps: *mut PaintStruct) -> *mut c_void;
    fn EndPaint(hwnd: *mut c_void, ps: *const PaintStruct) -> i32;
    fn GetClientRect(hwnd: *mut c_void, rect: *mut Rect) -> i32;
    fn SetCapture(hwnd: *mut c_void) -> *mut c_void;
    fn ReleaseCapture() -> i32;
    fn LoadCursorW(instance: *mut c_void, name: *const u16) -> *mut c_void;
    fn SetWindowLongPtrW(hwnd: *mut c_void, index: i32, new_long: isize) -> isize;
    fn GetWindowLongPtrW(hwnd: *mut c_void, index: i32) -> isize;
}

#[link(name = "gdi32")]
extern "system" {
    fn SetStretchBltMode(hdc: *mut c_void, mode: i32) -> i32;
    fn SetDIBitsToDevice(
        hdc: *mut c_void,
        x_dest: i32,
        y_dest: i32,
        w: u32,
        h: u32,
        x_src: i32,
        y_src: i32,
        start_scan: u32,
        c_lines: u32,
        bits: *const c_void,
        bmi: *const BitmapInfoHeader,
        color_use: u32,
    ) -> i32;
    fn StretchDIBits(
        hdc: *mut c_void,
        x_dest: i32,
        y_dest: i32,
        dest_w: i32,
        dest_h: i32,
        x_src: i32,
        y_src: i32,
        src_w: i32,
        src_h: i32,
        bits: *const c_void,
        bmi: *const BitmapInfoHeader,
        usage: u32,
        rop: u32,
    ) -> i32;
}

fn wide(s: &str) -> Vec<u16> {
    s.encode_utf16().chain(std::iter::once(0)).collect()
}

fn encode_event(kind: u32, x: i32, y: i32, code: u32) -> [u8; 16] {
    let mut rec = [0u8; 16];
    rec[0..4].copy_from_slice(&kind.to_le_bytes());
    rec[4..8].copy_from_slice(&x.to_le_bytes());
    rec[8..12].copy_from_slice(&y.to_le_bytes());
    rec[12..16].copy_from_slice(&code.to_le_bytes());
    rec
}

/// One scripted input step of `WKERNEL_FB_AUTOTAP` (testing), run `delay_ms` after the
/// previous one: `x,y,delay` taps; `x1,y1,x2,y2,duration,delay` swipes;
/// `key,<android keycode>,delay` presses a key (4 = BACK).
#[derive(Clone, Copy, Debug, PartialEq)]
enum AutoInput {
    Swipe { x1: i32, y1: i32, x2: i32, y2: i32, duration_ms: u64, delay_ms: u64 },
    Key { code: u32, delay_ms: u64 },
}

fn parse_autotap(raw: &str) -> Vec<AutoInput> {
    let mut out = Vec::new();
    for entry in raw.split(';').map(str::trim).filter(|s| !s.is_empty()) {
        let parts: Vec<&str> = entry.split(',').map(str::trim).collect();
        if parts.len() == 3 && parts[0].eq_ignore_ascii_case("key") {
            if let (Ok(code), Ok(delay_ms)) = (parts[1].parse::<u32>(), parts[2].parse::<u64>()) {
                out.push(AutoInput::Key { code, delay_ms });
            }
            continue;
        }
        let n: Vec<i64> = parts.iter().filter_map(|p| p.parse::<i64>().ok()).collect();
        if n.len() != parts.len() {
            continue;
        }
        match n[..] {
            [x, y, d] => out.push(AutoInput::Swipe {
                x1: x as i32,
                y1: y as i32,
                x2: x as i32,
                y2: y as i32,
                duration_ms: 30,
                delay_ms: d as u64,
            }),
            [x1, y1, x2, y2, dur, d] => out.push(AutoInput::Swipe {
                x1: x1 as i32,
                y1: y1 as i32,
                x2: x2 as i32,
                y2: y2 as i32,
                duration_ms: dur as u64,
                delay_ms: d as u64,
            }),
            _ => {}
        }
    }
    out
}

pub(crate) fn write_bmp(path: &PathBuf, w: u32, h: u32, bgra: &[u8]) {
    let img_bytes = (w as usize) * (h as usize) * 4;
    if bgra.len() < img_bytes {
        return;
    }
    if let Some(dir) = path.parent() {
        if !dir.as_os_str().is_empty() {
            let _ = std::fs::create_dir_all(dir);
        }
    }
    let file_size = 54 + img_bytes;
    let mut out = Vec::with_capacity(file_size);
    // BITMAPFILEHEADER (14 bytes)
    out.extend_from_slice(b"BM");
    out.extend_from_slice(&(file_size as u32).to_le_bytes());
    out.extend_from_slice(&0u16.to_le_bytes());
    out.extend_from_slice(&0u16.to_le_bytes());
    out.extend_from_slice(&54u32.to_le_bytes());
    // BITMAPINFOHEADER (40 bytes), negative height = top-down BGRA
    out.extend_from_slice(&40u32.to_le_bytes());
    out.extend_from_slice(&(w as i32).to_le_bytes());
    out.extend_from_slice(&(-(h as i32)).to_le_bytes());
    out.extend_from_slice(&1u16.to_le_bytes());
    out.extend_from_slice(&32u16.to_le_bytes());
    out.extend_from_slice(&BI_RGB.to_le_bytes());
    out.extend_from_slice(&(img_bytes as u32).to_le_bytes());
    out.extend_from_slice(&2835i32.to_le_bytes());
    out.extend_from_slice(&2835i32.to_le_bytes());
    out.extend_from_slice(&0u32.to_le_bytes());
    out.extend_from_slice(&0u32.to_le_bytes());
    out.extend_from_slice(&bgra[..img_bytes]);
    let tmp = path.with_extension("bmp.tmp");
    if std::fs::write(&tmp, &out).is_ok() {
        let _ = std::fs::rename(&tmp, path);
    } else {
        let _ = std::fs::write(path, &out);
    }
}

struct FbInner {
    pending: Vec<u8>,
    w: u32,
    h: u32,
    bgra: Arc<Vec<u8>>,
    hwnd: usize,
    window_started: bool,
    autotap_started: bool,
    lbutton_down: bool,
}

pub struct FbState {
    inner: Mutex<FbInner>,
    /// Input records with the pid of the process they are for (0: whoever reads first).
    events: Mutex<VecDeque<(i32, [u8; 16])>>,
    events_cv: Condvar,
    /// Which process owns each GPU window (HWND).
    window_owners: Mutex<HashMap<usize, i32>>,
    /// Processes showing a screen window, most recent last: input without a window of its
    /// own (headless runs, scripted input) goes to the last one.
    foreground: Mutex<Vec<i32>>,
    headless: bool,
    dump_path: Option<PathBuf>,
    autotap: Vec<AutoInput>,
    /// `WKERNEL_FB_TRACE=1`: log every frame and every queued input record.
    trace: bool,
}

impl FbState {
    pub fn new() -> Arc<Self> {
        let headless = std::env::var("WKERNEL_FB_HEADLESS").is_ok_and(|v| v == "1");
        let dump_path = std::env::var("WKERNEL_FB_DUMP")
            .ok()
            .filter(|s| !s.is_empty())
            .map(PathBuf::from);
        let autotap = std::env::var("WKERNEL_FB_AUTOTAP")
            .ok()
            .map(|s| parse_autotap(&s))
            .unwrap_or_default();
        let trace = std::env::var("WKERNEL_FB_TRACE").is_ok_and(|v| v == "1");
        Arc::new(Self {
            inner: Mutex::new(FbInner {
                pending: Vec::new(),
                w: 0,
                h: 0,
                bgra: Arc::new(Vec::new()),
                hwnd: 0,
                window_started: false,
                autotap_started: false,
                lbutton_down: false,
            }),
            events: Mutex::new(VecDeque::new()),
            events_cv: Condvar::new(),
            window_owners: Mutex::new(HashMap::new()),
            foreground: Mutex::new(Vec::new()),
            headless,
            dump_path,
            autotap,
            trace,
        })
    }

    pub(crate) fn set_dimensions(&self, w: u32, h: u32) {
        let mut g = self.inner.lock().unwrap();
        g.w = w;
        g.h = h;
    }

    pub(crate) fn set_lbutton_down(&self, down: bool) -> bool {
        let mut g = self.inner.lock().unwrap();
        let prev = g.lbutton_down;
        g.lbutton_down = down;
        prev
    }

    pub(crate) fn is_lbutton_down(&self) -> bool {
        self.inner.lock().unwrap().lbutton_down
    }

    pub(crate) fn start_autotap_if_needed(self: &Arc<Self>) {
        if self.autotap.is_empty() {
            return;
        }
        {
            let mut g = self.inner.lock().unwrap();
            if g.autotap_started {
                return;
            }
            g.autotap_started = true;
        }
        let fb = self.clone();
        let steps = self.autotap.clone();
        std::thread::spawn(move || {
            for step in steps {
                match step {
                    AutoInput::Key { code, delay_ms } => {
                        std::thread::sleep(Duration::from_millis(delay_ms));
                        fb.push_event(EVT_KEY_DOWN, 0, 0, code);
                        std::thread::sleep(Duration::from_millis(30));
                        fb.push_event(EVT_KEY_UP, 0, 0, code);
                    }
                    AutoInput::Swipe { x1, y1, x2, y2, duration_ms, delay_ms } => {
                        std::thread::sleep(Duration::from_millis(delay_ms));
                        fb.push_event(EVT_DOWN, x1, y1, 0);
                        let steps = (duration_ms / 16).max(1);
                        if x1 != x2 || y1 != y2 {
                            for i in 1..=steps {
                                std::thread::sleep(Duration::from_millis(16));
                                let x = x1 + ((x2 - x1) as i64 * i as i64 / steps as i64) as i32;
                                let y = y1 + ((y2 - y1) as i64 * i as i64 / steps as i64) as i32;
                                fb.push_event(EVT_MOVE, x, y, 0);
                            }
                        } else {
                            std::thread::sleep(Duration::from_millis(duration_ms));
                        }
                        fb.push_event(EVT_UP, x2, y2, 0);
                    }
                }
            }
        });
    }

    /// Queue an input record for the foreground process.
    pub fn push_event(&self, kind: u32, x: i32, y: i32, code: u32) {
        let owner = self.foreground.lock().unwrap().last().copied().unwrap_or(0);
        self.push_event_to(owner, kind, x, y, code);
    }

    /// Queue an input record from a GPU window, for the process that owns it.
    pub fn push_window_event(&self, hwnd: usize, kind: u32, x: i32, y: i32, code: u32) {
        let owner = self.window_owners.lock().unwrap().get(&hwnd).copied();
        match owner {
            Some(pid) => self.push_event_to(pid, kind, x, y, code),
            None => self.push_event(kind, x, y, code),
        }
    }

    fn push_event_to(&self, owner: i32, kind: u32, x: i32, y: i32, code: u32) {
        if self.trace {
            eprintln!("[wkfb] event kind={kind} x={x} y={y} code={code} for pid {owner}");
        }
        let mut q = self.events.lock().unwrap();
        q.push_back((owner, encode_event(kind, x, y, code)));
        self.events_cv.notify_all();
    }

    pub(crate) fn set_window_owner(&self, hwnd: usize, pid: i32) {
        self.window_owners.lock().unwrap().insert(hwnd, pid);
    }

    /// `pid` now shows a screen window: it gets input that has no window of its own.
    pub(crate) fn set_foreground(&self, pid: i32) {
        let mut f = self.foreground.lock().unwrap();
        f.retain(|&p| p != pid);
        f.push(pid);
    }

    /// Whether `pid`'s frames are the ones on screen (or nobody has claimed it).
    pub(crate) fn is_foreground(&self, pid: i32) -> bool {
        self.foreground.lock().unwrap().last().is_none_or(|&p| p == pid)
    }

    pub(crate) fn process_exited(&self, pid: i32) {
        let uncovered = {
            let mut f = self.foreground.lock().unwrap();
            let was_top = f.last() == Some(&pid);
            f.retain(|&p| p != pid);
            if was_top { f.last().copied() } else { None }
        };
        // Its GPU windows go with it. Left on screen they would show its last frame, and
        // a click on one (no owner any more) would reach whatever process is in front.
        let windows: Vec<usize> = {
            let mut owners = self.window_owners.lock().unwrap();
            let mine = owners.iter().filter(|(_, p)| **p == pid).map(|(h, _)| *h).collect();
            owners.retain(|_, p| *p != pid);
            mine
        };
        for hwnd in windows {
            unsafe { PostMessageW(hwnd as *mut c_void, WM_WK_DESTROY, 0, 0) };
        }
        {
            let mut q = self.events.lock().unwrap();
            q.retain(|(owner, _)| *owner != pid);
        }
        if let Some(next) = uncovered {
            self.push_event_to(next, EVT_RESUME, 0, 0, 0);
        }
        self.events_cv.notify_all();
    }

    fn readable_by(owner: i32, reader: i32) -> bool {
        owner == 0 || reader == 0 || owner == reader
    }

    pub fn wake_all(&self) {
        self.events_cv.notify_all();
    }

    pub fn has_events(&self) -> bool {
        let reader = current_process();
        self.events.lock().unwrap().iter().any(|(o, _)| Self::readable_by(*o, reader))
    }

    pub fn read(&self, nonblock: bool, buf: &mut [u8]) -> Result<usize, i64> {
        self.read_interruptible(nonblock, buf, &|| false)
    }

    pub fn read_interruptible(
        &self,
        nonblock: bool,
        buf: &mut [u8],
        should_wake: &dyn Fn() -> bool,
    ) -> Result<usize, i64> {
        if buf.len() < 16 {
            return Err(-22);
        }
        let reader = current_process();
        let mut q = self.events.lock().unwrap();
        while !q.iter().any(|(o, _)| Self::readable_by(*o, reader)) {
            if nonblock {
                return Err(-11);
            }
            if should_wake() {
                return Err(-4);
            }
            let (ng, _) = self
                .events_cv
                .wait_timeout(q, Duration::from_millis(20))
                .unwrap();
            q = ng;
        }
        let max_recs = buf.len() / 16;
        let mut written = 0usize;
        let mut i = 0;
        while i < q.len() && written / 16 < max_recs {
            if Self::readable_by(q[i].0, reader) {
                let (_, rec) = q.remove(i).unwrap();
                buf[written..written + 16].copy_from_slice(&rec);
                written += 16;
            } else {
                i += 1;
            }
        }
        Ok(written)
    }

    pub fn write(self: &Arc<Self>, data: &[u8]) -> Result<usize, i64> {
        let mut completed: Option<(u32, u32, Arc<Vec<u8>>)> = None;
        let mut spawn_win: Option<(u32, u32)> = None;
        let mut hwnd_to_invalidate: usize = 0;

        {
            let mut g = self.inner.lock().unwrap();
            g.pending.extend_from_slice(data);
            loop {
                if g.pending.len() >= 4 && &g.pending[0..4] != b"WKFB" {
                    g.pending.clear();
                    return Err(-22);
                }
                if g.pending.len() < 16 {
                    break;
                }
                let w = u32::from_le_bytes(g.pending[4..8].try_into().unwrap());
                let h = u32::from_le_bytes(g.pending[8..12].try_into().unwrap());
                let fmt = u32::from_le_bytes(g.pending[12..16].try_into().unwrap());
                if fmt != 1 || w == 0 || h == 0 || w > 8192 || h > 8192 {
                    g.pending.clear();
                    return Err(-22);
                }
                let pix_bytes = (w as usize) * (h as usize) * 4;
                let total = 16 + pix_bytes;
                if g.pending.len() < total {
                    break;
                }
                let mut bgra = vec![0u8; pix_bytes];
                for (src, dst) in g.pending[16..total]
                    .chunks_exact(4)
                    .zip(bgra.chunks_exact_mut(4))
                {
                    dst[0] = src[2];
                    dst[1] = src[1];
                    dst[2] = src[0];
                    dst[3] = src[3];
                }
                let bgra = Arc::new(bgra);
                g.pending.drain(..total);
                g.w = w;
                g.h = h;
                if self.dump_path.is_some() {
                    completed = Some((w, h, Arc::clone(&bgra)));
                }
                g.bgra = bgra;
                if !self.headless {
                    if !g.window_started {
                        g.window_started = true;
                        spawn_win = Some((w, h));
                    } else if g.hwnd != 0 {
                        hwnd_to_invalidate = g.hwnd;
                    }
                }
            }
        }

        if self.trace {
            let g = self.inner.lock().unwrap();
            eprintln!(
                "[wkfb] write {} bytes -> frame {}x{} (pending {})",
                data.len(),
                g.w,
                g.h,
                g.pending.len()
            );
        }
        if let (Some(path), Some((w, h, bgra))) = (&self.dump_path, completed) {
            write_bmp(path, w, h, &bgra);
        }
        if let Some((w, h)) = spawn_win {
            self.spawn_window_thread(w, h);
        } else if hwnd_to_invalidate != 0 {
            unsafe {
                InvalidateRect(hwnd_to_invalidate as *mut c_void, std::ptr::null(), 0);
            }
        }
        self.start_autotap_if_needed();
        Ok(data.len())
    }

    pub(crate) fn scale_client_coords(&self, hwnd: *mut c_void, lparam: isize) -> (i32, i32) {
        let cx = (lparam & 0xffff) as i16 as i32;
        let cy = ((lparam >> 16) & 0xffff) as i16 as i32;
        let mut rc = Rect::default();
        unsafe { GetClientRect(hwnd, &mut rc) };
        let cw = (rc.right - rc.left).max(1);
        let ch = (rc.bottom - rc.top).max(1);
        let g = self.inner.lock().unwrap();
        let fw = g.w.max(1) as i32;
        let fh = g.h.max(1) as i32;
        let gx = (cx * fw) / cw;
        let gy = (cy * fh) / ch;
        (gx.clamp(0, fw - 1), gy.clamp(0, fh - 1))
    }

    fn spawn_window_thread(self: &Arc<Self>, w: u32, h: u32) {
        let fb = self.clone();
        std::thread::spawn(move || unsafe {
            let class_name = wide("WkernelFbWindowClass");
            let title = wide("wkernel - Android");
            let h_instance = GetModuleHandleW(std::ptr::null());
            let wc = WndClassW {
                style: 0,
                lpfn_wnd_proc: wnd_proc,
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
                right: w as i32,
                bottom: h as i32,
            };
            AdjustWindowRect(&mut rc, style, 0);
            let (win_x, win_y, win_w, win_h) = fitted_window_rect(w as i32, h as i32, style);
            let raw_fb = Arc::into_raw(fb.clone()) as *mut c_void;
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
            if hwnd.is_null() {
                drop(Arc::from_raw(raw_fb as *const FbState));
                return;
            }
            fb.inner.lock().unwrap().hwnd = hwnd as usize;
            InvalidateRect(hwnd, std::ptr::null(), 0);

            let mut msg = Msg::default();
            while GetMessageW(&mut msg, std::ptr::null_mut(), 0, 0) > 0 {
                TranslateMessage(&msg);
                DispatchMessageW(&msg);
            }
        });
    }
}

unsafe extern "system" fn wnd_proc(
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
    let ptr = GetWindowLongPtrW(hwnd, GWLP_USERDATA) as *const FbState;
    if ptr.is_null() {
        return DefWindowProcW(hwnd, msg, wparam, lparam);
    }
    let fb = &*ptr;
    match msg {
        WM_PAINT => {
            let mut ps = PaintStruct::default();
            let hdc = BeginPaint(hwnd, &mut ps);
            let mut rc = Rect::default();
            GetClientRect(hwnd, &mut rc);
            let dst_w = (rc.right - rc.left).max(1);
            let dst_h = (rc.bottom - rc.top).max(1);
            let (fw, fh, bgra) = {
                let g = fb.inner.lock().unwrap();
                (g.w, g.h, Arc::clone(&g.bgra))
            };
            if fw > 0 && fh > 0 && bgra.len() >= (fw as usize) * (fh as usize) * 4 {
                let bmi = BitmapInfoHeader {
                    bi_size: std::mem::size_of::<BitmapInfoHeader>() as u32,
                    bi_width: fw as i32,
                    bi_height: -(fh as i32),
                    bi_planes: 1,
                    bi_bit_count: 32,
                    bi_compression: BI_RGB,
                    bi_size_image: (fw * fh * 4),
                    bi_xpels_per_meter: 0,
                    bi_ypels_per_meter: 0,
                    bi_clr_used: 0,
                    bi_clr_important: 0,
                };
                if dst_w == fw as i32 && dst_h == fh as i32 {
                    SetDIBitsToDevice(
                        hdc,
                        0,
                        0,
                        fw,
                        fh,
                        0,
                        0,
                        0,
                        fh,
                        bgra.as_ptr() as *const c_void,
                        &bmi,
                        DIB_RGB_COLORS,
                    );
                } else {
                    SetStretchBltMode(hdc, HALFTONE);
                    StretchDIBits(
                        hdc,
                        0,
                        0,
                        dst_w,
                        dst_h,
                        0,
                        0,
                        fw as i32,
                        fh as i32,
                        bgra.as_ptr() as *const c_void,
                        &bmi,
                        DIB_RGB_COLORS,
                        SRCCOPY,
                    );
                }
            }
            EndPaint(hwnd, &ps);
            0
        }
        WM_LBUTTONDOWN => {
            SetCapture(hwnd);
            fb.inner.lock().unwrap().lbutton_down = true;
            let (x, y) = fb.scale_client_coords(hwnd, lparam);
            fb.push_event(EVT_DOWN, x, y, 0);
            0
        }
        WM_MOUSEMOVE => {
            let down = fb.inner.lock().unwrap().lbutton_down;
            if down {
                let (x, y) = fb.scale_client_coords(hwnd, lparam);
                fb.push_event(EVT_MOVE, x, y, 0);
            }
            0
        }
        WM_LBUTTONUP => {
            let was_down = {
                let mut g = fb.inner.lock().unwrap();
                let d = g.lbutton_down;
                g.lbutton_down = false;
                d
            };
            if was_down {
                ReleaseCapture();
                let (x, y) = fb.scale_client_coords(hwnd, lparam);
                fb.push_event(EVT_UP, x, y, 0);
            }
            0
        }
        WM_CLOSE => {
            fb.push_event(EVT_CLOSE, 0, 0, 0);
            DestroyWindow(hwnd);
            0
        }
        WM_DESTROY => {
            {
                // Allow a later frame to open a fresh window after this one closed.
                let mut g = fb.inner.lock().unwrap();
                g.hwnd = 0;
                g.window_started = false;
            }
            SetWindowLongPtrW(hwnd, GWLP_USERDATA, 0);
            drop(Arc::from_raw(ptr));
            PostQuitMessage(0);
            0
        }
        _ => DefWindowProcW(hwnd, msg, wparam, lparam),
    }
}


/// Outer window rectangle (x, y, width, height) for a `w`x`h` guest screen: the client
/// area keeps the guest aspect ratio but is scaled down to fit the desktop work area (a
/// 960-pixel-tall guest does not fit a laptop screen with title bar and taskbar), and the
/// window is centred horizontally at the top of the work area. Painting and touch input
/// scale between client and guest coordinates.
pub(crate) fn fitted_window_rect(w: i32, h: i32, style: u32) -> (i32, i32, i32, i32) {
    const SPI_GETWORKAREA: u32 = 0x0030;
    const CW_USEDEFAULT: i32 = 0x8000_0000u32 as i32;
    let (w, h) = (w.max(1), h.max(1));
    let outer = |cw: i32, ch: i32| {
        let mut rc = Rect { left: 0, top: 0, right: cw, bottom: ch };
        unsafe { AdjustWindowRect(&mut rc, style, 0) };
        (rc.right - rc.left, rc.bottom - rc.top)
    };
    let (ow, oh) = outer(w, h);
    let mut work = Rect::default();
    let ok = unsafe { SystemParametersInfoW(SPI_GETWORKAREA, 0, &mut work as *mut Rect as *mut c_void, 0) } != 0;
    if !ok {
        return (CW_USEDEFAULT, CW_USEDEFAULT, ow, oh);
    }
    let (ww, wh) = (work.right - work.left, work.bottom - work.top);
    let (fw, fh) = (ow - w, oh - h); // frame and title bar
    // A little room around it.
    let sx = (ww - fw) as f64 * 0.97 / w as f64;
    let sy = (wh - fh) as f64 * 0.97 / h as f64;
    let s = sx.min(sy).min(1.0);
    let (rw, rh) = if s > 0.0 && s < 1.0 {
        outer(((w as f64 * s) as i32).max(1), ((h as f64 * s) as i32).max(1))
    } else {
        (ow, oh)
    };
    let x = work.left + ((ww - rw) / 2).max(0);
    let y = work.top + ((wh - rh) / 2).max(0);
    (x, y, rw, rh)
}
