import java.io.*;
import java.util.*;
import java.util.jar.*;
import org.objectweb.asm.*;
import org.objectweb.asm.tree.*;

/**
 * Counts how much of android-all actually needs Robolectric's interception at SDK 35.
 * args: android-all-instrumented.jar sdk shadowJar...
 * Build/run (lib = build/install/apk2win/lib):
 *   javac -cp "lib/asm-9.11.1.jar;lib/asm-tree-9.11.1.jar" -d .cache/tools tools/ShadowScan.java
 *   java -cp "lib/asm-9.11.1.jar;lib/asm-tree-9.11.1.jar;.cache/tools" ShadowScan  *       .deps/android-all-instrumented-15-robolectric-14663667-2-i7.jar 35  *       lib/shadows-framework-4.18.1.jar lib/apk2win-0.1.0.jar
 * Also writes shadows.tsv (shadow, target, @Implementation count, picker, shadow super).
 */
public class ShadowScan {
    static final String IMPLEMENTS = "Lorg/robolectric/annotation/Implements;";
    static final String IMPLEMENTATION = "Lorg/robolectric/annotation/Implementation;";
    static final String RESETTER = "Lorg/robolectric/annotation/Resetter;";
    static final String REAL = "Lorg/robolectric/annotation/RealObject;";

    static int sdk;

    static Map<String, Object> values(AnnotationNode a) {
        Map<String, Object> m = new HashMap<>();
        if (a.values != null) for (int i = 0; i < a.values.size(); i += 2) m.put((String) a.values.get(i), a.values.get(i + 1));
        return m;
    }

    static boolean inSdk(Map<String, Object> v) {
        int min = (Integer) v.getOrDefault("minSdk", -1), max = (Integer) v.getOrDefault("maxSdk", -1);
        return (min == -1 || sdk >= min) && (max == -1 || sdk <= max);
    }

    static AnnotationNode find(List<AnnotationNode> l1, List<AnnotationNode> l2, String desc) {
        for (List<AnnotationNode> l : Arrays.asList(l1, l2)) if (l != null) for (AnnotationNode a : l) if (a.desc.equals(desc)) return a;
        return null;
    }

    record Shadow(String shadow, String target, boolean picker, boolean loose, boolean callThrough, String superShadow,
                  List<String> methods, boolean resetter, boolean realObject, boolean fields) {}

    public static void main(String[] args) throws Exception {
        String all = args[0];
        sdk = Integer.parseInt(args[1]);
        List<Shadow> shadows = new ArrayList<>();
        Map<String, Integer> pickerTargets = new TreeMap<>();
        Map<String, Integer> extra = new TreeMap<>();
        for (int i = 2; i < args.length; i++) {
            try (JarFile jar = new JarFile(args[i])) {
                for (JarEntry e : Collections.list(jar.entries())) {
                    if (!e.getName().endsWith(".class")) continue;
                    ClassNode cn = new ClassNode();
                    new ClassReader(jar.getInputStream(e)).accept(cn, ClassReader.SKIP_CODE);
                    AnnotationNode imp = find(cn.visibleAnnotations, cn.invisibleAnnotations, IMPLEMENTS);
                    if (imp == null) continue;
                    Map<String, Object> v = values(imp);
                    if (!inSdk(v)) continue;
                    String target = v.containsKey("value") ? ((Type) v.get("value")).getInternalName() : null;
                    if (v.containsKey("className")) target = ((String) v.get("className")).replace('.', '/');
                    if (target == null || target.equals("java/lang/Void")) target = "?";
                    boolean picker = v.containsKey("shadowPicker");
                    List<String> ms = new ArrayList<>();
                    boolean resetter = false;
                    for (MethodNode m : cn.methods) {
                        AnnotationNode a = find(m.visibleAnnotations, m.invisibleAnnotations, IMPLEMENTATION);
                        if (a != null && inSdk(values(a))) {
                            String name = (String) values(a).getOrDefault("methodName", m.name);
                            ms.add(name + m.desc);
                        }
                        if (find(m.visibleAnnotations, m.invisibleAnnotations, RESETTER) != null) resetter = true;
                    }
                    boolean real = false, fields = false;
                    for (FieldNode f : cn.fields) {
                        if (find(f.visibleAnnotations, f.invisibleAnnotations, REAL) != null) real = true;
                        else if ((f.access & Opcodes.ACC_STATIC) == 0) fields = true;
                    }
                    shadows.add(new Shadow(cn.name, target, picker, Boolean.TRUE.equals(v.get("looseSignatures")),
                            !Boolean.FALSE.equals(v.get("callThroughByDefault")), cn.superName, ms, resetter, real, fields));
                    if (picker) pickerTargets.merge(target, 1, Integer::sum);
                    if (Boolean.TRUE.equals(v.get("inheritImplementationMethods"))) extra.merge("inheritImplementationMethods", 1, Integer::sum);
                    if (Boolean.FALSE.equals(v.get("callThroughByDefault"))) extra.merge("callThroughByDefault=false", 1, Integer::sum);
                    if (Boolean.FALSE.equals(v.get("isInAndroidSdk"))) extra.merge("isInAndroidSdk=false", 1, Integer::sum);
                    for (String m : ms) {
                        if (m.startsWith("__constructor__")) extra.merge("impl __constructor__", 1, Integer::sum);
                        if (m.startsWith("__staticInitializer__")) extra.merge("impl __staticInitializer__", 1, Integer::sum);
                    }
                    if (!cn.superName.equals("java/lang/Object")) extra.merge("shadow extends another class", 1, Integer::sum);
                }
            }
        }

        // android-all: classes, instrumented methods, indy sites, natives.
        Set<String> classes = new HashSet<>();
        Map<String, Set<String>> instrumented = new HashMap<>(); // class -> name+desc of stubs that dispatch via indy
        Map<String, Integer> bsm = new TreeMap<>();
        int indy = 0, roboMethods = 0, totalMethods = 0, roboData = 0, natives = 0;
        Map<String, Integer> indyByName = new HashMap<>();
        try (JarFile jar = new JarFile(all)) {
            for (JarEntry e : Collections.list(jar.entries())) {
                if (!e.getName().endsWith(".class")) continue;
                ClassNode cn = new ClassNode();
                new ClassReader(jar.getInputStream(e)).accept(cn, 0);
                classes.add(cn.name);
                for (FieldNode f : cn.fields) if (f.name.equals("__robo_data__")) roboData++;
                Set<String> st = new HashSet<>();
                for (MethodNode m : cn.methods) {
                    totalMethods++;
                    if (m.name.startsWith("$$robo$$")) roboMethods++;
                    if ((m.access & Opcodes.ACC_NATIVE) != 0) natives++;
                    for (AbstractInsnNode in : m.instructions) {
                        if (in instanceof InvokeDynamicInsnNode d) {
                            indy++;
                            bsm.merge(d.bsm.getOwner() + "." + d.bsm.getName(), 1, Integer::sum);
                            if (!m.name.startsWith("$$robo$$")) st.add(m.name + m.desc);
                        }
                    }
                }
                instrumented.put(cn.name, st);
            }
        }

        int targetsFound = 0, methodsMatched = 0, methodsTotal = 0, methodsMissing = 0;
        Set<String> shadowedClasses = new TreeSet<>();
        int withState = 0, withReal = 0, resetters = 0, loose = 0, pickers = 0, unknown = 0;
        for (Shadow s : shadows) {
            if (s.target.equals("?")) { unknown++; continue; }
            if (classes.contains(s.target)) { targetsFound++; shadowedClasses.add(s.target); }
            if (s.fields) withState++;
            if (s.realObject) withReal++;
            if (s.resetter) resetters++;
            if (s.loose) loose++;
            if (s.picker) pickers++;
            methodsTotal += s.methods.size();
        }
        int stubTotal = instrumented.values().stream().mapToInt(Set::size).sum();
        System.out.printf("android-all: %d classes, %d methods (%d $$robo$$ originals), %d with __robo_data__, %d native left%n",
                classes.size(), totalMethods, roboMethods, roboData, natives);
        System.out.printf("indy sites: %d in %d dispatching methods%n", indy, stubTotal);
        bsm.forEach((k, n) -> System.out.printf("   bsm %-80s %d%n", k, n));
        System.out.printf("shadows @SDK %d: %d (target in android-all: %d, unresolved target: %d)%n", sdk, shadows.size(), targetsFound, unknown);
        System.out.printf("   with instance state: %d, @RealObject: %d, @Resetter: %d, looseSignatures: %d, shadowPicker: %d%n",
                withState, withReal, resetters, loose, pickers);
        System.out.printf("   @Implementation methods: %d%n", methodsTotal);
        System.out.println("extra: " + extra);
        // Shadowed classes as a share of instrumented classes.
        long instrumentedClasses = instrumented.values().stream().filter(x -> !x.isEmpty()).count();
        System.out.printf("instrumented classes: %d, of which shadowed: %d%n", instrumentedClasses, shadowedClasses.size());
        // Natives (originally): $$robo$$ methods are originals; natives become stubs without $$robo$$ body.
        try (PrintWriter w = new PrintWriter("shadows.tsv")) {
            for (Shadow s : shadows) w.println(s.shadow + "\t" + s.target + "\t" + s.methods.size() + "\t" + s.picker + "\t" + s.superShadow);
        }
    }
}
