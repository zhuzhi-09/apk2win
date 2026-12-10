param(
    [string]$Dest = (Join-Path $PSScriptRoot '..\.deps\angle')
)

# ANGLE (EGL/GLES on Direct3D 11) for guest GL. Electron ships ANGLE as two DLLs next to its
# executable up to Electron 43 (44 links them into electron.exe). This takes them from the
# official Windows x64 release, checked against the SHA-256 Electron publishes, and keeps
# nothing else from the archive.

$ErrorActionPreference = 'Stop'
$ProgressPreference = 'SilentlyContinue'
$version = 'v43.9.2'
$name = "electron-$version-win32-x64.zip"
$url = "https://github.com/electron/electron/releases/download/$version/$name"
$sha256 = 'fbb58f5b5d0d013079875225d875444ae0909d90218f7a394b3a4bb40e2ade2b'

$repo = (Resolve-Path (Join-Path $PSScriptRoot '..')).Path
$deps = Join-Path $repo '.deps'
$zip = Join-Path $deps $name
New-Item -ItemType Directory -Force -Path $deps, $Dest | Out-Null

if (-not (Test-Path $zip) -or (Get-FileHash -Algorithm SHA256 $zip).Hash.ToLowerInvariant() -ne $sha256) {
    Invoke-WebRequest -Uri $url -OutFile $zip
}
if ((Get-FileHash -Algorithm SHA256 $zip).Hash.ToLowerInvariant() -ne $sha256) {
    Remove-Item $zip
    throw 'The Electron archive checksum did not match.'
}

Add-Type -AssemblyName System.IO.Compression.FileSystem
$archive = [System.IO.Compression.ZipFile]::OpenRead($zip)
try {
    foreach ($dll in 'libEGL.dll', 'libGLESv2.dll') {
        $entry = $archive.GetEntry($dll)
        if (-not $entry) { throw "$dll is not in $name" }
        [System.IO.Compression.ZipFileExtensions]::ExtractToFile($entry, (Join-Path $Dest $dll), $true)
    }
} finally { $archive.Dispose() }
Remove-Item $zip

Write-Host "Installed ANGLE from Electron $version to $((Resolve-Path $Dest).Path)"
