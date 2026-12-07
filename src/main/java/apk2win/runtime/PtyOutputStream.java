package apk2win.runtime;

import java.io.FileDescriptor;
import java.io.FileOutputStream;
import java.io.IOException;
import java.io.OutputStream;

/** The write half of a terminal session; see {@link PtyInputStream}. */
public final class PtyOutputStream extends OutputStream {
    private final OutputStream delegate;

    public PtyOutputStream(FileDescriptor descriptor) {
        OutputStream chosen = PtyStream.writer(PtyFd.number(descriptor));
        if (chosen == null) {
            try {
                chosen = new FileOutputStream(descriptor);
            } catch (RuntimeException unusable) {
                chosen = OutputStream.nullOutputStream();
            }
        }
        this.delegate = chosen;
    }

    @Override
    public void write(int b) throws IOException {
        delegate.write(b);
    }

    @Override
    public void write(byte[] buffer, int offset, int length) throws IOException {
        delegate.write(buffer, offset, length);
    }

    @Override
    public void flush() throws IOException {
        delegate.flush();
    }

    @Override
    public void close() throws IOException {
        delegate.close();
    }
}
