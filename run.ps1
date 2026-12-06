# Runs an APK with apk2win. Usage: .\run.ps1 path\to\app.apk
# Optional: $env:APK2WIN_OPTS = '-Dapk2win.script=wait:2000;shot:out.png;quit'
param([Parameter(Mandatory = $true)][string]$Apk)

$ErrorActionPreference = 'Stop'
$root = $PSScriptRoot
# Robolectric needs Java 21+ for SDK 35; read the JDK's release file to check the version.
$release = if ($env:JAVA_HOME) { Join-Path $env:JAVA_HOME 'release' } else { $null }
if (-not $release -or -not (Test-Path $release) -or
    -not ((Get-Content $release -Raw) -match 'JAVA_VERSION="(2[1-9]|[3-9]\d)')) {
    $env:JAVA_HOME = 'C:\Users\zhuzhi\.jdks\jdk-21'
}
$launcher = Join-Path $root 'build\install\apk2win\bin\apk2win.bat'
if (-not (Test-Path $launcher)) {
    Push-Location $root
    try { gradle -q --no-daemon installDist } finally { Pop-Location }
}
$env:APK2WIN_HOME = $root
$apkPath = (Resolve-Path $Apk).Path
# Run through cmd so the app's stderr (logs, stack traces) is merged into stdout instead of
# being turned into PowerShell error records.
$ErrorActionPreference = 'Continue'
cmd /c "`"$launcher`" run `"$apkPath`" 2>&1"
exit $LASTEXITCODE
