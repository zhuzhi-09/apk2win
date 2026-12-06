package apk2win.launcher;

import java.io.IOException;
import java.io.InputStream;
import java.nio.ByteBuffer;
import java.nio.ByteOrder;
import java.nio.file.Path;
import java.util.HashMap;
import java.util.Map;
import java.util.zip.ZipEntry;
import java.util.zip.ZipFile;

/**
 * Maps resource ids to "type/name" so binary XML references can be written back
 * as text ("@string/app_name", "@android:style/Theme.Material").
 * App ids come from the APK's resources.arsc; framework (0x01) ids from the android-all jar's.
 */
final class ResourceNames {
    private static final int RES_TABLE_TYPE = 0x0002;
    private static final int RES_STRING_POOL_TYPE = 0x0001;
    private static final int RES_TABLE_PACKAGE_TYPE = 0x0200;
    private static final int RES_TABLE_TYPE_TYPE = 0x0201;
    private static final int FLAG_SPARSE = 0x01;
    private static final int FLAG_OFFSET16 = 0x02;
    private static final int ENTRY_FLAG_COMPACT = 0x08;
    private static final int NO_ENTRY = 0xffffffff;

    private final Map<Integer, String> names = new HashMap<>();

    /** Returns "type/name", "android:type/name", or null if unknown. */
    String nameOf(int id) {
        return names.get(id);
    }

    void loadArsc(byte[] data) {
        ByteBuffer buf = ByteBuffer.wrap(data).order(ByteOrder.LITTLE_ENDIAN);
        if ((buf.getShort(0) & 0xffff) != RES_TABLE_TYPE) throw new IllegalArgumentException("not a resource table");
        int pos = buf.getShort(2) & 0xffff;
        int end = Math.min(buf.getInt(4), data.length);
        while (pos + 8 <= end) {
            int type = buf.getShort(pos) & 0xffff;
            int size = buf.getInt(pos + 4);
            if (size <= 0) break;
            if (type == RES_TABLE_PACKAGE_TYPE) readPackage(buf, pos, size);
            pos += size;
        }
    }

    private void readPackage(ByteBuffer buf, int start, int size) {
        int headerSize = buf.getShort(start + 2) & 0xffff;
        int pkgId = buf.getInt(start + 8);
        StringPool typeNames = new StringPool(buf, start + buf.getInt(start + 8 + 4 + 256));
        StringPool keyNames = new StringPool(buf, start + buf.getInt(start + 8 + 4 + 256 + 8));
        String prefix = pkgId == 0x01 ? "android:" : "";
        int pos = start + headerSize;
        int end = start + size;
        while (pos + 8 <= end) {
            int type = buf.getShort(pos) & 0xffff;
            int chunkSize = buf.getInt(pos + 4);
            if (chunkSize <= 0) break;
            if (type == RES_TABLE_TYPE_TYPE) {
                int typeId = buf.get(pos + 8) & 0xff;
                int flags = buf.get(pos + 9) & 0xff;
                int entryCount = buf.getInt(pos + 12);
                int entriesStart = pos + buf.getInt(pos + 16);
                int offsets = pos + (buf.getShort(pos + 2) & 0xffff);
                String typeName = typeNames.get(typeId - 1);
                for (int i = 0; i < entryCount; i++) {
                    int index;
                    int offset;
                    if ((flags & FLAG_SPARSE) != 0) {
                        index = buf.getShort(offsets + i * 4) & 0xffff;
                        offset = (buf.getShort(offsets + i * 4 + 2) & 0xffff) * 4;
                    } else if ((flags & FLAG_OFFSET16) != 0) {
                        index = i;
                        int o = buf.getShort(offsets + i * 2) & 0xffff;
                        offset = o == 0xffff ? NO_ENTRY : o * 4;
                    } else {
                        index = i;
                        offset = buf.getInt(offsets + i * 4);
                    }
                    if (offset == NO_ENTRY) continue;
                    int e = entriesStart + offset;
                    int entryFlags = buf.getShort(e + 2) & 0xffff;
                    int key = (entryFlags & ENTRY_FLAG_COMPACT) != 0
                            ? buf.getShort(e) & 0xffff
                            : buf.getInt(e + 4);
                    int id = (pkgId << 24) | (typeId << 16) | index;
                    names.putIfAbsent(id, prefix + typeName + "/" + keyNames.get(key));
                }
            }
            pos += chunkSize;
        }
    }

    /** Loads framework (0x01) ids from the framework resources.arsc inside an android-all jar. */
    void loadFramework(Path androidAllJar) throws IOException {
        try (ZipFile zip = new ZipFile(androidAllJar.toFile())) {
            ZipEntry arsc = zip.getEntry("resources.arsc");
            if (arsc == null) throw new IOException("no resources.arsc in " + androidAllJar);
            loadArsc(readAll(zip.getInputStream(arsc)));
        }
    }

    static byte[] readAll(InputStream in) throws IOException {
        try (in) {
            return in.readAllBytes();
        }
    }
}
