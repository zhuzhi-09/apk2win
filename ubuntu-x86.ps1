# Ubuntu 24.04 x86_64 on Windows, without virtualization (experiments\x86dbt).
#   .\ubuntu-x86.ps1                       interactive bash
#   .\ubuntu-x86.ps1 /bin/bash -c "ls /"   run a command
$ErrorActionPreference = 'Stop'
$exe = Join-Path $PSScriptRoot 'experiments\x86dbt\out\dbt.exe'
$rootfs = Join-Path $PSScriptRoot 'ubuntu-rootfs-amd64'
if (-not (Test-Path -LiteralPath $exe)) { & (Join-Path $PSScriptRoot 'experiments\x86dbt\build.ps1') }
if (-not (Test-Path -LiteralPath $rootfs)) { & (Join-Path $PSScriptRoot 'tools\fetch-ubuntu.ps1') -Arch amd64 }
if ($args.Count) { & $exe --rootfs $rootfs @args } else { & $exe --rootfs $rootfs /bin/bash -il }
exit $LASTEXITCODE
