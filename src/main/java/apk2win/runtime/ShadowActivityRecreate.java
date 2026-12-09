package apk2win.runtime;

import static org.robolectric.util.reflector.Reflector.reflector;

import android.app.Activity;
import android.view.View;
import java.lang.reflect.Method;
import org.robolectric.annotation.Implementation;
import org.robolectric.annotation.Implements;
import org.robolectric.annotation.RealObject;
import org.robolectric.shadow.api.Shadow;
import org.robolectric.shadows.ShadowActivity;
import org.robolectric.util.ReflectionHelpers;
import org.robolectric.util.reflector.Direct;
import org.robolectric.util.reflector.ForType;

/**
 * Activity.recreate() like on a device: a request that the activity stack carries out later as a
 * relaunch of its own, at most once per activity instance.
 *
 * <p>Robolectric instead posts a controller.recreate() per call to the main looper. An app that
 * asks twice (AppCompat does when it applies a night mode from onStart) then gets the fresh
 * activity recreated again, nested in the first recreate. And controller.recreate() wants the new
 * window's view root right after making it visible, which with our paused vsync (see
 * AppStorage.setUpFrameClock) only exists after the next frame; so while a relaunch runs, the
 * window's first traversal is done as soon as it is added.
 */
@Implements(Activity.class)
public class ShadowActivityRecreate extends ShadowActivity {
    private static boolean relaunching;

    @RealObject private Activity realActivity;
    private boolean recreateRequested;

    @Implementation
    @Override
    protected void recreate() {
        if (ReflectionHelpers.getField(this, "controller") == null) {
            super.recreate(); // not driven by a controller: Robolectric reports the error
            return;
        }
        recreateRequested = true;
    }

    @Implementation
    protected void makeVisible() {
        reflector(ActivityDirect.class, realActivity).makeVisible();
        if (!relaunching) return;
        View decor = realActivity.getWindow().getDecorView();
        if (decor.isAttachedToWindow() || decor.getParent() == null) return;
        try {
            Object viewRoot = decor.getParent(); // ViewRootImpl, assigned by addView
            Method traversal = viewRoot.getClass().getDeclaredMethod("doTraversal");
            traversal.setAccessible(true);
            traversal.invoke(viewRoot);
        } catch (ReflectiveOperationException e) {
            System.err.println("[apk2win] first traversal of a relaunched window: " + e);
        }
    }

    /** Whether the activity asked to be recreated since the last call; clears the request. */
    static boolean takeRecreateRequest(Activity activity) {
        ShadowActivityRecreate shadow = Shadow.extract(activity);
        boolean requested = shadow.recreateRequested;
        shadow.recreateRequested = false;
        return requested;
    }

    /** Runs a controller's recreate() as a relaunch (see the class comment). */
    static void relaunch(Runnable recreate) {
        relaunching = true;
        try {
            recreate.run();
        } finally {
            relaunching = false;
        }
    }

    @ForType(Activity.class)
    interface ActivityDirect {
        @Direct
        void makeVisible();
    }
}
