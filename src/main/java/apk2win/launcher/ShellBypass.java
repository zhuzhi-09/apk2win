package apk2win.launcher;

import java.io.IOException;
import java.io.InputStream;
import java.nio.file.Files;
import java.nio.file.Path;
import java.util.ArrayList;
import java.util.Collections;
import java.util.HashMap;
import java.util.HashSet;
import java.util.List;
import java.util.Map;
import java.util.Set;
import java.util.function.Consumer;
import java.util.regex.Matcher;
import java.util.regex.Pattern;
import java.util.zip.ZipEntry;
import java.util.zip.ZipFile;
import org.objectweb.asm.ClassReader;
import org.objectweb.asm.Opcodes;

/**
 * Some hardening shells replace the app's Application with their own and hand the real class name
 * over from native code that needs ART internals (it gives up on our runtime and never does). When
 * the shell left the app's code itself intact, start the app's own Application instead: the
 * manifest's application name is rewritten to it, once, so later launches skip the scan.
 */
final class ShellBypass {
    /** Application classes of shells whose app code stays in the DEX (verified: NetEase Yidun). */
    private static final Set<String> SHELLS = Set.of("com.netease.nis.wrapper.MyApplication");
    private static final String APPLICATION = "android/app/Application";
    private static final Set<String> PATCH_LOADERS = Set.of("com/tencent/tinker/loader/app/TinkerApplication");
    private static final Pattern APP_NAME = Pattern.compile("(<application\\b[^>]*?\\sandroid:name=\")([^\"]+)(\")");

    /** Shown before such an app starts: the shell's own checks are skipped. */
    static final String RISK_WARNING =
            "这个应用带有加固壳（%s），apk2win 跳过了壳，直接启动应用本身。\n"
            + "壳里的安全检测不会运行，应用的服务端可能把这当成异常环境：\n"
            + "账号可能被风控，比如要求额外验证、限制登录或功能，甚至封号。\n"
            + "建议不要用重要账号登录。";

    private ShellBypass() {}

    /**
     * The shell an installed app was started past, or null. The manifest then names the app's own
     * Application, while the shell's class is still in the converted code.
     */
    static String bypassedShell(Path manifest, Path appJar) {
        try {
            Matcher m = APP_NAME.matcher(Files.readString(manifest));
            if (!m.find() || SHELLS.contains(m.group(2)) || !Files.isRegularFile(appJar)) return null;
            try (ZipFile zip = new ZipFile(appJar.toFile())) {
                for (String shell : SHELLS) {
                    if (zip.getEntry(shell.replace('.', '/') + ".class") != null) return shell;
                }
            }
        } catch (IOException e) {
            // Unreadable install: nothing to warn about that the launch itself won't report.
        }
        return null;
    }

    /** The shell's vendor for messages: "网易易盾" for com.netease.nis.*. */
    static String vendor(String shell) {
        return shell.startsWith("com.netease.nis.") ? "网易易盾" : shell;
    }

    static void apply(Path manifest, Path appJar, String pkg, Consumer<String> progress) throws IOException {
        String xml = Files.readString(manifest);
        Matcher m = APP_NAME.matcher(xml);
        if (!m.find() || !SHELLS.contains(m.group(2))) return;
        String shell = m.group(2);
        progress.accept("跳过加固壳…");
        List<String> found = entryPoints(appJar, pkg, shell);
        if (found.size() != 1) {
            System.err.println("[apk2win] hardening shell " + shell + ": no single Application of the app's own " + found);
            return;
        }
        String real = found.get(0);
        System.err.println("[apk2win] hardening shell " + shell + " bypassed: starting " + real);
        Files.writeString(manifest, xml.substring(0, m.start(2)) + real + xml.substring(m.end(2)));
    }

    /**
     * The concrete Application subclass the shell stands in for: one nothing else extends, outside
     * the shell's package, preferably in the app's own package. Among several, a hot-patch loader's
     * entry point (Tinker's) wins: on a device it is the one that runs first.
     */
    static List<String> entryPoints(Path appJar, String pkg, String shell) throws IOException {
        Map<String, String> supers = new HashMap<>();
        Map<String, Integer> access = new HashMap<>();
        try (ZipFile zip = new ZipFile(appJar.toFile())) {
            for (ZipEntry e : Collections.list(zip.entries())) {
                if (!e.getName().endsWith(".class")) continue;
                try (InputStream in = zip.getInputStream(e)) {
                    ClassReader r = new ClassReader(in);
                    supers.put(r.getClassName(), r.getSuperName());
                    access.put(r.getClassName(), r.getAccess());
                }
            }
            Set<String> extended = new HashSet<>(supers.values());
            String shellPackage = shell.substring(0, shell.lastIndexOf('.') + 1).replace('.', '/');
            List<String> all = new ArrayList<>();
            for (String c : supers.keySet()) {
                if (extended.contains(c) || c.startsWith(shellPackage)
                        || (access.get(c) & (Opcodes.ACC_ABSTRACT | Opcodes.ACC_INTERFACE)) != 0) continue;
                String s = supers.get(c);
                while (s != null && !s.equals(APPLICATION)) s = supers.get(s);
                if (s != null) all.add(c);
            }
            String own = pkg.replace('.', '/') + "/";
            List<String> candidates = new ArrayList<>(all.stream().filter(c -> c.startsWith(own)).toList());
            if (candidates.isEmpty()) candidates = all;

            // Several leaves: a hot-patch loader's entry point starts first and loads the rest itself.
            List<String> loaders = candidates.stream().filter(c -> {
                for (String t = supers.get(c); t != null; t = supers.get(t)) if (PATCH_LOADERS.contains(t)) return true;
                return false;
            }).toList();
            return (loaders.isEmpty() ? candidates : loaders).stream().map(c -> c.replace('/', '.')).sorted().toList();
        }
    }
}
