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
     * Robolectric's dependency dir for the app host. By default it holds the framework rewritten
     * by {@link LeanFramework} (built here on first use, and again when the source jar, the
     * shadow jars or the rewrite change); -Dapk2win.leanFramework=false uses the stock jar.
     *
     * <p>Each build goes to a directory of its own, named after what it was built from
     * (.cache/lean/&lt;hash&gt;): a running app keeps its jar open, and Windows refuses to replace an
     * open file, so rebuilding in place made every further app fail to start while one ran.
     * Builds no app uses any more are deleted (deleting one in use just fails).
     */
    Path frameworkDeps() throws IOException {
        if ("false".equals(System.getProperty("apk2win.leanFramework"))) return deps();
        Path src = androidAll();
        Path lean = Files.createDirectories(cache().resolve("lean"));
        java.util.List<Path> shadowJars = new java.util.ArrayList<>();
        for (String entry : System.getProperty("java.class.path").split(java.io.File.pathSeparator)) {
            if (entry.endsWith(".jar")) shadowJars.add(Paths.get(entry));
        }
        StringBuilder stamp = new StringBuilder(LeanFramework.VERSION).append('\n')
                .append(Files.size(src)).append(' ').append(Files.getLastModifiedTime(src).toMillis()).append('\n');
        // Name, size and time of every jar: a shadow added to any of them (our own included)
        // must keep its call sites going through Robolectric's dispatch.
        java.util.List<String> jarStamps = new java.util.ArrayList<>();
        for (Path p : shadowJars) {
            if (!Files.isRegularFile(p)) continue;
            jarStamps.add(p.getFileName() + " " + Files.size(p) + " " + Files.getLastModifiedTime(p).toMillis());
        }
        jarStamps.stream().sorted().forEach(n -> stamp.append(n).append('\n'));
        Path dir = lean.resolve(shortHash(stamp.toString()));
        Path jar = dir.resolve(ANDROID_ALL_JAR);
        if (Files.isRegularFile(jar)) return dir;

        System.out.println("[apk2win] preparing the framework for faster startup (once, about 30 s)...");
        long t = System.currentTimeMillis();
        Files.createDirectories(dir);
        LeanFramework.Stats s = LeanFramework.build(src, jar, shadowJars);
        Files.writeString(dir.resolve("stamp.txt"), stamp.toString());
        System.out.printf("[apk2win] framework ready: %d call sites made direct in %.1f s%n",
                s.direct, (System.currentTimeMillis() - t) / 1000.0);
        deleteOtherBuilds(lean, dir);
        return dir;
    }

    private static String shortHash(String text) {
        try {
            byte[] d = java.security.MessageDigest.getInstance("SHA-256")
                    .digest(text.getBytes(java.nio.charset.StandardCharsets.UTF_8));
            return java.util.HexFormat.of().formatHex(d, 0, 6);
        } catch (java.security.NoSuchAlgorithmException e) {
            throw new IllegalStateException(e);
        }
    }

    /** Older builds (and the pre-hash layout's files); those still open in a running app stay. */
    private static void deleteOtherBuilds(Path lean, Path keep) {
        try (java.util.stream.Stream<Path> entries = Files.list(lean)) {
            for (Path p : entries.toList()) {
                if (p.equals(keep)) continue;
                try {
                    if (Files.isDirectory(p)) {
                        try (java.util.stream.Stream<Path> files = Files.list(p)) {
                            for (Path f : files.toList()) Files.deleteIfExists(f);
                        }
                    }
                    Files.deleteIfExists(p);
                } catch (IOException inUse) {
                    // a running app still has it open; a later build cleans it up
                }
            }
        } catch (IOException ignored) {
            // cleanup is best effort
        }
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
