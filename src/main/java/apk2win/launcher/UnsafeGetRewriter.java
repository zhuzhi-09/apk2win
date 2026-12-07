package apk2win.launcher;

import java.util.Set;
import org.objectweb.asm.ClassReader;
import org.objectweb.asm.ClassVisitor;
import org.objectweb.asm.ClassWriter;
import org.objectweb.asm.MethodVisitor;
import org.objectweb.asm.Opcodes;
import org.objectweb.asm.Type;

/**
 * Bytecode pass over converted app classes: every route to `sun.misc.Unsafe` is pointed at
 * {@link apk2win.runtime.UnsafeAccess} instead.
 *
 * The JVM's `Unsafe.getUnsafe()` throws `SecurityException: Unsafe` unless the caller came from
 * the bootstrap loader, and Android has no such check. Libraries therefore reach for it casually
 * -- org.lsposed.hiddenapibypass does it in its static initializer, which then dies with
 * ExceptionInInitializerError and turns every later use of that class into NoClassDefFoundError.
 * Termux and LibChecker both failed this way, on the same library.
 *
 * Three shapes cover what the ecosystem actually emits:
 *
 * <li>{@code INVOKESTATIC sun/misc/Unsafe.getUnsafe()} -- the plain call.</li>
 * <li>{@code GETSTATIC sun/misc/Unsafe.theUnsafe} -- skipping the check by reading the field.</li>
 * <li>{@code LDC sun/misc/Unsafe.class} followed by {@code LDC "getUnsafe"} or {@code "theUnsafe"}
 *     -- reflection. This shape cannot be fixed by touching the call, because the call is
 *     `Class.getDeclaredMethod(...)`. Instead the class literal is swapped, so the library's own
 *     lookup runs against UnsafeAccess and finds an identical method and field name there.</li>
 *
 * The class literal is only swapped when the next constant is one of those two names, since
 * `Unsafe.class` reaches for other things too. All three rewrites keep the stack unchanged.
 */
final class UnsafeGetRewriter {
    private static final String UNSAFE = "sun/misc/Unsafe";
    private static final String HELPER = "apk2win/runtime/UnsafeAccess";
    private static final String FIELD_DESC = "L" + UNSAFE + ";";
    /** Constant names that mean "give me the instance", in reflection form. */
    private static final Set<String> INSTANCE_NAMES = Set.of("getUnsafe", "theUnsafe");

    private UnsafeGetRewriter() {}

    /** Returns the rewritten class, or the input unchanged if it has no such reference. */
    static byte[] rewrite(byte[] classBytes) {
        ClassReader reader = new ClassReader(classBytes);
        ClassWriter writer = new ClassWriter(reader, 0);
        boolean[] changed = {false};
        reader.accept(new ClassVisitor(Opcodes.ASM9, writer) {
            @Override
            public MethodVisitor visitMethod(int access, String name, String desc, String sig, String[] exceptions) {
                MethodVisitor mv = super.visitMethod(access, name, desc, sig, exceptions);
                return new MethodVisitor(Opcodes.ASM9, mv) {
                    /**
                     * A held `ldc Unsafe.class`: emitted only once the following instruction shows
                     * whether it is part of a reflection sequence.
                     */
                    private Object held;

                    private void flush() {
                        if (held != null) {
                            Object h = held;
                            held = null;
                            super.visitLdcInsn(h);
                        }
                    }

                    @Override
                    public void visitLdcInsn(Object cst) {
                        if (held != null && INSTANCE_NAMES.contains(cst)) {
                            changed[0] = true;
                            super.visitLdcInsn(Type.getObjectType(HELPER));
                            held = null;
                            super.visitLdcInsn(cst);
                            return;
                        }
                        flush();
                        if (cst instanceof Type t && t.getSort() == Type.OBJECT
                                && t.getInternalName().equals(UNSAFE)) {
                            held = cst;
                            return;
                        }
                        super.visitLdcInsn(cst);
                    }

                    @Override
                    public void visitInsn(int opcode) {
                        flush();
                        super.visitInsn(opcode);
                    }

                    @Override
                    public void visitIntInsn(int opcode, int operand) {
                        flush();
                        super.visitIntInsn(opcode, operand);
                    }

                    @Override
                    public void visitVarInsn(int opcode, int var) {
                        flush();
                        super.visitVarInsn(opcode, var);
                    }

                    @Override
                    public void visitTypeInsn(int opcode, String type) {
                        flush();
                        super.visitTypeInsn(opcode, type);
                    }

                    @Override
                    public void visitJumpInsn(int opcode, org.objectweb.asm.Label label) {
                        flush();
                        super.visitJumpInsn(opcode, label);
                    }

                    @Override
                    public void visitLabel(org.objectweb.asm.Label label) {
                        flush();
                        super.visitLabel(label);
                    }

                    @Override
                    public void visitFieldInsn(int opcode, String owner, String fName, String fDesc) {
                        flush();
                        if (opcode == Opcodes.GETSTATIC && owner.equals(UNSAFE) && fName.equals("theUnsafe")
                                && fDesc.equals(FIELD_DESC)) {
                            changed[0] = true;
                            super.visitFieldInsn(opcode, HELPER, fName, fDesc);
                            return;
                        }
                        super.visitFieldInsn(opcode, owner, fName, fDesc);
                    }

                    @Override
                    public void visitMethodInsn(int opcode, String owner, String mName, String mDesc, boolean itf) {
                        flush();
                        if (opcode == Opcodes.INVOKESTATIC && owner.equals(UNSAFE) && mName.equals("getUnsafe")
                                && mDesc.equals("()L" + UNSAFE + ";")) {
                            changed[0] = true;
                            super.visitMethodInsn(opcode, HELPER, mName, mDesc, false);
                            return;
                        }
                        super.visitMethodInsn(opcode, owner, mName, mDesc, itf);
                    }

                    @Override
                    public void visitEnd() {
                        flush();
                        super.visitEnd();
                    }
                };
            }
        }, 0);
        return changed[0] ? writer.toByteArray() : classBytes;
    }
}
