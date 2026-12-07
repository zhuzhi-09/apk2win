package apk2win.runtime;

import java.io.FileDescriptor;

/**
 * Builds the {@code FileDescriptor} Termux wraps around the pty descriptor it got from native code.
 *
 * <p>The app's own {@code wrapFileDescriptor} only assigns the {@code fd} field. On Windows a
 * {@code FileDescriptor} also carries a {@code handle}, and the JDK's {@code IO_Read} prefers it:
 * a fresh descriptor starts at 0, which is not a valid handle, so every read fails at once — the
 * terminal session dies, the service stops itself and the activity finishes. Setting the handle to
 * -1 makes the JDK fall back to {@code _get_osfhandle(fd)}, which resolves our named-pipe end.
 */
public final class PtyFd {
    private PtyFd() {}

    public static FileDescriptor wrap(int descriptor, Object ignored) {
        FileDescriptor result = new FileDescriptor();
        try {
            java.lang.reflect.Field number = FileDescriptor.class.getDeclaredField("fd");
            number.setAccessible(true);
            number.setInt(result, descriptor);
            try {
                java.lang.reflect.Field handle = FileDescriptor.class.getDeclaredField("handle");
                handle.setAccessible(true);
                handle.setLong(result, -1L);
            } catch (NoSuchFieldException noHandle) {
                // A Unix JDK addresses descriptors directly and has no handle field.
            }
        } catch (ReflectiveOperationException e) {
            throw new IllegalStateException("cannot assign terminal descriptor " + descriptor, e);
        }
        return result;
    }

    /** The number a descriptor carries, so terminal streams can find their session. */
    static int number(FileDescriptor descriptor) {
        try {
            java.lang.reflect.Field field = FileDescriptor.class.getDeclaredField("fd");
            field.setAccessible(true);
            return field.getInt(descriptor);
        } catch (ReflectiveOperationException e) {
            return -1;
        }
    }
}
