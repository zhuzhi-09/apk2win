package apk2win.launcher;

import java.io.IOException;
import java.nio.charset.Charset;
import java.nio.file.Files;
import java.nio.file.LinkOption;
import java.nio.file.Path;
import java.nio.file.Paths;
import java.util.List;
import java.util.Locale;

/**
 * The virtual device's root directory ("/"), kept in {@code <install>/rootfs}:
 * <pre>
 *   /data/user/0/&lt;pkg&gt;      app private data      (/data/data is a junction to /data/user/0)
 *   /data/user_de/0/&lt;pkg&gt;   device-protected data
 *   /storage/emulated/0      shared storage        (/sdcard and /storage/self/primary are junctions)
 * </pre>
 * The directory is mapped to a drive letter with {@code subst} and the app JVM runs with that
 * drive as its current drive, so Android-style absolute paths ("/storage/emulated/0/x.txt")
 * resolve inside it without any path translation.
 */
final class RootFs implements AutoCloseable {
    private static final List<String> SHARED_DIRS = List.of(
            "Alarms", "DCIM", "Documents", "Download", "Movies", "Music",
            "Notifications", "Pictures", "Podcasts", "Ringtones");

    final Path dir;
    final String drive; // e.g. "R:"
    private final boolean mappedByUs;

    private RootFs(Path dir, String drive, boolean mappedByUs) {
        this.dir = dir;
        this.drive = drive;
        this.mappedByUs = mappedByUs;
    }

    static RootFs open(Path home, String pkg) throws IOException, InterruptedException {
        Path dir = home.resolve("rootfs");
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

        String existing = findSubst(dir);
        if (existing != null) return new RootFs(dir, existing, false);
        for (char c = 'Z'; c >= 'H'; c--) {
            String drive = c + ":";
            if (Files.exists(Paths.get(drive + "\\"))) continue;
            if (run("subst", drive, dir.toString()) == 0) return new RootFs(dir, drive, true);
        }
        throw new IOException("no free drive letter to map " + dir);
    }

    /** Host path of an Android absolute path. */
    Path host(String androidPath) {
        return dir.resolve(androidPath.replaceFirst("^/+", ""));
    }

    @Override
    public void close() {
        if (!mappedByUs) return;
        try {
            run("subst", drive, "/D");
        } catch (IOException | InterruptedException e) {
            System.err.println("[apk2win] could not unmap " + drive + ": " + e);
        }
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
            // Format: "R:\: => G:\apk2win\rootfs"
            int arrow = line.indexOf("=>");
            if (arrow < 2) continue;
            String target = line.substring(arrow + 2).trim().toLowerCase(Locale.ROOT);
            if (target.equals(want)) return line.substring(0, 2);
        }
        return null;
    }

    private static int run(String... cmd) throws IOException, InterruptedException {
        Process p = new ProcessBuilder(cmd).redirectErrorStream(true).start();
        p.getInputStream().readAllBytes();
        return p.waitFor();
    }
}
