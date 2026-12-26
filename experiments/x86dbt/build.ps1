# Builds the feasibility test (see README.md): dbt.exe, and bench.c for three targets.
$ErrorActionPreference = 'Stop'
$here = $PSScriptRoot
$out = Join-Path $here 'out'
New-Item -ItemType Directory -Force $out | Out-Null

. (Join-Path $here '..\..\tools\env.ps1')
$msvc = $A2W.Msvc
$kits = $A2W.WinSdk
$kitsVer = $A2W.WinSdkVersion
$llvm = $A2W.Llvm
$clang = "$llvm\bin\clang.exe"
$sysroot = "$llvm\sysroot"
$env:INCLUDE = "$msvc\include;$kits\Include\$kitsVer\ucrt;$kits\Include\$kitsVer\shared;$kits\Include\$kitsVer\um"
$env:LIB = "$msvc\lib\x64;$kits\Lib\$kitsVer\ucrt\x64;$kits\Lib\$kitsVer\um\x64"
$env:PATH = "$msvc\bin\HostX64\x64;$kits\bin\$kitsVer\x64;$env:PATH"

function Run($exe) {
    & $exe @args
    if ($LASTEXITCODE -ne 0) { throw "$exe failed ($LASTEXITCODE)" }
}

$bench = Join-Path $here 'bench.c'
# Android static executables (bionic), same compiler and flags for both ISAs.
foreach ($t in 'x86_64', 'aarch64') {
    Run $clang --target=$t-linux-android30 --sysroot=$sysroot -O2 -static '-Wl,--image-base=0x30000000' -o "$out\bench-$t" $bench
}
# Dynamic arm64 executable (for Digitalis / Berberis real-app dynamic path).
Run $clang --target=aarch64-linux-android30 --sysroot=$sysroot -O2 -o "$out\bench-aarch64-dyn" $bench
# Static arm64 executable linked with musl (no Scudo ARM64 TBI, for same-binary Berberis vs dynarmic comparison).
$repoRoot = Split-Path (Split-Path $here)
$musl = Join-Path $repoRoot '.cache\musl-sysroot\usr'
if (Test-Path "$musl\lib\libc.a") {
    $rt = Get-ChildItem "$llvm\lib\clang" -Recurse -Filter 'libclang_rt.builtins-aarch64-android.a' | Select-Object -First 1 -ExpandProperty FullName
    Run $clang --target=aarch64-linux-musl -nostdlib "-I$musl\include" -O2 -static '-Wl,--image-base=0x30000000' `
        "$musl\lib\crt1.o" "$musl\lib\crti.o" $bench "$musl\lib\libc.a" $rt "$musl\lib\crtn.o" -o "$out\bench-aarch64-musl"
}
# HelloArt dex jar for Android 16 dalvikvm64 verification (built with javac + Android build-tools d8).
$d8 = "$($A2W.BuildTools)\d8.bat"
if ((Test-Path $d8) -and $A2W.JdkBin) {
    $javac = "$($A2W.JdkBin)\javac.exe"
    $clsDir = Join-Path $out 'hello_cls'
    New-Item -ItemType Directory -Force $clsDir | Out-Null
    Run $javac --release 11 -d $clsDir (Join-Path $here 'HelloArt.java')
    Run $d8 --output "$out\hello.jar" "$clsDir\HelloArt.class"
    $clsDir = Join-Path $out 'zygote_cls'
    New-Item -ItemType Directory -Force $clsDir | Out-Null
    Run $javac --release 11 -d $clsDir (Join-Path $here 'ZygoteTest.java') (Join-Path $here 'GcTest.java')
    Run $d8 --output "$out\zygotetest.jar" @(Get-ChildItem "$clsDir\*.class" | ForEach-Object { $_.FullName })
} elseif (Test-Path (Join-Path $repoRoot '.cache\hello.jar')) {
    Copy-Item (Join-Path $repoRoot '.cache\hello.jar') "$out\hello.jar" -Force
}
# What runs inside Android for the desktop (see desktop/src/x86dbt/Desktop.java), against stubs of a few system classes.
$platform = Join-Path (Split-Path (Split-Path $A2W.BuildTools)) 'platforms\android-35\android.jar'
if ((Test-Path $d8) -and $A2W.JdkBin -and (Test-Path $platform)) {
    $stubs = Join-Path $out 'desktop\stubs'
    $cls = Join-Path $out 'desktop\cls'
    foreach ($d in $stubs, $cls) { if (Test-Path $d) { Remove-Item -Recurse -Force $d }; New-Item -ItemType Directory -Force $d | Out-Null }
    Run $javac --release 17 -nowarn -cp $platform -d $stubs @(Get-ChildItem -Recurse -Filter *.java (Join-Path $here 'desktop\stubs') | ForEach-Object { $_.FullName })
    Run $javac --release 17 -nowarn -cp "$platform;$stubs" -d $cls @(Get-ChildItem -Recurse -Filter *.java (Join-Path $here 'desktop\src') | ForEach-Object { $_.FullName })
    Run $d8 --min-api 34 --lib $platform --classpath $stubs --output "$out\x86dbt-desktop.jar" @(Get-ChildItem -Recurse -Filter *.class $cls | ForEach-Object { $_.FullName })
}
if ((Test-Path $d8) -and $A2W.JdkBin -and (Test-Path $platform)) { & (Join-Path $here 'ime\build.ps1') -Out $out }
Run $clang --target=x86_64-linux-android34 --sysroot=$sysroot -O2 -shared -fPIC '-Wl,-soname,libx86dbt_desktop.so' -o "$out\libx86dbt_desktop.so" (Join-Path $here 'desktop\native.c') -landroid -lnativewindow -ldl
# fork for ZygoteTest, and what init does for the zygote.
Run $clang --target=x86_64-linux-android30 --sysroot=$sysroot -O2 -shared -fPIC -o "$out\libzygotetest.so" (Join-Path $here 'zygotetest.c')
Run $clang --target=x86_64-linux-android30 --sysroot=$sysroot -O2 -static -o "$out\zygote-init" (Join-Path $here 'zygote-init.c')
Run $clang --target=x86_64-linux-android30 --sysroot=$sysroot -O1 -o "$out\test-binder" (Join-Path $here 'test-binder.c') -lbinder_ndk -ldl
# Android: a small init, and the Vulkan driver that passes everything on to SwiftShader.
Run $clang --target=x86_64-linux-android30 --sysroot=$sysroot -O1 -static -o "$out\android-init" (Join-Path $here 'android-init.c')
Run $clang --target=x86_64-linux-android34 --sysroot=$sysroot -O1 -o "$out\x86dbt-apexd" (Join-Path $here 'apex-service.c') -lbinder_ndk -llog
Run $clang --target=x86_64-linux-android34 --sysroot=$sysroot -O2 -shared -fPIC -fvisibility=hidden '-Wl,-soname,libx86dbt_bridge.so' -o "$out\libx86dbt_bridge.so" (Join-Path $here 'native-bridge.c') -llog
Run $clang --target=x86_64-linux-android34 --sysroot=$sysroot -O1 -o "$out\x86dbt-iptables-restore" (Join-Path $here 'iptables-restore.c')
Run $clang --target=x86_64-linux-android30 --sysroot=$sysroot -O1 -static -o "$out\test-unix" (Join-Path $here 'test-unix.c')
Run $clang --target=x86_64-linux-android30 --sysroot=$sysroot -O1 -static -o "$out\test-wait" (Join-Path $here 'test-wait.c')
Run $clang --target=x86_64-linux-android30 --sysroot=$sysroot -O1 -static -o "$out\test-jit" (Join-Path $here 'test-jit.c')
Run $clang --target=x86_64-linux-android30 --sysroot=$sysroot -O1 -static -mno-red-zone -o "$out\test-flags" (Join-Path $here 'test-flags.c')
Run python (Join-Path $here 'gen_vulkan_icd.py') "$sysroot\usr\include" "$out\vulkan-icd.inc"
Run $clang --target=x86_64-linux-android34 --sysroot=$sysroot -O2 -Wno-unused-function -shared -fPIC -fvisibility=hidden "-I$out" -o "$out\vulkan.x86dbt.so" (Join-Path $here 'vulkan-icd.c') -lnativewindow '-Wl,--unresolved-symbols=ignore-all'
# Android's OpenGL ES driver, which passes everything on to the graphics card; and the other end of it, for dbt.exe.
# That end needs ANGLE for Windows (libEGL.dll, libGLESv2.dll, d3dcompiler_47.dll) beside dbt.exe; without it Android draws on the CPU.
Run python (Join-Path $here 'gen_gl.py') "$sysroot\usr\include" (Join-Path $here 'gl-driver.c') "$out\gl-driver.inc" "$out\gl-host.inc"
Run $clang --target=x86_64-linux-android34 --sysroot=$sysroot -O2 -Wno-unused-function -shared -fPIC -fvisibility=hidden "-I$out" -o "$out\libGLES_x86dbt.so" (Join-Path $here 'gl-driver.c') -lnativewindow -llog '-Wl,--unresolved-symbols=ignore-all'
Run $clang --target=x86_64-linux-android34 --sysroot=$sysroot -O1 -o "$out\test-gl" (Join-Path $here 'test-gl.c') -ldl
# Native Windows baseline, same compiler (the NDK has no lld-link: MSVC's linker links it).
Run $clang --target=x86_64-pc-windows-msvc -O2 -c -o "$out\bench-native.obj" $bench
Run "$msvc\bin\HostX64\x64\link.exe" /nologo "/OUT:$out\bench-native.exe" "$out\bench-native.obj" libcmt.lib

# dbt.exe: the translator, with Zydis (decoder + encoder) from the dynarmic checkout.
$ext = "$($A2W.Dynarmic)\externals"
# The formatter is not needed (and its String.c would clash with Zycore's String.obj).
$zsrc = @(Get-ChildItem "$ext\zydis\src\*.c", "$ext\zycore\src\*.c", "$ext\zycore\src\API\*.c" |
    Where-Object { $_.Name -notmatch '^(Formatter|Disassembler)' -and !($_.Name -eq 'String.c' -and $_.DirectoryName -like '*zydis*') } |
    ForEach-Object { $_.FullName })
Run rc.exe /nologo "/fo$out\dbt.res" (Join-Path $here 'dbt.rc')
Push-Location $out
try {
    # High-entropy ASLR keeps Windows' own allocations out of the low 4 GiB, which the guest uses.
    Run cl.exe /nologo /O2 /MT /EHsc /std:c++20 /W3 /DZYDIS_STATIC_BUILD /DZYCORE_STATIC_BUILD `
        "/I$ext\zydis\include" "/I$ext\zycore\include" "/I$ext\zydis\src" `
        (Join-Path $here 'dbt.cpp') @zsrc /Fe:dbt.exe user32.lib gdi32.lib dbt.res /link /HIGHENTROPYVA /MANIFEST:EMBED "/MANIFESTINPUT:$here\dbt.manifest"
} finally { Pop-Location }
Write-Host "built: $out"
