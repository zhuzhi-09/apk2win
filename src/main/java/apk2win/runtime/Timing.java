package apk2win.runtime;

import java.util.ArrayList;
import java.util.List;

/**
 * Startup timeline, measured from the launcher JVM's start (-Dapk2win.t0, epoch millis), so the
 * report covers both processes: launcher work, host JVM boot, sandbox, activity, first frame.
 */
public final class Timing {
    private static final long T0 = Long.getLong("apk2win.t0", System.currentTimeMillis());
    private static final List<String> MARKS = new ArrayList<>();

    static {
        // Timestamps taken before the sandbox existed: launcher done, host JVM main() entered.
        markAt("launcher done", Long.getLong("apk2win.launcherDoneAt", 0));
        markAt("host jvm up", Long.getLong("apk2win.hostUpAt", 0));
    }

    private Timing() {}

    public static synchronized void mark(String what) {
        markAt(what, System.currentTimeMillis());
    }

    private static void markAt(String what, long at) {
        if (at > 0) MARKS.add(String.format("%s %.1fs", what, (at - T0) / 1000.0));
    }

    public static synchronized void report() {
        System.out.println("[apk2win] startup: " + String.join(" | ", MARKS));
    }
}
