# build.sh: the test app that has only an arm64 library -> out/abi.apk
cd "$(dirname "$0")"; O=/d/claude-work/abiapp; rm -rf $O; mkdir -p $O/cls $O/lib/arm64-v8a; W=$(cygpath -m $O); T=E:/DevTools/android-sdk; J=/e/DevTools/jdk-17/bin; P=$T/platforms/android-35/android.jar; B=/e/DevTools/android-sdk/build-tools/35.0.0; SR=/e/DevTools/android-sdk/ndk/30.0.16248370/toolchains/llvm/prebuilt/windows-x86_64
$SR/bin/clang.exe --target=aarch64-linux-android30 --sysroot=$(cygpath -m $SR/sysroot) -shared -fPIC -O1 -o $O/lib/arm64-v8a/libabi.so abi.c || exit 1
$J/javac --release 11 -nowarn -cp $P -d $O/cls $(find src -name '*.java') 2>&1 | grep -v "^Note\|warning"
export JAVA_HOME=/e/DevTools/jdk-17 PATH=$J:$PATH
cmd //c "E:\\DevTools\\android-sdk\\build-tools\\35.0.0\\d8.bat --min-api 26 --lib $P --output $W $(find $O/cls -name '*.class' | xargs -n1 cygpath -m | tr '\n' ' ')" 2>&1 | grep -v "^Warning"
$B/aapt2.exe link -o $O/u.apk -I $P --manifest AndroidManifest.xml || exit 1
(cd $O && python -I -c "
import zipfile
z=zipfile.ZipFile('u.apk','a',zipfile.ZIP_DEFLATED); z.write('classes.dex'); z.write('lib/arm64-v8a/libabi.so'); z.close()")
$B/zipalign.exe -f 4 $W/u.apk $W/a.apk; [ -f /d/claude-work/test.jks ] || $J/keytool -genkeypair -keystore D:/claude-work/test.jks -storepass android -keypass android -alias t -keyalg RSA -validity 9999 -dname CN=x86dbt-test 2>/dev/null
cmd //c "E:\\DevTools\\android-sdk\\build-tools\\35.0.0\\apksigner.bat sign --ks D:\\claude-work\\test.jks --ks-pass pass:android --out $W/abi.apk $W/a.apk" 2>&1 | grep -v "^WARNING"; ls -la $O/abi.apk
