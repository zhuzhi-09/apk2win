package apk2win.runtime;

import java.io.File;
import java.util.concurrent.ConcurrentHashMap;

/**
 * The app's view of native code. The launcher rewrites {@code native} methods and
 * {@code System.loadLibrary} calls in app classes to come here; the work is done by a2w_native.dll,
 * which runs the app's arm64-v8a libraries in an emulated CPU with an emulated JNIEnv.
 */
public final class NativeBridge {
    private NativeBridge() {}

    private static volatile boolean dllLoaded;

    /** A resolved native method: its guest address and how to pass its arguments. */
    private record Target(long fn, String shorty, char[] params) {}

    private static final ConcurrentHashMap<String, Target> TARGETS = new ConcurrentHashMap<>();

    private static native void load0(String hostPath);
    private static native long find(String className, String name, String desc);
    private static native long callJ(long fn, String shorty, Object thiz, long[] raw, Object[] refs);
    private static native Object callL(long fn, String shorty, Object thiz, long[] raw, Object[] refs);
    private static native boolean waitMainLooper(int ms);
    private static native int pollMainLooper();
    static native void surfaceSize(long id, int w, int h);
    static native long frameSeq();
    static native long frameSize(long id);
    static native boolean copyFrame(long id, int[] out);

    private static native void mount(String guestPath, String hostPath);
    /**
     * Asked by native code the first time a thread calls in: the Java main thread alone runs as the
     * guest's main thread, so the per-thread state native code keeps there (Flutter's platform
     * MessageLoop) is always its own.
     */
    static boolean isMainThread() {
        android.os.Looper main = android.os.Looper.getMainLooper();
        return main != null && main.getThread() == Thread.currentThread();
    }

    /**
     * Native text rendering (Skia's Android font manager) reads /system/etc/fonts.xml and
     * /system/fonts. Robolectric's native runtime unpacks the Android fonts, fonts.xml included,
     * into the temp folder; show them there.
     */
    private static void mountFonts() {
        if (Boolean.getBoolean("apk2win.noSystemFonts")) return;
        File dir = null;
        String prop = System.getProperty("robolectric.nativeruntime.fontdir");
        if (prop != null && new File(prop, "fonts.xml").isFile()) dir = new File(prop);
        if (dir == null) {
            File[] cands = new File(System.getProperty("java.io.tmpdir"), "robolectric-nativeruntime-assets")
                    .listFiles(f -> f.getName().startsWith("fonts-") && new File(f, ".complete").isFile());
            if (cands != null) {
                java.util.Arrays.sort(cands, java.util.Comparator.comparingLong(File::lastModified).reversed());
                for (File c : cands) {
                    if (new File(c, "fonts/fonts.xml").isFile()) {
                        dir = new File(c, "fonts");
                        break;
                    }
                }
            }
        }
        if (dir == null) {
            System.err.println("[apk2win] no Android fonts found; native text will be missing");
            return;
        }
        try {
            if (SystemFonts.apply(dir.toPath(), SystemFonts.misansDir())) System.err.println("[apk2win] system font: MiSans");
        } catch (Exception e) {
            System.err.println("[apk2win] system font not set: " + e);
        }
        mount("/system/fonts", dir.getAbsolutePath());
        mount("/system/etc/fonts.xml", new File(dir, "fonts.xml").getAbsolutePath());
    }

    /** The CA folder the launcher writes (SystemCerts) at Android's two locations for it. */
    private static void mountCerts() {
        String home = System.getenv("APK2WIN_HOME");
        if (home == null) return;
        File dir = new File(home, ".cache/cacerts");
        if (!dir.isDirectory()) {
            System.err.println("[apk2win] no CA certificates; native TLS cannot verify servers");
            return;
        }
        mount("/system/etc/security/cacerts", dir.getAbsolutePath());
        mount("/apex/com.android.conscrypt/cacerts", dir.getAbsolutePath());
    }

    static boolean loaded() {
        return dllLoaded;
    }

    /** ANativeWindow_fromSurface: the id GlSurfaces gave this Surface (called from native code). */
    static long surfaceId(android.view.Surface surface) {
        return GlSurfaces.idOf(surface);
    }

    /** AAssetManager_open: the whole asset, or null if there is none (called from native code). */
    static byte[] readAsset(android.content.res.AssetManager am, String name) {
        try (java.io.InputStream in = am.open(name)) {
            return in.readAllBytes();
        } catch (Throwable e) {
            return null;
        }
    }

    /** AAssetManager_openDir: the folder's entries, one per line (called from native code). */
    static byte[] listAssets(android.content.res.AssetManager am, String dir) {
        try {
            String[] names = am.list(dir);
            return names == null ? new byte[0]
                    : String.join("\n", names).getBytes(java.nio.charset.StandardCharsets.UTF_8);
        } catch (Throwable e) {
            return new byte[0];
        }
    }

    private static volatile boolean watcherStarted;

    /**
     * On Android the main thread's ALooper is the native side of the Java main Looper, so
     * descriptors that native code adds to it (Flutter's platform task timer) get serviced by the
     * main loop. Here a daemon thread waits in native code until one is ready and has the main
     * thread run the callbacks.
     */
    private static void startLooperWatcher() {
        if (watcherStarted) return;
        synchronized (NativeBridge.class) {
            if (watcherStarted) return;
            watcherStarted = true;
        }
        android.os.Handler main = new android.os.Handler(android.os.Looper.getMainLooper());
        java.util.concurrent.atomic.AtomicBoolean posted = new java.util.concurrent.atomic.AtomicBoolean();
        Thread t = new Thread(() -> {
            try {
                while (true) {
                    if (!waitMainLooper(1000)) continue;
                    if (posted.compareAndSet(false, true)) {
                        main.post(() -> {
                            try {
                                pollMainLooper();
                            } finally {
                                posted.set(false);
                            }
                        });
                    }
                    // Still ready until the main thread has run the callbacks.
                    while (posted.get()) Thread.sleep(1);
                }
            } catch (InterruptedException e) {
                Thread.currentThread().interrupt();
            }
        }, "apk2win-alooper");
        t.setDaemon(true);
        t.start();
    }

    private static void ensureDll() {
        if (dllLoaded) return;
        synchronized (NativeBridge.class) {
            if (dllLoaded) return;
            String dll = System.getProperty("apk2win.nativeDll");
            if (dll == null || !new File(dll).isFile()) {
                throw new UnsatisfiedLinkError("apk2win: native runtime (a2w_native.dll) not found: " + dll);
            }
            System.load(dll);
            mountFonts();
            mountCerts();
            dllLoaded = true;
        }
    }

    /** System.loadLibrary("foo"): lib/arm64/libfoo.so of the installed app. */
    public static void loadLibrary(String name) {
        String dir = System.getProperty("apk2win.nativeLibDir", "");
        File so = new File(dir, "lib" + name + ".so");
        for (File added : AppClassLoader.nativeLibraryDirectories()) { // dynamic-so folders the app added
            File candidate = new File(added, "lib" + name + ".so");
            if (!so.isFile() && candidate.isFile()) so = candidate;
        }
        System.err.println("[apk2win] loadLibrary " + name + " -> " + so);
        if (!so.isFile()) {
            throw new UnsatisfiedLinkError("dlopen failed: library \"lib" + name + ".so\" not found in " + dir);
        }
        loadFile(so);
    }

    /** System.load(path): an absolute Android path, resolved inside the virtual root. */
    public static void load(String path) {
        File so = new File(path);
        if (!so.isFile()) throw new UnsatisfiedLinkError("dlopen failed: library \"" + path + "\" not found");
        loadFile(so);
    }

    public static void runtimeLoadLibrary(Runtime runtime, String name) {
        loadLibrary(name);
    }

    public static void runtimeLoad(Runtime runtime, String path) {
        load(path);
    }

    private static void loadFile(File so) {
        ensureDll();
        long t0 = System.nanoTime();
        try {
            load0(so.getAbsolutePath());
            startLooperWatcher();
        } catch (Throwable e) {
            // The app's own error path turns this into a dialog, which no headless run ever sees.
            System.err.println("[apk2win] load " + so + " failed: " + e);
            throw e;
        }
        System.out.printf("[apk2win] loaded %s (arm64) in %d ms%n", so.getName(), (System.nanoTime() - t0) / 1_000_000);
    }

    /** Body of every rewritten native method. */
    public static Object invoke(String owner, String name, String desc, Object thiz, Object[] args) {
        String key = owner + '.' + name + desc;
        Target t = TARGETS.get(key);
        if (t == null) {
            ensureDll();
            long fn = find(owner, name, desc);
            if (fn == 0) {
                throw new UnsatisfiedLinkError("No implementation found for " + desc.replace('/', '.') + " "
                        + owner.replace('/', '.') + "." + name);
            }
            t = shorty(fn, desc);
            TARGETS.put(key, t);
        }
        long[] raw = new long[args.length];
        Object[] refs = null;
        for (int i = 0; i < args.length; i++) {
            Object a = args[i];
            switch (t.params[i]) {
                case 'Z' -> raw[i] = ((Boolean) a) ? 1 : 0;
                case 'B' -> raw[i] = (Byte) a;
                case 'C' -> raw[i] = (Character) a;
                case 'S' -> raw[i] = (Short) a;
                case 'I' -> raw[i] = (Integer) a;
                case 'J' -> raw[i] = (Long) a;
                case 'F' -> raw[i] = Float.floatToRawIntBits((Float) a) & 0xffffffffL;
                case 'D' -> raw[i] = Double.doubleToRawLongBits((Double) a);
                default -> {
                    if (refs == null) refs = new Object[args.length];
                    refs[i] = a;
                }
            }
        }
        char ret = t.shorty.charAt(0);
        if (ret == 'L') return callL(t.fn, t.shorty, thiz, raw, refs);
        long r = callJ(t.fn, t.shorty, thiz, raw, refs);
        return switch (ret) {
            case 'Z' -> r != 0;
            case 'B' -> (byte) r;
            case 'C' -> (char) r;
            case 'S' -> (short) r;
            case 'I' -> (int) r;
            case 'J' -> r;
            case 'F' -> Float.intBitsToFloat((int) r);
            case 'D' -> Double.longBitsToDouble(r);
            default -> null;
        };
    }

    /** "(ILjava/lang/String;[B)V" -> shorty "VILL". */
    private static Target shorty(long fn, String desc) {
        StringBuilder params = new StringBuilder();
        int i = 1;
        char ret = 'V';
        boolean inRet = false;
        while (i < desc.length()) {
            char c = desc.charAt(i);
            if (c == ')') {
                inRet = true;
                i++;
                continue;
            }
            char t = c;
            while (desc.charAt(i) == '[') {
                t = 'L';
                i++;
            }
            if (desc.charAt(i) == 'L') {
                t = 'L';
                i = desc.indexOf(';', i);
            }
            i++;
            if (inRet) {
                ret = t;
                break;
            }
            params.append(t);
        }
        return new Target(fn, ret + params.toString(), params.toString().toCharArray());
    }
}
