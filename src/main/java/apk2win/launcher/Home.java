package apk2win.launcher;

import java.io.IOException;
import java.net.URISyntaxException;
import java.nio.file.Files;
import java.nio.file.Path;
import java.nio.file.Paths;

/** Locations inside the apk2win install folder. */
final class Home {
    /** Robolectric's android-all jar for SDK 35; must match robolectric 4.18.1. */
    static final String ANDROID_ALL_JAR = "android-all-instrumented-15-robolectric-14663667-2-i7.jar";

    final Path dir;

    private Home(Path dir) {
        this.dir = dir;
    }

    /**
     * The install folder: APK2WIN_HOME if set, else the first directory holding .deps, searching
     * up from the working directory and then from this jar's location (so shortcuts work).
     */
    static Home locate() {
        String env = System.getenv("APK2WIN_HOME");
        if (env != null) return new Home(Paths.get(env).toAbsolutePath());
        Path found = searchUp(Paths.get("").toAbsolutePath());
        if (found == null) {
            try {
                Path jar = Paths.get(Home.class.getProtectionDomain().getCodeSource().getLocation().toURI());
                found = searchUp(jar);
            } catch (URISyntaxException | SecurityException ignored) {
                // fall through
            }
        }
        return new Home(found != null ? found : Paths.get("").toAbsolutePath());
    }

    private static Path searchUp(Path from) {
        for (Path d = from; d != null; d = d.getParent()) {
            if (Files.isDirectory(d.resolve(".deps"))) return d;
        }
        return null;
    }

    Path deps() {
        return dir.resolve(".deps");
    }

    /** The native runtime (arm64 emulation), built from native/ with cargo. */
    Path nativeDll() {
        return dir.resolve("native/target/release/a2w_native.dll");
    }

    Path androidAll() throws IOException {
        Path jar = deps().resolve(ANDROID_ALL_JAR);
        if (!Files.isRegularFile(jar)) throw new IOException("missing " + jar + " (see README for the download)");
        return jar;
    }

    /**
     * Robolectric resolves a few android.* classes (e.g. Application for @Config defaults) outside
     * its sandbox, so the plain classpath needs a non-instrumented android.jar, as in a normal
     * Gradle Robolectric setup. The SDK's stub jar is copied into .deps on first use.
     */
    Path androidStubs() throws IOException {
        Path stubs = deps().resolve("android-35-stubs.jar");
        if (!Files.isRegularFile(stubs)) {
            String sdk = System.getenv("ANDROID_HOME");
            if (sdk == null) sdk = System.getenv("ANDROID_SDK_ROOT");
            if (sdk == null) sdk = "D:/DevTools/android-sdk";
            Path src = Paths.get(sdk, "platforms", "android-35", "android.jar");
            if (!Files.isRegularFile(src)) throw new IOException("missing " + stubs + " and no SDK at " + src);
            Files.copy(src, stubs);
        }
        return stubs;
    }

    Path rootfs() {
        return dir.resolve("rootfs");
    }

    Path cache() throws IOException {
        return Files.createDirectories(dir.resolve(".cache"));
    }

    Path tmp() throws IOException {
        return Files.createDirectories(cache().resolve("tmp"));
    }

    Path logs() throws IOException {
        return Files.createDirectories(cache().resolve("logs"));
    }
}
