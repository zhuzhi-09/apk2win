# apk2win entry point. Without arguments it opens the app manager.
#   .\apk2win.ps1                       app manager
#   .\apk2win.ps1 install app.apk       install / update
#   .\apk2win.ps1 run <package|app.apk> run
#   .\apk2win.ps1 list | uninstall <pkg> [--keep-data] | clear-data <pkg> | shortcut <pkg>
# Test options: $env:APK2WIN_OPTS = '"-Dapk2win.script=wait:2000;shot:out.png;quit"'

$ErrorActionPreference = 'Stop'
$root = $PSScriptRoot
# Robolectric needs Java 21+ for SDK 35; read the JDK's release file to check the version.
$release = if ($env:JAVA_HOME) { Join-Path $env:JAVA_HOME 'release' } else { $null }
if (-not $release -or -not (Test-Path $release) -or
    -not ((Get-Content $release -Raw) -match 'JAVA_VERSION="(2[1-9]|[3-9]\d)')) {
    # Fall back to a JDK 21+ that IntelliJ / Gradle toolchains put under ~\.jdks.
    $jdk = Get-ChildItem (Join-Path $env:USERPROFILE '.jdks') -Directory -ErrorAction SilentlyContinue |
        Where-Object { (Test-Path (Join-Path $_.FullName 'release')) -and
            ((Get-Content (Join-Path $_.FullName 'release') -Raw) -match 'JAVA_VERSION="(2[1-9]|[3-9]\d)') } |
        Sort-Object Name -Descending | Select-Object -First 1
    if (-not $jdk) { throw 'apk2win needs JDK 21 or newer: set JAVA_HOME to one.' }
    $env:JAVA_HOME = $jdk.FullName
}
$launcher = Join-Path $root 'build\install\apk2win\bin\apk2win.bat'
if (-not (Test-Path $launcher)) {
    Push-Location $root
    try { gradle -q --no-daemon installDist } finally { Pop-Location }
}
$env:APK2WIN_HOME = $root
# The arm64 emulation layer (only needed by apps with native libraries).
if (-not (Test-Path (Join-Path $root 'native\target\release\a2w_native.dll')) -and
    (Test-Path (Join-Path $root 'native\build.ps1'))) {
    try { & (Join-Path $root 'native\build.ps1') } catch { Write-Warning "native build failed: $_" }
}

# Make .apk arguments absolute (the launcher's working directory may differ).
$argv = @($args | ForEach-Object {
    if ($_ -like '*.apk' -and (Test-Path $_)) { (Resolve-Path $_).Path } else { $_ }
})
$quoted = ($argv | ForEach-Object { '"' + $_ + '"' }) -join ' '
# Java decodes its command line with the ANSI code page, which loses characters outside it
# (a Chinese APK name on a Japanese system). The environment is read as UTF-16, so hand the
# real arguments over there as well; the launcher prefers them.
$env:APK2WIN_ARGV = $argv -join "`n"

# Run through cmd so the app's stderr is merged into stdout instead of being turned into
# PowerShell error records. The launcher prints UTF-8; switch the console for the duration.
$ErrorActionPreference = 'Continue'
$previousEncoding = [Console]::OutputEncoding
try {
    [Console]::OutputEncoding = [Text.Encoding]::UTF8
    cmd /c "`"$launcher`" $quoted 2>&1"
    $code = $LASTEXITCODE
} finally {
    [Console]::OutputEncoding = $previousEncoding
    Remove-Item Env:APK2WIN_ARGV -ErrorAction SilentlyContinue
}
exit $code
