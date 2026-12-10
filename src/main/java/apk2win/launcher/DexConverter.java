package apk2win.launcher;

import com.googlecode.d2j.dex.Dex2jar;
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
import java.io.IOException;
import java.net.URI;
import java.nio.file.FileSystem;
import java.nio.file.FileSystems;
import java.nio.file.Files;
import java.nio.file.Path;
import java.util.ArrayDeque;
import java.util.ArrayList;
import java.util.Comparator;
import java.util.Deque;
import java.util.HashMap;
import java.util.HashSet;
import java.util.LinkedHashMap;
import java.util.LinkedHashSet;
import java.util.List;
import java.util.Map;
import java.util.Set;
import java.util.zip.ZipEntry;
import java.util.zip.ZipFile;
import org.objectweb.asm.ClassReader;
import org.objectweb.asm.ClassVisitor;
import org.objectweb.asm.ClassWriter;
import org.objectweb.asm.MethodVisitor;
import org.objectweb.asm.Opcodes;
import org.objectweb.asm.Type;
import org.objectweb.asm.tree.AbstractInsnNode;
import org.objectweb.asm.tree.ClassNode;
import org.objectweb.asm.tree.FieldInsnNode;
import org.objectweb.asm.tree.FrameNode;
import org.objectweb.asm.tree.IincInsnNode;
import org.objectweb.asm.tree.InnerClassNode;
import org.objectweb.asm.tree.InsnList;
import org.objectweb.asm.tree.InsnNode;
import org.objectweb.asm.tree.IntInsnNode;
import org.objectweb.asm.tree.JumpInsnNode;
import org.objectweb.asm.tree.LabelNode;
import org.objectweb.asm.tree.LdcInsnNode;
import org.objectweb.asm.tree.LineNumberNode;
import org.objectweb.asm.tree.LookupSwitchInsnNode;
import org.objectweb.asm.tree.MethodInsnNode;
import org.objectweb.asm.tree.MethodNode;
import org.objectweb.asm.tree.TableSwitchInsnNode;
import org.objectweb.asm.tree.TypeInsnNode;
import org.objectweb.asm.tree.VarInsnNode;

/** Converts every classesN.dex in an APK into one jar of JVM bytecode (via dex2jar). */
final class DexConverter {
    private DexConverter() {}

    /**
     * Translate method bodies with {@link DirectTranslator}, keeping dex2jar for class structure
     * and for the methods the translator turns down. -Dapk2win.directTranslate=false: dex2jar only.
     */
    private static final boolean DIRECT =
            Boolean.parseBoolean(System.getProperty("apk2win.directTranslate", "true"));

    /** Instructions x registers past which a method is not converted (see convertCode). */
    private static final long MAX_CELLS = Long.getLong("apk2win.maxMethodCells", 8_000_000L);

    static void convert(Path apk, Path outJar, Path androidStubs) throws IOException {
        Path tmp = outJar.resolveSibling(outJar.getFileName() + ".tmp");
        Files.deleteIfExists(tmp);
        List<String> failures = new ArrayList<>();
        // Methods dex2jar wrote (DirectTranslator turned them down, or they were stubbed): only
        // these get the dex2jar-specific repairs. Recorded this way round because they are the
        // few; a set of every directly translated method is a million strings in a big app.
        Set<String> dex2jarMethods = new HashSet<>();
        // Reading the field an allocation is stored into is still too sharp for the general case:
        // it fixed Device Info and broke Breezy (androidx.compose.animation.core.u.<init>(View)
        // stores into an Impl field whose declared type is unrelated to the allocated class). Keep
        // it to the app it was developed against until the matching rules stop misfiring.
        boolean aggressiveAllocations = outJar.toString().contains("com.liuzh.deviceinfo");
        Map<String, List<String>> dexAllocations = new HashMap<>();
        // dex2jar rewrites descs, so a method whose parameters were obfuscated no longer matches the
        // DEX key. Keep the same data reachable by owner+name too, one entry per overload.
        Map<String, List<List<String>>> looseAllocations = new HashMap<>();
        URI uri = URI.create("jar:" + tmp.toUri());
        try (ZipFile zip = new ZipFile(apk.toFile());
             // useTempFile: zipfs otherwise keeps every written entry on the heap until close,
             // which for a big app is hundreds of MB of converted classes.
             FileSystem fs = FileSystems.newFileSystem(uri, Map.of("create", "true", "useTempFile", Boolean.TRUE))) {
            List<byte[]> dexes = new ArrayList<>();
            for (int i = 1; ; i++) {
                ZipEntry dex = zip.getEntry(i == 1 ? "classes.dex" : "classes" + i + ".dex");
                if (dex == null) break;
                dexes.add(ResourceNames.readAll(zip.getInputStream(dex)));
            }
            // One reader over all dex files: a call site in classes.dex to an interface declared in
            // classes2.dex would otherwise be translated as invoke-virtual on a class, and the JVM
            // rejects it ("must be InterfaceMethodref constant"). Multi-dex apps (Kotlin, Hilt, ACRA)
            // hit this immediately.
            List<DexFileReader> readers = new ArrayList<>();
            for (byte[] bytes : dexes) readers.add(new DexFileReader(bytes));
            BaseDexFileReader reader = readers.size() == 1 ? readers.get(0) : new MultiDexFileReader(readers);
            {
                Dex2jar d2j = Dex2jar.from(reader)
                        // Map one JVM local per DEX register. dex2jar's own allocator hands out
                        // single slots and does not reserve the second word of a long/double, so a
                        // later temp overwrites the high half of a wide value that is still live
                        // (seen in SnapshotKt.overwritableRecord: `lstore 4` then `astore 5`, then
                        // `lload 4`). DEX itself keeps registers typed consistently, so 1:1 is safe.
                        .reUseReg(true)
                        .topoLogicalSort()
                        // Debug line/local-variable tables are not used by the runtime and can
                        // dominate memory use in large Kotlin multi-dex applications.
                        .skipDebug(true)
                        .optimizeSynchronized()
                        .skipExceptions(false)
                        // Modern JVMs require StackMapTable frames for branching code. The post
                        // pass (rewritePathCalls) recomputes them anyway with the app's class
                        // hierarchy; with DirectTranslator nothing needs dex2jar's first attempt,
                        // which is slow and gives up on large methods (ASM's work limit).
                        .computeFrames(!DIRECT)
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
                                // dex2jar hands over the method with its instructions cleared and
                                // writes it as is: a concrete method without a Code attribute,
                                // which makes the whole class fail to load. Throw on call instead.
                                writeFailureStub(mv, method, e.toString());
                            }
                        });
                translateGuarded(d2j, reader, fs.getPath("/"), failures, dex2jarMethods);
            }
            // The allocation lists only feed the repairs of methods dex2jar wrote, so collect them
            // for those alone (all of them in dex2jar-only mode). For every method they are
            // hundreds of thousands of map entries in a big app.
            Set<String> looseWanted = new HashSet<>();
            for (String key : dex2jarMethods) {
                int paren = key.indexOf('(');
                looseWanted.add(paren < 0 ? key : key.substring(0, paren));
            }
            for (byte[] bytes : dexes) {
                collectNewInstances(bytes, dexAllocations, looseAllocations,
                        DIRECT ? dex2jarMethods::contains : key -> true,
                        DIRECT ? looseWanted::contains : key -> true);
            }
            dexes.clear();
            if (Boolean.getBoolean("apk2win.convDebug")) {
                System.out.println("[apk2win] dex allocations collected for " + dexAllocations.size() + " methods");
            }
            // ServiceLoader providers live in META-INF/services inside the APK; dex2jar only writes
            // classes, so without them kotlinx-coroutines cannot find its Main dispatcher and
            // ACRA/other service-based frameworks stay broken ("Module with the Main dispatcher is
            // missing").
            int services = 0;
            for (var entries = zip.entries(); entries.hasMoreElements(); ) {
                ZipEntry entry = entries.nextElement();
                String name = entry.getName();
                if (entry.isDirectory() || !name.startsWith("META-INF/services/")) continue;
                Path target = fs.getPath("/" + name);
                Files.createDirectories(target.getParent());
                Files.write(target, ResourceNames.readAll(zip.getInputStream(entry)));
                services++;
            }
            if (services > 0) System.out.println("[apk2win] copied " + services + " service registration(s)");
        }
        if (!failures.isEmpty()) {
            System.err.println("[apk2win] dex2jar: " + failures.size() + " method(s) failed to convert:");
            failures.stream().limit(20).forEach(f -> System.err.println("  " + f));
        }
        rewritePathCalls(uri, dexAllocations, looseAllocations, aggressiveAllocations, androidStubs, dex2jarMethods);
        Files.move(tmp, outJar, java.nio.file.StandardCopyOption.REPLACE_EXISTING);
    }

    /**
     * {@code Dex2jar.to(dir)}, except that a method whose conversion runs out of memory is replaced
     * by a stub that throws, instead of the error killing the whole conversion.
     *
     * <p>dex2jar's register assignment (Ir2JRegAssignTransformer) keeps a frame of every local
     * per statement, so a few large methods need far more heap than the rest of an app together:
     * meshtastic's CotXmlParser.parse (202 registers, 2858 instructions, 5 try blocks) goes past
     * 1 GB while everything else converts in about 100 MB. dex2jar only catches
     * {@link Exception} per method, so the OutOfMemoryError used to abort the install. Once it
     * propagates out of the method the IR is garbage and the heap falls back, so carrying on is safe.
     *
     * <p>This repeats Dex2jar.doTranslate(Path) and reuses dex2jar's own per-method converter
     * (Dex2jar$2, which carries the reUseReg/topoLogicalSort/... settings) and class writer
     * factory (Dex2jar$1); only the code conversion of each method is wrapped.
     */
    private static void translateGuarded(Dex2jar d2j, BaseDexFileReader reader, Path dist,
            List<String> failures, Set<String> dex2jarMethods) throws IOException {
        com.googlecode.d2j.dex.DexExceptionHandler handler = d2j.getExceptionHandler();
        // Header pass: keeps each class's name, parents, interfaces and annotations, plus its
        // constructors' signatures (DirectTranslator.Classes); other members are dropped as read.
        com.googlecode.d2j.node.DexFileNode fileNode = new com.googlecode.d2j.node.DexFileNode() {
            @Override
            public com.googlecode.d2j.visitors.DexClassVisitor visit(int access, String className,
                    String superClass, String[] interfaceNames) {
                var clz = new com.googlecode.d2j.node.DexClassNode(access, className, superClass, interfaceNames) {
                    @Override
                    public com.googlecode.d2j.visitors.DexMethodVisitor visitMethod(int acc,
                            com.googlecode.d2j.Method method) {
                        return method.getName().equals("<init>") ? super.visitMethod(acc, method) : null;
                    }

                    @Override
                    public com.googlecode.d2j.visitors.DexFieldVisitor visitField(int acc,
                            com.googlecode.d2j.Field field, Object value) {
                        return null;
                    }

                    // Dex2Asm.collectClzInfo reads only these; Signature and the rest are most of
                    // an app's annotations and come back with the class's own read anyway.
                    @Override
                    public com.googlecode.d2j.visitors.DexAnnotationVisitor visitAnnotation(String name,
                            com.googlecode.d2j.Visibility visibility) {
                        return switch (name) {
                            case "Ldalvik/annotation/EnclosingClass;", "Ldalvik/annotation/EnclosingMethod;",
                                    "Ldalvik/annotation/InnerClass;", "Ldalvik/annotation/MemberClasses;" ->
                                    super.visitAnnotation(name, visibility);
                            default -> null;
                        };
                    }
                };
                clzs.add(clz);
                return clz;
            }
        };
        try {
            java.lang.reflect.Field configField = Dex2jar.class.getDeclaredField("readerConfig");
            configField.setAccessible(true);
            int readerConfig = configField.getInt(d2j);
            // Dex2jar ORs in 32 the same way.
            int config = readerConfig | 32;
            try {
                // Class headers only: what the conversion needs across classes (parents,
                // constructors, interface flags, inner-class info). The code is read one class at
                // a time below; holding every method body of an app at once does not fit in the
                // launcher's heap for big apps (NetEase Cloud Music: 20 dex files, 169 MB).
                reader.accept(fileNode, config | DexFileReader.SKIP_CODE);
            } catch (Exception e) {
                handler.handleFileException(e);
            }
            java.lang.reflect.Method internal = Dex2jar.class.getDeclaredMethod("toInternalClassName", String.class);
            internal.setAccessible(true);
            Map<String, String> parentsByName = new HashMap<>();
            for (com.googlecode.d2j.node.DexClassNode clz : fileNode.clzs) {
                if (clz.superClass == null) continue;
                String name = (String) internal.invoke(null, clz.className);
                String parent = (String) internal.invoke(null, clz.superClass);
                if (parentsByName.putIfAbsent(name, parent) != null) {
                    throw new IllegalStateException("Duplicate key " + name);
                }
            }
            Class<?> factoryClass = Class.forName("com.googlecode.d2j.dex.Dex2jar$1");
            var factoryCtor = factoryClass.getDeclaredConstructor(Dex2jar.class, Map.class,
                    java.io.ByteArrayOutputStream.class, Path.class);
            factoryCtor.setAccessible(true);
            var factory = (com.googlecode.d2j.dex.ClassVisitorFactory)
                    factoryCtor.newInstance(d2j, parentsByName, null, dist);
            Class<?> converterClass = Class.forName("com.googlecode.d2j.dex.Dex2jar$2");
            var converterCtor = converterClass.getDeclaredConstructor(Dex2jar.class,
                    com.googlecode.d2j.dex.DexExceptionHandler.class);
            converterCtor.setAccessible(true);
            var converter = (com.googlecode.d2j.dex.ExDex2Asm) converterCtor.newInstance(d2j, handler);
            DirectTranslator.Classes classes = DIRECT ? new DirectTranslator.Classes(fileNode) : null;
            Map<String, Integer> fallbackReasons = new HashMap<>();
            int[] directCount = new int[1];
            var dex2asm = new com.googlecode.d2j.dex.ExDex2Asm(handler) {
                @Override
                public void convertCode(com.googlecode.d2j.node.DexMethodNode node, MethodVisitor mv,
                        com.googlecode.d2j.dex.Dex2Asm.ClzCtx ctx) {
                    long cells = node.codeNode == null ? 0
                            : (long) node.codeNode.stmts.size() * node.codeNode.totalRegister;
                    if (cells > MAX_CELLS) {
                        // Both converters keep per-instruction register state; past this they run
                        // the heap into the ground (hundreds of full GCs, then OOM) for one method.
                        System.out.println("[apk2win]   too large, stubbed: " + node.method + " ("
                                + node.codeNode.stmts.size() + " insns x " + node.codeNode.totalRegister + " regs)");
                        failures.add(node.method + ": too large");
                        dex2jarMethods.add(methodKey(node.method));
                        writeFailureStub(mv, node.method, "too large to convert");
                        return;
                    }
                    long t0 = System.nanoTime();
                    try {
                        convertBody(node, mv, ctx);
                    } finally {
                        long ms = (System.nanoTime() - t0) / 1_000_000;
                        if (ms > 5000) {
                            System.out.println("[apk2win]   slow: " + node.method + " " + ms + " ms ("
                                    + node.codeNode.stmts.size() + " insns x " + node.codeNode.totalRegister + " regs)");
                        }
                    }
                }

                private void convertBody(com.googlecode.d2j.node.DexMethodNode node, MethodVisitor mv,
                        com.googlecode.d2j.dex.Dex2Asm.ClzCtx ctx) {
                    if (classes != null) {
                        // Translate into a scratch node first: on failure nothing has reached mv
                        // and dex2jar converts the method from scratch.
                        MethodNode body = new MethodNode(Opcodes.ASM9, node.access, node.method.getName(),
                                node.method.getDesc(), null, null);
                        try {
                            DirectTranslator.translate(node, body, classes);
                            // dex2jar's class writer computes frames as the body arrives; if that
                            // gives up (64 KB of code, ASM's work limit) mv is left half-written
                            // and the dex2jar fallback below would write into a broken method.
                            // Try a big body on a scratch writer first.
                            if (body.instructions.size() > 4000) checkWritable(body);
                            body.accept(mv);
                            directCount[0]++;
                            return;
                        } catch (DirectTranslator.Unsupported e) {
                            fallbackReasons.merge(e.getMessage().replaceAll("v\\d+", "vN"), 1, Integer::sum);
                            if (Boolean.getBoolean("apk2win.directDebug")) {
                                System.err.println("[apk2win] dex2jar fallback for " + node.method + ": " + e.getMessage());
                            }
                        } catch (OutOfMemoryError e) {
                            // Its per-instruction register states for one huge method; the
                            // garbage is gone once we are out, and dex2jar gets its own guarded try.
                            fallbackReasons.merge("out of memory", 1, Integer::sum);
                        } catch (RuntimeException e) {
                            fallbackReasons.merge("bug: " + e, 1, Integer::sum);
                            if (Boolean.getBoolean("apk2win.directDebug")) {
                                System.err.println("[apk2win] direct translation crashed on " + node.method);
                                e.printStackTrace();
                            }
                        }
                    }
                    dex2jarMethods.add(methodKey(node.method));
                    try {
                        converter.convertCode(node, mv, ctx);
                    } catch (OutOfMemoryError e) {
                        // ExDex2Asm converts into a MethodNode and only copies it to mv on
                        // success, so mv is still empty here.
                        failures.add(node.method + ": " + e);
                        writeFailureStub(mv, node.method, "too large to convert (" + e + ")");
                    }
                }
            };
            // Dex2Asm.convertDex, streamed: the class info comes from the headers, and each class
            // is read with its code, converted and dropped.
            java.lang.reflect.Method collect = com.googlecode.d2j.dex.Dex2Asm.class
                    .getDeclaredMethod("collectClzInfo", com.googlecode.d2j.node.DexFileNode.class);
            collect.setAccessible(true);
            @SuppressWarnings("rawtypes")
            Map clzInfo = (Map) collect.invoke(null, fileNode);
            int classCount = reader.getClassNames().size();
            long started = System.nanoTime();
            for (int idx = 0; idx < classCount; idx++) {
                if (classCount >= 20_000 && idx > 0 && idx % (classCount / 10) == 0) {
                    System.out.printf("[apk2win]   %d%% (%d/%d classes, %d s)%n", idx * 100 / classCount, idx,
                            classCount, (System.nanoTime() - started) / 1_000_000_000L);
                }
                com.googlecode.d2j.node.DexFileNode one = new com.googlecode.d2j.node.DexFileNode();
                one.dexVersion = fileNode.dexVersion;
                try {
                    reader.accept(one, idx, config);
                } catch (Exception e) {
                    handler.handleFileException(e);
                    continue;
                }
                if (one.clzs == null) continue;
                for (com.googlecode.d2j.node.DexClassNode clz : one.clzs) {
                    dex2asm.convertClass(one, clz, factory, clzInfo);
                }
            }
            if (classes != null) {
                int fallbacks = fallbackReasons.values().stream().mapToInt(Integer::intValue).sum();
                System.out.println("[apk2win] direct translation: " + directCount[0] + " method(s), "
                        + fallbacks + " left to dex2jar");
                fallbackReasons.entrySet().stream()
                        .sorted(Map.Entry.<String, Integer>comparingByValue().reversed())
                        .limit(12)
                        .forEach(e -> System.out.println("  " + e.getValue() + "  " + e.getKey()));
            }
        } catch (ReflectiveOperationException e) {
            throw new IllegalStateException("dex2jar internals changed; update DexConverter.translateGuarded", e);
        }
    }

    /**
     * Throws {@link DirectTranslator.Unsupported} if ASM cannot write {@code body} the way
     * dex2jar's class writer will (maxs only; frames come later): code over 64 KB, mostly.
     */
    private static void checkWritable(MethodNode body) {
        ClassWriter scratch = new ClassWriter(ClassWriter.COMPUTE_MAXS);
        scratch.visit(Opcodes.V1_8, Opcodes.ACC_PUBLIC, "apk2win/Scratch", null, "java/lang/Object", null);
        try {
            body.accept(scratch);
            scratch.visitEnd();
            scratch.toByteArray();
        } catch (RuntimeException e) {
            throw new DirectTranslator.Unsupported("not writable: " + e);
        }
    }

    /**
     * Writes a body that throws, for a method dex2jar could not convert. Dex2Asm.convertMethod
     * calls visitCode/visitEnd around convertCode itself, so only the instructions go here.
     */
    private static void writeFailureStub(MethodVisitor mv, Method method, String why) {
        mv.visitTypeInsn(Opcodes.NEW, "java/lang/RuntimeException");
        mv.visitInsn(Opcodes.DUP);
        mv.visitLdcInsn("apk2win: " + method + " was not converted: " + why);
        mv.visitMethodInsn(Opcodes.INVOKESPECIAL, "java/lang/RuntimeException", "<init>",
                "(Ljava/lang/String;)V", false);
        mv.visitInsn(Opcodes.ATHROW);
        // Arguments (plus a receiver slot, harmless for static methods) as locals.
        mv.visitMaxs(3, Type.getArgumentsAndReturnSizes(method.getDesc()) >> 2);
    }

    /** Applies {@link PathCallRewriter} and {@link NativeRewriter} to every class in the converted jar. */
    private static void rewritePathCalls(URI jar, Map<String, List<String>> dexAllocations,
            Map<String, List<List<String>>> looseAllocations, boolean aggressiveAllocations,
            Path androidStubs, Set<String> dex2jarMethods) throws IOException {
        int rewritten = 0;
        int constructorFixes = 0;
        int accessFixes = 0;
        int interfaceFixes = 0;
        int localFixes = 0;
        List<String> frameFailures = new ArrayList<>();
        try (FileSystem fs = FileSystems.newFileSystem(jar, Map.of());
             var paths = Files.walk(fs.getPath("/"))) {
            List<Path> classes = paths.filter(x -> x.toString().endsWith(".class")).toList();
            Map<String, String> superClasses = new HashMap<>();
            Set<String> interfaces = new HashSet<>();
            Map<String, Set<String>> members = new HashMap<>();
            Map<String, List<String>> interfaceSupers = new HashMap<>();
            TypeHierarchy hierarchy = new TypeHierarchy();
            // Namespace of the HarmonyOS half of a cross-platform AAR. Nothing in the APK defines
            // these types and the Android side never calls into them, but LibChecker's
            // ServiceLoader setup resolves them while ya.e initialises, so a missing one kills the
            // app. Stand-ins are generated after the loop; see collectOhosTypes.
            Map<String, Boolean> ohosTypes = new HashMap<>();
            for (Path p : classes) {
                ClassReader reader = new ClassReader(Files.readAllBytes(p));
                superClasses.put(reader.getClassName(), reader.getSuperName());
                if ((reader.getAccess() & Opcodes.ACC_INTERFACE) != 0) interfaces.add(reader.getClassName());
                hierarchy.add(reader.getClassName(), reader.getSuperName(),
                        reader.getInterfaces(), reader.getAccess());
                // Member index: a DEX `invoke-super` on an interface default method has to be turned
                // back into an invokespecial on whichever class actually declares it.
                Set<String> declared = new HashSet<>();
                reader.accept(new ClassVisitor(Opcodes.ASM9) {
                    @Override
                    public MethodVisitor visitMethod(int access, String name, String desc, String sig, String[] ex) {
                        declared.add(name + desc);
                        return null;
                    }
                }, ClassReader.SKIP_CODE | ClassReader.SKIP_DEBUG | ClassReader.SKIP_FRAMES);
                if (!declared.isEmpty()) members.put(reader.getClassName(), declared);
                if (reader.getInterfaces().length > 0) {
                    interfaceSupers.put(reader.getClassName(), List.of(reader.getInterfaces()));
                }
            }
            // Exception handlers merge the catch types, which are often android.* classes
            // (e.g. SQLiteException); without their supertypes those merges become Object too.
            hierarchy.addJar(androidStubs);
            Map<String, Set<String>> syntheticConstructors = new HashMap<>();
            for (Path p : classes) {
                byte[] in = Files.readAllBytes(p);
                byte[] out = NativeRewriter.rewrite(
                        PathCallRewriter.rewrite(
                                LooperLoopRewriter.rewrite(UnsafeGetRewriter.rewrite(in))));
                ClassNode node = new ClassNode();
                new ClassReader(out).accept(node, 0);
                collectOhosTypes(node, ohosTypes);
                int access = legalClassAccess(node.access);
                boolean accessFixed = access != node.access;
                if (accessFixed) {
                    // DEX keeps ACC_STATIC (and inner-class modifiers) on the class itself, which the
                    // JVM rejects with "Illegal class modifiers". Kotlin reflection hit this first.
                    node.access = access;
                    accessFixes++;
                }
                // The InnerClasses attribute repeats those DEX-only modifiers for the class's own
                // entry, and HotSpot validates them too (the error then names the *outer* class:
                // "Illegal class modifiers in class .../KClassImpl: 0x419" came from its
                // KClassImpl$WhenMappings entry, not from KClassImpl itself).
                for (InnerClassNode inner : node.innerClasses) {
                    int fixedAccess = legalInnerAccess(inner);
                    if (fixedAccess != inner.access) {
                        inner.access = fixedAccess;
                        accessFixed = true;
                        accessFixes++;
                    }
                }
                // The allocation and wide-slot repairs undo dex2jar's mistakes by pattern; run on
                // DirectTranslator output they could only misfire, so hide those methods meanwhile.
                List<MethodNode> allMethods = node.methods;
                node.methods = new ArrayList<>();
                for (MethodNode m : allMethods) {
                    if (!DIRECT || dex2jarMethods.contains(node.name + "->" + m.name + m.desc)) node.methods.add(m);
                }
                boolean fixed = fixDirectSuperclassInstantiations(node, superClasses, dexAllocations,
                        looseAllocations, aggressiveAllocations, syntheticConstructors);
                if (retargetSuperclassInits(node, superClasses, syntheticConstructors)) fixed = true;
                int slotFixes = repairWideLocalClobber(node);
                if (slotFixes > 0) localFixes += slotFixes;
                node.methods = allMethods;
                collectMissingConstructors(node, superClasses, interfaces, syntheticConstructors);
                guardInvokespecial(node, superClasses);
                // Framework and JDK interfaces count too: an `invoke-super` on a default method of
                // Application.ActivityLifecycleCallbacks needs an InterfaceMethodref (NetEase).
                int itfFixes = fixInterfaceCallSites(node,
                        owner -> interfaces.contains(owner) || hierarchy.isInterface(owner),
                        superClasses, members, interfaceSupers);
                if (itfFixes > 0) {
                    fixed = true;
                    interfaceFixes += itfFixes;
                }
                raiseVersionForInterfaceCalls(node);
                // Always rewrite: dex2jar's StackMapTable is wrong wherever a register is live across
                // a branch (it has no class hierarchy), and that happens in classes we otherwise
                // leave untouched. Writing unconditionally also re-derives max stack/locals.
                Files.write(p, writeClass(node, hierarchy, frameFailures));
                if (out != in) rewritten++;
            }
            // LibChecker ships a cross-platform AAR whose HarmonyOS adapters extend/interact with
            // ohos types that an Android build never ships: `class gb/a extends ohos.app.
            // AbilityContext` and `yc/a` calling `invokeinterface ohos.bundle.IBundleManager`.
            // ya.e's static initialiser resolves those names through ServiceLoader, so the missing
            // class takes the whole app down before a frame appears. The types are referenced only
            // as supertypes and inside call sites -- nothing ever executes their bodies -- so an
            // empty stand-in of the right shape keeps verification and loading happy.
            for (Map.Entry<String, Boolean> entry : ohosTypes.entrySet()) {
                String type = entry.getKey();
                Path stubPath = fs.getPath("/" + type + ".class");
                if (Files.isRegularFile(stubPath)) continue;
                boolean iface = entry.getValue();
                ClassWriter stub = new ClassWriter(0);
                stub.visit(Opcodes.V1_8,
                        Opcodes.ACC_PUBLIC | (iface ? Opcodes.ACC_INTERFACE | Opcodes.ACC_ABSTRACT
                                : Opcodes.ACC_SUPER),
                        type, null, "java/lang/Object", null);
                if (!iface) {
                    MethodVisitor ctor = stub.visitMethod(Opcodes.ACC_PUBLIC, "<init>", "()V", null, null);
                    ctor.visitCode();
                    ctor.visitVarInsn(Opcodes.ALOAD, 0);
                    ctor.visitMethodInsn(Opcodes.INVOKESPECIAL, "java/lang/Object", "<init>", "()V", false);
                    ctor.visitInsn(Opcodes.RETURN);
                    ctor.visitMaxs(1, 1);
                    ctor.visitEnd();
                }
                stub.visitEnd();
                Files.createDirectories(stubPath.getParent());
                Files.write(stubPath, stub.toByteArray());
                System.err.println("[apk2win] stubbed " + type + (iface ? " (interface)" : ""));
            }
            // d8 merges a whole chain of empty constructors into the first one it finds, so a
            // forwarding constructor often needs the same constructor on its own superclass:
            // androidx.work.i0 -> a.a -> Object, or ca.f -> ca.i -> kotlinx.coroutines.x. Walk the
            // chain and fill every missing link, stopping at the framework.
            Deque<String[]> pending = new ArrayDeque<>();
            for (Map.Entry<String, Set<String>> entry : syntheticConstructors.entrySet()) {
                for (String desc : entry.getValue()) pending.add(new String[] {entry.getKey(), desc});
            }
            Set<String> synthesised = new HashSet<>();
            while (!pending.isEmpty()) {
                String[] item = pending.poll();
                String target = item[0];
                String desc = item[1];
                if (!synthesised.add(target + "->" + desc)) continue;
                Path p = fs.getPath("/" + target + ".class");
                if (!Files.isRegularFile(p)) continue;
                ClassNode node = new ClassNode();
                new ClassReader(Files.readAllBytes(p)).accept(node, 0);
                // Only an interface cannot carry a constructor; an abstract class can, and d8
                // relies on that when it drops an empty one from the super of a merged chain
                // (Breezy Weather's a.a is abstract with no <init> at all).
                if (node.superName == null || (node.access & Opcodes.ACC_INTERFACE) != 0) continue;
                boolean hasConstructor = node.methods.stream().anyMatch(m -> m.name.equals("<init>") && m.desc.equals(desc));
                if (hasConstructor) continue;
                // A bypass constructor (trailing Void marker) runs only the superclass body.
                String bypassSuffix = DirectTranslator.BYPASS_MARKER + ")V";
                boolean bypass = desc.endsWith(bypassSuffix);
                String superDesc = bypass
                        ? desc.substring(0, desc.length() - bypassSuffix.length()) + ")V" : desc;
                // The forwarding body can only call a supertype constructor that exists. Framework
                // supertypes are trusted (the DEX was produced against a real framework, and
                // java/lang/Enum.<init>(String,I)V is what every kotlin enum needs); app supertypes
                // are known through members and can be filled in transitively.
                Set<String> superMembers = members.getOrDefault(node.superName, Set.of());
                boolean frameworkSuper = node.superName.startsWith("java/")
                        || node.superName.startsWith("javax/")
                        || node.superName.startsWith("android/")
                        // already stubbed above with an empty <init>()V, so it is as good as one
                        || node.superName.startsWith("ohos/");
                boolean superReady = frameworkSuper || superMembers.contains("<init>" + superDesc)
                        || jdkConstructorExists(node.superName, superDesc);
                if (!superReady) {
                    if (superClasses.containsKey(node.superName)) {
                        pending.add(new String[] {node.superName, superDesc});
                    } else {
                        System.err.println("[apk2win] no " + node.superName + ".<init>" + desc
                                + " to forward to, skipping constructor for " + target);
                        continue;
                    }
                }
                Type[] args = Type.getArgumentTypes(superDesc);
                MethodNode ctor = new MethodNode(Opcodes.ACC_PUBLIC | (bypass ? Opcodes.ACC_SYNTHETIC : 0),
                        "<init>", desc, null, null);
                InsnList code = ctor.instructions;
                code.add(new VarInsnNode(Opcodes.ALOAD, 0));
                int local = 1;
                int stack = 1;
                for (Type arg : args) {
                    code.add(new VarInsnNode(arg.getOpcode(Opcodes.ILOAD), local));
                    local += arg.getSize();
                    stack += arg.getSize();
                }
                code.add(new MethodInsnNode(Opcodes.INVOKESPECIAL, node.superName, "<init>", superDesc, false));
                code.add(new InsnNode(Opcodes.RETURN));
                ctor.maxStack = stack;
                ctor.maxLocals = local + (bypass ? 1 : 0);
                node.methods.add(ctor);
                constructorFixes++;
                Files.write(p, writeClass(node, hierarchy, frameFailures));
            }
        }
        if (rewritten > 0) System.out.println("[apk2win] path/native calls rewritten in " + rewritten + " class(es)");
        if (accessFixes > 0) System.out.println("[apk2win] class access flags normalized in " + accessFixes + " class(es)");
        if (interfaceFixes > 0) System.out.println("[apk2win] interface call sites fixed in " + interfaceFixes + " instruction(s)");
        if (localFixes > 0) System.out.println("[apk2win] wide local slots unclobbered in " + localFixes + " place(s)");
        if (constructorFixes > 0) System.out.println("[apk2win] synthesized " + constructorFixes + " DEX-compatible constructor(s)");
        if (!frameFailures.isEmpty()) {
            System.err.println("[apk2win] stack map recomputation failed in " + frameFailures.size() + " class(es):");
            frameFailures.stream().limit(10).forEach(f -> System.err.println("  " + f));
        }
    }

    /**
     * Rewrites call sites whose owner is an interface declared in this app. DEX has a single
     * invoke-virtual opcode, and dex2jar keeps it when the receiver's static type is an interface
     * it did not resolve, so the JVM then complains "must be InterfaceMethodref constant"
     * (seen with org.acra.plugins.Plugin.enabled).
     */
    /**
     * An invokespecial or invokestatic naming an interface method is legal only from class file
     * version 52 on ("Illegal type at constant pool entry"), and dex2jar-era output is version 50.
     * Frames are always recomputed (writeClass), which version 52 requires.
     */
    private static void raiseVersionForInterfaceCalls(ClassNode node) {
        if ((node.version & 0xFFFF) >= Opcodes.V1_8) return;
        for (MethodNode method : node.methods) {
            for (AbstractInsnNode insn : method.instructions) {
                if (insn instanceof MethodInsnNode call && call.itf && call.getOpcode() != Opcodes.INVOKEINTERFACE) {
                    node.version = Opcodes.V1_8;
                    return;
                }
            }
        }
    }

    private static int fixInterfaceCallSites(ClassNode node, java.util.function.Predicate<String> isInterface,
            Map<String, String> superClasses, Map<String, Set<String>> members,
            Map<String, List<String>> interfaceSupers) {
        int fixes = 0;
        List<Object[]> replacements = new ArrayList<>();
        for (MethodNode method : node.methods) {            for (AbstractInsnNode insn : method.instructions) {
                if (!(insn instanceof MethodInsnNode call) || !isInterface.test(call.owner)) continue;
                switch (call.getOpcode()) {
                    case Opcodes.INVOKEVIRTUAL -> {
                        call.setOpcode(Opcodes.INVOKEINTERFACE);
                        call.itf = true;
                        fixes++;
                    }
                    case Opcodes.INVOKESTATIC -> {
                        if (!call.itf) {
                            call.itf = true;
                            fixes++;
                        }
                    }
                    case Opcodes.INVOKESPECIAL -> {
                        // DEX `invoke-super` may name any superinterface; the JVM accepts invokespecial
                        // only on a *direct* one ("Bad invokespecial ... indirect superinterface").
                        // Downgrading to invokeinterface is wrong for a bridge method: it dispatches
                        // back into itself and overflows the stack (ShortHashCollector.enabled).
                        // The default method's real body is found by walking the superclass chain and
                        // picking the class that actually declares name+descriptor.
                        call.itf = false;
                        boolean direct = node.interfaces != null && node.interfaces.contains(call.owner);
                        if (direct || call.name.startsWith("<")) {
                            call.itf = true;
                            fixes++;
                            break;
                        }
                        String impl = findDeclaringSuperclass(node.name, call.name, call.desc,
                                superClasses, members);
                        if (impl != null && !impl.equals(call.owner)) {
                            call.owner = impl;
                            fixes++;
                            break;
                        }
                        String itfImpl = findDeclaringInterface(node.name, call.name, call.desc,
                                members, interfaceSupers);
                        if (itfImpl != null) {
                            call.owner = itfImpl;
                            call.itf = true;
                            if (node.interfaces == null) node.interfaces = new ArrayList<>();
                            if (!node.interfaces.contains(itfImpl)) node.interfaces.add(itfImpl);
                            fixes++;
                            break;
                        }
                        // Kotlin's `all-compatibility` layout: the real body is the static helper
                        // <owner>$DefaultImpls.name(owner, args...), and R8 left an invoke-super that
                        // points back at the interface itself (RepositoryDaoInt.clear).
                        String impls = call.owner + "$DefaultImpls";
                        String staticDesc = "(L" + call.owner + ";" + call.desc.substring(1);
                        Set<String> declared = members.get(impls);
                        if (declared != null && declared.contains(call.name + staticDesc)) {
                            replacements.add(new Object[]{method.instructions, call,
                                new MethodInsnNode(Opcodes.INVOKESTATIC, impls, call.name, staticDesc, false)});
                            fixes++;
                            break;
                        }
                        if (call.owner.equals(node.name)) {
                            // Nothing to delegate to: leave the call alone rather than turn the
                            // interface into its own superinterface (ClassCircularityError).
                            call.itf = true;
                            fixes++;
                            break;
                        }
                        // The body lives in an interface default method with no class/helper copy.
                        // invokeinterface would dispatch back into the override that called us
                        // (ShortHashCollector <-> BaseReportFieldCollector), so instead make the
                        // interface a *direct* superinterface, which is all the verifier asks for.
                        if (node.interfaces == null) node.interfaces = new ArrayList<>();
                        node.interfaces.add(call.owner);
                        call.itf = true;
                        fixes++;
                    }
                    default -> { }
                }
            }
        }
        for (Object[] r : replacements) {
            ((InsnList) r[0]).set((AbstractInsnNode) r[1], (AbstractInsnNode) r[2]);
        }
        return fixes;
    }

    /** First interface reachable from {@code owner}'s superinterfaces that declares name+desc. */
    private static String findDeclaringInterface(String owner, String name, String desc,
            Map<String, Set<String>> members, Map<String, List<String>> interfaceSupers) {
        String key = name + desc;
        java.util.ArrayDeque<String> queue = new java.util.ArrayDeque<>(
                interfaceSupers.getOrDefault(owner, List.of()));
        Set<String> seen = new HashSet<>();
        while (!queue.isEmpty()) {
            String itf = queue.poll();
            if (!seen.add(itf)) continue;
            Set<String> declared = members.get(itf);
            if (declared != null && declared.contains(key)) return itf;
            queue.addAll(interfaceSupers.getOrDefault(itf, List.of()));
        }
        return null;
    }

    /** First class on the superclass chain that declares {@code name+desc} (DEX invoke-super target). */
    private static String findDeclaringSuperclass(String owner, String name, String desc,
            Map<String, String> superClasses, Map<String, Set<String>> members) {
        String key = name + desc;
        for (String c = superClasses.get(owner); c != null; c = superClasses.get(c)) {
            Set<String> declared = members.get(c);
            if (declared != null && declared.contains(key)) return c;
        }
        return null;
    }

    private static boolean isWideStore(int op) {
        return op == Opcodes.LSTORE || op == Opcodes.DSTORE;
    }

    private static boolean isStore(int op) {
        return op == Opcodes.ISTORE || op == Opcodes.ASTORE || op == Opcodes.FSTORE || isWideStore(op);
    }

    private static boolean isLoad(int op) {
        return op == Opcodes.ILOAD || op == Opcodes.ALOAD || op == Opcodes.FLOAD
                || op == Opcodes.LLOAD || op == Opcodes.DLOAD;
    }

    private static boolean isWideLoad(int op) {
        return op == Opcodes.LLOAD || op == Opcodes.DLOAD;
    }

    /**
     * dex2jar hands out JVM locals without reserving the second word of a long/double, so a later
     * single-slot temp can land on the high half of a wide value that is still live. DEX code is
     * fine (registers are typed consistently), the translation is not: `motion.snapshots.StateRecord`
     * -- `SnapshotKt.overwritableRecord` got `lstore 4` (the snapshot id), then `astore 5` for the
     * monitorenter copy, then `lload 4` reading a value whose high word had been replaced by a lock
     * reference. Move those clobbering stores to fresh slots and follow their reads.
     */
    private static int repairWideLocalClobber(ClassNode node) {
        int fixes = 0;
        for (MethodNode method : node.methods) {
            List<AbstractInsnNode> insns = new ArrayList<>();
            for (AbstractInsnNode i = method.instructions.getFirst(); i != null; i = i.getNext()) insns.add(i);
            Map<LabelNode, Integer> labelIndex = new HashMap<>();
            for (int i = 0; i < insns.size(); i++) {
                if (insns.get(i) instanceof LabelNode label) labelIndex.put(label, i);
            }
            Map<Integer, Integer> wideOwner = new HashMap<>(); // high slot -> low slot of a live wide
            Map<Integer, Integer> monitorStore = monitorStores(insns);
            // A long/double *parameter* already occupies two slots at entry, and dex2jar parks a
            // one-slot temporary on its high half (`put(ReportField, long)` -> `astore_3` over the
            // parameter, then `lload_2` reads the lock reference: ASM-verified "Expected J, but found .").
            int paramSlot = (method.access & Opcodes.ACC_STATIC) != 0 ? 0 : 1;
            String seedOnly = System.getProperty("apk2win.seedOnly", "");
            boolean seed = seedOnly.isEmpty() || node.name.contains(seedOnly);
            for (Type arg : Type.getArgumentTypes(method.desc)) {
                if (seed && arg.getSize() == 2) wideOwner.put(paramSlot + 1, paramSlot);
                paramSlot += arg.getSize();
            }
            int nextSlot = method.maxLocals;
            for (int i = 0; i < insns.size(); i++) {
                AbstractInsnNode insn = insns.get(i);
                if (insn instanceof IincInsnNode iinc) {
                    if (!wideOwner.containsKey(iinc.var)) continue;
                    // iinc on the high word of a live wide: illegal anyway, leave it alone.
                    continue;
                }
                if (!(insn instanceof VarInsnNode var)) continue;
                int op = var.getOpcode();
                if (!isStore(op)) continue;
                int slot = var.var;
                if (isWideStore(op)) {
                    // The mirror image of the case handled below: a long/double written over slots
                    // that still hold a live *monitor* reference. DEX reuses the monitor's register
                    // for a wide temporary (`astore 10`, `monitorenter`, `lstore 9`, ..., `aload 10`),
                    // which is fine on Dalvik (the pair is only ever read as halves) but fails the
                    // JVM verifier: "Type long_2nd is not assignable to reference type".
                    // Only monitor slots are relocated here: a general "is the slot still live" test
                    // misfires on ordinary register reuse (it rewrote 10k sites on F-Droid alone).
                    // Only when the monitor reference was established *before* this wide store: if the
                    // monitor store comes later, the rule below moves that store instead, which is
                    // cheaper and keeps the wide where the rest of the code expects it.
                    int monitorAt = monitorStore.getOrDefault(slot, monitorStore.getOrDefault(slot + 1, -1));
                    if (monitorAt >= 0 && monitorAt < i
                            && (monitorRefLiveAfter(insns, labelIndex, i, slot)
                                    || monitorRefLiveAfter(insns, labelIndex, i, slot + 1))) {
                        int end = wideLiveEnd(insns, i, slot);
                        if (end > i) {
                            int fresh = nextSlot;
                            nextSlot += 2;
                            var.var = fresh;
                            for (int j = i + 1; j <= end; j++) {
                                if (insns.get(j) instanceof VarInsnNode read
                                        && read.var == slot && isLoad(read.getOpcode())) {
                                    read.var = fresh;
                                }
                            }
                            wideOwner.put(fresh + 1, fresh);
                            fixes++;
                            if (Boolean.getBoolean("apk2win.debugWide")) {
                                System.out.println("[apk2win] wide slot " + node.name + "." + method.name
                                        + method.desc + " " + slot + " -> " + fresh + " (moved off a live monitor)");
                            }
                            continue;
                        }
                    }
                    wideOwner.remove(slot);
                    wideOwner.remove(slot + 1);
                    if (slot + 1 <= method.maxLocals) wideOwner.put(slot + 1, slot);
                    continue;
                }
                if (wideOwner.containsKey(slot)) {
                    int end = liveRangeEnd(insns, labelIndex, i, slot);
                    if (end < 0) continue;
                    int fresh = nextSlot++;
                    var.var = fresh;
                    for (int j = i + 1; j <= end; j++) {
                        if (insns.get(j) instanceof VarInsnNode read
                                && read.var == slot && isLoad(read.getOpcode())) {
                            read.var = fresh;
                        }
                    }
                    fixes++;
                    if (Boolean.getBoolean("apk2win.debugWide")) {
                        System.out.println("[apk2win] wide slot " + node.name + "." + method.name
                                + method.desc + " " + slot + " -> " + fresh + " (reads to " + end + ")");
                    }
                    continue;
                }
                if (wideOwner.get(slot + 1) != null && wideOwner.get(slot + 1) == slot) {
                    // The low word of a wide is overwritten: the wide (and its high word) is dead.
                    wideOwner.remove(slot + 1);
                }
            }
            if (nextSlot > method.maxLocals) method.maxLocals = nextSlot;
            // A wide temporary whose only store sits on the other side of a `goto` is read as
            // uninitialised by the verifier. bugly's ak.a(Runnable;J) is the shape: d2j parks
            // `move-wide v8, v2` in slot 5 while v8 is the long *parameter*, so the branch that
            // skips the move reads a slot no frame knows about ("get long/double overflows
            // locals"). Initialise it at entry so every path has a value; the skipping path
            // really wants the parameter, which is not recoverable here, but a log line
            // printing 0 is better than the activity dying.
            int paramEnd = (method.access & Opcodes.ACC_STATIC) != 0 ? 0 : 1;
            for (Type arg : Type.getArgumentTypes(method.desc)) paramEnd += arg.getSize();
            Set<Integer> seeded = new LinkedHashSet<>();
            for (int i = 0; i < insns.size(); i++) {
                if (!(insns.get(i) instanceof VarInsnNode load) || !isWideLoad(load.getOpcode())) continue;
                int slot = load.var;
                if (slot < paramEnd || seeded.contains(slot)) continue;
                int storeAt = -1;
                for (int j = i - 1; j >= 0; j--) {
                    AbstractInsnNode back = insns.get(j);
                    if (back instanceof VarInsnNode store && isWideStore(store.getOpcode()) && store.var == slot) {
                        storeAt = j;
                        break;
                    }
                    if (back instanceof VarInsnNode other && isWideStore(other.getOpcode())
                            && other.var == slot + 1) {
                        break;
                    }
                }
                if (storeAt < 0) continue;
                boolean skipped = false;
                for (int j = 0; j < storeAt; j++) {
                    if (!(insns.get(j) instanceof JumpInsnNode jump) || jump.getOpcode() != Opcodes.GOTO) continue;
                    int target = labelIndex.getOrDefault(jump.label, Integer.MAX_VALUE);
                    if (target > storeAt && target <= i) {
                        skipped = true;
                        break;
                    }
                }
                if (!skipped) continue;
                // Only seed slots the whole method treats as long/double. Seeding a slot that is
                // also written with a reference (`astore` on the same index) makes the verifier
                // see a long where the reference is expected, which is worse than the hole it was
                // meant to fill (breezy's androidx.compose.animation.core.u.<init>(View)).
                boolean heterogeneous = false;
                for (AbstractInsnNode other : insns) {
                    if (!(other instanceof VarInsnNode var) || var.var < slot || var.var > slot + 1) continue;
                    if (!isWideStore(var.getOpcode()) && !isWideLoad(var.getOpcode())) {
                        heterogeneous = true;
                        break;
                    }
                }
                if (heterogeneous) continue;
                seeded.add(slot);
                InsnList entrySeed = new InsnList();
                entrySeed.add(new InsnNode(load.getOpcode() == Opcodes.DLOAD ? Opcodes.DCONST_0 : Opcodes.LCONST_0));
                entrySeed.add(new VarInsnNode(
                        load.getOpcode() == Opcodes.DLOAD ? Opcodes.DSTORE : Opcodes.LSTORE, slot));
                method.instructions.insert(entrySeed);
                fixes++;
                if (Boolean.getBoolean("apk2win.debugWide")) {
                    System.out.println("[apk2win] wide slot " + node.name + "." + method.name + method.desc
                            + " " + slot + " seeded at entry (a goto skips its only store)");
                }
            }
        }
        return fixes;
    }

    /** Slot -> index of the store that produced the monitor reference (`...; store N; monitorenter`). */
    private static Map<Integer, Integer> monitorStores(List<AbstractInsnNode> insns) {
        Map<Integer, Integer> stores = new HashMap<>();
        for (int i = 0; i < insns.size(); i++) {
            if (!(insns.get(i) instanceof InsnNode insn) || insn.getOpcode() != Opcodes.MONITORENTER) continue;
            for (int j = i - 1; j >= 0 && j >= i - 4; j--) {
                if (insns.get(j) instanceof VarInsnNode var && isStore(var.getOpcode())) {
                    stores.put(var.var, j);
                    break;
                }
            }
        }
        return stores;
    }

    /** True when the monitor reference in {@code slot} is read again after the store at {@code from}. */
    private static boolean monitorRefLiveAfter(List<AbstractInsnNode> insns, Map<LabelNode, Integer> labelIndex,
            int from, int slot) {
        for (int j = from + 1; j < insns.size(); j++) {
            AbstractInsnNode insn = insns.get(j);
            if (insn instanceof VarInsnNode var && var.var == slot) {
                return isLoad(var.getOpcode());
            }
            if (insn instanceof JumpInsnNode jump
                    && labelIndex.getOrDefault(jump.label, Integer.MAX_VALUE) <= from) {
                return false; // a loop back into the range could read the old slot
            }
        }
        return false;
    }

    /** Last instruction that still reads the wide value stored at {@code from}; nothing past a re-store. */
    private static int wideLiveEnd(List<AbstractInsnNode> insns, int from, int slot) {
        int end = from;
        for (int j = from + 1; j < insns.size(); j++) {
            AbstractInsnNode insn = insns.get(j);
            if (insn instanceof VarInsnNode var) {
                if ((var.var == slot || var.var == slot + 1) && isStore(var.getOpcode())) return end;
                if (var.var == slot && isLoad(var.getOpcode())) end = j;
            }
        }
        return end;
    }

    /**
     * Finds the last instruction that reads {@code slot} after the store at {@code from}, or -1 when
     * the range cannot be renamed safely (a preceding backward jump, a switch, or a slot write).
     */
    private static int liveRangeEnd(List<AbstractInsnNode> insns, Map<LabelNode, Integer> labelIndex,
            int from, int slot) {
        int end = from;
        for (int j = from + 1; j < insns.size(); j++) {
            AbstractInsnNode insn = insns.get(j);
            if (insn instanceof VarInsnNode var) {
                if (var.var == slot && isStore(var.getOpcode())) return end;
                if (var.var == slot && isLoad(var.getOpcode())) end = j;
                continue;
            }
            if (insn instanceof IincInsnNode iinc && iinc.var == slot) return end;
            if (insn instanceof JumpInsnNode jump
                    && labelIndex.getOrDefault(jump.label, Integer.MAX_VALUE) <= from) {
                return -1; // a loop back into the range could read the old slot
            }
            if (insn instanceof TableSwitchInsnNode table) {
                return -1;
            }
            if (insn instanceof LookupSwitchInsnNode lookup) {
                return -1;
            }
        }
        return end;
    }

    /** Modifiers the JVM accepts on a class; DEX also uses ACC_STATIC there for nested classes. */    private static final int JVM_CLASS_ACCESS = Opcodes.ACC_PUBLIC | Opcodes.ACC_FINAL | Opcodes.ACC_SUPER
            | Opcodes.ACC_INTERFACE | Opcodes.ACC_ABSTRACT | Opcodes.ACC_SYNTHETIC
            | Opcodes.ACC_ANNOTATION | Opcodes.ACC_ENUM | Opcodes.ACC_RECORD;

    private static int legalInnerAccess(InnerClassNode inner) {
        int access = inner.access & (Opcodes.ACC_PUBLIC | Opcodes.ACC_PRIVATE | Opcodes.ACC_PROTECTED
                | Opcodes.ACC_STATIC | Opcodes.ACC_FINAL | Opcodes.ACC_INTERFACE | Opcodes.ACC_ABSTRACT
                | Opcodes.ACC_SYNTHETIC | Opcodes.ACC_ANNOTATION | Opcodes.ACC_ENUM);
        // Local and anonymous classes are not members, so they cannot be static or access-flagged.
        if (inner.outerName == null) {
            access &= ~(Opcodes.ACC_STATIC | Opcodes.ACC_PRIVATE | Opcodes.ACC_PROTECTED);
        }
        if ((access & Opcodes.ACC_INTERFACE) != 0) {
            access = (access & ~Opcodes.ACC_FINAL) | Opcodes.ACC_ABSTRACT;
        } else if ((access & Opcodes.ACC_FINAL) != 0 && (access & Opcodes.ACC_ABSTRACT) != 0) {
            // Kotlin's `WhenMappings` holder is emitted as final+abstract by DEX; the JVM refuses it.
            access &= ~Opcodes.ACC_FINAL;
        }
        return access;
    }

    private static int legalClassAccess(int access) {
        access &= JVM_CLASS_ACCESS;
        if ((access & Opcodes.ACC_INTERFACE) != 0) {
            access &= ~Opcodes.ACC_FINAL;
            access |= Opcodes.ACC_ABSTRACT;
        } else if ((access & Opcodes.ACC_FINAL) != 0 && (access & Opcodes.ACC_ABSTRACT) != 0) {
            // "final abstract" is not a legal JVM combination; nothing can extend it either way.
            access &= ~Opcodes.ACC_FINAL;
        }
        return access;
    }

    /**
     * R8 "staticises" an override by emitting {@code onCreate$001(Application)} as a method whose
     * first parameter stands in for {@code this}; calling {@code invokespecial MainApp.onCreate}
     * on a value typed {@code Application} then fails verification (DevCheck). A CHECKCAST to the
     * call target costs nothing at runtime and gives the verifier the type it wants.
     *
     * <p>The cast has to sit on the <em>receiver</em>, which is below the arguments on the stack.
     * Inserting it right before the call casts the last argument instead: appcompat's
     * {@code g1.n(g1, int[], int)} ended up casting an {@code int} and Activity Manager stopped
     * verifying. Walk back over the argument pushes and insert after the receiver's own push.
     */
    private static void guardInvokespecial(ClassNode owner, Map<String, String> superClasses) {
        for (MethodNode method : owner.methods) {
            if ((method.access & Opcodes.ACC_STATIC) == 0) continue;
            List<AbstractInsnNode[]> casts = new ArrayList<>();
            for (AbstractInsnNode insn = method.instructions.getFirst(); insn != null; insn = insn.getNext()) {
                if (!(insn instanceof MethodInsnNode call)) continue;
                if (call.getOpcode() != Opcodes.INVOKESPECIAL || call.name.equals("<init>")) continue;
                if (call.owner.equals(owner.name)) continue;
                AbstractInsnNode receiver = receiverPush(call);
                if (receiver == null) continue;
                // The verifier wants the receiver assignable to the *current* class for a
                // superclass (or super-interface) invokespecial, not to the declaring class:
                // MainApp.onCreate$001(Application), Compose's AndroidComposeView -> View and
                // Room's RepositoryDaoInt_Impl -> RepositoryDaoInt all need the current class.
                if (alreadyAssignable(method, receiver, owner.name, superClasses)) continue;
                casts.add(new AbstractInsnNode[] {receiver, new TypeInsnNode(Opcodes.CHECKCAST, owner.name)});
            }
            for (AbstractInsnNode[] pair : casts) {
                method.instructions.insert(pair[0], pair[1]);
            }
        }
    }

    /**
     * True when the receiver is parameter 0 and its declared type already satisfies the verifier,
     * so no cast is needed. Most staticised super calls are of that shape ({@code ChannelFlowOperator}
     * calling {@code ChannelFlow.collect}); casting there is pure noise.
     */
    private static boolean alreadyAssignable(MethodNode method, AbstractInsnNode receiver,
            String required, Map<String, String> superClasses) {
        if (!(receiver instanceof VarInsnNode load) || load.getOpcode() != Opcodes.ALOAD || load.var != 0) {
            return false;
        }
        Type[] args = Type.getArgumentTypes(method.desc);
        if (args.length == 0 || args[0].getSort() != Type.OBJECT) return false;
        String declared = args[0].getInternalName();
        return declared.equals(required) || isAncestor(required, declared, superClasses);
    }

    /**
     * The instruction that pushed {@code call}'s receiver, found by walking back over exactly as
     * many stack slots as the call's arguments occupy. Returns null when the walk meets something
     * it cannot account for (a branch, or an opcode with no known stack effect), in which case the
     * call is left alone rather than guessed at.
     */
    private static AbstractInsnNode receiverPush(MethodInsnNode call) {
        int need = (Type.getArgumentsAndReturnSizes(call.desc) >> 2) - 1; // minus the receiver
        AbstractInsnNode insn = call.getPrevious();
        while (insn != null) {
            if (insn instanceof LabelNode || insn instanceof JumpInsnNode
                    || insn instanceof TableSwitchInsnNode || insn instanceof LookupSwitchInsnNode) {
                return null;
            }
            Integer delta = stackDelta(insn);
            if (delta == null) {
                if (insn instanceof FrameNode || insn instanceof LineNumberNode) {
                    insn = insn.getPrevious();
                    continue;
                }
                return null;
            }
            // Once the arguments are accounted for, the next push back is the receiver itself.
            if (need == 0) return insn;
            need -= delta;
            if (need < 0) return null;
            insn = insn.getPrevious();
        }
        return null;
    }

    /** Net stack effect of one instruction, or null when it is not a plain straight-line op. */
    private static Integer stackDelta(AbstractInsnNode insn) {
        if (insn instanceof VarInsnNode var) {
            boolean wide = var.var >= 0 && (var.getOpcode() == Opcodes.LLOAD || var.getOpcode() == Opcodes.DLOAD
                    || var.getOpcode() == Opcodes.LSTORE || var.getOpcode() == Opcodes.DSTORE);
            int size = wide ? 2 : 1;
            switch (var.getOpcode()) {
                case Opcodes.ILOAD, Opcodes.FLOAD, Opcodes.ALOAD, Opcodes.LLOAD, Opcodes.DLOAD -> {
                    return size;
                }
                case Opcodes.ISTORE, Opcodes.FSTORE, Opcodes.ASTORE, Opcodes.LSTORE, Opcodes.DSTORE -> {
                    return -size;
                }
                default -> {
                    return null; // RET
                }
            }
        }
        if (insn instanceof FieldInsnNode field) {
            int size = fieldSize(field.desc);
            return switch (field.getOpcode()) {
                case Opcodes.GETSTATIC -> size;
                case Opcodes.PUTSTATIC -> -size;
                case Opcodes.GETFIELD -> size - 1;
                case Opcodes.PUTFIELD -> -size - 1;
                default -> null;
            };
        }
        if (insn instanceof MethodInsnNode method) {
            int sizes = Type.getArgumentsAndReturnSizes(method.desc);
            int args = (sizes >> 2) - (method.getOpcode() == Opcodes.INVOKESTATIC ? 0 : 1);
            return fieldSize(Type.getReturnType(method.desc).getDescriptor()) - args;
        }
        if (insn instanceof LdcInsnNode ldc) {
            return (ldc.cst instanceof Long || ldc.cst instanceof Double) ? 2 : 1;
        }
        if (insn instanceof TypeInsnNode type) {
            return switch (type.getOpcode()) {
                case Opcodes.NEW -> 1;
                case Opcodes.ANEWARRAY, Opcodes.NEWARRAY, Opcodes.CHECKCAST, Opcodes.INSTANCEOF -> 0;
                default -> null;
            };
        }
        if (insn instanceof IntInsnNode push) {
            return push.getOpcode() == Opcodes.NEWARRAY ? 0 : 1;
        }
        if (insn instanceof IincInsnNode) return 0;
        if (insn instanceof InsnNode) return primitiveDelta(insn.getOpcode());
        return null; // labels, frames, line numbers
    }

    private static int fieldSize(String desc) {
        return desc.equals("J") || desc.equals("D") ? 2 : 1;
    }

    /** Stack effect of the operand-free opcodes; null for the ones that need more context. */
    private static Integer primitiveDelta(int op) {
        if (op == Opcodes.NOP || op == Opcodes.I2F || op == Opcodes.F2I || op == Opcodes.I2B
                || op == Opcodes.I2C || op == Opcodes.I2S || op == Opcodes.L2D || op == Opcodes.D2L
                || op == Opcodes.INEG || op == Opcodes.FNEG || op == Opcodes.LNEG || op == Opcodes.DNEG
                || op == Opcodes.ARRAYLENGTH || op == Opcodes.SWAP) return 0;
        if (op == Opcodes.ACONST_NULL || (op >= Opcodes.ICONST_M1 && op <= Opcodes.ICONST_5)
                || op == Opcodes.FCONST_0 || op == Opcodes.FCONST_1 || op == Opcodes.FCONST_2
                || op == Opcodes.IALOAD || op == Opcodes.FALOAD || op == Opcodes.AALOAD
                || op == Opcodes.BALOAD || op == Opcodes.CALOAD || op == Opcodes.SALOAD) {
            return op >= Opcodes.IALOAD ? -1 : 1;
        }
        if (op == Opcodes.LCONST_0 || op == Opcodes.LCONST_1 || op == Opcodes.DCONST_0
                || op == Opcodes.DCONST_1) return 2;
        if (op == Opcodes.LALOAD || op == Opcodes.DALOAD) return 0;
        if (op == Opcodes.ISTORE || op == Opcodes.FSTORE || op == Opcodes.ASTORE) return -1;
        if (op == Opcodes.IASTORE || op == Opcodes.FASTORE || op == Opcodes.AASTORE
                || op == Opcodes.BASTORE || op == Opcodes.CASTORE || op == Opcodes.SASTORE) return -3;
        if (op == Opcodes.LASTORE || op == Opcodes.DASTORE) return -4;
        if (op == Opcodes.POP) return -1;
        if (op == Opcodes.POP2) return -2;
        if (op == Opcodes.DUP || op == Opcodes.DUP_X1 || op == Opcodes.DUP_X2) return 1;
        if (op == Opcodes.DUP2 || op == Opcodes.DUP2_X1 || op == Opcodes.DUP2_X2) return 2;
        if (op >= Opcodes.IADD && op <= Opcodes.DREM) {
            // int/float pairs first, then long/double pairs, in opcode order.
            boolean wide = (op - Opcodes.IADD) % 4 >= 2;
            return wide ? -2 : -1;
        }
        if (op >= Opcodes.ISHL && op <= Opcodes.IUSHR) return -1;
        if (op >= Opcodes.LSHL && op <= Opcodes.LUSHR) return -1;
        if (op >= Opcodes.IAND && op <= Opcodes.IXOR) return -1;
        if (op >= Opcodes.LAND && op <= Opcodes.LXOR) return -2;
        if (op == Opcodes.I2L || op == Opcodes.I2D || op == Opcodes.F2L || op == Opcodes.F2D) return 1;
        if (op == Opcodes.L2I || op == Opcodes.L2F || op == Opcodes.D2I || op == Opcodes.D2F) return -1;
        if (op == Opcodes.LCMP || op == Opcodes.DCMPL || op == Opcodes.DCMPG) return -3;
        if (op == Opcodes.FCMPL || op == Opcodes.FCMPG) return -1;
        if (op == Opcodes.IRETURN || op == Opcodes.FRETURN || op == Opcodes.ARETURN) return -1;
        if (op == Opcodes.LRETURN || op == Opcodes.DRETURN) return -2;
        if (op == Opcodes.RETURN) return 0;
        if (op == Opcodes.ATHROW || op == Opcodes.MONITORENTER || op == Opcodes.MONITOREXIT) return -1;
        return null;
    }

    /**
     * d8/R8 sometimes emits {@code new-instance X} followed by {@code invoke-direct {v},
     * LSuper;-><init>()V} where Super is X's direct superclass (Breezy Weather's
     * {@code androidx.work.d0.a()} does it with {@code java/lang/Object}). DEX accepts that: its
     * verifier only wants the receiver assignable to the declaring class. The JVM wants the
     * constructor to be declared in the class being instantiated, and answers with
     * {@code VerifyError: Call to wrong <init> method} while verifying the class.
     *
     * <p>dex2jar keeps DEX order, so the nearest {@code new} before the constructor call is the
     * object being initialised. Retarget the call to the allocated type and let the post-pass
     * materialise the forwarding constructor (which runs exactly the superclass body the DEX
     * asked for).
     */
    private static boolean retargetSuperclassInits(ClassNode owner, Map<String, String> superClasses,
            Map<String, Set<String>> targets) {
        boolean changed = false;
        for (MethodNode method : owner.methods) {
            TypeInsnNode allocation = null;
            boolean superCallSeen = false;
            for (AbstractInsnNode insn = method.instructions.getFirst(); insn != null; insn = insn.getNext()) {
                if (breaksFlow(insn)) {
                    // A pending allocation only counts inside one straight-line block; otherwise a
                    // switch arm would inherit the previous arm's `new` (nc.b did exactly that and
                    // got its super() call retargeted to the wrong class).
                    allocation = null;
                    continue;
                }
                if (insn instanceof TypeInsnNode fresh && fresh.getOpcode() == Opcodes.NEW) {
                    allocation = fresh;
                    continue;
                }
                if (!(insn instanceof MethodInsnNode call)) continue;
                if (call.getOpcode() != Opcodes.INVOKESPECIAL || !call.name.equals("<init>")) continue;
                if (method.name.equals("<init>") && !superCallSeen && isThisReceiver(call)) {
                    // The other half of the same d8 trick, now inside the initializer itself: it
                    // merges a constructor chain whose intermediate bodies are empty and calls a
                    // grandparent (androidx.work.i0 extends a.a but its <init> calls
                    // java/lang/Object.<init>). The JVM insists the first call from an initializer
                    // goes to the direct superclass, so retarget it there and let the post-pass
                    // fill in the forwarding constructor if that superclass lacks one.
                    superCallSeen = true;
                    if (!call.owner.equals(owner.name) && !call.owner.equals(owner.superName)
                            && owner.superName != null && superClasses.containsKey(owner.superName)
                            && isAncestor(call.owner, owner.name, superClasses)) {
                        call.owner = owner.superName;
                        targets.computeIfAbsent(owner.superName, ignored -> new HashSet<>()).add(call.desc);
                        changed = true;
                    }
                    continue;
                }
                if (allocation == null) continue;
                if (call.owner.equals(allocation.desc)) {
                    // The pending `new` is initialised right here; a later <init> call in the same
                    // block belongs to something else (yh.b builds a ja.i, then calls its super()).
                    allocation = null;
                    continue;
                }
                if (!superClasses.containsKey(allocation.desc)) continue;
                String directSuper = superClasses.get(allocation.desc);
                if (call.owner.equals(directSuper)) {
                    // Normal case: the call already names the direct superclass.
                } else if (isAncestor(call.owner, allocation.desc, superClasses)) {
                    // d8 merged an empty chain again; the JVM wants the direct superclass here.
                } else {
                    continue;
                }
                call.owner = allocation.desc;
                targets.computeIfAbsent(allocation.desc, ignored -> new HashSet<>()).add(call.desc);
                allocation = null;
                changed = true;
            }
        }
        return changed;
    }

    /** True when {@code ancestor} sits in {@code cls}'s superclass chain. */
    private static boolean isAncestor(String ancestor, String cls, Map<String, String> superClasses) {
        String parent = superClasses.get(cls);
        for (int guard = 0; parent != null && guard < 64; guard++) {
            if (parent.equals(ancestor)) return true;
            parent = superClasses.get(parent);
        }
        return false;
    }

    /** True when the host JVM's own {@code owner} declares {@code <init>desc}. */
    private static boolean jdkConstructorExists(String owner, String desc) {
        if (!owner.startsWith("java/")) return false;
        try {
            Class<?> ownerClass = Class.forName(owner.replace('/', '.'), false, ClassLoader.getPlatformClassLoader());
            Type[] args = Type.getArgumentTypes(desc);
            Class<?>[] params = new Class<?>[args.length];
            for (int i = 0; i < args.length; i++) params[i] = hostType(args[i]);
            ownerClass.getDeclaredConstructor(params);
            return true;
        } catch (Throwable ignored) {
            return false;
        }
    }

    private static Class<?> hostType(Type t) throws ClassNotFoundException {
        return switch (t.getSort()) {
            case Type.BOOLEAN -> boolean.class;
            case Type.CHAR -> char.class;
            case Type.BYTE -> byte.class;
            case Type.SHORT -> short.class;
            case Type.INT -> int.class;
            case Type.FLOAT -> float.class;
            case Type.LONG -> long.class;
            case Type.DOUBLE -> double.class;
            case Type.ARRAY -> Class.forName(t.getDescriptor().replace('/', '.'), false, ClassLoader.getPlatformClassLoader());
            default -> Class.forName(t.getClassName(), false, ClassLoader.getPlatformClassLoader());
        };
    }

    /**
     * True when {@code call} initialises {@code this}: an {@code aload 0} right before its
     * arguments. Only arguments pushed by one simple instruction each (loads, constants, static
     * reads) are skipped; anything more involved answers false, as before. meshtastic's
     * RoomDatabase$closeBarrier$1.<init> passes six loaded arguments to its grandparent
     * FunctionReference.<init>, and stopping at the last argument load missed it.
     */
    private static boolean isThisReceiver(MethodInsnNode call) {
        AbstractInsnNode prev = call.getPrevious();
        for (int args = Type.getArgumentTypes(call.desc).length; args > 0 && prev != null; args--) {
            if (!pushesOneValue(prev)) return false;
            prev = prev.getPrevious();
        }
        return prev instanceof VarInsnNode load && load.getOpcode() == Opcodes.ALOAD && load.var == 0;
    }

    private static boolean pushesOneValue(AbstractInsnNode insn) {
        int op = insn.getOpcode();
        return (op >= Opcodes.ACONST_NULL && op <= Opcodes.LDC)   // constants, bipush, sipush, ldc
                || (op >= Opcodes.ILOAD && op <= Opcodes.ALOAD)
                || op == Opcodes.GETSTATIC;
    }

    private static boolean breaksFlow(AbstractInsnNode insn) {
        int op = insn.getOpcode();
        return insn instanceof LabelNode || insn instanceof JumpInsnNode
                || insn instanceof TableSwitchInsnNode || insn instanceof LookupSwitchInsnNode
                || (op >= Opcodes.IRETURN && op <= Opcodes.RETURN) || op == Opcodes.ATHROW;
    }

    /**
     * R8 sometimes drops a constructor that its own code still calls, e.g. a singleton whose
     * {@code <clinit>} does {@code new X()} while the class carries no {@code <init>} at all
     * (LibChecker's {@code g3.a}). DEX tolerates that shape; the JVM answers with
     * NoSuchMethodError. Collect every {@code invokespecial <init>} that points at an app class
     * and let the post-pass materialise a forwarding constructor when the target lacks it.
     */
    private static void collectMissingConstructors(ClassNode owner, Map<String, String> superClasses,
            Set<String> interfaces, Map<String, Set<String>> targets) {
        for (MethodNode method : owner.methods) {
            for (AbstractInsnNode insn = method.instructions.getFirst(); insn != null; insn = insn.getNext()) {
                if (!(insn instanceof MethodInsnNode call)) continue;
                if (call.getOpcode() != Opcodes.INVOKESPECIAL || !call.name.equals("<init>")) continue;
                if (!superClasses.containsKey(call.owner) || interfaces.contains(call.owner)) continue;
                targets.computeIfAbsent(call.owner, ignored -> new HashSet<>()).add(call.desc);
            }
        }
    }

    /**
     * Notes every {@code ohos/} type this class refers to, together with the shape it needs.
     *
     * Only the positions that pin the shape down are inspected: a supertype must be a class,
     * an implemented interface must be an interface, and an invocation tells us which by its
     * opcode. Types that appear only in a descriptor stay out of the map, so the stand-in for
     * them is never created with a shape that would later fail verification -- if such a type
     * is genuinely needed, the run names it and the next pass can pick it up.
     */
    private static void collectOhosTypes(ClassNode node, Map<String, Boolean> out) {
        if (node.superName != null) noteOhosType(out, node.superName, false);
        for (String itf : node.interfaces) noteOhosType(out, itf, true);
        for (MethodNode method : node.methods) {
            for (AbstractInsnNode insn : method.instructions) {
                if (insn instanceof MethodInsnNode call) {
                    noteOhosType(out, call.owner, call.getOpcode() == Opcodes.INVOKEINTERFACE);
                } else if (insn instanceof TypeInsnNode type && type.getOpcode() == Opcodes.NEW) {
                    noteOhosType(out, type.desc, false);
                }
            }
        }
    }

    /** A class-like reference wins over an interface one: getting that shape wrong is fatal. */
    private static void noteOhosType(Map<String, Boolean> out, String type, boolean isInterface) {
        if (type == null || !type.startsWith("ohos/")) return;
        Boolean previous = out.get(type);
        out.put(type, previous == null ? isInterface : (previous && isInterface));
    }

    private static boolean fixDirectSuperclassInstantiations(ClassNode owner,
            Map<String, String> superClasses, Map<String, List<String>> dexAllocations,
            Map<String, List<List<String>>> looseAllocations, boolean aggressiveAllocations,
            Map<String, Set<String>> targets) {
        boolean changed = false;
        for (MethodNode method : owner.methods) {
            // Matching the two instruction streams by position alone is not safe: dex2jar drops a
            // `new` now and then (Breezy's k9/a.j allocated y/q1 four times in the DEX and three
            // times after translation), and it does not always keep their order either
            // (androidx/work/q0.P emitted `new j0` before its MutableLiveData). Either way every
            // later comparison misses and the rest of the method is silently left unfixed -- it
            // kept `new b0/a` for an abstract class and `new Object` for a method returning
            // androidx.work.d0, and the verifier rejected both. Claim whatever allocation is still
            // free instead of walking a shared cursor.
            List<TypeInsnNode> news = new ArrayList<>();
            for (AbstractInsnNode insn = method.instructions.getFirst(); insn != null; insn = insn.getNext()) {
                if (insn instanceof TypeInsnNode allocation && allocation.getOpcode() == Opcodes.NEW) {
                    news.add(allocation);
                }
            }
            if (news.isEmpty()) continue;
            List<String> types = dexAllocations.get(owner.name + "->" + method.name + method.desc);
            if (types == null || types.isEmpty()) {
                // dex2jar restores the real names of obfuscated parameters, so a method whose
                // signature mentions them no longer matches the DEX key at all
                // (OnBackPressedDispatcher.addCallback(l3/e, l3/h) becomes
                // (LifecycleOwner, OnBackPressedCallback)). Fall back to owner+name and take the
                // overload that allocates the same number of objects.
                List<List<String>> candidates = aggressiveAllocations
                        ? looseAllocations.get(owner.name + "->" + method.name)
                        : null;
                if (candidates != null) {
                    // Only when exactly one overload allocates the same number of objects. Two
                    // overloads with equal counts would share one type list, and the first one's
                    // classes end up on the second one's `new` instructions (LibChecker's
                    // b9/a.b and breezy's compose u.<init>(View) both broke that way).
                    List<String> only = null;
                    int hits = 0;
                    for (List<String> candidate : candidates) {
                        if (candidate.size() == news.size()) {
                            only = candidate;
                            hits++;
                        }
                    }
                    if (hits == 1) types = only;
                }
            }
            String debugAlloc = System.getProperty("apk2win.debugAlloc");
            boolean debug = debugAlloc != null && owner.name.contains(debugAlloc);
            if (debug) {
                System.out.println("[apk2win] alloc " + owner.name + "." + method.name + method.desc
                        + " dex=" + types + " news=" + news.stream().map(n -> n.desc).toList());
            }
            if (types == null || types.isEmpty()) continue;
            List<String> remaining = new ArrayList<>(types);
            Map<TypeInsnNode, String> decided = new HashMap<>();
            // When the translated method has more new instructions than the DEX had allocations,
            // dex2jar invented the extra ones and the two lists no longer describe the same thing
            // (LibChecker's b9/a.b: 27 in the DEX, 32 after translation). Pairing by type in that
            // state rewrites instructions that were already right -- only a name that matches
            // exactly is allowed to move anything then.
            // Fewer `new`s than DEX allocations is the opposite case -- dex2jar dropped one
            // (Breezy's k9/a.j) -- and the related match is still what puts the rest right.
            boolean exactOnly = news.size() > types.size();
            // A `new` whose class the DEX never allocated is a constructor-merge victim (d8 folded
            // the allocated class's empty constructor into an ancestor's, typically
            // java/lang/Object's). Such a name relates to many entries, so pairing it in program
            // order lets it take an entry a more specific `new` needs: meshtastic's
            // Logger.<clinit> translates [LogcatWriter, Object, Logger] for the DEX's [Logger$Companion,
            // LogcatWriter, JvmMutableLoggerConfig], and Object took Logger$Companion. Pair the
            // names the DEX knows first, in order, then the rest from the fewest candidates up.
            List<TypeInsnNode> pairingOrder = new ArrayList<>();
            List<TypeInsnNode> merged = new ArrayList<>();
            List<String> dexTypes = types;
            for (TypeInsnNode n : news) (dexTypes.contains(n.desc) ? pairingOrder : merged).add(n);
            merged.sort(Comparator.comparingInt(n -> (int) dexTypes.stream()
                    .filter(t -> relates(t, n.desc, superClasses)).count()));
            pairingOrder.addAll(merged);
            for (TypeInsnNode allocation : pairingOrder) {
                String translatedType = allocation.desc;
                // The field the value is stored into says what it has to be. This is the only
                // signal when dex2jar gives two allocations the same class (Device Info's
                // DeviceInfoApp stores a `new D1/F` into a HashSet field because the DEX's previous
                // allocation was the HashSet it never mentions), and type-only matching would
                // hand D1/F to the first slot.
                String useSite = aggressiveAllocations ? useSiteType(allocation, superClasses) : null;
                int match = -1;
                // Exact name first. A use-site only names the field's declared type, which is often
                // an abstract base, so letting a subclass stand in for it steals the entry that
                // belongs to the next allocation (OnBackPressedDispatcher's `new OnBackPressedDispatcher$1`
                // was reassigned to the abstract l3/h this way).
                if (useSite != null) {
                    for (int j = 0; j < remaining.size(); j++) {
                        if (remaining.get(j).equals(useSite)) {
                            match = j;
                            break;
                        }
                    }
                }
                // Preferring the translated name over an earlier related entry is wrong when dex2jar
                // swapped two related allocations: Breezy's androidx.compose.animation.core.u.<init>(View)
                // allocates a0 then yh/b in the DEX, the translation says yh/b then a0, and only the
                // in-order related match puts them back. So outside the narrow modes keep that order.
                if (match < 0 && (aggressiveAllocations || exactOnly)) {
                    for (int j = 0; j < remaining.size(); j++) {
                        if (remaining.get(j).equals(translatedType)) {
                            match = j;
                            break;
                        }
                    }
                }
                if (match < 0 && !exactOnly) {
                    for (int j = 0; j < remaining.size(); j++) {
                        if (relates(remaining.get(j), translatedType, superClasses)) {
                            match = j;
                            break;
                        }
                    }
                }
                if (debug) {
                    System.out.println("[apk2win]   new " + translatedType + " useSite=" + useSite
                            + " -> " + (match < 0 ? "none" : remaining.get(match)));
                }
                if (match < 0) continue;
                decided.put(allocation, remaining.remove(match));
            }
            // Rewrite in program order even though the pairing above was decided out of it: an
            // earlier allocation's constructor search walks forward and accepts any ancestor's
            // <init>, so a later `new Object; dup; invokespecial Object.<init>` has to be
            // retargeted to its own class first (meshtastic's AndroidComposeView.<init> handed
            // ModifierLocalManager's call to RoomDatabase$createConnectionManager$1 otherwise).
            for (TypeInsnNode allocation : news) {
                String allocatedType = decided.get(allocation);
                if (allocatedType == null) continue;
                String before = allocation.desc;
                changed |= adoptAllocation(allocation, allocatedType, allocation.desc, superClasses, targets);
                if (debug) {
                    AbstractInsnNode next = nextOpcode(allocation);
                    MethodInsnNode call = next != null && next.getOpcode() == Opcodes.DUP
                            ? findConstructorCall(next.getNext(), allocation.desc, superClasses) : null;
                    System.out.println("[apk2win]   apply #" + method.instructions.indexOf(allocation) + " " + before
                            + " -> " + allocatedType + " call=" + (call == null ? "?" : "#"
                            + method.instructions.indexOf(call) + " " + call.owner));
                }
            }
        }
        return changed;
    }

    /**
     * The type a freshly allocated object has to have, read off the field it is stored into. The
     * object is the stored value for a reference field and the receiver for a primitive one.
     */
    private static String useSiteType(TypeInsnNode allocation, Map<String, String> superClasses) {
        AbstractInsnNode next = nextOpcode(allocation);
        if (next == null) return null;
        if (next.getOpcode() == Opcodes.DUP) {
            // Skip the constructor's arguments too: SoftwareKeyboardControllerCompat.<init>(View)
            // is `new; dup; aload_1; invokespecial`, and stopping at the argument load left the
            // allocation without a use-site, so the swapped Impl20/Impl30 pair stayed swapped.
            MethodInsnNode init = findConstructorCall(next.getNext(), allocation.desc, superClasses);
            next = init != null ? init : next.getNext();
            if (next instanceof MethodInsnNode call && call.getOpcode() == Opcodes.INVOKESPECIAL
                    && call.name.equals("<init>")) {
                // Only treat the store as consuming the value: with `dup` the object sits under
                // whatever the constructor left behind, and deciding "receiver" here rewrote
                // allocations that were already correct (breezy's
                // androidx.compose.animation.core.u.<init>(View) and LibChecker's b9/a.b both
                // failed the verifier after that guess).
                next = call.getNext();
            }
        }
        if (next == null) return null;
        if (next instanceof FieldInsnNode field
                && (field.getOpcode() == Opcodes.PUTFIELD || field.getOpcode() == Opcodes.PUTSTATIC)) {
            return storedType(field);
        }
        if (!(next instanceof VarInsnNode store) || store.getOpcode() != Opcodes.ASTORE) return null;
        int slot = store.var;
        for (AbstractInsnNode current = next.getNext(); current != null; current = current.getNext()) {
            if (current instanceof VarInsnNode again && again.getOpcode() == Opcodes.ASTORE && again.var == slot) {
                return null;
            }
            if (current instanceof MethodInsnNode) return null;
            if (!(current instanceof VarInsnNode load) || load.getOpcode() != Opcodes.ALOAD || load.var != slot) {
                continue;
            }
            for (AbstractInsnNode after = load.getNext(); after != null; after = after.getNext()) {
                if (after instanceof FieldInsnNode field && field.getOpcode() == Opcodes.PUTFIELD) {
                    // `putfield` reads receiver then value. If anything was pushed after this load,
                    // the object is the receiver (as in a store into an int field); if the field
                    // follows directly, the object is the value.
                    boolean isValue = nextOpcode(load) == field;
                    return isValue ? storedType(field) : field.owner;
                }
                if (after instanceof MethodInsnNode) return null;
            }
            return null;
        }
        return null;
    }

    private static String storedType(FieldInsnNode field) {
        Type type = Type.getType(field.desc);
        if (type.getSort() == Type.OBJECT || type.getSort() == Type.ARRAY) return type.getInternalName();
        return field.owner;
    }

    /** Points one {@code new} instruction (and its constructor call) at the type the DEX allocated. */
    private static boolean adoptAllocation(TypeInsnNode allocation, String allocatedType, String translatedType,
            Map<String, String> superClasses, Map<String, Set<String>> targets) {
        boolean changed = false;
        if (!allocatedType.equals(translatedType)) {
            // dex2jar also rewrites the allocation itself to the class whose constructor the DEX
            // actually names, which is the same d8 merge seen from the other side: retarget the
            // `new` back to the allocated class even when no DUP follows (a static field
            // assignment, ca/f.<clinit>). The constructor call is then fixed up (and its forwarding
            // constructor materialised) by retargetSuperclassInits / the post-pass.
            allocation.desc = allocatedType;
            changed = true;
        }
        AbstractInsnNode next = nextOpcode(allocation);
        MethodInsnNode call = null;
        if (next != null && next.getOpcode() == Opcodes.DUP) {
            call = findConstructorCall(next.getNext(), translatedType, superClasses);
        } else if (next instanceof VarInsnNode store && store.getOpcode() == Opcodes.ASTORE) {
            call = findStoredConstructorCall(store.var, next, translatedType, superClasses);
        }
        if (call == null || call.getOpcode() != Opcodes.INVOKESPECIAL) return changed;
        if (call.owner.equals(allocatedType) && !changed) return false;
        // JVMS requires the constructor named by `invokespecial` to be a member of the very class
        // `new` initialised, while the DEX happily names an ancestor: `new-instance
        // androidx/collection/f; invoke-direct androidx/collection/n1.<init>` is d8's empty
        // constructor merging again, and the verifier rejects it as "Call to wrong <init>".
        call.owner = allocatedType;
        targets.computeIfAbsent(allocatedType, ignored -> new HashSet<>()).add(call.desc);
        return true;
    }

    /** True when one of the two names can stand for the other in an allocation. */
    private static boolean relates(String allocatedType, String translatedType, Map<String, String> superClasses) {
        return allocatedType.equals(translatedType)
                || translatedType.equals(superClasses.get(allocatedType))
                || isAncestor(translatedType, allocatedType, superClasses);
    }

    private static void collectNewInstances(byte[] dex, Map<String, List<String>> allocations,
            Map<String, List<List<String>>> loose, java.util.function.Predicate<String> wanted,
            java.util.function.Predicate<String> looseWanted) {
        new DexFileReader(dex).accept(new DexFileVisitor() {
            @Override
            public DexClassVisitor visit(int access, String className, String superClass, String[] interfaces) {
                return new DexClassVisitor() {
                    @Override
                    public DexMethodVisitor visitMethod(int access, Method method) {
                        String key = methodKey(method);
                        String owner0 = method.getOwner();
                        if (owner0.startsWith("L") && owner0.endsWith(";")) {
                            owner0 = owner0.substring(1, owner0.length() - 1);
                        }
                        String looseKey = d2jName(owner0) + "->" + d2jName(method.getName());
                        boolean strict = wanted.test(key);
                        boolean relaxed = looseWanted.test(looseKey);
                        if (!strict && !relaxed) return null;
                        // d8 leaves allocations nobody initialises behind (a/r8 type tokens,
                        // `instanceof` helpers). dex2jar still turns those into `new T; invokespecial
                        // T.<init>` and invents a constructor, which then throws the verifier off for
                        // the next allocation. Keep only the ones the DEX actually initialises, so
                        // the lists that get paired with the translated `new` instructions line up.

                        List<String> allocated = new ArrayList<>();
                        List<Integer> order = new ArrayList<>();
                        Set<Integer> initialised = new LinkedHashSet<>();
                        // Which allocation a register currently holds. An allocation is often moved
                        // before its constructor runs -- `new-instance v4; move-object v28, v4;
                        // invoke-direct/range {v28..}` -- so the register alone misses it (Breezy's
                        // k9/a.j lost six live allocations that way).
                        Map<Integer, Integer> holds = new HashMap<>();
                        Set<Integer> initialisedAllocations = new HashSet<>();
                        return new DexMethodVisitor() {
                            @Override
                            public DexCodeVisitor visitCode() {
                                return new DexCodeVisitor() {
                                    @Override
                                    public void visitTypeStmt(Op op, int a, int b, String type) {
                                        if (op == Op.NEW_INSTANCE) {
                                            holds.put(a, allocated.size());
                                            allocated.add(d2jName(Type.getType(type).getInternalName()));
                                            order.add(a);
                                        }
                                    }

                                    @Override
                                    public void visitStmt2R(Op op, int a, int b) {
                                        if (op == Op.MOVE_OBJECT || op == Op.MOVE_OBJECT_FROM16
                                                || op == Op.MOVE_OBJECT_16) {
                                            Integer held = holds.get(b);
                                            if (held != null) holds.put(a, held);
                                            else holds.remove(a);
                                        }
                                    }

                                    @Override
                                    public void visitMethodStmt(Op op, int[] args, Method target) {
                                        if ((op == Op.INVOKE_DIRECT || op == Op.INVOKE_DIRECT_RANGE)
                                                && "<init>".equals(target.getName()) && args.length > 0) {
                                            initialised.add(args[0]);
                                            Integer held = holds.get(args[0]);
                                            if (held != null) initialisedAllocations.add(held);
                                        }
                                    }

                                    @Override
                                    public void visitMethodStmt(Op op, int[] args, Method target, Proto proto) {
                                        visitMethodStmt(op, args, target);
                                    }

                                    @Override
                                    public void visitEnd() {
                                        List<String> live = new ArrayList<>();
                                        // A register is reused by every allocation in a straight line, so
                                        // the type has to come from the position, not from a
                                        // per-register map.
                                        for (int i = 0; i < order.size(); i++) {
                                            if (initialisedAllocations.contains(i) || initialised.contains(order.get(i))) {
                                                // Interned: the same few thousand class names recur in
                                            // hundreds of thousands of methods.
                                            live.add(allocated.get(i).intern());
                                            }
                                        }
                                        if (!live.isEmpty()) {
                                            if (strict) allocations.put(key, live);
                                            if (relaxed) loose.computeIfAbsent(looseKey, ignored -> new ArrayList<>()).add(live);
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
        return d2jName(owner) + "->" + d2jName(method.getName() + method.getDesc());
    }

    /**
     * The name dex2jar gives a DEX name: its LambadaNameSafeClassAdapter replaces every '-' in
     * class names, member names and descriptors with '_'. Kotlin puts '-' into file facades
     * (okio/internal/-Path) and inline-class mangled members (FocusOwnerImpl.moveFocus-aToIllA),
     * so DEX-side keys have to be renamed the same way or those methods find no allocations.
     */
    private static String d2jName(String name) {
        return name.replace('-', '_');
    }

    /**
     * The constructor for an allocation that was stored in a local instead of duplicated:
     * {@code new X; astore n; <arguments>; aload n; invokespecial <init>}. The call may name an
     * ancestor of {@code owner} for the same reason {@link #findConstructorCall} allows it.
     */
    private static MethodInsnNode findStoredConstructorCall(int slot, AbstractInsnNode from,
            String owner, Map<String, String> superClasses) {
        for (AbstractInsnNode current = from.getNext(); current != null; current = current.getNext()) {
            // Once the slot is overwritten it no longer holds this allocation. d8 leaves dead
            // allocations behind, and dex2jar parks them in a local that is reused later
            // (meshtastic's AndroidComposeView.<init>: `new createConnectionManager$1; astore 4`,
            // never initialised); following the slot past its next store handed another
            // object's Object.<init> to the dead allocation.
            if (current instanceof VarInsnNode store && store.var == slot
                    && store.getOpcode() >= Opcodes.ISTORE && store.getOpcode() <= Opcodes.ASTORE) {
                return null;
            }
            if (!(current instanceof VarInsnNode load) || load.getOpcode() != Opcodes.ALOAD
                    || load.var != slot) {
                continue;
            }
            for (AbstractInsnNode after = load.getNext(); after != null; after = after.getNext()) {
                if (after instanceof MethodInsnNode call && call.getOpcode() == Opcodes.INVOKESPECIAL
                        && call.name.equals("<init>")) {
                    if (call.owner.equals(owner) || isAncestor(call.owner, owner, superClasses)) return call;
                    break;
                }
                // The arguments are loads and constants; another store, call or allocation means
                // this was not the initialiser after all.
                if (after instanceof VarInsnNode store && store.getOpcode() == Opcodes.ASTORE) break;
                if (after instanceof MethodInsnNode) break;
                if (after instanceof TypeInsnNode type && type.getOpcode() == Opcodes.NEW) break;
            }
        }
        return null;
    }

    /**
     * The {@code <init>} call that initialises a value just produced by {@code new}. The owner may
     * be an ancestor of {@code owner}, which is what d8's empty constructor merging leaves behind
     * and what the caller has to retarget.
     *
     * Allocations nest (`new A; dup; ...; new B; dup; ...; invokespecial B.<init>;
     * invokespecial A.<init>`), so a plain forward scan reports the inner constructor as the
     * outer one. Depth counting keeps them apart -- Breezy's org/breezyweather/i.e() was
     * retargeted onto the wrong call for exactly that reason.
     */
    private static MethodInsnNode findConstructorCall(AbstractInsnNode insn, String owner,
            Map<String, String> superClasses) {
        int nested = 0;
        for (AbstractInsnNode current = insn; current != null; current = current.getNext()) {
            if (current instanceof TypeInsnNode type && type.getOpcode() == Opcodes.NEW) {
                nested++;
                continue;
            }
            if (current instanceof MethodInsnNode call && call.getOpcode() == Opcodes.INVOKESPECIAL
                    && call.name.equals("<init>")) {
                if (nested > 0) {
                    nested--;
                    continue;
                }
                // At our own depth, keep going until a constructor that could be this allocation's:
                // d8's merge leaves the owner pointing at an ancestor, which is still ours; anything
                // else belongs to a sibling allocation and is not the call to retarget.
                if (call.owner.equals(owner) || isAncestor(call.owner, owner, superClasses)) return call;
                continue;
            }
            if (current instanceof VarInsnNode var && var.getOpcode() == Opcodes.ASTORE && nested == 0) {
                return null;
            }
        }
        return null;
    }

    private static AbstractInsnNode nextOpcode(AbstractInsnNode insn) {
        AbstractInsnNode next = insn.getNext();
        while (next != null && next.getOpcode() < 0) next = next.getNext();
        return next;
    }

    /**
     * Recomputes {@code StackMapTable} with the app's real class hierarchy. dex2jar translates DEX
     * without knowing any supertype, so wherever a register is live across a branch it has to merge
     * two unrelated types and emits `java/lang/Object`; the JVM then accepts that for interface
     * targets (assignability to interfaces is not checked) but rejects class-typed ones, e.g.
     * "Type 'java/lang/Object' is not assignable to 'androidx/work/WorkerFactory'" at
     * `Configuration.<init>` bci 188. Recomputed frames name the true class, because each branch
     * rewrites the register before the merge.
     */
    private static byte[] writeClass(ClassNode node, TypeHierarchy hierarchy, List<String> failures) {
        try {
            ClassWriter writer = new HierarchyWriter(ClassWriter.COMPUTE_FRAMES, hierarchy);
            node.accept(writer);
            return writer.toByteArray();
        } catch (Throwable t) {
            failures.add(node.name + ": " + t);
            return writeClassMaxs(node);
        }
    }

    /** Keeps the frames dex2jar computed; used when frame recomputation fails. */
    private static byte[] writeClassMaxs(ClassNode node) {
        ClassWriter writer = new ClassWriter(ClassWriter.COMPUTE_MAXS);
        node.accept(writer);
        return writer.toByteArray();
    }

    /** Superclass/interface table built from the converted jar itself, extended lazily from the JDK. */
    private static final class TypeHierarchy {
        private final Map<String, String> superName = new HashMap<>();
        private final Map<String, List<String>> interfaces = new HashMap<>();
        private final Set<String> interfaceTypes = new HashSet<>();

        void add(String name, String superClass, String[] itfs, int access) {
            if (name == null) return;
            if (superClass != null) superName.put(name, superClass);
            if (itfs != null && itfs.length > 0) interfaces.put(name, List.of(itfs));
            if ((access & Opcodes.ACC_INTERFACE) != 0) interfaceTypes.add(name);
        }

        /**
         * Adds the framework hierarchy from the SDK stub jar: everything but java.* and javax.*,
         * which the JDK resolves itself. org.json, org.xml, dalvik.* ... count too: PiliPlus
         * merges a JSONException handler with a NoSuchFieldException one, and without
         * JSONException's parents that merge fell back to Object (VerifyError on getMessage()).
         */
        void addJar(Path jar) throws IOException {
            if (jar == null || !Files.isRegularFile(jar)) return;
            try (ZipFile zip = new ZipFile(jar.toFile())) {
                for (ZipEntry entry : java.util.Collections.list(zip.entries())) {
                    String name = entry.getName();
                    if (!name.endsWith(".class") || name.startsWith("java/") || name.startsWith("javax/")
                            || name.startsWith("META-INF/")) continue;
                    try (java.io.InputStream in = zip.getInputStream(entry)) {
                        ClassReader reader = new ClassReader(in);
                        // The app's own copy of a class (bundled org.json, say) wins.
                        String cls = reader.getClassName();
                        if (superName.containsKey(cls) || interfaceTypes.contains(cls)) continue;
                        add(cls, reader.getSuperName(), reader.getInterfaces(), reader.getAccess());
                    } catch (Throwable ignored) {
                        // Malformed or unsupported stub: leaving it unknown only weakens merges.
                    }
                }
            }
        }

        boolean isInterface(String name) {
            resolve(name);
            return interfaceTypes.contains(name);
        }

        private void resolve(String name) {
            if (superName.containsKey(name) || interfaceTypes.contains(name)) return;
            if (name.startsWith("[")) return;
            try {
                Class<?> c = Class.forName(name.replace('/', '.'), false, ClassLoader.getPlatformClassLoader());
                Class<?> s = c.getSuperclass();
                List<String> itfs = new ArrayList<>();
                for (Class<?> i : c.getInterfaces()) itfs.add(i.getName().replace('.', '/'));
                add(name, s == null ? null : s.getName().replace('.', '/'),
                        itfs.toArray(String[]::new), c.getModifiers() | (c.isInterface() ? Opcodes.ACC_INTERFACE : 0));
            } catch (Throwable ignored) {
                // Android-only types are not loadable from the host JVM; treating them as unknown
                // is safe, it only makes merges less precise.
            }
        }

        boolean isAssignable(String from, String to) {
            if (from.equals(to) || to.equals("java/lang/Object")) return true;
            if (from.startsWith("[") || to.startsWith("[")) return false;
            resolve(from);
            resolve(to);
            java.util.ArrayDeque<String> queue = new java.util.ArrayDeque<>();
            Set<String> seen = new HashSet<>();
            queue.add(from);
            while (!queue.isEmpty()) {
                String c = queue.poll();
                if (!seen.add(c)) continue;
                if (c.equals(to)) return true;
                // JDK parents in between (NoSuchFieldException -> ReflectiveOperationException
                // -> Exception) are only known once resolved; otherwise the walk stops there.
                resolve(c);
                List<String> itfs = interfaces.get(c);
                if (itfs != null) queue.addAll(itfs);
                String s = superName.get(c);
                if (s != null) queue.add(s);
            }
            return false;
        }

        String commonSuperClass(String a, String b) {
            if (isAssignable(a, b)) return b;
            if (isAssignable(b, a)) return a;
            if (interfaceTypes.contains(a) || interfaceTypes.contains(b) || a.startsWith("[") || b.startsWith("[")) {
                return "java/lang/Object";
            }
            String c = a;
            while (c != null) {
                if (isAssignable(b, c)) return c;
                c = superName.get(c);
            }
            return "java/lang/Object";
        }
    }

    private static final class HierarchyWriter extends ClassWriter {
        private final TypeHierarchy hierarchy;

        HierarchyWriter(int flags, TypeHierarchy hierarchy) {
            super(flags);
            this.hierarchy = hierarchy;
            // ASM 9.11 stops frame computation after 1e8 steps per class as a guard against
            // hostile input. Our input is the app's own code, and a class with a few huge methods
            // (one local per DEX register and kind) legitimately needs more.
            setComputeLimits(64 << 20, 2_000_000_000L);
        }

        @Override
        protected String getCommonSuperClass(String a, String b) {
            return hierarchy.commonSuperClass(a, b);
        }
    }
}
