# Compares everyday commands in Ubuntu: x86_64 under x86dbt against arm64 under wkernel.
# One after the other, so that they do not disturb each other's times.
$ErrorActionPreference = 'Stop'
$root = Split-Path (Split-Path $PSScriptRoot)
$runs = [ordered]@{
    x86   = @("$PSScriptRoot\out\dbt.exe", "$root\ubuntu-rootfs-amd64")
    arm64 = @("$root\native\target\release\wkernel.exe", "$root\ubuntu-rootfs")
}
$res = @{}
foreach ($k in $runs.Keys) {
    $exe, $rootfs = $runs[$k]
    if (-not (Test-Path $exe) -or -not (Test-Path $rootfs)) { throw "missing $exe or $rootfs" }
    Copy-Item "$PSScriptRoot\ubuntu-bench.sh" "$rootfs\tmp\ubuntu-bench.sh" -Force
    $res[$k] = @(& $exe --rootfs $rootfs /bin/bash /tmp/ubuntu-bench.sh)
    Remove-Item "$rootfs\tmp\ubuntu-bench.sh"
}
$arm = @{}
$res.arm64 | ForEach-Object { $n, $v = $_ -split "`t"; $arm[$n] = [double]$v }
$res.x86 | ForEach-Object {
    $n, $v = $_ -split "`t"
    '{0,-30} x86 {1,8:F1} ms   arm64 {2,8:F1} ms   {3:F1}x' -f $n, [double]$v, $arm[$n], ($arm[$n] / [double]$v)
}
