package apk2win.runtime;

import android.os.Build;

/**
 * The ABI the virtual device reports, which has to be arm64-v8a before any application code runs.
 *
 * <p>Robolectric's android-all build describes a 32-bit device: its {@code ro.product.cpu.abilist}
 * holds {@code armeabi-v7a}, so {@link Build#SUPPORTED_ABIS} comes out as that one entry and
 * {@link Build#CPU_ABI} with it. NetEase Cloud Music hands those to ReLinker, which then looks for
 * {@code armeabi-v7a} copies of libraries the app only ships for arm64 ("Looked for:
 * [armeabi-v7a]"). apk2win runs arm64 code, so the device must say so.
 *
 * <p>Both the properties and the already-computed fields are set: the properties because
 * anything reading {@code SystemProperties} directly has to agree, and the fields because
 * {@link Build} may have been initialized (by Robolectric, long before the app starts) and would
 * otherwise keep the values it computed then.
 */
final class DeviceAbi {
    private static final String ARM64 = "arm64-v8a";

    private DeviceAbi() {}

    static void apply() {
        try {
            // Run Build's static initializer first (if it has not run yet), then look at what the
            // framework computed: that is what the app would see without this fix.
            Class<?> build = Class.forName("android.os.Build", true, DeviceAbi.class.getClassLoader());
            System.out.println("[apk2win] framework ABI: " + describe(build));

            // A 64-bit-only device: one ABI in the merged and 64-bit lists, an empty 32-bit list
            // (Android's own {@code ro.product.cpu.abilist*} layout on such a device).
            setProperty("ro.product.cpu.abilist", ARM64);
            setProperty("ro.product.cpu.abilist64", ARM64);
            setProperty("ro.product.cpu.abilist32", "");
            setProperty("ro.product.cpu.abi", ARM64);
            setProperty("ro.product.cpu.abi2", "");

            // The fields are what application code reads, and Build may have computed them long
            // before the app started, so set them too.
            setStatic(build, "SUPPORTED_ABIS", new String[] {ARM64});
            setStatic(build, "SUPPORTED_64_BIT_ABIS", new String[] {ARM64});
            setStatic(build, "SUPPORTED_32_BIT_ABIS", new String[0]);
            setStatic(build, "CPU_ABI", ARM64);
            setStatic(build, "CPU_ABI2", "");

            // Read back through the fields, not the compiled-in constants, so the log shows what
            // the app will actually see.
            System.out.println("[apk2win] device ABI: " + describe(build));
        } catch (Throwable t) {
            System.err.println("[apk2win] cannot report the device ABI: " + t);
        }
    }

    private static String describe(Class<?> build) throws ReflectiveOperationException {
        return "SUPPORTED_ABIS=" + readStatic(build, "SUPPORTED_ABIS")
                + " SUPPORTED_64_BIT_ABIS=" + readStatic(build, "SUPPORTED_64_BIT_ABIS")
                + " SUPPORTED_32_BIT_ABIS=" + readStatic(build, "SUPPORTED_32_BIT_ABIS")
                + " CPU_ABI=" + readStatic(build, "CPU_ABI")
                + " CPU_ABI2=" + readStatic(build, "CPU_ABI2");
    }

    private static String readStatic(Class<?> owner, String name) throws ReflectiveOperationException {
        Object value = owner.getField(name).get(null);
        if (value instanceof Object[] array) {
            StringBuilder out = new StringBuilder("[");
            for (Object o : array) {
                out.append(out.length() > 1 ? ", " : "").append(o);
            }
            return out.append(']').toString();
        }
        return String.valueOf(value);
    }

    private static void setProperty(String key, String value) {
        try {
            Class<?> props = Class.forName("android.os.SystemProperties", true, DeviceAbi.class.getClassLoader());
            props.getMethod("set", String.class, String.class).invoke(null, key, value);
        } catch (ReflectiveOperationException e) {
            System.err.println("[apk2win] cannot set " + key + ": " + e);
        }
    }

    private static void setStatic(Class<?> owner, String name, Object value) throws ReflectiveOperationException {
        java.lang.reflect.Field field = owner.getField(name);
        field.setAccessible(true);
        field.set(null, value);
    }
}
