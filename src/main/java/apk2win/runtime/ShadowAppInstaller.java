package apk2win.runtime;

import android.content.pm.PackageInstaller;
import org.robolectric.annotation.Implementation;
import org.robolectric.annotation.Implements;
import org.robolectric.shadows.ShadowPackageInstaller;

/**
 * Traces the install session lifecycle so a stalled install shows where it stopped; behaviour is
 * otherwise Robolectric's own.
 */
@Implements(PackageInstaller.class)
public class ShadowAppInstaller extends ShadowPackageInstaller {
    @Implementation
    @Override
    protected int createSession(PackageInstaller.SessionParams params) throws java.io.IOException {
        int sessionId = super.createSession(params);
        System.out.println("[apk2win] installer createSession -> " + sessionId);
        return sessionId;
    }

    @Implementation
    @Override
    protected PackageInstaller.Session openSession(int sessionId) throws java.io.IOException {
        System.out.println("[apk2win] installer openSession " + sessionId);
        return super.openSession(sessionId);
    }

    @Implementation
    @Override
    protected void abandonSession(int sessionId) {
        System.out.println("[apk2win] installer abandonSession " + sessionId);
        super.abandonSession(sessionId);
    }
}
