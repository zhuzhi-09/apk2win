package apk2win.runtime;

import android.content.Context;
import android.content.pm.ApplicationInfo;
import android.graphics.Bitmap;
import android.graphics.Canvas;
import android.graphics.drawable.Drawable;
import java.awt.image.BufferedImage;
import java.nio.file.Files;
import java.nio.file.Path;
import java.nio.file.Paths;
import javax.imageio.ImageIO;

/**
 * The launcher icon as the app itself draws it. The installer decodes icons straight from the
 * APK, which covers PNG bitmaps but not WebP or vector drawables; the running app has the whole
 * framework, so it renders whatever its icon is (adaptive, vector, WebP) into
 * /data/app/&lt;pkg&gt;/icon.png, once, for the manager and shortcuts.
 */
final class AppIcon {
    /** Same size as the installer's icons (ApkInfo.ICON_SIZE). */
    private static final int SIZE = 192;

    private AppIcon() {}

    static void saveIfMissing(Context context) {
        String appJar = System.getProperty("apk2win.appJar");
        if (appJar == null) return;
        try {
            Path png = Paths.get(appJar).getParent().getParent().resolve("icon.png"); // <pkg>/oat/app.jar
            if (Files.exists(png)) return;
            ApplicationInfo info = context.getApplicationInfo();
            if (info.icon == 0) return; // the default icon says nothing about the app
            Drawable icon = context.getPackageManager().getApplicationIcon(info);
            Bitmap bitmap = Bitmap.createBitmap(SIZE, SIZE, Bitmap.Config.ARGB_8888);
            icon.setBounds(0, 0, SIZE, SIZE);
            icon.draw(new Canvas(bitmap));
            int[] pixels = new int[SIZE * SIZE];
            bitmap.getPixels(pixels, 0, SIZE, 0, 0, SIZE, SIZE);
            bitmap.recycle();
            BufferedImage img = new BufferedImage(SIZE, SIZE, BufferedImage.TYPE_INT_ARGB);
            img.setRGB(0, 0, SIZE, SIZE, pixels, 0, SIZE);
            Path tmp = png.resolveSibling("icon.png.tmp");
            ImageIO.write(img, "png", tmp.toFile());
            Files.move(tmp, png, java.nio.file.StandardCopyOption.REPLACE_EXISTING);
            System.out.println("[apk2win] icon rendered: " + png);
        } catch (Throwable t) {
            // Cosmetic only; never let it disturb the app.
            System.out.println("[apk2win] could not render the icon: " + t);
        }
    }
}
