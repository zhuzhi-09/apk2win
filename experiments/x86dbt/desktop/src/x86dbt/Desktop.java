package x86dbt;

import android.content.AttributionSource;
import android.content.ClipData;
import android.content.ClipDescription;
import android.content.ClipboardManager;
import android.content.Context;
import android.content.ContextWrapper;
import android.net.ConnectivityManager;
import android.net.IpPrefix;
import android.net.LinkAddress;
import android.net.LinkProperties;
import android.net.NetworkAgent;
import android.net.NetworkAgentConfig;
import android.net.NetworkCapabilities;
import android.net.NetworkProvider;
import android.net.RouteInfo;
import android.os.Handler;
import android.os.Looper;
import android.os.PersistableBundle;
import android.os.Process;
import android.system.Os;
import android.system.OsConstants;
import android.util.Log;
import java.io.File;
import java.io.FileDescriptor;
import java.net.InetAddress;
import java.nio.ByteBuffer;
import java.nio.ByteOrder;
import java.nio.charset.StandardCharsets;
import java.util.ArrayList;
import java.util.List;
import java.util.concurrent.ExecutorService;
import java.util.concurrent.Executors;
import java.util.concurrent.TimeUnit;

/**
 * The part of the desktop that has to run inside Android: a program of its own, started by android-init.c
 * with app_process. It begins as root, for the network, and goes on as a part of the system. For now it tells Android of the network
 * of Windows, as an Ethernet (dbt.exe has put its addresses into properties, see linux_android.inc),
 * and shares the clipboard with it.
 */
public final class Desktop {
    static final String TAG = "x86dbt-desktop";

    static String property(String name) throws Exception {
        return (String) Class.forName("android.os.SystemProperties").getMethod("get", String.class).invoke(null, name);
    }

    static Context systemContext() throws Exception {
        Class<?> thread = Class.forName("android.app.ActivityThread");
        Object main = thread.getMethod("systemMain").invoke(null);
        return (Context) thread.getMethod("getSystemContext").invoke(main);
    }

    /** android.net.LinkAddress and RouteInfo have no public constructors for this. */
    static LinkAddress address(String s) throws Exception { return LinkAddress.class.getConstructor(String.class).newInstance(s); }

    static RouteInfo defaultRoute(InetAddress gateway, String iface) throws Exception {
        return RouteInfo.class.getConstructor(IpPrefix.class, InetAddress.class, String.class).newInstance(null, gateway, iface);
    }

    static LinkProperties link() throws Exception {
        LinkProperties lp = new LinkProperties();
        lp.setInterfaceName("eth0");
        String ip = property("x86dbt.net.address"), gateway = property("x86dbt.net.gateway");
        if (ip.isEmpty()) return null;
        List<LinkAddress> addresses = new ArrayList<>();
        addresses.add(address(ip));
        lp.setLinkAddresses(addresses);
        if (!gateway.isEmpty()) lp.addRoute(defaultRoute(InetAddress.getByName(gateway), "eth0"));
        List<InetAddress> dns = new ArrayList<>();
        for (String s : property("x86dbt.net.dns").split(",")) if (!s.isEmpty()) dns.add(InetAddress.getByName(s));
        lp.setDnsServers(dns);
        return lp;
    }

    static NetworkCapabilities capabilities() throws Exception {
        NetworkCapabilities nc = new NetworkCapabilities();
        NetworkCapabilities.class.getMethod("addTransportType", int.class).invoke(nc, NetworkCapabilities.TRANSPORT_ETHERNET);
        for (int c : new int[] {NetworkCapabilities.NET_CAPABILITY_INTERNET, NetworkCapabilities.NET_CAPABILITY_NOT_METERED, NetworkCapabilities.NET_CAPABILITY_NOT_ROAMING,
                NetworkCapabilities.NET_CAPABILITY_NOT_CONGESTED, NetworkCapabilities.NET_CAPABILITY_NOT_SUSPENDED, NetworkCapabilities.NET_CAPABILITY_NOT_RESTRICTED,
                NetworkCapabilities.NET_CAPABILITY_TRUSTED, NetworkCapabilities.NET_CAPABILITY_NOT_VPN, 28 /* NOT_VCN_MANAGED */})
            NetworkCapabilities.class.getMethod("addCapability", int.class).invoke(nc, c);
        return nc;
    }

    // ---- The line to the window, see linux_link.inc ----
    static final int CLIP = 1, CLIP_SECRET = 2, SCAN = 3;
    static final int CLIP_MAX = 300000;
    static FileDescriptor link;
    static ClipboardManager clipboard;
    static String shared; // what both sides have
    static Windows windows;
    static final ExecutorService scans = Executors.newSingleThreadExecutor();

    static void send(int type, String text) {
        byte[] b = text.getBytes(StandardCharsets.UTF_8);
        ByteBuffer m = ByteBuffer.allocateDirect(4 + b.length).order(ByteOrder.LITTLE_ENDIAN);
        m.putInt(type).put(b).flip();
        try { Os.write(link, m); } catch (Exception e) { Log.w(TAG, "cannot send", e); }
    }

    static void listen(Handler main) {
        ByteBuffer m = ByteBuffer.allocateDirect(1 << 20).order(ByteOrder.LITTLE_ENDIAN);
        for (;;) {
            m.clear();
            try {
                if (Os.read(link, m) < 4) continue;
            } catch (Exception e) { Log.w(TAG, "the window is gone", e); return; }
            m.flip();
            int type = m.getInt();
            if (windows != null && windows.message(type, m)) continue;
            String text = StandardCharsets.UTF_8.decode(m).toString();
            if (type == SCAN) scans.execute(() -> scan(text));
            else main.post(() -> { if (type == CLIP) copiedInWindows(text); });
        }
    }

    /** Tells the media library of a file, or with "*" to look everywhere. By the command, as this program is no app. */
    static void scan(String path) {
        boolean all = path.equals("*");
        try {
            java.lang.Process scan = new ProcessBuilder("/system/bin/content", "call", "--uri", "content://media", "--method", all ? "scan_volume" : "scan_file", "--arg", all ? "external_primary" : path)
                    .redirectErrorStream(true).redirectOutput(new File("/dev/null")).start();
            if (!scan.waitFor(30, TimeUnit.SECONDS)) scan.destroy();
        } catch (Exception e) { Log.w(TAG, "cannot scan " + path, e); }
    }

    static void copiedInWindows(String text) {
        ClipData clip = ClipData.newPlainText("Windows", text);
        PersistableBundle extras = new PersistableBundle();
        extras.putBoolean("com.android.systemui.SUPPRESS_CLIPBOARD_OVERLAY", true); // it was not copied here just now; SystemUI heeds this from the shell
        clip.getDescription().setExtras(extras);
        shared = text;
        try { // as if the shell had done it, so that no overlay comes up
            ClipboardManager.class.getMethod("setPrimaryClipAsPackage", ClipData.class, String.class).invoke(clipboard, clip, "com.android.shell");
        } catch (ReflectiveOperationException e) {
            Log.w(TAG, "clipboard", e.getCause() != null ? e.getCause() : e);
            clipboard.setPrimaryClip(clip);
        }
    }

    static void copiedInAndroid() {
        ClipData clip = clipboard.getPrimaryClip();
        CharSequence text = clip == null || clip.getItemCount() == 0 ? null : clip.getItemAt(0).getText();
        if (text == null || text.length() == 0 || text.length() > CLIP_MAX || text.toString().equals(shared)) return;
        PersistableBundle extras = clip.getDescription().getExtras();
        shared = text.toString();
        send(extras != null && extras.getBoolean(ClipDescription.EXTRA_IS_SENSITIVE) ? CLIP_SECRET : CLIP, shared);
    }

    static void shareClipboard(Context context) {
        try {
            link = Os.open("/dev/x86dbt", OsConstants.O_RDWR | OsConstants.O_CLOEXEC, 0);
            // From here on this is a part of the system, not root: it may see the clipboard without having a window, and make
            // displays that also show what must not be recorded (a page to log in or to pay would be black in its window).
            Os.class.getMethod("setgid", int.class).invoke(null, Process.SYSTEM_UID);
            Os.class.getMethod("setuid", int.class).invoke(null, Process.SYSTEM_UID);
            Context system = new ContextWrapper(context) {
                @Override public String getPackageName() { return "android"; }
                @Override public String getOpPackageName() { return "android"; }
                @Override public AttributionSource getAttributionSource() { return new AttributionSource.Builder(Process.SYSTEM_UID).setPackageName("android").build(); }
            };
            clipboard = ClipboardManager.class.getConstructor(Context.class, Handler.class).newInstance(system, new Handler(Looper.getMainLooper()));
            clipboard.addPrimaryClipChangedListener(Desktop::copiedInAndroid);
            Handler main = new Handler(Looper.getMainLooper());
            try { windows = new Windows(system, main, link); } catch (Exception | LinkageError e) { Log.w(TAG, "no windows for apps", e); }
            new Thread(() -> listen(main), "link").start();
        } catch (Exception e) { Log.w(TAG, "no clipboard", e); }
    }

    public static void main(String[] args) throws Exception {
        Looper.prepareMainLooper();
        Context context = systemContext();
        LinkProperties lp = link();
        if (lp == null) Log.w(TAG, "Windows has no network");
        else {
            NetworkAgentConfig config = new NetworkAgentConfig.Builder().setLegacyType(ConnectivityManager.TYPE_ETHERNET).setLegacyTypeName("Ethernet").build();
            NetworkProvider provider = new NetworkProvider(context, Looper.getMainLooper(), TAG);
            ConnectivityManager.class.getMethod("registerNetworkProvider", NetworkProvider.class).invoke(context.getSystemService(ConnectivityManager.class), provider);
            NetworkAgent agent = new NetworkAgent(context, Looper.getMainLooper(), TAG, capabilities(), lp, 70, config, provider) {};
            Log.i(TAG, "network " + agent.register() + " with " + lp);
            agent.markConnected();
        }
        shareClipboard(context);
        Looper.loop();
    }
}
