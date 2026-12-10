package apk2win.launcher;

import java.io.IOException;
import java.io.Reader;
import java.io.Writer;
import java.nio.file.Files;
import java.nio.file.Path;
import java.nio.file.StandardCopyOption;
import java.util.ArrayList;
import java.util.Comparator;
import java.util.List;
import java.util.Properties;
import java.util.function.Consumer;
import java.util.stream.Stream;
import javax.imageio.ImageIO;

/**
 * Installed apps, laid out like Android's package storage inside the virtual rootfs:
 * <pre>
 *   /data/app/&lt;pkg&gt;/base.apk          the installed APK
 *   /data/app/&lt;pkg&gt;/app.properties    label, version, launcher activity, ...
 *   /data/app/&lt;pkg&gt;/icon.png          launcher icon (if one could be decoded)
 *   /data/app/&lt;pkg&gt;/oat/             converted code: app.jar, AndroidManifest.xml, config/
 * </pre>
 * App data stays in /data/user/0/&lt;pkg&gt; etc., so reinstalling (updating) keeps it.
 */
final class AppRegistry {
    /** Bump when the conversion output changes; installed apps are then re-converted on launch. */
    static final String CONVERTER_VERSION = "c70";

    /** An installed app. */
    record App(String pkg, String label, String versionName, long versionCode, String activity,
            String abis, long installedAt, Path dir) {
        Path apk() {
            return dir.resolve("base.apk");
        }

        Path icon() {
            return dir.resolve("icon.png");
        }

        Path oat() {
            return dir.resolve("oat");
        }

        Path appJar() {
            return oat().resolve("app.jar");
        }

        Path manifest() {
            return oat().resolve("AndroidManifest.xml");
        }

        /** Directory put on the host classpath; holds com/android/tools/test_config.properties. */
        Path config() {
            return oat().resolve("config");
        }

        /** The hardening shell this app is started past (ShellBypass), or null. */
        String bypassedShell() {
            return ShellBypass.bypassedShell(manifest(), appJar());
        }

        /** Set once the user ticked "don't remind me" on the shell warning. */
        Path shellWarningAck() {
            return dir.resolve("shell-warning-ack");
        }

        boolean hasNativeCode() {
            return !abis.isEmpty();
        }

        boolean hasArm64() {
            return List.of(abis.split(",")).contains("arm64-v8a");
        }

        /** One line about the app's native code for the UI, or "" if it has none. */
        String nativeNote() {
            if (!hasNativeCode()) return "";
            if (hasArm64()) return "arm64 原生库在模拟 CPU 上运行（实验性）";
            return "原生库只有 " + abis + "，目前只支持 arm64-v8a";
        }

        /** Extracted arm64-v8a libraries, as on a device: /data/app/&lt;pkg&gt;/lib/arm64. */
        Path nativeLibDir() {
            return dir.resolve("lib").resolve("arm64");
        }
    }

    private final Home home;

    AppRegistry(Home home) {
        this.home = home;
    }

    private Path appsDir() {
        return home.rootfs().resolve("data").resolve("app");
    }

    List<App> list() throws IOException {
        Path dir = appsDir();
        if (!Files.isDirectory(dir)) return List.of();
        List<App> apps = new ArrayList<>();
        try (Stream<Path> s = Files.list(dir)) {
            for (Path p : s.toList()) {
                App app = load(p);
                if (app != null) apps.add(app);
            }
        }
        apps.sort(Comparator.comparing(a -> a.label().toLowerCase()));
        return apps;
    }

    App get(String pkg) throws IOException {
        return load(appsDir().resolve(pkg));
    }

    private static App load(Path dir) throws IOException {
        Path propsFile = dir.resolve("app.properties");
        if (!Files.isRegularFile(propsFile)) return null;
        Properties p = new Properties();
        try (Reader r = Files.newBufferedReader(propsFile)) {
            p.load(r);
        }
        return new App(p.getProperty("package"), p.getProperty("label", p.getProperty("package")),
                p.getProperty("versionName", ""), Long.parseLong(p.getProperty("versionCode", "0")),
                p.getProperty("activity"), p.getProperty("abis", ""),
                Long.parseLong(p.getProperty("installedAt", "0")), dir);
    }

    /** Installs or updates an APK; existing app data is kept. */
    App install(Path apkFile, Consumer<String> progress) throws IOException {
        progress.accept("读取 APK 信息…");
        ApkInfo info = ApkInfo.read(apkFile, home.androidAll());
        if (info.launcherActivity == null) throw new IOException("这个 APK 没有启动入口（launcher activity）");
        Path dir = Files.createDirectories(appsDir().resolve(info.packageName));

        // Copy via a temp file so a failed install never leaves a half-written base.apk.
        Path tmp = dir.resolve("base.apk.tmp");
        Files.copy(apkFile, tmp, StandardCopyOption.REPLACE_EXISTING);
        Files.move(tmp, dir.resolve("base.apk"), StandardCopyOption.REPLACE_EXISTING);
        if (info.icon != null) {
            ImageIO.write(info.icon, "png", dir.resolve("icon.png").toFile());
        } else {
            Files.deleteIfExists(dir.resolve("icon.png"));
        }

        Properties p = new Properties();
        p.setProperty("package", info.packageName);
        p.setProperty("label", info.label);
        p.setProperty("versionName", info.versionName == null ? "" : info.versionName);
        p.setProperty("versionCode", Long.toString(info.versionCode));
        p.setProperty("activity", info.launcherActivity);
        p.setProperty("minSdk", Integer.toString(info.minSdk));
        p.setProperty("targetSdk", Integer.toString(info.targetSdk));
        p.setProperty("abis", String.join(",", info.abis));
        p.setProperty("installedAt", Long.toString(System.currentTimeMillis()));
        p.setProperty("sha1", sha1(apkFile));
        App app = new App(info.packageName, info.label, p.getProperty("versionName"), info.versionCode,
                info.launcherActivity, p.getProperty("abis"), Long.parseLong(p.getProperty("installedAt")), dir);

        prepare(app, info.manifestXml, progress);
        try (Writer w = Files.newBufferedWriter(dir.resolve("app.properties"))) {
            p.store(w, "apk2win installed app");
        }
        progress.accept("已安装 " + info.label);
        return app;
    }

    /** The installed app with exactly this APK file's content, or null. */
    App findInstalled(Path apkFile) throws IOException {
        String sha1 = sha1(apkFile);
        for (App app : list()) {
            Properties p = new Properties();
            try (Reader r = Files.newBufferedReader(app.dir().resolve("app.properties"))) {
                p.load(r);
            }
            if (sha1.equals(p.getProperty("sha1"))) return app;
        }
        return null;
    }

    static String sha1(Path file) throws IOException {
        try {
            java.security.MessageDigest md = java.security.MessageDigest.getInstance("SHA-1");
            try (var in = Files.newInputStream(file)) {
                byte[] buf = new byte[1 << 16];
                for (int n; (n = in.read(buf)) > 0; ) md.update(buf, 0, n);
            }
            return java.util.HexFormat.of().formatHex(md.digest());
        } catch (java.security.NoSuchAlgorithmException e) {
            throw new IllegalStateException(e);
        }
    }

    /** Makes sure the converted code is current (re-converting after a converter upgrade). */
    void ensurePrepared(App app, Consumer<String> progress) throws IOException {
        Path stamp = app.oat().resolve("version");
        if (Files.isRegularFile(app.appJar()) && Files.isRegularFile(stamp)
                && Files.readString(stamp).trim().equals(CONVERTER_VERSION)) {
            ShellBypass.apply(app.manifest(), app.appJar(), app.pkg(), progress); // installed before the bypass existed
            return;
        }
        ApkInfo info = ApkInfo.read(app.apk(), home.androidAll());
        prepare(app, info.manifestXml, progress);
    }

    /** Converts the code and writes the manifest and Robolectric config into oat/. */
    private void prepare(App app, String manifestXml, Consumer<String> progress) throws IOException {
        Path oat = app.oat();
        deleteTree(oat);
        Files.createDirectories(oat);
        Files.writeString(app.manifest(), manifestXml);
        progress.accept("转换代码 (DEX → JVM)…");
        DexConverter.convert(app.apk(), app.appJar(), home.androidStubs());
        extractNativeLibs(app);
        ShellBypass.apply(app.manifest(), app.appJar(), app.pkg(), progress);

        // Robolectric reads the app's resources/manifest location from this file on the classpath.
        Path props = app.config().resolve("com/android/tools/test_config.properties");
        Files.createDirectories(props.getParent());
        Path assets = Files.createDirectories(oat.resolve("assets"));
        Properties p = new Properties();
        p.setProperty("android_resource_apk", app.apk().toString());
        p.setProperty("android_merged_manifest", app.manifest().toString());
        p.setProperty("android_merged_assets", assets.toString());
        p.setProperty("android_custom_package", app.pkg());
        try (Writer w = Files.newBufferedWriter(props)) {
            p.store(w, "generated by apk2win");
        }
        Files.writeString(oat.resolve("version"), CONVERTER_VERSION);
    }

    /** Unpacks lib/arm64-v8a/*.so from the APK into the app's native library folder. */
    private static void extractNativeLibs(App app) throws IOException {
        Path dir = app.nativeLibDir();
        deleteTree(dir.getParent());
        if (!app.hasArm64()) return;
        Files.createDirectories(dir);
        try (java.util.zip.ZipFile zip = new java.util.zip.ZipFile(app.apk().toFile())) {
            for (var e : java.util.Collections.list(zip.entries())) {
                String n = e.getName();
                if (n.startsWith("lib/arm64-v8a/") && n.endsWith(".so") && n.indexOf('/', 14) < 0) {
                    try (var in = zip.getInputStream(e)) {
                        Files.copy(in, dir.resolve(n.substring(14)), StandardCopyOption.REPLACE_EXISTING);
                    }
                }
            }
        }
    }

    /** Removes the app; its data too unless keepData. */
    void uninstall(String pkg, boolean keepData) throws IOException {
        deleteTree(appsDir().resolve(pkg));
        if (!keepData) clearData(pkg);
    }

    /** Deletes the app's private data and its folder on shared storage (like "Clear storage"). */
    void clearData(String pkg) throws IOException {
        Path root = home.rootfs();
        deleteTree(root.resolve("data/user/0").resolve(pkg));
        deleteTree(root.resolve("data/user_de/0").resolve(pkg));
        deleteTree(root.resolve("storage/emulated/0/Android/data").resolve(pkg));
    }

    /** Host folder of the app's private data. */
    Path dataDir(String pkg) {
        return home.rootfs().resolve("data/user/0").resolve(pkg);
    }

    static void deleteTree(Path dir) throws IOException {
        if (!Files.exists(dir, java.nio.file.LinkOption.NOFOLLOW_LINKS)) return;
        try (Stream<Path> paths = Files.walk(dir)) {
            for (Path p : paths.sorted(Comparator.reverseOrder()).toList()) Files.delete(p);
        }
    }
}
