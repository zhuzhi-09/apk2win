package apk2win.launcher;

import java.nio.file.Files;
import java.nio.file.Path;
import java.nio.file.Paths;
import java.util.List;

/**
 * apk2win command line. Without arguments it opens the app manager window.
 *
 * <pre>
 *   apk2win                          open the app manager
 *   apk2win install &lt;app.apk&gt;        install or update an app (keeps its data)
 *   apk2win list                     list installed apps
 *   apk2win run &lt;package|app.apk&gt;    run an installed app (an .apk is installed first)
 *   apk2win uninstall &lt;package&gt; [--keep-data]
 *   apk2win clear-data &lt;package&gt;
 *   apk2win shortcut &lt;package&gt;      create a desktop shortcut
 * </pre>
 */
public final class Main {
    public static void main(String[] args) throws Exception {
        args = unicodeArgs(args);
        Home home = Home.locate();
        AppRegistry registry = new AppRegistry(home);
        String cmd = args.length == 0 ? "manager" : args[0];
        try {
            switch (cmd) {
                case "manager" -> ManagerWindow.open(home, registry);
                case "install" -> {
                    need(args, 2);
                    AppRegistry.App app = registry.install(Paths.get(args[1]).toAbsolutePath(), Main::log);
                    log(app.pkg() + " " + app.versionName() + (app.hasNativeCode()
                            ? "  (" + app.nativeNote() + ")" : ""));
                }
                case "list" -> {
                    List<AppRegistry.App> apps = registry.list();
                    if (apps.isEmpty()) log("没有已安装的应用");
                    for (AppRegistry.App a : apps) {
                        System.out.printf("%-40s %-12s %s%s%n", a.pkg(), a.versionName(), a.label(),
                                a.hasNativeCode() ? "  [native: " + a.abis() + "]" : "");
                    }
                }
                case "run" -> {
                    need(args, 2);
                    AppRegistry.App app = resolve(registry, args[1]);
                    registry.ensurePrepared(app, Main::log);
                    String shell = app.bypassedShell();
                    if (shell != null) {
                        log("注意：" + String.format(ShellBypass.RISK_WARNING, ShellBypass.vendor(shell)).replace("\n", ""));
                    }
                    System.exit(HostLauncher.run(home, app));
                }
                case "uninstall" -> {
                    need(args, 2);
                    boolean keep = args.length > 2 && args[2].equals("--keep-data");
                    requireInstalled(registry, args[1]);
                    registry.uninstall(args[1], keep);
                    log("已卸载 " + args[1] + (keep ? "（保留数据）" : ""));
                }
                case "clear-data" -> {
                    need(args, 2);
                    requireInstalled(registry, args[1]);
                    registry.clearData(args[1]);
                    log("已清除 " + args[1] + " 的数据");
                }
                case "shortcut" -> {
                    need(args, 2);
                    Path lnk = Shortcuts.createDesktopShortcut(home, requireInstalled(registry, args[1]));
                    log("已创建快捷方式 " + lnk);
                }
                default -> usage();
            }
        } catch (java.io.IOException e) {
            System.err.println("[apk2win] 错误: " + e.getMessage());
            System.exit(1);
        }
    }

    /** A package name of an installed app, or an .apk file (installed first if needed). */
    private static AppRegistry.App resolve(AppRegistry registry, String arg) throws java.io.IOException {
        Path file = Paths.get(arg);
        if (arg.toLowerCase().endsWith(".apk") && Files.isRegularFile(file)) {
            AppRegistry.App app = registry.findInstalled(file.toAbsolutePath());
            return app != null ? app : registry.install(file.toAbsolutePath(), Main::log);
        }
        return requireInstalled(registry, arg);
    }

    private static AppRegistry.App requireInstalled(AppRegistry registry, String pkg) throws java.io.IOException {
        AppRegistry.App app = registry.get(pkg);
        if (app == null) throw new java.io.IOException("没有安装 " + pkg);
        return app;
    }

    /**
     * The arguments as apk2win.ps1 passed them in APK2WIN_ARGV (read as UTF-16, unlike the
     * command line, which Java decodes with the ANSI code page). Used only when it describes
     * this very command line: same count, and equal wherever the ANSI decoding kept a character.
     */
    static String[] unicodeArgs(String[] args) {
        String env = System.getenv("APK2WIN_ARGV");
        if (env == null || args.length == 0) return args;
        String[] wide = env.split("\n", -1);
        if (wide.length != args.length) return args;
        for (int i = 0; i < args.length; i++) {
            if (!sameModuloLoss(args[i], wide[i])) return args;
        }
        return wide;
    }

    private static boolean sameModuloLoss(String ansi, String wide) {
        if (ansi.equals(wide)) return true;
        // A character the code page lacks becomes '?'; a supplementary one may become two.
        int a = 0, w = 0;
        while (a < ansi.length() && w < wide.length()) {
            char c = ansi.charAt(a);
            int cp = wide.codePointAt(w);
            if (c == cp || c == '?') {
                a++;
                w += Character.charCount(cp);
            } else {
                return false;
            }
        }
        return a == ansi.length() && w == wide.length();
    }

    private static void need(String[] args, int n) {
        if (args.length < n) usage();
    }

    private static void usage() {
        System.err.println("""
                用法:
                  apk2win                          打开应用管理器
                  apk2win install <app.apk>        安装或更新应用（保留数据）
                  apk2win list                     列出已安装应用
                  apk2win run <包名|app.apk>       运行应用（.apk 会先安装）
                  apk2win uninstall <包名> [--keep-data]
                  apk2win clear-data <包名>
                  apk2win shortcut <包名>          在桌面创建快捷方式""");
        System.exit(2);
    }

    static void log(String msg) {
        System.out.println("[apk2win] " + msg);
    }
}
