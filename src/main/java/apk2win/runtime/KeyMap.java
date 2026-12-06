package apk2win.runtime;

import java.awt.event.InputEvent;
import java.util.HashMap;
import java.util.Map;

/** AWT virtual key codes to Android KeyEvent key codes and meta state. */
final class KeyMap {
    private static final Map<Integer, Integer> MAP = new HashMap<>();
    /** Keys that produce text; in a text field they are delivered as committed text instead. */
    private static final Map<Integer, Boolean> PRINTABLE = new HashMap<>();

    // android.view.KeyEvent constants (kept local so this class needs no Android imports).
    static final int KEYCODE_BACK = 4;
    static final int KEYCODE_DPAD_UP = 19;
    static final int KEYCODE_DPAD_DOWN = 20;
    static final int KEYCODE_DPAD_LEFT = 21;
    static final int KEYCODE_DPAD_RIGHT = 22;
    static final int KEYCODE_TAB = 61;

    static {
        for (int i = 0; i < 26; i++) printable(java.awt.event.KeyEvent.VK_A + i, 29 + i);
        for (int i = 0; i < 10; i++) {
            printable(java.awt.event.KeyEvent.VK_0 + i, 7 + i);
            printable(java.awt.event.KeyEvent.VK_NUMPAD0 + i, 144 + i);
        }
        printable(java.awt.event.KeyEvent.VK_SPACE, 62);
        printable(java.awt.event.KeyEvent.VK_COMMA, 55);
        printable(java.awt.event.KeyEvent.VK_PERIOD, 56);
        printable(java.awt.event.KeyEvent.VK_MINUS, 69);
        printable(java.awt.event.KeyEvent.VK_EQUALS, 70);
        printable(java.awt.event.KeyEvent.VK_OPEN_BRACKET, 71);
        printable(java.awt.event.KeyEvent.VK_CLOSE_BRACKET, 72);
        printable(java.awt.event.KeyEvent.VK_BACK_SLASH, 73);
        printable(java.awt.event.KeyEvent.VK_SEMICOLON, 74);
        printable(java.awt.event.KeyEvent.VK_QUOTE, 75);
        printable(java.awt.event.KeyEvent.VK_SLASH, 76);
        printable(java.awt.event.KeyEvent.VK_BACK_QUOTE, 68);
        printable(java.awt.event.KeyEvent.VK_MULTIPLY, 155);
        printable(java.awt.event.KeyEvent.VK_ADD, 157);
        printable(java.awt.event.KeyEvent.VK_SUBTRACT, 156);
        printable(java.awt.event.KeyEvent.VK_DIVIDE, 154);
        printable(java.awt.event.KeyEvent.VK_DECIMAL, 158);

        key(java.awt.event.KeyEvent.VK_ESCAPE, KEYCODE_BACK);
        key(java.awt.event.KeyEvent.VK_ENTER, 66);
        key(java.awt.event.KeyEvent.VK_BACK_SPACE, 67);
        key(java.awt.event.KeyEvent.VK_DELETE, 112);
        key(java.awt.event.KeyEvent.VK_TAB, KEYCODE_TAB);
        key(java.awt.event.KeyEvent.VK_UP, KEYCODE_DPAD_UP);
        key(java.awt.event.KeyEvent.VK_DOWN, KEYCODE_DPAD_DOWN);
        key(java.awt.event.KeyEvent.VK_LEFT, KEYCODE_DPAD_LEFT);
        key(java.awt.event.KeyEvent.VK_RIGHT, KEYCODE_DPAD_RIGHT);
        key(java.awt.event.KeyEvent.VK_HOME, 122);
        key(java.awt.event.KeyEvent.VK_END, 123);
        key(java.awt.event.KeyEvent.VK_PAGE_UP, 92);
        key(java.awt.event.KeyEvent.VK_PAGE_DOWN, 93);
        key(java.awt.event.KeyEvent.VK_INSERT, 124);
        key(java.awt.event.KeyEvent.VK_SHIFT, 59);
        key(java.awt.event.KeyEvent.VK_CONTROL, 113);
        key(java.awt.event.KeyEvent.VK_ALT, 57);
        key(java.awt.event.KeyEvent.VK_CONTEXT_MENU, 82);
        for (int i = 0; i < 12; i++) key(java.awt.event.KeyEvent.VK_F1 + i, 131 + i);
    }

    private KeyMap() {}

    private static void printable(int vk, int code) {
        MAP.put(vk, code);
        PRINTABLE.put(vk, true);
    }

    private static void key(int vk, int code) {
        MAP.put(vk, code);
    }

    /** Android key code, or 0 if unmapped. */
    static int toAndroid(int vk) {
        return MAP.getOrDefault(vk, 0);
    }

    static boolean isPrintable(int vk) {
        return PRINTABLE.containsKey(vk);
    }

    /** AWT extended modifiers to Android meta state. */
    static int metaState(int awtModifiersEx) {
        int meta = 0;
        if ((awtModifiersEx & InputEvent.SHIFT_DOWN_MASK) != 0) meta |= 0x1 | 0x40;   // SHIFT_ON | SHIFT_LEFT_ON
        if ((awtModifiersEx & InputEvent.ALT_DOWN_MASK) != 0) meta |= 0x2 | 0x10;     // ALT_ON | ALT_LEFT_ON
        if ((awtModifiersEx & InputEvent.CTRL_DOWN_MASK) != 0) meta |= 0x1000 | 0x2000; // CTRL_ON | CTRL_LEFT_ON
        if ((awtModifiersEx & InputEvent.META_DOWN_MASK) != 0) meta |= 0x10000 | 0x20000; // META_ON | META_LEFT_ON
        return meta;
    }

    /** VK code by name, e.g. "ENTER" or "A" (for scripts). */
    static int vkByName(String name) {
        try {
            return java.awt.event.KeyEvent.class.getField("VK_" + name.toUpperCase()).getInt(null);
        } catch (ReflectiveOperationException e) {
            throw new IllegalArgumentException("unknown key " + name);
        }
    }
}
