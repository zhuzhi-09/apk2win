import com.googlecode.d2j.Method;
import com.googlecode.d2j.reader.BaseDexFileReader;
import com.googlecode.d2j.reader.DexFileReader;
import com.googlecode.d2j.reader.MultiDexFileReader;
import com.googlecode.d2j.visitors.DexClassVisitor;
import com.googlecode.d2j.visitors.DexFileVisitor;
import com.googlecode.d2j.visitors.DexMethodVisitor;
import java.io.File;
import java.io.InputStream;
import java.util.ArrayList;
import java.util.Enumeration;
import java.util.List;
import java.util.zip.ZipEntry;
import java.util.zip.ZipFile;

/**
 * Prints the fields and methods of one class straight out of an APK's DEX files, so converted
 * output can be compared against what the app actually shipped.
 *
 * Usage: java DexQuery &lt;apk&gt; &lt;descriptor, e.g. Lg3/a;&gt;
 */
public final class DexQuery {
    public static void main(String[] args) throws Exception {
        String target = args[1];
        try (ZipFile zip = new ZipFile(args[0])) {
            List<DexFileReader> readers = new ArrayList<>();
            Enumeration<? extends ZipEntry> entries = zip.entries();
            while (entries.hasMoreElements()) {
                ZipEntry entry = entries.nextElement();
                if (!entry.getName().matches("classes\\d*\\.dex")) {
                    continue;
                }
                try (InputStream in = zip.getInputStream(entry)) {
                    readers.add(new DexFileReader(in.readAllBytes()));
                }
            }
            if (readers.isEmpty()) {
                System.out.println("no dex found");
                return;
            }
            BaseDexFileReader reader = readers.size() == 1 ? readers.get(0) : new MultiDexFileReader(readers);
            reader.accept(new DexFileVisitor() {
                @Override
                public DexClassVisitor visit(int flags, String cls, String superClass, String[] interfaces) {
                    final boolean hit = cls.equals(target);
                    if (hit) {
                        System.out.println("class " + cls + " flags=0x" + Integer.toHexString(flags)
                                + " super=" + superClass);
                    }
                    return new DexClassVisitor() {
                        @Override
                        public DexMethodVisitor visitMethod(int mflags, Method m) {
                            if (hit) {
                                System.out.println("  " + m.getName() + m.getParameterTypes()
                                        + " -> " + m.getReturnType()
                                        + " flags=0x" + Integer.toHexString(mflags));
                            }
                            return null;
                        }
                    };
                }
            });
        }
    }
}
