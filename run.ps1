# Runs an APK (installing it first if needed). Same as: .\apk2win.ps1 run path\to\app.apk
param([Parameter(Mandatory = $true)][string]$Apk)
& (Join-Path $PSScriptRoot 'apk2win.ps1') run $Apk
exit $LASTEXITCODE
