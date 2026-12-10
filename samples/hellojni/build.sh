#!/bin/sh
# Builds hellojni.apk (Java + arm64-v8a native library) with raw SDK/NDK tools. Usage: sh build.sh
set -e
SDK=/d/DevTools/android-sdk
NDK=$(ls -d /g/android-sdk/ndk/* | tail -1)
BT=$SDK/build-tools/35.0.0
JAR=$SDK/platforms/android-35/android.jar
CC="$NDK/toolchains/llvm/prebuilt/windows-x86_64/bin/aarch64-linux-android24-clang.cmd"
cd "$(dirname "$0")"
rm -rf build && mkdir -p build/gen build/classes build/dex build/lib/arm64-v8a
"$CC" -shared -fPIC -O2 -Wall -o build/lib/arm64-v8a/libhellojni.so jni/hellojni.c -llog -landroid -lEGL -lGLESv2
"$BT/aapt2" compile --dir res -o build/res.zip
"$BT/aapt2" link -o build/unaligned.apk -I "$JAR" --manifest AndroidManifest.xml --java build/gen build/res.zip
javac -nowarn -source 8 -target 8 -bootclasspath "$(cygpath -w "$JAR");$(cygpath -w "$BT/core-lambda-stubs.jar")" -d build/classes $(find src build/gen -name "*.java") 2>&1 | grep -v "^warning" || true
"$BT/d8.bat" --min-api 24 --lib "$JAR" --output build/dex $(find build/classes -name '*.class')
python - <<'PY'
import zipfile
z = zipfile.ZipFile('build/unaligned.apk', 'a')
z.write('build/dex/classes.dex', 'classes.dex')
z.write('build/lib/arm64-v8a/libhellojni.so', 'lib/arm64-v8a/libhellojni.so')
z.close()
PY
"$BT/zipalign.exe" -f 4 build/unaligned.apk hellojni.apk
echo "built $(pwd)/hellojni.apk"
