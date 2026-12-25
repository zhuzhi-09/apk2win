# Starts Android 16 in a window. The home screen comes after about 20 seconds; it takes about 3 GB of memory.
#   mouse = finger, wheel = scroll, right button = long press (menus), Esc or the button at the side = back, middle button = home
# The arrow in a window's title bar puts it away; the icon next to the clock lists what was put away. The red button shuts
# Android down or restarts it. Apps are tabs: pull one out for a window of its own, or change that in the menu (...).
# Only one Android can run at a time.
# network.ps1 says whether it shares the network address of Windows (that is so at first) or has one of its own.
param([string]$Rootfs = (Join-Path $PSScriptRoot '..\..\android-rootfs-x86_64'), [string]$Log = (Join-Path $env:TEMP 'x86dbt-android.log'))
$dbt = Join-Path $PSScriptRoot 'out\dbt.exe'
$rootfs = (Resolve-Path $Rootfs).Path
if (Get-CimInstance Win32_Process -Filter "Name='dbt.exe'" | Where-Object { $_.CommandLine -like '*android-init*' }) { throw 'Android is running already' }
$services = @(
    'exec:early_system_aconfigd_platform_init', 'exec:system_aconfigd_platform_init', 'system_aconfigd_socket_service', 'exec:mainline_aconfigd_init',
    'mainline_aconfigd_socket_service', 'tombstoned', 'servicemanager', 'wait:servicemanager.ready',
    'hwservicemanager', 'wait:hwservicemanager.ready', 'bpfloader', 'vendor.graphics.allocator',
    'vendor.hwcomposer-3', 'surfaceflinger', 'system_suspend', 'vendor.light-default',
    'vendor.health-default', 'vendor.keymint-default', 'vendor.gatekeeper_nonsecure', 'vendor.power-default',
    'vendor.power.stats-default', 'vendor.vibrator-default', 'vendor.thermal-example', 'keystore2',
    'gatekeeperd', 'vold', 'wait:bpf.progs_loaded', 'netd',
    'gpu', 'idmap2d', 'statsd', 'storaged',
    'mediametrics', 'vendor.audio-hal', 'audioserver', 'lmkd',
    'installd', 'media.swcodec', 'mediaextractor', 'media',
    'drm', 'cameraserver', 'zygote'
)
Write-Host "Android starts; its window comes in a few seconds, the home screen in about 20 seconds. Log: $Log"
$old = $ErrorActionPreference
$ErrorActionPreference = 'Continue' # what a program writes to stderr is no error
function Wait-Log { # the last processes of the Android before may still have it open
    for ($i = 0; $i -lt 60; $i++) { try { [IO.File]::Open($Log, 'OpenOrCreate', 'Write', 'None').Close(); return } catch { Start-Sleep -Milliseconds 250 } }
}
do { Wait-Log; & cmd /c "`"$dbt`" --rootfs `"$rootfs`" /data/local/tmp/android-init $($services -join ' ') > `"$Log`" 2>&1" } while ($LASTEXITCODE -eq 75) # Android restarts
$ErrorActionPreference = $old
