public class HelloArt {
    static int fib(int n) {
        return n <= 1 ? n : fib(n - 1) + fib(n - 2);
    }
    public static void main(String[] args) {
        long t0 = System.nanoTime();
        int f = fib(30);
        long ms = (System.nanoTime() - t0) / 1000000L;
        System.out.println("Hello from real Android ART on Windows!");
        System.out.println("VM: " + System.getProperty("java.vm.name") + " " + System.getProperty("java.vm.version"));
        System.out.println("fib(30)=" + f + " in " + ms + " ms");
    }
}
