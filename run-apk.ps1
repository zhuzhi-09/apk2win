param(
    [Parameter(Mandatory = $true)]
    [string]$Apk,
    [string]$Activity = '',
    [switch]$Headless,
    [string]$Dump = '',
    [string]$AutoTap = '',
    [string]$Size = '540x960',
    [int]$Density = 240,
    [int]$TimeoutSec = 0,
    [switch]$Trace
)

$ErrorActionPreference = 'Continue'
$root = $PSScriptRoot
$exe = Join-Path $root 'native\target\release\wkernel.exe'
if (-not (Test-Path -LiteralPath $exe)) {
    & (Join-Path $root 'native\build.ps1') --bin wkernel --no-default-features --features dynarmic
    if ($LASTEXITCODE -ne 0) { exit $LASTEXITCODE }
}

$guestApk = $Apk
if (-not $Apk.StartsWith('/')) {
    $resolved = Resolve-Path -LiteralPath $Apk -ErrorAction Stop
    $baseName = ([System.IO.Path]::GetFileNameWithoutExtension($resolved.Path) -replace '[^A-Za-z0-9._-]', '_')
    if ([string]::IsNullOrWhiteSpace($baseName)) { $baseName = 'app' }
    $dstDir = Join-Path $root "android-rootfs\data\app\$baseName"
    New-Item -ItemType Directory -Force -Path $dstDir | Out-Null
    Copy-Item -Force $resolved.Path (Join-Path $dstDir 'base.apk')
    $guestApk = "/data/app/$baseName/base.apk"
}

$bcp = '/apex/com.android.art/javalib/core-oj.jar:/apex/com.android.art/javalib/core-libart.jar:/apex/com.android.art/javalib/core-icu4j.jar:/apex/com.android.art/javalib/okhttp.jar:/apex/com.android.art/javalib/bouncycastle.jar:/apex/com.android.art/javalib/apache-xml.jar:/system/framework/framework.jar:/system/framework/ext.jar:/system/framework/telephony-common.jar:/system/framework/voip-common.jar:/system/framework/ims-common.jar:/system/framework/framework-atb-backward-compatibility.jar:/apex/com.android.conscrypt/javalib/conscrypt.jar:/apex/com.android.os.statsd/javalib/framework-statsd.jar:/data/local/tmp/wkhost-bootstubs.jar'

$argList = @(
    '--rootfs', 'android-rootfs',
    '--cwd', '/',
    '--env', "BOOTCLASSPATH=$bcp",
    '--env', 'CLASSPATH=/data/local/tmp/wkhost.jar',
    '--env', 'ANDROID_DATA=/data',
    '--env', 'ANDROID_ROOT=/system',
    '--env', 'ANDROID_ART_ROOT=/apex/com.android.art',
    '--env', 'ANDROID_I18N_ROOT=/apex/com.android.i18n',
    '--env', 'ANDROID_TZDATA_ROOT=/apex/com.android.tzdata'
)
if ($Trace) { $argList += '--trace' }
$argList += @('/system/bin/app_process64', '/system/bin', 'com.wkernel.host.WkHost', $guestApk, '--size', $Size, '--density', "$Density")
if ($Activity) {
    $argList += @('--activity', $Activity)
}

$prevHeadless = $env:WKERNEL_FB_HEADLESS
$prevDump = $env:WKERNEL_FB_DUMP
$prevTap = $env:WKERNEL_FB_AUTOTAP
try {
    if ($Headless) { $env:WKERNEL_FB_HEADLESS = '1' } else { Remove-Item Env:\WKERNEL_FB_HEADLESS -ErrorAction SilentlyContinue }
    if ($Dump) { $env:WKERNEL_FB_DUMP = $Dump } else { Remove-Item Env:\WKERNEL_FB_DUMP -ErrorAction SilentlyContinue }
    if ($AutoTap) { $env:WKERNEL_FB_AUTOTAP = $AutoTap } else { Remove-Item Env:\WKERNEL_FB_AUTOTAP -ErrorAction SilentlyContinue }

    if ($TimeoutSec -gt 0) {
        $psi = New-Object System.Diagnostics.ProcessStartInfo
        $psi.FileName = $exe
        $escaped = $argList | ForEach-Object {
            if ($_ -match '[\s"]') { '"' + ($_ -replace '"', '\"') + '"' } else { $_ }
        }
        $psi.Arguments = ($escaped -join ' ')
        $psi.WorkingDirectory = $root
        $psi.UseShellExecute = $false
        $p = [System.Diagnostics.Process]::Start($psi)
        $done = $p.WaitForExit($TimeoutSec * 1000)
        if (-not $done) {
            try { $p.Kill() } catch {}
            $p.WaitForExit()
            exit 124
        }
        $p.WaitForExit()
        exit $p.ExitCode
    } else {
        & $exe @argList
        exit $LASTEXITCODE
    }
} finally {
    if ($null -ne $prevHeadless) { $env:WKERNEL_FB_HEADLESS = $prevHeadless } else { Remove-Item Env:\WKERNEL_FB_HEADLESS -ErrorAction SilentlyContinue }
    if ($null -ne $prevDump) { $env:WKERNEL_FB_DUMP = $prevDump } else { Remove-Item Env:\WKERNEL_FB_DUMP -ErrorAction SilentlyContinue }
    if ($null -ne $prevTap) { $env:WKERNEL_FB_AUTOTAP = $prevTap } else { Remove-Item Env:\WKERNEL_FB_AUTOTAP -ErrorAction SilentlyContinue }
}
