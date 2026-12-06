package apk2win.launcher;

import com.googlecode.d2j.dex.Dex2jar;
import java.io.IOException;
import java.net.URI;
import java.nio.file.FileSystem;
import java.nio.file.FileSystems;
import java.nio.file.Files;
import java.nio.file.Path;
import java.util.ArrayList;
import java.util.List;
import java.util.Map;
import java.util.zip.ZipEntry;
import java.util.zip.ZipFile;

/** Converts every classesN.dex in an APK into one jar of JVM bytecode (via dex2jar). */
final class DexConverter {
    private DexConverter() {}

    static void convert(Path apk, Path outJar) throws IOException {
        Path tmp = outJar.resolveSibling(outJar.getFileName() + ".tmp");
        Files.deleteIfExists(tmp);
        List<String> failures = new ArrayList<>();
        URI uri = URI.create("jar:" + tmp.toUri());
        try (ZipFile zip = new ZipFile(apk.toFile());
             FileSystem fs = FileSystems.newFileSystem(uri, Map.of("create", "true"))) {
            for (int i = 1; ; i++) {
                ZipEntry dex = zip.getEntry(i == 1 ? "classes.dex" : "classes" + i + ".dex");
                if (dex == null) break;
                byte[] bytes = ResourceNames.readAll(zip.getInputStream(dex));
                Dex2jar.from(bytes)
                        .reUseReg(false)
                        .topoLogicalSort()
                        // Debug line/local-variable tables are not used by the runtime and can
                        // dominate memory use in large Kotlin multi-dex applications.
                        .skipDebug(true)
                        .optimizeSynchronized()
                        .skipExceptions(false)
                        // Modern JVMs require StackMapTable frames for branching code.
                        .computeFrames(true)
                        .withExceptionHandler(new com.googlecode.d2j.dex.DexExceptionHandler() {
                            @Override
                            public void handleFileException(Exception e) {
                                failures.add("file: " + e);
                            }

                            @Override
                            public void handleMethodTranslateException(
                                    com.googlecode.d2j.Method method,
                                    com.googlecode.d2j.node.DexMethodNode node,
                                    org.objectweb.asm.MethodVisitor mv,
                                    Exception e) {
                                failures.add(method + ": " + e);
                            }
                        })
                        .to(fs.getPath("/"));
            }
        }
        if (!failures.isEmpty()) {
            System.err.println("[apk2win] dex2jar: " + failures.size() + " method(s) failed to convert:");
            failures.stream().limit(20).forEach(f -> System.err.println("  " + f));
        }
        rewritePathCalls(uri);
        Files.move(tmp, outJar, java.nio.file.StandardCopyOption.REPLACE_EXISTING);
    }

    /** Applies {@link PathCallRewriter} and {@link NativeRewriter} to every class in the converted jar. */
    private static void rewritePathCalls(URI jar) throws IOException {
        int rewritten = 0;
        try (FileSystem fs = FileSystems.newFileSystem(jar, Map.of());
             var paths = Files.walk(fs.getPath("/"))) {
            for (Path p : paths.filter(x -> x.toString().endsWith(".class")).toList()) {
                byte[] in = Files.readAllBytes(p);
                byte[] out = NativeRewriter.rewrite(PathCallRewriter.rewrite(in));
                if (out != in) {
                    Files.write(p, out);
                    rewritten++;
                }
            }
        }
        if (rewritten > 0) System.out.println("[apk2win] path/native calls rewritten in " + rewritten + " class(es)");
    }
}
