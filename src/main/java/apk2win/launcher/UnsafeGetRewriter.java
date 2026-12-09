package apk2win.launcher;

import java.util.Map;
import org.objectweb.asm.ClassReader;
import org.objectweb.asm.ClassVisitor;
import org.objectweb.asm.ClassWriter;
import org.objectweb.asm.MethodVisitor;
import org.objectweb.asm.Opcodes;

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
 * <li>Reflection: {@code Unsafe.class.getDeclaredMethod("getUnsafe")} or
 *     {@code getDeclaredField("theUnsafe")}. In a class that mentions Unsafe at all (as a class
 *     literal or as the string "sun.misc.Unsafe"), the reflective lookups on java.lang.Class are
 *     sent through UnsafeAccess's static lookups, which answer those two names with their own
 *     member and pass everything else to the JDK. Matching the call rather than the instruction
 *     sequence before it matters: DirectTranslator keeps the class literal and the name in locals
 *     until the call, so nothing about the neighbouring instructions can be relied on.</li>
 *
 * All rewrites keep the stack unchanged.
 */
final class UnsafeGetRewriter {
    private static final String UNSAFE = "sun/misc/Unsafe";
    private static final String HELPER = "apk2win/runtime/UnsafeAccess";
    private static final String FIELD_DESC = "L" + UNSAFE + ";";
    /** Class's reflective lookups, by name + desc, and the static replacement's desc. */
    private static final Map<String, String> LOOKUPS = Map.of(
            "getDeclaredMethod(Ljava/lang/String;[Ljava/lang/Class;)Ljava/lang/reflect/Method;",
            "(Ljava/lang/Class;Ljava/lang/String;[Ljava/lang/Class;)Ljava/lang/reflect/Method;",
            "getMethod(Ljava/lang/String;[Ljava/lang/Class;)Ljava/lang/reflect/Method;",
            "(Ljava/lang/Class;Ljava/lang/String;[Ljava/lang/Class;)Ljava/lang/reflect/Method;",
            "getDeclaredField(Ljava/lang/String;)Ljava/lang/reflect/Field;",
            "(Ljava/lang/Class;Ljava/lang/String;)Ljava/lang/reflect/Field;",
            "getField(Ljava/lang/String;)Ljava/lang/reflect/Field;",
            "(Ljava/lang/Class;Ljava/lang/String;)Ljava/lang/reflect/Field;");

    private UnsafeGetRewriter() {}

    /** Returns the rewritten class, or the input unchanged if it has no such reference. */
    static byte[] rewrite(byte[] classBytes) {
        ClassReader reader = new ClassReader(classBytes);
        boolean mentionsUnsafe = mentionsUnsafe(reader);
        ClassWriter writer = new ClassWriter(reader, 0);
        boolean[] changed = {false};
        reader.accept(new ClassVisitor(Opcodes.ASM9, writer) {
            @Override
            public MethodVisitor visitMethod(int access, String name, String desc, String sig, String[] exceptions) {
                MethodVisitor mv = super.visitMethod(access, name, desc, sig, exceptions);
                return new MethodVisitor(Opcodes.ASM9, mv) {
                    @Override
                    public void visitFieldInsn(int opcode, String owner, String fName, String fDesc) {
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
                        if (opcode == Opcodes.INVOKESTATIC && owner.equals(UNSAFE) && mName.equals("getUnsafe")
                                && mDesc.equals("()L" + UNSAFE + ";")) {
                            changed[0] = true;
                            super.visitMethodInsn(opcode, HELPER, mName, mDesc, false);
                            return;
                        }
                        if (mentionsUnsafe && opcode == Opcodes.INVOKEVIRTUAL && owner.equals("java/lang/Class")) {
                            String helperDesc = LOOKUPS.get(mName + mDesc);
                            if (helperDesc != null) {
                                changed[0] = true;
                                super.visitMethodInsn(Opcodes.INVOKESTATIC, HELPER, mName, helperDesc, false);
                                return;
                            }
                        }
                        super.visitMethodInsn(opcode, owner, mName, mDesc, itf);
                    }
                };
            }
        }, 0);
        return changed[0] ? writer.toByteArray() : classBytes;
    }

    /** True if the constant pool names sun.misc.Unsafe as a class literal or by its dotted name. */
    private static boolean mentionsUnsafe(ClassReader reader) {
        char[] buf = new char[reader.getMaxStringLength()];
        for (int i = 1; i < reader.getItemCount(); i++) {
            int offset = reader.getItem(i);
            if (offset == 0) continue;
            int tag = reader.b[offset - 1];
            if (tag == 7 || tag == 8) { // CONSTANT_Class, CONSTANT_String
                String value = reader.readUTF8(offset, buf);
                if (UNSAFE.equals(value) || "sun.misc.Unsafe".equals(value)) return true;
            }
        }
        return false;
    }
}
