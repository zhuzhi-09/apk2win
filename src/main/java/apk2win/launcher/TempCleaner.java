package apk2win.launcher;

import java.io.IOException;
import java.nio.file.Files;
import java.nio.file.Path;
import java.nio.file.attribute.FileTime;
import java.util.ArrayList;
import java.util.Comparator;
import java.util.List;
import java.util.stream.Stream;

/**
 * Prunes what Robolectric leaves in the temp dir. Its native runtime copies ~160 MB of fonts
 * into robolectric-nativeruntime-assets/fonts-&lt;hash&gt;, where the hash includes the runtime
 * jar's modification time, so every reinstall of the jars (e.g. each build) leaves a new copy.
 * Per-run directories (the extracted native DLL, test dirs) also pile up when a run is killed,
 * and Conscrypt's extracted DLL piles up after every run.
 * Anything still in use by a running app is locked by Windows and simply skipped.
 */
final class TempCleaner {
    private TempCleaner() {}

    static void clean(Path tmp) {
        try {
            Path assets = tmp.resolve("robolectric-nativeruntime-assets");
            if (Files.isDirectory(assets)) {
                keepNewest(assets, "fonts-");
                keepNewest(assets, "hyphen-data-");
                keepNewest(assets, "icu-");
            }
            // Per-run directories older than an hour are leftovers of finished or killed runs.
            long cutoff = System.currentTimeMillis() - 3_600_000;
            try (Stream<Path> s = Files.list(tmp)) {
                for (Path p : s.toList()) {
                    String n = p.getFileName().toString();
                    boolean perRun = n.matches("robolectric-nativeruntime\\d+")
                            || n.startsWith("robolectric-no-test-yet") || n.startsWith("robolectric-AppHost_run");
                    // Conscrypt extracts its JNI DLL under a fresh name on every start and cannot
                    // delete it on exit. A DLL a running app still uses is locked, so no age check.
                    boolean conscrypt = n.startsWith("conscrypt_openjdk_jni-") && n.endsWith(".dll");
                    if (conscrypt || (perRun && Files.getLastModifiedTime(p).toMillis() < cutoff)) tryDelete(p);
                }
            }
        } catch (IOException e) {
            System.err.println("[apk2win] temp cleanup skipped: " + e);
        }
    }

    /** Deletes all but the most recently modified "prefix*" directory (and its lock file). */
    private static void keepNewest(Path dir, String prefix) throws IOException {
        List<Path> dirs = new ArrayList<>();
        try (Stream<Path> s = Files.list(dir)) {
            s.filter(p -> p.getFileName().toString().startsWith(prefix) && Files.isDirectory(p)).forEach(dirs::add);
        }
        if (dirs.size() <= 1) return;
        dirs.sort(Comparator.comparing(TempCleaner::mtime).reversed());
        for (Path old : dirs.subList(1, dirs.size())) {
            if (tryDelete(old)) Files.deleteIfExists(old.resolveSibling(old.getFileName() + ".lock"));
        }
    }

    private static FileTime mtime(Path p) {
        try {
            return Files.getLastModifiedTime(p);
        } catch (IOException e) {
            return FileTime.fromMillis(0);
        }
    }

    /** Deletes a tree; returns false (leaving the rest) if something is in use. */
    private static boolean tryDelete(Path root) {
        try (Stream<Path> paths = Files.walk(root)) {
            for (Path p : paths.sorted(Comparator.reverseOrder()).toList()) Files.delete(p);
            return true;
        } catch (IOException e) {
            return false;
        }
    }
}
