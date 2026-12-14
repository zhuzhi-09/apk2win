package android.os.ext;

import java.util.Collections;
import java.util.Map;

public class SdkExtensions {
    public static final int AD_SERVICES = 1000000;

    SdkExtensions() {}

    public static int getExtensionVersion(int extension) {
        return 0;
    }

    public static Map<Integer, Integer> getAllExtensionVersions() {
        return Collections.emptyMap();
    }
}
