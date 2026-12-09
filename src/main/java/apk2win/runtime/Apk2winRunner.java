package apk2win.runtime;

import java.io.File;
import java.io.IOException;
import java.lang.reflect.Method;
import java.net.MalformedURLException;
import java.net.URL;
import java.nio.file.Path;
import java.util.Enumeration;
import java.util.LinkedHashSet;
import java.util.Set;
import java.util.jar.JarEntry;
import java.util.jar.JarFile;
import org.junit.runners.model.FrameworkMethod;
import org.junit.runners.model.InitializationError;
import org.robolectric.RobolectricTestRunner;
import org.robolectric.internal.bytecode.InstrumentationConfiguration;
import org.robolectric.internal.bytecode.Sandbox;
import org.robolectric.internal.bytecode.SandboxClassLoader;

/**
 * Robolectric's sandbox is a child of the host class loader, and it reads class files through it.
 * Anything the host can load is therefore a second copy of the same class, and a cast between the
 * two copies fails even though both came from one file: that is how "kotlin.jvm.internal.e cannot
 * be cast to p9.c" happened, with 119 classes defined twice and the host world even seeing the
 * SDK's stub android classes instead of the real ones.
 *
 * <p>So the converted app jar is not on the host class path at all. This runner puts it on the
 * sandbox instead, at class-setup time, before any of the app's classes are loaded. The host keeps
 * its own jars (apk2win, Robolectric, the SDK stubs it needs for its own types) and nothing else.
 */
public class Apk2winRunner extends RobolectricTestRunner {
    public Apk2winRunner(Class<?> testClass) throws InitializationError {
        super(testClass);
    }

    /**
     * The app's resource paths. Robolectric looks for them as a class path resource; reading them
     * from the app's config dir instead keeps the host class path the same for every app, so all
     * apps share one class data sharing archive.
     */
    @Override
    protected java.util.Properties getBuildSystemApiProperties() {
        String config = System.getProperty("apk2win.configDir");
        if (config == null) return super.getBuildSystemApiProperties();
        java.util.Properties props = new java.util.Properties();
        try (java.io.InputStream in = java.nio.file.Files.newInputStream(
                Path.of(config, "com", "android", "tools", "test_config.properties"))) {
            props.load(in);
        } catch (IOException e) {
            throw new IllegalStateException("cannot read the app's test_config.properties", e);
        }
        return props;
    }

    /** Attaches the converted app to the sandbox, which is the only loader that will see it. */
    @Override
    protected void configureSandbox(Sandbox sandbox, FrameworkMethod method) {
        super.configureSandbox(sandbox, method);
        if (Boolean.getBoolean("apk2win.splitLoader")) return;
        ClassLoader loader = sandbox.getRobolectricClassLoader();
        if (!(loader instanceof SandboxClassLoader)) {
            System.out.println("[apk2win] unexpected sandbox loader " + loader);
            return;
        }
        String jar = System.getProperty("apk2win.appJar");
        String config = System.getProperty("apk2win.configDir");
        if (jar == null || config == null) {
            System.out.println("[apk2win] no app jar given; the app classes will not resolve");
            return;
        }
        try {
            addUrl((SandboxClassLoader) loader, Path.of(jar).toAbsolutePath().toUri().toURL());
            addUrl((SandboxClassLoader) loader, Path.of(config).toAbsolutePath().toUri().toURL());
        } catch (MalformedURLException e) {
            throw new IllegalStateException(e);
        }
    }

    /** {@code SandboxClassLoader.addURL} is protected; there is no public way in. */
    private static void addUrl(SandboxClassLoader loader, URL url) {
        try {
            Method add = SandboxClassLoader.class.getDeclaredMethod("addURL", URL.class);
            add.setAccessible(true);
            add.invoke(loader, url);
            System.out.println("[apk2win] sandbox + " + url.getPath().replace(File.separatorChar, '/'));
        } catch (ReflectiveOperationException e) {
            throw new IllegalStateException("cannot attach " + url, e);
        }
    }

    @Override
    protected InstrumentationConfiguration createClassLoaderConfig(FrameworkMethod method) {
        InstrumentationConfiguration base = super.createClassLoaderConfig(method);
        if (Boolean.getBoolean("apk2win.splitLoader")) return base;
        String appJar = System.getProperty("apk2win.appJar");
        if (appJar == null) return base;
        InstrumentationConfiguration.Builder builder = new InstrumentationConfiguration.Builder(base);
        // Off by default: Robolectric's ClassInstrumentor rewrites the converted classes, and at
        // least one of them (k2.a, a constructor that starts with a tableswitch) comes back with a
        // malformed switch ("Expecting a stackmap frame at branch target 6"). The split it fixes is
        // real, but that rewrite has to be sorted out before this can be the default.
        if (!Boolean.getBoolean("apk2win.instrumentAll")) {
            return AppAwareConfig.of(base, appJar);
        }
        Set<String> packages = appPackages();
        for (String pkg : packages) {
            builder.addInstrumentedPackage(pkg);
        }
        if (!packages.isEmpty()) {
            System.out.println("[apk2win] instrumenting " + packages.size() + " app package(s)");
        }
        return AppAwareConfig.of(builder.build(), appJar);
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
