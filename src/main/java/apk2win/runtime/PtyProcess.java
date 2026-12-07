package apk2win.runtime;

/**
 * Stands in for Termux's native process helpers.
 *
 * <p>{@code JNI.waitFor} waits for a forked guest child. Nothing is forked yet — the fake pid the
 * syscall layer hands back never exits — but the app treats "waitFor returned" as "this session is
 * over": it posts a message that tears down the session, the service unbinds itself and the
 * activity finishes. So the wait has to last as long as the app does.
 */
public final class PtyProcess {
    private PtyProcess() {}

    public static int waitFor(int pid) {
        while (true) {
            try {
                Thread.sleep(60_000L);
            } catch (InterruptedException interrupted) {
                return 0;
            }
        }
    }
}
