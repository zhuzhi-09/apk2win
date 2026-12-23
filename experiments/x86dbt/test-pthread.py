# glibc's own uses of signals to threads: pthread_cancel and set*id in a threaded process.
# Then what Python builds on processes, pipes and shared memory. `test-pthread.py loop N` repeats that.
import asyncio, ctypes, multiprocessing as mp, os, subprocess, sys, threading, time
from multiprocessing import shared_memory
c = ctypes.CDLL(None, use_errno=True)
t = ctypes.c_ulong(); ret = ctypes.c_void_p()
def ok(name, v): print("[PASS]" if v else "[FAIL]", name, flush=True)

def square(x): return x * x
def count(lock, value):
    for _ in range(300):
        with lock: value.value += 1
def produce(q, i):
    for k in range(200): q.put((i, k, "x" * 50))
def poke(name):
    s = shared_memory.SharedMemory(name=name); s.buf[0] = 77; s.close()
def run(target, *lists):
    ps = [mp.Process(target=target, args=a) for a in lists]
    [p.start() for p in ps]
    return ps
def multiprocessing_works():
    with mp.Pool(4) as pool: ok("multiprocessing: Pool", sum(pool.map(square, range(1000))) == 332833500)
    lock, value = mp.Lock(), mp.Value("i", 0, lock=False)
    for p in run(count, *[(lock, value)] * 4): p.join()
    ok("multiprocessing: Lock", value.value == 1200)
    q = mp.Queue(); ps = run(produce, *[(q, i) for i in range(3)])
    got = {q.get(timeout=20) for _ in range(600)}
    for p in ps: p.join()
    ok("multiprocessing: Queue", len(got) == 600)
    s = shared_memory.SharedMemory(create=True, size=100000)
    for p in run(poke, (s.name,)): p.join()
    ok("multiprocessing: SharedMemory", s.buf[0] == 77 and os.listdir("/dev/shm") != [])
    s.close(); s.unlink()
bad = []
def shells(n):
    for _ in range(4):
        r = subprocess.run(["/bin/sh", "-c", f"echo {n}; exit {n}"], capture_output=True)
        if r.returncode != n or r.stdout != b"%d\n" % n: bad.append(n)
async def cats():
    async def one(n):
        p = await asyncio.create_subprocess_exec("/bin/sh", "-c", f"cat; exit {n}", stdin=-1, stdout=-1)
        out, _ = await p.communicate(b"y" * 3000)
        return p.returncode == n and len(out) == 3000
    return await asyncio.gather(*[one(i) for i in range(6)])
def subprocesses_work():
    ths = [threading.Thread(target=shells, args=(i,)) for i in range(8)]
    [x.start() for x in ths]; [x.join() for x in ths]
    ok("subprocess from 8 threads", not bad)
    ok("asyncio subprocesses", all(asyncio.run(cats())))
if sys.argv[1:2] == ["loop"]:
    for _ in range(int(sys.argv[2])): multiprocessing_works(); subprocesses_work()
    sys.exit()
multiprocessing_works()
subprocesses_work()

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
