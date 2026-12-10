package apk2win.launcher;

import java.awt.Color;
import java.awt.Graphics2D;
import java.awt.RenderingHints;
import java.awt.geom.RoundRectangle2D;
import java.awt.image.BufferedImage;
import java.io.ByteArrayInputStream;
import java.io.IOException;
import java.nio.charset.StandardCharsets;
import java.nio.file.Path;
import java.util.ArrayList;
import java.util.Comparator;
import java.util.List;
import java.util.Locale;
import java.util.TreeSet;
import java.util.zip.ZipEntry;
import java.util.zip.ZipFile;
import javax.imageio.ImageIO;
import javax.xml.parsers.DocumentBuilderFactory;
import org.w3c.dom.Document;
import org.w3c.dom.Element;
import org.w3c.dom.NodeList;

/** What the app manager needs to know about an APK, read from its manifest and resources. */
final class ApkInfo {
    static final int ICON_SIZE = 192;

    String packageName;
    long versionCode;
    String versionName = "";
    String label;
    String launcherActivity;
    int minSdk;
    int targetSdk;
    /** Native code ABIs found under lib/ (e.g. arm64-v8a); empty for pure Java/Kotlin apps. */
    List<String> abis = new ArrayList<>();
    /** Decoded text AndroidManifest.xml. */
    String manifestXml;
    /** Launcher icon, ICON_SIZE square, or null if none could be decoded. */
    BufferedImage icon;

    static ApkInfo read(Path apk, Path androidAllJar) throws IOException {
        ApkInfo info = new ApkInfo();
        try (ZipFile zip = new ZipFile(apk.toFile())) {
            ResourceNames res = new ResourceNames();
            res.loadFramework(androidAllJar);
            ZipEntry arsc = zip.getEntry("resources.arsc");
            if (arsc != null) res.loadArsc(ResourceNames.readAll(zip.getInputStream(arsc)));
            ZipEntry manifest = zip.getEntry("AndroidManifest.xml");
            if (manifest == null) throw new IOException("not an APK (no AndroidManifest.xml)");
            AxmlDecoder decoder = new AxmlDecoder(res);
            info.manifestXml = decoder.decode(ResourceNames.readAll(zip.getInputStream(manifest)));

            Document doc = parseXml(info.manifestXml);
            Element root = doc.getDocumentElement();
            info.packageName = root.getAttribute("package");
            info.versionName = root.getAttributeNS(AxmlDecoder.ANDROID_NS, "versionName");
            info.versionCode = parseLong(root.getAttributeNS(AxmlDecoder.ANDROID_NS, "versionCode"));
            NodeList sdk = root.getElementsByTagName("uses-sdk");
            if (sdk.getLength() > 0) {
                Element s = (Element) sdk.item(0);
                info.minSdk = (int) parseLong(s.getAttributeNS(AxmlDecoder.ANDROID_NS, "minSdkVersion"));
                info.targetSdk = (int) parseLong(s.getAttributeNS(AxmlDecoder.ANDROID_NS, "targetSdkVersion"));
            }
            info.launcherActivity = findLauncherActivity(doc, info.packageName);

            Element app = (Element) root.getElementsByTagName("application").item(0);
            String labelRef = app != null ? app.getAttributeNS(AxmlDecoder.ANDROID_NS, "label") : "";
            info.label = resolveString(res, labelRef);
            if (info.label == null || info.label.isBlank()) info.label = info.packageName;

            String iconRef = app != null ? app.getAttributeNS(AxmlDecoder.ANDROID_NS, "icon") : "";
            info.icon = loadIcon(zip, res, decoder, iconRef);

            TreeSet<String> abis = new TreeSet<>();
            for (ZipEntry e : java.util.Collections.list(zip.entries())) {
                String n = e.getName();
                if (n.startsWith("lib/") && n.endsWith(".so")) {
                    String[] parts = n.split("/");
                    if (parts.length >= 3) abis.add(parts[1]);
                }
            }
            info.abis.addAll(abis);
        }
        return info;
    }

    static Document parseXml(String xml) throws IOException {
        try {
            DocumentBuilderFactory dbf = DocumentBuilderFactory.newInstance();
            dbf.setNamespaceAware(true);
            return dbf.newDocumentBuilder().parse(new ByteArrayInputStream(xml.getBytes(StandardCharsets.UTF_8)));
        } catch (Exception e) {
            throw new IOException("bad XML: " + e.getMessage(), e);
        }
    }

    /**
     * The MAIN/LAUNCHER activity, skipping components declared {@code android:enabled="false"}
     * (NetEase Cloud Music lists a disabled LeakCanary screen and ~190 disabled icon aliases ahead
     * of the one enabled alias). If every candidate is disabled, the first one.
     */
    static String findLauncherActivity(Document doc, String pkg) {
        String enabled = findLauncherActivity(doc, pkg, true);
        return enabled != null ? enabled : findLauncherActivity(doc, pkg, false);
    }

    private static String findLauncherActivity(Document doc, String pkg, boolean enabledOnly) {
        NodeList all = doc.getElementsByTagName("*");
        for (int i = 0; i < all.getLength(); i++) {
            Element e = (Element) all.item(i);
            String tag = e.getTagName();
            if (!tag.equals("activity") && !tag.equals("activity-alias")) continue;
            if (enabledOnly && "false".equals(e.getAttributeNS(AxmlDecoder.ANDROID_NS, "enabled"))) continue;
            boolean main = false;
            boolean launcher = false;
            NodeList children = e.getElementsByTagName("*");
            for (int j = 0; j < children.getLength(); j++) {
                Element c = (Element) children.item(j);
                String name = c.getAttributeNS(AxmlDecoder.ANDROID_NS, "name");
                if (c.getTagName().equals("action") && name.equals("android.intent.action.MAIN")) main = true;
                if (c.getTagName().equals("category") && name.equals("android.intent.category.LAUNCHER")) launcher = true;
            }
            if (main && launcher) {
                String name = e.getAttributeNS(AxmlDecoder.ANDROID_NS, tag.equals("activity-alias") ? "targetActivity" : "name");
                if (name.startsWith(".")) return pkg + name;
                if (!name.contains(".")) return pkg + "." + name;
                return name;
            }
        }
        return null;
    }

    private static long parseLong(String s) {
        try {
            return s == null || s.isEmpty() ? 0 : Long.parseLong(s.trim());
        } catch (NumberFormatException e) {
            return 0;
        }
    }

    /** "@string/x" -> best value for the user's locale; literal text is returned as is. */
    private static String resolveString(ResourceNames res, String ref) {
        if (ref == null || !ref.startsWith("@")) return ref;
        Integer id = res.idOf(ref.substring(1));
        if (id == null) return null;
        Locale locale = Locale.getDefault();
        ResourceNames.Value best = null;
        int bestScore = -1;
        for (ResourceNames.Value v : follow(res, id)) {
            if (v.string() == null) continue;
            int score;
            if (v.language().isEmpty()) score = 1;
            else if (!v.language().equalsIgnoreCase(locale.getLanguage())) continue;
            else if (v.country().isEmpty()) score = 2;
            else score = v.country().equalsIgnoreCase(locale.getCountry()) ? 3 : 0;
            if (score > bestScore) {
                best = v;
                bestScore = score;
            }
        }
        return best != null ? best.string() : null;
    }

    /** Values of a resource, following references (aliases) a few levels deep. */
    private static List<ResourceNames.Value> follow(ResourceNames res, int id) {
        List<ResourceNames.Value> out = new ArrayList<>();
        for (ResourceNames.Value v : res.valuesOf(id)) {
            if (v.type() == ResourceNames.TYPE_REFERENCE && v.data() != id && out.size() < 64) {
                for (ResourceNames.Value t : res.valuesOf(v.data())) {
                    if (t.type() != ResourceNames.TYPE_REFERENCE) out.add(t);
                }
            } else {
                out.add(v);
            }
        }
        return out;
    }

    /**
     * Highest-density bitmap for the icon; for adaptive icons (XML), composite background and
     * foreground layers. Returns null when only vector drawables or undecodable formats exist.
     */
    private static BufferedImage loadIcon(ZipFile zip, ResourceNames res, AxmlDecoder decoder, String ref) {
        if (ref == null || !ref.startsWith("@")) return null;
        Integer id = res.idOf(ref.substring(1));
        if (id == null) return null;
        List<ResourceNames.Value> candidates = new ArrayList<>(follow(res, id));
        candidates.sort(Comparator.comparingInt(v -> -densityRank(v.density())));
        for (ResourceNames.Value v : candidates) {
            String path = v.string();
            if (path == null || path.endsWith(".xml")) continue;
            BufferedImage img = readImage(zip, path);
            if (img != null) return square(img);
        }
        for (ResourceNames.Value v : candidates) {
            String path = v.string();
            if (path != null && path.endsWith(".xml")) {
                BufferedImage img = adaptiveIcon(zip, res, decoder, path);
                if (img != null) return img;
            }
        }
        return null;
    }

    /** anydpi (0xfffe) and nodpi (0xffff) rank below real densities for bitmaps. */
    private static int densityRank(int density) {
        return density >= 0xfffe ? 0 : density;
    }

    private static BufferedImage readImage(ZipFile zip, String path) {
        try {
            ZipEntry e = zip.getEntry(path);
            if (e == null) return null;
            return ImageIO.read(zip.getInputStream(e)); // PNG/JPEG; WebP is not supported by ImageIO
        } catch (IOException e) {
            return null;
        }
    }

    private static BufferedImage adaptiveIcon(ZipFile zip, ResourceNames res, AxmlDecoder decoder, String path) {
        try {
            ZipEntry e = zip.getEntry(path);
            if (e == null) return null;
            Document doc = parseXml(decoder.decode(ResourceNames.readAll(zip.getInputStream(e))));
            Element root = doc.getDocumentElement();
            if (!root.getTagName().equals("adaptive-icon")) return null;
            Object background = layer(zip, res, root, "background");
            Object foreground = layer(zip, res, root, "foreground");
            if (!(foreground instanceof BufferedImage) && !(background instanceof BufferedImage)) return null;
            // Layers are 108dp with the visible 72dp in the middle: draw them at 1.5x and clip.
            BufferedImage out = new BufferedImage(ICON_SIZE, ICON_SIZE, BufferedImage.TYPE_INT_ARGB);
            Graphics2D g = out.createGraphics();
            g.setRenderingHint(RenderingHints.KEY_ANTIALIASING, RenderingHints.VALUE_ANTIALIAS_ON);
            g.setRenderingHint(RenderingHints.KEY_INTERPOLATION, RenderingHints.VALUE_INTERPOLATION_BICUBIC);
            g.setClip(new RoundRectangle2D.Float(0, 0, ICON_SIZE, ICON_SIZE, ICON_SIZE * 0.45f, ICON_SIZE * 0.45f));
            int big = ICON_SIZE * 3 / 2;
            int off = -(big - ICON_SIZE) / 2;
            for (Object layer : new Object[] {background, foreground}) {
                if (layer instanceof Color c) {
                    g.setColor(c);
                    g.fillRect(0, 0, ICON_SIZE, ICON_SIZE);
                } else if (layer instanceof BufferedImage img) {
                    g.drawImage(img, off, off, big, big, null);
                }
            }
            g.dispose();
            return out;
        } catch (IOException ex) {
            return null;
        }
    }

    /** A layer of an adaptive icon: a Color, a BufferedImage, or null. */
    private static Object layer(ZipFile zip, ResourceNames res, Element root, String tag) {
        NodeList nodes = root.getElementsByTagName(tag);
        if (nodes.getLength() == 0) return null;
        String drawable = ((Element) nodes.item(0)).getAttributeNS(AxmlDecoder.ANDROID_NS, "drawable");
        if (drawable.startsWith("#")) return parseColor(drawable);
        if (!drawable.startsWith("@")) return null;
        Integer id = res.idOf(drawable.substring(1));
        if (id == null) return null;
        List<ResourceNames.Value> values = new ArrayList<>(follow(res, id));
        values.sort(Comparator.comparingInt(v -> -densityRank(v.density())));
        for (ResourceNames.Value v : values) {
            if (v.type() >= ResourceNames.TYPE_FIRST_COLOR && v.type() <= ResourceNames.TYPE_LAST_COLOR) {
                return new Color(v.data(), true);
            }
            if (v.string() != null && !v.string().endsWith(".xml")) {
                BufferedImage img = readImage(zip, v.string());
                if (img != null) return img;
            }
        }
        return null;
    }

    private static Color parseColor(String s) {
        try {
            long v = Long.parseLong(s.substring(1), 16);
            if (s.length() <= 7) v |= 0xff000000L;
            return new Color((int) v, true);
        } catch (NumberFormatException e) {
            return null;
        }
    }

    /** Scales an image into an ICON_SIZE square. */
    private static BufferedImage square(BufferedImage src) {
        BufferedImage out = new BufferedImage(ICON_SIZE, ICON_SIZE, BufferedImage.TYPE_INT_ARGB);
        Graphics2D g = out.createGraphics();
        g.setRenderingHint(RenderingHints.KEY_INTERPOLATION, RenderingHints.VALUE_INTERPOLATION_BICUBIC);
        g.setRenderingHint(RenderingHints.KEY_RENDERING, RenderingHints.VALUE_RENDER_QUALITY);
        g.drawImage(src, 0, 0, ICON_SIZE, ICON_SIZE, null);
        g.dispose();
        return out;
    }
}
