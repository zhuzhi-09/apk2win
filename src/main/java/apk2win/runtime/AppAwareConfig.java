package apk2win.runtime;

import java.io.IOException;
import java.lang.reflect.Field;
import java.util.Collection;
import java.util.HashSet;
import java.util.Map;
import java.util.Set;
import java.util.jar.JarEntry;
import java.util.jar.JarFile;
import org.robolectric.internal.bytecode.InstrumentationConfiguration;
import org.robolectric.internal.bytecode.MethodRef;

/**
 * Robolectric refuses to acquire {@code kotlin.} — its own test framework links a Kotlin runtime,
 * and it wants the app and the framework to share the host's copy. That assumption is what a test
 * harness can make; an app runner cannot, because the converted APK carries the Kotlin stdlib its
 * own bytecode was compiled against, and the app jar is deliberately not on the host class path
 * (see {@link Apk2winRunner}). Without this the sandbox delegates every kotlin class to a parent
 * that has none and the app dies on {@code NoClassDefFoundError: kotlin/jvm/internal/l}.
 *
 * <p>Everything else Robolectric decides — its class-name translations, the intercepts, the other
 * packages it declines to acquire — is kept as is. Widening this further is not free: F-Droid ships
 * part of {@code org.bouncycastle}, and acquiring half of a package makes its package-private
 * classes come from two loaders at once (IllegalAccessError).
 */
final class AppAwareConfig extends InstrumentationConfiguration {
    /** The one package this runner overrides, and only for classes the app jar actually has. */
    private static final String KOTLIN = "kotlin.";

    private final InstrumentationConfiguration base;
    private final Set<String> appKotlin;

    private AppAwareConfig(InstrumentationConfiguration base, Set<String> appKotlin) {
        super(translations(base), methodsToIntercept(base), field(base, "instrumentedPackages"),
                field(base, "instrumentedClasses"), field(base, "classesToNotInstrument"),
                field(base, "classesToNotAcquire"), field(base, "packagesToNotAcquire"),
                field(base, "packagesToNotInstrument"), regex(base));
        this.base = base;
        this.appKotlin = appKotlin;
    }

    /** Wraps a configuration so the app's own Kotlin classes are acquired by the sandbox. */
    static InstrumentationConfiguration of(InstrumentationConfiguration base, String appJar) {
        Set<String> classes = new HashSet<>();
        try (JarFile jar = new JarFile(appJar)) {
            for (JarEntry e : java.util.Collections.list(jar.entries())) {
                String name = e.getName();
                if (name.endsWith(".class") && name.startsWith("kotlin/")) {
                    classes.add(name.substring(0, name.length() - 6).replace('/', '.'));
                }
            }
        } catch (IOException e) {
            throw new IllegalStateException("cannot read " + appJar, e);
        }
        System.out.println("[apk2win] app-aware config: " + classes.size() + " kotlin classes");
        return new AppAwareConfig(base, classes);
    }

    @Override
    public boolean shouldAcquire(String className) {
        return (className.startsWith(KOTLIN) && appKotlin.contains(className)) || base.shouldAcquire(className);
    }

    @SuppressWarnings("unchecked")
    private static Collection<String> field(InstrumentationConfiguration c, String name) {
        try {
            Field f = InstrumentationConfiguration.class.getDeclaredField(name);
            f.setAccessible(true);
            return (Collection<String>) f.get(c);
        } catch (ReflectiveOperationException e) {
            throw new IllegalStateException(e);
        }
    }

    @SuppressWarnings("unchecked")
    private static Map<String, String> translations(InstrumentationConfiguration c) {
        try {
            Field f = InstrumentationConfiguration.class.getDeclaredField("classNameTranslations");
            f.setAccessible(true);
            return (Map<String, String>) f.get(c);
        } catch (ReflectiveOperationException e) {
            throw new IllegalStateException(e);
        }
    }

    @SuppressWarnings("unchecked")
    private static Collection<MethodRef> methodsToIntercept(InstrumentationConfiguration c) {
        try {
            Field f = InstrumentationConfiguration.class.getDeclaredField("interceptedMethods");
            f.setAccessible(true);
            return (Collection<MethodRef>) f.get(c);
        } catch (ReflectiveOperationException e) {
            throw new IllegalStateException(e);
        }
    }

    private static String regex(InstrumentationConfiguration c) {
        try {
            Field f = InstrumentationConfiguration.class.getDeclaredField("classesToNotInstrumentRegex");
            f.setAccessible(true);
            String s = (String) f.get(c);
            return s == null ? "" : s;
        } catch (ReflectiveOperationException e) {
            throw new IllegalStateException(e);
        }
    }
}
