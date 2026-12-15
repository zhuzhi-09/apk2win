$ErrorActionPreference = 'Continue'
$root = Split-Path -Parent $PSScriptRoot

function Find-JdkBin {
    $preferred = @(
        'D:\DevTools\jdk-17\bin\javac.exe',
        'D:\DevTools\jdk-21\bin\javac.exe'
    )
    foreach ($p in $preferred) {
        if (Test-Path -LiteralPath $p) { return (Split-Path -Parent $p) }
    }
    $found = Get-ChildItem 'D:\DevTools' -Recurse -Filter 'javac.exe' -ErrorAction SilentlyContinue | Select-Object -First 1
    if ($found) { return $found.DirectoryName }
    $cmd = Get-Command javac.exe -ErrorAction SilentlyContinue
    if ($cmd) { return (Split-Path -Parent $cmd.Source) }
    throw 'javac.exe not found under D:\DevTools or PATH'
}

$jdkBin = Find-JdkBin
$javac = Join-Path $jdkBin 'javac.exe'
$jarExe = Join-Path $jdkBin 'jar.exe'
$bt = 'D:\DevTools\android-sdk\build-tools\35.0.0'
$androidJar = 'D:\DevTools\android-sdk\platforms\android-35\android.jar'
$d8 = Join-Path $bt 'd8.bat'
$aapt2 = Join-Path $bt 'aapt2.exe'
$aapt = Join-Path $bt 'aapt.exe'

$cacheRoot = Join-Path $root '.cache\wkbuild'
$hostCls = Join-Path $cacheRoot 'host_cls'
$hostDex = Join-Path $cacheRoot 'host_dex'
$demoGen = Join-Path $cacheRoot 'demo_gen'
$demoCls = Join-Path $cacheRoot 'demo_cls'
$demoDex = Join-Path $cacheRoot 'demo_dex'

foreach ($d in @($hostCls, $hostDex, $demoGen, $demoCls, $demoDex)) {
    if (Test-Path -LiteralPath $d) { Remove-Item -Recurse -Force $d }
    New-Item -ItemType Directory -Force -Path $d | Out-Null
}

# 0. Class-file view of the rootfs framework.jar (hidden AIDL Stubs) + generated service stubs.
$java = Join-Path $jdkBin 'java.exe'
$fwDir = Join-Path $root '.cache\fwclasses'
New-Item -ItemType Directory -Force -Path $fwDir | Out-Null
$gradleFiles = 'D:\DevTools\gradle-home\caches\modules-2\files-2.1'
$toolCp = (@(Get-ChildItem (Join-Path $gradleFiles 'de.femtopedia.dex2jar'), (Join-Path $gradleFiles 'org.ow2.asm') -Recurse -Filter '*.jar' |
    Where-Object { $_.Name -notlike '*sources*' } | ForEach-Object { $_.FullName })) -join ';'
$fwJar = Join-Path $root 'android-rootfs\system\framework\framework.jar'
$fwClasses = Join-Path $fwDir 'framework-classes.jar'
if (-not (Test-Path -LiteralPath $fwClasses) -or (Get-Item $fwClasses).LastWriteTime -lt (Get-Item $fwJar).LastWriteTime) {
    $fwToolCls = Join-Path $fwDir 'cls'
    & $javac -d $fwToolCls -cp $toolCp (Join-Path $root 'tools\fwclasses\FwClasses.java')
    if ($LASTEXITCODE -ne 0) { exit $LASTEXITCODE }
    Write-Host "dex2jar framework.jar..."
    & $java -Xmx3g -cp "$fwToolCls;$toolCp" FwClasses $fwJar $fwClasses
    if ($LASTEXITCODE -ne 0) { exit $LASTEXITCODE }
}
# The Wi-Fi APEX's framework jar (IWifiManager, WifiManager, ...), for the fake "wifi" service.
$wifiJar = Join-Path $root 'android-rootfs\apex\com.android.wifi\javalib\framework-wifi.jar'
$wifiClasses = Join-Path $fwDir 'framework-wifi-classes.jar'
if (-not (Test-Path -LiteralPath $wifiClasses) -or (Get-Item $wifiClasses).LastWriteTime -lt (Get-Item $wifiJar).LastWriteTime) {
    $fwToolCls = Join-Path $fwDir 'cls'
    & $javac -d $fwToolCls -cp $toolCp (Join-Path $root 'tools\fwclasses\FwClasses.java')
    if ($LASTEXITCODE -ne 0) { exit $LASTEXITCODE }
    Write-Host "dex2jar framework-wifi.jar..."
    & $java -Xmx2g -cp "$fwToolCls;$toolCp" FwClasses $wifiJar $wifiClasses
    if ($LASTEXITCODE -ne 0) { exit $LASTEXITCODE }
}
$fwCp = "$fwClasses;$wifiClasses"
$genToolCls = Join-Path $fwDir 'gencls'
& $javac -d $genToolCls -cp $toolCp (Join-Path $root 'tools\wkhost\gen\GenStubs.java')
if ($LASTEXITCODE -ne 0) { exit $LASTEXITCODE }
$genSrc = Join-Path $cacheRoot 'host_gen'
if (Test-Path -LiteralPath $genSrc) { Remove-Item -Recurse -Force $genSrc }
$fakeSrc = Get-Content -Raw (Join-Path $root 'tools\wkhost\src\com\wkernel\host\FakeServices.java')
$stubPairs = @([regex]::Matches($fakeSrc, '\{"[a-z_.]+", "([A-Za-z.]+)"\}') | ForEach-Object { $_.Groups[1].Value + '=' + $_.Groups[1].Value + '$Stub' } | Select-Object -Unique)
$stubPairs += 'android.view.IWindowSession=android.view.IWindowSession$Stub'
$stubPairs += 'android.content.IContentProvider=android.content.ContentProviderNative'
& $java -cp "$genToolCls;$toolCp" GenStubs $fwCp $genSrc @stubPairs | Out-Null
if ($LASTEXITCODE -ne 0) { exit $LASTEXITCODE }

# 1. Build wkhost.jar
$hostSrcs = @(Get-ChildItem (Join-Path $root 'tools\wkhost\src'), $genSrc -Recurse -Filter '*.java' | ForEach-Object { $_.FullName })
Write-Host "javac wkhost ($($hostSrcs.Count) files)..."
& $javac --release 8 -nowarn -cp "$fwCp;$androidJar" -d $hostCls @hostSrcs
if ($LASTEXITCODE -ne 0) { exit $LASTEXITCODE }

$hostClassesJar = Join-Path $cacheRoot 'wkhost-classes.jar'
& $jarExe cf $hostClassesJar -C $hostCls .
if ($LASTEXITCODE -ne 0) { exit $LASTEXITCODE }

$hostJarDstDir = Join-Path $root 'android-rootfs\data\local\tmp'
New-Item -ItemType Directory -Force -Path $hostJarDstDir | Out-Null
$hostJarDst = Join-Path $hostJarDstDir 'wkhost.jar'
& $d8 --lib $androidJar --classpath $fwClasses --classpath $wifiClasses --min-api 30 --output $hostJarDst $hostClassesJar
if ($LASTEXITCODE -ne 0) { exit $LASTEXITCODE }
Write-Host "wkhost.jar -> $hostJarDst ($((Get-Item $hostJarDst).Length) bytes)"

# 1b. Build wkhost-bootstubs.jar for missing Android 11 APEX classes in SystemServiceRegistry
$stubCls = Join-Path $cacheRoot 'stub_cls'
New-Item -ItemType Directory -Force -Path $stubCls | Out-Null
$stubSrcs = Get-ChildItem (Join-Path $root 'tools\wkhost\stubs') -Recurse -Filter '*.java' | ForEach-Object { $_.FullName }
& $javac --release 8 -cp $androidJar -d $stubCls @stubSrcs
if ($LASTEXITCODE -ne 0) { exit $LASTEXITCODE }
$stubClassesJar = Join-Path $cacheRoot 'wkhost-bootstubs-classes.jar'
& $jarExe cf $stubClassesJar -C $stubCls .
if ($LASTEXITCODE -ne 0) { exit $LASTEXITCODE }
$stubJarDst = Join-Path $hostJarDstDir 'wkhost-bootstubs.jar'
& $d8 --lib $androidJar --min-api 30 --output $stubJarDst $stubClassesJar
if ($LASTEXITCODE -ne 0) { exit $LASTEXITCODE }
Write-Host "wkhost-bootstubs.jar -> $stubJarDst ($((Get-Item $stubJarDst).Length) bytes)"

# 2. Small helper apps: com.wkernel.demo and the mode 2 home screen com.wkernel.launcher.
function Build-SmallApk([string]$name, [string]$pkg) {
    $dir = Join-Path $root "tools\$name"
    $work = Join-Path $cacheRoot $name
    if (Test-Path -LiteralPath $work) { Remove-Item -Recurse -Force $work }
    $gen = Join-Path $work 'gen'
    $cls = Join-Path $work 'cls'
    $dex = Join-Path $work 'dex'
    foreach ($d in @($gen, $cls, $dex)) { New-Item -ItemType Directory -Force -Path $d | Out-Null }
    $resZip = Join-Path $work 'res.zip'
    $unsignedApk = Join-Path $work 'base.apk'

    & $aapt2 compile --dir (Join-Path $dir 'res') -o $resZip
    if ($LASTEXITCODE -ne 0) { exit $LASTEXITCODE }
    & $aapt2 link -I $androidJar --manifest (Join-Path $dir 'AndroidManifest.xml') `
        --min-sdk-version 21 --target-sdk-version 30 --java $gen -o $unsignedApk $resZip
    if ($LASTEXITCODE -ne 0) { exit $LASTEXITCODE }

    $srcs = @()
    $srcs += Get-ChildItem $gen -Recurse -Filter '*.java' | ForEach-Object { $_.FullName }
    $srcs += Get-ChildItem (Join-Path $dir 'src') -Recurse -Filter '*.java' | ForEach-Object { $_.FullName }
    & $javac --release 8 -cp $androidJar -d $cls @srcs
    if ($LASTEXITCODE -ne 0) { exit $LASTEXITCODE }
    $classesJar = Join-Path $work 'classes.jar'
    & $jarExe cf $classesJar -C $cls .
    if ($LASTEXITCODE -ne 0) { exit $LASTEXITCODE }
    & $d8 --lib $androidJar --min-api 21 --output $dex $classesJar
    if ($LASTEXITCODE -ne 0) { exit $LASTEXITCODE }
    Push-Location $dex
    try {
        & $aapt add $unsignedApk classes.dex
        if ($LASTEXITCODE -ne 0) { exit $LASTEXITCODE }
    } finally {
        Pop-Location
    }
    $dstDir = Join-Path $root "android-rootfs\data\app\$pkg"
    New-Item -ItemType Directory -Force -Path $dstDir | Out-Null
    $dst = Join-Path $dstDir 'base.apk'
    Copy-Item -Force $unsignedApk $dst
    Write-Host "$name apk -> $dst ($((Get-Item $dst).Length) bytes)"
}

Build-SmallApk 'demoapp' 'com.wkernel.demo'
Build-SmallApk 'wklauncher' 'com.wkernel.launcher'
Build-SmallApk 'acttest' 'com.wkernel.acttest'

# Guest graphics library (LD_PRELOAD).
& (Join-Path $PSScriptRoot 'build-wkgfx.ps1')
