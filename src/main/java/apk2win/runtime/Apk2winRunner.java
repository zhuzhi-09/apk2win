package apk2win.runtime;

import java.io.IOException;
import java.util.Enumeration;
import java.util.LinkedHashSet;
import java.util.Set;
import java.util.jar.JarEntry;
import java.util.jar.JarFile;
import org.junit.runners.model.FrameworkMethod;
import org.junit.runners.model.InitializationError;
import org.robolectric.RobolectricTestRunner;
import org.robolectric.internal.bytecode.InstrumentationConfiguration;

/**
 * Robolectric only acquires (and therefore instruments) classes in its configured packages and
 * delegates everything else to the parent class loader. A converted APK is one jar containing
 * hundreds of packages — androidx, kotlin, kotlinx and every obfuscated single-letter package of
 * the app — so without this the app ends up with two copies of itself: the instrumented one the
 * app's own code uses and a plain one the parent hands to anything that resolves a class through
 * it. Cross-copy casts then fail ("kotlin.jvm.internal.e cannot be cast to p9.c") even though the
 * two classes are the same file.
 *
 * <p>Adding every package that appears in the app's jar makes the sandbox the only source of app
 * classes. The host JVM's own packages stay with the parent: {@link
 * InstrumentationConfiguration#shouldAcquire} answers for java/javax/junit/org.robolectric before
 * it looks at these, and the trailing dot keeps "j." or "com." from swallowing them.
 */
public class Apk2winRunner extends RobolectricTestRunner {
    public Apk2winRunner(Class<?> testClass) throws InitializationError {
        super(testClass);
    }

    @Override
    protected InstrumentationConfiguration createClassLoaderConfig(FrameworkMethod method) {
        InstrumentationConfiguration.Builder builder =
                new InstrumentationConfiguration.Builder(super.createClassLoaderConfig(method));
        // Off by default: Robolectric's ClassInstrumentor rewrites the converted classes, and at
        // least one of them (k2.a, a constructor that starts with a tableswitch) comes back with a
        // malformed switch ("Expecting a stackmap frame at branch target 6"). The split it fixes is
        // real, but that rewrite has to be sorted out before this can be the default.
        if (!Boolean.getBoolean("apk2win.instrumentAll")) {
            return super.createClassLoaderConfig(method);
        }
        Set<String> packages = appPackages();
        for (String pkg : packages) {
            builder.addInstrumentedPackage(pkg);
        }
        if (!packages.isEmpty()) {
            System.out.println("[apk2win] instrumenting " + packages.size() + " app package(s)");
        }
        return builder.build();
    }

    private static Set<String> appPackages() {
        Set<String> out = new LinkedHashSet<>();
        String jar = System.getProperty("apk2win.appJar");
        if (jar == null) {
            return out;
        }
        try (JarFile file = new JarFile(jar)) {
            Enumeration<JarEntry> entries = file.entries();
            while (entries.hasMoreElements()) {
                String name = entries.nextElement().getName();
                if (!name.endsWith(".class") || name.startsWith("META-INF/")) {
                    continue;
                }
                int slash = name.lastIndexOf('/');
                if (slash <= 0) {
                    continue;
                }
                String pkg = name.substring(0, slash).replace('/', '.');
                // The trailing dot keeps a prefix from swallowing its own siblings: "org."
                // would match org.robolectric.*, which must stay with the parent class loader.
                out.add(pkg + ".");
            }
        } catch (IOException ignored) {
            return out;
        }
        return out;
    }
}
