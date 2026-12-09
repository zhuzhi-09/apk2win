# Regression line for apk2win. One command installs, launches and screenshots every sample,
# then compares each screenshot against a stored baseline and each known failure against its
# expected blocker. A change that breaks an app that used to work shows up as FAIL; a known
# blocker that silently changes shape shows up as DRIFT.
#
#   .\tools\regress.ps1                     run everything
#   .\tools\regress.ps1 -Only breezy        run one sample
#   .\tools\regress.ps1 -NoInstall          reuse what is already converted
#   .\tools\regress.ps1 -UpdateBaseline     accept the current screenshots as the new baseline
#
# Each sample runs on a clean slate: its data in rootfs (data/user/0, data/user_de/0 and
# storage/emulated/0/Android/data) is moved aside for the run and moved back afterwards, so
# what you did in an app yourself neither changes the screenshot nor gets lost. A run that was
# killed halfway leaves the data in .cache\regress\stash; the next run puts it back first.
#
# Samples live in tools\regress\apps.csv:
#   Expect=ok     must reach a first frame and match its baseline screenshot
#   Expect=xfail  must still fail, and the log must still contain Blocker
#   Expect=probe  recorded only; promote to ok/xfail once the outcome is understood
#   Data=seed     start from a fixed copy of the app's data instead of none (see Stash-AppData):
#                 for apps whose first run is not what we test (Termux's bootstrap install,
#                 F-Droid fetching its repositories from the network)
#
# PowerShell 5.1: keep this file ASCII, and no 7-only syntax.

param(
    [string]$Only = '',
    [switch]$UpdateBaseline,
    [switch]$NoInstall
)

$ErrorActionPreference = 'Stop'
$root = Split-Path $PSScriptRoot -Parent
Set-Location $root

$env:APK2WIN_HOME = $root
if (-not $env:JAVA_HOME) { $env:JAVA_HOME = 'C:\Users\zhuzhi\.jdks\jdk-21' }

$stamp = Get-Date -Format 'yyyyMMdd-HHmmss'
$out = Join-Path $root (Join-Path '.cache\regress' $stamp)
$logDir = Join-Path $out 'logs'
$shotDir = Join-Path $out 'shots'
$srcDir = Join-Path $out 'src'
foreach ($d in @($out, $logDir, $shotDir, $srcDir)) { New-Item -ItemType Directory -Path $d -Force | Out-Null }

$baselineDir = Join-Path $PSScriptRoot 'regress\baseline'
New-Item -ItemType Directory -Path $baselineDir -Force | Out-Null

Add-Type -AssemblyName System.Drawing

# Reads a PNG into a flat byte array so two shots can be compared without per-pixel COM calls.
function Read-Shot([string]$path) {
    $bmp = New-Object System.Drawing.Bitmap($path)
    try {
        $rect = New-Object System.Drawing.Rectangle(0, 0, $bmp.Width, $bmp.Height)
        $data = $bmp.LockBits($rect, [System.Drawing.Imaging.ImageLockMode]::ReadOnly,
            [System.Drawing.Imaging.PixelFormat]::Format32bppArgb)
        try {
            $bytes = New-Object byte[] ($data.Stride * $bmp.Height)
            [System.Runtime.InteropServices.Marshal]::Copy($data.Scan0, $bytes, 0, $bytes.Length)
            return @{ W = $bmp.Width; H = $bmp.Height; Stride = $data.Stride; Bytes = $bytes }
        } finally { $bmp.UnlockBits($data) }
    } finally { $bmp.Dispose() }
}

# Percentage of pixels that differ by more than 24 in any channel. Animations, a clock or a
# cursor move a few pixels; a broken layout or a crash dialog moves tens of percent.
function Compare-Shot([string]$a, [string]$b) {
    $x = Read-Shot $a
    $y = Read-Shot $b
    if ($x.W -ne $y.W -or $x.H -ne $y.H) { return 100.0 }
    $diff = 0
    $total = $x.W * $x.H
    for ($row = 0; $row -lt $x.H; $row++) {
        $off = $row * $x.Stride
        for ($col = 0; $col -lt $x.W; $col++) {
            $i = $off + $col * 4
            $d = 0
            for ($c = 0; $c -lt 3; $c++) {
                $delta = [int]$x.Bytes[$i + $c] - [int]$y.Bytes[$i + $c]
                if ($delta -lt 0) { $delta = -$delta }
                if ($delta -gt $d) { $d = $delta }
            }
            if ($d -gt 24) { $diff++ }
        }
    }
    return [math]::Round(100.0 * $diff / $total, 2)
}

function Get-ShotSize([string]$path) {
    $img = [System.Drawing.Image]::FromFile($path)
    try { return '' + $img.Width + 'x' + $img.Height } finally { $img.Dispose() }
}

function Stop-Java {
    Get-Process java -ErrorAction SilentlyContinue | Stop-Process -Force -ErrorAction SilentlyContinue
    Start-Sleep -Milliseconds 400
}

# Per-app data directories, relative to rootfs; {0} is the package.
$dataDirs = @('data\user\0\{0}', 'data\user_de\0\{0}', 'storage\emulated\0\Android\data\{0}')
$stashDir = Join-Path $root '.cache\regress\stash'

$seedDir = Join-Path $root '.cache\regress\seed'

# Moves the app's data aside (same volume, so only renames); Restore-AppData undoes it.
# With $seed the app then starts from a fixed copy of its data in .cache\regress\seed\<pkg>,
# taken from the user's data the first time (delete that folder to take it again).
function Stash-AppData([string]$pkg, [bool]$seed) {
    $seedPkg = Join-Path $seedDir $pkg
    if ($seed -and -not (Test-Path -LiteralPath $seedPkg)) {
        Write-Output ('   taking a data seed for ' + $pkg + ' from its current data')
        New-Item -ItemType Directory -Path $seedPkg -Force | Out-Null
        for ($i = 0; $i -lt $dataDirs.Count; $i++) {
            $src = Join-Path $root (Join-Path 'rootfs' ($dataDirs[$i] -f $pkg))
            if (Test-Path -LiteralPath $src) {
                Copy-Item -LiteralPath $src -Destination (Join-Path $seedPkg ('' + $i)) -Recurse
            }
        }
    }
    for ($i = 0; $i -lt $dataDirs.Count; $i++) {
        $src = Join-Path $root (Join-Path 'rootfs' ($dataDirs[$i] -f $pkg))
        if (Test-Path -LiteralPath $src) {
            $dst = Join-Path $stashDir (Join-Path $pkg ('' + $i))
            New-Item -ItemType Directory -Path (Split-Path $dst -Parent) -Force | Out-Null
            Move-Item -LiteralPath $src -Destination $dst
        }
        $fromSeed = Join-Path $seedPkg ('' + $i)
        if ($seed -and (Test-Path -LiteralPath $fromSeed)) {
            Copy-Item -LiteralPath $fromSeed -Destination $src -Recurse
        }
    }
}

# Sets aside what the run left behind and puts the user's data back.
function Restore-AppData([string]$pkg) {
    $saved = Join-Path $stashDir $pkg
    for ($i = 0; $i -lt $dataDirs.Count; $i++) {
        $dst = Join-Path $root (Join-Path 'rootfs' ($dataDirs[$i] -f $pkg))
        $src = Join-Path $saved ('' + $i)
        if (Test-Path -LiteralPath $dst) {
            # Renamed rather than deleted (deleting can be refused on this disk); cleaned up at the end.
            Move-Item -LiteralPath $dst -Destination (Join-Path $stashDir ('.junk-' + [guid]::NewGuid()))
        }
        if (Test-Path -LiteralPath $src) { Move-Item -LiteralPath $src -Destination $dst }
    }
    Remove-Item -LiteralPath $saved -Recurse -Force -ErrorAction SilentlyContinue
}

# A run killed halfway: give the user's data back before anything else.
if (Test-Path -LiteralPath $stashDir) {
    Get-ChildItem -LiteralPath $stashDir -Directory | Where-Object { -not $_.Name.StartsWith('.junk-') } |
        ForEach-Object {
            Write-Output ('restoring data of ' + $_.Name + ' from an interrupted run')
            Restore-AppData $_.Name
        }
}

$apps = Import-Csv (Join-Path $PSScriptRoot 'regress\apps.csv')
if ($Only) { $apps = $apps | Where-Object { $_.Name -eq $Only -or $_.Pkg -eq $Only } }
if (-not $apps) { Write-Output "no sample matches '$Only'"; exit 2 }

$results = @()
foreach ($app in $apps) {
    $name = $app.Name
    $pkg = $app.Pkg
    Write-Output "== $name ($pkg)"

    # The installed base.apk is the original archive, so a sample can be re-installed even when
    # its source apk is no longer around. Copy it out first: install writes to that same path.
    $apk = $null
    if ($app.Source -eq 'installed') {
        $installed = Join-Path $root (Join-Path 'rootfs\data\app' (Join-Path $pkg 'base.apk'))
        if ($NoInstall) {
            if (Test-Path -LiteralPath $installed) { $apk = $installed }
        } elseif (Test-Path -LiteralPath $installed) {
            $apk = Join-Path $srcDir ($pkg + '.apk')
            Copy-Item -LiteralPath $installed -Destination $apk -Force
        }
    } else {
        $candidate = Join-Path $root $app.Source
        if (Test-Path -LiteralPath $candidate) { $apk = $candidate }
    }

    $status = 'SKIP'
    $detail = 'no apk'
    $frame = ''
    $diff = ''
    $shot = Join-Path $shotDir ($name + '.png')

    if ($apk) {
        Stop-Java
        if (-not $NoInstall) {
            $installLog = Join-Path $logDir ($name + '-install.txt')
            $env:APK2WIN_OPTS = '"-Xmx1024m"'
            & (Join-Path $root 'apk2win.ps1') install $apk *> $installLog
        }

        $waitMs = [int]$app.WaitMs
        $maxSeconds = [int]($waitMs / 1000) + 25
        $env:APK2WIN_OPTS = '"-Xmx1024m" "-Dapk2win.maxSeconds=' + $maxSeconds +
            '" "-Dapk2win.dumpUncaught" "-Dapk2win.script=wait:' + $waitMs +
            ';shot:' + $shot + ';quit"'
        $runLog = Join-Path $logDir ($name + '.txt')
        Stash-AppData $pkg ($app.Data -eq 'seed')
        try {
            & (Join-Path $root 'apk2win.ps1') run $pkg *> $runLog
        } finally {
            Stop-Java
            Restore-AppData $pkg
        }

        $text = ''
        if (Test-Path -LiteralPath $runLog) { $text = Get-Content -LiteralPath $runLog -Raw }
        if ($text -match 'first frame ([0-9\.]+)s') { $frame = $Matches[1] }

        # The first exception line is the signature of a failure; it is what -Blocker matches.
        $crash = ''
        foreach ($line in ($text -split "`n")) {
            # "Exception in thread "main" java.lang.OutOfMemoryError" counts too (mesh died that way
            # in the launcher and was reported as "no frame, no exception").
            if ($line -match '^\s*(?:Exception in thread "[^"]*"\s+)?((java|javax|android|kotlin|kotlinx|dalvik)[\w\.\$]*(Exception|Error)[^\r\n]*)') {
                $crash = $Matches[1].Trim()
                break
            }
        }

        $hasShot = Test-Path -LiteralPath $shot
        $baseline = Join-Path $baselineDir ($name + '.png')

        if ($app.Expect -eq 'ok') {
            if (-not $frame) {
                $status = 'FAIL'
                if ($crash) { $detail = $crash } else { $detail = 'no first frame' }
            } elseif (-not $hasShot) {
                $status = 'FAIL'; $detail = 'no screenshot'
            } elseif (-not (Test-Path -LiteralPath $baseline)) {
                $status = 'NEW'; $detail = 'no baseline yet'
            } elseif (($size = Get-ShotSize $shot) -ne ($baseSize = Get-ShotSize $baseline)) {
                # The window shrinks to the desktop's work area, e.g. while the on-screen
                # keyboard is open; comparing pixels then only reports noise.
                $status = 'FAIL'; $detail = "size $size, baseline $baseSize (window clipped by the work area?)"
            } else {
                $diff = Compare-Shot $baseline $shot
                if ($diff -le 2.0) { $status = 'PASS'; $detail = "diff $diff%" }
                else { $status = 'FAIL'; $detail = "screenshot differs $diff%" }
            }
        } elseif ($app.Expect -eq 'xfail') {
            if ($frame) {
                $status = 'FIXED'; $detail = 'reached first frame; promote to ok'
            } elseif ($app.Blocker -and $text -like ('*' + $app.Blocker + '*')) {
                $status = 'XFAIL'; $detail = $app.Blocker
            } else {
                $status = 'DRIFT'
                if ($crash) { $detail = $crash } else { $detail = 'blocker changed' }
            }
        } else {
            $status = 'PROBE'
            if ($frame) { $detail = "first frame ${frame}s" }
            elseif ($crash) { $detail = $crash }
            else { $detail = 'no frame, no exception' }
        }

        if ($UpdateBaseline -and $hasShot -and ($app.Expect -eq 'ok')) {
            Copy-Item -LiteralPath $shot -Destination $baseline -Force
        }
    }

    Write-Output ("   {0,-6} {1}" -f $status, $detail)
    $results += [pscustomobject]@{
        Name = $name; Pkg = $pkg; Expect = $app.Expect; Status = $status
        Frame = $frame; Diff = $diff; Detail = $detail
    }
}

$results | Export-Csv -LiteralPath (Join-Path $out 'summary.csv') -NoTypeInformation -Encoding UTF8
# What the runs themselves left in the apps' data dirs (see Restore-AppData); best effort.
Get-ChildItem -LiteralPath $stashDir -Directory -Filter '.junk-*' -ErrorAction SilentlyContinue |
    ForEach-Object { Remove-Item -LiteralPath $_.FullName -Recurse -Force -ErrorAction SilentlyContinue }
# The copied APKs are only needed while installing (about 100 MB per run); keep logs and shots.
Remove-Item -LiteralPath $srcDir -Recurse -Force -ErrorAction SilentlyContinue
Write-Output ''
Write-Output ("run: " + $out)
$bad = @($results | Where-Object { $_.Status -eq 'FAIL' -or $_.Status -eq 'DRIFT' -or $_.Status -eq 'SKIP' })
if ($bad.Count -gt 0) {
    Write-Output ("regressions: " + (($bad | ForEach-Object { $_.Name }) -join ', '))
    exit 1
}
Write-Output 'no regressions'
exit 0
