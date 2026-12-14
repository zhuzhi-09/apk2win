package apk2win.runtime;

import android.content.BroadcastReceiver;
import android.content.ComponentName;
import android.content.Intent;
import android.content.IntentFilter;
import java.io.File;
import java.nio.file.Paths;
import org.robolectric.annotation.Implementation;
import org.robolectric.annotation.Implements;
import org.robolectric.shadows.ShadowContextImpl;

/**
 * ContextImpl overrides the app cannot live without.
 *
 * <p>getDatabasePath: Robolectric's own Windows workaround splits the name on '\' only, so an
 * absolute path written with '/' (a drive-qualified path, or an Android path the app assembled
 * itself) reaches {@code substring(0, -1)} and dies with StringIndexOutOfBoundsException.
 *
 * <p>startService/startForegroundService: Robolectric only records the intent, so no service ever
 * runs; hand them to {@link AppServices} instead.
 */
@Implements(className = "android.app.ContextImpl", isInAndroidSdk = false)
public class ShadowAppContext extends ShadowContextImpl {
    private static final java.util.Map<File, android.content.SharedPreferences> PREFS =
            new java.util.concurrent.ConcurrentHashMap<>();

    @org.robolectric.annotation.RealObject
    private android.content.Context realContext;

    /**
     * Termux asks for its preferences in the first statement of {@code onCreate}. AOSP guards that
     * call with {@code UserManager.isUserUnlockingOrUnlocked(myUserId)}; Robolectric answers from a
     * per-user state table that stays "locked" no matter what {@code setUserUnlocked} does, and the
     * guard cannot be reached from outside. Build the SharedPreferences here instead — the guard
     * protects a disk that nothing on this host encrypts.
     */
    @Implementation
    @Override
    protected android.content.SharedPreferences getSharedPreferences(String name, int mode) {
        File dir = new File(realContext.getDataDir(), "shared_prefs");
        dir.mkdirs();
        File file = new File(dir, name + ".xml");
        return PREFS.computeIfAbsent(file, f -> openPreferences(f, mode));
    }

    /**
     * Termux finds its own context with {@code createPackageContext("com.termux", 0)} and calls
     * {@code System.exit} when that comes back null. Robolectric has no package-manager entry for
     * the package it was asked to launch by hand, so the lookup succeeds for our own package.
     */
    @Implementation
    public android.content.Context createPackageContext(String packageName, int flags)
            throws android.content.pm.PackageManager.NameNotFoundException {
        System.err.println("[apk2win] createPackageContext(" + packageName + ") for "
                + realContext.getPackageName());
        if (packageName.equals(realContext.getPackageName())) {
            return realContext;
        }
        throw new android.content.pm.PackageManager.NameNotFoundException(packageName);
    }

    /**
     * The package manager fills the hidden {@code primaryCpuAbi} for apps with native code, and
     * NetEase Cloud Music reads it in {@code attachBaseContext} (before any later fix-up could run).
     */
    @Implementation
    public android.content.pm.ApplicationInfo getApplicationInfo() {
        Object loadedApk = org.robolectric.util.ReflectionHelpers.getField(realContext, "mPackageInfo");
        android.content.pm.ApplicationInfo info =
                org.robolectric.util.ReflectionHelpers.callInstanceMethod(loadedApk, "getApplicationInfo");
        if (org.robolectric.util.ReflectionHelpers.getField(info, "primaryCpuAbi") == null && hasNativeLibs()) {
            org.robolectric.util.ReflectionHelpers.setField(info, "primaryCpuAbi", "arm64-v8a"); // hidden field
        }
        return info;
    }

    /** Puts the app's storage at the device paths before its context exists (AppStorage). */
    @Implementation
    protected static android.content.Context createAppContext(
            @org.robolectric.annotation.ClassName("android.app.ActivityThread") Object mainThread,
            @org.robolectric.annotation.ClassName("android.app.LoadedApk") Object loadedApk) {
        // First thing in the app's life: the ABI, which ReLinker reads in attachBaseContext to
        // pick a library directory (Robolectric's android-all would otherwise say armeabi-v7a).
        DeviceAbi.apply();
        AppStorage.beforeAppContext(loadedApk);
        try {
            ClassLoader l = ShadowAppContext.class.getClassLoader();
            return org.robolectric.util.ReflectionHelpers.callStaticMethod(
                    Class.forName("android.app.ContextImpl", false, l),
                    "$$robo$$android_app_ContextImpl$createAppContext",
                    org.robolectric.util.ReflectionHelpers.ClassParameter.from(
                            Class.forName("android.app.ActivityThread", false, l), mainThread),
                    org.robolectric.util.ReflectionHelpers.ClassParameter.from(
                            Class.forName("android.app.LoadedApk", false, l), loadedApk));
        } catch (ClassNotFoundException e) {
            throw new IllegalStateException(e);
        }
    }

    /** The package manager, with the app's own signing certificates filled in (see AppSignatures). */
    @Implementation
    public android.content.pm.PackageManager getPackageManager() {
        android.content.pm.PackageManager pm = org.robolectric.util.ReflectionHelpers.callInstanceMethod(
                realContext, "$$robo$$android_app_ContextImpl$getPackageManager");
        AppSignatures.install(pm, realContext.getPackageName());
        return pm;
    }

    /** The sandbox loader, wrapped so the app finds Android's {@code pathList} on it. */
    @Implementation
    public ClassLoader getClassLoader() {
        Object own = org.robolectric.util.ReflectionHelpers.getField(realContext, "mClassLoader");
        Object loadedApk = org.robolectric.util.ReflectionHelpers.getField(realContext, "mPackageInfo");
        ClassLoader base = own != null ? (ClassLoader) own
                : loadedApk != null ? org.robolectric.util.ReflectionHelpers.callInstanceMethod(loadedApk, "getClassLoader")
                : ShadowAppContext.class.getClassLoader();
        return base instanceof AppClassLoader ? base : AppClassLoader.wrap(base);
    }

    private static boolean hasNativeLibs() {
        File[] libs = new File(System.getProperty("apk2win.nativeLibDir", "")).listFiles((d, n) -> n.endsWith(".so"));
        return libs != null && libs.length > 0;
    }

    private static android.content.SharedPreferences openPreferences(File file, int mode) {
        try {
            Class<?> impl = Class.forName("android.app.SharedPreferencesImpl", true,
                    ShadowAppContext.class.getClassLoader());
            java.lang.reflect.Constructor<?> constructor =
                    impl.getDeclaredConstructor(File.class, int.class);
            constructor.setAccessible(true);
            return (android.content.SharedPreferences) constructor.newInstance(file, mode);
        } catch (ReflectiveOperationException e) {
            throw new IllegalStateException("cannot open " + file, e);
        }
    }

    private static final java.util.Set<BroadcastReceiver> WATCHED =
            java.util.Collections.newSetFromMap(new java.util.WeakHashMap<>());
    private static final java.util.Set<Integer> APPROVED = java.util.concurrent.ConcurrentHashMap.newKeySet();

    @Implementation
    @Override
    public File getDatabasePath(String name) {
        if (File.separatorChar == '\\' && !name.contains("\\") && Paths.get(name).isAbsolute()) {
            System.err.println("[apk2win] database path needs separator fix: " + name);
            return super.getDatabasePath(name.replace('/', '\\'));
        }
        return super.getDatabasePath(name);
    }

    @Implementation
    @Override
    protected ComponentName startService(Intent service) {
        ComponentName component = AppServices.start(service);
        return component != null ? component : super.startService(service);
    }

    @Implementation
    @Override
    protected ComponentName startForegroundService(Intent service) {
        ComponentName component = AppServices.start(service);
        return component != null ? component : super.startForegroundService(service);
    }

    @Implementation
    @Override
    public boolean bindService(Intent service, android.content.ServiceConnection connection, int flags) {
        return AppServices.bind(service, connection, flags) || super.bindService(service, connection, flags);
    }

    @Implementation
    @Override
    protected boolean stopService(Intent service) {
        return AppServices.stop(service) || super.stopService(service);
    }

    @Implementation
    @Override
    protected Intent registerReceiver(BroadcastReceiver receiver, IntentFilter filter, int flags) {
        Intent sticky = super.registerReceiver(receiver, filter, flags);
        watch(receiver, filter);
        return sticky;
    }

    @Implementation
    @Override
    protected Intent registerReceiver(BroadcastReceiver receiver, IntentFilter filter) {
        Intent sticky = super.registerReceiver(receiver, filter);
        watch(receiver, filter);
        return sticky;
    }

    @Implementation
    @Override
    protected Intent registerReceiver(BroadcastReceiver receiver, IntentFilter filter, String permission,
            android.os.Handler handler) {
        Intent sticky = super.registerReceiver(receiver, filter, permission, handler);
        watch(receiver, filter);
        return sticky;
    }

    @Implementation
    @Override
    protected Intent registerReceiver(BroadcastReceiver receiver, IntentFilter filter, String permission,
            android.os.Handler handler, int flags) {
        Intent sticky = super.registerReceiver(receiver, filter, permission, handler, flags);
        watch(receiver, filter);
        return sticky;
    }

    /** Replies to install handshakes the host has no system installer to answer. */
    private static void watch(BroadcastReceiver receiver, IntentFilter filter) {
        if (filter == null || !filter.hasAction(AppInstaller.PREAPPROVAL_ACTION)) {
            return;
        }
        if (!WATCHED.add(receiver)) {
            return;
        }
        int sessionId = sessionIdOf(receiver);
        if (!APPROVED.add(sessionId)) {
            // The commit callback is the app's own to handle; answering it too would fake a
            // successful install the host never performed.
            System.out.println("[apk2win] install handshake for session " + sessionId + " left to commit");
            return;
        }
        System.out.println("[apk2win] install handshake registered by "
                + receiver.getClass().getName());
        AppInstaller.approveSoon(sessionId);
    }

    /**
     * The receiver carries the session it waits for in a private field, so read it instead of
     * guessing: a mismatched id is silently ignored by the app and would simply hang again.
     */
    private static int sessionIdOf(BroadcastReceiver receiver) {
        try {
            java.lang.reflect.Field field = receiver.getClass().getDeclaredField("sessionId");
            field.setAccessible(true);
            return field.getInt(receiver);
        } catch (ReflectiveOperationException e) {
            System.err.println("[apk2win] cannot read install session id: " + e);
            return -1;
        }
    }
}
