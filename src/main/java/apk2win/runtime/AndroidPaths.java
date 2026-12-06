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
}
