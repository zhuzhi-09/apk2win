$ErrorActionPreference = 'Continue'
$root = Split-Path -Parent (Split-Path -Parent $PSScriptRoot)

. (Join-Path $root 'tools\env.ps1')
$jdkBin = $A2W.JdkBin
if (-not $jdkBin) { throw 'javac.exe not found (see tools\paths.json)' }
$javac = Join-Path $jdkBin 'javac.exe'
$jarExe = Join-Path $jdkBin 'jar.exe'
$androidJar = $A2W.AndroidJar
$d8 = Join-Path $A2W.BuildTools 'd8.bat'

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
