package x86dbt.ime;

import android.graphics.Matrix;
import android.graphics.RectF;
import android.inputmethodservice.InputMethodService;
import android.os.Handler;
import android.os.Looper;
import android.system.Os;
import android.system.OsConstants;
import android.text.InputType;
import android.util.Log;
import android.view.inputmethod.CursorAnchorInfo;
import android.view.inputmethod.EditorInfo;
import android.view.inputmethod.InputConnection;
import java.io.FileDescriptor;
import java.nio.ByteBuffer;
import java.nio.ByteOrder;
import java.nio.charset.StandardCharsets;

/**
 * The input methods of Windows, for Android. It has no keyboard to show: the window takes what is typed
 * (linux_ime.inc), and this puts it into the field, and tells the window where the cursor is. They talk
 * through /dev/x86dbt, see linux_link.inc.
 */
public final class Ime extends InputMethodService {
    static final String TAG = "x86dbt-ime";
    static final int FOCUS = 10, CURSOR = 11, COMPOSE = 20, COMMIT = 21; // as in linux_link.inc
    static final int NONE = 0, TEXT = 1, SECRET = 2; // what has the focus

    // One for the process. Android makes the service anew when the focus goes to another display (another window),
    // and there is only one line to read from.
    private static final Handler main = new Handler(Looper.getMainLooper());
    private static FileDescriptor link;
    private static Ime current;
    private int focus = NONE;
    private boolean composing;

    @Override public void onCreate() {
        super.onCreate();
        current = this;
        if (link == null) try {
            link = Os.open("/dev/x86dbt", OsConstants.O_RDWR | OsConstants.O_CLOEXEC, 0);
            new Thread(Ime::listen, "link").start();
        } catch (Exception e) { Log.w(TAG, "no window", e); }
    }

    @Override public void onDestroy() {
        if (current == this) current = null;
        super.onDestroy();
    }

    @Override public boolean onEvaluateInputViewShown() { super.onEvaluateInputViewShown(); return false; }
    @Override public boolean onEvaluateFullscreenMode() { return false; }

    private void send(int type, int... values) {
        if (link == null || current != this) return;
        ByteBuffer m = ByteBuffer.allocateDirect(4 + 4 * values.length).order(ByteOrder.LITTLE_ENDIAN);
        m.putInt(type);
        for (int v : values) m.putInt(v);
        m.flip();
        try { Os.write(link, m); } catch (Exception e) { Log.w(TAG, "cannot send", e); }
    }

    private static void listen() {
        ByteBuffer m = ByteBuffer.allocateDirect(1 << 16).order(ByteOrder.LITTLE_ENDIAN);
        for (;;) {
            m.clear();
            try {
                if (Os.read(link, m) < 4) continue;
            } catch (Exception e) { Log.w(TAG, "the window is gone", e); return; }
            m.flip();
            int type = m.getInt();
            String text = StandardCharsets.UTF_8.decode(m).toString();
            main.post(() -> { if (current != null) current.typed(type, text); });
        }
    }

    private void typed(int type, String text) {
        InputConnection to = getCurrentInputConnection();
        if (to == null) return;
        if (type == COMMIT) {
            to.commitText(text, 1);
            composing = false;
        } else if (type == COMPOSE && (composing || !text.isEmpty())) {
            to.setComposingText(text, 1);
            composing = !text.isEmpty();
            if (!composing) to.finishComposingText();
        }
    }

    @Override public void onStartInput(EditorInfo info, boolean restarting) {
        super.onStartInput(info, restarting);
        int kind = info.inputType & InputType.TYPE_MASK_CLASS, variation = info.inputType & InputType.TYPE_MASK_VARIATION;
        boolean secret = kind == InputType.TYPE_CLASS_TEXT && (variation == InputType.TYPE_TEXT_VARIATION_PASSWORD
                || variation == InputType.TYPE_TEXT_VARIATION_VISIBLE_PASSWORD || variation == InputType.TYPE_TEXT_VARIATION_WEB_PASSWORD)
                || kind == InputType.TYPE_CLASS_NUMBER && variation == InputType.TYPE_NUMBER_VARIATION_PASSWORD;
        // Without a field there is an info, too, but an empty one. A terminal has no type, but options.
        focus = (info.inputType | info.imeOptions) == 0 ? NONE : secret ? SECRET : TEXT;
        composing = composing && restarting;
        send(FOCUS, focus);
        InputConnection to = getCurrentInputConnection();
        if (focus == TEXT && to != null) to.requestCursorUpdates(InputConnection.CURSOR_UPDATE_IMMEDIATE | InputConnection.CURSOR_UPDATE_MONITOR);
    }

    @Override public void onFinishInput() {
        super.onFinishInput();
        composing = false;
        if (focus != NONE) send(FOCUS, focus = NONE);
    }

    @Override public void onUpdateCursorAnchorInfo(CursorAnchorInfo info) {
        // Where the text begins that is being composed; without one, the cursor.
        float x = info.getInsertionMarkerHorizontal(), top = info.getInsertionMarkerTop(), bottom = info.getInsertionMarkerBottom();
        RectF first = info.getComposingText() == null ? null : info.getCharacterBounds(info.getComposingTextStart());
        if (first != null && !first.isEmpty()) { x = first.left; top = first.top; bottom = first.bottom; }
        if (Float.isNaN(x) || Float.isNaN(top) || Float.isNaN(bottom)) { send(CURSOR, -1, 0, 0); return; } // Flutter
        Matrix m = info.getMatrix();
        float[] p = {x, top, x, bottom};
        if (m != null) m.mapPoints(p);
        send(CURSOR, Math.max(Math.round(p[0]), 0), Math.round(p[1]), Math.round(p[3]));
    }
}
