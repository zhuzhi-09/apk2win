package apk2win.runtime;

/**
 * System properties as an app reads them on Android. The converter routes the app's own
 * {@code System.getProperty} calls here (PathCallRewriter); the JDK and the framework keep seeing
 * the host's values.
 *
 * <p>Only properties an app is known to branch on are changed. {@code java.vm.version}: every
 * MultiDex copy (androidx, NetEase Yidun's com.netease.nis.wrapper.multidex) treats a VM matching
 * {@code \d+\.\d+(\.\d+)?} with version 2.1 or later as loading all dex files itself and returns.
 * The host's "21.0.13+11-LTS" does not match, so MultiDex goes on to patch
 * {@code BaseDexClassLoader.pathList}, which our class loader does not have, and throws.
 */
public final class AndroidProps {
    private AndroidProps() {}

    /** What ART reports since Android 5. */
    static final String VM_VERSION = "2.1.0";

    public static String getProperty(String key) {
        if ("java.vm.version".equals(key)) return VM_VERSION;
        return System.getProperty(key);
    }

    public static String getProperty(String key, String def) {
        if ("java.vm.version".equals(key)) return VM_VERSION;
        return System.getProperty(key, def);
    }
}
