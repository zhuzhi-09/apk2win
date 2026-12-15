import android.os.Binder;
import android.os.IBinder;
import android.os.Parcel;
import android.os.ParcelFileDescriptor;
import android.os.Process;
import android.os.RemoteException;

import java.io.FileInputStream;
import java.io.FileOutputStream;
import java.lang.reflect.Method;
import java.util.concurrent.CountDownLatch;
import java.util.concurrent.TimeUnit;
import java.util.concurrent.atomic.AtomicInteger;

/**
 * Cross-process binder check for wkernel. Run a real servicemanager, then
 * {@code BinderTest server} in one process and {@code BinderTest client} in another:
 * service registration and lookup, plain calls, a callback into the caller while it
 * waits (nested transaction), passing a pipe fd, ordered one-way calls, binder
 * identity across lookups and a death notification when the server exits.
 */
public final class BinderTest {
    static final String NAME = "wktest";
    static final String DESC = "wkernel.BinderTest";
    static final int ECHO = 1, CALLBACK = 2, FD = 3, ONEWAY = 4, COUNT = 5, EXIT = 6;
    static final int CB_PING = 10;

    static Object sm(String m, Class<?>[] types, Object... args) throws Exception {
        Method mm = Class.forName("android.os.ServiceManager").getMethod(m, types);
        return mm.invoke(null, args);
    }

    public static void main(String[] args) throws Exception {
        if (args.length > 0 && args[0].equals("server")) {
            server();
        } else {
            System.exit(client() ? 0 : 1);
        }
    }

    // ------------------------------------------------------------------ server

    static void server() throws Exception {
        final AtomicInteger count = new AtomicInteger();
        final int[] lastOneway = { 0 };
        final boolean[] ordered = { true };
        Binder b = new Binder() {
            @Override
            protected boolean onTransact(int code, Parcel data, Parcel reply, int flags)
                    throws RemoteException {
                if (code >= ECHO && code <= EXIT) {
                    data.enforceInterface(DESC);
                }
                switch (code) {
                    case ECHO:
                        reply.writeString("echo:" + data.readString() + " from pid " + Process.myPid());
                        return true;
                    case CALLBACK: {
                        IBinder cb = data.readStrongBinder();
                        Parcel d = Parcel.obtain();
                        Parcel r = Parcel.obtain();
                        try {
                            d.writeString("ping from server");
                            cb.transact(CB_PING, d, r, 0);
                            reply.writeString("callback said: " + r.readString());
                        } finally {
                            d.recycle();
                            r.recycle();
                        }
                        return true;
                    }
                    case FD: {
                        ParcelFileDescriptor pfd = data.readFileDescriptor();
                        try (FileOutputStream out = new FileOutputStream(pfd.getFileDescriptor())) {
                            out.write("hello through a passed fd".getBytes());
                        } catch (java.io.IOException e) {
                            reply.writeString("io error " + e);
                            return true;
                        }
                        try { pfd.close(); } catch (java.io.IOException ignored) {}
                        reply.writeString("written");
                        return true;
                    }
                    case ONEWAY: {
                        int n = data.readInt();
                        synchronized (lastOneway) {
                            if (n != lastOneway[0] + 1) ordered[0] = false;
                            lastOneway[0] = n;
                        }
                        count.incrementAndGet();
                        return true;
                    }
                    case COUNT:
                        reply.writeInt(count.get());
                        reply.writeInt(ordered[0] ? 1 : 0);
                        return true;
                    case EXIT:
                        reply.writeString("bye");
                        new Thread(() -> {
                            try { Thread.sleep(300); } catch (InterruptedException ignored) {}
                            System.out.println("[server] exiting");
                            System.exit(0);
                        }).start();
                        return true;
                }
                return super.onTransact(code, data, reply, flags);
            }
        };
        b.attachInterface(null, DESC);
        sm("addService", new Class<?>[] { String.class, IBinder.class }, NAME, b);
        System.out.println("[server] registered '" + NAME + "' in pid " + Process.myPid());
        while (true) {
            Thread.sleep(1000);
        }
    }

    // ------------------------------------------------------------------ client

    static int fails = 0;

    static void check(String what, boolean ok, String detail) {
        System.out.println((ok ? "[client] ok   " : "[client] FAIL ") + what + (detail == null ? "" : ": " + detail));
        if (!ok) fails++;
    }

    static String call(IBinder s, int code, String arg) throws RemoteException {
        Parcel d = Parcel.obtain();
        Parcel r = Parcel.obtain();
        try {
            d.writeInterfaceToken(DESC);
            if (arg != null) d.writeString(arg);
            s.transact(code, d, r, 0);
            return r.readString();
        } finally {
            d.recycle();
            r.recycle();
        }
    }

    static boolean client() throws Exception {
        IBinder s = null;
        for (int i = 0; i < 100 && s == null; i++) {
            s = (IBinder) sm("checkService", new Class<?>[] { String.class }, NAME);
            if (s == null) Thread.sleep(100);
        }
        check("lookup '" + NAME + "'", s != null, String.valueOf(s));
        if (s == null) return false;
        check("descriptor", DESC.equals(s.getInterfaceDescriptor()), s.getInterfaceDescriptor());

        String e = call(s, ECHO, "hi from pid " + Process.myPid());
        check("echo", e != null && e.startsWith("echo:hi from pid " + Process.myPid()), e);

        final int myPid = Process.myPid();
        Binder cb = new Binder() {
            @Override
            protected boolean onTransact(int code, Parcel data, Parcel reply, int flags) {
                if (code == CB_PING) {
                    reply.writeString("pong from client pid " + myPid + " (got '" + data.readString() + "')");
                    return true;
                }
                return false;
            }
        };
        Parcel d = Parcel.obtain();
        Parcel r = Parcel.obtain();
        d.writeInterfaceToken(DESC);
        d.writeStrongBinder(cb);
        s.transact(CALLBACK, d, r, 0);
        String cbr = r.readString();
        d.recycle();
        r.recycle();
        check("nested callback", cbr != null && cbr.contains("pong from client pid " + myPid), cbr);

        ParcelFileDescriptor[] pipe = ParcelFileDescriptor.createPipe();
        d = Parcel.obtain();
        r = Parcel.obtain();
        d.writeInterfaceToken(DESC);
        d.writeFileDescriptor(pipe[1].getFileDescriptor());
        s.transact(FD, d, r, 0);
        String fdr = r.readString();
        d.recycle();
        r.recycle();
        pipe[1].close();
        byte[] buf = new byte[128];
        int n;
        try (FileInputStream in = new FileInputStream(pipe[0].getFileDescriptor())) {
            n = in.read(buf);
        }
        String got = n > 0 ? new String(buf, 0, n) : "";
        check("fd passing", "written".equals(fdr) && got.equals("hello through a passed fd"), fdr + " / '" + got + "'");

        for (int i = 1; i <= 200; i++) {
            d = Parcel.obtain();
            d.writeInterfaceToken(DESC);
            d.writeInt(i);
            s.transact(ONEWAY, d, null, IBinder.FLAG_ONEWAY);
            d.recycle();
        }
        int cnt = 0;
        int ordered = 0;
        for (int i = 0; i < 100; i++) {
            d = Parcel.obtain();
            r = Parcel.obtain();
            d.writeInterfaceToken(DESC);
            s.transact(COUNT, d, r, 0);
            cnt = r.readInt();
            ordered = r.readInt();
            d.recycle();
            r.recycle();
            if (cnt >= 200) break;
            Thread.sleep(50);
        }
        check("200 one-way calls, in order", cnt == 200 && ordered == 1, "count=" + cnt + " ordered=" + ordered);

        IBinder again = (IBinder) sm("checkService", new Class<?>[] { String.class }, NAME);
        check("same proxy on second lookup", again == s, String.valueOf(again));

        final CountDownLatch died = new CountDownLatch(1);
        s.linkToDeath(() -> died.countDown(), 0);
        String bye = call(s, EXIT, null);
        boolean gotDeath = died.await(10, TimeUnit.SECONDS);
        check("death notification", "bye".equals(bye) && gotDeath, "reply=" + bye + " died=" + gotDeath);
        check("pingBinder after death", !s.pingBinder(), null);

        System.out.println(fails == 0 ? "BINDER TEST OK" : "BINDER TEST FAILED (" + fails + ")");
        return fails == 0;
    }
}
