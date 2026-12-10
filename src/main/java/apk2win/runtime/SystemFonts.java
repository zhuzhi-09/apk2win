package apk2win.runtime;

import java.io.IOException;
import java.nio.file.Files;
import java.nio.file.Path;
import java.nio.file.StandardCopyOption;
import java.util.ArrayList;
import java.util.LinkedHashMap;
import java.util.List;
import java.util.Map;
import java.util.regex.Matcher;
import java.util.regex.Pattern;
import java.util.stream.Stream;

/**
 * The system font. Android finds its fonts through /system/etc/fonts.xml; here that is the
 * fonts.xml of the AOSP font set Robolectric unpacks into the temp folder, which both the
 * framework's Typeface (Java views) and Skia in native code (Flutter) read. When MiSans is
 * installed (native/fetch-misans.ps1, into .deps/misans) it becomes the system font: its files are
 * linked into a misans/ folder beside the AOSP ones, every named family but the monospace ones is
 * MiSans Latin, and for every language MiSans covers (Chinese, Japanese, the ideographs in Korean,
 * and the ten other scripts it ships) its family is listed ahead of the AOSP one. What MiSans has
 * no glyphs for (hangul, Hebrew, emoji, ...) still falls back to Noto. The AOSP fonts.xml is
 * kept as fonts.aosp.xml and comes back when MiSans is gone or APK2WIN_SYSTEM_FONT=aosp.
 */
public final class SystemFonts {
    private SystemFonts() {}

    private static final String SUBDIR = "misans";
    private static final String ORIGINAL = "fonts.aosp.xml";

    /** MiSans weight names and the CSS weights they stand for. */
    private static final Map<String, Integer> WEIGHTS = new LinkedHashMap<>();
    static {
        String[] w = {"Thin", "ExtraLight", "Light", "Normal", "Regular", "Medium", "Demibold", "Semibold", "Bold", "Heavy"};
        int[] v = {100, 200, 300, 350, 400, 500, 600, 650, 700, 900};
        for (int i = 0; i < w.length; i++) WEIGHTS.put(w[i], v[i]);
    }

    /** MiSans family (file name prefix) -> fonts.xml language, in fallback order. */
    private static final String[][] SCRIPTS = {
        {"MiSans", "zh-Hans"}, {"MiSansL3", "zh-Hans"}, {"MiSansTC", "zh-Hant,zh-Bopo"},
        // MiSans has kana and the ideographs; hangul is not in it and still comes from Noto.
        {"MiSans", "ja"}, {"MiSansL3", "ja"}, {"MiSans", "ko"}, {"MiSansL3", "ko"},
        {"MiSansArabic", "und-Arab"}, {"MiSansThai", "und-Thai"}, {"MiSansDevanagari", "und-Deva"},
        {"MiSansGujarati", "und-Gujr"}, {"MiSansGurmukhi", "und-Guru"}, {"MiSansKhmer", "und-Khmr"},
        {"MiSansLao", "und-Laoo"}, {"MiSansMyanmar", "und-Mymr"}, {"MiSansTibetan", "und-Tibt"},
    };

    /**
     * Named families that become MiSans (Latin) too. Not monospace and serif-monospace: MiSans is
     * proportional, and terminals and code views need every cell the same width.
     */
    private static final String[] NAMED = {
        "sans-serif", "sans-serif-condensed", "serif", "casual", "cursive", "sans-serif-smallcaps", "source-sans-pro",
    };

    private static final Pattern FONT_FILE = Pattern.compile("(MiSans[A-Za-z0-9]*)-([A-Za-z]+)\\.(ttf|otf)");

    /** .deps/misans of the install, or null. */
    public static Path misansDir() {
        if ("aosp".equalsIgnoreCase(System.getenv("APK2WIN_SYSTEM_FONT"))) return null;
        String home = System.getenv("APK2WIN_HOME");
        return home == null ? null : Path.of(home, ".deps", SUBDIR);
    }

    /**
     * Makes MiSans from {@code misans} the system font of an unpacked Android font folder, or
     * restores the AOSP fonts.xml when {@code misans} is null or holds no fonts. Idempotent.
     * Returns whether MiSans is in use.
     */
    public static synchronized boolean apply(Path fontsDir, Path misans) throws IOException {
        Path xml = fontsDir.resolve("fonts.xml");
        Path original = fontsDir.resolve(ORIGINAL);
        Map<String, Map<Integer, String>> families = misans == null ? Map.of() : scan(misans);
        if (families.isEmpty()) {
            if (Files.isRegularFile(original)) Files.move(original, xml, StandardCopyOption.REPLACE_EXISTING);
            return false;
        }
        if (!Files.isRegularFile(xml)) return false;
        if (!Files.isRegularFile(original)) Files.copy(xml, original);

        Path dir = Files.createDirectories(fontsDir.resolve(SUBDIR));
        for (Map<Integer, String> f : families.values()) {
            for (String name : f.values()) {
                Path src = misans.resolve(name), dst = dir.resolve(name);
                if (Files.isRegularFile(dst) && Files.size(dst) == Files.size(src)) continue;
                Files.deleteIfExists(dst);
                try {
                    Files.createLink(dst, src); // same volume: no second copy of ~150 MB
                } catch (IOException | UnsupportedOperationException e) {
                    Files.copy(src, dst);
                }
            }
        }

        String text = fontsXml(Files.readString(original), families);
        if (!text.equals(Files.readString(xml))) {
            Path tmp = fontsDir.resolve("fonts.xml.tmp");
            Files.writeString(tmp, text);
            Files.move(tmp, xml, StandardCopyOption.REPLACE_EXISTING);
        }
        return true;
    }

    /** family -> weight -> file name. */
    private static Map<String, Map<Integer, String>> scan(Path misans) throws IOException {
        Map<String, Map<Integer, String>> out = new LinkedHashMap<>();
        if (!Files.isDirectory(misans)) return out;
        try (Stream<Path> s = Files.list(misans)) {
            for (Path p : s.sorted().toList()) {
                Matcher m = FONT_FILE.matcher(p.getFileName().toString());
                Integer w = m.matches() ? WEIGHTS.get(m.group(2)) : null;
                if (w != null) out.computeIfAbsent(m.group(1), k -> new java.util.TreeMap<>()).put(w, m.group());
            }
        }
        return out;
    }

    private static String fonts(Map<Integer, String> weights, String indent) {
        StringBuilder b = new StringBuilder();
        weights.forEach((w, name) -> b.append(indent).append("<font weight=\"").append(w)
                .append("\" style=\"normal\">").append(SUBDIR).append('/').append(name).append("</font>\n"));
        return b.toString();
    }

    static String fontsXml(String aosp, Map<String, Map<Integer, String>> families) {
        String text = aosp;
        Map<Integer, String> latin = families.getOrDefault("MiSansLatin", families.get("MiSans"));
        if (latin != null) {
            String body = fonts(latin, "        ");
            body = body.substring(0, body.length() - 1);
            for (String name : NAMED) {
                Matcher m = Pattern.compile("(<family name=\"" + Pattern.quote(name) + "\">\\s*\\n)(.*?)(\\s*</family>)",
                        Pattern.DOTALL).matcher(text);
                if (m.find()) text = text.substring(0, m.start(2)) + body + text.substring(m.end(2));
            }
        }
        // Each language's MiSans families go just ahead of the first AOSP family for it.
        Map<String, List<String>> byLang = new LinkedHashMap<>();
        for (String[] s : SCRIPTS) {
            Map<Integer, String> f = families.get(s[0]);
            if (f == null) continue;
            byLang.computeIfAbsent(s[1], k -> new ArrayList<>())
                    .add("    <family lang=\"" + s[1] + "\">\n" + fonts(f, "        ") + "    </family>\n");
        }
        for (Map.Entry<String, List<String>> e : byLang.entrySet()) {
            String block = String.join("", e.getValue());
            int at = text.indexOf("<family lang=\"" + e.getKey() + "\"");
            if (at < 0) at = text.indexOf("</familyset>");
            else at = text.lastIndexOf('\n', at) + 1;
            text = text.substring(0, at) + block + text.substring(at);
        }
        return text;
    }
}
