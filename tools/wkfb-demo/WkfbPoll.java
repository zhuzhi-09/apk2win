// WkfbPoll: exercise the fd plumbing of /dev/wkfb the way a real input thread would:
// ppoll/epoll for readability, non-blocking read, then a blocking read for the records.
//
// Run with (WKERNEL_FB_AUTOTAP supplies the events):
//   WKERNEL_FB_HEADLESS=1 WKERNEL_FB_AUTOTAP=100,50,1000
//   wkernel.exe --rootfs android-rootfs --env CLASSPATH=/data/local/tmp/wkfb-demo.jar \
//       /system/bin/app_process64 /system/bin WkfbPoll
//
// Prints "POLL TEST OK" or "POLL TEST FAILED: ..." on stdout.

import android.os.Handler;
import android.os.Looper;
import android.os.MessageQueue;
import android.system.ErrnoException;
import android.system.Os;
import android.system.OsConstants;
import android.system.StructPollfd;

import java.io.FileDescriptor;
import java.io.FileInputStream;
import java.io.FileOutputStream;

public final class WkfbPoll {
    static final String DEV = "/dev/wkfb";
    static final int W = 64;
    static final int H = 64;

    static int failures = 0;

    public static void main(String[] args) throws Exception {
        FileDescriptor in = new FileInputStream(DEV).getFD();
        FileDescriptor out = new FileOutputStream(DEV).getFD();
        System.out.println("[poll] fds: in=" + in + " out=" + out);

        // 1. Nothing to read yet, but the device is always writable.
        StructPollfd p = new StructPollfd();
        p.fd = in;
        p.events = (short) (OsConstants.POLLIN | OsConstants.POLLOUT);
        int n = Os.poll(new StructPollfd[] { p }, 0);
        System.out.println("[poll] poll(timeout=0) = " + n + " revents=" + p.revents);
        check("poll returns POLLOUT while idle", n >= 0 && (p.revents & OsConstants.POLLOUT) != 0);
        check("poll reports no POLLIN while idle", (p.revents & OsConstants.POLLIN) == 0);

        // 2. Non-blocking read with nothing queued must fail with EAGAIN.
        Os.fcntlInt(in, OsConstants.F_SETFL, OsConstants.O_NONBLOCK);
        byte[] rec = new byte[16];
        String eagain = "none";
        try {
            Os.read(in, rec, 0, 16);
        } catch (ErrnoException e) {
            eagain = e.getMessage();
        }
        System.out.println("[poll] O_NONBLOCK read = " + eagain);
        check("non-blocking read gives EAGAIN", eagain.contains("EAGAIN"));
        Os.fcntlInt(in, OsConstants.F_SETFL, 0);

        // 3. epoll: register the device for readability, expect nothing before a frame.
        //    Android 11 hides raw Os.epoll*; try reflection first and fall back to
        //    MessageQueue's native epoll (libutils Looper -> epoll_create1/ctl/pwait).
        Object ep = null;
        try {
            ep = epollCreate();
            epollCtlAdd(ep, in);
            int before = epollWait(ep, 0);
            System.out.println("[poll] epoll_wait(timeout=0) before any frame = " + before);
            check("epoll reports nothing yet", before == 0);
        } catch (Throwable e) {
            ep = null;
        }

        // 4. First frame: this is what starts the window (and the autotap driver).
        writeSolidFrame(out, 0xff204060);
        System.out.println("[poll] frame written, waiting for injected input");

        // 5. ppoll blocks until the window thread queues an event.
        p.revents = 0;
        p.events = (short) OsConstants.POLLIN;
        n = Os.poll(new StructPollfd[] { p }, 5000);
        System.out.println("[poll] poll(timeout=5000) = " + n + " revents=" + p.revents);
        check("ppoll wakes up readable after an injected tap", n == 1
                && (p.revents & OsConstants.POLLIN) != 0);
        int got = Os.read(in, rec, 0, 16);
        System.out.println("[poll] read #1 = " + got + " bytes " + describe(rec));
        check("first record is 16 bytes", got == 16);

        // 6. epoll_wait sees the next record (the button release).
        if (ep != null) {
            int after = epollWait(ep, 5000);
            System.out.println("[poll] epoll_wait(timeout=5000) = " + after);
            check("epoll_wait sees the second record", after == 1);
            got = Os.read(in, rec, 0, 16);
            System.out.println("[poll] read #2 = " + got + " bytes " + describe(rec));
            check("second record is 16 bytes", got == 16);
            Os.close((FileDescriptor) ep);
        } else {
            runLooperEpollTest(in);
        }
        if (failures == 0) {
            System.out.println("POLL TEST OK");
        } else {
            System.out.println("POLL TEST FAILED: " + failures + " check(s)");
        }
    }

    static Object epollCreate() throws Exception {
        return Os.class.getMethod("epollCreate1", int.class).invoke(null, 0);
    }

    /** `Os.epollCtl(epfd, EPOLL_CTL_ADD, fd, EPOLLIN)`, the libcore signature. */
    static void epollCtlAdd(Object epfd, FileDescriptor fd) throws Exception {
        Os.class
                .getMethod("epollCtl", FileDescriptor.class, int.class, FileDescriptor.class,
                        int.class)
                .invoke(null, epfd, 1 /* EPOLL_CTL_ADD */, fd, 1 /* EPOLLIN */);
    }

    static int epollWait(Object epfd, int timeoutMs) throws Exception {
        Class<?> evClass = Class.forName("android.system.StructEpollEvent");
        Object events = java.lang.reflect.Array.newInstance(evClass, 4);
        Object r = Os.class
                .getMethod("epollWait", FileDescriptor.class, events.getClass(), int.class)
                .invoke(null, epfd, events, timeoutMs);
        return (Integer) r;
    }

    static void runLooperEpollTest(FileDescriptor in) {
        Looper.prepare();
        final Looper looper = Looper.myLooper();
        final MessageQueue queue = Looper.myQueue();
        final Handler h = new Handler(looper);
        final boolean[] fired = new boolean[] { false };
        final int[] gotBytes = new int[] { 0 };
        final byte[] rec = new byte[16];

        final Runnable timeout = () -> {
            if (!fired[0]) {
                System.out.println("[poll] epoll Looper timed out");
                queue.removeOnFileDescriptorEventListener(in);
                looper.quit();
            }
        };
        h.postDelayed(timeout, 5000);

        queue.addOnFileDescriptorEventListener(in,
                MessageQueue.OnFileDescriptorEventListener.EVENT_INPUT,
                (fd, events) -> {
                    try {
                        gotBytes[0] = Os.read(fd, rec, 0, 16);
                        fired[0] = true;
                        System.out.println("[poll] epoll read #2 = " + gotBytes[0] + " bytes " + describe(rec));
                    } catch (Throwable t) {
                        System.out.println("[poll] epoll read error: " + t);
                    }
                    h.removeCallbacks(timeout);
                    queue.removeOnFileDescriptorEventListener(in);
                    looper.quit();
                    return 0;
                });

        Looper.loop();
        check("epoll_wait sees the second record", fired[0]);
        check("second record is 16 bytes", gotBytes[0] == 16);
    }

    static void writeSolidFrame(FileDescriptor out, int argb) throws Exception {
        byte[] buf = new byte[16 + W * H * 4];
        buf[0] = 'W';
        buf[1] = 'K';
        buf[2] = 'F';
        buf[3] = 'B';
        putU32(buf, 4, W);
        putU32(buf, 8, H);
        putU32(buf, 12, 1);
        byte r = (byte) ((argb >> 16) & 0xff);
        byte g = (byte) ((argb >> 8) & 0xff);
        byte b = (byte) (argb & 0xff);
        for (int i = 0; i < W * H; i++) {
            int o = 16 + i * 4;
            buf[o] = r;
            buf[o + 1] = g;
            buf[o + 2] = b;
            buf[o + 3] = (byte) 0xff;
        }
        int off = 0;
        while (off < buf.length) {
            off += Os.write(out, buf, off, buf.length - off);
        }
    }

    static String describe(byte[] rec) {
        if (rec.length < 16) {
            return "<short>";
        }
        int kind = (int) u32(rec, 0);
        String name = kind == WkfbDemo.EVT_DOWN ? "DOWN"
                : kind == WkfbDemo.EVT_MOVE ? "MOVE"
                : kind == WkfbDemo.EVT_UP ? "UP"
                : kind == WkfbDemo.EVT_KEY_DOWN ? "KEY_DOWN"
                : kind == WkfbDemo.EVT_KEY_UP ? "KEY_UP"
                : kind == WkfbDemo.EVT_CLOSE ? "CLOSE" : "?" + kind;
        return name + " x=" + (int) u32(rec, 4) + " y=" + (int) u32(rec, 8)
                + " code=" + (int) u32(rec, 12);
    }

    static void check(String what, boolean ok) {
        System.out.println("[poll] " + (ok ? "ok   " : "FAIL ") + what);
        if (!ok) {
            failures++;
        }
    }

    static void putU32(byte[] b, int off, int v) {
        b[off] = (byte) (v & 0xff);
        b[off + 1] = (byte) ((v >> 8) & 0xff);
        b[off + 2] = (byte) ((v >> 16) & 0xff);
        b[off + 3] = (byte) ((v >> 24) & 0xff);
    }

    static long u32(byte[] b, int off) {
        return (b[off] & 0xffL)
                | ((b[off + 1] & 0xffL) << 8)
                | ((b[off + 2] & 0xffL) << 16)
                | ((b[off + 3] & 0xffL) << 24);
    }
}
