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
    [switch]$Trace,
    [switch]$Software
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
    $pkg = $null
    $detectedAct = $null
    $aapt2 = $null
    foreach ($sdkRoot in @($env:ANDROID_HOME, $env:ANDROID_SDK_ROOT, 'D:\DevTools\android-sdk')) {
        if ($sdkRoot -and (Test-Path -LiteralPath (Join-Path $sdkRoot 'build-tools'))) {
            $foundAapt = Get-ChildItem (Join-Path $sdkRoot 'build-tools') -Recurse -Filter 'aapt2.exe' -ErrorAction SilentlyContinue |
                Select-Object -Last 1 -ExpandProperty FullName
            if ($foundAapt) { $aapt2 = $foundAapt; break }
        }
    }
    if ($aapt2) {
        $badging = & $aapt2 dump badging $resolved.Path 2>$null
        foreach ($line in $badging) {
            if (-not $pkg -and $line -match "^package:\s+name='([^']+)'") {
                $pkg = $Matches[1]
            }
            if (-not $detectedAct -and $line -match "^launchable-activity:\s+name='([^']+)'") {
                $detectedAct = $Matches[1]
            }
        }
    }
    if ([string]::IsNullOrWhiteSpace($pkg)) {
        $pkg = ([System.IO.Path]::GetFileNameWithoutExtension($resolved.Path) -replace '[^A-Za-z0-9._-]', '_')
    }
    if ([string]::IsNullOrWhiteSpace($pkg)) { $pkg = 'app' }
    if ([string]::IsNullOrWhiteSpace($Activity) -and -not [string]::IsNullOrWhiteSpace($detectedAct)) {
        $Activity = $detectedAct
    }
    $dstDir = Join-Path $root "android-rootfs\data\app\$pkg"
    $libDir = Join-Path $dstDir 'lib\arm64'
    New-Item -ItemType Directory -Force -Path $dstDir, $libDir | Out-Null
    $dstApk = Join-Path $dstDir 'base.apk'
    if (-not ([System.IO.Path]::GetFullPath($resolved.Path).Equals([System.IO.Path]::GetFullPath($dstApk), [System.StringComparison]::OrdinalIgnoreCase))) {
        Copy-Item -Force $resolved.Path $dstApk
    }
    try {
        Add-Type -AssemblyName System.IO.Compression.FileSystem
        $zip = [System.IO.Compression.ZipFile]::OpenRead($resolved.Path)
        try {
            foreach ($entry in $zip.Entries) {
                if ($entry.FullName -like 'lib/arm64-v8a/*.so' -and $entry.Length -gt 0) {
                    $soName = [System.IO.Path]::GetFileName($entry.FullName)
                    if (-not [string]::IsNullOrWhiteSpace($soName)) {
                        [System.IO.Compression.ZipFileExtensions]::ExtractToFile($entry, (Join-Path $libDir $soName), $true)
                    }
                }
            }
        } finally {
            $zip.Dispose()
        }
    } catch {}
    $guestApk = "/data/app/$pkg/base.apk"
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
if ($Software) {
    $argList += '--software'
} else {
    $argList += '--gpu'
}
if ($Activity) {
    $argList += @('--activity', $Activity)
}

$prevHeadless = $env:WKERNEL_FB_HEADLESS
$prevDump = $env:WKERNEL_FB_DUMP
$prevTap = $env:WKERNEL_FB_AUTOTAP
$prevGpuWindow = $env:WKERNEL_GPU_WINDOW
$prevGpuSize = $env:WKERNEL_GPU_SIZE
$prevGpuHeadless = $env:WKERNEL_GPU_HEADLESS
$prevGpuDump = $env:WKERNEL_GPU_DUMP
try {
    if ($Headless) { $env:WKERNEL_FB_HEADLESS = '1' } else { Remove-Item Env:\WKERNEL_FB_HEADLESS -ErrorAction SilentlyContinue }
    if ($Dump) { $env:WKERNEL_FB_DUMP = $Dump } else { Remove-Item Env:\WKERNEL_FB_DUMP -ErrorAction SilentlyContinue }
    if ($AutoTap) { $env:WKERNEL_FB_AUTOTAP = $AutoTap } else { Remove-Item Env:\WKERNEL_FB_AUTOTAP -ErrorAction SilentlyContinue }
    if (-not $Software) {
        $env:WKERNEL_GPU_SIZE = $Size
        if ($Headless) {
            $env:WKERNEL_GPU_HEADLESS = '1'
            Remove-Item Env:\WKERNEL_GPU_WINDOW -ErrorAction SilentlyContinue
        } else {
            $env:WKERNEL_GPU_WINDOW = '1'
            Remove-Item Env:\WKERNEL_GPU_HEADLESS -ErrorAction SilentlyContinue
        }
        if ($Dump) {
            $env:WKERNEL_GPU_DUMP = $Dump
        } else {
            Remove-Item Env:\WKERNEL_GPU_DUMP -ErrorAction SilentlyContinue
        }
    } else {
        Remove-Item Env:\WKERNEL_GPU_WINDOW -ErrorAction SilentlyContinue
        Remove-Item Env:\WKERNEL_GPU_HEADLESS -ErrorAction SilentlyContinue
        Remove-Item Env:\WKERNEL_GPU_DUMP -ErrorAction SilentlyContinue
        Remove-Item Env:\WKERNEL_GPU_SIZE -ErrorAction SilentlyContinue
    }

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
    if ($null -ne $prevGpuWindow) { $env:WKERNEL_GPU_WINDOW = $prevGpuWindow } else { Remove-Item Env:\WKERNEL_GPU_WINDOW -ErrorAction SilentlyContinue }
    if ($null -ne $prevGpuSize) { $env:WKERNEL_GPU_SIZE = $prevGpuSize } else { Remove-Item Env:\WKERNEL_GPU_SIZE -ErrorAction SilentlyContinue }
    if ($null -ne $prevGpuHeadless) { $env:WKERNEL_GPU_HEADLESS = $prevGpuHeadless } else { Remove-Item Env:\WKERNEL_GPU_HEADLESS -ErrorAction SilentlyContinue }
    if ($null -ne $prevGpuDump) { $env:WKERNEL_GPU_DUMP = $prevGpuDump } else { Remove-Item Env:\WKERNEL_GPU_DUMP -ErrorAction SilentlyContinue }
}
