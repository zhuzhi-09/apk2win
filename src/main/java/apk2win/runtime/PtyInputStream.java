package apk2win.runtime;

import java.io.FileDescriptor;
import java.io.FileInputStream;
import java.io.IOException;
import java.io.InputStream;

/**
 * The read half of a terminal session. Resolved by descriptor id from {@link PtyStream}; a
 * descriptor that no session owns falls back to the real file so other apps behave as before.
 */
public final class PtyInputStream extends InputStream {
    private final InputStream delegate;

    public PtyInputStream(FileDescriptor descriptor) {
        InputStream chosen = PtyStream.reader(PtyFd.number(descriptor));
        if (chosen == null) {
            try {
                chosen = new FileInputStream(descriptor);
            } catch (RuntimeException unusable) {
                chosen = InputStream.nullInputStream();
            }
        }
        this.delegate = chosen;
    }

    @Override
    public int read() throws IOException {
        return delegate.read();
    }

    @Override
    public int read(byte[] buffer, int offset, int length) throws IOException {
        return delegate.read(buffer, offset, length);
    }

    @Override
    public int available() throws IOException {
        return delegate.available();
    }

    @Override
    public void close() throws IOException {
        delegate.close();
    }
}
