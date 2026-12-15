import org.objectweb.asm.ClassReader;
import org.objectweb.asm.ClassVisitor;
import org.objectweb.asm.MethodVisitor;
import org.objectweb.asm.Opcodes;
import org.objectweb.asm.Type;

import java.io.InputStream;
import java.nio.charset.StandardCharsets;
import java.nio.file.Files;
import java.nio.file.Path;
import java.nio.file.Paths;
import java.util.ArrayList;
import java.util.HashMap;
import java.util.LinkedHashMap;
import java.util.List;
import java.util.Map;
import java.util.zip.ZipEntry;
import java.util.zip.ZipFile;

/**
 * Build-time generator: for each "iface=base" pair, emit a concrete subclass of {@code base}
 * (normally the hidden AIDL {@code IFoo.Stub}) whose every abstract method forwards to
 * {@code com.wkernel.host.FakeServices.call(...)}. The result is a real Binder with a real
 * {@code onTransact}, so the same fake service works in-process and across processes.
 *
 * Usage: GenStubs framework-classes.jar outDir iface=base ...
 */
public class GenStubs {
    static final class M {
        final String name, desc;
        final String[] exceptions;
        M(String name, String desc, String[] exceptions) {
            this.name = name; this.desc = desc; this.exceptions = exceptions;
        }
    }

    static final class C {
        String name, superName;
        String[] interfaces = new String[0];
        boolean isInterface;
        final List<M> abstracts = new ArrayList<>();
        final List<String> concrete = new ArrayList<>();
    }

    /** Class jars searched in order (a[0] is a ';'-separated list). */
    static final List<ZipFile> jars = new ArrayList<>();
    static final Map<String, C> cache = new HashMap<>();

    static C load(String internal) throws Exception {
        C c = cache.get(internal);
        if (c != null) return c;
        ZipFile jar = null;
        ZipEntry e = null;
        for (ZipFile j : jars) {
            e = j.getEntry(internal + ".class");
            if (e != null) { jar = j; break; }
        }
        if (e == null) return null;
        final C nc = new C();
        try (InputStream in = jar.getInputStream(e)) {
            new ClassReader(in).accept(new ClassVisitor(Opcodes.ASM9) {
                @Override
                public void visit(int v, int access, String name, String sig, String sup, String[] itf) {
                    nc.name = name;
                    nc.superName = sup;
                    nc.interfaces = itf == null ? new String[0] : itf;
                    nc.isInterface = (access & Opcodes.ACC_INTERFACE) != 0;
                }
                @Override
                public MethodVisitor visitMethod(int access, String name, String desc, String sig, String[] ex) {
                    if ((access & Opcodes.ACC_STATIC) != 0 || name.startsWith("<")
                            || (access & Opcodes.ACC_SYNTHETIC) != 0) return null;
                    if ((access & Opcodes.ACC_ABSTRACT) != 0) {
                        nc.abstracts.add(new M(name, desc, ex == null ? new String[0] : ex));
                    } else {
                        nc.concrete.add(name + desc);
                    }
                    return null;
                }
            }, ClassReader.SKIP_CODE | ClassReader.SKIP_DEBUG | ClassReader.SKIP_FRAMES);
        }
        cache.put(internal, nc);
        return nc;
    }

    /** Abstract methods of {@code base} that a concrete subclass must implement. */
    static Map<String, M> required(String base) throws Exception {
        Map<String, M> need = new LinkedHashMap<>();
        List<String> impl = new ArrayList<>();
        List<String> itfs = new ArrayList<>();
        for (String k = base; k != null && !k.equals("java/lang/Object"); ) {
            C c = load(k);
            if (c == null) throw new IllegalStateException("missing class " + k);
            impl.addAll(c.concrete);
            for (M m : c.abstracts) need.putIfAbsent(m.name + m.desc, m);
            for (String i : c.interfaces) itfs.add(i);
            k = c.superName;
        }
        for (int i = 0; i < itfs.size(); i++) {
            C c = load(itfs.get(i));
            if (c == null) continue; // java.* etc: Binder/IInterface already cover them
            for (M m : c.abstracts) need.putIfAbsent(m.name + m.desc, m);
            for (String s : c.concrete) impl.add(s); // default methods
            for (String s : c.interfaces) itfs.add(s);
        }
        for (String s : impl) need.remove(s);
        return need;
    }

    static String src(Type t) {
        switch (t.getSort()) {
            case Type.ARRAY: {
                StringBuilder sb = new StringBuilder(src(t.getElementType()));
                for (int i = 0; i < t.getDimensions(); i++) sb.append("[]");
                return sb.toString();
            }
            case Type.OBJECT: return t.getClassName().replace('$', '.');
            default: return t.getClassName();
        }
    }

    static String box(Type t) {
        switch (t.getSort()) {
            case Type.BOOLEAN: return "Boolean";
            case Type.BYTE: return "Byte";
            case Type.CHAR: return "Character";
            case Type.SHORT: return "Short";
            case Type.INT: return "Integer";
            case Type.LONG: return "Long";
            case Type.FLOAT: return "Float";
            case Type.DOUBLE: return "Double";
            default: return null;
        }
    }

    public static void main(String[] a) throws Exception {
        for (String p : a[0].split(";")) jars.add(new ZipFile(p));
        Path out = Paths.get(a[1], "com", "wkernel", "host", "gen");
        Files.createDirectories(out);
        for (int i = 2; i < a.length; i++) {
            String[] kv = a[i].split("=");
            String iface = kv[0], base = kv[1];
            String cls = "S_" + iface.replace('.', '_').replace('$', '_');
            Map<String, M> need = required(base.replace('.', '/'));
            StringBuilder sb = new StringBuilder();
            sb.append("// Generated by tools/wkhost/gen/GenStubs.java - do not edit.\n");
            sb.append("package com.wkernel.host.gen;\n\n");
            sb.append("@SuppressWarnings({\"unchecked\", \"rawtypes\"})\n");
            sb.append("public final class ").append(cls).append(" extends ")
                    .append(base.replace('$', '.')).append(" {\n");
            sb.append("    private static final String D = \"").append(iface).append("\";\n\n");
            for (M m : need.values()) {
                Type rt = Type.getReturnType(m.desc);
                Type[] ps = Type.getArgumentTypes(m.desc);
                sb.append("    @Override public ").append(src(rt)).append(' ').append(m.name).append('(');
                for (int p = 0; p < ps.length; p++) {
                    if (p > 0) sb.append(", ");
                    sb.append(src(ps[p])).append(" a").append(p);
                }
                sb.append(')');
                if (m.exceptions.length > 0) {
                    sb.append(" throws ");
                    for (int e = 0; e < m.exceptions.length; e++) {
                        if (e > 0) sb.append(", ");
                        sb.append(m.exceptions[e].replace('/', '.').replace('$', '.'));
                    }
                }
                sb.append(" {\n        ");
                StringBuilder call = new StringBuilder("com.wkernel.host.FakeServices.call(this, D, \"")
                        .append(m.name).append("\", new Object[] {");
                for (int p = 0; p < ps.length; p++) {
                    if (p > 0) call.append(", ");
                    call.append('a').append(p);
                }
                call.append("}, ").append(src(rt)).append(".class)");
                if (rt.getSort() == Type.VOID) {
                    sb.append(call).append(";\n");
                } else if (box(rt) != null) {
                    sb.append("return (").append(box(rt)).append(") ").append(call).append(";\n");
                } else {
                    sb.append("return (").append(src(rt)).append(") ").append(call).append(";\n");
                }
                sb.append("    }\n");
            }
            sb.append("}\n");
            Files.write(out.resolve(cls + ".java"), sb.toString().getBytes(StandardCharsets.UTF_8));
            System.out.println(cls + ": " + need.size() + " methods");
        }
    }
}
