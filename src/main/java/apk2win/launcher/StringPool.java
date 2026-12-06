package apk2win.launcher;

import java.nio.ByteBuffer;
import java.nio.charset.StandardCharsets;

/** ResStringPool chunk (type 0x0001) as used by binary XML and resources.arsc. */
final class StringPool {
    private static final int UTF8_FLAG = 1 << 8;

    private final String[] strings;

    /** @param buf little-endian buffer; {@code start} is the offset of the chunk header. */
    StringPool(ByteBuffer buf, int start) {
        int headerSize = buf.getShort(start + 2) & 0xffff;
        int count = buf.getInt(start + 8);
        int flags = buf.getInt(start + 16);
        int stringsStart = buf.getInt(start + 20);
        boolean utf8 = (flags & UTF8_FLAG) != 0;
        strings = new String[count];
        int offsets = start + headerSize;
        for (int i = 0; i < count; i++) {
            int p = start + stringsStart + buf.getInt(offsets + i * 4);
            strings[i] = utf8 ? readUtf8(buf, p) : readUtf16(buf, p);
        }
    }

    String get(int index) {
        return index >= 0 && index < strings.length ? strings[index] : null;
    }

    int size() {
        return strings.length;
    }

    private static String readUtf8(ByteBuffer buf, int p) {
        // character length (1-2 bytes), then byte length (1-2 bytes)
        int b = buf.get(p++) & 0xff;
        if ((b & 0x80) != 0) p++;
        int len = buf.get(p++) & 0xff;
        if ((len & 0x80) != 0) len = ((len & 0x7f) << 8) | (buf.get(p++) & 0xff);
        byte[] bytes = new byte[len];
        buf.get(p, bytes);
        return new String(bytes, StandardCharsets.UTF_8);
    }

    private static String readUtf16(ByteBuffer buf, int p) {
        int len = buf.getShort(p) & 0xffff;
        p += 2;
        if ((len & 0x8000) != 0) {
            len = ((len & 0x7fff) << 16) | (buf.getShort(p) & 0xffff);
            p += 2;
        }
        char[] chars = new char[len];
        for (int i = 0; i < len; i++) chars[i] = buf.getChar(p + i * 2);
        return new String(chars);
    }
}
