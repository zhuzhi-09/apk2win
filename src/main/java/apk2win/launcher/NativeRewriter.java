package apk2win.launcher;

import org.objectweb.asm.ClassReader;
import org.objectweb.asm.ClassVisitor;
import org.objectweb.asm.ClassWriter;
import org.objectweb.asm.MethodVisitor;
import org.objectweb.asm.Opcodes;
import org.objectweb.asm.Type;

/**
 * Bytecode pass that routes an app's native code through apk2win.runtime.NativeBridge, which runs
 * arm64 libraries in the emulated CPU:
 * <ul>
 *   <li>{@code native} methods get a body that boxes the arguments and calls
 *       {@code NativeBridge.invoke(owner, name, desc, thisOrClass, args)}, then unboxes the result;</li>
 *   <li>{@code System.loadLibrary/load} and {@code Runtime.loadLibrary/load} go to NativeBridge.</li>
 * </ul>
 */
final class NativeRewriter {
    private static final String BRIDGE = "apk2win/runtime/NativeBridge";

    private NativeRewriter() {}

    static byte[] rewrite(byte[] classBytes) {
        ClassReader reader = new ClassReader(classBytes);
        ClassWriter writer = new ClassWriter(reader, 0);
        boolean[] changed = {false};
        String owner = reader.getClassName();
        reader.accept(new ClassVisitor(Opcodes.ASM9, writer) {
            @Override
            public MethodVisitor visitMethod(int access, String name, String desc, String sig, String[] exceptions) {
                if ((access & Opcodes.ACC_NATIVE) != 0) {
                    changed[0] = true;
                    MethodVisitor mv = super.visitMethod(access & ~Opcodes.ACC_NATIVE, name, desc, sig, exceptions);
                    boolean isStatic = (access & Opcodes.ACC_STATIC) != 0;
                    return new MethodVisitor(Opcodes.ASM9, mv) {
                        @Override
                        public void visitEnd() {
                            emitBridgeCall(mv, owner, name, desc, isStatic);
                            super.visitEnd();
                        }
                    };
                }
                MethodVisitor mv = super.visitMethod(access, name, desc, sig, exceptions);
                return new MethodVisitor(Opcodes.ASM9, mv) {
                    @Override
                    public void visitMethodInsn(int opcode, String mOwner, String mName, String mDesc, boolean itf) {
                        boolean load = mName.equals("loadLibrary") || mName.equals("load");
                        if (load && mDesc.equals("(Ljava/lang/String;)V")) {
                            if (opcode == Opcodes.INVOKESTATIC && mOwner.equals("java/lang/System")) {
                                changed[0] = true;
                                super.visitMethodInsn(Opcodes.INVOKESTATIC, BRIDGE, mName, mDesc, false);
                                return;
                            }
                            if (opcode == Opcodes.INVOKEVIRTUAL && mOwner.equals("java/lang/Runtime")) {
                                changed[0] = true;
                                super.visitMethodInsn(Opcodes.INVOKESTATIC, BRIDGE,
                                        mName.equals("load") ? "runtimeLoad" : "runtimeLoadLibrary",
                                        "(Ljava/lang/Runtime;Ljava/lang/String;)V", false);
                                return;
                            }
                        }
                        super.visitMethodInsn(opcode, mOwner, mName, mDesc, itf);
                    }
                };
            }
        }, 0);
        return changed[0] ? writer.toByteArray() : classBytes;
    }

    /** Body of a former native method: box the arguments, call the bridge, unbox the result. */
    private static void emitBridgeCall(MethodVisitor mv, String owner, String name, String desc, boolean isStatic) {
        Type[] params = Type.getArgumentTypes(desc);
        Type ret = Type.getReturnType(desc);
        mv.visitCode();
        mv.visitLdcInsn(owner);
        mv.visitLdcInsn(name);
        mv.visitLdcInsn(desc);
        if (isStatic) {
            mv.visitLdcInsn(Type.getObjectType(owner));
        } else {
            mv.visitVarInsn(Opcodes.ALOAD, 0);
        }
        pushInt(mv, params.length);
        mv.visitTypeInsn(Opcodes.ANEWARRAY, "java/lang/Object");
        int slot = isStatic ? 0 : 1;
        for (int i = 0; i < params.length; i++) {
            Type t = params[i];
            mv.visitInsn(Opcodes.DUP);
            pushInt(mv, i);
            mv.visitVarInsn(t.getOpcode(Opcodes.ILOAD), slot);
            box(mv, t);
            mv.visitInsn(Opcodes.AASTORE);
            slot += t.getSize();
        }
        mv.visitMethodInsn(Opcodes.INVOKESTATIC, BRIDGE, "invoke",
                "(Ljava/lang/String;Ljava/lang/String;Ljava/lang/String;Ljava/lang/Object;[Ljava/lang/Object;)Ljava/lang/Object;",
                false);
        unboxAndReturn(mv, ret);
        // Stack: 3 strings + receiver + array + dup + index + (up to) a 2-slot value.
        mv.visitMaxs(9, slot);
    }

    private static void pushInt(MethodVisitor mv, int v) {
        if (v <= 5) mv.visitInsn(Opcodes.ICONST_0 + v);
        else if (v <= Byte.MAX_VALUE) mv.visitIntInsn(Opcodes.BIPUSH, v);
        else mv.visitIntInsn(Opcodes.SIPUSH, v);
    }

    private static String boxClass(Type t) {
        return switch (t.getSort()) {
            case Type.BOOLEAN -> "java/lang/Boolean";
            case Type.BYTE -> "java/lang/Byte";
            case Type.CHAR -> "java/lang/Character";
            case Type.SHORT -> "java/lang/Short";
            case Type.INT -> "java/lang/Integer";
            case Type.LONG -> "java/lang/Long";
            case Type.FLOAT -> "java/lang/Float";
            case Type.DOUBLE -> "java/lang/Double";
            default -> null;
        };
    }

    private static void box(MethodVisitor mv, Type t) {
        String box = boxClass(t);
        if (box != null) {
            mv.visitMethodInsn(Opcodes.INVOKESTATIC, box, "valueOf", "(" + t.getDescriptor() + ")L" + box + ";", false);
        }
    }

    private static void unboxAndReturn(MethodVisitor mv, Type ret) {
        if (ret.getSort() == Type.VOID) {
            mv.visitInsn(Opcodes.POP);
            mv.visitInsn(Opcodes.RETURN);
            return;
        }
        String box = boxClass(ret);
        if (box != null) {
            mv.visitTypeInsn(Opcodes.CHECKCAST, box);
            mv.visitMethodInsn(Opcodes.INVOKEVIRTUAL, box, ret.getClassName() + "Value", "()" + ret.getDescriptor(), false);
        } else {
            mv.visitTypeInsn(Opcodes.CHECKCAST, ret.getInternalName());
        }
        mv.visitInsn(ret.getOpcode(Opcodes.IRETURN));
    }
}
