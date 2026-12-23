# Builds the guest tests (static arm64) and runs them under wkernel.
param([string]$Exe = '')
$ErrorActionPreference = 'Stop'
$root = Split-Path (Split-Path $PSScriptRoot)
. (Join-Path $root 'tools\env.ps1')
if (-not $Exe) { $Exe = Join-Path $root 'native\target\release\wkernel.exe' }
$bin = Join-Path $root 'android-rootfs\data\local\tmp\net_mmap'
& "$($A2W.Llvm)\bin\clang.exe" --target=aarch64-linux-android30 "--sysroot=$($A2W.Llvm)\sysroot" -O1 -static -o $bin (Join-Path $PSScriptRoot 'net_mmap.c')
if ($LASTEXITCODE -ne 0) { throw "clang failed ($LASTEXITCODE)" }
$ErrorActionPreference = 'Continue'
# A lost wakeup shows up as a hang, so the run has a time limit.
$p = Start-Process $Exe -ArgumentList "--rootfs `"$(Join-Path $root 'android-rootfs')`" /data/local/tmp/net_mmap" -NoNewWindow -PassThru
$null = $p.Handle
if ($p.WaitForExit(40000)) { $rc = $p.ExitCode } else { $p.Kill(); $p.WaitForExit(); Write-Host '[FAIL] timed out'; $rc = 124 }
Remove-Item $bin
exit $rc
