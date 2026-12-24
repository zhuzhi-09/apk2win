package android.net;
// Only to compile against: the real one is a system API.
public abstract class NetworkAgent {
    public NetworkAgent(android.content.Context c, android.os.Looper l, String tag, NetworkCapabilities nc, LinkProperties lp, int score, NetworkAgentConfig config, NetworkProvider p) {}
    public Network register() { return null; }
    public void markConnected() {}
    public final void sendLinkProperties(LinkProperties lp) {}
    public void unregister() {}
}
