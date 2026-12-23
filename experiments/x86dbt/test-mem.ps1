# Builds test-mem.c (static x86_64) and runs it under dbt.exe in an Ubuntu rootfs.
param([string]$Rootfs = '')
$ErrorActionPreference = 'Stop'
$root = Split-Path (Split-Path $PSScriptRoot)
. (Join-Path $root 'tools\env.ps1')
if (-not $Rootfs) { $Rootfs = Join-Path $root 'ubuntu-rootfs-amd64' }
$bin = Join-Path $Rootfs 'tmp\test-mem'
& "$($A2W.Llvm)\bin\clang.exe" --target=x86_64-linux-android30 "--sysroot=$($A2W.Llvm)\sysroot" -O1 -static -o $bin (Join-Path $PSScriptRoot 'test-mem.c')
if ($LASTEXITCODE -ne 0) { throw "clang failed ($LASTEXITCODE)" }
$ErrorActionPreference = 'Continue'
$p = Start-Process (Join-Path $PSScriptRoot 'out\dbt.exe') -ArgumentList "--rootfs `"$Rootfs`" /tmp/test-mem" -NoNewWindow -PassThru
$null = $p.Handle
if ($p.WaitForExit(60000)) { $rc = $p.ExitCode } else { $p.Kill(); $p.WaitForExit(); Write-Host '[FAIL] timed out'; $rc = 124 }
Remove-Item $bin
exit $rc
