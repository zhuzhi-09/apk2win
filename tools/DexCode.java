import com.googlecode.d2j.DexLabel;
import com.googlecode.d2j.Field;
import com.googlecode.d2j.Method;
import com.googlecode.d2j.Proto;
import com.googlecode.d2j.reader.BaseDexFileReader;
import com.googlecode.d2j.reader.DexFileReader;
import com.googlecode.d2j.reader.MultiDexFileReader;
import com.googlecode.d2j.reader.Op;
import com.googlecode.d2j.visitors.DexClassVisitor;
import com.googlecode.d2j.visitors.DexCodeVisitor;
import com.googlecode.d2j.visitors.DexFileVisitor;
import com.googlecode.d2j.visitors.DexMethodVisitor;
import java.io.InputStream;
import java.util.ArrayList;
import java.util.Enumeration;
import java.util.List;
import java.util.zip.ZipEntry;
import java.util.zip.ZipFile;

/**
 * Dumps the dalvik instructions of one method straight out of an APK, so a converted
 * class can be compared against the bytecode the app actually shipped.
 *
 * Usage: java DexCode &lt;apk&gt; &lt;class descriptor&gt; &lt;method name&gt; [proto, e.g. ()Landroidx/work/d0;]
 */
public final class DexCode {
    private static String fmt(int[] r) {
        StringBuilder sb = new StringBuilder("{");
        for (int i = 0; i < r.length; i++) {
            if (i > 0) {
                sb.append(',');
            }
            sb.append('v').append(r[i]);
        }
        return sb.append('}').toString();
    }

    public static void main(String[] args) throws Exception {
        String target = args[1];
        String mname = args[2];
        String proto = args.length > 3 ? args[3] : null;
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
                        System.out.println("class " + cls + " super=" + superClass);
                    }
                    return new DexClassVisitor() {
                        @Override
                        public DexMethodVisitor visitMethod(int mflags, Method m) {
                            if (!hit || !m.getName().equals(mname)
                                    || (proto != null && !m.getParameterTypes().toString().equals(proto))) {
                                return null;
                            }
                            System.out.println("method " + m.getName() + m.getParameterTypes()
                                    + " -> " + m.getReturnType() + " flags=0x" + Integer.toHexString(mflags));
                            return new DexMethodVisitor() {
                                @Override
                                public DexCodeVisitor visitCode() {
                                    return new DexCodeVisitor() {
                                        private void emit(Op op, String detail) {
                                            System.out.println("  " + op + " " + detail);
                                        }

                                        @Override
                                        public void visitStmt0R(Op op) {
                                            emit(op, "");
                                        }

                                        @Override
                                        public void visitStmt1R(Op op, int a) {
                                            emit(op, "v" + a);
                                        }

                                        @Override
                                        public void visitStmt2R(Op op, int a, int b) {
                                            emit(op, "v" + a + ",v" + b);
                                        }

                                        @Override
                                        public void visitStmt2R1N(Op op, int a, int b, int lit) {
                                            emit(op, "v" + a + ",v" + b + ",#int " + lit);
                                        }

                                        @Override
                                        public void visitStmt3R(Op op, int a, int b, int c) {
                                            emit(op, "v" + a + ",v" + b + ",v" + c);
                                        }

                                        @Override
                                        public void visitTypeStmt(Op op, int a, int b, String type) {
                                            emit(op, "v" + a + ",v" + b + "," + type);
                                        }

                                        @Override
                                        public void visitConstStmt(Op op, int a, Object value) {
                                            emit(op, "v" + a + ", " + value);
                                        }

                                        @Override
                                        public void visitFieldStmt(Op op, int a, int b, Field f) {
                                            emit(op, "v" + a + ",v" + b + "," + f);
                                        }

                                        @Override
                                        public void visitMethodStmt(Op op, int[] a, Method m) {
                                            emit(op, fmt(a) + "," + m.getOwner() + "->" + m.getName()
                                                    + m.getParameterTypes() + "->" + m.getReturnType());
                                        }

                                        @Override
                                        public void visitMethodStmt(Op op, int[] a, Method m, Proto p) {
                                            visitMethodStmt(op, a, m);
                                        }

                                        @Override
                                        public void visitJumpStmt(Op op, int a, int b, DexLabel label) {
                                            emit(op, "v" + a + ", " + label);
                                        }

                                        @Override
                                        public void visitLabel(DexLabel label) {
                                            System.out.println("  " + label + ":");
                                        }

                                        @Override
                                        public void visitTryCatch(DexLabel s, DexLabel e, DexLabel[] h, String[] t) {
                                            System.out.println("  try [" + s + "," + e + ")");
                                        }

                                        @Override
                                        public void visitFillArrayDataStmt(Op op, int a, Object data) {
                                            emit(op, "v" + a + ", " + data);
                                        }

                                        @Override
                                        public void visitFilledNewArrayStmt(Op op, int[] a, String type) {
                                            emit(op, fmt(a) + "," + type);
                                        }
                                    };
                                }
                            };
                        }
                    };
                }
            });
        }
    }
}
