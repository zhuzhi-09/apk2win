//! The pseudo-terminal behind `/dev/ptmx`.
//!
//! Termux reads its terminal on the Java side: `JNI.createSubprocess` gives back an `int`, which
//! `TerminalSession` wraps with `FileDescriptor#fd` and then hands to `FileInputStream`. That
//! number therefore has to be a real C runtime descriptor — a runtime-only id would make the
//! reader thread read whichever host descriptor happens to own that slot. So the descriptor here
//! is the client end of a duplex named pipe, and the runtime pumps the server end.
//!
//! This is the device layer only. Nothing is forked into it yet, so the pump answers like a shell
//! that has nothing to run: it prints a prompt and echoes what is typed.

use std::ffi::c_void;
use std::io;
use std::sync::atomic::{AtomicUsize, Ordering};
use std::thread;
use std::time::Duration;

const PIPE_ACCESS_DUPLEX: u32 = 0x0000_0003;
const GENERIC_READ: u32 = 0x8000_0000;
const GENERIC_WRITE: u32 = 0x4000_0000;
const OPEN_EXISTING: u32 = 3;
const _O_RDWR: i32 = 2;

#[link(name = "kernel32")]
extern "system" {
    fn CreateNamedPipeW(name: *const u16, open_mode: u32, pipe_mode: u32, max_instances: u32,
                        out_size: u32, in_size: u32, timeout: u32, sa: *mut c_void) -> *mut c_void;
    fn ConnectNamedPipe(pipe: *mut c_void, overlapped: *mut c_void) -> i32;
    fn CreateFileW(name: *const u16, access: u32, share: u32, sa: *mut c_void,
                   disposition: u32, flags: u32, template: *mut c_void) -> *mut c_void;
    fn ReadFile(handle: *mut c_void, buf: *mut u8, len: u32, read: *mut u32,
                overlapped: *mut c_void) -> i32;
    fn WriteFile(handle: *mut c_void, buf: *const u8, len: u32, written: *mut u32,
                 overlapped: *mut c_void) -> i32;
    fn PeekNamedPipe(handle: *mut c_void, buf: *mut u8, len: u32, read: *mut u32,
                     available: *mut u32, left: *mut u32) -> i32;
    fn CloseHandle(handle: *mut c_void) -> i32;
}

#[link(name = "ucrt")]
extern "C" {
    fn _open_osfhandle(osfhandle: isize, flags: i32) -> i32;
}

/// Owns the server end of the pipe; closing it is what tells the Java reader the terminal ended.
struct Handle(*mut c_void);
unsafe impl Send for Handle {}
impl Drop for Handle {
    fn drop(&mut self) {
        unsafe { CloseHandle(self.0) };
    }
}

/// Opens the terminal device and returns the descriptor the guest (and the JVM) will use.
pub fn open_pty() -> io::Result<i32> {
    static COUNTER: AtomicUsize = AtomicUsize::new(0);
    let serial = COUNTER.fetch_add(1, Ordering::Relaxed);
    let name = format!("\\\\.\\pipe\\apk2win-pty-{}-{serial}", std::process::id());
    let wide: Vec<u16> = name.encode_utf16().chain(std::iter::once(0)).collect();

    let server = unsafe {
        CreateNamedPipeW(wide.as_ptr(), PIPE_ACCESS_DUPLEX, 0, 1, 8192, 8192, 0, std::ptr::null_mut())
    };
    if server.is_null() {
        return Err(io::Error::last_os_error());
    }
    let client = unsafe {
        CreateFileW(wide.as_ptr(), GENERIC_READ | GENERIC_WRITE, 0, std::ptr::null_mut(),
                    OPEN_EXISTING, 0, std::ptr::null_mut())
    };
    if client.is_null() {
        unsafe { CloseHandle(server) };
        return Err(io::Error::last_os_error());
    }
    // The client connected before this call, so it reports ERROR_PIPE_CONNECTED; that is success.
    unsafe { ConnectNamedPipe(server, std::ptr::null_mut()) };

    let fd = unsafe { _open_osfhandle(client as isize, _O_RDWR) };
    if fd < 0 {
        // The CRT refused ownership, so the handle is still ours to close.
        unsafe { CloseHandle(client) };
        unsafe { CloseHandle(server) };
        return Err(io::Error::other("could not register the terminal descriptor"));
    }

    let server = Handle(server);
    if std::env::var_os("APK2WIN_NATIVE_TRACE").is_some() {
        eprintln!("[pty] /dev/ptmx -> fd {fd}");
    }
    thread::Builder::new()
        .name("apk2win-pty".into())
        .spawn(move || pump(server))
        .map_err(|e| io::Error::other(e.to_string()))?;
    Ok(fd)
}

/// Moves bytes between the pipe and the terminal model. The model is deliberately thin here: a
/// prompt, echo, and backspace handling. Anything that needs a shell waits for guest processes.
fn pump(server: Handle) {
    let trace = std::env::var_os("APK2WIN_NATIVE_TRACE").is_some();
    let mut out: Vec<u8> = Vec::new();
    out.extend_from_slice(b"\x1b[0;32mWelcome to Termux!\x1b[0m\r\n\r\n$ ");
    let mut line = String::new();
    loop {
        if !out.is_empty() {
            let mut written = 0u32;
            if unsafe { WriteFile(server.0, out.as_ptr(), out.len() as u32, &mut written, std::ptr::null_mut()) } == 0 {
                if trace {
                    eprintln!("[pty] write failed: {}", io::Error::last_os_error());
                }
                return;
            }
            if trace {
                eprintln!("[pty] wrote {written} bytes to the terminal reader");
            }
            out.drain(..written as usize);
        }

        let mut available = 0u32;
        if unsafe { PeekNamedPipe(server.0, std::ptr::null_mut(), 0, std::ptr::null_mut(), &mut available, std::ptr::null_mut()) } == 0 {
            return;
        }
        if available > 0 {
            let mut buf = vec![0u8; available.min(4096) as usize];
            let mut got = 0u32;
            if unsafe { ReadFile(server.0, buf.as_mut_ptr(), buf.len() as u32, &mut got, std::ptr::null_mut()) } == 0 {
                return;
            }
            buf.truncate(got as usize);
            for &b in &buf {
                match b {
                    0x7f | 0x08 => {
                        if line.pop().is_some() {
                            out.extend_from_slice(b"\x08 \x08");
                        }
                    }
                    b'\r' | b'\n' => {
                        out.extend_from_slice(b"\r\n");
                        let command = std::mem::take(&mut line);
                        reply(command.trim(), &mut out);
                        out.extend_from_slice(b"$ ");
                    }
                    _ => {
                        line.push(b as char);
                        out.push(b);
                    }
                }
            }
        }
        thread::sleep(Duration::from_millis(5));
    }
}

/// The handful of commands a terminal with no forked shell can honestly answer.
fn reply(command: &str, out: &mut Vec<u8>) {
    match command {
        "" => {}
        "clear" => out.extend_from_slice(b"\x1b[2J\x1b[H"),
        "exit" | "logout" => out.extend_from_slice(b"exit\r\n"),
        "help" => out.extend_from_slice(b"no shell is running yet: try help, clear, echo <text>\r\n"),
        _ if command.starts_with("echo ") => {
            out.extend_from_slice(command[5..].as_bytes());
            out.extend_from_slice(b"\r\n");
        }
        _ => {
            out.extend_from_slice(b"bash: ");
            out.extend_from_slice(command.as_bytes());
            out.extend_from_slice(b": command not found (no guest shell is forked yet)\r\n");
        }
    }
}
