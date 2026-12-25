# The network modes "nat" and "bridge", see linux_box.inc. Run in Ubuntu by regress.ps1; Windows is the other side.
# test-box.py <nat|bridge> <address of this one> <port that Windows listens on> <address of Windows>
import socket, sys, threading
mode, me, port, host = sys.argv[1], sys.argv[2], int(sys.argv[3]), sys.argv[4]
bad = 0
def check(what, ok):
    global bad
    bad += not ok
    print("[%s] %s" % ("PASS" if ok else "FAIL", what), flush=True)
def fails(f):
    try: f(); return False
    except OSError: return True
def tcp(at, p, fam=socket.AF_INET):
    s = socket.socket(fam, socket.SOCK_STREAM); s.settimeout(5); s.connect((at, p)); return s
def server(at, p, fam=socket.AF_INET):
    s = socket.socket(fam, socket.SOCK_STREAM); s.setsockopt(socket.SOL_SOCKET, socket.SO_REUSEADDR, 1); s.bind((at, p)); s.listen(5); s.settimeout(20); return s

a = server("0.0.0.0", port) # the same port that Windows has
check("the port of Windows is free here", a.getsockname() == ("0.0.0.0", port))
c = tcp("127.0.0.1", port); s, who = a.accept()
check("loopback finds the wildcard address", s.recv(0) == b"" and who[1] == c.getsockname()[1])
if mode == "nat": check("and comes from there", who[0] == "127.0.0.1")
c.sendall(b"abc"); check("data", s.recv(9) == b"abc")
c = tcp(me, port); s, who = a.accept(); check("by its own address", c.getpeername() == (me, port) and s.getsockname()[0] == me)
check("taken twice", fails(lambda: server("0.0.0.0", port)))
b = server("127.0.0.1", 0); q = b.getsockname()
check("a port of its choice on loopback", q[0] == "127.0.0.1" and q[1])
c = tcp(*q); s, who = b.accept(); check("loopback", who == c.getsockname() and who[0] == "127.0.0.1" and c.getpeername() == q)
check("not by the other address", fails(lambda: tcp(me, q[1])))
b = server("", 0); q = b.getsockname()[1]
tcp("127.0.0.1", q).close(); b.accept(); check("a port of its choice, any address", q > 0)
b = server("::", 0, socket.AF_INET6); q = b.getsockname()
check("IPv6 wildcard", q[0] == "::" and q[1])
c = tcp("::1", q[1], socket.AF_INET6); s, who = b.accept(); check("::1", bool(who[1]))
c = tcp("127.0.0.1", q[1]); s, who = b.accept(); check("127.0.0.1 to an IPv6 socket", who[0].startswith("::ffff:"))
check("nobody there", fails(lambda: tcp("127.0.0.1", port + 1)))

u = socket.socket(socket.AF_INET, socket.SOCK_DGRAM); u.bind(("0.0.0.0", port)); u.settimeout(5)
v = socket.socket(socket.AF_INET, socket.SOCK_DGRAM); v.settimeout(5); v.bind(("127.0.0.1", 0))
v.sendto(b"one", ("127.0.0.1", port)); d, who = u.recvfrom(9)
check("datagram on loopback", d == b"one" and who == v.getsockname() and u.getsockname() == ("0.0.0.0", port))
u.sendto(b"two", who); d, who = v.recvfrom(9); check("and its answer", d == b"two" and who == ("127.0.0.1", port))
check("datagram port taken", fails(lambda: socket.socket(socket.AF_INET, socket.SOCK_DGRAM).bind(("0.0.0.0", port))))
v.sendto(b"x", ("127.0.0.1", port + 1)); check("a datagram to nobody", True)

c = tcp(host, port); c.settimeout(5); check("Windows by its address", c.recv(9) == b"windows")
print("own address of the connection", c.getsockname()[0], "to", c.getpeername()[0])
check("addresses of it", c.getsockname()[0] == me and c.getpeername()[0] == host)
print("READY", flush=True) # now Windows connects to the same port here
s, who = a.accept(); s.settimeout(5); check("Windows gets in", s.recv(9) == b"hello"); s.sendall(b"ubuntu"); print("from", who[0])
if mode == "nat": check("and is the gateway", who[0] == host)
try: at = socket.gethostbyname("www.baidu.com")
except OSError: at = None
if at: c = tcp(at, 80); c.sendall(b"HEAD / HTTP/1.0\r\nHost: www.baidu.com\r\n\r\n"); check("the world outside", c.recv(4) == b"HTTP")
else: print("no internet, not tried")
print("ALL NETWORK TESTS PASSED" if not bad else "%d FAILED" % bad)
