package apk2win.runtime;

import java.awt.AWTKeyStroke;
import java.awt.Dimension;
import java.awt.Graphics;
import java.awt.Graphics2D;
import java.awt.GraphicsEnvironment;
import java.awt.KeyboardFocusManager;
import java.awt.RenderingHints;
import java.awt.event.ComponentAdapter;
import java.awt.event.ComponentEvent;
import java.awt.event.KeyAdapter;
import java.awt.event.KeyEvent;
import java.awt.event.MouseAdapter;
import java.awt.event.MouseEvent;
import java.awt.event.MouseWheelEvent;
import java.awt.event.WindowAdapter;
import java.awt.event.WindowEvent;
import java.awt.image.BufferedImage;
import java.awt.image.DataBufferInt;
import java.util.Collections;
import java.util.concurrent.ConcurrentLinkedQueue;
import javax.swing.JFrame;
import javax.swing.JPanel;
import javax.swing.SwingUtilities;

/**
 * Swing window showing frames rendered by the Android side and collecting input.
 *
 * Sizes: the panel is measured in Windows logical pixels; 1 logical px = 1 dp. Frames are
 * rendered at device pixels (logical * Windows UI scale) and drawn 1:1 on the physical screen,
 * so the Android density is 160 dpi * UI scale. Events carry device-pixel coordinates.
 * Thread-safe: frames are pushed and input polled from the Android main thread.
 */
final class ScreenWindow {
    sealed interface Event permits Touch, Key, Scroll {}

    /** Pointer event; action uses MotionEvent constants (0 down, 1 up, 2 move). */
    record Touch(int action, float x, float y) implements Event {}

    /** AWT key event: id is KEY_PRESSED / KEY_RELEASED / KEY_TYPED. */
    record Key(int id, int vk, char ch, int modifiers) implements Event {}

    /** Mouse wheel; amount in notches, positive = scroll down. */
    record Scroll(float x, float y, float amount) implements Event {}

    static final int ACTION_DOWN = 0;
    static final int ACTION_UP = 1;
    static final int ACTION_MOVE = 2;
    private static final long RESIZE_SETTLE_MS = 250;

    private final ConcurrentLinkedQueue<Event> events = new ConcurrentLinkedQueue<>();
    final double scale;
    private final Object frameLock = new Object();
    /** Shown image and the one being rendered next; guarded by frameLock. */
    private BufferedImage frame;
    private BufferedImage back;
    private volatile boolean closed;
    private volatile Dimension pendingSizeDp;
    private volatile long resizedAt;
    private Dimension appliedSizeDp;
    private JFrame jframe;
    private JPanel panel;

    ScreenWindow(String title, int widthDp, int heightDp) throws Exception {
        scale = GraphicsEnvironment.getLocalGraphicsEnvironment().getDefaultScreenDevice()
                .getDefaultConfiguration().getDefaultTransform().getScaleX();
        appliedSizeDp = new Dimension(widthDp, heightDp);
        SwingUtilities.invokeAndWait(() -> build(title, widthDp, heightDp));
    }

    private void build(String title, int widthDp, int heightDp) {
        jframe = new JFrame(title);
        panel = new JPanel() {
            @Override
            protected void paintComponent(Graphics g) {
                super.paintComponent(g);
                Graphics2D g2 = (Graphics2D) g.create();
                g2.setRenderingHint(RenderingHints.KEY_INTERPOLATION, RenderingHints.VALUE_INTERPOLATION_BILINEAR);
                g2.scale(1 / scale, 1 / scale);
                synchronized (frameLock) {
                    if (frame != null) g2.drawImage(frame, 0, 0, null);
                }
                g2.dispose();
            }
        };
        panel.setPreferredSize(new Dimension(widthDp, heightDp));
        panel.setBackground(java.awt.Color.WHITE);
        panel.setFocusable(true);
        // Let Tab / Shift+Tab reach the app instead of moving Swing focus.
        panel.setFocusTraversalKeys(KeyboardFocusManager.FORWARD_TRAVERSAL_KEYS, Collections.<AWTKeyStroke>emptySet());
        panel.setFocusTraversalKeys(KeyboardFocusManager.BACKWARD_TRAVERSAL_KEYS, Collections.<AWTKeyStroke>emptySet());

        MouseAdapter mouse = new MouseAdapter() {
            private boolean down;

            @Override
            public void mousePressed(MouseEvent e) {
                panel.requestFocusInWindow();
                if (e.getButton() == MouseEvent.BUTTON1) {
                    down = true;
                    events.add(new Touch(ACTION_DOWN, px(e.getX()), px(e.getY())));
                } else if (e.getButton() == MouseEvent.BUTTON3 || e.getButton() == 4) {
                    // Right click / mouse "back" button act as the Android back key.
                    events.add(new Key(KeyEvent.KEY_PRESSED, KeyEvent.VK_ESCAPE, KeyEvent.CHAR_UNDEFINED, 0));
                    events.add(new Key(KeyEvent.KEY_RELEASED, KeyEvent.VK_ESCAPE, KeyEvent.CHAR_UNDEFINED, 0));
                }
            }

            @Override
            public void mouseDragged(MouseEvent e) {
                if (down) events.add(new Touch(ACTION_MOVE, px(e.getX()), px(e.getY())));
            }

            @Override
            public void mouseReleased(MouseEvent e) {
                if (e.getButton() != MouseEvent.BUTTON1 || !down) return;
                down = false;
                events.add(new Touch(ACTION_UP, px(e.getX()), px(e.getY())));
            }

            @Override
            public void mouseWheelMoved(MouseWheelEvent e) {
                events.add(new Scroll(px(e.getX()), px(e.getY()), (float) e.getPreciseWheelRotation()));
            }
        };
        panel.addMouseListener(mouse);
        panel.addMouseMotionListener(mouse);
        panel.addMouseWheelListener(mouse);
        panel.addKeyListener(new KeyAdapter() {
            @Override
            public void keyPressed(KeyEvent e) {
                events.add(new Key(KeyEvent.KEY_PRESSED, e.getKeyCode(), e.getKeyChar(), e.getModifiersEx()));
            }

            @Override
            public void keyReleased(KeyEvent e) {
                events.add(new Key(KeyEvent.KEY_RELEASED, e.getKeyCode(), e.getKeyChar(), e.getModifiersEx()));
            }

            @Override
            public void keyTyped(KeyEvent e) {
                events.add(new Key(KeyEvent.KEY_TYPED, e.getKeyCode(), e.getKeyChar(), e.getModifiersEx()));
            }
        });
        panel.addComponentListener(new ComponentAdapter() {
            @Override
            public void componentResized(ComponentEvent e) {
                Dimension d = new Dimension(Math.max(160, panel.getWidth()), Math.max(160, panel.getHeight()));
                if (!d.equals(appliedSizeDp)) {
                    pendingSizeDp = d;
                    resizedAt = System.currentTimeMillis();
                }
            }
        });

        jframe.setContentPane(panel);
        jframe.setDefaultCloseOperation(JFrame.DISPOSE_ON_CLOSE);
        jframe.addWindowListener(new WindowAdapter() {
            @Override
            public void windowClosed(WindowEvent e) {
                closed = true;
            }
        });
        jframe.pack();
        jframe.setLocationRelativeTo(null);
        jframe.setVisible(true);
        panel.requestFocusInWindow();
    }

    private float px(int logical) {
        return (float) (logical * scale);
    }

    /** Android density for this window, in dpi. */
    int densityDpi() {
        return (int) Math.round(160 * scale);
    }

    /** Queues a synthetic event (used by scripted runs). */
    void inject(Event e) {
        events.add(e);
    }

    Event poll() {
        return events.poll();
    }

    boolean isClosed() {
        return closed;
    }

    /** Resizes the window to the given content size in dp (used by scripted runs). */
    void requestResize(Dimension sizeDp) {
        SwingUtilities.invokeLater(() -> {
            panel.setPreferredSize(sizeDp);
            jframe.pack();
        });
    }

    /** Returns the new size in dp once the user has stopped resizing, else null. */
    Dimension takeSettledResize() {
        Dimension d = pendingSizeDp;
        if (d == null || System.currentTimeMillis() - resizedAt < RESIZE_SETTLE_MS) return null;
        pendingSizeDp = null;
        appliedSizeDp = d;
        return d;
    }

    void setTitle(String title) {
        SwingUtilities.invokeLater(() -> jframe.setTitle(title));
    }

    /** Receives the back buffer's pixel array (row-major 0xRRGGBB ints) to fill. */
    interface FrameWriter {
        void write(int[] pixels) throws Exception;
    }

    /**
     * Renders a frame without intermediate copies: the writer fills the back image's own pixel
     * array, then the back and front images swap and Swing repaints. Double-buffered under a
     * lock shared with paint, so a frame is never shown half-written.
     */
    void renderFrame(int width, int height, FrameWriter writer) throws Exception {
        synchronized (frameLock) {
            if (back == null || back.getWidth() != width || back.getHeight() != height) {
                back = new BufferedImage(width, height, BufferedImage.TYPE_INT_RGB);
            }
            writer.write(((DataBufferInt) back.getRaster().getDataBuffer()).getData());
            BufferedImage shown = back;
            back = frame != null && frame.getWidth() == width && frame.getHeight() == height ? frame : null;
            frame = shown;
        }
        SwingUtilities.invokeLater(() -> panel.repaint());
    }

    /** Saves the frame currently shown in the window (for tests). */
    void saveShownFrame(java.io.File file) throws java.io.IOException {
        synchronized (frameLock) {
            if (frame != null) javax.imageio.ImageIO.write(frame, "png", file);
        }
    }

    void close() {
        SwingUtilities.invokeLater(() -> jframe.dispose());
    }
}
