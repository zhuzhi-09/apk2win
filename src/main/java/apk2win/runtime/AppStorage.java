package apk2win.runtime;

import android.app.Application;
import android.content.Context;
import android.content.pm.ApplicationInfo;
import android.net.ConnectivityManager;
import android.net.Network;
import android.net.NetworkCapabilities;
import android.net.NetworkInfo;
import android.os.Environment;
import java.io.File;
import java.lang.reflect.Field;
import java.nio.file.Path;
import java.nio.file.Paths;
import java.time.Duration;
import java.util.Map;
import org.robolectric.RuntimeEnvironment;
import org.robolectric.Shadows;
import org.robolectric.shadows.ShadowChoreographer;
import org.robolectric.shadows.ShadowConnectivityManager;
import org.robolectric.shadows.ShadowEnvironment;
import org.robolectric.shadows.ShadowNetwork;
import org.robolectric.shadows.ShadowNetworkCapabilities;
import org.robolectric.shadows.ShadowNetworkInfo;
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

        setUpSharedStorage();
        relocateDataDir(app, "/data/user/0/" + pkg, "/data/user_de/0/" + pkg);
        setUpNetwork(app);
        setUpFrameClock();
    }

    /**
     * Robolectric runs vsync callbacks inline by default: the callback advances the clock and runs
     * immediately, so any endlessly repeating animation (Compose's indeterminate progress spinner,
     * for one) re-requests the next frame inside the same callback and the main thread never
     * returns - tapping "Install" in F-Droid hung there for minutes. In paused mode a frame callback
     * is scheduled one frame interval ahead and fires when the looper clock advances, which is what
     * our frame pump does anyway.
     */
    private static void setUpFrameClock() {
        if (Boolean.getBoolean("apk2win.inlineVsync")) return;
        ShadowChoreographer.setFrameDelay(Duration.ofMillis(16));
        ShadowChoreographer.setPaused(true);
        alignClock();
    }

    /**
     * Robolectric's clock starts near zero, but app code (not instrumented) reads the real
     * System.nanoTime(). Flutter's VsyncWaiter reports a frame as (System.nanoTime() -
     * frameTimeNanos) ago, which put every frame ~host-uptime in the past: the engine clamped the
     * frame time to 0, so animations (PiliPlus's image fade-ins) never moved. Starting the framework
     * clock at the real one, and advancing it by real time (AppHost), keeps the two together.
     */
    private static void alignClock() {
        long behind = System.nanoTime() - org.robolectric.shadows.ShadowSystemClock.nanoTime();
        if (behind > 0) org.robolectric.shadows.ShadowSystemClock.advanceBy(Duration.ofNanos(behind));
    }


    /**
     * Robolectric starts with no network at all, so apps that ask ConnectivityManager what they
     * are running on show "No internet" banners even though the host is online. Publish one connected,
     * validated Wi-Fi network: `getActiveNetwork()` looks the network up by the active NetworkInfo's
     * type, so the shadow Network has to be keyed by TYPE_WIFI.
     */
    private static void setUpNetwork(Application app) {
        ConnectivityManager cm = (ConnectivityManager) app.getSystemService(Context.CONNECTIVITY_SERVICE);
        if (cm == null) return;
        ShadowConnectivityManager shadow = Shadows.shadowOf(cm);

        NetworkInfo wifi = ShadowNetworkInfo.newInstance(NetworkInfo.DetailedState.CONNECTED,
                ConnectivityManager.TYPE_WIFI, 0, true /* available */, true /* connected */);
        shadow.setActiveNetworkInfo(wifi);
        shadow.setNetworkInfo(ConnectivityManager.TYPE_WIFI, wifi);
        shadow.setDefaultNetworkActive(true);

        Network network = ShadowNetwork.newInstance(ConnectivityManager.TYPE_WIFI);
        shadow.addNetwork(network, wifi);

        NetworkCapabilities capabilities = ShadowNetworkCapabilities.newInstance();
        ShadowNetworkCapabilities shadowCapabilities = Shadows.shadowOf(capabilities);
        shadowCapabilities.addTransportType(NetworkCapabilities.TRANSPORT_WIFI);
        shadowCapabilities.addCapability(NetworkCapabilities.NET_CAPABILITY_INTERNET);
        shadowCapabilities.addCapability(NetworkCapabilities.NET_CAPABILITY_NOT_RESTRICTED);
        shadowCapabilities.addCapability(NetworkCapabilities.NET_CAPABILITY_TRUSTED);
        shadowCapabilities.addCapability(NetworkCapabilities.NET_CAPABILITY_NOT_METERED);
        shadow.setNetworkCapabilities(network, capabilities);
    }

    /** Shared storage. addExternalDir() resolves against this base (normally a temp dir). */
    private static boolean sharedStorageReady;

    private static void setUpSharedStorage() {
        if (sharedStorageReady) return; // done before the app context existed
        sharedStorageReady = true;
        ReflectionHelpers.setStaticField(ShadowEnvironment.class, "tmpExternalFilesDirBase", Paths.get("/storage"));
        ShadowEnvironment.addExternalDir("emulated/0");
        ShadowEnvironment.setStorageDirectory(Paths.get("/storage"));
        ShadowEnvironment.setExternalStorageDirectory(Paths.get(EXTERNAL));
        // getExternalFilesDir() builds on this one, which the setter above leaves at a temp dir.
        ReflectionHelpers.setStaticField(ShadowEnvironment.class, "EXTERNAL_FILES_DIR", Paths.get(EXTERNAL));
        ShadowEnvironment.setExternalStorageState(Environment.MEDIA_MOUNTED);
        ShadowEnvironment.setIsExternalStorageEmulated(true);
    }

    /**
     * Called by {@link ShadowAppContext} just before Robolectric creates the app's context, so
     * code in {@code attachBaseContext} and {@code onCreate} already sees the device paths (NetEase
     * Cloud Music hands its files dir to native code there, and native code cannot use a
     * {@code G:/...} temp path).
     */
    static void beforeAppContext(Object loadedApk) {
        ApplicationInfo info = ReflectionHelpers.callInstanceMethod(loadedApk, "getApplicationInfo");
        setUpSharedStorage();
        relocate(info, loadedApk, "/data/user/0/" + info.packageName, "/data/user_de/0/" + info.packageName);
    }

    private static void relocate(ApplicationInfo info, Object loadedApk, String ceDir, String deDir) {
        info.dataDir = ceDir;
        setIfPresent(info, "credentialProtectedDataDir", ceDir); // hidden API fields
        setIfPresent(info, "deviceProtectedDataDir", deDir);
        setIfPresent(loadedApk, "mDataDir", ceDir);
        setIfPresent(loadedApk, "mDataDirFile", new File(ceDir));
        setIfPresent(loadedApk, "mCredentialProtectedDataDirFile", new File(ceDir));
        setIfPresent(loadedApk, "mDeviceProtectedDataDirFile", new File(deDir));
    }

    /**
     * Robolectric creates the app's data dirs in a temp directory before any app code we control
     * runs. Move them to the device paths: update ApplicationInfo and the LoadedApk, and drop the
     * directories ContextImpl has cached so they are recomputed.
     */
    private static void relocateDataDir(Application app, String ceDir, String deDir) {
        Context base = app.getBaseContext();
        relocate(app.getApplicationInfo(), ReflectionHelpers.getField(base, "mPackageInfo"), ceDir, deDir);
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
