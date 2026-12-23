package apk2win.launcher;

import java.io.IOException;
import java.nio.charset.Charset;
import java.nio.file.Files;
import java.nio.file.LinkOption;
import java.nio.file.Path;
import java.nio.file.Paths;
import java.util.List;
import java.util.Locale;
import java.util.stream.Stream;

/**
 * The virtual device's root directory ("/"), kept in {@code <install>/rootfs}:
 * <pre>
 *   /data/app/&lt;pkg&gt;         installed apps (see AppRegistry)
 *   /data/user/0/&lt;pkg&gt;      app private data      (/data/data is a junction to /data/user/0)
 *   /data/user_de/0/&lt;pkg&gt;   device-protected data
 *   /storage/emulated/0      shared storage        (/sdcard and /storage/self/primary are junctions)
 * </pre>
 * The directory is mapped to a drive letter with {@code subst} and the app JVM runs with that
 * drive as its current drive, so Android-style absolute paths ("/storage/emulated/0/x.txt")
 * resolve inside it without any path translation. The processes using the mapping register
 * themselves in /data/system/apk2win-users (a launcher, or the app JVM it handed over to); the
 * last one to exit removes the mapping.
 */
public final class RootFs implements AutoCloseable {
    private static final List<String> SHARED_DIRS = List.of(
            "Alarms", "DCIM", "Documents", "Download", "Movies", "Music",
            "Notifications", "Pictures", "Podcasts", "Ringtones");

    final Path dir;
    final String drive; // e.g. "R:"
    private Path userMarker;

    private RootFs(Path dir, String drive, Path userMarker) {
        this.dir = dir;
        this.drive = drive;
        this.userMarker = userMarker;
    }

    /** Creates the standard directory layout (idempotent). */
    static void createLayout(Path dir, String pkg) throws IOException, InterruptedException {
        Files.createDirectories(dir.resolve("data/app"));
        Files.createDirectories(dir.resolve("data/user/0").resolve(pkg));
        Files.createDirectories(dir.resolve("data/user_de/0").resolve(pkg));
        Files.createDirectories(dir.resolve("data/local/tmp"));
        Path sdcard = Files.createDirectories(dir.resolve("storage/emulated/0"));
        for (String d : SHARED_DIRS) Files.createDirectories(sdcard.resolve(d));
        Files.createDirectories(sdcard.resolve("Android/data").resolve(pkg));
        Files.createDirectories(dir.resolve("storage/self"));
        junction(dir.resolve("data/data"), dir.resolve("data/user/0"));
        junction(dir.resolve("sdcard"), sdcard);
        junction(dir.resolve("storage/self/primary"), sdcard);
    }

    static RootFs open(Path dir, String pkg) throws IOException {
        try {
            createLayout(dir, pkg);
            Path users = Files.createDirectories(dir.resolve("data/system/apk2win-users"));
            Path marker = users.resolve(Long.toString(ProcessHandle.current().pid()));
            Files.writeString(marker, pkg);

            String existing = findSubst(dir);
            if (existing != null) return new RootFs(dir, existing, marker);
            for (char c = 'Z'; c >= 'H'; c--) {
                String drive = c + ":";
                if (Files.exists(Paths.get(drive + "\\"))) continue;
                if (run("subst", drive, dir.toString()) == 0) return new RootFs(dir, drive, marker);
            }
            Files.deleteIfExists(marker);
            throw new IOException("no free drive letter to map " + dir);
        } catch (InterruptedException e) {
            Thread.currentThread().interrupt();
            throw new IOException(e);
        }
    }

    /**
     * Makes another process (the app JVM) the user of the mapping in place of this one, which
     * can then exit; that process calls {@link #release} when it ends.
     */
    void handOver(long pid) throws IOException {
        Path marker = userMarker.resolveSibling(Long.toString(pid));
        Files.writeString(marker, Files.readString(userMarker));
        Files.deleteIfExists(userMarker);
        userMarker = null;
    }

    @Override
    public void close() {
        if (userMarker == null) return; // handed over
        release(userMarker, drive);
    }

    /**
     * Called by an app JVM a launcher handed the mapping over to, as it exits: unregisters it and
     * removes the mapping unless another process still uses it.
     */
    public static void releaseFromHost(Path dir, String drive) {
        Path marker = dir.resolve("data/system/apk2win-users")
                .resolve(Long.toString(ProcessHandle.current().pid()));
        release(marker, drive);
    }

    private static void release(Path marker, String drive) {
        try {
            Files.deleteIfExists(marker);
            if (otherUsersAlive(marker.getParent())) return;
            run("subst", drive, "/D");
        } catch (IOException | InterruptedException e) {
            System.err.println("[apk2win] could not unmap " + drive + ": " + e);
        }
    }

    /** True if another live process still uses the mapping; stale markers are cleaned up. */
    private static boolean otherUsersAlive(Path users) throws IOException {
        boolean alive = false;
        try (Stream<Path> s = Files.list(users)) {
            for (Path p : s.toList()) {
                long pid;
                try {
                    pid = Long.parseLong(p.getFileName().toString());
                } catch (NumberFormatException e) {
                    continue;
                }
                if (ProcessHandle.of(pid).map(ProcessHandle::isAlive).orElse(false)) {
                    alive = true;
                } else {
                    Files.deleteIfExists(p);
                }
            }
        }
        return alive;
    }

    /** Creates a directory junction (no admin rights needed) unless the link already exists. */
    private static void junction(Path link, Path target) throws IOException, InterruptedException {
        if (Files.exists(link, LinkOption.NOFOLLOW_LINKS)) return;
        Files.createDirectories(link.getParent());
        if (run("cmd", "/c", "mklink", "/J", link.toString(), target.toString()) != 0) {
            throw new IOException("mklink /J failed for " + link);
        }
    }

    /** Returns the drive letter already mapped to dir by subst (from an earlier run), if any. */
    private static String findSubst(Path dir) throws IOException, InterruptedException {
        Process p = new ProcessBuilder("subst").redirectErrorStream(true).start();
        String out = new String(p.getInputStream().readAllBytes(), Charset.defaultCharset());
        p.waitFor();
        String want = dir.toAbsolutePath().toString().toLowerCase(Locale.ROOT);
        for (String line : out.split("\\R")) {
            // Format: "R:\: => D:\Developing\apk2win\rootfs"
            int arrow = line.indexOf("=>");
            if (arrow < 2) continue;
            String target = line.substring(arrow + 2).trim().toLowerCase(Locale.ROOT);
            if (target.equals(want)) return line.substring(0, 2);
        }
        return null;
    }

    private static int run(String... cmd) throws IOException, InterruptedException {
        // Not from the mapped drive: the app JVM unmaps the drive it is running on.
        Process p = new ProcessBuilder(cmd).directory(new java.io.File(System.getenv("SystemRoot")))
                .redirectErrorStream(true).start();
        p.getInputStream().readAllBytes();
        return p.waitFor();
    }
}
