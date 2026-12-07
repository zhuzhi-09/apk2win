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

    private PathCallRewriter() {}

    /** Returns the rewritten class, or the input unchanged if it has no such calls. */
    static byte[] rewrite(byte[] classBytes) {
        ClassReader reader = new ClassReader(classBytes);
        ClassWriter writer = new ClassWriter(reader, 0);
        boolean[] changed = {false};
        reader.accept(new ClassVisitor(Opcodes.ASM9, writer) {
            @Override
            public MethodVisitor visitMethod(int access, String name, String desc, String sig, String[] exceptions) {
                MethodVisitor mv = super.visitMethod(access, name, desc, sig, exceptions);
                return new MethodVisitor(Opcodes.ASM9, mv) {
                    @Override
                    public void visitMethodInsn(int opcode, String owner, String mName, String mDesc, boolean itf) {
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
}
