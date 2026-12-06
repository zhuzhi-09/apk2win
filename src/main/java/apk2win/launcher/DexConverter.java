package apk2win.launcher;

import com.googlecode.d2j.dex.Dex2jar;
import com.googlecode.d2j.Method;
import com.googlecode.d2j.reader.DexFileReader;
import com.googlecode.d2j.reader.Op;
import com.googlecode.d2j.visitors.DexClassVisitor;
import com.googlecode.d2j.visitors.DexCodeVisitor;
import com.googlecode.d2j.visitors.DexFileVisitor;
import com.googlecode.d2j.visitors.DexMethodVisitor;
import java.io.IOException;
import java.net.URI;
import java.nio.file.FileSystem;
import java.nio.file.FileSystems;
import java.nio.file.Files;
import java.nio.file.Path;
import java.util.ArrayList;
import java.util.HashMap;
import java.util.HashSet;
import java.util.List;
import java.util.Map;
import java.util.Set;
import java.util.zip.ZipEntry;
import java.util.zip.ZipFile;
import org.objectweb.asm.ClassReader;
import org.objectweb.asm.ClassWriter;
import org.objectweb.asm.Opcodes;
import org.objectweb.asm.Type;
import org.objectweb.asm.tree.AbstractInsnNode;
import org.objectweb.asm.tree.ClassNode;
import org.objectweb.asm.tree.InsnList;
import org.objectweb.asm.tree.InsnNode;
import org.objectweb.asm.tree.MethodInsnNode;
import org.objectweb.asm.tree.MethodNode;
import org.objectweb.asm.tree.TypeInsnNode;
import org.objectweb.asm.tree.VarInsnNode;

/** Converts every classesN.dex in an APK into one jar of JVM bytecode (via dex2jar). */
final class DexConverter {
    private DexConverter() {}

    static void convert(Path apk, Path outJar) throws IOException {
        Path tmp = outJar.resolveSibling(outJar.getFileName() + ".tmp");
        Files.deleteIfExists(tmp);
        List<String> failures = new ArrayList<>();
        Map<String, List<String>> dexAllocations = new HashMap<>();
        URI uri = URI.create("jar:" + tmp.toUri());
        try (ZipFile zip = new ZipFile(apk.toFile());
             FileSystem fs = FileSystems.newFileSystem(uri, Map.of("create", "true"))) {
            for (int i = 1; ; i++) {
                ZipEntry dex = zip.getEntry(i == 1 ? "classes.dex" : "classes" + i + ".dex");
                if (dex == null) break;
                byte[] bytes = ResourceNames.readAll(zip.getInputStream(dex));
                collectNewInstances(bytes, dexAllocations);
                Dex2jar.from(bytes)
                        .reUseReg(false)
                        .topoLogicalSort()
                        // Debug line/local-variable tables are not used by the runtime and can
                        // dominate memory use in large Kotlin multi-dex applications.
                        .skipDebug(true)
                        .optimizeSynchronized()
                        .skipExceptions(false)
                        // Modern JVMs require StackMapTable frames for branching code.
                        .computeFrames(true)
                        .withExceptionHandler(new com.googlecode.d2j.dex.DexExceptionHandler() {
                            @Override
                            public void handleFileException(Exception e) {
                                failures.add("file: " + e);
                            }

                            @Override
                            public void handleMethodTranslateException(
                                    com.googlecode.d2j.Method method,
                                    com.googlecode.d2j.node.DexMethodNode node,
                                    org.objectweb.asm.MethodVisitor mv,
                                    Exception e) {
                                failures.add(method + ": " + e);
                            }
                        })
                        .to(fs.getPath("/"));
            }
        }
        if (!failures.isEmpty()) {
            System.err.println("[apk2win] dex2jar: " + failures.size() + " method(s) failed to convert:");
            failures.stream().limit(20).forEach(f -> System.err.println("  " + f));
        }
        rewritePathCalls(uri, dexAllocations);
        Files.move(tmp, outJar, java.nio.file.StandardCopyOption.REPLACE_EXISTING);
    }

    /** Applies {@link PathCallRewriter} and {@link NativeRewriter} to every class in the converted jar. */
    private static void rewritePathCalls(URI jar, Map<String, List<String>> dexAllocations) throws IOException {
        int rewritten = 0;
        int constructorFixes = 0;
        try (FileSystem fs = FileSystems.newFileSystem(jar, Map.of());
             var paths = Files.walk(fs.getPath("/"))) {
            List<Path> classes = paths.filter(x -> x.toString().endsWith(".class")).toList();
            Map<String, String> superClasses = new HashMap<>();
            for (Path p : classes) {
                ClassReader reader = new ClassReader(Files.readAllBytes(p));
                superClasses.put(reader.getClassName(), reader.getSuperName());
            }
            Map<String, Set<String>> syntheticConstructors = new HashMap<>();
            for (Path p : classes) {
                byte[] in = Files.readAllBytes(p);
                byte[] out = NativeRewriter.rewrite(PathCallRewriter.rewrite(in));
                ClassNode node = new ClassNode();
                new ClassReader(out).accept(node, 0);
                boolean fixed = fixDirectSuperclassInstantiations(node, superClasses, dexAllocations, syntheticConstructors);
                if (out != in || fixed) {
                    Files.write(p, fixed ? writeClass(node) : out);
                }
                if (out != in) rewritten++;
            }
            for (Map.Entry<String, Set<String>> entry : syntheticConstructors.entrySet()) {
                String target = entry.getKey();
                Path p = fs.getPath("/" + target + ".class");
                if (!Files.isRegularFile(p)) continue;
                ClassNode node = new ClassNode();
                new ClassReader(Files.readAllBytes(p)).accept(node, 0);
                if (node.superName == null || (node.access & (Opcodes.ACC_INTERFACE | Opcodes.ACC_ABSTRACT)) != 0) continue;
                for (String desc : entry.getValue()) {
                    boolean hasConstructor = node.methods.stream().anyMatch(m -> m.name.equals("<init>") && m.desc.equals(desc));
                    if (hasConstructor) continue;
                    Type[] args = Type.getArgumentTypes(desc);
                    MethodNode ctor = new MethodNode(Opcodes.ACC_PUBLIC, "<init>", desc, null, null);
                    InsnList code = ctor.instructions;
                    code.add(new VarInsnNode(Opcodes.ALOAD, 0));
                    int local = 1;
                    int stack = 1;
                    for (Type arg : args) {
                        code.add(new VarInsnNode(arg.getOpcode(Opcodes.ILOAD), local));
                        local += arg.getSize();
                        stack += arg.getSize();
                    }
                    code.add(new MethodInsnNode(Opcodes.INVOKESPECIAL, node.superName, "<init>", desc, false));
                    code.add(new InsnNode(Opcodes.RETURN));
                    ctor.maxStack = stack;
                    ctor.maxLocals = local;
                    node.methods.add(ctor);
                    constructorFixes++;
                }
                Files.write(p, writeClass(node));
            }
        }
        if (rewritten > 0) System.out.println("[apk2win] path/native calls rewritten in " + rewritten + " class(es)");
        if (constructorFixes > 0) System.out.println("[apk2win] synthesized " + constructorFixes + " DEX-compatible constructor(s)");
    }

    private static boolean fixDirectSuperclassInstantiations(ClassNode owner,
            Map<String, String> superClasses, Map<String, List<String>> dexAllocations,
            Map<String, Set<String>> targets) {
        boolean changed = false;
        for (MethodNode method : owner.methods) {
            List<String> types = dexAllocations.getOrDefault(owner.name + "->" + method.name + method.desc, List.of());
            int allocationIndex = 0;
            for (AbstractInsnNode insn = method.instructions.getFirst(); insn != null; insn = insn.getNext()) {
                if (!(insn instanceof TypeInsnNode allocation) || allocation.getOpcode() != Opcodes.NEW) continue;
                if (allocationIndex >= types.size()) break;
                String allocatedType = types.get(allocationIndex++);
                String translatedType = allocation.desc;
                if (allocatedType.equals(translatedType)
                        || !translatedType.equals(superClasses.get(allocatedType))) continue;
                AbstractInsnNode dup = nextOpcode(insn);
                if (dup == null || dup.getOpcode() != Opcodes.DUP) continue;
                MethodInsnNode call = findConstructorCall(dup.getNext(), translatedType);
                if (call == null || call.getOpcode() != Opcodes.INVOKESPECIAL) continue;
                allocation.desc = allocatedType;
                call.owner = allocatedType;
                targets.computeIfAbsent(allocatedType, ignored -> new HashSet<>()).add(call.desc);
                changed = true;
            }
        }
        return changed;
    }

    private static void collectNewInstances(byte[] dex, Map<String, List<String>> allocations) {
        new DexFileReader(dex).accept(new DexFileVisitor() {
            @Override
            public DexClassVisitor visit(int access, String className, String superClass, String[] interfaces) {
                return new DexClassVisitor() {
                    @Override
                    public DexMethodVisitor visitMethod(int access, Method method) {
                        return new DexMethodVisitor() {
                            @Override
                            public DexCodeVisitor visitCode() {
                                return new DexCodeVisitor() {
                                    @Override
                                    public void visitTypeStmt(Op op, int a, int b, String type) {
                                        if (op == Op.NEW_INSTANCE) {
                                            allocations.computeIfAbsent(methodKey(method), ignored -> new ArrayList<>())
                                                    .add(Type.getType(type).getInternalName());
                                        }
                                    }
                                };
                            }
                        };
                    }
                };
            }
        });
    }

    private static String methodKey(Method method) {
        String owner = method.getOwner();
        if (owner.startsWith("L") && owner.endsWith(";")) owner = owner.substring(1, owner.length() - 1);
        return owner + "->" + method.getName() + method.getDesc();
    }

    private static MethodInsnNode findConstructorCall(AbstractInsnNode insn, String owner) {
        for (AbstractInsnNode current = insn; current != null; current = current.getNext()) {
            if (current instanceof MethodInsnNode call && call.getOpcode() == Opcodes.INVOKESPECIAL
                    && call.name.equals("<init>") && call.owner.equals(owner)) return call;
            if (current instanceof VarInsnNode var && var.getOpcode() == Opcodes.ASTORE) return null;
        }
        return null;
    }

    private static AbstractInsnNode nextOpcode(AbstractInsnNode insn) {
        AbstractInsnNode next = insn.getNext();
        while (next != null && next.getOpcode() < 0) next = next.getNext();
        return next;
    }

    private static byte[] writeClass(ClassNode node) {
        ClassWriter writer = new ClassWriter(ClassWriter.COMPUTE_MAXS);
        node.accept(writer);
        return writer.toByteArray();
    }
}
