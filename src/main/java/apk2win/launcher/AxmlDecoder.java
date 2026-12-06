package apk2win.launcher;

import java.nio.ByteBuffer;
import java.nio.ByteOrder;
import java.util.ArrayDeque;
import java.util.ArrayList;
import java.util.Deque;
import java.util.LinkedHashMap;
import java.util.List;
import java.util.Map;

/** Decodes Android binary XML (AndroidManifest.xml in an APK) back to text XML. */
final class AxmlDecoder {
    private static final int RES_XML_TYPE = 0x0003;
    private static final int RES_STRING_POOL_TYPE = 0x0001;
    private static final int RES_XML_RESOURCE_MAP_TYPE = 0x0180;
    private static final int RES_XML_START_NAMESPACE_TYPE = 0x0100;
    private static final int RES_XML_END_NAMESPACE_TYPE = 0x0101;
    private static final int RES_XML_START_ELEMENT_TYPE = 0x0102;
    private static final int RES_XML_END_ELEMENT_TYPE = 0x0103;
    private static final int RES_XML_CDATA_TYPE = 0x0104;

    private static final int TYPE_NULL = 0x00;
    private static final int TYPE_REFERENCE = 0x01;
    private static final int TYPE_ATTRIBUTE = 0x02;
    private static final int TYPE_STRING = 0x03;
    private static final int TYPE_FLOAT = 0x04;
    private static final int TYPE_DIMENSION = 0x05;
    private static final int TYPE_FRACTION = 0x06;
    private static final int TYPE_INT_DEC = 0x10;
    private static final int TYPE_INT_HEX = 0x11;
    private static final int TYPE_INT_BOOLEAN = 0x12;
    private static final int TYPE_FIRST_COLOR = 0x1c;
    private static final int TYPE_LAST_COLOR = 0x1f;

    static final String ANDROID_NS = "http://schemas.android.com/apk/res/android";

    private final ResourceNames resources;

    AxmlDecoder(ResourceNames resources) {
        this.resources = resources;
    }

    String decode(byte[] data) {
        ByteBuffer buf = ByteBuffer.wrap(data).order(ByteOrder.LITTLE_ENDIAN);
        if ((buf.getShort(0) & 0xffff) != RES_XML_TYPE) throw new IllegalArgumentException("not binary XML");
        StringPool pool = null;
        int[] resourceMap = new int[0];
        Map<String, String> pendingNs = new LinkedHashMap<>();
        Map<String, String> nsPrefixes = new LinkedHashMap<>();
        Deque<Boolean> hasChildren = new ArrayDeque<>();
        StringBuilder out = new StringBuilder("<?xml version=\"1.0\" encoding=\"utf-8\"?>\n");
        int depth = 0;
        int pos = buf.getShort(2) & 0xffff;
        int end = Math.min(buf.getInt(4), data.length);
        while (pos + 8 <= end) {
            int type = buf.getShort(pos) & 0xffff;
            int headerSize = buf.getShort(pos + 2) & 0xffff;
            int size = buf.getInt(pos + 4);
            if (size <= 0) break;
            int ext = pos + headerSize;
            switch (type) {
                case RES_STRING_POOL_TYPE -> pool = new StringPool(buf, pos);
                case RES_XML_RESOURCE_MAP_TYPE -> {
                    resourceMap = new int[(size - headerSize) / 4];
                    for (int i = 0; i < resourceMap.length; i++) resourceMap[i] = buf.getInt(ext + i * 4);
                }
                case RES_XML_START_NAMESPACE_TYPE -> {
                    String prefix = pool.get(buf.getInt(ext));
                    String uri = pool.get(buf.getInt(ext + 4));
                    pendingNs.put(prefix, uri);
                    nsPrefixes.put(uri, prefix);
                }
                case RES_XML_START_ELEMENT_TYPE -> {
                    closeOpenTag(out, hasChildren);
                    String name = pool.get(buf.getInt(ext + 4));
                    int attrStart = buf.getShort(ext + 8) & 0xffff;
                    int attrSize = buf.getShort(ext + 10) & 0xffff;
                    int attrCount = buf.getShort(ext + 12) & 0xffff;
                    out.append("  ".repeat(depth)).append('<').append(name);
                    for (Map.Entry<String, String> ns : pendingNs.entrySet()) {
                        out.append(" xmlns:").append(ns.getKey()).append("=\"").append(escape(ns.getValue())).append('"');
                    }
                    pendingNs.clear();
                    List<String> attrs = new ArrayList<>();
                    for (int i = 0; i < attrCount; i++) {
                        int a = ext + attrStart + i * attrSize;
                        int nsIdx = buf.getInt(a);
                        int nameIdx = buf.getInt(a + 4);
                        int rawIdx = buf.getInt(a + 8);
                        int dataType = buf.get(a + 15) & 0xff;
                        int value = buf.getInt(a + 16);
                        String attrName = attributeName(pool, resourceMap, nameIdx);
                        String uri = nsIdx == -1 ? null : pool.get(nsIdx);
                        String prefix = uri == null ? null : nsPrefixes.getOrDefault(uri, ANDROID_NS.equals(uri) ? "android" : null);
                        String qname = prefix == null ? attrName : prefix + ":" + attrName;
                        String text = rawIdx != -1 && dataType == TYPE_STRING ? pool.get(rawIdx) : formatValue(pool, dataType, value, rawIdx);
                        attrs.add(" " + qname + "=\"" + escape(text) + "\"");
                    }
                    for (String attr : attrs) out.append('\n').append("  ".repeat(depth + 2)).append(attr.trim());
                    hasChildren.push(false);
                    depth++;
                }
                case RES_XML_END_ELEMENT_TYPE -> {
                    depth--;
                    boolean children = hasChildren.pop();
                    if (children) {
                        out.append("  ".repeat(depth)).append("</").append(pool.get(buf.getInt(ext + 4))).append(">\n");
                    } else {
                        out.append(" />\n");
                    }
                }
                case RES_XML_CDATA_TYPE -> {
                    closeOpenTag(out, hasChildren);
                    out.append(escape(pool.get(buf.getInt(ext)))).append('\n');
                }
                case RES_XML_END_NAMESPACE_TYPE -> { }
                default -> { }
            }
            pos += size;
        }
        return out.toString();
    }

    /** Marks the parent element as having children, finishing its start tag with '>'. */
    private static void closeOpenTag(StringBuilder out, Deque<Boolean> hasChildren) {
        if (!hasChildren.isEmpty() && !hasChildren.peek()) {
            hasChildren.pop();
            hasChildren.push(true);
            out.append(">\n");
        }
    }

    /** Obfuscated APKs may blank attribute names; fall back to the resource map + android.R.attr. */
    private String attributeName(StringPool pool, int[] resourceMap, int nameIdx) {
        String name = pool.get(nameIdx);
        if ((name == null || name.isEmpty()) && nameIdx < resourceMap.length) {
            String res = resources.nameOf(resourceMap[nameIdx]);
            if (res != null) name = res.substring(res.indexOf('/') + 1);
        }
        return name == null ? "attr" + nameIdx : name;
    }

    private String formatValue(StringPool pool, int type, int data, int rawIdx) {
        switch (type) {
            case TYPE_NULL:
                return "";
            case TYPE_REFERENCE:
            case TYPE_ATTRIBUTE: {
                if (data == 0) return "@null";
                String name = resources.nameOf(data);
                char sigil = type == TYPE_REFERENCE ? '@' : '?';
                return name != null ? sigil + name : String.format("%c0x%08x", sigil, data);
            }
            case TYPE_STRING:
                return pool.get(data);
            case TYPE_FLOAT:
                return Float.toString(Float.intBitsToFloat(data));
            case TYPE_DIMENSION:
                return complex(data, new String[] {"px", "dp", "sp", "pt", "in", "mm"});
            case TYPE_FRACTION:
                return complex(data, new String[] {"%", "%p"});
            case TYPE_INT_HEX:
                return String.format("0x%08x", data);
            case TYPE_INT_BOOLEAN:
                return data != 0 ? "true" : "false";
            default:
                if (type >= TYPE_FIRST_COLOR && type <= TYPE_LAST_COLOR) return String.format("#%08x", data);
                if (type == TYPE_INT_DEC) return Integer.toString(data);
                return rawIdx != -1 ? pool.get(rawIdx) : Integer.toString(data);
        }
    }

    private static String complex(int data, String[] units) {
        final float[] radixMults = {1f / (1 << 8), 1f / (1 << 15), 1f / (1 << 23), 1f / (1L << 31)};
        float value = (data & 0xffffff00) * radixMults[(data >> 4) & 3];
        int unit = data & 0xf;
        String suffix = unit < units.length ? units[unit] : "";
        if (value == (int) value) return (int) value + suffix;
        return value + suffix;
    }

    private static String escape(String s) {
        if (s == null) return "";
        StringBuilder b = new StringBuilder(s.length());
        for (char c : s.toCharArray()) {
            switch (c) {
                case '&' -> b.append("&amp;");
                case '<' -> b.append("&lt;");
                case '>' -> b.append("&gt;");
                case '"' -> b.append("&quot;");
                case '\n' -> b.append("&#10;");
                default -> b.append(c);
            }
        }
        return b.toString();
    }
}
