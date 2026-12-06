package apk2win.runtime;

import android.os.SystemClock;
import android.text.Editable;
import android.text.Selection;
import android.view.InputDevice;
import android.view.KeyCharacterMap;
import android.view.KeyEvent;
import android.view.MotionEvent;
import android.view.View;
import android.view.WindowManager;
import android.view.inputmethod.EditorInfo;
import android.view.inputmethod.InputConnection;
import android.widget.TextView;
import java.util.HashMap;
import java.util.List;
import java.util.Map;

/**
 * Turns window input into Android input, routed between the visible windows (activity, dialogs,
 * popups) the way the window manager does: touches go to the topmost window under the pointer,
 * or to a touch-modal window that captures outside touches; keys go to the topmost focusable
 * window. Text typed into a focused text editor goes through its InputConnection (as an IME
 * would); everything else becomes KeyEvents, with the shortcut and focus-navigation fallbacks
 * ViewRootImpl normally applies.
 */
final class InputRouter {
    private static final boolean DEBUG = Boolean.getBoolean("apk2win.debugInput");
    private static final int FLAG_NOT_FOCUSABLE = WindowManager.LayoutParams.FLAG_NOT_FOCUSABLE;
    private static final int FLAG_NOT_TOUCHABLE = WindowManager.LayoutParams.FLAG_NOT_TOUCHABLE;
    private static final int FLAG_NOT_TOUCH_MODAL = WindowManager.LayoutParams.FLAG_NOT_TOUCH_MODAL;
    private static final int FLAG_WATCH_OUTSIDE_TOUCH = WindowManager.LayoutParams.FLAG_WATCH_OUTSIDE_TOUCH;

    private long touchDownTime;
    /** Window receiving the current touch gesture (from DOWN until UP). */
    private Windows.Win touchTarget;
    /** AWT key code -> Android key code for keys whose DOWN we sent (so UP matches). */
    private final Map<Integer, Integer> keysDown = new HashMap<>();
    private final Map<Integer, Long> keyDownTimes = new HashMap<>();
    private View icView;
    private InputConnection ic;
    private char pendingHighSurrogate;

    /** @param layers visible windows, bottom first */
    void dispatch(List<Windows.Win> layers, ScreenWindow.Event event) {
        if (layers.isEmpty()) return;
        if (event instanceof ScreenWindow.Touch t) {
            touch(layers, t);
        } else if (event instanceof ScreenWindow.Scroll s) {
            scroll(layers, s);
        } else if (event instanceof ScreenWindow.Key k) {
            key(layers, k);
        }
    }

    /** Forget per-window state (e.g. after the top activity changed). */
    void reset() {
        keysDown.clear();
        keyDownTimes.clear();
        icView = null;
        ic = null;
        touchTarget = null;
    }

    private void touch(List<Windows.Win> layers, ScreenWindow.Touch t) {
        long now = SystemClock.uptimeMillis();
        if (t.action() == MotionEvent.ACTION_DOWN) {
            touchDownTime = now;
            touchTarget = pickTouchTarget(layers, t.x(), t.y(), now);
        }
        Windows.Win target = touchTarget;
        if (target == null || !target.root().isAttachedToWindow()) return;
        MotionEvent ev = MotionEvent.obtain(touchDownTime, now, t.action(), t.x() - target.x(), t.y() - target.y(), 0);
        ev.setSource(InputDevice.SOURCE_TOUCHSCREEN);
        target.root().dispatchTouchEvent(ev);
        ev.recycle();
        if (t.action() == MotionEvent.ACTION_UP) touchTarget = null;
    }

    /** Topmost window under the point, or a touch-modal window above it; notifies outside watchers. */
    private static Windows.Win pickTouchTarget(List<Windows.Win> layers, float x, float y, long now) {
        for (int i = layers.size() - 1; i >= 0; i--) {
            Windows.Win w = layers.get(i);
            if (w.hasFlag(FLAG_NOT_TOUCHABLE)) continue;
            if (w.contains(x, y)) return w;
            if (w.hasFlag(FLAG_WATCH_OUTSIDE_TOUCH)) {
                MotionEvent outside = MotionEvent.obtain(now, now, MotionEvent.ACTION_OUTSIDE, 0, 0, 0);
                w.root().dispatchTouchEvent(outside);
                outside.recycle();
            }
            // Without FLAG_NOT_TOUCH_MODAL a window consumes touches outside its bounds too.
            if (!w.hasFlag(FLAG_NOT_TOUCH_MODAL) && !w.isActivityWindow()) return w;
        }
        return layers.get(0);
    }

    private static void scroll(List<Windows.Win> layers, ScreenWindow.Scroll s) {
        Windows.Win target = null;
        for (int i = layers.size() - 1; i >= 0 && target == null; i--) {
            Windows.Win w = layers.get(i);
            if (!w.hasFlag(FLAG_NOT_TOUCHABLE) && w.contains(s.x(), s.y())) target = w;
        }
        if (target == null) return;
        long now = SystemClock.uptimeMillis();
        MotionEvent.PointerProperties pp = new MotionEvent.PointerProperties();
        pp.id = 0;
        pp.toolType = MotionEvent.TOOL_TYPE_MOUSE;
        MotionEvent.PointerCoords pc = new MotionEvent.PointerCoords();
        pc.x = s.x() - target.x();
        pc.y = s.y() - target.y();
        // AWT: positive rotation = towards the user (scroll down). Android: negative VSCROLL = down.
        pc.setAxisValue(MotionEvent.AXIS_VSCROLL, -s.amount());
        MotionEvent ev = MotionEvent.obtain(now, now, MotionEvent.ACTION_SCROLL, 1,
                new MotionEvent.PointerProperties[] {pp}, new MotionEvent.PointerCoords[] {pc},
                0, 0, 1f, 1f, 0, 0, InputDevice.SOURCE_MOUSE, 0);
        target.root().dispatchGenericMotionEvent(ev);
        ev.recycle();
    }

    private static View keyTarget(List<Windows.Win> layers) {
        for (int i = layers.size() - 1; i >= 0; i--) {
            if (!layers.get(i).hasFlag(FLAG_NOT_FOCUSABLE)) return layers.get(i).root();
        }
        return layers.get(0).root();
    }

    private void key(List<Windows.Win> layers, ScreenWindow.Key k) {
        View root = keyTarget(layers);
        // Activity.getCurrentFocus() returns null under Robolectric; ask the window root directly.
        View focus = root.findFocus();
        boolean editor = isTextTarget(focus);
        if (DEBUG) System.out.println("[apk2win] key " + k + " root=" + root.getClass().getSimpleName()
                + " focus=" + focus + " editor=" + editor);
        boolean shortcutMods = (k.modifiers() & (java.awt.event.InputEvent.CTRL_DOWN_MASK
                | java.awt.event.InputEvent.ALT_DOWN_MASK | java.awt.event.InputEvent.META_DOWN_MASK)) != 0;
        int meta = KeyMap.metaState(k.modifiers());
        switch (k.id()) {
            case java.awt.event.KeyEvent.KEY_PRESSED -> {
                int code = KeyMap.toAndroid(k.vk());
                if (code == 0) return;
                // Plain printable keys in a text field arrive as KEY_TYPED text instead.
                if (KeyMap.isPrintable(k.vk()) && editor && !shortcutMods) return;
                long now = SystemClock.uptimeMillis();
                boolean repeat = keysDown.containsKey(k.vk());
                if (!repeat) keyDownTimes.put(k.vk(), now);
                keysDown.put(k.vk(), code);
                KeyEvent ev = new KeyEvent(keyDownTimes.get(k.vk()), now, KeyEvent.ACTION_DOWN, code,
                        repeat ? 1 : 0, meta, KeyCharacterMap.VIRTUAL_KEYBOARD, 0, 0, InputDevice.SOURCE_KEYBOARD);
                boolean handled = root.dispatchKeyEvent(ev);
                if (!handled && ev.isCtrlPressed()) handled = root.dispatchKeyShortcutEvent(ev);
                if (!handled) navigateFocus(root, code, meta);
            }
            case java.awt.event.KeyEvent.KEY_RELEASED -> {
                Integer code = keysDown.remove(k.vk());
                if (code == null) return;
                long down = keyDownTimes.remove(k.vk());
                root.dispatchKeyEvent(new KeyEvent(down, SystemClock.uptimeMillis(), KeyEvent.ACTION_UP,
                        code, 0, meta, KeyCharacterMap.VIRTUAL_KEYBOARD, 0, 0, InputDevice.SOURCE_KEYBOARD));
            }
            case java.awt.event.KeyEvent.KEY_TYPED -> {
                char ch = k.ch();
                if (!editor || shortcutMods || ch == java.awt.event.KeyEvent.CHAR_UNDEFINED
                        || ch < 0x20 || ch == 0x7f) {
                    return;
                }
                String text;
                if (Character.isHighSurrogate(ch)) {
                    pendingHighSurrogate = ch;
                    return;
                } else if (Character.isLowSurrogate(ch) && pendingHighSurrogate != 0) {
                    text = new String(new char[] {pendingHighSurrogate, ch});
                    pendingHighSurrogate = 0;
                } else {
                    text = String.valueOf(ch);
                }
                commitText(focus, text);
            }
            default -> { }
        }
    }

    /**
     * Views that take typed text: IME editors, plus editable TextViews that opt out of the soft
     * keyboard (inputType none) but still edit via a hardware keyboard's KeyListener.
     */
    private static boolean isTextTarget(View v) {
        if (v == null) return false;
        if (v.onCheckIsTextEditor()) return true;
        return v instanceof TextView tv && tv.isEnabled() && tv.getKeyListener() != null
                && tv.getText() instanceof Editable;
    }

    /** Commits text the way an IME does, via the focused editor's InputConnection. */
    private void commitText(View focus, String text) {
        if (focus != icView || ic == null) {
            icView = focus;
            ic = focus.onCheckIsTextEditor() ? focus.onCreateInputConnection(new EditorInfo()) : null;
        }
        if (ic == null && focus instanceof TextView tv && tv.getText() instanceof Editable e) {
            // Hardware-keyboard style field: insert at the selection like its KeyListener would.
            int a = Selection.getSelectionStart(e);
            int b = Selection.getSelectionEnd(e);
            if (a < 0 || b < 0) a = b = e.length();
            int start = Math.min(a, b);
            e.replace(start, Math.max(a, b), text);
            Selection.setSelection(e, start + text.length());
            return;
        }
        if (ic != null) {
            boolean ok = ic.commitText(text, 1);
            if (DEBUG) System.out.println("[apk2win] commitText '" + text + "' -> " + ok);
        } else {
            // No InputConnection: fall back to a characters key event.
            focus.dispatchKeyEvent(new KeyEvent(SystemClock.uptimeMillis(), text,
                    KeyCharacterMap.VIRTUAL_KEYBOARD, 0));
        }
    }

    /** Unhandled Tab / arrows move focus, as ViewRootImpl does on a device with a keyboard. */
    private static void navigateFocus(View root, int code, int meta) {
        int direction = switch (code) {
            case KeyMap.KEYCODE_TAB -> (meta & 0x1) != 0 ? View.FOCUS_BACKWARD : View.FOCUS_FORWARD;
            case KeyMap.KEYCODE_DPAD_UP -> View.FOCUS_UP;
            case KeyMap.KEYCODE_DPAD_DOWN -> View.FOCUS_DOWN;
            case KeyMap.KEYCODE_DPAD_LEFT -> View.FOCUS_LEFT;
            case KeyMap.KEYCODE_DPAD_RIGHT -> View.FOCUS_RIGHT;
            default -> 0;
        };
        if (direction == 0) return;
        View focused = root.findFocus();
        View next = focused != null ? focused.focusSearch(direction) : root.focusSearch(direction);
        if (next != null) next.requestFocus(direction);
    }
}
