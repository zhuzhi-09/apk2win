package apk2win.runtime;

import android.os.Looper;

/**
 * Replacement for {@code android.os.Looper.loop()} calls inside app bytecode.
 *
 * Several crash-guard libraries install a "restart the main loop" patch: a Runnable posted to the
 * main looper whose body is {@code while (true) { try { Looper.loop(); } catch (...) { ... } }}.
 * On a device that keeps the app alive; here the main looper is driven by {@code AppHost}, so
 * entering a second, nested loop never returns and the whole run hangs -- LibChecker did exactly
 * that, right after the Unsafe fix let it get past its application startup.
 *
 * A background HandlerThread still needs a real loop, so only the main looper is short-circuited.
 * The bytecode rewriter turns the surrounding `goto` back to the same call into a `return`,
 * because a no-op loop would otherwise spin at full speed.
 */
public final class LooperSupport {
    private LooperSupport() {}

    public static void loop() {
        if (Looper.myLooper() == Looper.getMainLooper()) {
            return;
        }
        Looper.loop();
    }
}
