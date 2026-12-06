param(
    [string]$RootFs = (Join-Path $PSScriptRoot '..\rootfs')
)

$ErrorActionPreference = 'Stop'
$repo = (Resolve-Path (Join-Path $PSScriptRoot '..')).Path
$deps = Join-Path $repo '.deps'
$jar = Join-Path $deps 'unidbg-android-0.9.9.jar'
$url = 'https://repo.maven.apache.org/maven2/com/github/zhkl0228/unidbg-android/0.9.9/unidbg-android-0.9.9.jar'
$sha1 = '2ad12a6b96f9f712078d0d4a3ee4e6a31361affb'

New-Item -ItemType Directory -Force -Path $deps | Out-Null
if (-not (Test-Path $jar) -or (Get-FileHash -Algorithm SHA1 $jar).Hash.ToLowerInvariant() -ne $sha1) {
    Invoke-WebRequest -Uri $url -OutFile $jar
}
if ((Get-FileHash -Algorithm SHA1 $jar).Hash.ToLowerInvariant() -ne $sha1) {
    throw 'The unidbg-android archive checksum did not match.'
}

$dest = Join-Path (Resolve-Path $RootFs).Path 'system\lib64'
New-Item -ItemType Directory -Force -Path $dest | Out-Null
Add-Type -AssemblyName System.IO.Compression.FileSystem
$archive = [System.IO.Compression.ZipFile]::OpenRead($jar)
try {
    foreach ($entry in $archive.Entries | Where-Object { $_.FullName -like 'android/sdk23/lib64/*.so' }) {
        $name = switch ($entry.Name) {
            'libstdcpp.so' { 'libstdc++.so'; break }
            'libcpp.so' { 'libc++.so'; break }
            default { $entry.Name }
        }
        $target = Join-Path $dest $name
        $source = $entry.Open()
        try {
            $output = [System.IO.File]::Open($target, [System.IO.FileMode]::Create, [System.IO.FileAccess]::Write, [System.IO.FileShare]::None)
            try { $source.CopyTo($output) } finally { $output.Dispose() }
        } finally { $source.Dispose() }
    }
} finally { $archive.Dispose() }

Write-Host "Installed Android API 23 arm64 system libraries to $dest"
