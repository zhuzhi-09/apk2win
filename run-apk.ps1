param(
    # The APK to run. With -Resident it may be left out: the system process then boots to
    # the home screen (com.wkernel.launcher) and apps are started from there.
    [string]$Apk = '',
    [string]$Activity = '',
    [switch]$Headless,
    [string]$Dump = '',
    # Scripted input (testing), ';'-separated steps, each after a delay in ms counted from
    # the previous step (the first from the first frame): 'x,y,delay' taps,
    # 'x1,y1,x2,y2,duration,delay' swipes, 'key,<android keycode>,delay' (4 = BACK).
    [string]$AutoTap = '',
    [string]$Size = '540x960',
    [int]$Density = 240,
    [int]$TimeoutSec = 0,
    [switch]$Trace,
    [switch]$Software,
    # Cold-start the Android runtime instead of restoring the zygote snapshot.
    [switch]$NoSnapshot,
    # Mode 2: servicemanager + a resident system process hosting the system services, and
    # the app as its own process using them over binder (each ART process restored from
    # the zygote snapshot through /dev/wkzygote unless -NoSnapshot).
    [switch]$Resident,
    # Mode 2 home screen package. Launcher3 (com.android.launcher3) still needs hardware
    # bitmaps, so the default is wkernel's own minimal launcher.
    [string]$HomePackage = 'com.wkernel.launcher',
    # Window frame cap: 60 (default, presents on every vsync), 30, or 0 (uncapped, may tear).
    [string]$Fps = ''
)
if ($Fps) { $env:WKERNEL_FPS = $Fps }

$ErrorActionPreference = 'Continue'
$root = $PSScriptRoot
$exe = if ($env:WKERNEL_EXE) { $env:WKERNEL_EXE } else { Join-Path $root 'native\target\release\wkernel.exe' }
if (-not (Test-Path -LiteralPath $exe)) {
    & (Join-Path $root 'native\build.ps1') --bin wkernel --no-default-features --features dynarmic
    if ($LASTEXITCODE -ne 0) { exit $LASTEXITCODE }
}

if (-not $Apk -and -not $Resident) {
    throw '-Apk is required (only -Resident can boot to the home screen without one)'
}
$guestApk = $Apk
if ($Apk -and -not $Apk.StartsWith('/')) {
    $resolved = Resolve-Path -LiteralPath $Apk -ErrorAction Stop
    $pkg = $null
    $detectedAct = $null
    $aapt2 = $null
    . (Join-Path $root 'tools\env.ps1')
    foreach ($sdkRoot in @($env:ANDROID_HOME, $env:ANDROID_SDK_ROOT, $A2W.Sdk)) {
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

$bcp = '/apex/com.android.art/javalib/core-oj.jar:/apex/com.android.art/javalib/core-libart.jar:/apex/com.android.art/javalib/core-icu4j.jar:/apex/com.android.art/javalib/okhttp.jar:/apex/com.android.art/javalib/bouncycastle.jar:/apex/com.android.art/javalib/apache-xml.jar:/system/framework/framework.jar:/system/framework/ext.jar:/system/framework/telephony-common.jar:/system/framework/voip-common.jar:/system/framework/ims-common.jar:/system/framework/framework-atb-backward-compatibility.jar:/apex/com.android.conscrypt/javalib/conscrypt.jar:/apex/com.android.os.statsd/javalib/framework-statsd.jar:/apex/com.android.mediaprovider/javalib/framework-mediaprovider.jar:/apex/com.android.wifi/javalib/framework-wifi.jar:/data/local/tmp/wkhost-bootstubs.jar'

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
# Graphics buffers (gralloc) and offscreen EGL windows: native/guest/wkgfx.c.
if (Test-Path -LiteralPath (Join-Path $root 'android-rootfs\system\lib64\libwkgfx.so')) {
    $argList += @('--env', 'LD_PRELOAD=/system/lib64/libwkgfx.so')
    if ($env:WKGFX_DEBUG) { $argList += @('--env', 'WKGFX_DEBUG=1') }
}
if ($Trace) { $argList += '--trace' }
$hostArgs = @($guestApk, '--size', $Size, '--density', "$Density")
if ($Software) {
    $hostArgs += '--software'
} else {
    $hostArgs += '--gpu'
}
if ($Activity) {
    $hostArgs += @('--activity', $Activity)
}
$appProcess = @('/system/bin/app_process64', '/system/bin', 'com.wkernel.host.WkHost')

function Format-Args([string[]]$list) {
    ($list | ForEach-Object {
        if ($_ -match '[\s"]') { '"' + ($_ -replace '"', '\"') + '"' } else { $_ }
    }) -join ' '
}

# Zygote snapshot: the app-independent part of start-up (ART boot, framework class
# preloading, fake system services) is done once and saved by wkernel; every later run
# restores that process and only does the app-specific part. The snapshot is rebuilt
# whenever wkernel, WkHost or the framework it was made from changes.
function Get-ZygoteSnapshot {
    $dir = Join-Path $root '.cache\zygote'
    New-Item -ItemType Directory -Force -Path $dir | Out-Null
    $snap = Join-Path $dir "zygote-$Size-$Density.snap"
    $keyFile = "$snap.key"
    $inputs = @(
        $exe,
        (Join-Path $root 'android-rootfs\data\local\tmp\wkhost.jar'),
        (Join-Path $root 'android-rootfs\data\local\tmp\wkhost-bootstubs.jar'),
        (Join-Path $root 'android-rootfs\system\framework\framework.jar'),
        (Join-Path $root 'android-rootfs\apex\com.android.wifi\javalib\framework-wifi.jar'),
        (Join-Path $root 'android-rootfs\system\etc\preloaded-classes'),
        (Join-Path $root 'android-rootfs\system\lib64\libwkgfx.so'),
        (Join-Path $root 'android-rootfs\linkerconfig\ld.config.txt')
    )
    $key = ($inputs | ForEach-Object {
        $i = Get-Item -LiteralPath $_ -ErrorAction SilentlyContinue
        if ($i) { "$($i.Name):$($i.Length):$($i.LastWriteTimeUtc.Ticks)" } else { "$_:missing" }
    }) -join '|'
    $key += "|$bcp"
    if ((Test-Path -LiteralPath $snap) -and (Test-Path -LiteralPath $keyFile) -and
        ((Get-Content -LiteralPath $keyFile -Raw).Trim() -eq $key)) {
        return $snap
    }
    Write-Host "[run-apk] building zygote snapshot $([System.IO.Path]::GetFileName($snap)) (one-time)..."
    Remove-Item -LiteralPath $snap, $keyFile -ErrorAction SilentlyContinue
    $saveArgs = $argList + $appProcess + @('--zygote', '--size', $Size, '--density', "$Density")
    $psi = New-Object System.Diagnostics.ProcessStartInfo
    $psi.FileName = $exe
    $psi.Arguments = Format-Args $saveArgs
    $psi.WorkingDirectory = $root
    $psi.UseShellExecute = $false
    $psi.EnvironmentVariables['WKERNEL_ZYGOTE_SAVE'] = $snap
    $p = [System.Diagnostics.Process]::Start($psi)
    if (-not $p.WaitForExit(600 * 1000)) {
        try { $p.Kill() } catch {}
        $p.WaitForExit()
    }
    if ($p.ExitCode -eq 0 -and (Test-Path -LiteralPath $snap)) {
        Set-Content -LiteralPath $keyFile -Value $key -Encoding utf8
        return $snap
    }
    Write-Host "[run-apk] zygote snapshot failed (exit $($p.ExitCode)); cold-starting instead"
    return $null
}

$snapshot = $null
if (-not $NoSnapshot -and -not $Trace) {
    $snapshot = Get-ZygoteSnapshot
}
if ($Resident) {
    if ($snapshot) {
        $argList += @('--zygote', $snapshot)
        $launch = '/dev/wkzygote'
    } else {
        $launch = $appProcess -join ' '
    }
    $sys = @('--system', '--size', $Size, '--density', "$Density")
    if ($Software) { $sys += '--software' } else { $sys += '--gpu' }
    if ($Apk) {
        $appArgs = Format-Args ($hostArgs + '--remote')
        $script = "/system/bin/servicemanager & $launch $(Format-Args $sys) & $launch $appArgs"
    } else {
        $script = "/system/bin/servicemanager & $launch $(Format-Args ($sys + "--home=$HomePackage"))"
    }
    $argList += @('/system/bin/sh', '-c', $script)
} elseif ($snapshot) {
    $argList = @('--rootfs', 'android-rootfs', '--cwd', '/', '--restore', $snapshot, '--') + $hostArgs
} else {
    $argList += $appProcess + $hostArgs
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
        $psi.Arguments = Format-Args $argList
        if ($env:RUNAPK_DEBUG) { Write-Host "[run-apk] $exe $($psi.Arguments)" }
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
