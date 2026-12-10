package apk2win.runtime;

import java.io.File;
import java.util.ArrayList;
import java.util.List;

/**
 * What {@code Context.getClassLoader()} hands the app: every class and resource comes from the
 * sandbox loader it wraps, so classes stay identical. It exists for the field Android's
 * {@code BaseDexClassLoader} has: hot-patch and dynamic-so frameworks (Tinker's
 * {@code installNativeLibraryPath}, SoLoader) reflect into {@code pathList} to add native library
 * folders, and give up on the whole app when the field is missing. Folders they add there are
 * searched by {@code System.loadLibrary}.
 */
public final class AppClassLoader extends ClassLoader {
    private static volatile AppClassLoader instance;

    /** Read reflectively by app code, under the same name as {@code BaseDexClassLoader}'s. */
    @SuppressWarnings("unused")
    private final DexPathList pathList = new DexPathList();

    private AppClassLoader(ClassLoader parent) {
        super(parent);
    }

    static ClassLoader wrap(ClassLoader sandbox) {
        AppClassLoader l = instance;
        if (l == null || l.getParent() != sandbox) {
            synchronized (AppClassLoader.class) {
                l = instance;
                if (l == null || l.getParent() != sandbox) instance = l = new AppClassLoader(sandbox);
            }
        }
        return l;
    }

    /** Native library folders the app added, newest first. */
    static List<File> nativeLibraryDirectories() {
        AppClassLoader l = instance;
        return l == null ? List.of() : List.copyOf(l.pathList.nativeLibraryDirectories);
    }

    @Override
    public String toString() {
        return "dalvik.system.PathClassLoader[" + getParent() + "]";
    }

    /** The members of {@code dalvik.system.DexPathList} those frameworks touch (API 25+ layout). */
    @SuppressWarnings({"unused", "FieldMayBeFinal"})
    static final class DexPathList {
        List<File> nativeLibraryDirectories = new ArrayList<>();
        List<File> systemNativeLibraryDirectories = new ArrayList<>();
        Object[] nativeLibraryPathElements = new Object[0];
        Object[] dexElements = new Object[0];

        private static Object[] makePathElements(List<File> files) {
            return files.toArray();
        }
    }
}
