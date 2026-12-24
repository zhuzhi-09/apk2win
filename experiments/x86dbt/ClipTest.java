// The clipboard as an app in the shell's name sees it: ClipTest get | set <text> | secret <text>. Run it with app_process as uid 2000.
import android.content.*;
import android.os.*;
public class ClipTest {
    public static void main(String[] a) throws Exception {
        Looper.prepareMainLooper();
        Class<?> t = Class.forName("android.app.ActivityThread");
        Context s = (Context) t.getMethod("getSystemContext").invoke(t.getMethod("systemMain").invoke(null));
        android.system.Os.class.getMethod("setuid", int.class).invoke(null, 2000);
        Context c = new ContextWrapper(s) {
            @Override public String getPackageName() { return "com.android.shell"; }
            @Override public String getOpPackageName() { return "com.android.shell"; }
        };
        ClipboardManager m = ClipboardManager.class.getConstructor(Context.class, Handler.class).newInstance(c, new Handler(Looper.getMainLooper()));
        if (a[0].equals("get")) { ClipData d = m.getPrimaryClip(); System.out.println(d == null ? "(none)" : "[" + d.getItemAt(0).getText() + "]"); }
        else {
            ClipData d = ClipData.newPlainText("test", a[1].replace("\\n", "\n"));
            PersistableBundle b = new PersistableBundle();
            b.putBoolean(ClipDescription.EXTRA_IS_SENSITIVE, a[0].equals("secret"));
            d.getDescription().setExtras(b);
            m.setPrimaryClip(d);
        }
        System.exit(0);
    }
}
