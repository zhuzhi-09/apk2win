# Toolchain locations for every build script: dot-source this file, then use $A2W.
# The defaults live in tools\paths.json (also read by tools\a2w_paths.py): when the tools move,
# change them there. Environment variables override single entries.
function Get-A2WPaths {
    $j = Get-Content -Raw -LiteralPath (Join-Path $PSScriptRoot 'paths.json') | ConvertFrom-Json
    function Pick($names, $default) {
        foreach ($n in $names) { if (Test-Path "env:$n") { return (Get-Item "env:$n").Value } }
        $default
    }
    $p = @{}
    $p.DevTools = Pick 'A2W_DEVTOOLS' $j.devtools
    $p.Tools = Pick 'A2W_TOOLS' "$($p.DevTools)\tools"
    $p.Dl = Pick 'A2W_DL' "$($p.DevTools)\dl"
    $p.Sdk = Pick @('ANDROID_HOME', 'ANDROID_SDK_ROOT') "$($p.DevTools)\android-sdk"
    $p.Ndk = Pick 'A2W_NDK' "$($p.Sdk)\ndk\$($j.ndk_version)"
    $p.Llvm = "$($p.Ndk)\toolchains\llvm\prebuilt\windows-x86_64"
    $p.Msvc = Pick 'A2W_MSVC' $j.msvc
    $p.WinSdk = Pick 'A2W_WINSDK' $j.winsdk
    $p.WinSdkVersion = Pick 'A2W_WINSDK_VERSION' $j.winsdk_version
    $p.Dynarmic = Pick 'A2W_DYNARMIC_SRC' "$($p.Tools)\src\dynarmic"
    $p.Boost = Pick 'A2W_BOOST' "$($p.Tools)\src\boost"
    $p.BuildTools = "$($p.Sdk)\build-tools\$($j.build_tools)"
    $p.AndroidJar = "$($p.Sdk)\platforms\$($j.platform)\android.jar"
    $p.GradleHome = Pick 'GRADLE_USER_HOME' "$($p.DevTools)\gradle-home"
    # javac + jar + java: the JDK next to the other tools, else JAVA_HOME, else PATH.
    $onPath = Get-Command javac.exe -ErrorAction SilentlyContinue | Select-Object -First 1
    $p.JdkBin = @("$($p.DevTools)\jdk-17\bin", "$($p.DevTools)\jdk-21\bin",
        $(if ($env:JAVA_HOME) { "$env:JAVA_HOME\bin" }), $(if ($onPath) { Split-Path -Parent $onPath.Source })) |
        Where-Object { $_ -and (Test-Path -LiteralPath "$_\javac.exe") } | Select-Object -First 1
    $p
}
$A2W = Get-A2WPaths
