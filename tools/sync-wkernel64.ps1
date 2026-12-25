# Copies the engine from experiments\x86dbt, where it is developed, to a checkout of wKernel64. Commit and push there by hand.
#   tools\sync-wkernel64.ps1 [-To <checkout>] [-Check]     -Check only says what differs
# The tests are not copied: over there they were changed to run without the rest of apk2win.
param([string]$To = (Join-Path $PSScriptRoot '..\..\wKernel64'), [switch]$Check)
$ErrorActionPreference = 'Stop'
$from = (Resolve-Path (Join-Path $PSScriptRoot '..\experiments\x86dbt')).Path
$To = (Resolve-Path $To).Path
if (!(Test-Path (Join-Path $To 'src\dbt.cpp'))) { throw "$To is not a checkout of wKernel64" }
function Read-Text($p) { if (Test-Path -LiteralPath $p) { [IO.File]::ReadAllText($p).Replace("`r`n", "`n") } }
$pairs = [ordered]@{}
foreach ($f in Get-ChildItem $from -File | Where-Object { $_.Name -match '^(dbt.*\.(cpp|inc)|linux_.*\.inc|vdso\..*|gen_vdso\.py|gl-protocol\.h)$' }) { $pairs[$f.FullName] = "src\$($f.Name)" }
$pairs["$from\out\gl-host.inc"] = 'src\generated\gl-host.inc' # made by build.ps1
$changed = 0
foreach ($p in $pairs.Keys) {
    $text = Read-Text $p
    if ($null -eq $text) { throw "$p is missing; run experiments\x86dbt\build.ps1" }
    if ($pairs[$p] -eq 'src\linux_gl.inc') { $text = $text.Replace('#include "out/gl-host.inc"', '#include "generated/gl-host.inc"') }
    $dst = Join-Path $To $pairs[$p]
    if ($text -ceq (Read-Text $dst)) { continue }
    $changed++
    "$(if (Test-Path -LiteralPath $dst) { 'changed' } else { 'new    ' }) $($pairs[$p])"
    if (!$Check) { [IO.File]::WriteAllText($dst, $text) }
}
foreach ($f in Get-ChildItem (Join-Path $To 'src') -File) {
    if ("src\$($f.Name)" -notin $pairs.Values -and $f.Name -ne 'wkernel64.manifest') { "only there: src\$($f.Name)" }
}
"$changed differ$(if ($changed -and !$Check) { '; copied' })"
