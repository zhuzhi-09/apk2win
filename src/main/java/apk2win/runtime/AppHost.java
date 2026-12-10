package apk2win.runtime;

import static org.robolectric.Shadows.shadowOf;

import android.app.Activity;
import android.content.Intent;
import android.os.Looper;
import java.awt.Dimension;
import java.time.Duration;
import java.util.List;
import org.junit.Test;
import org.junit.runner.RunWith;
import org.robolectric.RuntimeEnvironment;
import org.robolectric.annotation.Config;
import org.robolectric.annotation.GraphicsMode;
import org.robolectric.annotation.LooperMode;

/**
 * Runs the APK inside Robolectric's sandbox (real AOSP framework code, native Skia graphics)
 * and pumps a render/input loop into a Swing window.
 */
@RunWith(Apk2winRunner.class)
@Config(sdk = 35, shadows = {ShadowFileUri.class, ShadowAppContext.class, ShadowAppInstaller.class,
        ShadowActivityRecreate.class, ShadowSurfaceViewHolder.class})
@GraphicsMode(GraphicsMode.Mode.NATIVE)
@LooperMode(LooperMode.Mode.PAUSED)
public class AppHost {
    private static final long FRAME_MS = 16;

    /**
     * The app jar lives only in the sandbox now, but this class is defined twice (the host has it
     * on its class path, and the sandbox acquires it too), so pin the context loader to whichever
     * loader is running this class: anything that asks the context class loader for an app class
     * then reaches the same classes the rest of the runtime sees.
     */
    static {
        Thread.currentThread().setContextClassLoader(AppHost.class.getClassLoader());
        if (Boolean.getBoolean("apk2win.debugLoaders")) {
            System.out.println("[loaders] static init: AppHost -> " + AppHost.class.getClassLoader()
                    + "  TCCL -> " + Thread.currentThread().getContextClassLoader());
        }
    }

    @Test
    public void run() throws Exception {
        String activityName = System.getProperty("apk2win.activity");
        String pkg = System.getProperty("apk2win.package");
        Dimension sizeDp = parseSize(System.getProperty("apk2win.size", "420x780"));

        Timing.mark("sandbox ready");
        if (Boolean.getBoolean("apk2win.debugLoaders")) printLoaders(pkg);
        if (Boolean.getBoolean("apk2win.appLog")) {
            // Robolectric swallows android.util.Log unless a stream is attached; apps that report
            // their own failures only through Log.e look like silent exits without this.
            try {
                java.lang.reflect.Field f = Class.forName("org.robolectric.shadows.ShadowLog").getField("stream");
                f.set(null, System.err);
            } catch (Throwable ignored) {
                System.err.println("[apk2win] ShadowLog.stream is unavailable: " + ignored);
            }
        }
        ScreenWindow window = new ScreenWindow(pkg + "  [apk2win]", sizeDp.width, sizeDp.height);
        RuntimeEnvironment.setQualifiers(qualifiers(sizeDp, window.densityDpi()));

        // Debug: catch background-thread crashes ourselves instead of letting the app's crash
        // reporter swallow the message (a broken reporter only shows up as "VerifyError thrown
        // from the UncaughtExceptionHandler"). It must be armed *before* launch, because the app
        // crashes inside its own Application.onCreate, and ACRA installs its handler there too.
        boolean dumpUncaught = Boolean.getBoolean("apk2win.dumpUncaught");
        Thread.UncaughtExceptionHandler reporter = (t, e) -> {
            try {
                System.err.println("[apk2win] uncaught in " + t.getName() + ": " + e);
                e.printStackTrace();
            } catch (Throwable printing) {
                // The handler itself runs when something is badly broken; at least name the thread
                // and the throwable's class, which need no class lookup of their own.
                System.err.println("[apk2win] uncaught in " + t.getName() + ": "
                        + e.getClass().getName() + " | handler failed: " + printing.getClass().getName());
            }
        };
        if (dumpUncaught) {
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
        }

        AppStorage.setUp();
        // Debug: -Dapk2win.crashAfter=<ms> throws on a background thread, which is how the crash
        // reporter path (ACRA writing its report, then showing the crash screen) gets exercised.
        long crashAfter = Long.getLong("apk2win.crashAfter", 0);
        if (crashAfter > 0) {
            new Thread(() -> {
                try {
                    Thread.sleep(crashAfter);
                } catch (InterruptedException e) {
                    return;
                }
                throw new RuntimeException("apk2win crash injection");
            }, "apk2win-injected-crash").start();
        }
        unlockUser();
        ActivityStack stack = new ActivityStack(getClass().getClassLoader());
        stack.launch(new Intent(Intent.ACTION_MAIN)
                .addCategory(Intent.CATEGORY_LAUNCHER)
                .setClassName(pkg, activityName), -1);
        Timing.mark("activity created");

        InputRouter input = new InputRouter();
        Renderer renderer = new Renderer();
        Looper mainLooper = Looper.getMainLooper();
        Activity lastTop = null;
        long lastTick = System.nanoTime();
        AutomationScript script = AutomationScript.fromSystemProperty(window, stack::top);
        boolean firstFrame = true;
        boolean background = false;

        // Safety net for scripted/test runs: stop after this many seconds (0 = no limit).
        long maxMillis = Long.getLong("apk2win.maxSeconds", 0) * 1000;
        long startedAt = System.currentTimeMillis();
        // Per-phase stats every 5 s with -Dapk2win.stats=true.
        boolean stats = Boolean.getBoolean("apk2win.stats");
        long statsAt = System.nanoTime();
        int loops = 0;
        long looperNanos = 0;

        while (!window.isClosed() && !stack.isEmpty()) {
            long frameStart = System.nanoTime();
            if (maxMillis > 0 && System.currentTimeMillis() - startedAt > maxMillis) {
                System.err.println("[apk2win] apk2win.maxSeconds reached, exiting");
                break;
            }
            Activity top = stack.top();
            if (top != lastTop) {
                input.reset();
                CharSequence title = top.getTitle();
                window.setTitle((title != null && title.length() > 0 ? title : pkg) + "  [apk2win]");
                lastTop = top;
            }
            if (script != null && script.step(renderer.lastFrame())) break;

            // Minimized (also by the home key) is Android's background: stop, then restart.
            if (window.isMinimized() != background) {
                background = !background;
                if (background) stack.moveToBackground(); else stack.moveToForeground();
            }

            List<Windows.Win> layers = Windows.visibleLayers(top.getWindow().getDecorView());
            for (ScreenWindow.Event e; (e = window.poll()) != null; ) {
                input.dispatch(layers, e);
            }

            Dimension resized = window.takeSettledResize();
            if (resized != null) {
                RuntimeEnvironment.setQualifiers(qualifiers(resized, window.densityDpi()));
                stack.configurationChanged();
            }

            // Advance the framework clock by real elapsed time and run due messages/frames.
            long nowNanos = System.nanoTime();
            // Whole milliseconds; the remainder carries over so the framework clock does not
            // fall behind the real one (see AppStorage.alignClock).
            long elapsedMs = Math.max(1, (nowNanos - lastTick) / 1_000_000);
            lastTick += elapsedMs * 1_000_000;
            shadowOf(mainLooper).idleFor(Duration.ofMillis(elapsedMs));
            stack.update();
            if (stack.isEmpty()) break;
            long looperDone = System.nanoTime();

            if (!background && renderer.render(stack.top().getWindow().getDecorView(), window) && firstFrame) {
                firstFrame = false;
                Timing.mark("first frame");
                Timing.report();
                AppIcon.saveIfMissing(RuntimeEnvironment.getApplication());
            }

            loops++;
            looperNanos += looperDone - frameStart;
            if (stats && System.nanoTime() - statsAt > 5_000_000_000L) {
                double secs = (System.nanoTime() - statsAt) / 1e9;
                System.out.printf("[apk2win] stats: %.0f loops/s, looper %.2f ms/loop, %d draws (%.1f/s) draw %.2f ms, transfer %.2f ms%n",
                        loops / secs, looperNanos / 1e6 / Math.max(1, loops), renderer.draws, renderer.draws / secs,
                        renderer.drawNanos / 1e6 / Math.max(1, renderer.draws),
                        renderer.transferNanos / 1e6 / Math.max(1, renderer.draws));
                statsAt = System.nanoTime();
                loops = 0;
                looperNanos = 0;
                renderer.draws = 0;
                renderer.drawNanos = 0;
                renderer.transferNanos = 0;
            }

            // Pace to ~60 loops/s, counting the time this loop already took.
            long spentMs = (System.nanoTime() - frameStart) / 1_000_000;
            if (spentMs < FRAME_MS) Thread.sleep(FRAME_MS - spentMs);
        }

        window.close();
        stack.destroyAll();
        shadowOf(mainLooper).idle();
    }

    /**
     * Robolectric boots with the user locked, and AOSP's {@code ContextImpl} refuses
     * {@code getSharedPreferences} on credential-protected storage until it is unlocked — which
     * Termux hits on its very first line of {@code onCreate}, so nothing on screen ever appears.
     * Nothing in this runtime is encrypted or guarded by a lock screen, so say it is unlocked.
     */
    private static void unlockUser() {
        try {
            android.os.UserManager users = (android.os.UserManager) RuntimeEnvironment.getApplication()
                    .getSystemService(android.content.Context.USER_SERVICE);
            if (users == null) {
                System.err.println("[apk2win] no UserManager to unlock");
                return;
            }
            org.robolectric.shadows.ShadowUserManager shadow =
                    org.robolectric.shadow.api.Shadow.extract(users);
            shadow.setUserUnlocked(true);
            System.out.println("[apk2win] user unlocked: " + users.isUserUnlocked());
        } catch (Throwable t) {
            System.err.println("[apk2win] cannot unlock user: " + t);
        }
    }

    /**
     * Debug: prints which class loader owns what, because a class that exists in two loaders turns
     * a cast into a ClassCastException no matter how correct the bytecode is.
     */
    private static void printLoaders(String pkg) {
        String[] names = {
            "apk2win.runtime.AppHost", "org.robolectric.RuntimeEnvironment",
            "org.robolectric.shadows.ShadowActivityThread",
            "android.app.Application", "android.view.View",
        };
        for (String name : names) {
            try {
                Class<?> c = Class.forName(name, false, AppHost.class.getClassLoader());
                System.out.println("[loaders] " + name + " -> " + c.getClassLoader());
            } catch (Throwable t) {
                System.out.println("[loaders] " + name + " -> " + t);
            }
        }
        for (ClassLoader l = AppHost.class.getClassLoader(); l != null; l = l.getParent()) {
            System.out.println("[loaders] chain: " + l);
        }
        System.out.println("[loaders] TCCL -> " + Thread.currentThread().getContextClassLoader());
        System.out.println("[loaders] system -> " + ClassLoader.getSystemClassLoader());
    }

    /** Robolectric/Android resource qualifiers for a window of the given dp size and density. */
    private static String qualifiers(Dimension dp, int dpi) {
        String orientation = dp.width > dp.height ? "land" : "port";
        return String.format("w%ddp-h%ddp-%s-%ddpi", dp.width, dp.height, orientation, dpi);
    }

    private static Dimension parseSize(String s) {
        String[] parts = s.toLowerCase().split("x");
        return new Dimension(Integer.parseInt(parts[0].trim()), Integer.parseInt(parts[1].trim()));
    }
}
