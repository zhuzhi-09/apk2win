package x86dbt;

import android.app.ActivityManager;
import android.app.TaskStackListener;
import android.content.ComponentName;
import android.content.Context;
import android.content.pm.ActivityInfo;
import android.content.pm.ApplicationInfo;
import android.content.pm.PackageManager;
import android.content.res.Configuration;
import android.content.res.Resources;
import android.graphics.Bitmap;
import android.graphics.Canvas;
import android.graphics.PixelFormat;
import android.graphics.drawable.Drawable;
import android.hardware.HardwareBuffer;
import android.hardware.display.DisplayManager;
import android.hardware.display.VirtualDisplay;
import android.media.Image;
import android.media.ImageReader;
import android.os.Handler;
import android.os.HandlerThread;
import android.os.SystemClock;
import android.util.Log;
import android.view.InputDevice;
import android.view.InputEvent;
import android.view.MotionEvent;
import java.io.FileDescriptor;
import java.lang.reflect.Constructor;
import java.lang.reflect.Method;
import java.nio.ByteBuffer;
import java.nio.ByteOrder;
import java.nio.charset.StandardCharsets;
import java.util.ArrayDeque;
import java.util.Arrays;
import java.util.HashMap;
import java.util.HashSet;
import java.util.Map;
import java.util.Set;

/**
 * A window of Windows for every app: each gets a display of its own, whose pictures go to the window's process
 * (linux_windows.inc). An app that starts on the main screen, where the launcher is, moves to a new display right
 * away. Everything here happens on one thread, except for touches and pictures.
 */
final class Windows extends TaskStackListener {
    static final String TAG = Desktop.TAG;
    // Messages, as in linux_link.inc.
    static final int OPEN = 30, ICON = 31, CLOSED = 32, FRONT = 33, TURN = 34, MODE = 35, HIDE = 36;
    static final int TOUCH = 40, FOCUS = 41, CLOSE = 42, RESIZE = 43, CONFIG = 44, WHEEL = 45, SET_MODE = 46;
    /** What stays on the main screen. */
    static final Set<String> STAY = new HashSet<>(Arrays.asList("android", "com.android.systemui", "com.google.android.permissioncontroller", "com.android.permissioncontroller",
            "com.google.android.apps.nexuslauncher", "com.android.launcher3", "com.google.android.packageinstaller", "com.android.packageinstaller"));

    static native boolean present(int link, int display, HardwareBuffer picture);

    /** One app on its display. */
    final class Window {
        int display, task, width, height;
        String pkg;
        VirtualDisplay screen;
        ImageReader reader;
        final ArrayDeque<Image> held = new ArrayDeque<>(); // what the window may still be drawing

        ImageReader reader(int w, int h) {
            ImageReader r = ImageReader.newInstance(w, h, PixelFormat.RGBA_8888, 5, HardwareBuffer.USAGE_GPU_SAMPLED_IMAGE);
            r.setOnImageAvailableListener(this::picture, pictures);
            return r;
        }
        void picture(ImageReader from) {
            if (from != reader) return;
            Image i;
            try { i = from.acquireLatestImage(); } catch (IllegalStateException e) { return; }
            if (i == null) return;
            HardwareBuffer b = i.getHardwareBuffer();
            if (b != null) { present(link, display, b); b.close(); }
            held.add(i);
            while (held.size() > 2) held.remove().close();
        }
        void resize(int w, int h, int dpi) {
            if (w == width && h == height) return;
            width = w; height = h;
            ImageReader old = reader;
            reader = reader(w, h);
            screen.resize(w, h, dpi);
            screen.setSurface(reader.getSurface());
            pictures.post(() -> { for (Image i : held) i.close(); held.clear(); old.close(); });
        }
        void release() {
            byDisplay.remove(display);
            byTask.remove(task);
            screen.release();
            ImageReader old = reader;
            reader = null;
            pictures.post(() -> { for (Image i : held) i.close(); held.clear(); if (old != null) old.close(); });
            send(CLOSED, display);
        }
    }

    private final Context context; // the shell's
    private final Handler main, pictures;
    private final FileDescriptor to;
    private final int link;
    private final Object tasks, input; // IActivityTaskManager, InputManagerGlobal
    private final Method inject, setDisplay;
    private final DisplayManager displays;
    private final Map<Integer, Window> byDisplay = new HashMap<>(), byTask = new HashMap<>();
    private boolean on;
    private int width, height, dpi; // of a new window; 0: not known yet

    Windows(Context context, Handler main, FileDescriptor to) throws Exception {
        this.context = context;
        this.main = main;
        this.to = to;
        link = (int) FileDescriptor.class.getMethod("getInt$").invoke(to);
        System.load("/system/lib64/libx86dbt_desktop.so");
        HandlerThread t = new HandlerThread("pictures", android.os.Process.THREAD_PRIORITY_DISPLAY);
        t.start();
        pictures = new Handler(t.getLooper());
        tasks = Class.forName("android.app.ActivityTaskManager").getMethod("getService").invoke(null);
        input = Class.forName("android.hardware.input.InputManagerGlobal").getMethod("getInstance").invoke(null);
        inject = input.getClass().getMethod("injectInputEvent", InputEvent.class, int.class);
        setDisplay = InputEvent.class.getMethod("setDisplayId", int.class);
        Constructor<DisplayManager> k = DisplayManager.class.getDeclaredConstructor(Context.class);
        k.setAccessible(true);
        displays = k.newInstance(context);
        on = !"0".equals(Desktop.property("persist.x86dbt.windows"));
        call("registerTaskStackListener", this);
        send(MODE, on ? 1 : 0);
    }

    /** A method of IActivityTaskManager by its name; they have only one each. */
    private Object call(String name, Object... args) {
        for (Method m : tasks.getClass().getMethods()) if (m.getName().equals(name) && m.getParameterCount() == args.length) {
            try { m.setAccessible(true); return m.invoke(tasks, args); } catch (Exception e) { Log.w(TAG, name, e.getCause() != null ? e.getCause() : e); return null; }
        }
        Log.w(TAG, "there is no " + name);
        return null;
    }
    private static int field(Object o, String name) {
        for (Class<?> c = o.getClass(); c != null; c = c.getSuperclass()) try { java.lang.reflect.Field f = c.getDeclaredField(name); f.setAccessible(true); return f.getInt(o); } catch (Exception e) { /* further up */ }
        return -1;
    }

    // ---- To the window ----
    private void send(int type, int... v) { send(type, new byte[0], v); }
    private void send(int type, byte[] data, int... v) {
        ByteBuffer m = ByteBuffer.allocateDirect(4 + 4 * v.length + data.length).order(ByteOrder.LITTLE_ENDIAN);
        m.putInt(type);
        for (int x : v) m.putInt(x);
        m.put(data).flip();
        try { android.system.Os.write(to, m); } catch (Exception e) { Log.w(TAG, "cannot send", e); }
    }
    private void introduce(Window w, String pkg) {
        String label = pkg;
        try {
            PackageManager pm = context.getPackageManager();
            ApplicationInfo a = pm.getApplicationInfo(pkg, 0);
            Resources r = pm.getResourcesForApplication(a); // in the language of the system, which this process does not follow
            Configuration c = new Configuration(r.getConfiguration());
            Object am = Class.forName("android.app.ActivityManager").getMethod("getService").invoke(null);
            Method get = am.getClass().getMethod("getConfiguration");
            get.setAccessible(true);
            c.setLocales(((Configuration) get.invoke(am)).getLocales());
            r.updateConfiguration(c, r.getDisplayMetrics());
            label = a.labelRes != 0 ? r.getText(a.labelRes).toString() : pm.getApplicationLabel(a).toString();
            byte[] p = pkg.getBytes(StandardCharsets.UTF_8), l = label.getBytes(StandardCharsets.UTF_8), all = Arrays.copyOf(p, p.length + l.length);
            System.arraycopy(l, 0, all, p.length, l.length);
            send(OPEN, all, w.display, w.width, w.height, p.length);
            Drawable d = pm.getApplicationIcon(a);
            Bitmap b = Bitmap.createBitmap(64, 64, Bitmap.Config.ARGB_8888);
            d.setBounds(0, 0, 64, 64);
            d.draw(new Canvas(b));
            int[] px = new int[64 * 64];
            b.getPixels(px, 0, 64, 0, 0, 64, 64);
            ByteBuffer bytes = ByteBuffer.allocate(px.length * 4).order(ByteOrder.LITTLE_ENDIAN);
            bytes.asIntBuffer().put(px);
            send(ICON, bytes.array(), w.display, 64);
        } catch (Exception e) { Log.w(TAG, "no name for " + pkg, e); }
    }

    // ---- From Android ----
    @Override public void onTaskMovedToFront(ActivityManager.RunningTaskInfo info) { main.post(() -> front(info)); }
    @Override public void onTaskMovedToBack(ActivityManager.RunningTaskInfo info) {
        main.post(() -> { Window w = byTask.get(info.taskId); if (w != null && field(info, "displayId") == w.display) send(HIDE, w.display); });
    }
    @Override public void onTaskRemoved(int task) { main.post(() -> { Window w = byTask.get(task); if (w != null) w.release(); }); }

    @Override public void onActivityRequestedOrientationChanged(int task, int o) { // a video in full screen, for example
        main.post(() -> { Window w = byTask.get(task); if (w != null) send(TURN, w.display, wide(o) ? 1 : 0); });
    }

    private void front(ActivityManager.RunningTaskInfo info) {
        int display = field(info, "displayId");
        Window w = byTask.get(info.taskId);
        ComponentName name = info.baseActivity != null ? info.baseActivity : info.topActivity;
        if (display != 0) {
            if (w != null && w.display == display) { send(FRONT, display); return; }
            // Another app that this one has started gets its own window, too. More tasks of the same app stay with it.
            Window host = byDisplay.get(display);
            if (w == null && (host == null || name == null || name.getPackageName().equals(host.pkg))) return;
        }
        if (w != null) { // somebody started it from the main screen again
            call("moveRootTaskToDisplay", info.taskId, w.display);
            send(FRONT, w.display);
            return;
        }
        if (!on || width == 0 || name == null || field(info, "topActivityType") != 1 || STAY.contains(name.getPackageName())) return;
        w = new Window();
        w.task = info.taskId;
        w.pkg = name.getPackageName();
        w.width = width;
        w.height = height;
        if (wide(info)) { w.width = height; w.height = width; }
        w.reader = w.reader(w.width, w.height);
        // Public, presentation, its own content only, touch, content goes with it, trusted, own group, always unlocked.
        w.screen = displays.createVirtualDisplay("x86dbt:" + name.getPackageName(), w.width, w.height, dpi, w.reader.getSurface(), 1 | 2 | 8 | 1 << 6 | 1 << 8 | 1 << 10 | 1 << 11 | 1 << 12);
        w.display = w.screen.getDisplay().getDisplayId();
        byDisplay.put(w.display, w);
        byTask.put(w.task, w);
        introduce(w, name.getPackageName());
        try { // the input method belongs to the same display, or it would not learn where the cursor is
            Object wm = Class.forName("android.view.WindowManagerGlobal").getMethod("getWindowManagerService").invoke(null);
            Method policy = wm.getClass().getMethod("setDisplayImePolicy", int.class, int.class);
            policy.setAccessible(true);
            policy.invoke(wm, w.display, 0);
        } catch (Exception e) { Log.w(TAG, "input method", e); }
        call("moveRootTaskToDisplay", w.task, w.display);
        call("focusTopTask", w.display);
    }
    private static boolean wide(ActivityManager.RunningTaskInfo info) {
        try {
            ActivityInfo a = (ActivityInfo) info.getClass().getField("topActivityInfo").get(info);
            return a != null && wide(a.screenOrientation);
        } catch (Exception e) { return false; }
    }
    private static boolean wide(int o) {
        return o == ActivityInfo.SCREEN_ORIENTATION_LANDSCAPE || o == ActivityInfo.SCREEN_ORIENTATION_SENSOR_LANDSCAPE || o == ActivityInfo.SCREEN_ORIENTATION_REVERSE_LANDSCAPE || o == ActivityInfo.SCREEN_ORIENTATION_USER_LANDSCAPE;
    }

    // ---- From the window ----
    private long down;
    /** On the thread that reads: touches should not wait. */
    private void touch(int source, int display, int action, float x, float y, float wheel) {
        long now = SystemClock.uptimeMillis();
        if (action == MotionEvent.ACTION_DOWN) down = now;
        MotionEvent.PointerProperties p = new MotionEvent.PointerProperties();
        p.id = 0;
        p.toolType = source == InputDevice.SOURCE_MOUSE ? MotionEvent.TOOL_TYPE_MOUSE : MotionEvent.TOOL_TYPE_FINGER;
        MotionEvent.PointerCoords c = new MotionEvent.PointerCoords();
        c.x = x; c.y = y; c.pressure = action == MotionEvent.ACTION_UP ? 0 : 1; c.size = 1;
        c.setAxisValue(MotionEvent.AXIS_VSCROLL, wheel);
        MotionEvent e = MotionEvent.obtain(source == InputDevice.SOURCE_MOUSE ? now : down, now, action, 1, new MotionEvent.PointerProperties[] {p}, new MotionEvent.PointerCoords[] {c}, 0, 0, 1, 1, 0, 0, source, 0);
        try {
            setDisplay.invoke(e, display);
            inject.invoke(input, e, 0);
        } catch (Exception x2) { Log.w(TAG, "touch", x2); }
        e.recycle();
    }

    /** False: not for this class. */
    boolean message(int type, ByteBuffer m) {
        if (type < TOUCH || type > SET_MODE) return false;
        int[] v = new int[m.remaining() / 4];
        m.asIntBuffer().get(v);
        if (type == TOUCH) touch(InputDevice.SOURCE_TOUCHSCREEN, v[0], v[1], v[2], v[3], 0);
        else if (type == WHEEL) touch(InputDevice.SOURCE_MOUSE, v[0], MotionEvent.ACTION_SCROLL, v[1], v[2], v[3] / 120f);
        else main.post(() -> command(type, v));
        return true;
    }
    private void command(int type, int[] v) {
        Window w = v.length > 0 ? byDisplay.get(v[0]) : null;
        switch (type) {
        case FOCUS: call("focusTopTask", v[0]); break;
        case CLOSE: if (w != null) { call("removeTask", w.task); if (byDisplay.containsKey(w.display)) w.release(); } break;
        case RESIZE: if (w != null) w.resize(v[1], v[2], v[3]); break;
        case CONFIG: width = v[0]; height = v[1]; dpi = v[2]; break;
        case SET_MODE:
            on = v[0] != 0;
            try { Class.forName("android.os.SystemProperties").getMethod("set", String.class, String.class).invoke(null, "persist.x86dbt.windows", on ? "1" : "0"); } catch (Exception e) { Log.w(TAG, "mode", e); }
            if (!on) for (Window x : byDisplay.values().toArray(new Window[0])) { call("moveRootTaskToDisplay", x.task, 0); x.release(); }
            send(MODE, on ? 1 : 0);
            break;
        }
    }
}
