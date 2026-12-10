package apk2win.launcher;

import java.io.File;
import java.io.IOException;
import java.io.InputStream;
import java.io.InputStreamReader;
import java.io.PrintStream;
import java.io.Reader;
import java.io.Writer;
import java.nio.charset.StandardCharsets;
import java.nio.file.Files;
import java.nio.file.Path;
import java.nio.file.Paths;
import java.util.ArrayList;
import java.util.List;

/**
 * Starts the app host JVM (Robolectric sandbox + window) for an installed app. Its output goes
 * to .cache/logs/&lt;pkg&gt;.log, so a crash can be inspected even when the app was started from
 * the manager or a shortcut.
 *
 * <p>From a console the launcher stays, copies the output there too and returns the app's exit
 * code (scripts and the regression line rely on that). Without one (a shortcut runs javaw) or
 * with -Dapk2win.detach=true (the manager) it hands over and exits once the app JVM is started,
 * so a running app is one process, not two: the app JVM appends to the log itself and removes
 * the rootfs drive mapping when it exits.
 */
final class HostLauncher {
    private HostLauncher() {}

    static Path logFile(Home home, String pkg) throws IOException {
        return home.logs().resolve(pkg + ".log");
    }

    /** Printed when the launcher hands over; the manager reads the pid from it. */
    static final String HANDED_OVER = "[apk2win] app process ";

    /**
     * Android's trusted CA folder for native TLS (SystemCerts), from the roots Windows trusts;
     * rebuilt once a day so certificate changes on the host come through.
     */
    private static void writeSystemCerts(Home home) {
        try {
            java.nio.file.Path dir = home.cache().resolve("cacerts");
            if (java.nio.file.Files.isDirectory(dir)
                    && System.currentTimeMillis() - java.nio.file.Files.getLastModifiedTime(dir).toMillis() < 86_400_000L) return;
            int n = apk2win.runtime.SystemCerts.write(dir);
            System.err.println("[apk2win] CA certificates: " + n + " from Windows");
        } catch (Exception e) {
            System.err.println("[apk2win] CA certificates not written: " + e);
        }
    }

    /**
     * MiSans as the system font (SystemFonts) in the AOSP font folders Robolectric has unpacked.
     * Done here, before the app's JVM starts, because the framework reads fonts.xml while its
     * native runtime loads. A folder unpacked for the first time gets it from NativeBridge, for
     * native code only, until the next start.
     */
    private static void applySystemFont(Home home) {
        java.nio.file.Path misans = "aosp".equalsIgnoreCase(System.getenv("APK2WIN_SYSTEM_FONT"))
                ? null : home.deps().resolve("misans");
        try {
            java.nio.file.Path assets = home.tmp().resolve("robolectric-nativeruntime-assets");
            if (!java.nio.file.Files.isDirectory(assets)) return;
            applySystemFont(assets, misans);
        } catch (java.io.IOException e) {
            System.err.println("[apk2win] system font not set: " + e);
        }
    }

    private static void applySystemFont(java.nio.file.Path assets, java.nio.file.Path misans) throws java.io.IOException {
        try (java.util.stream.Stream<java.nio.file.Path> s = java.nio.file.Files.list(assets)) {
            for (java.nio.file.Path d : s.toList()) {
                java.nio.file.Path fonts = d.resolve("fonts");
                if (d.getFileName().toString().startsWith("fonts-") && java.nio.file.Files.isRegularFile(d.resolve(".complete"))
                        && java.nio.file.Files.isDirectory(fonts)) {
                    apk2win.runtime.SystemFonts.apply(fonts, misans);
                }
            }
        }
    }

    /**
     * Runs the app until its window closes and returns the host's exit code; or, detached,
     * returns 0 as soon as the host is started.
     */
    static int run(Home home, AppRegistry.App app) throws IOException, InterruptedException {
        TempCleaner.clean(home.tmp());
        applySystemFont(home);
        writeSystemCerts(home);
        String javaExe = Paths.get(System.getProperty("java.home"), "bin", "java").toString();
        // The converted app must NOT be on the host class path. Everything on java.class.path is
        // also visible to the parent of Robolectric's sandbox, and a class the parent can load is
        // a second copy of the very class the sandbox defines — which turns every cast between the
        // two into a ClassCastException. Apk2winRunner puts the app jar on the sandbox instead.
        // -Dapk2win.splitLoader=true restores the old, duplicated layout for comparison.
        boolean split = Boolean.getBoolean("apk2win.splitLoader");
        List<String> classpathParts = new ArrayList<>();
        classpathParts.add(System.getProperty("java.class.path"));
        if (split) {
            classpathParts.add(app.appJar().toString());
        }
        // The app's config dir (com/android/tools/test_config.properties) is not on the class
        // path: Apk2winRunner reads it from -Dapk2win.configDir, so the host class path is the
        // same for every app and they can share one class data sharing archive.
        boolean cds = Boolean.getBoolean("apk2win.cds");
        // The SDK stub jar gives the host the android type names it resolves outside the sandbox
        // (@Config mentions android.app.Application). The sandbox still runs the real android-all:
        // it searches that jar first for anything it acquires, and only delegates to this one for
        // the packages Robolectric refuses to acquire.
        classpathParts.add(home.androidStubs().toString());
        String classpath = String.join(File.pathSeparator, classpathParts);
        List<String> cmd = new ArrayList<>(List.of(
                javaExe,
                // Keep the footprint small: this VM has little commit headroom.
                "-Xmx768m",
                "-XX:+UseSerialGC",
                "-XX:ReservedCodeCacheSize=96m",
                // C1 only: startup is dominated by running thousands of framework classes once;
                // C2 optimization never pays off there (measured: first frame 24.8 s -> 15.0 s).
                "-XX:TieredStopAtLevel=1",
                // Robolectric unpacks its native runtime and ~460 MB of fonts into the temp dir.
                "-Djava.io.tmpdir=" + home.tmp(),
                "-Djava.awt.headless=false",
                "-Dfile.encoding=UTF-8",
                "-Dstdout.encoding=UTF-8",
                "-Drobolectric.offline=true",
                // UnsafeAccess reads sun.misc.Unsafe.theUnsafe; the module does not open that
                // package to the unnamed module by default.
                "--add-opens", "jdk.unsupported/sun.misc=ALL-UNNAMED",
                // Termux hands the pty descriptor to a FileInputStream by writing
                // FileDescriptor#fd reflectively (TerminalSession.wrapFileDescriptor).
                "--add-opens", "java.base/java.io=ALL-UNNAMED",
                // Robolectric finds android-all here: the rewritten one (Home.frameworkDeps).
                "-Drobolectric.dependency.dir=" + home.frameworkDeps(),
                // The recents key opens the manager of this installation.
                "-Dapk2win.home=" + home.dir,
                "-Dapk2win.activity=" + app.activity(),
                "-Dapk2win.package=" + app.pkg(),
                // The runner reads this to instrument every package inside the converted jar, and
                // to put the jar on the sandbox (it is deliberately not on the host class path).
                "-Dapk2win.appJar=" + app.appJar(),
                "-Dapk2win.configDir=" + app.config(),
                "-Dapk2win.nativeDll=" + home.nativeDll(),
                // Android path, resolved inside the rootfs drive the host runs on.
                "-Dapk2win.nativeLibDir=/data/app/" + app.pkg() + "/lib/arm64",
                "-cp", classpath));
        if (cds) {
            // Experimental: archives sandbox classes too, which can crash JDK 21 when an archived
            // class resolves one that was not archived (README, Performance). The first run
            // records the archive and is several times slower.
            Path dir = Files.createDirectories(home.tmp().getParent().resolve("cds"));
            cmd.add(cmd.indexOf("-cp"), "-XX:+AutoCreateSharedArchive");
            cmd.add(cmd.indexOf("-cp"), "-XX:SharedArchiveFile=" + dir.resolve("host.jsa"));
        }
        // Extra host JVM flags for experiments, e.g. -Dapk2win.hostJvmArgs="-Xlog:gc".
        String extra = System.getProperty("apk2win.hostJvmArgs", "").trim();
        if (!extra.isEmpty()) cmd.addAll(cmd.indexOf("-cp"), List.of(extra.split("\\s+")));
        // Forward apk2win.* options given to the launcher (e.g. apk2win.script) to the host.
        for (String key : System.getProperties().stringPropertyNames()) {
            if (key.startsWith("apk2win.") && !key.equals("apk2win.hostJvmArgs")) {
                cmd.add("-D" + key + "=" + System.getProperty(key));
            }
        }

        Path log = logFile(home, app.pkg());
        if (detached()) return runDetached(home, app, cmd, log);
        try (RootFs rootfs = RootFs.open(home.rootfs(), app.pkg());
             Writer logOut = Files.newBufferedWriter(log, StandardCharsets.UTF_8)) {
            PrintStream console = System.out;
            String banner = "[apk2win] " + app.pkg() + " " + app.versionName()
                    + "  rootfs " + rootfs.dir + " mapped as " + rootfs.drive + "\n";
            console.print(banner);
            logOut.write(banner);
            cmd.add("-Dapk2win.rootDrive=" + rootfs.drive);
            cmd.add("-Dapk2win.t0=" + java.lang.management.ManagementFactory.getRuntimeMXBean().getStartTime());
            cmd.add("-Dapk2win.launcherDoneAt=" + System.currentTimeMillis());
            cmd.add("apk2win.runtime.HostMain");
            // Run on the rootfs drive so "/storage/..." style paths resolve inside it.
            Process proc = new ProcessBuilder(cmd)
                    .directory(new File(rootfs.drive + "\\"))
                    .redirectErrorStream(true)
                    .start();
            proc.getOutputStream().close();
            // Copy until the host exits, not until its output pipe closes: a process the app
            // started (the manager, from the recents key) inherits the pipe and keeps it open.
            Thread copier = new Thread(() -> {
                try {
                    tee(proc.getInputStream(), console, logOut);
                } catch (IOException e) {
                    // the host is gone or the log is closed; nothing more to copy
                }
            }, "apk2win-host-output");
            copier.setDaemon(true);
            copier.start();
            int code = proc.waitFor();
            copier.join(1000);
            if (Boolean.getBoolean("apk2win.debugHost")) {
                String line = "[apk2win] host exit " + code + "  cmd=" + String.join(" ", cmd) + "\n";
                console.print(line);
                logOut.write(line);
                logOut.flush();
            }
            return code;
        }
    }

    /** No console to copy output to (javaw), or asked to hand over. */
    private static boolean detached() {
        if (Boolean.getBoolean("apk2win.detach")) return true;
        return ProcessHandle.current().info().command()
                .map(c -> c.toLowerCase(java.util.Locale.ROOT).endsWith("javaw.exe"))
                .orElse(false);
    }

    private static int runDetached(Home home, AppRegistry.App app, List<String> cmd, Path log)
            throws IOException {
        RootFs rootfs = RootFs.open(home.rootfs(), app.pkg());
        try {
            Files.writeString(log, "[apk2win] " + app.pkg() + " " + app.versionName()
                    + "  rootfs " + rootfs.dir + " mapped as " + rootfs.drive + "\n", StandardCharsets.UTF_8);
            cmd.add("-Dapk2win.rootDrive=" + rootfs.drive);
            // The host removes the drive mapping when it exits (RootFs.releaseFromHost).
            cmd.add("-Dapk2win.rootDir=" + rootfs.dir);
            cmd.add("-Dapk2win.t0=" + java.lang.management.ManagementFactory.getRuntimeMXBean().getStartTime());
            cmd.add("-Dapk2win.launcherDoneAt=" + System.currentTimeMillis());
            cmd.add("apk2win.runtime.HostMain");
            Process proc = new ProcessBuilder(cmd)
                    .directory(new File(rootfs.drive + "\\"))
                    .redirectErrorStream(true)
                    .redirectOutput(ProcessBuilder.Redirect.appendTo(log.toFile()))
                    .redirectInput(ProcessBuilder.Redirect.from(new File("NUL")))
                    .start();
            rootfs.handOver(proc.pid());
            System.out.println(HANDED_OVER + proc.pid());
            return 0;
        } finally {
            rootfs.close(); // no-op once handed over; unmaps if starting failed
        }
    }

    /**
     * Copies the host's output (UTF-8, see -Dstdout.encoding) to the console, re-encoded for it,
     * and to the UTF-8 log file, until the host exits.
     */
    private static void tee(InputStream in, PrintStream console, Writer log) throws IOException {
        Reader reader = new InputStreamReader(in, StandardCharsets.UTF_8);
        char[] buf = new char[4096];
        for (int n; (n = reader.read(buf)) > 0; ) {
            console.print(new String(buf, 0, n));
            console.flush();
            log.write(buf, 0, n);
            log.flush();
        }
    }
}
