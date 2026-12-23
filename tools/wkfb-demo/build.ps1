# Build tools/wkfb-demo/WkfbDemo.java into a dex jar for wkernel's app_process64.
#
#   .\tools\wkfb-demo\build.ps1
#
# Output: tools\wkfb-demo\build\wkfb-demo.jar (classes.dex at the jar root) and a copy at
# android-rootfs\data\local\tmp\wkfb-demo.jar, which is what the run command expects.

param(
    [string]$SdkRoot = '',
    [string]$BuildTools = '35.0.0',
    [string]$Platform = 'android-35'
)

# Native tools (javac/d8/jar) write warnings to stderr; do not let that abort the script.
$ErrorActionPreference = 'Continue'

$here = Split-Path -Parent $MyInvocation.MyCommand.Path
$repo = (Resolve-Path (Join-Path $here '..\..')).Path
. (Join-Path $repo 'tools\env.ps1')
if (-not $SdkRoot) { $SdkRoot = $A2W.Sdk }
$javac = Join-Path $A2W.JdkBin 'javac.exe'
$jar = Join-Path $A2W.JdkBin 'jar.exe'
$src = Join-Path $here 'WkfbDemo.java'
$src2 = Join-Path $here 'WkfbPoll.java'
$buildDir = Join-Path $here 'build'
$classDir = Join-Path $buildDir 'classes'
$dexDir = Join-Path $buildDir 'dex'
$jarPath = Join-Path $buildDir 'wkfb-demo.jar'
$target = Join-Path $repo 'android-rootfs\data\local\tmp\wkfb-demo.jar'

$androidJar = Join-Path $SdkRoot "platforms\$Platform\android.jar"
$d8 = Join-Path $SdkRoot "build-tools\$BuildTools\d8.bat"
foreach ($p in @($androidJar, $d8)) {
    if (-not (Test-Path -LiteralPath $p)) { throw "missing: $p" }
}

if (Test-Path -LiteralPath $buildDir) { Remove-Item -LiteralPath $buildDir -Recurse -Force }
New-Item -ItemType Directory -Force -Path $classDir, $dexDir | Out-Null
New-Item -ItemType Directory -Force -Path (Split-Path -Parent $target) | Out-Null

Write-Host "javac $src $src2"
& $javac -nowarn -encoding UTF-8 -source 8 -target 8 -classpath $androidJar -d $classDir $src $src2
if ($LASTEXITCODE -ne 0) { throw "javac failed ($LASTEXITCODE)" }

Write-Host "pack classes for d8"
# d8 in build-tools 35 does not accept a directory as a program input, only class files,
# jars or dexs, so hand it a jar of the compiled classes.
$classesJar = Join-Path $buildDir 'classes.jar'
& $jar --create --file $classesJar -C $classDir .
if ($LASTEXITCODE -ne 0) { throw "jar (classes) failed ($LASTEXITCODE)" }

Write-Host "d8 -> classes.dex"
& $d8 --lib $androidJar --min-api 29 --output $dexDir $classesJar 2>&1 | Out-Host
if ($LASTEXITCODE -ne 0) { throw "d8 failed ($LASTEXITCODE)" }

$dex = Join-Path $dexDir 'classes.dex'
if (-not (Test-Path -LiteralPath $dex)) { throw "d8 produced no classes.dex" }

& $jar --create --file $jarPath -C $dexDir classes.dex
if ($LASTEXITCODE -ne 0) { throw "jar failed ($LASTEXITCODE)" }

Copy-Item -LiteralPath $jarPath -Destination $target -Force
Get-Item -LiteralPath $target | ForEach-Object {
    Write-Host ("wkfb-demo.jar -> {0} ({1} bytes)" -f $_.FullName, $_.Length)
}
