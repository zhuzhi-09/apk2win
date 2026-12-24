import java.util.ArrayList;
import java.util.HashMap;
import java.util.List;
import java.util.Map;

// Threads that fill the heap with small and large objects and check them, while the collector
// moves them about. Run with -Xgc:CMC; arguments: threads, seconds.
public class GcTest {
    static volatile boolean stop;
    static volatile String wrong;
    static class Node { Node next; Object what; int check; Node(Node n, Object w, int c) { next = n; what = w; check = c; } }

    static void run(int seed) throws Exception {
        Map<String, Node> kept = new HashMap<>();
        java.util.Random r = new java.util.Random(seed);
        for (int round = 0; !stop && wrong == null; round++) {
            Node list = null;
            for (int i = 0; i < 2000; i++) {
                int k = r.nextInt(100);
                Object w = k < 60 ? "s" + i : k < 90 ? new int[k] : k < 99 ? new byte[k * 40] : new byte[20000 + k * 300];
                if (w instanceof int[]) ((int[]) w)[k - 1] = i;
                list = new Node(list, w, i);
            }
            kept.put("k" + r.nextInt(12), list);
            Node old = kept.get("k" + r.nextInt(12));
            int n = 1999;
            for (Node x = old; x != null; x = x.next, n--) {
                boolean ok = x.check == n && x.what != null;
                if (ok && x.what instanceof String) ok = x.what.equals("s" + n);
                if (ok && x.what instanceof int[]) { int[] a = (int[]) x.what; ok = a[a.length - 1] == n; }
                if (!ok) wrong = "thread " + seed + " round " + round + " node " + n;
            }
            if (old != null && n != -1) wrong = "list of thread " + seed + " ends at " + n;
        }
    }
    public static void main(String[] a) throws Exception {
        Class<?> vm = Class.forName("dalvik.system.VMRuntime"); // as Android's system_server does
        vm.getMethod("clearGrowthLimit").invoke(vm.getMethod("getRuntime").invoke(null));
        List<Thread> all = new ArrayList<>();
        for (int i = 0; i < Integer.parseInt(a[0]); i++) {
            final int s = i;
            Thread t = new Thread(() -> { try { run(s); } catch (Throwable e) { wrong = e.toString(); } });
            t.start();
            all.add(t);
        }
        // Threads that come and go, meanwhile.
        for (long end = System.nanoTime() + Integer.parseInt(a[1]) * 1000000000L; System.nanoTime() < end && wrong == null;) {
            Thread[] few = new Thread[8];
            for (int i = 0; i < few.length; i++) {
                final Object[] mine = {"m" + i, new int[i + 1], new Object()};
                few[i] = new Thread(() -> { Object[] o = mine.clone(); String s = ""; for (int k = 0; k < 40; k++) s += k; if (!o[0].equals(mine[0]) || s.length() != 70) wrong = "a short thread"; });
                few[i].start();
            }
            for (Thread t : few) t.join();
            System.gc();
        }
        stop = true;
        for (Thread t : all) t.join();
        System.out.println(wrong == null ? "GC TEST PASSED" : "GC TEST FAILED: " + wrong);
        System.exit(wrong == null ? 0 : 1);
    }
}
