#!/bin/sh
# Builds hello.apk with raw SDK tools (no Gradle). Usage: sh build.sh
set -e
SDK=/d/DevTools/android-sdk
BT=$SDK/build-tools/35.0.0
JAR=$SDK/platforms/android-35/android.jar
cd "$(dirname "$0")"
rm -rf build && mkdir -p build/gen build/classes build/dex
"$BT/aapt2" compile --dir res -o build/res.zip
"$BT/aapt2" link -o build/unaligned.apk -I "$JAR" --manifest AndroidManifest.xml --java build/gen build/res.zip
javac -nowarn -source 8 -target 8 -bootclasspath "$(cygpath -w "$JAR");$(cygpath -w "$BT/core-lambda-stubs.jar")" -d build/classes $(find src build/gen -name "*.java")
"$BT/d8.bat" --min-api 24 --lib "$JAR" --output build/dex $(find build/classes -name '*.class')
(cd build/dex && zip -q ../unaligned.apk classes.dex 2>/dev/null) || python -c "import zipfile,sys; z=zipfile.ZipFile('build/unaligned.apk','a'); z.write('build/dex/classes.dex','classes.dex'); z.close()"
"$BT/zipalign.exe" -f 4 build/unaligned.apk hello.apk
echo "built $(pwd)/hello.apk"
