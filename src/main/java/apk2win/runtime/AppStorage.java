package apk2win.runtime;

import android.app.Application;
import android.content.Context;
import android.content.pm.ApplicationInfo;
import android.os.Environment;
import java.io.File;
import java.lang.reflect.Field;
import java.nio.file.Path;
import java.nio.file.Paths;
import java.util.Map;
import org.robolectric.RuntimeEnvironment;
import org.robolectric.shadows.ShadowEnvironment;
import org.robolectric.util.ReflectionHelpers;

/**
 * Points the app at the virtual device filesystem. The host JVM runs with the rootfs drive
 * as its current drive (see launcher RootFs), so Android absolute paths resolve inside it:
 * private data in /data/user/0/&lt;pkg&gt;, shared storage in /storage/emulated/0.
 */
final class AppStorage {
    static final String EXTERNAL = "/storage/emulated/0";

    private AppStorage() {}

    static void setUp() {
        Application app = RuntimeEnvironment.getApplication();
        String pkg = app.getPackageName();

        // Shared storage. addExternalDir() resolves against this base (normally a temp dir).
        ReflectionHelpers.setStaticField(ShadowEnvironment.class, "tmpExternalFilesDirBase", Paths.get("/storage"));
        ShadowEnvironment.addExternalDir("emulated/0");
        ShadowEnvironment.setStorageDirectory(Paths.get("/storage"));
        ShadowEnvironment.setExternalStorageDirectory(Paths.get(EXTERNAL));
        ShadowEnvironment.setExternalStorageState(Environment.MEDIA_MOUNTED);
        ShadowEnvironment.setIsExternalStorageEmulated(true);

        relocateDataDir(app, "/data/user/0/" + pkg, "/data/user_de/0/" + pkg);
    }

    /**
     * Robolectric creates the app's data dirs in a temp directory before any app code we control
     * runs. Move them to the device paths: update ApplicationInfo and the LoadedApk, and drop the
     * directories ContextImpl has cached so they are recomputed.
     */
    private static void relocateDataDir(Application app, String ceDir, String deDir) {
        ApplicationInfo info = app.getApplicationInfo();
        info.dataDir = ceDir;
        setIfPresent(info, "credentialProtectedDataDir", ceDir); // hidden API fields
        setIfPresent(info, "deviceProtectedDataDir", deDir);

        Context base = app.getBaseContext();
        Object loadedApk = ReflectionHelpers.getField(base, "mPackageInfo");
        setIfPresent(loadedApk, "mDataDir", ceDir);
        setIfPresent(loadedApk, "mDataDirFile", new File(ceDir));
        setIfPresent(loadedApk, "mCredentialProtectedDataDirFile", new File(ceDir));
        setIfPresent(loadedApk, "mDeviceProtectedDataDirFile", new File(deDir));
        for (String cached : new String[] {"mFilesDir", "mNoBackupFilesDir", "mCacheDir", "mCodeCacheDir",
                "mPreferencesDir", "mDatabasesDir", "mSharedPrefsPaths"}) {
            setIfPresent(base, cached, null);
        }
        // SharedPreferences opened so far (e.g. in Application.onCreate) point at the old dir.
        Object cache = ReflectionHelpers.getStaticField(base.getClass(), "sSharedPrefsCache");
        if (cache instanceof Map<?, ?> m) m.clear();

        Path files = app.getFilesDir().toPath();
        System.out.println("[apk2win] data dir " + app.getDataDir() + ", files " + files
                + ", sdcard " + Environment.getExternalStorageDirectory());
    }

    private static void setIfPresent(Object target, String field, Object value) {
        for (Class<?> c = target.getClass(); c != null; c = c.getSuperclass()) {
            try {
                Field f = c.getDeclaredField(field);
                f.setAccessible(true);
                f.set(target, value);
                return;
            } catch (NoSuchFieldException e) {
                // try the superclass
            } catch (IllegalAccessException e) {
                throw new IllegalStateException(e);
            }
        }
    }
}
