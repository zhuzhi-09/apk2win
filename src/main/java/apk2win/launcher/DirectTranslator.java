package apk2win.launcher;

import com.googlecode.d2j.DexLabel;
import com.googlecode.d2j.DexType;
import com.googlecode.d2j.Field;
import com.googlecode.d2j.Method;
import com.googlecode.d2j.node.DexClassNode;
import com.googlecode.d2j.node.DexCodeNode;
import com.googlecode.d2j.node.DexFileNode;
import com.googlecode.d2j.node.DexMethodNode;
import com.googlecode.d2j.node.TryCatchNode;
import com.googlecode.d2j.node.insn.ConstStmtNode;
import com.googlecode.d2j.node.insn.DexLabelStmtNode;
import com.googlecode.d2j.node.insn.DexStmtNode;
import com.googlecode.d2j.node.insn.FieldStmtNode;
import com.googlecode.d2j.node.insn.FillArrayDataStmtNode;
import com.googlecode.d2j.node.insn.FilledNewArrayStmtNode;
import com.googlecode.d2j.node.insn.JumpStmtNode;
import com.googlecode.d2j.node.insn.MethodPolymorphicStmtNode;
import com.googlecode.d2j.node.insn.MethodStmtNode;
import com.googlecode.d2j.node.insn.PackedSwitchStmtNode;
import com.googlecode.d2j.node.insn.SparseSwitchStmtNode;
import com.googlecode.d2j.node.insn.Stmt1RNode;
import com.googlecode.d2j.node.insn.Stmt2R1NNode;
import com.googlecode.d2j.node.insn.Stmt2RNode;
import com.googlecode.d2j.node.insn.Stmt3RNode;
import com.googlecode.d2j.node.insn.TypeStmtNode;
import com.googlecode.d2j.reader.Op;
import java.util.ArrayDeque;
import java.util.ArrayList;
import java.util.Arrays;
import java.util.Deque;
import java.util.HashMap;
import java.util.HashSet;
import java.util.IdentityHashMap;
import java.util.List;
import java.util.Map;
import java.util.Set;
import org.objectweb.asm.Label;
import org.objectweb.asm.MethodVisitor;
import org.objectweb.asm.Opcodes;
import org.objectweb.asm.Type;

/**
 * Translates one DEX method body straight into JVM bytecode, instruction by instruction.
 *
 * <p>dex2jar lifts DEX into an SSA IR, infers types, optimises, re-sorts and re-allocates
 * registers before writing bytecode, and nearly every conversion bug apk2win hit came from one of
 * those stages: allocations paired with the wrong constructor, wide values clobbered by a reused
 * slot, monitors read from the wrong local, a single method needing a gigabyte. This translator
 * does none of that. Its two ideas:
 *
 * <ul>
 *   <li><b>One JVM local per (register, kind).</b> A DEX register is untyped and may hold an int
 *       now and an object later; here {@code v3} as an int lives in one local and {@code v3} as an
 *       object in another, so the JVM verifier never sees a slot change type. A small dataflow
 *       pass tracks which kinds of each register currently hold its value; untyped constants are
 *       written to every kind they can be read as (0 is int, float and null at once).
 *   <li><b>Uninitialised objects stay in locals, exactly like DEX.</b> {@code new-instance v0, X}
 *       becomes {@code new X; astore}, the later {@code invoke-direct {v0}, X.<init>} becomes
 *       {@code aload; ...; invokespecial}. The JVM verifier allows uninitialised references in
 *       locals and initialises every copy at the invokespecial, which is precisely DEX semantics,
 *       so allocations and constructors are paired by construction rather than by heuristics.
 * </ul>
 *
 * <p>Anything it does not handle throws {@link Unsupported}, and the caller converts that method
 * with dex2jar instead.
 */
final class DirectTranslator {

    /** The method uses something this translator does not handle; fall back to dex2jar. */
    static final class Unsupported extends RuntimeException {
        Unsupported(String message) {
            super(message, null, false, false);
        }
    }

    /** What the translator needs to know about the app's own classes. */
    static final class Classes {
        final Map<String, String> superOf = new HashMap<>();
        /** Constructor descriptors each class declares, keyed like superOf. */
        final Map<String, Set<String>> constructors = new HashMap<>();

        Classes(DexFileNode file) {
            for (DexClassNode clz : file.clzs) {
                if (clz.superClass != null) superOf.put(clz.className, clz.superClass);
                if (clz.methods == null) continue;
                for (DexMethodNode method : clz.methods) {
                    if (method.method.getName().equals("<init>")) {
                        constructors.computeIfAbsent(clz.className, k -> new HashSet<>()).add(method.method.getDesc());
                    }
                }
            }
        }
    }

    // Kinds a register's value can currently be read as. A wide value is tracked on its low
    // register; the high register then holds nothing readable.
    private static final int I = 1, F = 2, J = 4, D = 8, L = 16;
    private static final int NARROW = I | F | L, WIDE = J | D;
    private static final int[] KINDS = {I, F, J, D, L};

    /** Object type of a null constant: assignable to anything. */
    private static final String NULL = "N";
    /** Prefix of an uninitialised reference: "U:this" or "U:<insn>:<desc>". */
    private static final String UNINIT = "U:";
    private static final String UNINIT_THIS = "U:this";

    /** Register state before one instruction. type[] is only meaningful where mask has L. */
    private static final class State {
        final int[] mask;
        final String[] type;
        /** When set, records every register the instruction writes (for liveness). */
        java.util.BitSet defs;

        State(int regs) {
            mask = new int[regs];
            type = new String[regs];
        }

        State(State other) {
            mask = other.mask.clone();
            type = other.type.clone();
        }

        /** Meets {@code in} into this state; true if anything changed. */
        boolean join(State in) {
            boolean changed = false;
            for (int r = 0; r < mask.length; r++) {
                int m = mask[r] & in.mask[r];
                String t = type[r];
                if ((m & L) != 0) {
                    String a = type[r], b = in.type[r];
                    if (a != null && a.equals(b)) {
                        t = a;
                    } else if (NULL.equals(a)) {
                        t = b;
                    } else if (NULL.equals(b)) {
                        t = a;
                    } else if ((a != null && a.startsWith(UNINIT)) || (b != null && b.startsWith(UNINIT))) {
                        // An uninitialised reference merged with anything else is unusable, in
                        // DEX and in the JVM alike.
                        m &= ~L;
                        t = null;
                    } else {
                        t = null;
                    }
                } else {
                    t = null;
                }
                if (m != mask[r] || !java.util.Objects.equals(t, type[r])) {
                    mask[r] = m;
                    type[r] = t;
                    changed = true;
                }
            }
            return changed;
        }

        private void killWideAround(int r) {
            if (r > 0 && (mask[r - 1] & WIDE) != 0) mask[r - 1] &= ~WIDE;
        }

        void setNarrow(int r, int kinds, String objType) {
            if (defs != null) defs.set(r);
            killWideAround(r);
            mask[r] = kinds;
            type[r] = (kinds & L) != 0 ? objType : null;
        }

        void setWide(int r, int kinds) {
            if (defs != null) {
                defs.set(r);
                defs.set(r + 1);
            }
            killWideAround(r);
            mask[r] = kinds;
            type[r] = null;
            if (r + 1 < mask.length) {
                mask[r + 1] = 0;
                type[r + 1] = null;
            }
        }
    }

    private final DexMethodNode node;
    private final Classes classes;
    private final String owner;
    private final boolean isStatic;
    private final boolean isConstructor;
    private final DexCodeNode code;
    private final int regs;
    /** Instructions without the label pseudo-instructions. */
    private final List<DexStmtNode> insns = new ArrayList<>();
    /** Index into {@link #insns} of the instruction each label precedes. */
    private final Map<DexLabel, Integer> labelIndex = new IdentityHashMap<>();
    private final Map<DexLabel, Label> asmLabels = new IdentityHashMap<>();
    private State[] states;
    /** Per instruction: (register, kind) pairs read later, as bits reg * 5 + kindIndex. */
    private java.util.BitSet[] liveOut;
    private java.util.BitSet recordedUses;
    private List<List<Integer>> handlersOf;
    /** Set once inference has reached its fixed point. */
    private boolean settled;
    /** Catch type at each handler entry (null: several, or catch-all). */
    private final Map<Integer, String> handlerTypes = new HashMap<>();
    private final Map<Integer, Integer> slots = new HashMap<>();
    private int nextSlot;
    private int maxStack = 4;
    private MethodVisitor mv;
    /** Exception range of each throwing instruction inside a try: start, and end before its first store. */
    private final Map<Integer, Label> throwStart = new HashMap<>();
    private final Map<Integer, Label> throwEnd = new HashMap<>();
    private Label pendingThrowEnd;

    private DirectTranslator(DexMethodNode node, Classes classes) {
        this.node = node;
        this.classes = classes;
        this.owner = node.method.getOwner();
        this.isStatic = (node.access & Opcodes.ACC_STATIC) != 0;
        this.isConstructor = node.method.getName().equals("<init>");
        this.code = node.codeNode;
        this.regs = code.totalRegister;
    }

    /** Writes the body of {@code node} into {@code out}. */
    static void translate(DexMethodNode node, org.objectweb.asm.tree.MethodNode out, Classes classes) {
        if (node.codeNode == null) throw new Unsupported("no code");
        new DirectTranslator(node, classes).run(out);
        renumberLocals(out, (Type.getArgumentsAndReturnSizes(node.method.getDesc()) >> 2)
                - ((node.access & Opcodes.ACC_STATIC) != 0 ? 1 : 0));
        // An instruction whose first act is a store gets an empty range; the JVM rejects those.
        out.tryCatchBlocks.removeIf(tcb -> {
            for (var insn = tcb.start.getNext(); insn != null && insn != tcb.end; insn = insn.getNext()) {
                if (insn.getOpcode() >= 0) return false;
            }
            return true;
        });
    }

    /**
     * Gives the most used register locals the lowest numbers. Locals 256 and up need a `wide`
     * prefix (4 bytes per load or store instead of 1-2), and a large method has hundreds of
     * (register, kind) locals; ordering by use keeps the hot ones short.
     */
    private static void renumberLocals(org.objectweb.asm.tree.MethodNode m, int paramSlots) {
        Map<Integer, Integer> uses = new HashMap<>();
        Map<Integer, Integer> size = new HashMap<>();
        for (var insn : m.instructions) {
            if (insn instanceof org.objectweb.asm.tree.VarInsnNode v && v.var >= paramSlots) {
                uses.merge(v.var, 1, Integer::sum);
                int op = v.getOpcode();
                boolean wide = op == Opcodes.LLOAD || op == Opcodes.DLOAD || op == Opcodes.LSTORE || op == Opcodes.DSTORE;
                size.put(v.var, wide ? 2 : 1);
            }
        }
        List<Integer> order = new ArrayList<>(uses.keySet());
        order.sort((a, b) -> uses.get(b) - uses.get(a));
        Map<Integer, Integer> renamed = new HashMap<>();
        int next = paramSlots;
        for (int old : order) {
            renamed.put(old, next);
            next += size.get(old);
        }
        for (var insn : m.instructions) {
            if (insn instanceof org.objectweb.asm.tree.VarInsnNode v && v.var >= paramSlots) {
                v.var = renamed.get(v.var);
            }
        }
        m.maxLocals = next;
    }

    private void run(MethodVisitor out) {
        for (DexStmtNode stmt : code.stmts) {
            if (stmt instanceof DexLabelStmtNode label) {
                labelIndex.put(label.label, insns.size());
            } else {
                insns.add(stmt);
            }
        }
        if (insns.isEmpty()) throw new Unsupported("empty body");
        String trace = System.getProperty("apk2win.directTrace");
        if (trace != null && (owner + "->" + node.method.getName()).contains(trace)) {
            try {
                infer();
            } finally {
                for (int i = 0; i < insns.size(); i++) {
                    StringBuilder line = new StringBuilder("#" + i + " " + insns.get(i).op + " |");
                    State st = states == null ? null : states[i];
                    if (st == null) {
                        line.append(" unreached");
                    } else {
                        for (int r = 0; r < regs; r++) {
                            if (st.mask[r] == 0) continue;
                            line.append(" v").append(r).append('=').append(st.mask[r]);
                            if ((st.mask[r] & L) != 0) line.append(':').append(st.type[r]);
                        }
                    }
                    System.err.println(line);
                }
            }
        } else {
            infer();
        }
        settled = true;
        liveness();
        mv = out;
        emit();
    }

    // ---------------------------------------------------------------- inference

    private int indexOf(DexLabel label) {
        Integer i = labelIndex.get(label);
        if (i == null) throw new Unsupported("unknown label");
        return i;
    }

    private State entryState() {
        State s = new State(regs);
        String[] params = node.method.getParameterTypes();
        int width = isStatic ? 0 : 1;
        for (String p : params) width += isWide(p) ? 2 : 1;
        int r = regs - width;
        if (r < 0) throw new Unsupported("parameters exceed registers");
        if (!isStatic) {
            String self = isConstructor && !owner.equals("Ljava/lang/Object;") ? UNINIT_THIS : owner;
            s.setNarrow(r++, L, self);
        }
        for (String p : params) {
            int kind = kindOf(p);
            if (isWide(p)) {
                s.setWide(r, kind);
                r += 2;
            } else {
                s.setNarrow(r++, kind, kind == L ? p : null);
            }
        }
        return s;
    }

    private void infer() {
        int n = insns.size();
        states = new State[n];
        states[0] = entryState();
        // Handlers per instruction, and the catch type each handler entry sees.
        handlersOf = new ArrayList<>();
        for (int i = 0; i < n; i++) handlersOf.add(new ArrayList<>());
        if (code.tryStmts != null) {
            for (TryCatchNode tc : code.tryStmts) {
                int start = indexOf(tc.start), end = indexOf(tc.end);
                for (int h = 0; h < tc.handler.length; h++) {
                    int target = indexOf(tc.handler[h]);
                    String type = tc.type[h] == null ? "Ljava/lang/Throwable;" : tc.type[h];
                    handlerTypes.merge(target, type, (a, b) -> a.equals(b) ? a : "Ljava/lang/Throwable;");
                    // Like ART: only an instruction that can throw carries its registers to the
                    // handler. A move-result inside the range must not (emit() keeps the JVM
                    // range off its store for the same reason).
                    for (int i = start; i < end; i++) {
                        if (insns.get(i).op.canThrow()) handlersOf.get(i).add(target);
                    }
                }
            }
        }
        Deque<Integer> work = new ArrayDeque<>();
        boolean[] queued = new boolean[n];
        work.add(0);
        queued[0] = true;
        while (!work.isEmpty()) {
            int i = work.poll();
            queued[i] = false;
            State pre = states[i];
            for (int h : handlersOf.get(i)) {
                if (flow(h, pre)) enqueue(work, queued, h);
            }
            State post = new State(pre);
            try {
                exec(i, post, false);
            } catch (Unsupported e) {
                // Not final: object types are refined as more paths arrive (a null constant
                // first, then the double[] it merges with), so an aget may only be decidable
                // later. Hold the successors back; liveness() and emit() re-run every reached
                // instruction on the settled state and report what still fails.
                continue;
            }
            for (int next : successors(i)) {
                if (flow(next, post)) enqueue(work, queued, next);
            }
        }
    }

    private static int bit(int reg, int kind) {
        return reg * 5 + Integer.numberOfTrailingZeros(kind);
    }

    /**
     * Backward liveness of every (register, kind). Constants and moves only write the kinds that
     * are read later: writing all of them would multiply locals and code, and ASM's frame
     * computation gives up on large methods with too many locals.
     */
    private void liveness() {
        int n = insns.size();
        java.util.BitSet[] uses = new java.util.BitSet[n];
        java.util.BitSet[] defs = new java.util.BitSet[n];
        for (int i = 0; i < n; i++) {
            if (states[i] == null) continue;
            State s = new State(states[i]);
            s.defs = new java.util.BitSet();
            recordedUses = new java.util.BitSet();
            DexStmtNode stmt = insns.get(i);
            if (isMove(stmt.op)) {
                // A move's reads depend on what is live after it; see moveUses.
                s.defs.set(((Stmt2RNode) stmt).a);
                if (isWideMove(stmt.op)) s.defs.set(((Stmt2RNode) stmt).a + 1);
            } else {
                exec(i, s, false);
            }
            uses[i] = recordedUses;
            java.util.BitSet killed = new java.util.BitSet();
            for (int r = s.defs.nextSetBit(0); r >= 0 && r < regs; r = s.defs.nextSetBit(r + 1)) {
                killed.set(r * 5, r * 5 + 5);
            }
            defs[i] = killed;
        }
        recordedUses = null;
        java.util.BitSet[] liveIn = new java.util.BitSet[n];
        liveOut = new java.util.BitSet[n];
        List<List<Integer>> preds = new ArrayList<>();
        for (int i = 0; i < n; i++) preds.add(new ArrayList<>());
        for (int i = 0; i < n; i++) {
            liveIn[i] = new java.util.BitSet();
            liveOut[i] = new java.util.BitSet();
            if (states[i] == null) continue;
            for (int next : successors(i)) preds.get(next).add(i);
            // A handler sees the registers as they were before the throwing instruction.
            for (int h : handlersOf.get(i)) preds.get(h).add(-1 - i);
        }
        Deque<Integer> work = new ArrayDeque<>();
        boolean[] queued = new boolean[n];
        for (int i = n - 1; i >= 0; i--) {
            if (states[i] != null) {
                work.add(i);
                queued[i] = true;
            }
        }
        while (!work.isEmpty()) {
            int i = work.poll();
            queued[i] = false;
            java.util.BitSet out = new java.util.BitSet();
            for (int next : successors(i)) out.or(liveIn[next]);
            liveOut[i] = out;
            java.util.BitSet in = (java.util.BitSet) out.clone();
            in.andNot(defs[i]);
            in.or(uses[i]);
            DexStmtNode stmt = insns.get(i);
            if (isMove(stmt.op)) in.or(moveUses((Stmt2RNode) stmt, states[i], out));
            for (int h : handlersOf.get(i)) in.or(liveIn[h]);
            if (!in.equals(liveIn[i])) {
                liveIn[i] = in;
                for (int p : preds.get(i)) {
                    int pred = p >= 0 ? p : -1 - p;
                    enqueue(work, queued, pred);
                }
            }
        }
    }

    private static boolean isMove(Op op) {
        return switch (op) {
            case MOVE, MOVE_FROM16, MOVE_16, MOVE_OBJECT, MOVE_OBJECT_FROM16, MOVE_OBJECT_16,
                    MOVE_WIDE, MOVE_WIDE_FROM16, MOVE_WIDE_16 -> true;
            default -> false;
        };
    }

    private static boolean isWideMove(Op op) {
        return op == Op.MOVE_WIDE || op == Op.MOVE_WIDE_FROM16 || op == Op.MOVE_WIDE_16;
    }

    /** The source kinds a move has to copy: those of its destination that are read later. */
    private java.util.BitSet moveUses(Stmt2RNode n, State pre, java.util.BitSet out) {
        java.util.BitSet used = new java.util.BitSet();
        int bits = pre.mask[n.b] & (isWideMove(n.op) ? WIDE : NARROW);
        for (int k : KINDS) {
            if ((bits & k) != 0 && out.get(bit(n.a, k))) used.set(bit(n.b, k));
        }
        return used;
    }

    /** True if (reg, kind) is read after instruction i before being overwritten. */
    private boolean liveAfter(int i, int reg, int kind) {
        return liveOut == null || liveOut[i].get(bit(reg, kind));
    }

    private static void enqueue(Deque<Integer> work, boolean[] queued, int i) {
        if (!queued[i]) {
            queued[i] = true;
            work.add(i);
        }
    }

    private boolean flow(int target, State in) {
        if (target >= states.length) throw new Unsupported("falls off the end");
        if (states[target] == null) {
            states[target] = new State(in);
            return true;
        }
        return states[target].join(in);
    }

    private List<Integer> successors(int i) {
        DexStmtNode stmt = insns.get(i);
        Op op = stmt.op;
        List<Integer> out = new ArrayList<>(2);
        if (stmt instanceof JumpStmtNode jump) {
            out.add(indexOf(jump.label));
            if (op.canContinue()) out.add(i + 1);
            return out;
        }
        if (stmt instanceof PackedSwitchStmtNode sw) {
            for (DexLabel l : sw.labels) out.add(indexOf(l));
        } else if (stmt instanceof SparseSwitchStmtNode sw) {
            for (DexLabel l : sw.labels) out.add(indexOf(l));
        }
        if (op.canContinue()) out.add(i + 1);
        return out;
    }

    // ---------------------------------------------------------------- emission

    private Label label(DexLabel l) {
        return asmLabels.computeIfAbsent(l, k -> new Label());
    }

    private boolean reachable(int i) {
        return i < states.length && states[i] != null;
    }

    private void emit() {
        // Exception table first: ASM wants try-catch blocks visited before their labels.
        //
        // The JVM range of a DEX try is not the DEX range. The JVM verifier checks a handler
        // against the locals after every store inside the range, while ART only merges the
        // registers as they are before each instruction that can throw. So each throwing
        // instruction gets its own range, ending before its first store (the store of an
        // invoke's result, say), and instructions that cannot throw get none.
        Map<Integer, Label> trampolines = new HashMap<>();
        if (code.tryStmts != null) {
            for (TryCatchNode tc : code.tryStmts) {
                int start = indexOf(tc.start), end = indexOf(tc.end);
                for (int i = start; i < end; i++) {
                    if (!reachable(i) || !insns.get(i).op.canThrow()) continue;
                    Label from = throwStart.computeIfAbsent(i, k -> new Label());
                    Label to = throwEnd.computeIfAbsent(i, k -> new Label());
                    for (int h = 0; h < tc.handler.length; h++) {
                        int target = indexOf(tc.handler[h]);
                        Label handler;
                        if (insns.get(target).op == Op.MOVE_EXCEPTION) {
                            handler = label(tc.handler[h]);
                        } else {
                            // A handler that ignores the exception: the JVM still pushes it, so
                            // pop it in a trampoline (the target may also be reached by jumps).
                            handler = trampolines.computeIfAbsent(target, k -> new Label());
                        }
                        String type = tc.type[h] == null ? null : internal(tc.type[h]);
                        mv.visitTryCatchBlock(from, to, handler, type);
                    }
                }
            }
        }
        // Parameters into their register locals.
        int jvmSlot = 0;
        String[] params = node.method.getParameterTypes();
        int width = isStatic ? 0 : 1;
        for (String p : params) width += isWide(p) ? 2 : 1;
        int r = regs - width;
        nextSlot = (isStatic ? 0 : 1);
        for (String p : params) nextSlot += isWide(p) ? 2 : 1;
        // In a constructor the parameter registers are the parameter locals themselves, as javac
        // does it: Robolectric splits a constructor at its super() call and keeps only what
        // follows, so copies made before that call would be lost (VerifyError, local not set).
        boolean inPlace = "<init>".equals(node.method.getName());
        if (!isStatic) {
            if (inPlace) {
                slots.put(r * 32 + L, 0);
                r++;
            } else {
                mv.visitVarInsn(Opcodes.ALOAD, 0);
                store(r++, L);
            }
            jvmSlot = 1;
        }
        for (String p : params) {
            int kind = kindOf(p);
            if (inPlace) {
                slots.put(r * 32 + kind, jvmSlot);
            } else {
                mv.visitVarInsn(loadOp(kind), jvmSlot);
                store(r, kind);
            }
            jvmSlot += isWide(p) ? 2 : 1;
            r += isWide(p) ? 2 : 1;
        }
        // The body, with labels where the DEX had them. Unreachable instructions are dropped.
        int i = 0;
        for (DexStmtNode stmt : code.stmts) {
            if (stmt instanceof DexLabelStmtNode l) {
                mv.visitLabel(label(l.label));
                continue;
            }
            if (reachable(i)) {
                State s = new State(states[i]);
                Label from = throwStart.get(i);
                if (from != null) mv.visitLabel(from);
                pendingThrowEnd = throwEnd.get(i);
                exec(i, s, true);
                closeThrowRange();
            }
            i++;
        }
        for (Map.Entry<Integer, Label> t : trampolines.entrySet()) {
            mv.visitLabel(t.getValue());
            mv.visitInsn(Opcodes.POP);
            mv.visitJumpInsn(Opcodes.GOTO, labelAt(t.getKey()));
        }
        mv.visitMaxs(maxStack, nextSlot);
    }

    /** The ASM label of the instruction at {@code index} (some DEX label preceding it). */
    private Label labelAt(int index) {
        for (Map.Entry<DexLabel, Integer> e : labelIndex.entrySet()) {
            if (e.getValue() == index) return label(e.getKey());
        }
        throw new Unsupported("no label at handler");
    }

    private int slot(int reg, int kind) {
        int key = reg * 32 + kind;
        Integer s = slots.get(key);
        if (s == null) {
            s = nextSlot;
            nextSlot += (kind & WIDE) != 0 ? 2 : 1;
            slots.put(key, s);
        }
        return s;
    }

    private void load(State s, int reg, int kind) {
        if (reg < 0 || reg >= regs || (s.mask[reg] & kind) == 0) {
            throw new Unsupported("v" + reg + " not readable as " + kindName(kind));
        }
        if (recordedUses != null) recordedUses.set(bit(reg, kind));
        if (mv != null) mv.visitVarInsn(loadOp(kind), slot(reg, kind));
    }

    private void store(int reg, int kind) {
        closeThrowRange();
        mv.visitVarInsn(storeOp(kind), slot(reg, kind));
    }

    /** Ends the current instruction's exception range, if it has one still open. */
    private void closeThrowRange() {
        if (pendingThrowEnd != null && mv != null) {
            mv.visitLabel(pendingThrowEnd);
            pendingThrowEnd = null;
        }
    }

    private void stack(int depth) {
        if (depth > maxStack) maxStack = depth;
    }

    // ---------------------------------------------------------------- instructions

    /**
     * Applies instruction {@code i} to {@code s} (the state before it, updated in place to the
     * state after it) and, when {@code emit} is set, writes its bytecode reading {@code s} as the
     * state before.
     */
    private void exec(int i, State s, boolean emit) {
        DexStmtNode stmt = insns.get(i);
        MethodVisitor saved = mv;
        if (!emit) mv = null;
        try {
            execInsn(i, stmt, s);
        } finally {
            mv = saved;
        }
    }

    private void execInsn(int i, DexStmtNode stmt, State s) {
        Op op = stmt.op;
        switch (op) {
            case NOP -> { }
            case MOVE, MOVE_FROM16, MOVE_16, MOVE_OBJECT, MOVE_OBJECT_FROM16, MOVE_OBJECT_16 -> {
                Stmt2RNode n = (Stmt2RNode) stmt;
                int bits = s.mask[n.b] & NARROW;
                if (bits == 0) throw new Unsupported("move of unreadable v" + n.b);
                String t = s.type[n.b];
                if (n.a != n.b && mv != null) {
                    for (int k : KINDS) {
                        if ((bits & k) == 0 || !liveAfter(i, n.a, k)) continue;
                        load(s, n.b, k);
                        store(n.a, k);
                    }
                }
                s.setNarrow(n.a, bits, t);
            }
            case MOVE_WIDE, MOVE_WIDE_FROM16, MOVE_WIDE_16 -> {
                Stmt2RNode n = (Stmt2RNode) stmt;
                int bits = s.mask[n.b] & WIDE;
                if (bits == 0) throw new Unsupported("move-wide of unreadable v" + n.b);
                if (n.a != n.b && mv != null) {
                    for (int k : KINDS) {
                        if ((bits & k) == 0 || !liveAfter(i, n.a, k)) continue;
                        load(s, n.b, k);
                        store(n.a, k);
                    }
                    stack(2);
                }
                s.setWide(n.a, bits);
            }
            case MOVE_RESULT, MOVE_RESULT_WIDE, MOVE_RESULT_OBJECT -> {
                // Stored by the invoke (or filled-new-array) right before it.
                if (i == 0 || !producesResult(insns.get(i - 1).op)) {
                    throw new Unsupported("move-result without a call");
                }
            }
            case MOVE_EXCEPTION -> {
                int a = ((Stmt1RNode) stmt).a;
                if (mv != null) store(a, L);
                s.setNarrow(a, L, handlerTypes.getOrDefault(i, "Ljava/lang/Throwable;"));
            }
            case RETURN_VOID -> {
                if (mv != null) mv.visitInsn(Opcodes.RETURN);
            }
            case RETURN, RETURN_WIDE, RETURN_OBJECT -> {
                int a = ((Stmt1RNode) stmt).a;
                String ret = node.method.getReturnType();
                int kind = kindOf(ret);
                if (kind == 0) throw new Unsupported("value return from void method");
                load(s, a, kind);
                if (mv != null) mv.visitInsn(returnOp(kind));
            }
            case CONST_4, CONST_16, CONST, CONST_HIGH16 -> {
                ConstStmtNode n = (ConstStmtNode) stmt;
                int v = ((Number) n.value).intValue();
                int bits = I | F | (v == 0 ? L : 0);
                if (mv != null) {
                    if (liveAfter(i, n.a, I)) {
                        pushInt(v);
                        store(n.a, I);
                    }
                    if (liveAfter(i, n.a, F)) {
                        mv.visitLdcInsn(Float.intBitsToFloat(v));
                        store(n.a, F);
                    }
                    if (v == 0 && liveAfter(i, n.a, L)) {
                        mv.visitInsn(Opcodes.ACONST_NULL);
                        store(n.a, L);
                    }
                }
                s.setNarrow(n.a, bits, v == 0 ? NULL : null);
            }
            case CONST_WIDE_16, CONST_WIDE_32, CONST_WIDE, CONST_WIDE_HIGH16 -> {
                ConstStmtNode n = (ConstStmtNode) stmt;
                long v = ((Number) n.value).longValue();
                if (mv != null) {
                    if (liveAfter(i, n.a, J)) {
                        mv.visitLdcInsn(v);
                        store(n.a, J);
                    }
                    if (liveAfter(i, n.a, D)) {
                        mv.visitLdcInsn(Double.longBitsToDouble(v));
                        store(n.a, D);
                    }
                    stack(2);
                }
                s.setWide(n.a, J | D);
            }
            case CONST_STRING, CONST_STRING_JUMBO -> {
                ConstStmtNode n = (ConstStmtNode) stmt;
                if (mv != null) {
                    mv.visitLdcInsn((String) n.value);
                    store(n.a, L);
                }
                s.setNarrow(n.a, L, "Ljava/lang/String;");
            }
            case CONST_CLASS -> {
                ConstStmtNode n = (ConstStmtNode) stmt;
                String desc = ((DexType) n.value).desc;
                if (mv != null) {
                    mv.visitLdcInsn(Type.getType(desc));
                    store(n.a, L);
                }
                s.setNarrow(n.a, L, "Ljava/lang/Class;");
            }
            case MONITOR_ENTER, MONITOR_EXIT -> {
                load(s, ((Stmt1RNode) stmt).a, L);
                if (mv != null) mv.visitInsn(op == Op.MONITOR_ENTER ? Opcodes.MONITORENTER : Opcodes.MONITOREXIT);
            }
            case CHECK_CAST -> {
                TypeStmtNode n = (TypeStmtNode) stmt;
                load(s, n.a, L);
                if (mv != null) {
                    mv.visitTypeInsn(Opcodes.CHECKCAST, internal(n.type));
                    store(n.a, L);
                }
                s.setNarrow(n.a, L, n.type);
            }
            case INSTANCE_OF -> {
                TypeStmtNode n = (TypeStmtNode) stmt;
                load(s, n.b, L);
                if (mv != null) {
                    mv.visitTypeInsn(Opcodes.INSTANCEOF, internal(n.type));
                    store(n.a, I);
                }
                s.setNarrow(n.a, I, null);
            }
            case ARRAY_LENGTH -> {
                Stmt2RNode n = (Stmt2RNode) stmt;
                load(s, n.b, L);
                if (mv != null) {
                    mv.visitInsn(Opcodes.ARRAYLENGTH);
                    store(n.a, I);
                }
                s.setNarrow(n.a, I, null);
            }
            case NEW_INSTANCE -> {
                TypeStmtNode n = (TypeStmtNode) stmt;
                if (mv != null) {
                    mv.visitTypeInsn(Opcodes.NEW, internal(n.type));
                    store(n.a, L);
                }
                s.setNarrow(n.a, L, UNINIT + i + ":" + n.type);
            }
            case NEW_ARRAY -> {
                TypeStmtNode n = (TypeStmtNode) stmt;
                load(s, n.b, I);
                if (mv != null) {
                    newArray(n.type);
                    store(n.a, L);
                }
                s.setNarrow(n.a, L, n.type);
            }
            case FILLED_NEW_ARRAY, FILLED_NEW_ARRAY_RANGE -> {
                FilledNewArrayStmtNode n = (FilledNewArrayStmtNode) stmt;
                String component = n.type.substring(1);
                int kind = kindOf(component);
                if ((kind & WIDE) != 0) throw new Unsupported("wide filled-new-array");
                if (mv != null) pushInt(n.args.length);
                if (mv != null) newArray(n.type);
                for (int k = 0; k < n.args.length; k++) {
                    if (mv != null) {
                        mv.visitInsn(Opcodes.DUP);
                        pushInt(k);
                    }
                    load(s, n.args[k], kind);
                    if (mv != null) mv.visitInsn(arrayStoreOp(component));
                }
                stack(4);
                result(i, s, n.type);
            }
            case FILL_ARRAY_DATA -> fillArrayData((FillArrayDataStmtNode) stmt, s);
            case THROW -> {
                load(s, ((Stmt1RNode) stmt).a, L);
                if (mv != null) mv.visitInsn(Opcodes.ATHROW);
            }
            case GOTO, GOTO_16, GOTO_32 -> {
                if (mv != null) mv.visitJumpInsn(Opcodes.GOTO, label(((JumpStmtNode) stmt).label));
            }
            case PACKED_SWITCH -> {
                PackedSwitchStmtNode n = (PackedSwitchStmtNode) stmt;
                load(s, n.a, I);
                if (mv != null) {
                    if (n.labels.length == 0) {
                        mv.visitInsn(Opcodes.POP);
                    } else {
                        Label dflt = new Label();
                        Label[] targets = new Label[n.labels.length];
                        for (int k = 0; k < targets.length; k++) targets[k] = label(n.labels[k]);
                        mv.visitTableSwitchInsn(n.firstCase, n.firstCase + targets.length - 1, dflt, targets);
                        mv.visitLabel(dflt);
                    }
                }
            }
            case SPARSE_SWITCH -> {
                SparseSwitchStmtNode n = (SparseSwitchStmtNode) stmt;
                load(s, n.a, I);
                if (mv != null) {
                    if (n.labels.length == 0) {
                        mv.visitInsn(Opcodes.POP);
                    } else {
                        Integer[] order = new Integer[n.cases.length];
                        for (int k = 0; k < order.length; k++) order[k] = k;
                        Arrays.sort(order, (x, y) -> Integer.compare(n.cases[x], n.cases[y]));
                        int[] keys = new int[order.length];
                        Label[] targets = new Label[order.length];
                        for (int k = 0; k < order.length; k++) {
                            keys[k] = n.cases[order[k]];
                            targets[k] = label(n.labels[order[k]]);
                        }
                        Label dflt = new Label();
                        mv.visitLookupSwitchInsn(dflt, keys, targets);
                        mv.visitLabel(dflt);
                    }
                }
            }
            case CMPL_FLOAT, CMPG_FLOAT, CMPL_DOUBLE, CMPG_DOUBLE, CMP_LONG -> {
                Stmt3RNode n = (Stmt3RNode) stmt;
                int kind = switch (op) {
                    case CMPL_FLOAT, CMPG_FLOAT -> F;
                    case CMP_LONG -> J;
                    default -> D;
                };
                load(s, n.b, kind);
                load(s, n.c, kind);
                if (mv != null) {
                    mv.visitInsn(switch (op) {
                        case CMPL_FLOAT -> Opcodes.FCMPL;
                        case CMPG_FLOAT -> Opcodes.FCMPG;
                        case CMPL_DOUBLE -> Opcodes.DCMPL;
                        case CMPG_DOUBLE -> Opcodes.DCMPG;
                        default -> Opcodes.LCMP;
                    });
                    store(n.a, I);
                }
                stack(4);
                s.setNarrow(n.a, I, null);
            }
            case IF_EQ, IF_NE, IF_LT, IF_GE, IF_GT, IF_LE -> {
                JumpStmtNode n = (JumpStmtNode) stmt;
                boolean objects = (op == Op.IF_EQ || op == Op.IF_NE)
                        && (s.mask[n.a] & L) != 0 && (s.mask[n.b] & L) != 0
                        && ((s.mask[n.a] & I) == 0 || (s.mask[n.b] & I) == 0);
                int kind = objects ? L : I;
                load(s, n.a, kind);
                load(s, n.b, kind);
                if (mv != null) {
                    int opcode = objects
                            ? (op == Op.IF_EQ ? Opcodes.IF_ACMPEQ : Opcodes.IF_ACMPNE)
                            : switch (op) {
                                case IF_EQ -> Opcodes.IF_ICMPEQ;
                                case IF_NE -> Opcodes.IF_ICMPNE;
                                case IF_LT -> Opcodes.IF_ICMPLT;
                                case IF_GE -> Opcodes.IF_ICMPGE;
                                case IF_GT -> Opcodes.IF_ICMPGT;
                                default -> Opcodes.IF_ICMPLE;
                            };
                    mv.visitJumpInsn(opcode, label(n.label));
                }
            }
            case IF_EQZ, IF_NEZ, IF_LTZ, IF_GEZ, IF_GTZ, IF_LEZ -> {
                JumpStmtNode n = (JumpStmtNode) stmt;
                boolean object = (op == Op.IF_EQZ || op == Op.IF_NEZ)
                        && (s.mask[n.a] & I) == 0 && (s.mask[n.a] & L) != 0;
                load(s, n.a, object ? L : I);
                if (mv != null) {
                    int opcode = object
                            ? (op == Op.IF_EQZ ? Opcodes.IFNULL : Opcodes.IFNONNULL)
                            : switch (op) {
                                case IF_EQZ -> Opcodes.IFEQ;
                                case IF_NEZ -> Opcodes.IFNE;
                                case IF_LTZ -> Opcodes.IFLT;
                                case IF_GEZ -> Opcodes.IFGE;
                                case IF_GTZ -> Opcodes.IFGT;
                                default -> Opcodes.IFLE;
                            };
                    mv.visitJumpInsn(opcode, label(n.label));
                }
            }
            case AGET, AGET_WIDE, AGET_OBJECT, AGET_BOOLEAN, AGET_BYTE, AGET_CHAR, AGET_SHORT -> {
                Stmt3RNode n = (Stmt3RNode) stmt;
                String array = arrayType(s, n.b);
                String component = switch (op) {
                    case AGET -> "[F".equals(array) ? "F" : "I";
                    case AGET_WIDE -> "[D".equals(array) ? "D" : "J";
                    // From a null constant the result is unknown (the read throws anyway).
                    case AGET_OBJECT -> array != null && !NULL.equals(s.type[n.b]) ? array.substring(1) : null;
                    case AGET_BOOLEAN -> "Z";
                    case AGET_BYTE -> "B";
                    case AGET_CHAR -> "C";
                    default -> "S";
                };
                if ((op == Op.AGET || op == Op.AGET_WIDE) && array == null) {
                    throw new Unsupported("aget from array of unknown type");
                }
                int kind = op == Op.AGET_OBJECT ? L : kindOf(component);
                load(s, n.b, L);
                load(s, n.c, I);
                if (mv != null) {
                    mv.visitInsn(op == Op.AGET_OBJECT ? Opcodes.AALOAD : arrayLoadOp(component));
                    store(n.a, kind);
                }
                stack(2);
                if ((kind & WIDE) != 0) {
                    s.setWide(n.a, kind);
                } else {
                    s.setNarrow(n.a, kind, component);
                }
            }
            case APUT, APUT_WIDE, APUT_OBJECT, APUT_BOOLEAN, APUT_BYTE, APUT_CHAR, APUT_SHORT -> {
                Stmt3RNode n = (Stmt3RNode) stmt;
                String array = arrayType(s, n.b);
                if ((op == Op.APUT || op == Op.APUT_WIDE) && array == null) {
                    throw new Unsupported("aput into array of unknown type");
                }
                String component = switch (op) {
                    case APUT -> "[F".equals(array) ? "F" : "I";
                    case APUT_WIDE -> "[D".equals(array) ? "D" : "J";
                    case APUT_OBJECT -> "Ljava/lang/Object;";
                    case APUT_BOOLEAN -> "Z";
                    case APUT_BYTE -> "B";
                    case APUT_CHAR -> "C";
                    default -> "S";
                };
                load(s, n.b, L);
                load(s, n.c, I);
                load(s, n.a, kindOf(component));
                if (mv != null) mv.visitInsn(arrayStoreOp(component));
                stack(4);
            }
            case IGET, IGET_WIDE, IGET_OBJECT, IGET_BOOLEAN, IGET_BYTE, IGET_CHAR, IGET_SHORT -> {
                FieldStmtNode n = (FieldStmtNode) stmt;
                Field f = n.field;
                load(s, n.b, L);
                if (mv != null) {
                    mv.visitFieldInsn(Opcodes.GETFIELD, internal(f.getOwner()), f.getName(), f.getType());
                }
                stack(2);
                writeValue(s, n.a, f.getType());
            }
            case IPUT, IPUT_WIDE, IPUT_OBJECT, IPUT_BOOLEAN, IPUT_BYTE, IPUT_CHAR, IPUT_SHORT -> {
                FieldStmtNode n = (FieldStmtNode) stmt;
                Field f = n.field;
                load(s, n.b, L);
                load(s, n.a, kindOf(f.getType()));
                if (mv != null) {
                    mv.visitFieldInsn(Opcodes.PUTFIELD, internal(f.getOwner()), f.getName(), f.getType());
                }
                stack(3);
            }
            case SGET, SGET_WIDE, SGET_OBJECT, SGET_BOOLEAN, SGET_BYTE, SGET_CHAR, SGET_SHORT -> {
                FieldStmtNode n = (FieldStmtNode) stmt;
                Field f = n.field;
                if (mv != null) {
                    mv.visitFieldInsn(Opcodes.GETSTATIC, internal(f.getOwner()), f.getName(), f.getType());
                }
                stack(2);
                writeValue(s, n.a, f.getType());
            }
            case SPUT, SPUT_WIDE, SPUT_OBJECT, SPUT_BOOLEAN, SPUT_BYTE, SPUT_CHAR, SPUT_SHORT -> {
                FieldStmtNode n = (FieldStmtNode) stmt;
                Field f = n.field;
                load(s, n.a, kindOf(f.getType()));
                if (mv != null) {
                    mv.visitFieldInsn(Opcodes.PUTSTATIC, internal(f.getOwner()), f.getName(), f.getType());
                }
                stack(2);
            }
            case INVOKE_VIRTUAL, INVOKE_SUPER, INVOKE_DIRECT, INVOKE_STATIC, INVOKE_INTERFACE,
                    INVOKE_VIRTUAL_RANGE, INVOKE_SUPER_RANGE, INVOKE_DIRECT_RANGE, INVOKE_STATIC_RANGE,
                    INVOKE_INTERFACE_RANGE -> invoke(i, (MethodStmtNode) stmt, s);
            case INVOKE_POLYMORPHIC, INVOKE_POLYMORPHIC_RANGE -> {
                MethodPolymorphicStmtNode n = (MethodPolymorphicStmtNode) stmt;
                String desc = n.proto.getDesc();
                int[] args = n.args;
                load(s, args[0], L);
                int depth = 1 + loadArgs(s, args, 1, n.proto.getParameterTypes());
                if (mv != null) {
                    mv.visitMethodInsn(Opcodes.INVOKEVIRTUAL, internal(n.method.getOwner()),
                            n.method.getName(), desc, false);
                }
                stack(depth + 2);
                result(i, s, n.proto.getReturnType());
            }
            case NEG_INT, NOT_INT, NEG_LONG, NOT_LONG, NEG_FLOAT, NEG_DOUBLE,
                    INT_TO_LONG, INT_TO_FLOAT, INT_TO_DOUBLE, LONG_TO_INT, LONG_TO_FLOAT,
                    LONG_TO_DOUBLE, FLOAT_TO_INT, FLOAT_TO_LONG, FLOAT_TO_DOUBLE, DOUBLE_TO_INT,
                    DOUBLE_TO_LONG, DOUBLE_TO_FLOAT, INT_TO_BYTE, INT_TO_CHAR, INT_TO_SHORT -> unary((Stmt2RNode) stmt, s);
            case ADD_INT, SUB_INT, MUL_INT, DIV_INT, REM_INT, AND_INT, OR_INT, XOR_INT, SHL_INT,
                    SHR_INT, USHR_INT, ADD_LONG, SUB_LONG, MUL_LONG, DIV_LONG, REM_LONG, AND_LONG,
                    OR_LONG, XOR_LONG, SHL_LONG, SHR_LONG, USHR_LONG, ADD_FLOAT, SUB_FLOAT,
                    MUL_FLOAT, DIV_FLOAT, REM_FLOAT, ADD_DOUBLE, SUB_DOUBLE, MUL_DOUBLE,
                    DIV_DOUBLE, REM_DOUBLE -> {
                Stmt3RNode n = (Stmt3RNode) stmt;
                binary(op, n.a, n.b, n.c, s);
            }
            case ADD_INT_2ADDR, SUB_INT_2ADDR, MUL_INT_2ADDR, DIV_INT_2ADDR, REM_INT_2ADDR,
                    AND_INT_2ADDR, OR_INT_2ADDR, XOR_INT_2ADDR, SHL_INT_2ADDR, SHR_INT_2ADDR,
                    USHR_INT_2ADDR, ADD_LONG_2ADDR, SUB_LONG_2ADDR, MUL_LONG_2ADDR,
                    DIV_LONG_2ADDR, REM_LONG_2ADDR, AND_LONG_2ADDR, OR_LONG_2ADDR,
                    XOR_LONG_2ADDR, SHL_LONG_2ADDR, SHR_LONG_2ADDR, USHR_LONG_2ADDR,
                    ADD_FLOAT_2ADDR, SUB_FLOAT_2ADDR, MUL_FLOAT_2ADDR, DIV_FLOAT_2ADDR,
                    REM_FLOAT_2ADDR, ADD_DOUBLE_2ADDR, SUB_DOUBLE_2ADDR, MUL_DOUBLE_2ADDR,
                    DIV_DOUBLE_2ADDR, REM_DOUBLE_2ADDR -> {
                Stmt2RNode n = (Stmt2RNode) stmt;
                binary(Op.valueOf(op.name().replace("_2ADDR", "")), n.a, n.a, n.b, s);
            }
            case ADD_INT_LIT16, RSUB_INT, MUL_INT_LIT16, DIV_INT_LIT16, REM_INT_LIT16,
                    AND_INT_LIT16, OR_INT_LIT16, XOR_INT_LIT16, ADD_INT_LIT8, RSUB_INT_LIT8,
                    MUL_INT_LIT8, DIV_INT_LIT8, REM_INT_LIT8, AND_INT_LIT8, OR_INT_LIT8,
                    XOR_INT_LIT8, SHL_INT_LIT8, SHR_INT_LIT8, USHR_INT_LIT8 -> literal(op, (Stmt2R1NNode) stmt, s);
            default -> throw new Unsupported("opcode " + op);
        }
    }

    private static boolean producesResult(Op op) {
        return op.name().startsWith("INVOKE_") || op == Op.FILLED_NEW_ARRAY || op == Op.FILLED_NEW_ARRAY_RANGE;
    }

    /** The register a following move-result writes, or -1. */
    private int resultRegister(int i) {
        if (i + 1 >= insns.size()) return -1;
        DexStmtNode next = insns.get(i + 1);
        return switch (next.op) {
            case MOVE_RESULT, MOVE_RESULT_WIDE, MOVE_RESULT_OBJECT -> ((Stmt1RNode) next).a;
            default -> -1;
        };
    }

    /** Stores (or pops) the value a call left on the stack, for the move-result after it. */
    private void result(int i, State s, String type) {
        int kind = kindOf(type);
        if (kind == 0) return;
        int dst = resultRegister(i);
        if (dst < 0) {
            if (mv != null) mv.visitInsn((kind & WIDE) != 0 ? Opcodes.POP2 : Opcodes.POP);
            return;
        }
        if (mv != null) store(dst, kind);
        if ((kind & WIDE) != 0) {
            s.setWide(dst, kind);
        } else {
            s.setNarrow(dst, kind, type);
        }
    }

    private void writeValue(State s, int reg, String type) {
        int kind = kindOf(type);
        if (mv != null) store(reg, kind);
        if ((kind & WIDE) != 0) {
            s.setWide(reg, kind);
        } else {
            s.setNarrow(reg, kind, type);
        }
    }

    /**
     * Extra trailing parameter of a constructor that only forwards to the superclass. The
     * converter synthesises those (see {@code DexConverter}); a null is passed for it.
     */
    static final String BYPASS_MARKER = "Ljava/lang/Void;";

    static String withBypassMarker(String desc) {
        int close = desc.lastIndexOf(')');
        return desc.substring(0, close) + BYPASS_MARKER + desc.substring(close);
    }

    private int loadArgs(State s, int[] args, int from, String[] params) {
        int cursor = from;
        int depth = 0;
        for (String p : params) {
            if (cursor >= args.length) throw new Unsupported("argument count mismatch");
            int kind = kindOf(p);
            load(s, args[cursor], kind);
            boolean wide = isWide(p);
            cursor += wide ? 2 : 1;
            depth += wide ? 2 : 1;
        }
        if (cursor != args.length) throw new Unsupported("argument count mismatch");
        return depth;
    }

    private void invoke(int i, MethodStmtNode n, State s) {
        Method m = n.method;
        Op op = n.op;
        boolean isStaticCall = op == Op.INVOKE_STATIC || op == Op.INVOKE_STATIC_RANGE;
        String callOwner = m.getOwner();
        String initialised = null;
        String uninit = null;
        String bypassDesc = null;
        int depth = 0;
        if (!isStaticCall) {
            if (n.args.length == 0) throw new Unsupported("call without receiver");
            int receiver = n.args[0];
            boolean init = m.getName().equals("<init>")
                    && (op == Op.INVOKE_DIRECT || op == Op.INVOKE_DIRECT_RANGE);
            if (init) {
                if ((s.mask[receiver] & L) == 0) throw new Unsupported("<init> on unreadable v" + receiver);
                String t = s.type[receiver];
                if (UNINIT_THIS.equals(t)) {
                    // d8 folds a chain of empty constructors and calls a grandparent directly;
                    // the JVM only accepts this class or its direct superclass.
                    String sup = classes.superOf.get(owner);
                    if (!callOwner.equals(owner) && sup != null && !callOwner.equals(sup)) callOwner = sup;
                    uninit = t;
                    initialised = owner;
                } else if (t != null && t.startsWith(UNINIT)) {
                    // `new X` followed by Ancestor.<init>: same folding, seen from the caller. The
                    // JVM wants X.<init>; the converter synthesises it if X lacks one.
                    String allocated = t.substring(t.indexOf(':', UNINIT.length()) + 1);
                    // R8 may also have inlined X's own constructor here, leaving only the
                    // ancestor's. If X declares a constructor of the same shape it has a body of
                    // its own (androidx.compose.ui.node.o3() fills fields that Breezy Weather's
                    // NavDestination needs null), so call a forwarding one that skips it.
                    if (!callOwner.equals(allocated)
                            && classes.constructors.getOrDefault(allocated, Set.of()).contains(m.getDesc())) {
                        bypassDesc = withBypassMarker(m.getDesc());
                    }
                    callOwner = allocated;
                    uninit = t;
                    initialised = allocated;
                } else if (t == null || !t.startsWith(UNINIT)) {
                    // Calling <init> on an initialised object (the method's own `this` after
                    // super(), say) is a plain invokespecial; DEX rejects it, so it never comes.
                    throw new Unsupported("<init> on an initialised value");
                }
            }
            load(s, receiver, L);
            depth = 1;
        }
        depth += loadArgs(s, n.args, isStaticCall ? 0 : 1, m.getParameterTypes());
        if (mv != null) {
            int opcode;
            boolean itf = false;
            switch (op) {
                case INVOKE_VIRTUAL, INVOKE_VIRTUAL_RANGE -> opcode = Opcodes.INVOKEVIRTUAL;
                case INVOKE_SUPER, INVOKE_SUPER_RANGE, INVOKE_DIRECT, INVOKE_DIRECT_RANGE -> opcode = Opcodes.INVOKESPECIAL;
                case INVOKE_STATIC, INVOKE_STATIC_RANGE -> opcode = Opcodes.INVOKESTATIC;
                default -> {
                    opcode = Opcodes.INVOKEINTERFACE;
                    itf = true;
                }
            }
            // Interface-ness of static/special targets is settled by the converter afterwards,
            // with the whole class hierarchy at hand (fixInterfaceCallSites).
            if (bypassDesc != null) mv.visitInsn(Opcodes.ACONST_NULL);
            mv.visitMethodInsn(opcode, internal(callOwner), m.getName(),
                    bypassDesc != null ? bypassDesc : m.getDesc(), itf);
        }
        stack(depth + 3);
        if (uninit != null) {
            for (int r = 0; r < regs; r++) {
                if ((s.mask[r] & L) != 0 && uninit.equals(s.type[r])) s.type[r] = initialised;
            }
        }
        result(i, s, m.getReturnType());
    }

    private void unary(Stmt2RNode n, State s) {
        int from, to;
        int[] opcodes;
        switch (n.op) {
            case NEG_INT -> { from = I; to = I; opcodes = new int[] {Opcodes.INEG}; }
            case NOT_INT -> { from = I; to = I; opcodes = new int[] {Opcodes.ICONST_M1, Opcodes.IXOR}; }
            case NEG_LONG -> { from = J; to = J; opcodes = new int[] {Opcodes.LNEG}; }
            case NOT_LONG -> { from = J; to = J; opcodes = null; }
            case NEG_FLOAT -> { from = F; to = F; opcodes = new int[] {Opcodes.FNEG}; }
            case NEG_DOUBLE -> { from = D; to = D; opcodes = new int[] {Opcodes.DNEG}; }
            case INT_TO_LONG -> { from = I; to = J; opcodes = new int[] {Opcodes.I2L}; }
            case INT_TO_FLOAT -> { from = I; to = F; opcodes = new int[] {Opcodes.I2F}; }
            case INT_TO_DOUBLE -> { from = I; to = D; opcodes = new int[] {Opcodes.I2D}; }
            case LONG_TO_INT -> { from = J; to = I; opcodes = new int[] {Opcodes.L2I}; }
            case LONG_TO_FLOAT -> { from = J; to = F; opcodes = new int[] {Opcodes.L2F}; }
            case LONG_TO_DOUBLE -> { from = J; to = D; opcodes = new int[] {Opcodes.L2D}; }
            case FLOAT_TO_INT -> { from = F; to = I; opcodes = new int[] {Opcodes.F2I}; }
            case FLOAT_TO_LONG -> { from = F; to = J; opcodes = new int[] {Opcodes.F2L}; }
            case FLOAT_TO_DOUBLE -> { from = F; to = D; opcodes = new int[] {Opcodes.F2D}; }
            case DOUBLE_TO_INT -> { from = D; to = I; opcodes = new int[] {Opcodes.D2I}; }
            case DOUBLE_TO_LONG -> { from = D; to = J; opcodes = new int[] {Opcodes.D2L}; }
            case DOUBLE_TO_FLOAT -> { from = D; to = F; opcodes = new int[] {Opcodes.D2F}; }
            case INT_TO_BYTE -> { from = I; to = I; opcodes = new int[] {Opcodes.I2B}; }
            case INT_TO_CHAR -> { from = I; to = I; opcodes = new int[] {Opcodes.I2C}; }
            default -> { from = I; to = I; opcodes = new int[] {Opcodes.I2S}; }
        }
        load(s, n.b, from);
        if (mv != null) {
            if (opcodes == null) {
                mv.visitLdcInsn(-1L);
                mv.visitInsn(Opcodes.LXOR);
            } else {
                for (int o : opcodes) mv.visitInsn(o);
            }
            store(n.a, to);
        }
        stack(4);
        if ((to & WIDE) != 0) {
            s.setWide(n.a, to);
        } else {
            s.setNarrow(n.a, to, null);
        }
    }

    private void binary(Op op, int dst, int left, int right, State s) {
        String name = op.name();
        int kind = name.endsWith("_INT") ? I : name.endsWith("_LONG") ? J : name.endsWith("_FLOAT") ? F : D;
        boolean shift = name.startsWith("SHL_") || name.startsWith("SHR_") || name.startsWith("USHR_");
        load(s, left, kind);
        load(s, right, shift ? I : kind);
        if (mv != null) {
            String base = name.substring(0, name.indexOf('_'));
            int intOp = switch (base) {
                case "ADD" -> Opcodes.IADD;
                case "SUB" -> Opcodes.ISUB;
                case "MUL" -> Opcodes.IMUL;
                case "DIV" -> Opcodes.IDIV;
                case "REM" -> Opcodes.IREM;
                case "AND" -> Opcodes.IAND;
                case "OR" -> Opcodes.IOR;
                case "XOR" -> Opcodes.IXOR;
                case "SHL" -> Opcodes.ISHL;
                case "SHR" -> Opcodes.ISHR;
                default -> Opcodes.IUSHR;
            };
            mv.visitInsn(Type.getType(kindDesc(kind)).getOpcode(intOp));
            store(dst, kind);
        }
        stack(4);
        if ((kind & WIDE) != 0) {
            s.setWide(dst, kind);
        } else {
            s.setNarrow(dst, kind, null);
        }
    }

    private void literal(Op op, Stmt2R1NNode n, State s) {
        boolean reverse = op == Op.RSUB_INT || op == Op.RSUB_INT_LIT8;
        if (reverse && mv != null) pushInt(n.content);
        load(s, n.srcReg, I);
        if (mv != null) {
            if (!reverse) pushInt(n.content);
            String base = op.name().substring(0, op.name().indexOf('_'));
            mv.visitInsn(switch (base) {
                case "ADD" -> Opcodes.IADD;
                case "RSUB" -> Opcodes.ISUB;
                case "MUL" -> Opcodes.IMUL;
                case "DIV" -> Opcodes.IDIV;
                case "REM" -> Opcodes.IREM;
                case "AND" -> Opcodes.IAND;
                case "OR" -> Opcodes.IOR;
                case "XOR" -> Opcodes.IXOR;
                case "SHL" -> Opcodes.ISHL;
                case "SHR" -> Opcodes.ISHR;
                default -> Opcodes.IUSHR;
            });
            store(n.distReg, I);
        }
        stack(2);
        s.setNarrow(n.distReg, I, null);
    }

    private void fillArrayData(FillArrayDataStmtNode n, State s) {
        String array = arrayType(s, n.ra);
        if (array == null || array.length() != 2) throw new Unsupported("fill-array-data into unknown array");
        char component = array.charAt(1);
        Object data = n.array;
        int length = java.lang.reflect.Array.getLength(data);
        if (length > 64 && component == 'Z') throw new Unsupported("large boolean fill-array-data");
        load(s, n.ra, L);
        if (mv == null) return;
        mv.visitInsn(Opcodes.POP);
        if (length > 64) {
            bulkFill(n.ra, component, data, length);
            return;
        }
        int storeOp = arrayStoreOp(String.valueOf(component));
        for (int k = 0; k < length; k++) {
            long raw = ((Number) java.lang.reflect.Array.get(data, k)).longValue();
            mv.visitVarInsn(Opcodes.ALOAD, slot(n.ra, L));
            pushInt(k);
            switch (component) {
                case 'J' -> mv.visitLdcInsn(raw);
                case 'D' -> mv.visitLdcInsn(Double.longBitsToDouble(raw));
                case 'F' -> mv.visitLdcInsn(Float.intBitsToFloat((int) raw));
                case 'C' -> pushInt((int) (raw & 0xFFFF));
                default -> pushInt((int) raw);
            }
            mv.visitInsn(storeOp);
        }
        stack(5);
    }

    /**
     * Fills a large primitive array from string constants instead of one store per element
     * (a 2787-entry table would otherwise be ~25 KB of code). Each chunk is the little-endian
     * bytes as a Latin-1 string, turned back into the array through java.nio views.
     */
    private void bulkFill(int arrayReg, char component, Object data, int length) {
        int width = switch (component) {
            case 'B' -> 1;
            case 'C', 'S' -> 2;
            case 'I', 'F' -> 4;
            default -> 8;
        };
        // 16000 bytes stay under the 65535-byte class-file limit for a string, even where every
        // character needs two bytes in modified UTF-8.
        int perChunk = 16000 / width;
        String buffer = switch (component) {
            case 'C' -> "java/nio/CharBuffer";
            case 'S' -> "java/nio/ShortBuffer";
            case 'I' -> "java/nio/IntBuffer";
            case 'F' -> "java/nio/FloatBuffer";
            case 'J' -> "java/nio/LongBuffer";
            default -> "java/nio/DoubleBuffer";
        };
        String view = "as" + buffer.substring(buffer.lastIndexOf('/') + 1);
        for (int off = 0; off < length; off += perChunk) {
            int count = Math.min(perChunk, length - off);
            char[] chars = new char[count * width];
            for (int k = 0; k < count; k++) {
                long raw = ((Number) java.lang.reflect.Array.get(data, off + k)).longValue();
                for (int b = 0; b < width; b++) chars[k * width + b] = (char) ((raw >>> (8 * b)) & 0xFF);
            }
            mv.visitLdcInsn(new String(chars));
            mv.visitFieldInsn(Opcodes.GETSTATIC, "java/nio/charset/StandardCharsets", "ISO_8859_1",
                    "Ljava/nio/charset/Charset;");
            mv.visitMethodInsn(Opcodes.INVOKEVIRTUAL, "java/lang/String", "getBytes",
                    "(Ljava/nio/charset/Charset;)[B", false);
            if (component == 'B') {
                pushInt(0);
                mv.visitVarInsn(Opcodes.ALOAD, slot(arrayReg, L));
                pushInt(off);
                pushInt(count);
                mv.visitMethodInsn(Opcodes.INVOKESTATIC, "java/lang/System", "arraycopy",
                        "(Ljava/lang/Object;ILjava/lang/Object;II)V", false);
            } else {
                mv.visitMethodInsn(Opcodes.INVOKESTATIC, "java/nio/ByteBuffer", "wrap",
                        "([B)Ljava/nio/ByteBuffer;", false);
                mv.visitFieldInsn(Opcodes.GETSTATIC, "java/nio/ByteOrder", "LITTLE_ENDIAN", "Ljava/nio/ByteOrder;");
                mv.visitMethodInsn(Opcodes.INVOKEVIRTUAL, "java/nio/ByteBuffer", "order",
                        "(Ljava/nio/ByteOrder;)Ljava/nio/ByteBuffer;", false);
                mv.visitMethodInsn(Opcodes.INVOKEVIRTUAL, "java/nio/ByteBuffer", view, "()L" + buffer + ";", false);
                mv.visitVarInsn(Opcodes.ALOAD, slot(arrayReg, L));
                pushInt(off);
                pushInt(count);
                mv.visitMethodInsn(Opcodes.INVOKEVIRTUAL, buffer, "get",
                        "([" + component + "II)L" + buffer + ";", false);
                mv.visitInsn(Opcodes.POP);
            }
        }
        stack(6);
    }

    // ---------------------------------------------------------------- helpers

    /**
     * The known array type of an object register, or null. A register that is only ever a null
     * constant reads as int[] (any choice is fine: the access throws), but only once inference
     * has settled -- before that the null may still meet the real array (a double[] built on
     * another path), and deciding early would write the wrong kind.
     */
    private String arrayType(State s, int reg) {
        if ((s.mask[reg] & L) == 0) return null;
        String t = s.type[reg];
        if (NULL.equals(t)) return settled ? "[I" : null;
        return t != null && t.startsWith("[") ? t : null;
    }

    private void newArray(String arrayDesc) {
        String component = arrayDesc.substring(1);
        int t = switch (component) {
            case "Z" -> Opcodes.T_BOOLEAN;
            case "B" -> Opcodes.T_BYTE;
            case "C" -> Opcodes.T_CHAR;
            case "S" -> Opcodes.T_SHORT;
            case "I" -> Opcodes.T_INT;
            case "J" -> Opcodes.T_LONG;
            case "F" -> Opcodes.T_FLOAT;
            case "D" -> Opcodes.T_DOUBLE;
            default -> -1;
        };
        if (t >= 0) {
            mv.visitIntInsn(Opcodes.NEWARRAY, t);
        } else {
            mv.visitTypeInsn(Opcodes.ANEWARRAY, internal(component));
        }
    }

    private void pushInt(int v) {
        if (v >= -1 && v <= 5) {
            mv.visitInsn(Opcodes.ICONST_0 + v);
        } else if (v >= Byte.MIN_VALUE && v <= Byte.MAX_VALUE) {
            mv.visitIntInsn(Opcodes.BIPUSH, v);
        } else if (v >= Short.MIN_VALUE && v <= Short.MAX_VALUE) {
            mv.visitIntInsn(Opcodes.SIPUSH, v);
        } else {
            mv.visitLdcInsn(v);
        }
    }

    private static int arrayLoadOp(String component) {
        return switch (component.charAt(0)) {
            case 'Z', 'B' -> Opcodes.BALOAD;
            case 'C' -> Opcodes.CALOAD;
            case 'S' -> Opcodes.SALOAD;
            case 'I' -> Opcodes.IALOAD;
            case 'J' -> Opcodes.LALOAD;
            case 'F' -> Opcodes.FALOAD;
            case 'D' -> Opcodes.DALOAD;
            default -> Opcodes.AALOAD;
        };
    }

    private static int arrayStoreOp(String component) {
        return switch (component.charAt(0)) {
            case 'Z', 'B' -> Opcodes.BASTORE;
            case 'C' -> Opcodes.CASTORE;
            case 'S' -> Opcodes.SASTORE;
            case 'I' -> Opcodes.IASTORE;
            case 'J' -> Opcodes.LASTORE;
            case 'F' -> Opcodes.FASTORE;
            case 'D' -> Opcodes.DASTORE;
            default -> Opcodes.AASTORE;
        };
    }

    private static boolean isWide(String desc) {
        return desc.equals("J") || desc.equals("D");
    }

    private static int kindOf(String desc) {
        return switch (desc.charAt(0)) {
            case 'Z', 'B', 'S', 'C', 'I' -> I;
            case 'F' -> F;
            case 'J' -> J;
            case 'D' -> D;
            case 'V' -> 0;
            default -> L;
        };
    }

    private static String kindDesc(int kind) {
        return switch (kind) {
            case I -> "I";
            case F -> "F";
            case J -> "J";
            case D -> "D";
            default -> "Ljava/lang/Object;";
        };
    }

    private static String kindName(int kind) {
        return switch (kind) {
            case I -> "int";
            case F -> "float";
            case J -> "long";
            case D -> "double";
            default -> "object";
        };
    }

    private static int loadOp(int kind) {
        return Type.getType(kindDesc(kind)).getOpcode(Opcodes.ILOAD);
    }

    private static int storeOp(int kind) {
        return Type.getType(kindDesc(kind)).getOpcode(Opcodes.ISTORE);
    }

    private static int returnOp(int kind) {
        return Type.getType(kindDesc(kind)).getOpcode(Opcodes.IRETURN);
    }

    /** "Lfoo/Bar;" -> "foo/Bar"; array descriptors stay as they are. */
    static String internal(String desc) {
        if (desc.startsWith("L") && desc.endsWith(";")) return desc.substring(1, desc.length() - 1);
        return desc;
    }
}
