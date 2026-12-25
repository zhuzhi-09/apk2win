# inotify in the Ubuntu of regress.ps1. Prints a line for each check, and at the end that all is well.
import ctypes as C, os, struct, select, time, sys, shutil, subprocess, fcntl
L = C.CDLL(None, use_errno=True)
N = dict(MODIFY=2, ATTRIB=4, CLOSE_WRITE=8, MOVED_FROM=0x40, MOVED_TO=0x80, CREATE=0x100, DELETE=0x200, DELETE_SELF=0x400, MOVE_SELF=0x800, IGNORED=0x8000, ISDIR=0x40000000)
ALL = 0xFFF; fails = 0
def names(m): return '|'.join(k for k, v in N.items() if m & v)
def init(fl=0o4000): return L.inotify_init1(fl)
def add(fd, p, m=ALL):
    r = L.inotify_add_watch(fd, p.encode(), C.c_uint32(m)); return r if r >= 0 else -C.get_errno()
def take(fd, secs=0.5):
    out = []; end = time.time() + secs
    while (left := end - time.time()) > 0:
        if not select.select([fd], [], [], left)[0]: break
        d = os.read(fd, 65536); at = 0
        while at < len(d):
            wd, m, ck, n = struct.unpack_from('iIII', d, at); out.append((wd, names(m), d[at + 16:at + 16 + n].rstrip(b'\0').decode(), ck)); at += 16 + n
    return out
def check(what, ok, got=''):
    global fails
    print('[PASS]' if ok else '[FAIL]', what, '' if ok else got); fails += not ok
def has(ev, *want): # in this order, others may be between
    i = iter([(e[1], e[2]) for e in ev]); return all(w in i for w in want)
T = '/tmp/ino'; shutil.rmtree(T, ignore_errors=True); os.makedirs(T + '/d/sub')
open(T + '/d/old', 'w').write('x')
fd = init(); check('init', fd >= 0, C.get_errno())
w = add(fd, T + '/d'); check('add', w > 0, w)
check('nothing from before', take(fd, 0.3) == [], 'events')
open(T + '/d/a', 'w').write('hello'); e = take(fd); check('create and write', has(e, ('CREATE', 'a'), ('MODIFY', 'a'), ('CLOSE_WRITE', 'a')), e)
os.rename(T + '/d/a', T + '/d/b'); e = take(fd); check('rename', has(e, ('MOVED_FROM', 'a'), ('MOVED_TO', 'b')) and len({x[3] for x in e if 'MOVED' in x[1]}) == 1 and e[0][3], e)
os.rename(T + '/d/b', T + '/out'); e = take(fd); check('moved away', has(e, ('MOVED_FROM', 'b')) and not any('MOVED_TO' in x[1] for x in e), e)
os.unlink(T + '/d/old'); e = take(fd); check('delete', has(e, ('DELETE', 'old')), e)
os.mkdir(T + '/d/n'); os.rmdir(T + '/d/n'); e = take(fd); check('directories', has(e, ('CREATE|ISDIR', 'n'), ('DELETE|ISDIR', 'n')), e)
open(T + '/d/sub/deep', 'w').close(); e = take(fd); check('nothing from below', e == [], e)
open(T + '/d/a:b \u4e2d\u6587', 'w').close(); e = take(fd); check('names', has(e, ('CREATE', 'a:b \u4e2d\u6587')), e)
subprocess.run(['sh', '-c', 'echo hi > ' + T + '/d/other']); e = take(fd); check('by another process', has(e, ('CREATE', 'other'), ('MODIFY', 'other')), e)
f = init(); w1 = add(f, T + '/d/other'); check('a file', w1 > 0, w1)
open(T + '/d/other', 'a').write('more'); e = take(f); check('its change has no name', has(e, ('MODIFY', '')), e)
os.unlink(T + '/d/other'); e = take(f); check('its end', has(e, ('ATTRIB', ''), ('DELETE_SELF', ''), ('IGNORED', '')), e)
g = init(); add(g, T + '/d/sub'); os.rename(T + '/d', T + '/moved'); check('a watched directory can be renamed', os.path.isdir(T + '/moved/sub'))
take(g, 0.3); open(T + '/moved/sub/x', 'w').close(); e = take(g); check('and is still watched', has(e, ('CREATE', 'x')), e)
check('same path, same number', add(g, T + '/moved/sub', 2) == 1 and add(g, T + '/moved/sub', 0x100) == 1)
take(g, .2); open(T + '/moved/sub/x', 'w').write('1'); e = take(g); check('the mask is what was asked for', e == [], e)
check('rm_watch', L.inotify_rm_watch(g, 1) == 0 and take(g, .2)[-1][1] == 'IGNORED' and L.inotify_rm_watch(g, 1) == -1)
check('errors', add(g, T + '/nope') == -2 and add(g, T + '/out', 0x01000002) == -20 and add(g, T, 0) == -22 and add(0, T) == -22, 'errno')
try: os.read(g, 100); check('EAGAIN', False)
except BlockingIOError: check('EAGAIN', True)
p = select.epoll(); h = init(); add(h, T); p.register(h, select.EPOLLIN | select.EPOLLET)
r = []
for i in range(3):
    open(T + '/e%d' % i, 'w').close(); r.append(bool(p.poll(1))); take(h, 0.25)
check('epoll, edges', r == [True] * 3, r)
b = init(0); add(b, T); t0 = time.time(); subprocess.Popen(['sh', '-c', 'sleep 0.3; : > ' + T + '/late']); d = os.read(b, 4096); check('a read that waits', b'late' in d and 0.1 < time.time() - t0 < 3, d)
q = init(); add(q, T); pid = os.fork()
if not pid:
    open(T + '/child', 'w').close(); select.select([q], [], [], 0.1); open(T + '/child2', 'w').close(); os._exit(0 if any(x[2] == 'child2' for x in take(q)) else 1)
s = os.waitpid(pid, 0)[1]; e = take(q); check('after fork, in both', s == 0 and has(e, ('CREATE', 'child')), (s, e))
q = init(); add(q, T, 0x100); [open(T + '/m%d' % i, 'w').close() for i in range(300)]; e = take(q, 1); check('300 files', len(e) == 300, len(e))
n = array = C.c_int(); open(T + '/z', 'w').close(); time.sleep(.3); L.ioctl(q, 0x541B, C.byref(n)); check('FIONREAD', n.value == 32, n.value)
shutil.rmtree(T); print('ALL INOTIFY TESTS PASSED' if not fails else 'FAILED %d' % fails)
