package apk2win.runtime;

import android.graphics.Bitmap;
import android.graphics.Canvas;
import android.graphics.PixelFormat;
import android.graphics.Rect;
import android.graphics.RectF;
import android.view.Surface;
import android.view.SurfaceHolder;
import android.view.SurfaceView;
import android.view.View;
import android.view.ViewGroup;
import android.view.ViewParent;
import java.util.ArrayList;
import java.util.concurrent.CopyOnWriteArrayList;
import java.util.IdentityHashMap;
import java.util.List;
import java.util.Map;

/**
 * SurfaceViews that native code draws into (EGL window surfaces, ANativeWindow_lock).
 *
 * Robolectric never creates a SurfaceView's surface, so its SurfaceHolder callbacks never run.
 * Here a shown SurfaceView gets them (created and changed with its size, destroyed when it goes
 * away); its Surface gets an id, which ANativeWindow_fromSurface reports to native code; and the
 * frames native code posts for that id, or the app draws with lockCanvas, are drawn where the
 * view is. As on Android the surface
 * is under the window, so views drawn after the SurfaceView are drawn again on top of the frame.
 * Main thread only, except {@link #idOf}.
 */
final class GlSurfaces {
    private static final class Entry {
        final long id;
        SurfaceView view;
        int w, h;
        boolean created;
        Bitmap bitmap;
        int[] pixels;
        long seq = -1;
        long nativeAt;

        Entry(long id) {
            this.id = id;
        }
    }

    private static final Map<Surface, Entry> bySurface = new IdentityHashMap<>();
    private static volatile boolean canvasPosted;
    private static long nextId = 1;
    private static long lastSeq = -1;

    private GlSurfaces() {}

    /** The id of a Surface; any thread (native code asks from the thread that renders). */
    static long idOf(Surface surface) {
        return entry(surface).id;
    }

    private static Entry entry(Surface surface) {
        synchronized (bySurface) {
            return bySurface.computeIfAbsent(surface, s -> new Entry(nextId++));
        }
    }

    private static List<Entry> entries() {
        synchronized (bySurface) {
            return new ArrayList<>(bySurface.values());
        }
    }

    /**
     * Runs the surface lifecycle of the SurfaceViews in these windows and reports whether
     * native code posted a frame since the last call.
     */
    static boolean update(List<Windows.Win> layers) {
        if (!NativeBridge.loaded()) return false;
        List<SurfaceView> shown = new ArrayList<>();
        for (Windows.Win layer : layers) collect(layer.root(), shown);
        for (Entry e : entries()) {
            if (e.created && !shown.contains(e.view)) {
                e.created = false;
                for (SurfaceHolder.Callback cb : callbacks(e.view)) cb.surfaceDestroyed(e.view.getHolder());
            }
        }
        for (SurfaceView v : shown) {
            int w = v.getWidth(), h = v.getHeight();
            if (w <= 0 || h <= 0) continue;
            SurfaceHolder holder = v.getHolder();
            Entry e = entry(holder.getSurface());
            e.view = v;
            if (e.created && w == e.w && h == e.h) continue;
            boolean first = !e.created;
            e.created = true;
            e.w = w;
            e.h = h;
            NativeBridge.surfaceSize(e.id, w, h);
            if (holder instanceof Holder ours) ours.frame.set(0, 0, w, h);
            for (SurfaceHolder.Callback cb : callbacks(v)) {
                if (first) cb.surfaceCreated(holder);
                cb.surfaceChanged(holder, PixelFormat.RGBA_8888, w, h);
            }
        }
        long seq = NativeBridge.frameSeq();
        boolean changed = seq != lastSeq || canvasPosted;
        canvasPosted = false;
        lastSeq = seq;
        return changed;
    }

    private static void collect(View v, List<SurfaceView> out) {
        if (v.getVisibility() != View.VISIBLE) return;
        if (v instanceof SurfaceView sv) out.add(sv);
        if (v instanceof ViewGroup g) {
            for (int i = 0; i < g.getChildCount(); i++) collect(g.getChildAt(i), out);
        }
    }

    private static List<SurfaceHolder.Callback> callbacks(SurfaceView v) {
        return v.getHolder() instanceof Holder h ? h.callbacks : List.of();
    }

    /** Draws the latest frames of the SurfaceViews in this window, which was just drawn. */
    static void drawOver(View root, Canvas canvas) {
        if (!NativeBridge.loaded()) return;
        for (Entry e : entries()) {
            if (!e.created || e.view.getRootView() != root) continue;
            if (e.seq != lastSeq) {
                long size = NativeBridge.frameSize(e.id);
                int fw = (int) (size >>> 32), fh = (int) size;
                if (fw <= 0 || fh <= 0) continue;
                if (e.pixels == null || e.pixels.length < fw * fh) e.pixels = new int[fw * fh];
                if (!NativeBridge.copyFrame(e.id, e.pixels)) continue;
                if (e.bitmap == null || e.bitmap.getWidth() != fw || e.bitmap.getHeight() != fh) {
                    e.bitmap = Bitmap.createBitmap(fw, fh, Bitmap.Config.ARGB_8888);
                }
                e.bitmap.setPixels(e.pixels, 0, fw, 0, 0, fw, fh);
                e.seq = lastSeq;
                e.nativeAt = System.nanoTime();
            }
            Bitmap frame = e.bitmap;
            if (e.view.getHolder() instanceof Holder h) {
                synchronized (h) {
                    if (h.front != null && h.postedAt > e.nativeAt) frame = h.front;
                }
            }
            if (frame == null) continue;
            float[] at = origin(e.view, root);
            synchronized (e.view.getHolder()) {
                canvas.drawBitmap(frame, null, new RectF(at[0], at[1], at[0] + e.view.getWidth(), at[1] + e.view.getHeight()), null);
            }
            drawAbove(e.view, root, canvas);
        }
    }

    /** Where a view's top-left corner is in its window. */
    private static float[] origin(View v, View root) {
        float x = 0, y = 0;
        View cur = v;
        while (cur != root) {
            x += cur.getLeft() + cur.getTranslationX();
            y += cur.getTop() + cur.getTranslationY();
            ViewParent p = cur.getParent();
            if (!(p instanceof View pv)) break;
            x -= pv.getScrollX();
            y -= pv.getScrollY();
            cur = pv;
        }
        return new float[] {x, y};
    }

    /** Draws again the views that come after this one in drawing order, at every level up. */
    private static void drawAbove(View v, View root, Canvas canvas) {
        View child = v;
        while (child != root && child.getParent() instanceof ViewGroup parent) {
            float[] at = origin(parent, root);
            for (int j = parent.indexOfChild(child) + 1; j < parent.getChildCount(); j++) {
                View c = parent.getChildAt(j);
                if (c.getVisibility() != View.VISIBLE) continue;
                canvas.save();
                canvas.translate(at[0] + c.getLeft() + c.getTranslationX() - parent.getScrollX(),
                        at[1] + c.getTop() + c.getTranslationY() - parent.getScrollY());
                c.draw(canvas);
                canvas.restore();
            }
            child = parent;
        }
    }

    /** The SurfaceHolder of every SurfaceView (see ShadowSurfaceViewHolder). */
    static final class Holder implements SurfaceHolder {
        final List<Callback> callbacks = new CopyOnWriteArrayList<>();
        final Rect frame = new Rect();
        private Surface surface;
        private Bitmap back;
        private Canvas backCanvas;
        /** The last frame drawn with lockCanvas; guarded by this. */
        Bitmap front;
        long postedAt;

        @Override public void addCallback(Callback cb) {
            if (!callbacks.contains(cb)) callbacks.add(cb);
        }
        @Override public void removeCallback(Callback cb) {
            callbacks.remove(cb);
        }
        @Override public boolean isCreating() {
            return false;
        }
        @Override public void setType(int type) {}
        @Override public void setFixedSize(int width, int height) {}
        @Override public void setSizeFromLayout() {}
        @Override public void setFormat(int format) {}
        @Override public void setKeepScreenOn(boolean screenOn) {}

        @Override public synchronized Surface getSurface() {
            if (surface == null) surface = org.robolectric.util.ReflectionHelpers.callConstructor(Surface.class);
            return surface;
        }

        @Override public Rect getSurfaceFrame() {
            return new Rect(frame);
        }

        @Override public Canvas lockCanvas() {
            return lockCanvas(null);
        }

        @Override public Canvas lockHardwareCanvas() {
            return lockCanvas(null);
        }

        @Override public Canvas lockCanvas(Rect dirty) {
            int w = frame.width(), h = frame.height();
            if (w <= 0 || h <= 0) return null;
            if (back == null || back.getWidth() != w || back.getHeight() != h) {
                back = Bitmap.createBitmap(w, h, Bitmap.Config.ARGB_8888);
                backCanvas = new Canvas(back);
                synchronized (this) {
                    // Like a buffer queue, the next frame starts from the last one.
                    if (front != null) backCanvas.drawBitmap(front, 0, 0, null);
                }
            }
            return backCanvas;
        }

        @Override public void unlockCanvasAndPost(Canvas canvas) {
            if (canvas != backCanvas || back == null) return;
            synchronized (this) {
                if (front == null || front.getWidth() != back.getWidth() || front.getHeight() != back.getHeight()) {
                    front = Bitmap.createBitmap(back.getWidth(), back.getHeight(), Bitmap.Config.ARGB_8888);
                }
                new Canvas(front).drawBitmap(back, 0, 0, null);
                postedAt = System.nanoTime();
            }
            canvasPosted = true;
        }
    }
}
