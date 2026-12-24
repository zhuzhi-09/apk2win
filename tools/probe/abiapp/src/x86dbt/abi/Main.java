package x86dbt.abi;

import android.app.Activity;
import android.os.Build;
import android.os.Bundle;
import android.util.Log;
import java.util.Arrays;

/** What an app that has only arm64 libraries is told about the machine. */
public final class Main extends Activity {
    static native String fromLibrary();

    @Override protected void onCreate(Bundle b) {
        super.onCreate(b);
        String t = "CPU_ABI " + Build.CPU_ABI + ", CPU_ABI2 " + Build.CPU_ABI2 + ", SUPPORTED_ABIS " + Arrays.toString(Build.SUPPORTED_ABIS) + ", 64: " + Arrays.toString(Build.SUPPORTED_64_BIT_ABIS) + ", os.arch " + System.getProperty("os.arch")
            + ", library dir " + getApplicationInfo().nativeLibraryDir.replaceAll(".*/", "") + ", vm " + dalvik.system.VMRuntimeProxy.isa();
        try { System.loadLibrary("abi"); t += ", in the library: " + fromLibrary(); } catch (Throwable e) { t += ", library: " + e; }
        for (String s : t.split(", ")) Log.i("x86dbt-abi", s);
        finish();
    }
}
