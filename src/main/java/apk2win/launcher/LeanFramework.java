package apk2win.launcher;

import java.io.IOException;
import java.io.InputStream;
import java.nio.file.Files;
import java.nio.file.Path;
import java.nio.file.StandardCopyOption;
import java.util.ArrayList;
import java.util.Collections;
import java.util.HashMap;
import java.util.HashSet;
import java.util.List;
import java.util.Map;
import java.util.Set;
import java.util.jar.JarEntry;
import java.util.jar.JarFile;
import java.util.jar.JarOutputStream;
import java.util.zip.ZipEntry;
import org.objectweb.asm.AnnotationVisitor;
import org.objectweb.asm.ClassReader;
import org.objectweb.asm.ClassVisitor;
import org.objectweb.asm.ClassWriter;
import org.objectweb.asm.Handle;
import org.objectweb.asm.MethodVisitor;
import org.objectweb.asm.Opcodes;
import org.objectweb.asm.Type;

/**
 * Rewrites Robolectric's preinstrumented android-all so that only methods that have a shadow go
 * through Robolectric's invokedynamic dispatch.
 *
 * <p>The preinstrumented jar turns every framework method into a stub that calls
 * {@code InvokeDynamicSupport.bootstrap(…, MethodHandle original, int isNative)}. At link time
 * Robolectric looks for a shadow method on the exact class (and up the shadow's own superclass
 * chain); when there is none and the method is not native, it binds {@code original}. About
 * 320k methods are dispatched this way while SDK 35 has fewer than 4k shadow implementations, so
 * nearly every call site costs a bootstrap and a few LambdaForm classes only to end up calling
 * {@code original}. This pass replaces those call sites with a direct call to {@code original}.
 *
 * <p>Kept as they are: native methods, and any method whose name matches a shadow method
 * ({@code @Implementation} or {@code @Filter}) of any shadow of that class, across all shadow
 * pickers and SDK ranges and up each shadow's superclass chain. Matching by name alone keeps
 * a few more sites than necessary but never drops a shadow.
 *
 * <p>Shadow creation in each constructor ({@code bootstrapInit}) is dropped for classes with no
 * shadow anywhere up their framework superclass chain. Static initialisation (a plain call into
 * {@code RobolectricInternals}) and call-site interceptors are untouched.
 */
public final class LeanFramework {
    /** Bump when the rewrite changes, so an existing lean jar is rebuilt. */
    static final String VERSION = "1";

    private static final String IMPLEMENTS = "Lorg/robolectric/annotation/Implements;";
    private static final String IMPLEMENTATION = "Lorg/robolectric/annotation/Implementation;";
    private static final String FILTER = "Lorg/robolectric/annotation/Filter;";
    private static final String SUPPORT = "org/robolectric/internal/bytecode/InvokeDynamicSupport";

    private LeanFramework() {}

    public static void main(String[] args) throws IOException {
        List<Path> shadowJars = new ArrayList<>();
        for (int i = 2; i < args.length; i++) shadowJars.add(Path.of(args[i]));
        long t = System.currentTimeMillis();
        Stats s = build(Path.of(args[0]), Path.of(args[1]), shadowJars);
        System.out.printf("[apk2win] lean framework: %d call sites direct, %d kept (%d shadowed, %d native);"
                        + " shadow creation dropped in %d classes, kept in %d; %.1fs%n",
                s.direct, s.shadowed + s.nativeKept, s.shadowed, s.nativeKept, s.initDropped, s.initKept,
                (System.currentTimeMillis() - t) / 1000.0);
    }

    static final class Stats {
        int direct, shadowed, nativeKept, initDropped, initKept;
    }

    /** One shadow class: what it shadows, its superclass, and its shadow method names. */
    private static final class ShadowClass {
        String superName;
        final List<String> targets = new ArrayList<>();
        final Set<String> methods = new HashSet<>();
    }

    static Stats build(Path in, Path out, List<Path> shadowJars) throws IOException {
        Map<String, Set<String>> shadowed = shadowedMethods(shadowJars);
        Set<String> withShadow = classesWithShadow(in, shadowed.keySet());
        Stats stats = new Stats();
        Files.createDirectories(out.getParent());
        // A unique temp name: two launches may build at once; the last move wins, both are equal.
        Path tmp = Files.createTempFile(out.getParent(), "lean", ".tmp");
        try {
            try (JarFile jar = new JarFile(in.toFile());
                 JarOutputStream os = new JarOutputStream(Files.newOutputStream(tmp))) {
                for (JarEntry e : Collections.list(jar.entries())) {
                    byte[] bytes;
                    try (InputStream is = jar.getInputStream(e)) {
                        bytes = is.readAllBytes();
                    }
                    if (e.getName().endsWith(".class")) bytes = rewrite(bytes, shadowed, withShadow, stats);
                    ZipEntry copy = new ZipEntry(e.getName());
                    copy.setTime(e.getTime());
                    os.putNextEntry(copy);
                    os.write(bytes);
                    os.closeEntry();
                }
            }
            Files.move(tmp, out, StandardCopyOption.REPLACE_EXISTING);
        } finally {
            Files.deleteIfExists(tmp);
        }
        return stats;
    }

    /**
     * Framework classes that get a shadow object: Robolectric creates one for the nearest
     * superclass (the class itself included) that has a shadow.
     */
    private static Set<String> classesWithShadow(Path in, Set<String> targets) throws IOException {
        Map<String, String> superOf = new HashMap<>();
        try (JarFile jar = new JarFile(in.toFile())) {
            for (JarEntry e : Collections.list(jar.entries())) {
                if (!e.getName().endsWith(".class")) continue;
                try (InputStream is = jar.getInputStream(e)) {
                    ClassReader r = new ClassReader(is);
                    superOf.put(r.getClassName(), r.getSuperName());
                }
            }
        }
        Set<String> out = new HashSet<>();
        for (String c : superOf.keySet()) {
            for (String k = c; k != null; k = superOf.get(k)) {
                if (targets.contains(k)) {
                    out.add(c);
                    break;
                }
            }
        }
        return out;
    }

    private static byte[] rewrite(byte[] bytes, Map<String, Set<String>> shadowed, Set<String> withShadow,
                                  Stats stats) {
        ClassReader reader = new ClassReader(bytes);
        Set<String> keep = shadowed.getOrDefault(reader.getClassName(), Set.of());
        boolean hasShadow = withShadow.contains(reader.getClassName());
        int before = stats.direct + stats.initDropped;
        // Same operand stack shape before and after, so frames and maxs stay valid.
        ClassWriter writer = new ClassWriter(reader, 0);
        reader.accept(new ClassVisitor(Opcodes.ASM9, writer) {
            @Override
            public MethodVisitor visitMethod(int access, String name, String desc, String sig, String[] ex) {
                return new MethodVisitor(Opcodes.ASM9, super.visitMethod(access, name, desc, sig, ex)) {
                    @Override
                    public void visitInvokeDynamicInsn(String n, String d, Handle bsm, Object... bsmArgs) {
                        if (bsm.getOwner().equals(SUPPORT) && bsm.getName().equals("bootstrapInit")) {
                            // $$robo$init: __robo_data__ = initializing(this). Without a shadow in the
                            // class's chain Robolectric stores a sentinel nothing ever compares
                            // against; null leaves Shadow.extract and the shadowed paths unchanged.
                            if (hasShadow) {
                                stats.initKept++;
                                super.visitInvokeDynamicInsn(n, d, bsm, bsmArgs);
                            } else {
                                stats.initDropped++;
                                super.visitInsn(Opcodes.POP);
                                super.visitInsn(Opcodes.ACONST_NULL);
                            }
                            return;
                        }
                        Handle original = dispatchTarget(bsm, bsmArgs);
                        if (original == null) {
                            super.visitInvokeDynamicInsn(n, d, bsm, bsmArgs);
                            return;
                        }
                        if ((Integer) bsmArgs[1] == 1) {
                            stats.nativeKept++;
                            super.visitInvokeDynamicInsn(n, d, bsm, bsmArgs);
                            return;
                        }
                        if (keep.contains(n)) {
                            stats.shadowed++;
                            super.visitInvokeDynamicInsn(n, d, bsm, bsmArgs);
                            return;
                        }
                        stats.direct++;
                        super.visitMethodInsn(opcode(original), original.getOwner(), original.getName(),
                                original.getDesc(), original.isInterface());
                    }
                };
            }
        }, 0);
        return stats.direct + stats.initDropped == before ? bytes : writer.toByteArray();
    }

    /** The original method of a Robolectric method-dispatch call site, or null for any other indy. */
    private static Handle dispatchTarget(Handle bsm, Object[] args) {
        if (!bsm.getOwner().equals(SUPPORT)) return null;
        if (!bsm.getName().equals("bootstrap") && !bsm.getName().equals("bootstrapStatic")) return null;
        if (args.length != 2 || !(args[0] instanceof Handle h) || !(args[1] instanceof Integer)) return null;
        int tag = h.getTag();
        if (tag != Opcodes.H_INVOKESPECIAL && tag != Opcodes.H_INVOKESTATIC && tag != Opcodes.H_INVOKEVIRTUAL
                && tag != Opcodes.H_INVOKEINTERFACE) {
            return null;
        }
        return h;
    }

    private static int opcode(Handle h) {
        return switch (h.getTag()) {
            case Opcodes.H_INVOKESPECIAL -> Opcodes.INVOKESPECIAL;
            case Opcodes.H_INVOKESTATIC -> Opcodes.INVOKESTATIC;
            case Opcodes.H_INVOKEINTERFACE -> Opcodes.INVOKEINTERFACE;
            default -> Opcodes.INVOKEVIRTUAL;
        };
    }

    /** Framework class (internal name) -> names of methods some shadow of it may implement. */
    static Map<String, Set<String>> shadowedMethods(List<Path> jars) throws IOException {
        Map<String, ShadowClass> all = new HashMap<>();
        for (Path p : jars) {
            try (JarFile jar = new JarFile(p.toFile())) {
                for (JarEntry e : Collections.list(jar.entries())) {
                    if (!e.getName().endsWith(".class") || e.getName().startsWith("META-INF/")) continue;
                    try (InputStream is = jar.getInputStream(e)) {
                        ClassReader reader = new ClassReader(is);
                        all.put(reader.getClassName(), scan(reader));
                    }
                }
            }
        }
        Map<String, Set<String>> out = new HashMap<>();
        for (ShadowClass sc : all.values()) {
            if (sc.targets.isEmpty()) continue;
            Set<String> names = new HashSet<>();
            for (ShadowClass c = sc; c != null; c = c.superName == null ? null : all.get(c.superName)) {
                names.addAll(c.methods);
            }
            for (String target : sc.targets) out.computeIfAbsent(target, k -> new HashSet<>()).addAll(names);
        }
        return out;
    }

    /** Reads a class's superclass, @Implements targets and shadow method names. */
    private static ShadowClass scan(ClassReader reader) {
        ShadowClass sc = new ShadowClass();
        reader.accept(new ClassVisitor(Opcodes.ASM9) {
            @Override
            public void visit(int v, int access, String name, String sig, String superName, String[] itfs) {
                sc.superName = superName;
            }

            @Override
            public AnnotationVisitor visitAnnotation(String desc, boolean visible) {
                if (!desc.equals(IMPLEMENTS)) return null;
                return new AnnotationVisitor(Opcodes.ASM9) {
                    @Override
                    public void visit(String name, Object value) {
                        if (name.equals("value") && value instanceof Type t && !t.getInternalName().equals("java/lang/Void")) {
                            sc.targets.add(t.getInternalName());
                        } else if (name.equals("className") && value instanceof String s && !s.isEmpty()) {
                            sc.targets.add(s.replace('.', '/'));
                        }
                    }
                };
            }

            @Override
            public MethodVisitor visitMethod(int access, String name, String desc, String sig, String[] ex) {
                return new MethodVisitor(Opcodes.ASM9) {
                    @Override
                    public AnnotationVisitor visitAnnotation(String d, boolean visible) {
                        if (!d.equals(IMPLEMENTATION) && !d.equals(FILTER)) return null;
                        sc.methods.add(name);
                        return new AnnotationVisitor(Opcodes.ASM9) {
                            @Override
                            public void visit(String key, Object value) {
                                if (key.equals("methodName") && value instanceof String s && !s.isEmpty()) {
                                    sc.methods.add(s);
                                }
                            }
                        };
                    }
                };
            }
        }, ClassReader.SKIP_CODE | ClassReader.SKIP_DEBUG | ClassReader.SKIP_FRAMES);
        return sc;
    }
}
