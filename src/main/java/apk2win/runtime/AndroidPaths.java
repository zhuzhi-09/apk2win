package apk2win.runtime;

import java.io.File;
import java.io.IOException;

/**
 * Presents host paths in Android form to app code. The DEX converter redirects the app's calls
 * to File.getPath()/getAbsolutePath()/... here. Files on the rootfs drive become absolute Android
 * paths ("R:\storage\emulated\0\a.txt" -> "/storage/emulated/0/a.txt"); all separators become '/'.
 * Paths elsewhere on the host keep their drive letter.
 */
public final class AndroidPaths {
    private static final String ROOT_DRIVE = System.getProperty("apk2win.rootDrive", "").toUpperCase();

    private AndroidPaths() {}

    public static String toAndroid(String p) {
        if (p == null) return null;
        if (p.length() >= 2 && p.charAt(1) == ':' && !ROOT_DRIVE.isEmpty()
                && Character.toUpperCase(p.charAt(0)) == ROOT_DRIVE.charAt(0)) {
            p = p.substring(2);
            if (p.isEmpty()) p = "/";
        }
        return p.replace('\\', '/');
    }

    public static String getPath(File f) {
        return toAndroid(f.getPath());
    }

    public static String getAbsolutePath(File f) {
        return toAndroid(f.getAbsolutePath());
    }

    public static String getCanonicalPath(File f) throws IOException {
        return toAndroid(f.getCanonicalPath());
    }

    public static String getParent(File f) {
        return toAndroid(f.getParent());
    }

    public static String toString(File f) {
        return toAndroid(f.toString());
    }

    /** Replacement for StringBuilder.append(Object): Files are appended in Android form. */
    public static StringBuilder append(StringBuilder sb, Object o) {
        return o instanceof File f ? sb.append(toAndroid(f.toString())) : sb.append(o);
    }

    /** Replacement for String.valueOf(Object). */
    public static String valueOf(Object o) {
        return o instanceof File f ? toAndroid(f.toString()) : String.valueOf(o);
    }

    /**
     * Makes a file name legal on Windows. Android apps happily build names with ':' (a timestamp
     * formatted with `HH:mm:ss` is the usual case) and Windows rejects them, which shows up as
     * "The filename, directory name, or volume label syntax is incorrect". Only the last path
     * segment is touched, and only the characters Windows forbids, so directories, drive letters
     * and everything the app later reads back from disk stay consistent.
     */
    public static String name(String s) {
        if (s == null || s.isEmpty()) return s;
        int lastSep = Math.max(s.lastIndexOf('/'), s.lastIndexOf('\\'));
        int start = lastSep + 1;
        if (lastSep < 0 && s.length() >= 2 && s.charAt(1) == ':') start = 2; // keep the drive letter
        if (start >= s.length()) return s;
        StringBuilder out = null;
        for (int i = start; i < s.length(); i++) {
            char c = s.charAt(i);
            if (c != ':' && c != '*' && c != '?' && c != '"' && c != '<' && c != '>' && c != '|'
                    && c >= 0x20) {
                if (out != null) out.append(c);
                continue;
            }
            if (out == null) {
                out = new StringBuilder(s.length());
                out.append(s, 0, i);
            }
            out.append('-');
        }
        return out == null ? s : out.toString();
    }
}
