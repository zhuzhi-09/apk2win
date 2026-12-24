import java.lang.reflect.Method;
import java.util.ArrayList;
import java.util.List;

// What Android's zygote does: a warmed-up ART stops its daemon threads, forks, and the child goes
// on as an app. Run with -Xzygote; fork and waitpid come from libzygotetest.so.
public class ZygoteTest {
    static native int fork();
    static native int waitpid(int pid);
    static native void exit(int code);

    static int fails;
    static void check(String name, boolean ok) {
        if (!ok) fails++;
        System.out.println((ok ? "[PASS] " : "[FAIL] ") + name);
    }
    static Object hook(String name, Object... args) throws Exception {
        for (Method m : Class.forName("dalvik.system.ZygoteHooks").getDeclaredMethods())
            if (m.getName().equals(name) && m.getParameterCount() == args.length) { m.setAccessible(true); return m.invoke(null, args); }
        throw new NoSuchMethodException(name);
    }
    static int fib(int n) { return n <= 1 ? n : fib(n - 1) + fib(n - 2); }

    // A bit of everything an app needs from the runtime. Returns the number of the part that fails.
    static int work(int seed) throws Exception {
        if (fib(27) != 196418) return 1;                                  // hot enough for the JIT
        List<byte[]> keep = new ArrayList<>();
        for (int i = 0; i < 20000; i++) { byte[] b = new byte[1024]; b[5] = (byte) i; if (i % 100 == 0) keep.add(b); }
        System.gc();
        for (int i = 0; i < keep.size(); i++) if (keep.get(i)[5] != (byte) (i * 100)) return 2;
        final int[] sum = {0};
        Thread[] t = new Thread[6];
        for (int i = 0; i < t.length; i++) { t[i] = new Thread(() -> { for (int k = 0; k < 5000; k++) synchronized (sum) { sum[0]++; } }); t[i].start(); }
        for (Thread x : t) x.join();
        if (sum[0] != 30000) return 3;
        String s = seed < 0 ? "x" : null;
        try { if (s.length() > 0) return 4; } catch (NullPointerException e) { } // SIGSEGV inside ART
        if (!String.format("%d-%s", seed, "a").equals(seed + "-a")) return 5;
        if (shared != 42) return 6;                                       // from before the fork
        shared = seed;
        Thread.sleep(20);
        return shared == seed ? 0 : 7;
    }
    static volatile int shared = 42;
    static String[] gc; // the arguments for GcTest, which the child runs then

    static int child(int seed, boolean child) throws Exception {
        hook("preFork");
        int pid = fork();
        if (pid == 0) {
            int r = 50;
            try {
                hook("postForkChild", 0, false, false, (Object) null);
                hook("postForkCommon");
                if (gc != null) GcTest.main(gc);
                r = work(seed);
                if (r == 0 && child && Thread.getAllStackTraces().size() < 4) r = 8; // the daemons are back
            } catch (Throwable e) { e.printStackTrace(); }
            exit(r);
        }
        hook("postForkCommon");
        return pid;
    }

    public static void main(String[] args) throws Exception {
        System.load(args[0]);
        check("before the fork", work(42) == 0);
        if (args.length > 2) {
            gc = new String[] {args[1], args[2]};
            exit(waitpid(child(1, true)) == 0 ? 0 : 1);
        }
        long t0 = System.nanoTime();
        int one = waitpid(child(1, true));
        check("child of the zygote: " + one, one == 0);
        System.out.println("  " + (System.nanoTime() - t0) / 1000000 + " ms for the child");
        int[] pids = new int[4];
        for (int i = 0; i < 4; i++) pids[i] = child(10 + i, true);
        boolean ok = true;
        for (int p : pids) { int st = waitpid(p); if (st != 0) { ok = false; System.out.println("  status " + st); } }
        check("four children at the same time", ok);
        check("the zygote itself afterwards", work(42) == 0);
        long f0 = System.nanoTime();
        hook("preFork");
        long f1 = System.nanoTime();
        int p = fork();
        if (p == 0) exit(0);
        long f2 = System.nanoTime();
        hook("postForkCommon");
        waitpid(p);
        System.out.println("  preFork " + (f1 - f0) / 1000 + " us, fork " + (f2 - f1) / 1000 + " us");
        System.out.println(fails == 0 ? "ALL ZYGOTE TESTS PASSED" : fails + " FAILED");
        System.out.flush();
        exit(fails);
    }
}
