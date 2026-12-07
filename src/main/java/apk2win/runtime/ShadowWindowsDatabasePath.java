package apk2win.runtime;

import java.io.File;
import java.nio.file.Paths;
import org.robolectric.annotation.Implementation;
import org.robolectric.annotation.Implements;
import org.robolectric.shadows.ShadowContextImpl;

/**
 * Robolectric's own Windows workaround in {@link ShadowContextImpl#getDatabasePath} splits the
 * name on '\' only: given an absolute path written with '/' (a drive-qualified path, or an
 * Android path an app assembled itself) it calls {@code substring(0, -1)} and dies with
 * {@code StringIndexOutOfBoundsException}. Normalise the separators before handing the name on.
 */
@Implements(className = "android.app.ContextImpl", isInAndroidSdk = false)
public class ShadowWindowsDatabasePath extends ShadowContextImpl {
    @Implementation
    @Override
    public File getDatabasePath(String name) {
        if (File.separatorChar == '\\' && !name.contains("\\") && Paths.get(name).isAbsolute()) {
            System.err.println("[apk2win] database path needs separator fix: " + name);
            return super.getDatabasePath(name.replace('/', '\\'));
        }
        return super.getDatabasePath(name);
    }
}
