package apk2win.launcher;

import org.objectweb.asm.ClassReader;
import org.objectweb.asm.ClassVisitor;
import org.objectweb.asm.ClassWriter;
import org.objectweb.asm.Label;
import org.objectweb.asm.MethodVisitor;
import org.objectweb.asm.Opcodes;

/**
 * Bytecode pass over converted app classes: {@code Looper.loop()} is redirected to
 * {@link apk2win.runtime.LooperSupport}, and a `goto` that jumps straight back to the same call
 * becomes a `return`.
 *
 * Crash-guard libraries post a Runnable to the main looper whose body is
 * {@code while (true) { try { Looper.loop(); } catch (...) {} } }. On a device that restarts the
 * loop; here the main loop is driven by AppHost, so a nested loop never returns. LibChecker hung
 * on exactly that after it finally got past its application startup.
 *
 * LooperSupport returns immediately on the main thread, which leaves the retry jump spinning at
 * full speed -- hence the second rewrite. Together the block becomes a no-op that falls through.
 */
final class LooperLoopRewriter {
    private static final String LOOPER = "android/os/Looper";
    private static final String HELPER = "apk2win/runtime/LooperSupport";

    private LooperLoopRewriter() {}

    /** Returns the rewritten class, or the input unchanged if it has no such call. */
    static byte[] rewrite(byte[] classBytes) {
        ClassReader reader = new ClassReader(classBytes);
        ClassWriter writer = new ClassWriter(reader, 0);
        boolean[] changed = {false};
        reader.accept(new ClassVisitor(Opcodes.ASM9, writer) {
            @Override
            public MethodVisitor visitMethod(int access, String name, String desc, String sig, String[] exceptions) {
                MethodVisitor mv = super.visitMethod(access, name, desc, sig, exceptions);
                return new MethodVisitor(Opcodes.ASM9, mv) {
                    /** The most recent label; the retry jump targets the one before the loop call. */
                    private Label lastLabel;
                    /** Label preceding the redirected loop call, while a retry jump may still follow. */
                    private Label loopLabel;

                    @Override
                    public void visitLabel(Label label) {
                        lastLabel = label;
                        super.visitLabel(label);
                    }

                    @Override
                    public void visitMethodInsn(int opcode, String owner, String mName, String mDesc, boolean itf) {
                        if (opcode == Opcodes.INVOKESTATIC && owner.equals(LOOPER)
                                && mName.equals("loop") && mDesc.equals("()V")) {
                            changed[0] = true;
                            loopLabel = lastLabel;
                            super.visitMethodInsn(opcode, HELPER, "loop", "()V", false);
                            return;
                        }
                        loopLabel = null;
                        super.visitMethodInsn(opcode, owner, mName, mDesc, itf);
                    }

                    @Override
                    public void visitJumpInsn(int opcode, Label label) {
                        if (opcode == Opcodes.GOTO && loopLabel != null && label == loopLabel) {
                            changed[0] = true;
                            loopLabel = null;
                            super.visitInsn(Opcodes.RETURN);
                            return;
                        }
                        super.visitJumpInsn(opcode, label);
                    }
                };
            }
        }, 0);
        return changed[0] ? writer.toByteArray() : classBytes;
    }
}
