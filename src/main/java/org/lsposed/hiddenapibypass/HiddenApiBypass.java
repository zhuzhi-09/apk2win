package org.lsposed.hiddenapibypass;

import java.lang.reflect.Constructor;
import java.lang.reflect.Executable;
import java.lang.reflect.Field;
import java.lang.reflect.InvocationTargetException;
import java.lang.reflect.Method;
import java.lang.reflect.Modifier;
import java.util.ArrayList;
import java.util.Arrays;
import java.util.List;
import java.util.Map;

/**
 * Stand-in for LSPosed's HiddenApiBypass, found by the sandbox before the copy inside the app.
 *
 * <p>The real library walks ART's own Class and ArtMethod structures with {@code Unsafe} raw
 * reads. On HotSpot those addresses are garbage and the JVM dies with an access violation (NetEase
 * Cloud Music, at startup). There is no hidden-API enforcement here to get around, so the same API
 * over plain reflection is exactly what the library would amount to.
 */
public final class HiddenApiBypass {
    private HiddenApiBypass() {}

    public static boolean addHiddenApiExemptions(String... signaturePrefixes) {
        return true;
    }

    public static boolean setHiddenApiExemptions(String... signaturePrefixes) {
        return true;
    }

    public static boolean clearHiddenApiExemptions() {
        return true;
    }

    public static List<Executable> getDeclaredMethods(Class<?> clazz) {
        List<Executable> all = new ArrayList<>(Arrays.asList(clazz.getDeclaredMethods()));
        all.addAll(Arrays.asList(clazz.getDeclaredConstructors()));
        return all;
    }

    public static Method getDeclaredMethod(Class<?> clazz, String methodName, Class<?>... parameterTypes)
            throws NoSuchMethodException {
        return clazz.getDeclaredMethod(methodName, parameterTypes);
    }

    public static Constructor<?> getDeclaredConstructor(Class<?> clazz, Class<?>... parameterTypes)
            throws NoSuchMethodException {
        return clazz.getDeclaredConstructor(parameterTypes);
    }

    public static List<Field> getInstanceFields(Class<?> clazz) {
        return fields(clazz, false);
    }

    public static List<Field> getStaticFields(Class<?> clazz) {
        return fields(clazz, true);
    }

    public static Object invoke(Class<?> clazz, Object thiz, String methodName, Object... args)
            throws NoSuchMethodException, InvocationTargetException, IllegalAccessException {
        if (thiz != null && !clazz.isInstance(thiz)) {
            throw new IllegalArgumentException("this object is not an instance of the given class");
        }
        for (Method m : clazz.getDeclaredMethods()) {
            if (m.getName().equals(methodName) && accepts(m.getParameterTypes(), args)) {
                m.setAccessible(true);
                return m.invoke(thiz, args);
            }
        }
        throw new NoSuchMethodException("Cannot find matching method");
    }

    public static Object newInstance(Class<?> clazz, Object... initargs)
            throws NoSuchMethodException, IllegalAccessException, InvocationTargetException, InstantiationException {
        for (Constructor<?> c : clazz.getDeclaredConstructors()) {
            if (accepts(c.getParameterTypes(), initargs)) {
                c.setAccessible(true);
                return c.newInstance(initargs);
            }
        }
        throw new NoSuchMethodException("Cannot find matching constructor");
    }

    private static List<Field> fields(Class<?> clazz, boolean statics) {
        List<Field> out = new ArrayList<>();
        for (Field f : clazz.getDeclaredFields()) {
            if (Modifier.isStatic(f.getModifiers()) == statics) out.add(f);
        }
        return out;
    }

    private static final Map<Class<?>, Class<?>> BOXES = Map.of(
            boolean.class, Boolean.class, byte.class, Byte.class, char.class, Character.class,
            short.class, Short.class, int.class, Integer.class, long.class, Long.class,
            float.class, Float.class, double.class, Double.class);

    private static boolean accepts(Class<?>[] params, Object[] args) {
        if (params.length != args.length) return false;
        for (int i = 0; i < params.length; i++) {
            Class<?> p = params[i];
            if (args[i] == null) {
                if (p.isPrimitive()) return false;
            } else if (!(p.isPrimitive() ? BOXES.get(p) : p).isInstance(args[i])) {
                return false;
            }
        }
        return true;
    }
}
