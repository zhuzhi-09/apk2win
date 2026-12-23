# Regression suite for experiments/x86dbt:
#   1. Static x86_64 benchmark vs native Windows baseline (5 consecutive runs, all <= 1.30x native)
#   2. Android 16 dynamically linked /system/bin/sh
#   3. test_features (dlopen, 4-thread pthread+TLS+futex, SIGSEGV+rt_sigreturn, JIT SMC, gs:)
#   4. Android 16 dalvikvm64 HelloArt (interpreter + ART JIT)
#   6. Ubuntu x86_64 shell (fork, exec, signals, pipes, files)
#   5. Digitalis Berberis (bench-aarch64-musl; plus bench-aarch64-dyn when rootfs matches 36.1 QPR2)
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

Write-Host "[1/6] Benchmark regression (5 consecutive runs, all must be <= 1.30x native)..."
$rNat = Run-Capture (Join-Path $out 'bench-native.exe') @()
if ($rNat.Code -ne 0) { throw "bench-native failed ($($rNat.Code))" }
$nat = Parse-Bench $rNat.Lines
Write-Host ("  native baseline: {0:F1} ms  sink={1}" -f $nat.Total, $nat.Sink)

$maxRatio = 0.0
for ($run = 1; $run -le 5; $run++) {
    $rDbt = Run-Capture $dbt @('--stats', (Join-Path $out 'bench-x86_64'))
    if ($rDbt.Code -ne 0) { throw "bench-x86_64 run $run failed ($($rDbt.Code))" }
    $db = Parse-Bench $rDbt.Lines
    if ($nat.Sink -ne $db.Sink) { throw "checksum mismatch on run ${run}: native=$($nat.Sink) dbt=$($db.Sink)" }
    $ratio = [math]::Round($db.Total / $nat.Total, 3)
    if ($ratio -gt $maxRatio) { $maxRatio = $ratio }
    Write-Host ("  run {0}/5: dbt={1:F1} ms  ratio={2:F2}x" -f $run, $db.Total, $ratio)
    if ($ratio -gt 1.30) { throw "performance regression on run $run`: dbt/native = ${ratio}x (> 1.30x)" }
}
Write-Host ("  PASS: all 5 runs <= 1.30x native (worst={0:F2}x)" -f $maxRatio)

if (Test-Path $rootfs) {
    Write-Host "[2/6] Android 16 dynamic /system/bin/sh..."
    $rSh = Run-Capture $dbt @('--rootfs', $rootfs, '/system/bin/sh', '-c', 'echo ok-android16')
    if ($rSh.Code -ne 0 -or ($rSh.Lines -join '') -notmatch 'ok-android16') {
        throw "sh test failed (rc=$($rSh.Code), out=$($rSh.Lines -join ' '))"
    }
    Write-Host "  PASS: $($rSh.Lines -join ' ')"

    Write-Host "[3/6] test_features (dlopen, threads, SIGSEGV, JIT, gs:)..."
    $tfBin = Join-Path $rootfs 'data\local\tmp\test_features'
    . (Join-Path $here '..\..\tools\env.ps1')
    $clang = "$($A2W.Llvm)\bin\clang.exe"
    $sysroot = "$($A2W.Llvm)\sysroot"
    & $clang --target=x86_64-linux-android30 --sysroot=$sysroot -O2 -o $tfBin (Join-Path $here 'test_features.c') -ldl
    if ($LASTEXITCODE -ne 0) { throw "compile test_features failed ($LASTEXITCODE)" }
    $rTf = Run-Capture $dbt @('--stats', '--rootfs', $rootfs, '/data/local/tmp/test_features')
    if ($rTf.Code -ne 0 -or ($rTf.Lines -join "`n") -notmatch 'ALL TESTS PASSED') {
        throw "test_features failed (rc=$($rTf.Code))`n$($rTf.Lines -join "`n")"
    }
    $rTf.Lines | Where-Object { $_ -match '^\[(PASS|dbt)\]|ALL TESTS' } | ForEach-Object { Write-Host "  $_" }

    Write-Host "[4/6] Android 16 dalvikvm64 HelloArt (interpreter + JIT)..."
    $helloJar = Join-Path $out 'hello.jar'
    if (Test-Path $helloJar) {
        Copy-Item $helloJar (Join-Path $rootfs 'data\local\tmp\hello.jar') -Force
        $bcp = '/apex/com.android.art/javalib/core-oj.jar:/apex/com.android.art/javalib/core-libart.jar:/apex/com.android.art/javalib/okhttp.jar:/apex/com.android.art/javalib/bouncycastle.jar:/apex/com.android.art/javalib/apache-xml.jar:/apex/com.android.i18n/javalib/core-icu4j.jar:/apex/com.android.conscrypt/javalib/conscrypt.jar'
        foreach ($mode in @(
            @{ Name = 'interpreter'; Flags = @('-Xusejit:false') },
            @{ Name = 'ART JIT';     Flags = @('-Xusejit:true', '-Xjitthreshold:100') }
        )) {
            $artArgs = @('--stats', '--rootfs', $rootfs, '/apex/com.android.art/bin/dalvikvm64', "-Xbootclasspath:$bcp", '-Xnoimage-dex2oat') + $mode.Flags + @('-cp', '/data/local/tmp/hello.jar', 'HelloArt')
            $rArt = Run-Capture $dbt $artArgs
            $joined = $rArt.Lines -join "`n"
            if ($rArt.Code -ne 0 -or $joined -notmatch 'fib\(30\)=832040') {
                throw "dalvikvm64 ($($mode.Name)) failed (rc=$($rArt.Code))`n$joined"
            }
            $fibLine = ($rArt.Lines | Where-Object { $_ -match 'fib\(30\)=832040' }) | Select-Object -First 1
            $dbtLine = ($rArt.Lines | Where-Object { $_ -match 'jit_inval' }) | Select-Object -First 1
            Write-Host "  PASS [$($mode.Name)]: $fibLine | $dbtLine"
        }
    } else {
        Write-Host "  SKIP: $helloJar not found (run build.ps1)"
    }

    Write-Host "[5/6] Digitalis Berberis arm64 runner..."
    $muslBin = Join-Path $out 'bench-aarch64-musl'
    if (Test-Path $muslBin) {
        Copy-Item $muslBin (Join-Path $rootfs 'data\local\tmp\bench-aarch64-musl') -Force
        $rBerb = Run-Capture $dbt @('--stats', '--rootfs', $rootfs, '/system/bin/berberis_program_runner_arm64', '/data/local/tmp/bench-aarch64-musl')
        if ($rBerb.Code -ne 0) { throw "Berberis bench-aarch64-musl failed (rc=$($rBerb.Code))" }
        $bb = Parse-Bench $rBerb.Lines
        if ($bb.Sink -ne $nat.Sink) { throw "Berberis checksum mismatch: $($bb.Sink) != $($nat.Sink)" }
        $bStats = ($rBerb.Lines | Where-Object { $_ -match 'jit_inval' }) | Select-Object -First 1
        Write-Host ("  PASS [bench-aarch64-musl]: best={0:F1} ms sink={1} | {2}" -f $bb.Total, $bb.Sink, $bStats)
    } else {
        Write-Host "  SKIP: $muslBin not found"
    }
    # Dynamic arm64 test (requires Android 16 QPR2 / 36.1 rootfs matching Digitalis 16arm64_qpr2)
    $buildProp = Join-Path $rootfs 'system\build.prop'
    if ((Test-Path $buildProp) -and ((Get-Content $buildProp -Raw) -match 'ro\.build\.version\.sdk_full=36\.1')) {
        $dynBin = Join-Path $out 'bench-aarch64-dyn'
        Copy-Item $dynBin (Join-Path $rootfs 'data\local\tmp\bench-aarch64-dyn') -Force
        $rDyn = Run-Capture $dbt @('--stats', '--rootfs', $rootfs, '/system/bin/berberis_program_runner_arm64', '/data/local/tmp/bench-aarch64-dyn')
        if ($rDyn.Code -ne 0) { throw "Berberis bench-aarch64-dyn failed (rc=$($rDyn.Code))" }
        $bd = Parse-Bench $rDyn.Lines
        if ($bd.Sink -ne $nat.Sink) { throw "Berberis dyn checksum mismatch: $($bd.Sink) != $($nat.Sink)" }
        Write-Host ("  PASS [bench-aarch64-dyn]: best={0:F1} ms sink={1}" -f $bd.Total, $bd.Sink)
    } else {
        Write-Host "  NOTE: bench-aarch64-dyn skipped on 36.0 base rootfs (Digitalis 16arm64_qpr2 requires 36.1 QPR2 pthread_internal_t::bionic_tls@0x300 vs 36.0@0x2f8)"
    }
} else {
    Write-Host "[2-5/6] Skipped Android 16 rootfs tests ($rootfs not found)"
}

$ubuntu = Join-Path (Split-Path (Split-Path $here)) 'ubuntu-rootfs-amd64'
if (Test-Path $ubuntu) {
    Write-Host "[6/6] Ubuntu x86_64 shell..."
    Copy-Item (Join-Path $here 'ubuntu-test.sh') (Join-Path $ubuntu 'tmp\ubuntu-test.sh') -Force
    $rU = Run-Capture $dbt @('--rootfs', $ubuntu, '/bin/bash', '/tmp/ubuntu-test.sh')
    if (($rU.Lines -join "`n") -notmatch 'ALL UBUNTU TESTS PASSED') { throw "Ubuntu tests failed`n$($rU.Lines -join "`n")" }
    Write-Host "  PASS: $(@($rU.Lines | Where-Object { $_ -match '^\[PASS\]' }).Count) checks"
    # Sockets and shared mappings, started from bash so that it runs in a cloned process.
    . (Join-Path $here '..\..\tools\env.ps1')
    & "$($A2W.Llvm)\bin\clang.exe" --target=x86_64-linux-android30 "--sysroot=$($A2W.Llvm)\sysroot" -O1 -static -o (Join-Path $ubuntu 'tmp\net_mmap') (Join-Path $here '..\..\tools\guest-tests\net_mmap.c')
    if ($LASTEXITCODE -ne 0) { throw "compile net_mmap failed ($LASTEXITCODE)" }
    $rN = Run-Capture $dbt @('--rootfs', $ubuntu, '/bin/bash', '-c', '/tmp/net_mmap; true')
    Remove-Item (Join-Path $ubuntu 'tmp\net_mmap')
    if (($rN.Lines -join "`n") -notmatch 'ALL GUEST TESTS PASSED') { throw "network/mapping tests failed`n$($rN.Lines -join "`n")" }
    Write-Host "  PASS: $(@($rN.Lines | Where-Object { $_ -match '^\[PASS\]' }).Count) network and mapping checks"
    # Signals to threads, /proc/<pid>/task, fork and execve from threads.
    & "$($A2W.Llvm)\bin\clang.exe" --target=x86_64-linux-android30 "--sysroot=$($A2W.Llvm)\sysroot" -O1 -static -o (Join-Path $ubuntu 'tmp\test-threads') (Join-Path $here 'test-threads.c')
    if ($LASTEXITCODE -ne 0) { throw "compile test-threads failed ($LASTEXITCODE)" }
    Copy-Item (Join-Path $here 'test-pthread.py') (Join-Path $ubuntu 'tmp\test-pthread.py') -Force
    $rT = Run-Capture $dbt @('--rootfs', $ubuntu, '/bin/bash', '-c', 'timeout 60 /tmp/test-threads; ! which python3 >/dev/null || timeout 30 python3 /tmp/test-pthread.py; true')
    $rS = Run-Capture $dbt @('--rootfs', $ubuntu, '/tmp/test-threads', 'sockets') # as the first process, which owns the sockets
    Remove-Item (Join-Path $ubuntu 'tmp\test-threads'), (Join-Path $ubuntu 'tmp\test-pthread.py')
    $rT.Lines += $rS.Lines
    $tl = $rT.Lines -join "`n"
    if ($rS.Code -ne 0 -or $tl -notmatch 'ALL THREAD TESTS PASSED' -or $tl -match '\[FAIL\]') { throw "thread tests failed`n$tl" }
    Write-Host "  PASS: $(@($rT.Lines | Where-Object { $_ -match '^\[PASS\]' }).Count) thread checks"
} else {
    Write-Host "[6/6] Skipped: no ubuntu-rootfs-amd64 (tools\fetch-ubuntu.ps1 -Arch amd64)"
}

Write-Host "ALL X86DBT REGRESSIONS PASSED"
