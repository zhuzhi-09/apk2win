package apk2win.runtime;

import static org.robolectric.Shadows.shadowOf;

import android.app.Activity;
import android.app.Application;
import android.content.ComponentName;
import android.content.Intent;
import android.content.pm.ResolveInfo;
import android.net.Uri;
import java.awt.Desktop;
import java.net.URI;
import java.util.ArrayList;
import java.util.Iterator;
import java.util.LinkedList;
import java.util.List;
import org.robolectric.Robolectric;
import org.robolectric.RuntimeEnvironment;
import org.robolectric.android.controller.ActivityController;
import org.robolectric.shadows.ShadowActivity;

/**
 * A single task's back stack. Robolectric only records startActivity() calls; this class turns
 * them into real launches, drives the lifecycle of covered/uncovered activities, and delivers
 * activity results, so multi-screen apps navigate like on a device.
 */
final class ActivityStack {
    private static final class Entry {
        final ActivityController<? extends Activity> controller;
        final Intent intent;
        final int requestCode;
        /** The configuration changed while this entry was in the background. */
        boolean configStale;

        Entry(ActivityController<? extends Activity> controller, Intent intent, int requestCode) {
            this.controller = controller;
            this.intent = intent;
            this.requestCode = requestCode;
        }

        Activity activity() {
            return controller.get();
        }
    }

    /** First element is the top of the stack. */
    private final LinkedList<Entry> stack = new LinkedList<>();
    private final ClassLoader loader;
    private final Application app;

    ActivityStack(ClassLoader loader) {
        this.loader = loader;
        this.app = RuntimeEnvironment.getApplication();
    }

    Activity top() {
        return stack.isEmpty() ? null : stack.getFirst().activity();
    }

    boolean isEmpty() {
        return stack.isEmpty();
    }

    /** Launches an activity on top of the stack. */
    void launch(Intent intent, int requestCode) {
        ComponentName cn = resolve(intent);
        Entry caller = stack.peekFirst();
        if (cn == null || !cn.getPackageName().equals(app.getPackageName())) {
            openExternally(intent);
            if (caller != null && requestCode >= 0) {
                shadowOf(caller.activity()).receiveResult(intent, Activity.RESULT_CANCELED, null);
            }
            return;
        }
        Class<? extends Activity> cls;
        try {
            cls = Class.forName(cn.getClassName(), true, loader).asSubclass(Activity.class);
        } catch (ClassNotFoundException e) {
            System.err.println("[apk2win] activity class not found: " + cn.getClassName());
            return;
        }
        Intent resolved = new Intent(intent).setComponent(cn);
        int flags = intent.getFlags();
        if ((flags & Intent.FLAG_ACTIVITY_CLEAR_TASK) != 0) {
            destroyAll();
            caller = null;
        } else if ((flags & Intent.FLAG_ACTIVITY_CLEAR_TOP) != 0) {
            boolean present = stack.stream().anyMatch(e -> e.activity().getClass() == cls);
            if (present) {
                // Pop down to and including the match, then re-create it with the new intent
                // (standard launch mode). Only the current top is still resumed.
                boolean top = true;
                while (true) {
                    Entry e = stack.removeFirst();
                    destroy(e, !top);
                    top = false;
                    if (e.activity().getClass() == cls) break;
                }
                caller = stack.peekFirst();
                if (caller != null) caller.controller.restart().resume();
            }
        }
        if (caller != null) caller.controller.pause();
        System.out.println("[apk2win] start " + cn.flattenToShortString());
        ActivityController<? extends Activity> controller = Robolectric.buildActivity(cls, resolved).setup();
        if (caller != null) caller.controller.stop();
        stack.addFirst(new Entry(controller, resolved, requestCode));
    }

    /** Applies startActivity()/finish() calls made since the last frame. */
    void update() {
        if (stack.isEmpty()) return;
        // Requested launches. Robolectric records them on a global instrumentation queue.
        for (int guard = 0; guard < 16; guard++) {
            Entry top = stack.peekFirst();
            if (top == null) break;
            ShadowActivity.IntentForResult next = shadowOf(top.activity()).getNextStartedActivityForResult();
            if (next == null) break;
            launch(next.intent, next.requestCode);
        }
        shadowOf(app).clearNextStartedActivities();

        // Finished activities. Non-top ones just go away; the top one hands its result down.
        boolean topFinished = false;
        List<Entry> finished = new ArrayList<>();
        for (Iterator<Entry> it = stack.iterator(); it.hasNext(); ) {
            Entry e = it.next();
            if (e.activity().isFinishing()) {
                if (e == stack.peekFirst()) topFinished = true;
                finished.add(e);
            }
        }
        for (Entry e : finished) {
            System.out.println("[apk2win] activity finished: " + e.activity().getClass().getName());
            if (Boolean.getBoolean("apk2win.appLog")) {
                for (String field : new String[] {"mIsVisible", "mIsInvalidState", "mPreferences"}) {
                    try {
                        java.lang.reflect.Field f = e.activity().getClass().getDeclaredField(field);
                        f.setAccessible(true);
                        System.out.println("[apk2win]   " + field + " = " + f.get(e.activity()));
                    } catch (ReflectiveOperationException ignored) {
                        // a field this activity does not have
                    }
                }
            }
            boolean wasTop = e == stack.peekFirst();
            stack.remove(e);
            destroy(e, !wasTop);
            if (wasTop && !stack.isEmpty() && e.requestCode >= 0) {
                ShadowActivity shadow = shadowOf(e.activity());
                shadowOf(stack.getFirst().activity())
                        .receiveResult(e.intent, shadow.getResultCode(), shadow.getResultIntent());
            }
        }
        if (topFinished && !stack.isEmpty()) {
            Entry top = stack.getFirst();
            System.out.println("[apk2win] resume " + top.activity().getComponentName().flattenToShortString());
            top.controller.restart().resume();
            if (top.configStale) {
                top.configStale = false;
                applyConfiguration(top);
            }
        }
    }

    /** Propagates a new app configuration: the top activity now, the others when they return. */
    void configurationChanged() {
        for (Entry e : stack) e.configStale = true;
        Entry top = stack.peekFirst();
        if (top != null) {
            top.configStale = false;
            applyConfiguration(top);
        }
    }

    /**
     * Sends the app's current configuration to an activity. If the activity does not handle the
     * change itself it is recreated; Robolectric's recreate does not attach the new window, so
     * make it visible like the initial setup() does.
     */
    private static void applyConfiguration(Entry e) {
        e.controller.configurationChange();
        if (!e.activity().getWindow().getDecorView().isAttachedToWindow()) {
            e.controller.visible();
        }
    }

    void destroyAll() {
        boolean top = true;
        while (!stack.isEmpty()) {
            destroy(stack.removeFirst(), !top);
            top = false;
        }
    }

    private static void destroy(Entry e, boolean alreadyStopped) {
        try {
            if (alreadyStopped) {
                e.controller.destroy();
            } else {
                e.controller.pause().stop().destroy();
            }
        } catch (RuntimeException ex) {
            System.err.println("[apk2win] error destroying " + e.activity().getClass().getName() + ": " + ex);
        }
    }

    private ComponentName resolve(Intent intent) {
        if (intent.getComponent() != null) return intent.getComponent();
        ResolveInfo ri = app.getPackageManager().resolveActivity(intent, 0);
        if (ri != null && ri.activityInfo != null) {
            return new ComponentName(ri.activityInfo.packageName, ri.activityInfo.name);
        }
        return null;
    }

    /** Intents for other apps: open web/mail links on the Windows side, ignore the rest. */
    private static void openExternally(Intent intent) {
        Uri data = intent.getData();
        String scheme = data != null ? data.getScheme() : null;
        try {
            if (Intent.ACTION_VIEW.equals(intent.getAction()) && scheme != null
                    && (scheme.equals("http") || scheme.equals("https"))
                    && Desktop.isDesktopSupported()) {
                System.out.println("[apk2win] open in browser: " + data);
                Desktop.getDesktop().browse(new URI(data.toString()));
                return;
            }
            if (scheme != null && scheme.equals("mailto") && Desktop.isDesktopSupported()) {
                Desktop.getDesktop().mail(new URI(data.toString()));
                return;
            }
        } catch (Exception e) {
            System.err.println("[apk2win] could not open " + data + ": " + e);
            return;
        }
        System.out.println("[apk2win] no handler for intent: " + intent);
    }
}
