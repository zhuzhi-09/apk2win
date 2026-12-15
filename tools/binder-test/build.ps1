$ErrorActionPreference = 'Continue'
$root = Split-Path -Parent (Split-Path -Parent $PSScriptRoot)

function Find-JdkBin {
    foreach ($p in @('D:\DevTools\jdk-17\bin\javac.exe', 'D:\DevTools\jdk-21\bin\javac.exe')) {
        if (Test-Path -LiteralPath $p) { return (Split-Path -Parent $p) }
    }
    $found = Get-ChildItem 'D:\DevTools' -Recurse -Filter 'javac.exe' -ErrorAction SilentlyContinue | Select-Object -First 1
    if ($found) { return $found.DirectoryName }
    throw 'javac.exe not found'
}

$jdkBin = Find-JdkBin
$javac = Join-Path $jdkBin 'javac.exe'
$jarExe = Join-Path $jdkBin 'jar.exe'
$androidJar = 'D:\DevTools\android-sdk\platforms\android-35\android.jar'
$d8 = 'D:\DevTools\android-sdk\build-tools\35.0.0\d8.bat'

$cache = Join-Path $root '.cache\binder_test_build'
if (Test-Path -LiteralPath $cache) { Remove-Item -Recurse -Force $cache }
New-Item -ItemType Directory -Force -Path $cache | Out-Null

& $javac --release 8 -cp $androidJar -d $cache (Join-Path $PSScriptRoot 'BinderTest.java')
if ($LASTEXITCODE -ne 0) { exit $LASTEXITCODE }

$clsJar = Join-Path $cache 'classes.jar'
& $jarExe cf $clsJar -C $cache .
if ($LASTEXITCODE -ne 0) { exit $LASTEXITCODE }

$dstDir = Join-Path $root 'android-rootfs\data\local\tmp'
New-Item -ItemType Directory -Force -Path $dstDir | Out-Null
$dst = Join-Path $dstDir 'binder-test.jar'
& $d8 --lib $androidJar --min-api 30 --output $dst $clsJar
if ($LASTEXITCODE -ne 0) { exit $LASTEXITCODE }

Write-Host "binder-test.jar -> $dst ($((Get-Item $dst).Length) bytes)"
