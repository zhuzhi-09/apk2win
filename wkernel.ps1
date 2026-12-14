# Launches wkernel (zero-virtualization ARM64 Linux user-space shell on Windows).
# Usage:
#   .\wkernel.ps1                       # interactive /bin/sh
#   .\wkernel.ps1 /bin/sh -c "uname -a" # run a command

$ErrorActionPreference = 'Stop'
$exe = Join-Path $PSScriptRoot 'native\target\release\wkernel.exe'
if (-not (Test-Path -LiteralPath $exe)) {
    & (Join-Path $PSScriptRoot 'native\build.ps1') --bin wkernel --no-default-features --features dynarmic
    if ($LASTEXITCODE -ne 0) { exit $LASTEXITCODE }
}
if ($MyInvocation.ExpectingInput) {
    $input | & $exe @args
} else {
    & $exe @args
}
exit $LASTEXITCODE
