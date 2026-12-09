package apk2win.runtime;

import android.app.Activity;
import android.graphics.Bitmap;
import android.view.View;
import android.view.ViewGroup;
import android.widget.TextView;
import java.awt.Dimension;
import java.awt.event.InputEvent;
import java.awt.event.KeyEvent;
import java.awt.image.BufferedImage;
import java.io.File;
import java.util.ArrayDeque;
import java.util.Deque;
import java.util.function.Supplier;
import javax.imageio.ImageIO;

/**
 * Optional scripted session for testing, from -Dapk2win.script, e.g.
 * {@code wait:1000;shot:out\a.png;tap:240,120;text:hello;key:ENTER;quit}.
 * Coordinates are frame pixels (as in screenshots).
 * Commands: wait:MS, tap:X,Y, swipe:X1,Y1,X2,Y2, scroll:X,Y,NOTCHES, text:STRING (\\uXXXX ok),
 * key:[ctrl+|shift+|alt+]NAME (AWT VK name, e.g. ENTER, ESCAPE, A), back,
 * nav:back|home|recents|restore (navigation bar keys; restore undoes home),
 * resize:WxH (dp), shot:FILE.png (Android frame), winshot:FILE.png (what the window shows),
 * uishot:FILE.png (the whole window content, navigation bar included),
 * dump (view tree), windows (window list), quit.
 */
final class AutomationScript {
    private final Deque<String> commands = new ArrayDeque<>();
    private final ScreenWindow window;
    private final Supplier<Activity> topActivity;
    private long waitUntil;

    private AutomationScript(String spec, ScreenWindow window, Supplier<Activity> topActivity) {
        this.window = window;
        this.topActivity = topActivity;
        for (String c : spec.split(";")) if (!c.isBlank()) commands.add(c.trim());
    }

    static AutomationScript fromSystemProperty(ScreenWindow window, Supplier<Activity> topActivity) {
        String spec = System.getProperty("apk2win.script");
        return spec == null || spec.isBlank() ? null : new AutomationScript(spec, window, topActivity);
    }

    /** Runs due commands before a frame; returns true when the session should end. */
    boolean step(Bitmap lastFrame) throws Exception {
        long now = System.currentTimeMillis();
        while (now >= waitUntil && !commands.isEmpty()) {
            String c = commands.poll();
            String name = c.contains(":") ? c.substring(0, c.indexOf(':')) : c;
            String arg = c.contains(":") ? c.substring(c.indexOf(':') + 1) : "";
            switch (name) {
                case "wait" -> waitUntil = now + Long.parseLong(arg);
                case "tap" -> {
                    float[] p = floats(arg);
                    window.inject(new ScreenWindow.Touch(ScreenWindow.ACTION_DOWN, p[0], p[1]));
                    window.inject(new ScreenWindow.Touch(ScreenWindow.ACTION_UP, p[0], p[1]));
                    waitUntil = now + 150;
                }
                case "swipe" -> {
                    float[] p = floats(arg);
                    window.inject(new ScreenWindow.Touch(ScreenWindow.ACTION_DOWN, p[0], p[1]));
                    for (int i = 1; i <= 10; i++) {
                        window.inject(new ScreenWindow.Touch(ScreenWindow.ACTION_MOVE,
                                p[0] + (p[2] - p[0]) * i / 10, p[1] + (p[3] - p[1]) * i / 10));
                    }
                    window.inject(new ScreenWindow.Touch(ScreenWindow.ACTION_UP, p[2], p[3]));
                    waitUntil = now + 150;
                }
                case "scroll" -> {
                    float[] p = floats(arg);
                    window.inject(new ScreenWindow.Scroll(p[0], p[1], p[2]));
                    waitUntil = now + 100;
                }
                case "text" -> {
                    for (char ch : unescape(arg).toCharArray()) {
                        window.inject(new ScreenWindow.Key(KeyEvent.KEY_TYPED, KeyEvent.VK_UNDEFINED, ch, 0));
                    }
                    waitUntil = now + 100;
                }
                case "key" -> {
                    int mods = 0;
                    String keyName = arg;
                    while (keyName.contains("+")) {
                        String mod = keyName.substring(0, keyName.indexOf('+')).toLowerCase();
                        keyName = keyName.substring(keyName.indexOf('+') + 1);
                        mods |= switch (mod) {
                            case "ctrl" -> InputEvent.CTRL_DOWN_MASK;
                            case "shift" -> InputEvent.SHIFT_DOWN_MASK;
                            case "alt" -> InputEvent.ALT_DOWN_MASK;
                            default -> throw new IllegalArgumentException("unknown modifier " + mod);
                        };
                    }
                    int vk = KeyMap.vkByName(keyName);
                    window.inject(new ScreenWindow.Key(KeyEvent.KEY_PRESSED, vk, KeyEvent.CHAR_UNDEFINED, mods));
                    window.inject(new ScreenWindow.Key(KeyEvent.KEY_RELEASED, vk, KeyEvent.CHAR_UNDEFINED, mods));
                    waitUntil = now + 100;
                }
                case "back" -> {
                    window.inject(new ScreenWindow.Key(KeyEvent.KEY_PRESSED, KeyEvent.VK_ESCAPE, KeyEvent.CHAR_UNDEFINED, 0));
                    window.inject(new ScreenWindow.Key(KeyEvent.KEY_RELEASED, KeyEvent.VK_ESCAPE, KeyEvent.CHAR_UNDEFINED, 0));
                    waitUntil = now + 150;
                }
                case "nav" -> {
                    switch (arg) {
                        case "back" -> window.navBack();
                        case "home" -> window.navHome();
                        case "recents" -> window.navRecents();
                        case "restore" -> window.restore();
                        default -> System.err.println("[apk2win] unknown nav key: " + arg);
                    }
                    waitUntil = now + 500;
                }
                case "uishot" -> {
                    File f = new File(arg);
                    if (f.getParentFile() != null) f.getParentFile().mkdirs();
                    window.saveWindowContent(f);
                    System.out.println("[apk2win] window content " + f.getAbsolutePath());
                }
                case "resize" -> {
                    String[] wh = arg.toLowerCase().split("x");
                    window.requestResize(new Dimension(Integer.parseInt(wh[0]), Integer.parseInt(wh[1])));
                    waitUntil = now + 600;
                }
                case "shot" -> {
                    if (lastFrame == null) {
                        System.err.println("[apk2win] no frame yet for " + c);
                        break;
                    }
                    int w = lastFrame.getWidth();
                    int h = lastFrame.getHeight();
                    int[] px = new int[w * h];
                    lastFrame.getPixels(px, 0, w, 0, 0, w, h);
                    BufferedImage img = new BufferedImage(w, h, BufferedImage.TYPE_INT_ARGB);
                    img.setRGB(0, 0, w, h, px, 0, w);
                    File f = new File(arg);
                    if (f.getParentFile() != null) f.getParentFile().mkdirs();
                    ImageIO.write(img, "png", f);
                    System.out.println("[apk2win] screenshot " + f.getAbsolutePath() + " (" + w + "x" + h + ")");
                }
                case "dump" -> {
                    Activity a = topActivity.get();
                    if (a != null) {
                        System.out.println("[apk2win] view tree of " + a.getClass().getName());
                        dumpViews(a.getWindow().getDecorView(), 1);
                    }
                }
                case "winshot" -> {
                    File f = new File(arg);
                    if (f.getParentFile() != null) f.getParentFile().mkdirs();
                    window.saveShownFrame(f);
                    System.out.println("[apk2win] window screenshot " + f.getAbsolutePath());
                }
                case "hide" -> {
                    // Debug: make every view of this class (simple or full name) transparent.
                    Activity a = topActivity.get();
                    if (a != null) System.out.println("[apk2win] hid " + hideViews(a.getWindow().getDecorView(), arg) + " view(s) of " + arg);
                }
                case "windows" -> {
                    System.out.println("[apk2win] windows (bottom first):");
                    for (Windows.Win w : Windows.all()) System.out.println("  " + Windows.describe(w));
                }
                case "quit" -> {
                    return true;
                }
                default -> System.err.println("[apk2win] unknown script command: " + c);
            }
        }
        return false;
    }

    /** Decodes \\uXXXX escapes (command lines mangle non-ASCII text on Windows). */
    private static String unescape(String s) {
        StringBuilder b = new StringBuilder();
        for (int i = 0; i < s.length(); i++) {
            char c = s.charAt(i);
            if (c == '\\' && i + 5 < s.length() + 0 && s.charAt(i + 1) == 'u') {
                b.append((char) Integer.parseInt(s.substring(i + 2, i + 6), 16));
                i += 5;
            } else {
                b.append(c);
            }
        }
        return b.toString();
    }

    private static float[] floats(String csv) {
        String[] parts = csv.split(",");
        float[] out = new float[parts.length];
        for (int i = 0; i < parts.length; i++) out[i] = Float.parseFloat(parts[i].trim());
        return out;
    }

    private static int hideViews(View v, String cls) {
        int n = 0;
        String name = v.getClass().getName();
        if (name.equals(cls) || v.getClass().getSimpleName().equals(cls)) {
            v.setAlpha(0f);
            n++;
        }
        if (v instanceof ViewGroup g) {
            for (int i = 0; i < g.getChildCount(); i++) n += hideViews(g.getChildAt(i), cls);
        }
        return n;
    }

    private static void dumpViews(View v, int depth) {
        int[] loc = new int[2];
        v.getLocationInWindow(loc);
        StringBuilder line = new StringBuilder("  ".repeat(depth))
                .append(v.getClass().getName())
                .append(String.format(" [%d,%d %dx%d]", loc[0], loc[1], v.getWidth(), v.getHeight()));
        if (v.getVisibility() != View.VISIBLE) line.append(" vis=").append(v.getVisibility());
        if (v.isFocused()) line.append(" FOCUSED");
        if (v.getAlpha() != 1f) line.append(" alpha=").append(v.getAlpha());
        if (v.getTranslationX() != 0 || v.getTranslationY() != 0) {
            line.append(" tr=").append(v.getTranslationX()).append(',').append(v.getTranslationY());
        }
        if (v.getScaleX() != 1f || v.getScaleY() != 1f) line.append(" scale=").append(v.getScaleX()).append(',').append(v.getScaleY());
        if (v.getBackground() != null) line.append(" bg=").append(v.getBackground().getClass().getSimpleName());
        if (v.getAnimation() != null) {
            android.view.animation.Animation an = v.getAnimation();
            line.append(" anim=").append(an.getClass().getName()).append(an.hasStarted() ? " started" : "")
                    .append(an.hasEnded() ? " ended" : "").append(" fillAfter=").append(an.getFillAfter())
                    .append(" start=").append(an.getStartTime()).append(" offset=").append(an.getStartOffset())
                    .append(" dur=").append(an.computeDurationHint())
                    .append(" now=").append(android.view.animation.AnimationUtils.currentAnimationTimeMillis());
        }
        if (v.getClipBounds() != null) line.append(" clip=").append(v.getClipBounds().toShortString());
        if (v instanceof TextView tv && tv.getText() != null && tv.getText().length() > 0) {
            String t = tv.getText().toString();
            line.append(" text=\"").append(t.length() > 60 ? t.substring(0, 60) + "..." : t).append('"');
        }
        System.out.println(line);
        if (v instanceof ViewGroup g) {
            for (int i = 0; i < g.getChildCount(); i++) dumpViews(g.getChildAt(i), depth + 1);
        }
    }
}
