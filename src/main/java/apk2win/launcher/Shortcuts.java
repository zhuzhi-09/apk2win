package apk2win.launcher;

import java.io.ByteArrayOutputStream;
import java.io.File;
import java.io.IOException;
import java.nio.ByteBuffer;
import java.nio.ByteOrder;
import java.nio.charset.StandardCharsets;
import java.nio.file.Files;
import java.nio.file.Path;
import java.nio.file.Paths;
import java.util.Base64;

/** Windows shortcuts (.lnk) that start an app, or the manager, without a console window. */
final class Shortcuts {
    private Shortcuts() {}

    static Path createDesktopShortcut(Home home, AppRegistry.App app) throws IOException {
        Path ico = null;
        if (Files.isRegularFile(app.icon())) {
            ico = app.dir().resolve("icon.ico");
            writeIco(Files.readAllBytes(app.icon()), ico);
        }
        return create(home, app.label(), "run " + app.pkg(), ico, app.label() + " (apk2win)");
    }

    static Path createManagerShortcut(Home home) throws IOException {
        return create(home, "apk2win 应用管理器", "", null, "管理在 Windows 上运行的 Android 应用");
    }

    /** Creates Desktop\&lt;name&gt;.lnk running "javaw ... apk2win.launcher.Main &lt;args&gt;". */
    private static Path create(Home home, String name, String args, Path icon, String description)
            throws IOException {
        Path javaw = Paths.get(System.getProperty("java.home"), "bin", "javaw.exe");
        // The lib folder of the installed distribution: every jar there is on the classpath.
        Path lib = libDir();
        // Same ceiling as `install` (build.gradle): `run` re-converts the DEX after a converter
        // upgrade. SerialGC only grows the heap as far as it is actually needed.
        String arguments = "-Xmx1024m -XX:+UseSerialGC -XX:TieredStopAtLevel=1 -cp \"" + lib + File.separator
                + "*\" apk2win.launcher.Main " + args;
        String safeName = name.replaceAll("[\\\\/:*?\"<>|]", "_");
        String ps = String.join("\n",
                "$ProgressPreference = 'SilentlyContinue'",
                "$desktop = [Environment]::GetFolderPath('Desktop')",
                "$path = Join-Path $desktop " + psQuote(safeName + ".lnk"),
                "$s = (New-Object -ComObject WScript.Shell).CreateShortcut($path)",
                "$s.TargetPath = " + psQuote(javaw.toString()),
                "$s.Arguments = " + psQuote(arguments.trim()),
                "$s.WorkingDirectory = " + psQuote(home.dir.toString()),
                "$s.Description = " + psQuote(description),
                icon != null ? "$s.IconLocation = " + psQuote(icon + ",0") : "",
                "$s.Save()",
                "Write-Output $path");
        String encoded = Base64.getEncoder().encodeToString(ps.getBytes(StandardCharsets.UTF_16LE));
        // stdout carries only the result path; stderr (errors, CLIXML noise) goes to a temp file.
        Path err = Files.createTempFile("apk2win-shortcut", ".txt");
        try {
            Process p = new ProcessBuilder("powershell", "-NoProfile", "-NonInteractive", "-EncodedCommand", encoded)
                    .redirectError(err.toFile()).start();
            p.getOutputStream().close();
            String out = new String(p.getInputStream().readAllBytes(), java.nio.charset.Charset.defaultCharset()).trim();
            if (p.waitFor() != 0 || out.isEmpty()) {
                throw new IOException("创建快捷方式失败: " + Files.readString(err, java.nio.charset.Charset.defaultCharset()).trim());
            }
            String[] lines = out.split("\\R");
            return Paths.get(lines[lines.length - 1].trim());
        } catch (InterruptedException e) {
            Thread.currentThread().interrupt();
            throw new IOException(e);
        } finally {
            Files.deleteIfExists(err);
        }
    }

    private static Path libDir() throws IOException {
        try {
            Path jar = Paths.get(Shortcuts.class.getProtectionDomain().getCodeSource().getLocation().toURI());
            return Files.isDirectory(jar) ? jar : jar.getParent();
        } catch (java.net.URISyntaxException e) {
            throw new IOException(e);
        }
    }

    private static String psQuote(String s) {
        return "'" + s.replace("'", "''") + "'";
    }

    /** Writes a single-image .ico that embeds the PNG as is (supported since Windows Vista). */
    static void writeIco(byte[] png, Path ico) throws IOException {
        int width = ByteBuffer.wrap(png, 16, 4).getInt();
        int height = ByteBuffer.wrap(png, 20, 4).getInt();
        ByteBuffer header = ByteBuffer.allocate(6 + 16).order(ByteOrder.LITTLE_ENDIAN);
        header.putShort((short) 0).putShort((short) 1).putShort((short) 1); // reserved, type=icon, count
        header.put((byte) (width >= 256 ? 0 : width)).put((byte) (height >= 256 ? 0 : height));
        header.put((byte) 0).put((byte) 0);                                 // palette, reserved
        header.putShort((short) 1).putShort((short) 32);                    // planes, bpp
        header.putInt(png.length).putInt(6 + 16);                          // size, offset
        ByteArrayOutputStream out = new ByteArrayOutputStream();
        out.write(header.array());
        out.write(png);
        Files.write(ico, out.toByteArray());
    }
}
