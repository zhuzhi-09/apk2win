package dalvik.system;
public final class VMRuntimeProxy {
    public static String isa() {
        try { Class<?> c = Class.forName("dalvik.system.VMRuntime"); Object r = c.getMethod("getRuntime").invoke(null); return (String) c.getMethod("vmInstructionSet").invoke(r); } catch (Throwable e) { return e.toString(); }
    }
}
