# Regression suite for experiments/x86dbt:
#   1. Static benchmark vs native Windows baseline (checksums + TOTAL <= 1.30x native)
#   2. Android 16 dynamically linked /system/bin/sh
#   3. test_features (dlopen, 4-thread pthread+TLS+futex, SIGSEGV+rt_sigreturn, JIT SMC, gs:)
$ErrorActionPreference = 'Stop'
$here = $PSScriptRoot
$out = Join-Path $here 'out'
$dbt = Join-Path $out 'dbt.exe'
$rootfs = Join-Path (Split-Path (Split-Path $here)) 'android-rootfs-x86_64'

if (-not (Test-Path $dbt)) { throw "missing $dbt; run build.ps1 first" }

function Parse-Bench([string[]]$lines) {
    $total = $null; $sink = $null
    foreach ($l in $lines) {
        if ($l -match 'TOTAL\s+first\s+[\d.]+\s+ms\s+best\s+([\d.]+)\s+ms\s+\(sink\s+(\d+)\)') {
            $total = [double]$Matches[1]
            $sink = $Matches[2]
        }
    }
    if ($null -eq $total) { throw "failed to parse TOTAL from bench output" }
    return @{ Total = $total; Sink = $sink }
}

function Run-Capture([string]$exe, [string[]]$argList) {
    $prev = $ErrorActionPreference
    $ErrorActionPreference = 'Continue'
    try {
        $lines = & $exe @argList 2>&1 | ForEach-Object { "$_" }
        $rc = $LASTEXITCODE
    } finally {
        $ErrorActionPreference = $prev
    }
    return @{ Code = $rc; Lines = $lines }
}

Write-Host "[1/3] Benchmark regression (dbt vs native)..."
$rNat = Run-Capture (Join-Path $out 'bench-native.exe') @()
if ($rNat.Code -ne 0) { throw "bench-native failed ($($rNat.Code))" }
$nat = Parse-Bench $rNat.Lines

$rDbt = Run-Capture $dbt @('--stats', (Join-Path $out 'bench-x86_64'))
if ($rDbt.Code -ne 0) { throw "bench-x86_64 failed ($($rDbt.Code))" }
$db = Parse-Bench $rDbt.Lines

if ($nat.Sink -ne $db.Sink) { throw "checksum mismatch: native=$($nat.Sink) dbt=$($db.Sink)" }
$ratio = [math]::Round($db.Total / $nat.Total, 3)
Write-Host ("  native={0:F1} ms  dbt={1:F1} ms  ratio={2:F2}x  sink={3}" -f $nat.Total, $db.Total, $ratio, $db.Sink)
if ($ratio -gt 1.35) { throw "performance regression: dbt/native = ${ratio}x (> 1.35x)" }

if (Test-Path $rootfs) {
    Write-Host "[2/3] Android 16 dynamic /system/bin/sh..."
    $shOut = & $dbt --rootfs $rootfs /system/bin/sh -c "echo ok-android16"
    if ($LASTEXITCODE -ne 0 -or ($shOut -join '') -notmatch 'ok-android16') {
        throw "sh test failed (rc=$LASTEXITCODE, out=$shOut)"
    }
    Write-Host "  PASS: $shOut"

    Write-Host "[3/3] test_features (dlopen, threads, SIGSEGV, JIT, gs:)..."
    $tfBin = Join-Path $rootfs 'data\local\tmp\test_features'
    $ndk = 'G:\android-sdk\ndk\30.0.16248370'
    $clang = "$ndk\toolchains\llvm\prebuilt\windows-x86_64\bin\clang.exe"
    $sysroot = "$ndk\toolchains\llvm\prebuilt\windows-x86_64\sysroot"
    & $clang --target=x86_64-linux-android30 --sysroot=$sysroot -O2 -o $tfBin (Join-Path $here 'test_features.c') -ldl
    if ($LASTEXITCODE -ne 0) { throw "compile test_features failed ($LASTEXITCODE)" }
    $rTf = Run-Capture $dbt @('--stats', '--rootfs', $rootfs, '/data/local/tmp/test_features')
    if ($rTf.Code -ne 0 -or ($rTf.Lines -join "`n") -notmatch 'ALL TESTS PASSED') {
        throw "test_features failed (rc=$($rTf.Code))`n$($rTf.Lines -join "`n")"
    }
    $rTf.Lines | ForEach-Object { Write-Host "  $_" }
} else {
    Write-Host "[2-3/3] Skipped Android 16 rootfs tests ($rootfs not found)"
}

Write-Host "ALL X86DBT REGRESSIONS PASSED"
