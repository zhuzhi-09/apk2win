package android.net;

import android.content.Context;
import android.os.IBinder;
import android.os.ResultReceiver;
import java.util.concurrent.Executor;
import java.util.function.Supplier;

/**
 * Stand-in for the tethering APEX's TetheringManager (not in the rootfs). Covers every
 * method framework.jar's ConnectivityManager calls; tethering is reported as unsupported.
 * The real class polls for its service on a thread and blocks callers up to 10 s each.
 */
public class TetheringManager {
    public static final int TETHER_ERROR_NO_ERROR = 0;
    public static final int TETHER_ERROR_UNSUPPORTED = 3;
    public static final int TETHER_ERROR_SERVICE_UNAVAIL = 2;

    private static final String[] NONE = new String[0];

    public TetheringManager(Context context, Supplier<IBinder> service) {}

    public boolean isTetheringSupported() { return false; }
    public String[] getTetherableIfaces() { return NONE; }
    public String[] getTetheredIfaces() { return NONE; }
    public String[] getTetheringErroredIfaces() { return NONE; }
    public String[] getTetherableUsbRegexs() { return NONE; }
    public String[] getTetherableWifiRegexs() { return NONE; }
    public String[] getTetherableBluetoothRegexs() { return NONE; }
    public int getLastTetherError(String iface) { return TETHER_ERROR_NO_ERROR; }
    public int tether(String iface) { return TETHER_ERROR_UNSUPPORTED; }
    public int untether(String iface) { return TETHER_ERROR_UNSUPPORTED; }
    public int setUsbTethering(boolean enable) { return TETHER_ERROR_UNSUPPORTED; }
    public void stopTethering(int type) {}
    public void stopAllTethering() {}

    public void startTethering(TetheringRequest request, Executor executor,
            final StartTetheringCallback callback) {
        executor.execute(new Runnable() {
            public void run() { callback.onTetheringFailed(TETHER_ERROR_UNSUPPORTED); }
        });
    }

    public void requestLatestTetheringEntitlementResult(int type, ResultReceiver receiver,
            boolean showEntitlementUi) {
        if (receiver != null) receiver.send(TETHER_ERROR_UNSUPPORTED, null);
    }

    public void registerTetheringEventCallback(Executor executor, TetheringEventCallback callback) {}
    public void unregisterTetheringEventCallback(TetheringEventCallback callback) {}

    public interface StartTetheringCallback {
        default void onTetheringStarted() {}
        default void onTetheringFailed(int error) {}
    }

    public interface TetheringEventCallback {
        default void onTetheringSupported(boolean supported) {}
        default void onUpstreamChanged(Network network) {}
    }

    public static class TetheringRequest {
        private TetheringRequest() {}

        public static class Builder {
            public Builder(int type) {}
            public Builder setShouldShowEntitlementUi(boolean show) { return this; }
            public TetheringRequest build() { return new TetheringRequest(); }
        }
    }
}
