import com.googlecode.d2j.dex.Dex2jar;
import com.googlecode.d2j.reader.MultiDexFileReader;
import java.nio.file.*;

/** Build-time helper: turn the rootfs framework.jar (dex) into a class jar usable as a javac
 *  classpath, so hidden AIDL Stub classes (IActivityManager.Stub, ...) can be subclassed. */
public class FwClasses {
    public static void main(String[] a) throws Exception {
        byte[] in = Files.readAllBytes(Paths.get(a[0]));
        Path out = Paths.get(a[1]);
        Files.deleteIfExists(out);
        Dex2jar.from(MultiDexFileReader.open(in))
                .skipDebug(true)
                .skipExceptions(true)
                .reUseReg(false)
                .optimizeSynchronized(false)
                .to(out);
        System.out.println("wrote " + out + " " + Files.size(out));
    }
}
