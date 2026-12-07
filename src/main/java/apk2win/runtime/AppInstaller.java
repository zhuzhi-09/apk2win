package apk2win.runtime;

import android.content.Intent;
import android.os.Handler;
import android.os.Looper;
import org.robolectric.RuntimeEnvironment;

/**
 * Stands in for the system installer on a host that has none.
 *
 * <p>A real device answers F-Droid's pre-approval request with a PackageInstaller broadcast; here
 * that broadcast is never sent, so {@code SessionInstallManager.requestPreapproval} suspends
 * forever and the download never starts. When the app registers the receiver for that protocol we
 * reply "success" ourselves, which lets the install proceed to the download step.
 */
public final class AppInstaller {
    public static final String PREAPPROVAL_ACTION = "org.fdroid.install.SessionInstallManager.install";

    private AppInstaller() {
    }

    /** Answers a pre-approval request the way a permissive system installer would. */
    public static void approve(int sessionId) {
        Intent reply = new Intent(PREAPPROVAL_ACTION);
        reply.setPackage(RuntimeEnvironment.getApplication().getPackageName());
        reply.putExtra("android.content.pm.extra.SESSION_ID", sessionId);
        reply.putExtra("android.content.pm.extra.STATUS", 0); // PackageInstaller.STATUS_SUCCESS
        reply.putExtra("android.content.pm.extra.STATUS_MESSAGE", "apk2win approved");
        System.out.println("[apk2win] approving install session " + sessionId);
        RuntimeEnvironment.getApplication().sendBroadcast(reply);
    }

    /** Replies shortly after registration, so the app has finished arming its continuation. */
    static void approveSoon(int sessionId) {
        new Handler(Looper.getMainLooper()).postDelayed(() -> approve(sessionId), 1000);
    }
}
