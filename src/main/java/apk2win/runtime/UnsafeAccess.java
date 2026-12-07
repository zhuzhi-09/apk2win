package apk2win.runtime;

import java.lang.reflect.Field;
import sun.misc.Unsafe;

/**
 * A stand-in for `sun.misc.Unsafe.getUnsafe()`, which the JVM refuses to hand out.
 *
 * `getUnsafe` checks the caller's class loader and throws SecurityException unless it is the
 * bootstrap loader. On Android that check does not exist, so libraries such as
 * org.lsposed.hiddenapibypass call it freely and blow up here: HiddenApiBypass's static
 * initializer dies, and every later touch of the class reports NoClassDefFoundError. That is
 * exactly what stopped Termux from ever creating its shell session.
 *
 * The rewrite pass points `ldc sun/misc/Unsafe.class` at this class instead, so the library's
 * own reflection sequence -- getDeclaredMethod("getUnsafe") + invoke(null) -- finds the method
 * below and gets the real instance. Field name and method name are kept identical to the JDK's
 * so that a library reaching for either one works unchanged.
 *
 * Reading `theUnsafe` reflectively needs `--add-opens jdk.unsupported/sun.misc=ALL-UNNAMED`,
 * which the host launcher passes.
 */
public final class UnsafeAccess {
    /** Same name and type as the JDK field, so getDeclaredField("theUnsafe") also resolves. */
    public static final Unsafe theUnsafe = readTheUnsafe();

    private UnsafeAccess() {}

    /** Same signature as Unsafe.getUnsafe(), minus the caller check. */
    public static Unsafe getUnsafe() {
        return theUnsafe;
    }

    private static Unsafe readTheUnsafe() {
        try {
            Field f = Unsafe.class.getDeclaredField("theUnsafe");
            f.setAccessible(true);
            return (Unsafe) f.get(null);
        } catch (ReflectiveOperationException | RuntimeException e) {
            throw new ExceptionInInitializerError(e);
        }
    }
}
