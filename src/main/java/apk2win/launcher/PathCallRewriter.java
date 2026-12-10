package apk2win.launcher;

import java.util.Set;
import org.objectweb.asm.ClassReader;
import org.objectweb.asm.ClassVisitor;
import org.objectweb.asm.ClassWriter;
import org.objectweb.asm.MethodVisitor;
import org.objectweb.asm.Opcodes;

/**
 * Bytecode pass over converted app classes: calls to java.io.File's path getters are redirected
 * to apk2win.runtime.AndroidPaths so the app sees Android-style paths ("/storage/emulated/0/...")
 * instead of Windows ones. The replacement has the same stack effect, so frames stay valid.
 */
final class PathCallRewriter {
    private static final String FILE = "java/io/File";
    private static final String HELPER = "apk2win/runtime/AndroidPaths";
    private static final Set<String> GETTERS =
            Set.of("getPath", "getAbsolutePath", "getCanonicalPath", "getParent", "toString");
    /** Termux's two session threads read and write the terminal through these. */
    private static final Set<String> TERMINAL_THREADS =
            Set.of("com/termux/terminal/TerminalSession$1", "com/termux/terminal/TerminalSession$2");

    private PathCallRewriter() {}

    /** Returns the rewritten class, or the input unchanged if it has no such calls. */
    static byte[] rewrite(byte[] classBytes) {
        ClassReader reader = new ClassReader(classBytes);
        // Replacing the stream class changes stack-map types as well, so those classes get their
        // frames recomputed; the rest keep their original frames untouched.
        boolean terminal = TERMINAL_THREADS.contains(reader.getClassName());
        ClassWriter writer = terminal ? new ComputingWriter(reader) : new ClassWriter(reader, 0);
        boolean[] changed = {false};
        String[] currentClass = {null};
        reader.accept(new ClassVisitor(Opcodes.ASM9, writer) {
            @Override
            public void visit(int version, int access, String name, String sig, String superName,
                    String[] interfaces) {
                currentClass[0] = name;
                super.visit(version, access, name, sig, superName, interfaces);
            }

            @Override
            public MethodVisitor visitMethod(int access, String name, String desc, String sig, String[] exceptions) {
                MethodVisitor mv = super.visitMethod(access, name, desc, sig, exceptions);
                return new MethodVisitor(Opcodes.ASM9, mv) {
                    @Override
                    public void visitTypeInsn(int opcode, String type) {
                        // Termux's reader and writer threads open the terminal through
                        // "new FileInputStream(fd)". Point those at the in-JVM terminal instead,
                        // because a descriptor the app filled in itself does not reliably reach
                        // the CRT table the JVM reads from.
                        if (opcode == Opcodes.NEW && TERMINAL_THREADS.contains(currentClass[0])) {
                            if (type.equals("java/io/FileInputStream")) {
                                changed[0] = true;
                                super.visitTypeInsn(opcode, "apk2win/runtime/PtyInputStream");
                                return;
                            }
                            if (type.equals("java/io/FileOutputStream")) {
                                changed[0] = true;
                                super.visitTypeInsn(opcode, "apk2win/runtime/PtyOutputStream");
                                return;
                            }
                        }
                        super.visitTypeInsn(opcode, type);
                    }

                    @Override
                    public void visitMethodInsn(int opcode, String owner, String mName, String mDesc, boolean itf) {
                        if (opcode == Opcodes.INVOKEVIRTUAL && currentClass[0] != null
                                && TERMINAL_THREADS.contains(currentClass[0])
                                && (owner.equals("java/io/FileInputStream")
                                        || owner.equals("java/io/FileOutputStream"))) {
                            // The receiver is now our own stream class; its methods live on the
                            // plain InputStream/OutputStream supertypes.
                            changed[0] = true;
                            super.visitMethodInsn(opcode,
                                    owner.equals("java/io/FileInputStream")
                                            ? "java/io/InputStream" : "java/io/OutputStream",
                                    mName, mDesc, false);
                            return;
                        }
                        if (opcode == Opcodes.INVOKESPECIAL && currentClass[0] != null
                                && TERMINAL_THREADS.contains(currentClass[0])
                                && mName.equals("<init>") && mDesc.equals("(Ljava/io/FileDescriptor;)V")
                                && (owner.equals("java/io/FileInputStream")
                                        || owner.equals("java/io/FileOutputStream"))) {
                            changed[0] = true;
                            super.visitMethodInsn(Opcodes.INVOKESPECIAL,
                                    owner.equals("java/io/FileInputStream")
                                            ? "apk2win/runtime/PtyInputStream"
                                            : "apk2win/runtime/PtyOutputStream",
                                    "<init>", mDesc, false);
                            return;
                        }
                        // Diagnostic only, and only for Termux: it does not override finish(), so
                        // routing through the probe cannot skip an override elsewhere.
                        if (opcode == Opcodes.INVOKEVIRTUAL && mDesc.equals("()V")
                                && mName.equals("finish")
                                && owner.equals("com/termux/app/TermuxActivity")) {
                            changed[0] = true;
                            super.visitMethodInsn(Opcodes.INVOKESTATIC, "apk2win/runtime/FinishProbe", "finish",
                                    "(Landroid/app/Activity;)V", false);
                            return;
                        }
                        if (opcode == Opcodes.INVOKESTATIC && owner.equals("com/termux/terminal/JNI")
                                && mName.equals("createSubprocess")
                                && mDesc.equals("(Ljava/lang/String;Ljava/lang/String;[Ljava/lang/String;"
                                        + "[Ljava/lang/String;[IIIII)I")) {
                            changed[0] = true;
                            super.visitMethodInsn(Opcodes.INVOKESTATIC, "apk2win/runtime/PtyStream",
                                    "createSubprocess", mDesc, false);
                            return;
                        }
                        // File names the app builds itself must be legal on Windows: ACRA names its
                        // crash report after a timestamp ("17:13:11"), which Windows refuses to
                        // create, so the report is never written and the app just dies.
                        if (opcode == Opcodes.INVOKESPECIAL && owner.equals(FILE) && mName.equals("<init>")
                                && (mDesc.equals("(Ljava/lang/String;)V")
                                        || mDesc.equals("(Ljava/lang/String;Ljava/lang/String;)V")
                                        || mDesc.equals("(Ljava/io/File;Ljava/lang/String;)V"))) {
                            changed[0] = true;
                            super.visitMethodInsn(Opcodes.INVOKESTATIC, HELPER, "name",
                                    "(Ljava/lang/String;)Ljava/lang/String;", false);
                            if (mDesc.equals("(Ljava/lang/String;)V")) {
                                // "/proc/<pid>/cmdline" only exists on Android; map it to the rootfs.
                                super.visitMethodInsn(Opcodes.INVOKESTATIC, HELPER, "virtual",
                                        "(Ljava/lang/String;)Ljava/lang/String;", false);
                            }
                        }
                        if (opcode == Opcodes.INVOKESTATIC && owner.equals("com/termux/terminal/JNI")
                                && mName.equals("waitFor") && mDesc.equals("(I)I")) {
                            changed[0] = true;
                            super.visitMethodInsn(Opcodes.INVOKESTATIC, "apk2win/runtime/PtyProcess", "waitFor",
                                    "(I)I", false);
                            return;
                        }
                        if (opcode == Opcodes.INVOKESTATIC && owner.equals("com/termux/terminal/TerminalSession")
                                && mName.equals("wrapFileDescriptor")
                                && mDesc.equals("(ILcom/termux/terminal/TerminalSessionClient;)Ljava/io/FileDescriptor;")) {
                            // The app assigns only FileDescriptor#fd; on Windows the JDK reads by
                            // handle, and a fresh descriptor's handle of 0 invalidates every read.
                            changed[0] = true;
                            super.visitMethodInsn(Opcodes.INVOKESTATIC, "apk2win/runtime/PtyFd", "wrap",
                                    "(ILjava/lang/Object;)Ljava/io/FileDescriptor;", false);
                            return;
                        }
                        if (opcode == Opcodes.INVOKEVIRTUAL && owner.equals(FILE)
                                && GETTERS.contains(mName) && mDesc.equals("()Ljava/lang/String;")) {
                            changed[0] = true;
                            super.visitMethodInsn(Opcodes.INVOKESTATIC, HELPER, mName,
                                    "(Ljava/io/File;)Ljava/lang/String;", false);
                        } else if (opcode == Opcodes.INVOKEVIRTUAL && owner.equals("java/lang/StringBuilder")
                                && mName.equals("append")
                                && mDesc.equals("(Ljava/lang/Object;)Ljava/lang/StringBuilder;")) {
                            // "" + file compiles to append(Object), which calls File.toString().
                            changed[0] = true;
                            super.visitMethodInsn(Opcodes.INVOKESTATIC, HELPER, "append",
                                    "(Ljava/lang/StringBuilder;Ljava/lang/Object;)Ljava/lang/StringBuilder;", false);
                        } else if (opcode == Opcodes.INVOKESTATIC && owner.equals("java/lang/System")
                                && mName.equals("getProperty")
                                && (mDesc.equals("(Ljava/lang/String;)Ljava/lang/String;")
                                        || mDesc.equals("(Ljava/lang/String;Ljava/lang/String;)Ljava/lang/String;"))) {
                            // Android values for the properties apps branch on (AndroidProps).
                            changed[0] = true;
                            super.visitMethodInsn(Opcodes.INVOKESTATIC, "apk2win/runtime/AndroidProps",
                                    "getProperty", mDesc, false);
                        } else if (opcode == Opcodes.INVOKESTATIC && owner.equals("java/lang/String")
                                && mName.equals("valueOf") && mDesc.equals("(Ljava/lang/Object;)Ljava/lang/String;")) {
                            changed[0] = true;
                            super.visitMethodInsn(Opcodes.INVOKESTATIC, HELPER, "valueOf",
                                    "(Ljava/lang/Object;)Ljava/lang/String;", false);
                        } else {
                            super.visitMethodInsn(opcode, owner, mName, mDesc, itf);
                        }
                    }

                    @Override
                    public void visitFieldInsn(int opcode, String owner, String fName, String fDesc) {
                        // Android's separator is '/', Windows' is '\'.
                        if (opcode == Opcodes.GETSTATIC && owner.equals(FILE)) {
                            if (fName.equals("separator")) {
                                changed[0] = true;
                                super.visitLdcInsn("/");
                                return;
                            }
                            if (fName.equals("separatorChar")) {
                                changed[0] = true;
                                super.visitIntInsn(Opcodes.BIPUSH, '/');
                                return;
                            }
                        }
                        super.visitFieldInsn(opcode, owner, fName, fDesc);
                    }
                };
            }
        }, 0);
        return changed[0] ? writer.toByteArray() : classBytes;
    }

    /**
     * Recomputes stack maps for the classes whose stream types changed. Android classes are not on
     * this JVM's classpath, so a hierarchy question falls back to Object, which only widens a type.
     */
    private static final class ComputingWriter extends ClassWriter {
        ComputingWriter(ClassReader reader) {
            super(reader, ClassWriter.COMPUTE_FRAMES);
        }

        @Override
        protected String getCommonSuperClass(String typeA, String typeB) {
            try {
                return super.getCommonSuperClass(typeA, typeB);
            } catch (Throwable unavailable) {
                return "java/lang/Object";
            }
        }
    }
}
