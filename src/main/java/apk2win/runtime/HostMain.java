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
        System.exit(result.wasSuccessful() ? 0 : 1);
    }
}
