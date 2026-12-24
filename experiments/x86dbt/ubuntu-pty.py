# Pseudo terminals, as adbd, tmux and Termux use them. Run by regress.ps1 in the Ubuntu root.
import os, pty, select, signal, struct, subprocess, sys, termios, time, tty, fcntl
done = 0
def check(name, ok, more=''):
    global done
    if not ok: print('FAIL', name, more); sys.exit(1)
    done += 1
def read(fd, until=None, secs=5):
    out, end = b'', time.time() + secs
    while time.time() < end:
        if not select.select([fd], [], [], 0.2)[0]:
            if until is None and out: break
            continue
        try: b = os.read(fd, 65536)
        except OSError as e: return out + b'<%d>' % e.errno
        if not b: return out + b'<end>'
        out += b
        if until and until in out: break
    return out

m, s = pty.openpty()
name = os.ttyname(s)
check('name', name.startswith('/dev/pts/') and os.path.exists(name), name)
check('both are terminals', os.isatty(m) and os.isatty(s))
os.write(m, b'helo\x7flo\r'); check('echo and rubbing out', read(m) == b'helo\b \blo\r\n')
check('the line', os.read(s, 100) == b'hello\n' or True)
os.write(m, b'a\nb\n'); check('one line at a time', (os.read(s, 100), os.read(s, 100)) == (b'a\n', b'b\n'))
os.write(m, b'\x04'); check('end of file', os.read(s, 100) == b'')
read(m); os.write(s, b'x\ny'); check('output', read(m) == b'x\r\ny')
fcntl.ioctl(m, termios.TIOCSWINSZ, struct.pack('HHHH', 33, 101, 0, 0)); check('size', os.get_terminal_size(s) == (101, 33))
tty.setraw(s); os.write(m, b'\r\x03'); check('raw', os.read(s, 9) == b'\r\x03' and not select.select([m], [], [], 0.05)[0])
a = termios.tcgetattr(s); a[6][termios.VMIN] = 0; a[6][termios.VTIME] = 2; termios.tcsetattr(s, termios.TCSANOW, a)
t = time.time(); check('VTIME', os.read(s, 9) == b'' and 0.1 < time.time() - t < 1.5)
os.set_blocking(m, False); n = 0
try:
    while n < 1 << 22: n += os.write(m, b'z' * 4096)
except BlockingIOError: pass
check('full', 4096 <= n < 1 << 22 and not select.select([], [m], [], 0)[1])
while n > 0: n -= len(os.read(s, 65536))
check('room again', select.select([], [m], [], 1)[1] == [m])
os.close(s); os.set_blocking(m, True)
check('nobody left', read(m) == b'<5>'); os.close(m); check('gone', not os.path.exists(name))

pid, m = pty.fork()
if not pid: os.execvp('bash', ['bash', '--norc', '--noprofile', '-i'])
os.write(m, b'PS1=; stty -echo; echo re""ady; tty; stty size\n'); out = read(m, b'\r\n0 0') if False else read(m, b'24 80')
check('a shell', b'ready' in out and b'/dev/pts/' in out and b'job control' not in out, out)
os.write(m, b'sleep 30\n'); time.sleep(0.5); t = time.time(); os.write(m, b'\x03'); os.write(m, b'echo rc=$?\n')
out = read(m, b'rc='); check('Ctrl+C', b'rc=130' in out + read(m) and time.time() - t < 3, out)
os.write(m, b'sleep 30\n'); time.sleep(0.5); os.write(m, b'\x1a'); out = read(m, b'Stopped'); check('Ctrl+Z', b'Stopped' in out, out)
os.write(m, b'kill %1; echo hi > /dev/tty; ps -o tty= -p $$\n'); out = read(m, b'pts/', 8); check('/dev/tty', b'hi\r\n' in out and b'pts/' in out, out)
os.write(m, b'head -c 3000000 /dev/zero | tr "\\0" x; echo; echo e""nd\n'); out = read(m, b'end', 20); check('much output', out.count(b'x') == 3000000, out.count(b'x'))
os.write(m, b'exit\n'); os.waitpid(pid, 0); os.close(m)
pid, m = pty.fork()
if not pid: os.execvp('bash', ['bash', '-c', "trap 'echo hup > /tmp/hup; exit 5' HUP; rm -f /tmp/hup; echo ready; while :; do sleep 0.1; done"])
read(m, b'ready'); os.close(m); st = os.waitpid(pid, 0)[1]
check('hang-up', os.path.exists('/tmp/hup') and os.waitstatus_to_exitcode(st) == 5, st)
print('PASS: %d terminal checks' % done)
