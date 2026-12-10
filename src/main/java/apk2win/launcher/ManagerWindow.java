package apk2win.launcher;

import java.awt.BorderLayout;
import java.awt.Color;
import java.awt.Component;
import java.awt.Desktop;
import java.awt.Dimension;
import java.awt.FlowLayout;
import java.awt.Font;
import java.awt.Graphics2D;
import java.awt.Image;
import java.awt.RenderingHints;
import java.awt.datatransfer.DataFlavor;
import java.awt.event.MouseAdapter;
import java.awt.event.MouseEvent;
import java.awt.geom.RoundRectangle2D;
import java.awt.image.BufferedImage;
import java.io.BufferedReader;
import java.io.File;
import java.io.IOException;
import java.io.InputStreamReader;
import java.nio.charset.Charset;
import java.nio.file.Files;
import java.nio.file.Path;
import java.nio.file.Paths;
import java.util.ArrayList;
import java.util.HashMap;
import java.util.List;
import java.util.Map;
import java.util.concurrent.ExecutorService;
import java.util.concurrent.Executors;
import javax.imageio.ImageIO;
import javax.swing.BorderFactory;
import javax.swing.DefaultListModel;
import javax.swing.ImageIcon;
import javax.swing.JButton;
import javax.swing.JCheckBox;
import javax.swing.JFileChooser;
import javax.swing.JFrame;
import javax.swing.JLabel;
import javax.swing.JList;
import javax.swing.JOptionPane;
import javax.swing.JPanel;
import javax.swing.JScrollPane;
import javax.swing.ListCellRenderer;
import javax.swing.ListSelectionModel;
import javax.swing.SwingConstants;
import javax.swing.SwingUtilities;
import javax.swing.TransferHandler;
import javax.swing.UIManager;
import javax.swing.filechooser.FileNameExtensionFilter;

/**
 * The app manager: a grid of installed apps with install (button or drag & drop), launch,
 * uninstall, clear data, data folder, log and desktop shortcut actions.
 */
final class ManagerWindow {
    private static final int TILE_ICON = 64;

    private final Home home;
    private final AppRegistry registry;
    private final ExecutorService worker = Executors.newSingleThreadExecutor(r -> {
        Thread t = new Thread(r, "apk2win-manager-worker");
        t.setDaemon(true);
        return t;
    });
    /** Running app processes by package (launcher processes started from this window). */
    private final Map<String, ProcessHandle> running = new HashMap<>();
    /** Last exit code by package, for apps that ended while the manager was open. */
    private final Map<String, Integer> lastExit = new HashMap<>();
    private final Map<String, ImageIcon> iconCache = new HashMap<>();

    private JFrame frame;
    private final DefaultListModel<AppRegistry.App> model = new DefaultListModel<>();
    private JList<AppRegistry.App> list;
    private JLabel status;
    private JLabel detailIcon;
    private JLabel detailText;
    private final List<JButton> appButtons = new ArrayList<>();
    private JButton launchButton;
    private Font uiFont;

    private ManagerWindow(Home home, AppRegistry registry) {
        this.home = home;
        this.registry = registry;
    }

    static void open(Home home, AppRegistry registry) throws Exception {
        try {
            UIManager.setLookAndFeel(UIManager.getSystemLookAndFeelClassName());
        } catch (Exception ignored) {
            // keep the default look and feel
        }
        ManagerWindow w = new ManagerWindow(home, registry);
        SwingUtilities.invokeAndWait(w::build);
        w.refresh();
        // Test hook: -Dapk2win.managerShot=file.png [-Dapk2win.managerSelect=pkg] saves the window and exits.
        String shot = System.getProperty("apk2win.managerShot");
        if (shot != null) {
            Thread.sleep(1500);
            String pkg = System.getProperty("apk2win.managerSelect");
            if (pkg != null) SwingUtilities.invokeAndWait(() -> w.select(pkg));
            Thread.sleep(500);
            SwingUtilities.invokeAndWait(() -> {
                BufferedImage img = new BufferedImage(w.frame.getContentPane().getWidth(),
                        w.frame.getContentPane().getHeight(), BufferedImage.TYPE_INT_RGB);
                Graphics2D g = img.createGraphics();
                w.frame.getContentPane().paint(g);
                g.dispose();
                try {
                    ImageIO.write(img, "png", new File(shot));
                } catch (IOException e) {
                    throw new java.io.UncheckedIOException(e);
                }
            });
            System.exit(0);
        }
    }

    private void build() {
        uiFont = pickFont();
        frame = new JFrame("apk2win 应用管理器");
        frame.setDefaultCloseOperation(JFrame.EXIT_ON_CLOSE);

        JPanel toolbar = new JPanel(new FlowLayout(FlowLayout.LEFT, 8, 8));
        toolbar.add(button("安装 APK…", this::chooseAndInstall));
        toolbar.add(button("刷新", this::refresh));
        toolbar.add(button("创建管理器快捷方式", () -> runTask("创建快捷方式…", () -> {
            Path lnk = Shortcuts.createManagerShortcut(home);
            setStatus("已创建 " + lnk);
        })));
        JLabel hint = new JLabel("也可以把 .apk 文件拖进这个窗口");
        hint.setFont(uiFont);
        hint.setForeground(Color.GRAY);
        toolbar.add(hint);

        list = new JList<>(model);
        list.setLayoutOrientation(JList.HORIZONTAL_WRAP);
        list.setVisibleRowCount(-1);
        list.setSelectionMode(ListSelectionModel.SINGLE_SELECTION);
        list.setCellRenderer(new TileRenderer());
        list.setFixedCellWidth(120);
        list.setFixedCellHeight(136); // two lines of label
        list.addListSelectionListener(e -> updateDetails());
        list.addMouseListener(new MouseAdapter() {
            @Override
            public void mouseClicked(MouseEvent e) {
                if (e.getClickCount() == 2 && selected() != null) launch();
            }
        });

        JPanel details = new JPanel(new BorderLayout(12, 4));
        details.setBorder(BorderFactory.createEmptyBorder(8, 12, 8, 12));
        detailIcon = new JLabel();
        detailIcon.setPreferredSize(new Dimension(TILE_ICON, TILE_ICON));
        detailText = new JLabel();
        detailText.setFont(uiFont);
        details.add(detailIcon, BorderLayout.WEST);
        details.add(detailText, BorderLayout.CENTER);
        JPanel actions = new JPanel(new FlowLayout(FlowLayout.LEFT, 6, 4));
        launchButton = appButton("启动", this::launch);
        actions.add(launchButton);
        actions.add(appButton("卸载…", this::uninstall));
        actions.add(appButton("清除数据…", this::clearData));
        actions.add(appButton("数据目录", this::openDataDir));
        actions.add(appButton("查看日志", this::openLog));
        actions.add(appButton("桌面快捷方式", this::shortcut));
        details.add(actions, BorderLayout.SOUTH);

        status = new JLabel(" ");
        status.setFont(uiFont);
        status.setBorder(BorderFactory.createEmptyBorder(4, 12, 6, 12));

        JPanel bottom = new JPanel(new BorderLayout());
        bottom.add(details, BorderLayout.CENTER);
        bottom.add(status, BorderLayout.SOUTH);

        JPanel content = new JPanel(new BorderLayout());
        content.add(toolbar, BorderLayout.NORTH);
        content.add(new JScrollPane(list), BorderLayout.CENTER);
        content.add(bottom, BorderLayout.SOUTH);
        content.setTransferHandler(new ApkDropHandler());
        list.setTransferHandler(new ApkDropHandler());
        frame.setContentPane(content);
        frame.setSize(800, 660);
        frame.setLocationRelativeTo(null);
        updateDetails();
        frame.setVisible(true);
    }

    // ---- actions ---------------------------------------------------------------------------

    private void chooseAndInstall() {
        JFileChooser chooser = new JFileChooser();
        chooser.setDialogTitle("选择要安装的 APK");
        chooser.setFileFilter(new FileNameExtensionFilter("Android 应用 (*.apk)", "apk"));
        chooser.setMultiSelectionEnabled(true);
        if (chooser.showOpenDialog(frame) == JFileChooser.APPROVE_OPTION) {
            install(List.of(chooser.getSelectedFiles()));
        }
    }

    private void install(List<File> files) {
        for (File f : files) {
            if (!f.getName().toLowerCase().endsWith(".apk")) {
                setStatus("跳过 " + f.getName() + "：不是 .apk 文件");
                continue;
            }
            runTask("正在安装 " + f.getName() + "…", () -> {
                AppRegistry.App app = registry.install(f.toPath().toAbsolutePath(), this::setStatus);
                iconCache.remove(app.pkg());
                refresh();
                SwingUtilities.invokeLater(() -> select(app.pkg()));
                String note = app.hasNativeCode() ? "（" + app.nativeNote() + "）" : "";
                setStatus("已安装 " + app.label() + " " + app.versionName() + note);
            });
        }
    }

    private void launch() {
        AppRegistry.App app = selected();
        if (app == null) return;
        if (isRunning(app.pkg())) {
            setStatus(app.label() + " 已经在运行");
            return;
        }
        if (app.hasNativeCode() && !app.hasArm64()) {
            int r = JOptionPane.showConfirmDialog(frame,
                    app.label() + " 的原生库只有 " + app.abis() + " 版本，目前只支持 arm64-v8a，很可能无法运行。\n仍然启动吗？",
                    "原生代码", JOptionPane.OK_CANCEL_OPTION, JOptionPane.WARNING_MESSAGE);
            if (r != JOptionPane.OK_OPTION) return;
        }
        String shell = app.bypassedShell();
        if (shell != null && !java.nio.file.Files.exists(app.shellWarningAck())) {
            javax.swing.JCheckBox quiet = new javax.swing.JCheckBox("以后启动 " + app.label() + " 不再提醒");
            Object[] message = {String.format(ShellBypass.RISK_WARNING, ShellBypass.vendor(shell)) + "\n\n仍然启动吗？", quiet};
            int r = JOptionPane.showConfirmDialog(frame, message, "加固壳",
                    JOptionPane.OK_CANCEL_OPTION, JOptionPane.WARNING_MESSAGE);
            if (r != JOptionPane.OK_OPTION) return;
            if (quiet.isSelected()) {
                try {
                    java.nio.file.Files.writeString(app.shellWarningAck(), shell);
                } catch (java.io.IOException e) {
                    setStatus("无法保存提醒设置：" + e.getMessage());
                }
            }
        }
        try {
            Path java = Paths.get(System.getProperty("java.home"), "bin", "java");
            // `run` re-converts the DEX after a converter upgrade, which needs the same heap as
            // `install` (build.gradle). It is only a ceiling: SerialGC grows the heap on demand.
            ProcessBuilder pb = new ProcessBuilder(java.toString(), "-Xmx1024m", "-XX:+UseSerialGC",
                    "-XX:TieredStopAtLevel=1", "-cp", System.getProperty("java.class.path"),
                    "apk2win.launcher.Main", "run", app.pkg());
            pb.environment().put("APK2WIN_HOME", home.dir.toString());
            // The launcher hands over to the app process and exits (HostLauncher, detached); it
            // prints that process's pid, and the app's output goes to its log file.
            pb.command().add(pb.command().indexOf("-cp"), "-Dapk2win.detach=true");
            pb.redirectErrorStream(true);
            Process launcher = pb.start();
            launcher.getOutputStream().close();
            ProcessHandle launcherHandle = launcher.toHandle();
            synchronized (running) {
                running.put(app.pkg(), launcherHandle);
                lastExit.remove(app.pkg());
            }
            setStatus("正在启动 " + app.label() + "…");
            Thread reader = new Thread(() -> {
                ProcessHandle host = null;
                try (BufferedReader in = new BufferedReader(new InputStreamReader(
                        launcher.getInputStream(), Charset.defaultCharset()))) {
                    for (String line; (line = in.readLine()) != null; ) {
                        if (line.startsWith(HostLauncher.HANDED_OVER)) {
                            long pid = Long.parseLong(line.substring(HostLauncher.HANDED_OVER.length()).trim());
                            host = ProcessHandle.of(pid).orElse(null);
                        }
                    }
                } catch (IOException | NumberFormatException e) {
                    // the launcher's exit code below still tells whether it failed
                }
                int launcherExit;
                try {
                    launcherExit = launcher.waitFor();
                } catch (InterruptedException e) {
                    return;
                }
                if (host == null) {
                    appExited(app, launcherExit);
                } else {
                    synchronized (running) {
                        running.put(app.pkg(), host);
                    }
                    setStatus(app.label() + " 已启动");
                    host.onExit().thenAccept(done -> appExited(app, exitCodeFromLog(app.pkg())));
                }
            }, "apk2win-launch-" + app.pkg());
            reader.setDaemon(true);
            reader.start();
            list.repaint();
            updateDetails();
        } catch (IOException e) {
            error("启动失败", e);
        }
    }

    private void uninstall() {
        AppRegistry.App app = selected();
        if (app == null || refuseIfRunning(app)) return;
        JCheckBox keep = new JCheckBox("保留应用数据（以后重新安装还能用）");
        keep.setFont(uiFont);
        Object[] message = {"卸载 " + app.label() + "？", keep};
        int r = JOptionPane.showConfirmDialog(frame, message, "卸载", JOptionPane.OK_CANCEL_OPTION);
        if (r != JOptionPane.OK_OPTION) return;
        boolean keepData = keep.isSelected();
        runTask("正在卸载 " + app.label() + "…", () -> {
            registry.uninstall(app.pkg(), keepData);
            iconCache.remove(app.pkg());
            refresh();
            setStatus("已卸载 " + app.label() + (keepData ? "（保留了数据）" : ""));
        });
    }

    private void clearData() {
        AppRegistry.App app = selected();
        if (app == null || refuseIfRunning(app)) return;
        int r = JOptionPane.showConfirmDialog(frame,
                "清除 " + app.label() + " 的所有数据（设置、文件、数据库）？\n共享存储里的其他文件不受影响。此操作无法撤销。",
                "清除数据", JOptionPane.OK_CANCEL_OPTION, JOptionPane.WARNING_MESSAGE);
        if (r != JOptionPane.OK_OPTION) return;
        runTask("正在清除数据…", () -> {
            registry.clearData(app.pkg());
            setStatus("已清除 " + app.label() + " 的数据");
        });
    }

    private void openDataDir() {
        AppRegistry.App app = selected();
        if (app == null) return;
        try {
            Path dir = Files.createDirectories(registry.dataDir(app.pkg()));
            Desktop.getDesktop().open(dir.toFile());
        } catch (IOException e) {
            error("打开数据目录失败", e);
        }
    }

    private void openLog() {
        AppRegistry.App app = selected();
        if (app == null) return;
        try {
            Path log = HostLauncher.logFile(home, app.pkg());
            if (!Files.exists(log)) {
                setStatus(app.label() + " 还没有日志（启动过一次后才有）");
                return;
            }
            new ProcessBuilder("notepad.exe", log.toString()).start();
        } catch (IOException e) {
            error("打开日志失败", e);
        }
    }

    private void shortcut() {
        AppRegistry.App app = selected();
        if (app == null) return;
        runTask("正在创建快捷方式…", () -> {
            Path lnk = Shortcuts.createDesktopShortcut(home, app);
            setStatus("已在桌面创建 " + lnk.getFileName());
        });
    }

    // ---- helpers ---------------------------------------------------------------------------

    private interface Task {
        void run() throws Exception;
    }

    private void runTask(String message, Task task) {
        setStatus(message);
        worker.submit(() -> {
            try {
                task.run();
            } catch (Exception e) {
                error("操作失败", e);
            }
        });
    }

    private void refresh() {
        try {
            List<AppRegistry.App> apps = registry.list();
            SwingUtilities.invokeLater(() -> {
                String keep = selected() != null ? selected().pkg() : null;
                model.clear();
                apps.forEach(model::addElement);
                if (keep != null) select(keep);
                if (apps.isEmpty()) setStatus("还没有安装应用。点“安装 APK…”或把 .apk 拖进来。");
                updateDetails();
            });
        } catch (IOException e) {
            error("读取应用列表失败", e);
        }
    }

    private void select(String pkg) {
        for (int i = 0; i < model.size(); i++) {
            if (model.get(i).pkg().equals(pkg)) {
                list.setSelectedIndex(i);
                list.ensureIndexIsVisible(i);
                return;
            }
        }
    }

    private AppRegistry.App selected() {
        return list == null ? null : list.getSelectedValue();
    }

    private boolean isRunning(String pkg) {
        synchronized (running) {
            ProcessHandle p = running.get(pkg);
            return p != null && p.isAlive();
        }
    }

    private void appExited(AppRegistry.App app, int code) {
        synchronized (running) {
            running.remove(app.pkg());
            lastExit.put(app.pkg(), code);
        }
        // The app may have rendered its icon on this run (runtime.AppIcon).
        SwingUtilities.invokeLater(() -> iconCache.remove(app.pkg()));
        setStatus(code == 0
                ? app.label() + " 已退出"
                : app.label() + " 异常退出" + (code > 0 ? "（代码 " + code + "）" : "") + "，可点“查看日志”");
        SwingUtilities.invokeLater(() -> {
            list.repaint();
            updateDetails();
        });
    }

    /** The app process's exit code, which it logs last; -1 if it ended without (killed, crashed). */
    private int exitCodeFromLog(String pkg) {
        try {
            List<String> lines = Files.readAllLines(HostLauncher.logFile(home, pkg), java.nio.charset.StandardCharsets.UTF_8);
            for (int i = lines.size() - 1; i >= 0; i--) {
                String line = lines.get(i);
                if (line.startsWith(apk2win.runtime.HostMain.EXIT_CODE)) {
                    return Integer.parseInt(line.substring(apk2win.runtime.HostMain.EXIT_CODE.length()).trim());
                }
            }
        } catch (IOException | RuntimeException e) {
            // fall through
        }
        return -1;
    }

    private boolean refuseIfRunning(AppRegistry.App app) {
        if (!isRunning(app.pkg())) return false;
        JOptionPane.showMessageDialog(frame, "请先关闭正在运行的 " + app.label() + "。");
        return true;
    }

    private void updateDetails() {
        AppRegistry.App app = selected();
        for (JButton b : appButtons) b.setEnabled(app != null);
        if (app == null) {
            detailIcon.setIcon(null);
            detailText.setText("<html><span style='color:gray'>选择一个应用</span></html>");
            return;
        }
        detailIcon.setIcon(icon(app));
        String state;
        if (isRunning(app.pkg())) {
            state = "<span style='color:#2e7d32'>● 运行中</span>";
        } else {
            Integer exit;
            synchronized (running) {
                exit = lastExit.get(app.pkg());
            }
            state = exit != null && exit != 0
                    ? "<span style='color:#c62828'>上次异常退出" + (exit > 0 ? "（代码 " + exit + "）" : "") + "</span>"
                    : "未运行";
        }
        String nativeNote = app.hasNativeCode()
                ? "<br><span style='color:#ef6c00'>" + esc(app.nativeNote()) + "</span>" : "";
        detailText.setText("<html><b style='font-size:13pt'>" + esc(app.label()) + "</b><br>"
                + esc(app.pkg()) + "　版本 " + esc(app.versionName()) + " (" + app.versionCode() + ")　" + state
                + nativeNote + "</html>");
        launchButton.setText(isRunning(app.pkg()) ? "运行中" : "启动");
    }

    private ImageIcon icon(AppRegistry.App app) {
        return iconCache.computeIfAbsent(app.pkg(), k -> {
            BufferedImage img = null;
            try {
                if (Files.isRegularFile(app.icon())) img = ImageIO.read(app.icon().toFile());
            } catch (IOException ignored) {
                // fall back to a letter tile
            }
            if (img == null) img = letterIcon(app.label());
            return new ImageIcon(img.getScaledInstance(TILE_ICON, TILE_ICON, Image.SCALE_SMOOTH));
        });
    }

    /** Placeholder icon: the app name's first letter on a color derived from the package. */
    private BufferedImage letterIcon(String label) {
        int size = 128;
        BufferedImage img = new BufferedImage(size, size, BufferedImage.TYPE_INT_ARGB);
        Graphics2D g = img.createGraphics();
        g.setRenderingHint(RenderingHints.KEY_ANTIALIASING, RenderingHints.VALUE_ANTIALIAS_ON);
        g.setRenderingHint(RenderingHints.KEY_TEXT_ANTIALIASING, RenderingHints.VALUE_TEXT_ANTIALIAS_ON);
        g.setColor(Color.getHSBColor((label.hashCode() & 0xff) / 255f, 0.45f, 0.75f));
        g.fill(new RoundRectangle2D.Float(0, 0, size, size, 48, 48));
        String letter = label.isEmpty() ? "?" : label.substring(0, label.offsetByCodePoints(0, 1)).toUpperCase();
        g.setColor(Color.WHITE);
        g.setFont(uiFont.deriveFont(Font.BOLD, 64f));
        var fm = g.getFontMetrics();
        g.drawString(letter, (size - fm.stringWidth(letter)) / 2, (size - fm.getHeight()) / 2 + fm.getAscent());
        g.dispose();
        return img;
    }

    private JButton button(String text, Runnable action) {
        JButton b = new JButton(text);
        b.setFont(uiFont);
        b.addActionListener(e -> action.run());
        return b;
    }

    private JButton appButton(String text, Runnable action) {
        JButton b = button(text, action);
        appButtons.add(b);
        return b;
    }

    private void setStatus(String text) {
        SwingUtilities.invokeLater(() -> status.setText(text));
    }

    private void error(String title, Exception e) {
        String msg = e.getMessage() != null ? e.getMessage() : e.toString();
        setStatus(title + "：" + msg);
        SwingUtilities.invokeLater(() -> JOptionPane.showMessageDialog(frame, msg, title, JOptionPane.ERROR_MESSAGE));
    }

    private static String esc(String s) {
        return s == null ? "" : s.replace("&", "&amp;").replace("<", "&lt;").replace(">", "&gt;");
    }

    /** A UI font that can show Chinese text (this may be a Japanese or English Windows). */
    private static Font pickFont() {
        String sample = "应用管理器卸载清除数据";
        for (String name : new String[] {"Microsoft YaHei UI", "Microsoft YaHei", "DengXian", "SimSun", "Yu Gothic UI", "Dialog"}) {
            Font f = new Font(name, Font.PLAIN, 13);
            if (f.getFamily().equals(name) || name.equals("Dialog")) {
                if (f.canDisplayUpTo(sample) == -1) return f;
            }
        }
        return new Font(Font.DIALOG, Font.PLAIN, 13);
    }

    /** App tile: icon, label and a running dot. */
    private final class TileRenderer implements ListCellRenderer<AppRegistry.App> {
        private final JPanel panel = new JPanel(new BorderLayout());
        private final JLabel iconLabel = new JLabel();
        private final JLabel name = new JLabel();

        TileRenderer() {
            panel.setBorder(BorderFactory.createEmptyBorder(8, 4, 6, 4));
            iconLabel.setHorizontalAlignment(SwingConstants.CENTER);
            name.setHorizontalAlignment(SwingConstants.CENTER);
            panel.add(iconLabel, BorderLayout.CENTER);
            panel.add(name, BorderLayout.SOUTH);
        }

        @Override
        public Component getListCellRendererComponent(JList<? extends AppRegistry.App> l, AppRegistry.App app,
                int index, boolean selected, boolean focus) {
            iconLabel.setIcon(icon(app));
            name.setFont(uiFont);
            String dot = isRunning(app.pkg()) ? "<span style='color:#2e7d32'>● </span>" : "";
            name.setText("<html><div style='text-align:center;width:100px'>" + dot + esc(app.label()) + "</div></html>");
            panel.setOpaque(true);
            panel.setBackground(selected ? l.getSelectionBackground() : l.getBackground());
            name.setForeground(selected ? l.getSelectionForeground() : l.getForeground());
            return panel;
        }
    }

    /** Accepts .apk files dropped onto the window. */
    private final class ApkDropHandler extends TransferHandler {
        @Override
        public boolean canImport(TransferSupport support) {
            return support.isDataFlavorSupported(DataFlavor.javaFileListFlavor);
        }

        @Override
        @SuppressWarnings("unchecked")
        public boolean importData(TransferSupport support) {
            try {
                List<File> files = (List<File>) support.getTransferable().getTransferData(DataFlavor.javaFileListFlavor);
                install(files);
                return true;
            } catch (Exception e) {
                error("拖放失败", e);
                return false;
            }
        }
    }
}
