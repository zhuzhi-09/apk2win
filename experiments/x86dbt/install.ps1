# Puts what build.ps1 made into the Android directory: the start program, the drivers, the service for the windows.
# Once after tools\extract-android16-rootfs.py, and again whenever these parts were built anew. Android must not run.
param([string]$Rootfs = (Join-Path $PSScriptRoot '..\..\android-rootfs-x86_64'))
$ErrorActionPreference = 'Stop'
$here = $PSScriptRoot
$out = Join-Path $here 'out'
if (!(Test-Path (Join-Path $Rootfs 'system\build.prop'))) { throw "There is no Android in $Rootfs. See tools\fetch-android16-x86_64.py and tools\extract-android16-rootfs.py." }
$Rootfs = (Resolve-Path $Rootfs).Path
if (Get-CimInstance Win32_Process -Filter "Name='dbt.exe'" | Where-Object { $_.CommandLine -like '*android-init*' }) { throw 'Android is running; shut it down first.' }

$files = [ordered]@{ # from: to
    'out\android-init'                        = 'data\local\tmp\android-init'
    'out\libx86dbt_bridge.so'                 = 'system\lib64\libx86dbt_bridge.so'
    'out\libx86dbt_desktop.so'                = 'system\lib64\libx86dbt_desktop.so'
    'out\x86dbt-desktop.jar'                  = 'system\framework\x86dbt-desktop.jar'
    'out\x86dbt-ime.apk'                      = 'system\app\X86dbtIme\X86dbtIme.apk'
    'out\x86dbt-apexd'                        = 'vendor\bin\x86dbt-apexd'
    'out\libGLES_x86dbt.so'                   = 'vendor\lib64\egl\libGLES_x86dbt.so'
    'out\vulkan.x86dbt.so'                    = 'vendor\lib64\hw\vulkan.x86dbt.so'
    'x86dbt.rc'                               = 'vendor\etc\init\x86dbt.rc'
    'x86dbt-features.xml'                     = 'vendor\etc\permissions\x86dbt-features.xml'
}
foreach ($f in $files.Keys) { if (!(Test-Path (Join-Path $here $f))) { throw "$f is missing; run build.ps1 first." } }
foreach ($f in $files.Keys) {
    $to = Join-Path $Rootfs $files[$f]
    New-Item -ItemType Directory -Force (Split-Path $to) | Out-Null
    Copy-Item (Join-Path $here $f) $to -Force
}
# There is no firewall to change: ours takes the place of these two, which are links in Android.
$links = Join-Path $Rootfs '.wkernel-symlinks.tsv'
$lines = [IO.File]::ReadAllLines($links)
$keep = @($lines | Where-Object { $_ -notmatch '^/system/bin/ip6?tables-restore\t' })
if ($keep.Count -ne $lines.Count) { [IO.File]::WriteAllText($links, ($keep -join "`n") + "`n") }
foreach ($n in 'iptables-restore', 'ip6tables-restore') { Copy-Item (Join-Path $out 'x86dbt-iptables-restore') (Join-Path $Rootfs "system\bin\$n") -Force }

# OpenGL ES of Windows: ANGLE. Without it everything is drawn by the CPU.
if (!(Test-Path (Join-Path $out 'libGLESv2.dll'))) {
    $angle = Join-Path $here '..\..\.deps\angle'
    if (!(Test-Path (Join-Path $angle 'libGLESv2.dll'))) { & (Join-Path $here '..\..\native\fetch-angle.ps1') }
    Copy-Item (Join-Path $angle 'libEGL.dll'), (Join-Path $angle 'libGLESv2.dll') $out
}
Write-Host "Ready: $Rootfs. Start it with android.ps1."
