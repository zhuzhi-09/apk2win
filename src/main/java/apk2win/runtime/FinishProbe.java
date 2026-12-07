package apk2win.runtime;

import android.app.Activity;

/** Temporary diagnosis: prints the stack behind every finish() an app requests. */
public final class FinishProbe {
    private FinishProbe() {}

    public static void finish(Activity activity) {
        if (Boolean.getBoolean("apk2win.appLog")) {
            System.err.println("[apk2win] finish() requested by:");
            new Throwable("finish()").printStackTrace(System.err);
        }
        activity.finish();
    }
}
