package apk2win.runtime;

import org.junit.runner.JUnitCore;
import org.junit.runner.Result;
import org.junit.runner.notification.Failure;

/**
 * Child-JVM entry point. Robolectric's sandbox is driven through its JUnit runner, so the
 * app host is expressed as a single "test" ({@link AppHost}) that runs until the window closes.
 */
public final class HostMain {
    public static void main(String[] args) {
        // Timing lives in the sandbox (a different class loader); hand the timestamp over.
        System.setProperty("apk2win.hostUpAt", Long.toString(System.currentTimeMillis()));
        // Started by a launcher that handed over and exited (HostLauncher): the rootfs drive
        // mapping is ours to remove now.
        String rootDir = System.getProperty("apk2win.rootDir");
        if (rootDir != null) {
            String drive = System.getProperty("apk2win.rootDrive");
            Runtime.getRuntime().addShutdownHook(new Thread(
                    () -> apk2win.launcher.RootFs.releaseFromHost(java.nio.file.Path.of(rootDir), drive),
                    "apk2win-rootfs-release"));
        }
        // Debug: an app that kills its own process exits silently, which hides both the crash and
        // its cause. -Dapk2win.traceExit=true (with -Djava.security.manager=allow) turns that into
        // a stack trace instead of a dead JVM.
        if (Boolean.getBoolean("apk2win.traceExit")) {
            installExitTracer();
        }
        // Debug: arm our own crash reporter before the app ever runs. Robolectric boots the app
        // inside the test, and the app replaces the default handler with its crash reporter while
        // starting up; without this the real exception is swallowed and all we see is
        // "exit(10)" from the reporter's kill-process call.
        boolean dumpUncaught = Boolean.getBoolean("apk2win.dumpUncaught");
        if (dumpUncaught) installUncaughtReporter();
        // Robolectric sets java.awt.headless=true during setup; AWT caches the headless state on
        // first query, so query it now (property is false) to keep real windows available.
        System.setProperty("java.awt.headless", "false");
        if (java.awt.GraphicsEnvironment.isHeadless()) {
            System.err.println("[apk2win] no display available");
            System.exit(1);
        }
        Result result = new JUnitCore().run(AppHost.class);
        for (Failure f : result.getFailures()) {
            System.err.println("[apk2win] app crashed:");
            System.err.println(f.getTrace());
        }
        int code = result.wasSuccessful() ? 0 : 1;
        // The manager reads this from the log of an app it no longer has a process handle with
        // an exit code for (the launcher handed over).
        System.out.println(EXIT_CODE + code);
        System.exit(code);
    }

    public static final String EXIT_CODE = "[apk2win] exit code ";

    /**
     * Reports uncaught background-thread exceptions ourselves, and keeps doing so: the app
     * installs its own crash reporter during startup, so a watchdog re-asserts ours every 5 ms
     * and the exception is printed before the app's reporter can hide it.
     */
    private static void installUncaughtReporter() {
        Thread.UncaughtExceptionHandler reporter = (t, e) -> {
            System.err.println("[apk2win] uncaught in " + t.getName() + ": " + e);
            e.printStackTrace();
        };
        Thread.setDefaultUncaughtExceptionHandler(reporter);
        Thread watchdog = new Thread(() -> {
            while (true) {
                if (Thread.getDefaultUncaughtExceptionHandler() != reporter) {
                    Thread.setDefaultUncaughtExceptionHandler(reporter);
                }
                try {
                    Thread.sleep(5);
                } catch (InterruptedException e) {
                    return;
                }
            }
        }, "apk2win-uncaught-watchdog");
        watchdog.setDaemon(true);
        watchdog.start();
        System.err.println("[apk2win] uncaught reporter armed");
    }

    /** Prints, then blocks, every exit the app requests so the caller shows up in the log. */
    @SuppressWarnings("removal")
    private static void installExitTracer() {
        try {
            System.setSecurityManager(new SecurityManager() {
                @Override
                public void checkExit(int status) {
                    System.err.println("[apk2win] exit(" + status + ") requested");
                    new Throwable("exit(" + status + ")").printStackTrace();
                    throw new SecurityException("exit(" + status + ") blocked");
                }

                @Override
                public void checkPermission(java.security.Permission p) {}

                @Override
                public void checkPermission(java.security.Permission p, Object context) {}
            });
        } catch (Throwable t) {
            System.err.println("[apk2win] exit tracer unavailable: " + t);
        }
    }
}
