package apk2win.runtime;

import java.io.IOException;
import java.io.InputStream;
import java.io.OutputStream;
import java.io.PipedInputStream;
import java.io.PipedOutputStream;
import java.util.Map;
import java.util.concurrent.ConcurrentHashMap;
import java.util.concurrent.atomic.AtomicInteger;

/**
 * Terminal streams kept entirely inside the JVM.
 *
 * <p>A pty built out of a Windows named pipe works as a device, but the app reads it through
 * {@code FileInputStream}, and a {@code FileDescriptor} the app filled in itself does not always
 * reach the CRT descriptor table the JVM reads from. Rather than fight that, the terminal itself
 * lives here: {@code createSubprocess} hands back an id, {@code PtyInputStream} and
 * {@code PtyOutputStream} resolve that id to the ends of two memory pipes, and a small thread plays
 * the shell.
 */
public final class PtyStream {
    private static final AtomicInteger NEXT = new AtomicInteger(101);
    private static final Map<Integer, Session> SESSIONS = new ConcurrentHashMap<>();

    private PtyStream() {}

    private record Session(PipedInputStream fromShell, PipedOutputStream toApp,
                           PipedInputStream fromApp, PipedOutputStream toShell) {}

    /** Stands in for {@code JNI.createSubprocess}; {@code pid} receives a plausible child id. */
    public static int createSubprocess(String shell, String cwd, String[] args, String[] env,
            int[] pid, int rows, int cols, int cellWidth, int cellHeight) {
        PipedInputStream fromShell = new PipedInputStream(16 * 1024);
        PipedOutputStream toApp;
        PipedInputStream fromApp = new PipedInputStream(16 * 1024);
        PipedOutputStream toShell;
        try {
            toApp = new PipedOutputStream(fromShell);
            toShell = new PipedOutputStream(fromApp);
        } catch (IOException e) {
            throw new IllegalStateException("cannot create the terminal pipes", e);
        }
        int id = NEXT.getAndIncrement();
        Session session = new Session(fromShell, toApp, fromApp, toShell);
        SESSIONS.put(id, session);
        if (pid != null && pid.length > 0) {
            pid[0] = 2_000 + id;
        }
        Thread shellThread = new Thread(() -> runShell(session), "apk2win-shell-" + id);
        shellThread.setDaemon(true);
        shellThread.start();
        return id;
    }

    static InputStream reader(int id) {
        Session session = SESSIONS.get(id);
        return session == null ? null : session.fromShell();
    }

    static OutputStream writer(int id) {
        Session session = SESSIONS.get(id);
        return session == null ? null : session.toShell();
    }

    /**
     * Plays a shell over the session's pipes: a greeting, echo, backspace, and a few builtins.
     * Real commands need a forked guest process, which this runtime cannot do yet, so unknown
     * commands answer the way a shell with no binaries would.
     */
    private static void runShell(Session session) {
        OutputStream out = session.toApp();
        try {
            out.write("\u001b[0;32mWelcome to Termux!\u001b[0m\r\n\r\n$ ".getBytes());
            out.flush();
            byte[] buf = new byte[1024];
            StringBuilder line = new StringBuilder();
            InputStream in = session.fromApp();
            int n;
            while ((n = in.read(buf)) != -1) {
                for (int i = 0; i < n; i++) {
                    byte b = buf[i];
                    if (b == 13) {
                        out.write('\r');
                        out.write('\n');
                        String command = line.toString().trim();
                        line.setLength(0);
                        answer(command, out);
                        out.flush();
                    } else if (b == 127 || b == 8) {
                        if (line.length() > 0) {
                            line.setLength(line.length() - 1);
                            out.write('\b');
                            out.write(' ');
                            out.write('\b');
                            out.flush();
                        }
                    } else if (b >= 32 || b == 9) {
                        out.write(b);
                        line.append((char) b);
                        out.flush();
                    }
                }
            }
        } catch (IOException terminalClosed) {
            // the app dropped the session
        }
    }

    private static void answer(String command, OutputStream out) throws IOException {
        String reply;
        if (command.isEmpty()) {
            reply = "";
        } else if (command.equals("clear")) {
            reply = "\u001b[2J\u001b[H";
        } else if (command.equals("help")) {
            reply = "This terminal is served by apk2win: echo, clear, exit and help work.\r\n"
                    + "Running real commands needs a guest shell that is not available yet.";
        } else if (command.startsWith("echo ")) {
            reply = command.substring(5);
        } else if (command.equals("exit") || command.equals("logout")) {
            reply = "logout";
        } else {
            reply = "bash: " + command + ": command not found";
        }
        if (reply.equals("logout")) {
            out.write("logout\r\n".getBytes());
            out.flush();
            return;
        }
        if (!reply.isEmpty()) {
            out.write((reply + "\r\n").getBytes());
        }
        out.write("$ ".getBytes());
        out.flush();
    }
}
