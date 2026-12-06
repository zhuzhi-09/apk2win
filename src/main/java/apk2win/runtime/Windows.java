package apk2win.runtime;

import android.graphics.Rect;
import android.util.DisplayMetrics;
import android.view.Gravity;
import android.view.View;
import android.view.WindowManager;
import java.util.ArrayList;
import java.util.List;
import org.robolectric.RuntimeEnvironment;
import org.robolectric.util.ReflectionHelpers;

/**
 * The app's on-screen windows (activity decors, dialogs, popups, toasts), read from
 * WindowManagerGlobal, which tracks every root view added through a WindowManager.
 */
final class Windows {
    /** One window: its root view and layout params; frame position on screen in px. */
    record Win(View root, WindowManager.LayoutParams params, int x, int y) {
        int width() {
            return root.getWidth();
        }

        int height() {
            return root.getHeight();
        }

        boolean contains(float px, float py) {
            return px >= x && py >= y && px < x + width() && py < y + height();
        }

        boolean hasFlag(int flag) {
            return params != null && (params.flags & flag) != 0;
        }

        boolean isActivityWindow() {
            return params != null && (params.type == WindowManager.LayoutParams.TYPE_BASE_APPLICATION
                    || params.type == WindowManager.LayoutParams.TYPE_APPLICATION_STARTING);
        }
    }

    private Windows() {}

    /** All attached, visible windows in z-order (bottom first). */
    static List<Win> all() {
        Object global = ReflectionHelpers.callStaticMethod(
                ReflectionHelpers.loadClass(Windows.class.getClassLoader(), "android.view.WindowManagerGlobal"),
                "getInstance");
        List<View> views = ReflectionHelpers.getField(global, "mViews");
        List<WindowManager.LayoutParams> params = ReflectionHelpers.getField(global, "mParams");
        DisplayMetrics dm = RuntimeEnvironment.getApplication().getResources().getDisplayMetrics();
        Rect screen = new Rect(0, 0, dm.widthPixels, dm.heightPixels);
        List<Win> out = new ArrayList<>();
        synchronized (ReflectionHelpers.getField(global, "mLock")) {
            for (int i = 0; i < views.size(); i++) {
                View root = views.get(i);
                if (!root.isAttachedToWindow() || root.getVisibility() != View.VISIBLE) continue;
                if (root.getWidth() <= 0 || root.getHeight() <= 0) continue;
                WindowManager.LayoutParams p = i < params.size() ? params.get(i) : null;
                int[] loc = new int[2];
                root.getLocationOnScreen(loc);
                Win w = new Win(root, p, loc[0], loc[1]);
                if (p != null && !w.isActivityWindow()) w = place(w, screen);
                out.add(w);
            }
        }
        return out;
    }

    /**
     * Robolectric does not apply window gravity (a centered dialog ends up at 0,0), so position
     * non-activity windows like WindowManager does, and record the result in the view's
     * AttachInfo so getLocationOnScreen() inside the window agrees with where it is drawn.
     */
    private static Win place(Win w, Rect screen) {
        WindowManager.LayoutParams p = w.params();
        Rect frame = new Rect();
        Gravity.apply(p.gravity, w.width(), w.height(), screen, p.x, p.y, frame, View.LAYOUT_DIRECTION_LTR);
        if (frame.left == w.x() && frame.top == w.y()) return w;
        Object attachInfo = ReflectionHelpers.getField(w.root(), "mAttachInfo");
        if (attachInfo != null) {
            ReflectionHelpers.setField(attachInfo, "mWindowLeft", frame.left);
            ReflectionHelpers.setField(attachInfo, "mWindowTop", frame.top);
        }
        return new Win(w.root(), p, frame.left, frame.top);
    }

    /**
     * What is on screen: the top activity's window and every window above it (its dialogs,
     * popups, toasts), bottom first. Covered activities' windows are left out.
     */
    static List<Win> visibleLayers(View topDecor) {
        List<Win> all = all();
        for (int i = all.size() - 1; i >= 0; i--) {
            if (all.get(i).root() == topDecor) return all.subList(i, all.size());
        }
        return all.isEmpty() ? all : all.subList(all.size() - 1, all.size());
    }

    static String describe(Win w) {
        WindowManager.LayoutParams p = w.params();
        return String.format("%s at %d,%d %dx%d type=%d flags=0x%x gravity=0x%x lp=%d,%d %dx%d dim=%s",
                w.root().getClass().getName(), w.x(), w.y(), w.width(), w.height(),
                p == null ? -1 : p.type, p == null ? 0 : p.flags, p == null ? 0 : p.gravity,
                p == null ? 0 : p.x, p == null ? 0 : p.y, p == null ? 0 : p.width, p == null ? 0 : p.height,
                p == null ? "-" : String.valueOf(p.dimAmount));
    }
}
