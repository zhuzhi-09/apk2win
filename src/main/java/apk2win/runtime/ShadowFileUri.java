package apk2win.runtime;

import android.net.Uri;
import java.io.File;
import org.robolectric.annotation.Implementation;
import org.robolectric.annotation.Implements;

/**
 * Framework code builds file URIs from host paths ("file://Y:\storage\..."); make
 * Uri.fromFile() produce the Android form ("file:///storage/emulated/0/...").
 */
@Implements(Uri.class)
public class ShadowFileUri {
    @Implementation
    protected static Uri fromFile(File file) {
        if (file == null) throw new NullPointerException("file");
        return new Uri.Builder()
                .scheme("file")
                .authority("")
                .path(AndroidPaths.getAbsolutePath(file))
                .build();
    }
}
