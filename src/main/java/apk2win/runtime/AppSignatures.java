package apk2win.runtime;

import android.content.pm.PackageInfo;
import android.content.pm.PackageManager;
import android.content.pm.Signature;
import java.io.File;
import java.io.InputStream;
import java.security.cert.Certificate;
import java.security.cert.CertificateFactory;
import java.util.ArrayList;
import java.util.Collections;
import java.util.List;
import java.util.zip.ZipEntry;
import java.util.zip.ZipFile;
import org.robolectric.shadow.api.Shadow;
import org.robolectric.shadows.ShadowPackageManager;

/**
 * Fills {@code PackageInfo.signatures} for the app itself with the certificates its APK was signed
 * with. Robolectric leaves them null; apps that check their own signature from native code
 * (NetEase Cloud Music) take the array's length without a null check and crash the JVM.
 *
 * <p>Read from the v1 (JAR) signature block. An APK signed only with v2+ keeps them null for now.
 */
final class AppSignatures {
    private static volatile boolean installed;

    private AppSignatures() {}

    static void install(PackageManager pm, String pkg) {
        if (installed) return;
        synchronized (AppSignatures.class) {
            if (installed) return;
            // The app's own entry is registered only partway through startup: try again until then.
            PackageInfo info = ((ShadowPackageManager) Shadow.extract(pm)).getInternalMutablePackageInfo(pkg);
            if (info == null) return;
            installed = true;
            if (info.signatures != null) return;
            List<Signature> signatures = read(new File("/data/app/" + pkg + "/base.apk"));
            if (!signatures.isEmpty()) info.signatures = signatures.toArray(new Signature[0]);
        }
    }

    private static List<Signature> read(File apk) {
        List<Signature> out = new ArrayList<>();
        try (ZipFile zip = new ZipFile(apk)) {
            for (ZipEntry e : Collections.list(zip.entries())) {
                String n = e.getName().toUpperCase();
                if (!n.startsWith("META-INF/") || n.indexOf('/', 9) >= 0
                        || !(n.endsWith(".RSA") || n.endsWith(".DSA") || n.endsWith(".EC"))) continue;
                try (InputStream in = zip.getInputStream(e)) {
                    // A PKCS#7 SignedData block; the signer's certificate comes first.
                    for (Certificate c : CertificateFactory.getInstance("X.509").generateCertificates(in)) {
                        out.add(new Signature(c.getEncoded()));
                        break;
                    }
                }
            }
        } catch (Exception e) {
            System.err.println("[apk2win] cannot read the signing certificate of " + apk + ": " + e);
        }
        return out;
    }
}
