# glibc's own uses of signals to threads: pthread_cancel and set*id in a threaded process.
import ctypes, os, threading, time
c = ctypes.CDLL(None, use_errno=True)
t = ctypes.c_ulong(); ret = ctypes.c_void_p()
def ok(name, v): print("[PASS]" if v else "[FAIL]", name, flush=True)
for name in ("pause", "getchar"):
    r, w = os.pipe(); os.dup2(r, 0)
    c.pthread_create(ctypes.byref(t), None, ctypes.cast(getattr(c, name), ctypes.c_void_p), None)
    time.sleep(0.1)
    c.pthread_cancel(t); c.pthread_join(t, ctypes.byref(ret))
    ok("pthread_cancel in " + name, ret.value == 2**64 - 1)
stop = threading.Event()
ths = [threading.Thread(target=stop.wait) for _ in range(6)]
[x.start() for x in ths]
t0 = time.time(); os.setgid(1000); os.setuid(1000)
ok("setuid with threads", os.getuid() == 1000 and time.time() - t0 < 3)
stop.set(); [x.join() for x in ths]
print("PTHREAD TESTS DONE", flush=True)
