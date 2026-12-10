package apk2win.runtime;

import android.graphics.Bitmap;
import android.graphics.Canvas;
import android.view.View;
import android.view.ViewTreeObserver;
import android.view.WindowManager;
import java.nio.IntBuffer;
import java.util.ArrayList;
import java.util.Collections;
import java.util.List;
import java.util.Set;
import java.util.WeakHashMap;

/**
 * Composites the visible windows with Skia into a bitmap and hands it to the Swing window, but
 * only when something changed: a window root was invalidated or needs layout, the window set or
 * a window's position/size changed, or a ViewRootImpl draw pass ran. An idle app costs no draws.
 */
final class Renderer {
    /** Redraw at least this often even if nothing looks dirty (safety net). */
    private static final long MAX_IDLE_MS = 1000;

    private Bitmap bitmap;
    private Canvas canvas;
    private List<Long> lastSignature = List.of();
    private long lastDrawAt;
    private volatile boolean drawRequested = true;
    private final Set<View> observed = Collections.newSetFromMap(new WeakHashMap<>());
    private final ViewTreeObserver.OnDrawListener onDraw = () -> drawRequested = true;

    // Stats since the last report.
    int draws;
    long drawNanos;
    long transferNanos;

    Bitmap lastFrame() {
        return bitmap;
    }

    /** Draws a new frame if needed; returns whether one was produced. */
    boolean render(View topDecor, ScreenWindow window) throws Exception {
        int w = topDecor.getWidth();
        int h = topDecor.getHeight();
        if (w <= 0 || h <= 0) return false;
        List<Windows.Win> layers = Windows.visibleLayers(topDecor);
        for (Windows.Win layer : layers) {
            if (observed.add(layer.root())) layer.root().getViewTreeObserver().addOnDrawListener(onDraw);
        }

        boolean newFrame = GlSurfaces.update(layers);
        List<Long> signature = signature(layers);
        boolean sizeChanged = bitmap == null || bitmap.getWidth() != w || bitmap.getHeight() != h;
        boolean dirty = drawRequested || newFrame || sizeChanged || !signature.equals(lastSignature)
                || System.currentTimeMillis() - lastDrawAt > MAX_IDLE_MS;
        for (int i = 0; i < layers.size() && !dirty; i++) {
            View root = layers.get(i).root();
            dirty = root.isDirty() || root.isLayoutRequested();
        }
        if (!dirty) return false;

        long t0 = System.nanoTime();
        drawRequested = false;
        lastSignature = signature;
        lastDrawAt = System.currentTimeMillis();
        if (sizeChanged) {
            bitmap = Bitmap.createBitmap(w, h, Bitmap.Config.ARGB_8888);
            canvas = new Canvas(bitmap);
        }
        bitmap.eraseColor(0xFFFFFFFF);
        for (Windows.Win layer : layers) {
            if (layer.hasFlag(WindowManager.LayoutParams.FLAG_DIM_BEHIND)) {
                int alpha = Math.round(255 * Math.max(0f, Math.min(1f, layer.params().dimAmount)));
                canvas.drawColor(alpha << 24);
            }
            setDrawingTime(layer.root());
            canvas.save();
            canvas.translate(layer.x(), layer.y());
            layer.root().draw(canvas);
            GlSurfaces.drawOver(layer.root(), canvas);
            canvas.restore();
        }
        long t1 = System.nanoTime();
        Bitmap frame = bitmap;
        window.renderFrame(w, h, pixels -> copyOpaque(frame, pixels));
        long t2 = System.nanoTime();
        draws++;
        drawNanos += t1 - t0;
        transferNanos += t2 - t1;
        return true;
    }

    /**
     * Legacy view animations (android.view.animation.Animation, used by fragment transactions)
     * advance by {@code View.getDrawingTime()}, i.e. {@code AttachInfo.mDrawingTime}, which
     * ViewRootImpl sets before each of its own draws. We draw the decor directly, so without this
     * the time stays 0 and an animation sits on its first frame forever: Breezy's main fragment
     * stayed translated off screen after coming back from the locations list (black screen).
     */
    private static void setDrawingTime(View root) {
        Object attachInfo = org.robolectric.util.ReflectionHelpers.getField(root, "mAttachInfo");
        if (attachInfo != null) {
            org.robolectric.util.ReflectionHelpers.setField(attachInfo, "mDrawingTime", android.os.SystemClock.uptimeMillis());
        }
    }

    /** Whether raw bitmap memory, read as native ints, has R and B swapped vs 0xRRGGBB. */
    private static Boolean rawIsSwapped;

    /**
     * Copies an opaque frame into 0xRRGGBB ints. Faster than getPixels(), which un-premultiplies
     * every pixel; frames are always opaque (drawn over white), so the raw bytes can be used.
     * Their channel order depends on the Skia build (BGRA on x86 hosts, RGBA on devices), so it
     * is probed once.
     */
    private static void copyOpaque(Bitmap frame, int[] out) {
        if (rawIsSwapped == null) rawIsSwapped = probeSwapped();
        // A wrapped int[] is in native byte order.
        frame.copyPixelsToBuffer(IntBuffer.wrap(out));
        if (rawIsSwapped) {
            for (int i = 0; i < out.length; i++) {
                int v = out[i];
                out[i] = ((v & 0xff) << 16) | (v & 0xff00) | ((v >> 16) & 0xff);
            }
        }
    }

    private static boolean probeSwapped() {
        Bitmap probe = Bitmap.createBitmap(1, 1, Bitmap.Config.ARGB_8888);
        probe.eraseColor(0xFFFF0000); // opaque red
        int[] px = new int[1];
        probe.copyPixelsToBuffer(IntBuffer.wrap(px));
        probe.recycle();
        boolean swapped = (px[0] & 0xffffff) == 0x0000ff;
        if (!swapped && (px[0] & 0xffffff) != 0xff0000) {
            System.err.println("[apk2win] unexpected bitmap pixel layout " + Integer.toHexString(px[0]));
        }
        return swapped;
    }

    /** Identity, position and size of each layer; a change means the screen must be redrawn. */
    private static List<Long> signature(List<Windows.Win> layers) {
        List<Long> s = new ArrayList<>(layers.size() * 3);
        for (Windows.Win l : layers) {
            s.add((long) System.identityHashCode(l.root()));
            s.add(((long) l.x() << 32) | (l.y() & 0xffffffffL));
            s.add(((long) l.width() << 32) | (l.height() & 0xffffffffL));
        }
        return s;
    }
}
