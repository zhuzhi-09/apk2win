// WkfbDemo: draw frames with Android's own Skia (android.graphics.Bitmap/Canvas/Paint) and
// push them to wkernel's /dev/wkfb, then paint a circle wherever the mouse is pressed.
//
// Run with:
//   wkernel.exe --rootfs android-rootfs --env CLASSPATH=/data/local/tmp/wkfb-demo.jar \
//       /system/bin/app_process64 /system/bin WkfbDemo
//
// Environment:
//   WKFB_DEMO_EXIT_MS=<n>   exit after n ms without input (for headless runs)
//   WKFB_DEMO_SIZE=<w>x<h>  frame size, default 480x320
//
// The reader runs on a daemon thread and the main thread only waits for it, so the process
// ends by returning from main (the same path `am help` takes). Calling System.exit() from
// the watchdog thread while the main thread sits in a blocking /dev/wkfb read does not
// terminate the process in wkernel: shutdown waits for a thread that never wakes up.

import android.graphics.Bitmap;
import android.graphics.Canvas;
import android.graphics.Color;
import android.graphics.Paint;
import android.graphics.Path;
import android.graphics.RectF;
import android.graphics.Typeface;

import java.io.FileInputStream;
import java.io.FileOutputStream;
import java.io.IOException;
import java.nio.ByteBuffer;

public final class WkfbDemo {
    static final String DEV = "/dev/wkfb";

    // Records pushed by wkernel's window thread: u32 kind, i32 x, i32 y, u32 code.
    static final int EVT_DOWN = 0;
    static final int EVT_MOVE = 1;
    static final int EVT_UP = 2;
    static final int EVT_KEY_DOWN = 3;
    static final int EVT_CLOSE = 4;
    static final int EVT_KEY_UP = 5;

    static final int MAX_TOUCH = 64;

    static int width = 480;
    static int height = 320;

    static Bitmap bitmap;
    static Canvas canvas;
    static Paint paint = new Paint();
    static ByteBuffer pixels;
    static FileOutputStream out;

    static final Object drawLock = new Object();
    static final Object doneLock = new Object();
    static boolean done = false;

    static int[] touchX = new int[MAX_TOUCH];
    static int[] touchY = new int[MAX_TOUCH];
    static int touchCount = 0;

    static int frames = 0;
    static long startedAt = System.currentTimeMillis();
    static volatile long lastActivity = System.currentTimeMillis();

    public static void main(String[] args) throws Exception {
        parseSize();
        System.out.println("[demo] java " + System.getProperty("java.vm.version")
                + " frame " + width + "x" + height);

        bitmap = Bitmap.createBitmap(width, height, Bitmap.Config.ARGB_8888);
        System.out.println("[demo] bitmap " + bitmap.getWidth() + "x" + bitmap.getHeight()
                + " rowBytes=" + bitmap.getRowBytes());
        bitmap.eraseColor(Color.TRANSPARENT);
        canvas = new Canvas(bitmap);
        System.out.println("[demo] canvas ok");
        pixels = ByteBuffer.allocate(width * height * 4);

        out = new FileOutputStream(DEV);
        System.out.println("[demo] " + DEV + " open for write");
        paint.setAntiAlias(true);

        synchronized (drawLock) {
            drawScene();
            pushFrame("first frame");
        }
        lastActivity = System.currentTimeMillis();

        startReader();

        long exitMs = -1;
        String exitEnv = System.getenv("WKFB_DEMO_EXIT_MS");
        if (exitEnv != null && exitEnv.trim().length() > 0) {
            exitMs = Long.parseLong(exitEnv.trim());
        }

        synchronized (doneLock) {
            while (!done) {
                doneLock.wait(200);
                if (exitMs > 0 && System.currentTimeMillis() - lastActivity > exitMs) {
                    System.out.println("[demo] idle for " + exitMs + " ms");
                    break;
                }
            }
        }
        System.out.println("[demo] exiting after " + frames + " frame(s) in "
                + (System.currentTimeMillis() - startedAt) + " ms");
        out.flush();
        // Returning from main lets AndroidRuntime tear the VM down. The reader thread is a
        // daemon, so its blocked read on /dev/wkfb does not keep the process alive.
    }

    /** Blocking reader on a daemon thread: repaint on every press/drag, stop on EVT_CLOSE. */
    static void startReader() {
        Thread t = new Thread(new Runnable() {
            public void run() {
                try {
                    FileInputStream in = new FileInputStream(DEV);
                    byte[] rec = new byte[16];
                    while (true) {
                        if (!readFully(in, rec, 16)) {
                            System.out.println("[demo] /dev/wkfb read returned EOF");
                            break;
                        }
                        int kind = (int) u32(rec, 0);
                        int x = i32(rec, 4);
                        int y = i32(rec, 8);
                        int code = (int) u32(rec, 12);
                        lastActivity = System.currentTimeMillis();
                        System.out.println("[demo] event kind=" + kind + " x=" + x
                                + " y=" + y + " code=" + code);
                        if (kind == EVT_CLOSE) {
                            break;
                        }
                        if (kind == EVT_DOWN || kind == EVT_MOVE) {
                            synchronized (drawLock) {
                                addTouch(Math.max(0, Math.min(width - 1, x)),
                                        Math.max(0, Math.min(height - 1, y)));
                                drawScene();
                                pushFrame("touch kind=" + kind + " @" + x + "," + y);
                            }
                        } else if (kind == EVT_KEY_DOWN) {
                            synchronized (drawLock) {
                                touchCount = 0;
                                drawScene();
                                pushFrame("key down code=" + code);
                            }
                        }
                    }
                    in.close();
                } catch (Throwable e) {
                    System.out.println("[demo] reader failed: " + e);
                }
                synchronized (doneLock) {
                    done = true;
                    doneLock.notifyAll();
                }
            }
        }, "wkfb-reader");
        t.setDaemon(true);
        t.start();
    }

    static void parseSize() {
        String s = System.getenv("WKFB_DEMO_SIZE");
        if (s == null || s.length() == 0) {
            return;
        }
        int sep = s.indexOf('x');
        if (sep <= 0) {
            return;
        }
        try {
            int w = Integer.parseInt(s.substring(0, sep).trim());
            int h = Integer.parseInt(s.substring(sep + 1).trim());
            if (w >= 16 && h >= 16 && w <= 2048 && h <= 2048) {
                width = w;
                height = h;
            }
        } catch (NumberFormatException e) {
            System.out.println("[demo] bad WKFB_DEMO_SIZE: " + s);
        }
    }

    static void addTouch(int x, int y) {
        if (touchCount == MAX_TOUCH) {
            // Drop the oldest mark so the newest touches stay visible.
            System.arraycopy(touchX, 1, touchX, 0, MAX_TOUCH - 1);
            System.arraycopy(touchY, 1, touchY, 0, MAX_TOUCH - 1);
            touchCount--;
        }
        touchX[touchCount] = x;
        touchY[touchCount] = y;
        touchCount++;
    }

    /** Everything drawn here goes through libhwui's SkiaCanvas onto an SkBitmap. */
    static void drawScene() {
        canvas.drawColor(Color.rgb(24, 28, 38));
        System.out.println("[demo]   drawColor ok");

        // Filled rounded rect.
        paint.setStyle(Paint.Style.FILL);
        paint.setColor(Color.rgb(233, 120, 60));
        RectF r = new RectF(24, 24, 200, 120);
        canvas.drawRoundRect(r, 18, 18, paint);
        System.out.println("[demo]   roundRect ok");

        // Filled circle with a stroke on top.
        paint.setColor(Color.rgb(60, 200, 190));
        canvas.drawCircle(300, 90, 52, paint);
        paint.setStyle(Paint.Style.STROKE);
        paint.setStrokeWidth(6);
        paint.setColor(Color.rgb(250, 250, 250));
        canvas.drawCircle(300, 90, 62, paint);

        // Straight line and an outlined rect.
        paint.setStrokeWidth(5);
        paint.setColor(Color.rgb(120, 170, 255));
        canvas.drawLine(24, 150, width - 24, 150, paint);
        paint.setColor(Color.rgb(120, 240, 140));
        paint.setStrokeWidth(3);
        canvas.drawRect(24, 170, width - 24, height - 60, paint);
        System.out.println("[demo]   line+rect ok");

        // A path (triangle) to exercise SkPath filling.
        Path p = new Path();
        p.moveTo(width / 2f, 176);
        p.lineTo(width / 2f + 46, height - 96);
        p.lineTo(width / 2f - 46, height - 96);
        p.close();
        paint.setStyle(Paint.Style.FILL);
        paint.setColor(Color.rgb(255, 210, 80));
        canvas.drawPath(p, paint);
        System.out.println("[demo]   path ok");

        // Text: needs the system fonts, minikin and a working SkFontMgr.
        paint.setStyle(Paint.Style.FILL);
        paint.setColor(Color.WHITE);
        System.out.println("[demo]   typeface create");
        Typeface tf = Typeface.create("sans-serif", Typeface.NORMAL);
        System.out.println("[demo]   typeface = " + tf);
        paint.setTypeface(tf);
        paint.setTextSize(38);
        System.out.println("[demo]   setTextSize ok");
        float mw = paint.measureText("wkernel + Skia");
        System.out.println("[demo]   measureText ok " + mw);
        canvas.drawText("wkernel + Skia", 26, height - 22, paint);
        System.out.println("[demo]   drawText ok");

        paint.setTextSize(20);
        paint.setColor(Color.rgb(170, 180, 200));
        String info = frames + "f " + width + "x" + height;
        canvas.drawText(info, width - 22 - paint.measureText(info), height - 22, paint);

        // Touch marks on top of everything.
        paint.setStyle(Paint.Style.FILL);
        paint.setColor(Color.argb(220, 255, 60, 60));
        for (int i = 0; i < touchCount; i++) {
            canvas.drawCircle(touchX[i], touchY[i], 18, paint);
        }
    }

    static void pushFrame(String why) throws IOException {
        long t0 = System.currentTimeMillis();
        pixels.clear();
        bitmap.copyPixelsToBuffer(pixels);

        byte[] hdr = new byte[16];
        hdr[0] = 'W';
        hdr[1] = 'K';
        hdr[2] = 'F';
        hdr[3] = 'B';
        putU32(hdr, 4, width);
        putU32(hdr, 8, height);
        putU32(hdr, 12, 1);

        out.write(hdr);
        out.write(pixels.array(), 0, width * height * 4);
        out.flush();
        frames++;
        System.out.println("[demo] frame " + frames + " (" + why + ") first=0x"
                + Integer.toHexString(pixels.getInt(0)) + " " + (System.currentTimeMillis() - t0)
                + " ms");
    }

    static boolean readFully(FileInputStream in, byte[] buf, int len) throws IOException {
        int got = 0;
        while (got < len) {
            int n = in.read(buf, got, len - got);
            if (n < 0) {
                return got > 0;
            }
            got += n;
        }
        return true;
    }

    static void putU32(byte[] b, int off, int v) {
        b[off] = (byte) (v & 0xff);
        b[off + 1] = (byte) ((v >> 8) & 0xff);
        b[off + 2] = (byte) ((v >> 16) & 0xff);
        b[off + 3] = (byte) ((v >> 24) & 0xff);
    }

    static long u32(byte[] b, int off) {
        return (b[off] & 0xffL)
                | ((b[off + 1] & 0xffL) << 8)
                | ((b[off + 2] & 0xffL) << 16)
                | ((b[off + 3] & 0xffL) << 24);
    }

    static int i32(byte[] b, int off) {
        return (int) u32(b, off);
    }
}
