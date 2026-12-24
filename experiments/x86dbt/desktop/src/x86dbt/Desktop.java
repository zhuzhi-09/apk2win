package x86dbt;

import android.content.Context;
import android.net.ConnectivityManager;
import android.net.IpPrefix;
import android.net.LinkAddress;
import android.net.LinkProperties;
import android.net.NetworkAgent;
import android.net.NetworkAgentConfig;
import android.net.NetworkCapabilities;
import android.net.NetworkProvider;
import android.net.RouteInfo;
import android.os.Looper;
import android.util.Log;
import java.net.InetAddress;
import java.util.ArrayList;
import java.util.List;

/**
 * The part of the desktop that has to run inside Android, with the rights of the system: a program
 * of its own, started by android-init.c with app_process. For now it tells Android of the network
 * of Windows, as an Ethernet. dbt.exe has put its addresses into properties (linux_android.inc).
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
        Looper.loop();
    }
}
