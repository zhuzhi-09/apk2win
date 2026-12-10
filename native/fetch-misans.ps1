param(
    [string]$Dest = (Join-Path $PSScriptRoot '..\.deps\misans')
)

# MiSans (Xiaomi's HyperOS font) as the guest's system font. Downloads the two official archives
# from hyperos.mi.com: MiSans.zip (Simplified Chinese with Latin) and MiSans_Global_ALL.zip (one
# zip per script: Traditional Chinese, the GB 18030 level-3 set, Latin, Arabic, Thai, Devanagari,
# Gujarati, Gurmukhi, Khmer, Lao, Myanmar, Tibetan). Keeps only the static weights, flat, named
# MiSans<Script>-<Weight>.ttf/.otf; the runtime lists them in fonts.xml (apk2win.runtime.SystemFonts).
#
# License: free for commercial use; embedding software should say it uses MiSans; the glyphs may
# not be altered. See https://hyperos.mi.com/font/en/faq/

$ErrorActionPreference = 'Stop'
$ProgressPreference = 'SilentlyContinue'
$archives = [ordered]@{
    'MiSans.zip'            = 'b6aa1fc827035922612df8edf36e5609bca1c5441e25cd57572204569b7b81d9'
    'MiSans_Global_ALL.zip' = '2322a01e3138661a3d76980cfd8167f704bbea60445df94a00c79d3d6ae85b57'
}
$weights = 'Thin|ExtraLight|Light|Normal|Regular|Medium|Demibold|Semibold|Bold|Heavy'

$repo = (Resolve-Path (Join-Path $PSScriptRoot '..')).Path
$deps = Join-Path $repo '.deps'
New-Item -ItemType Directory -Force -Path $deps | Out-Null

foreach ($name in $archives.Keys) {
    $zip = Join-Path $deps $name
    if (-not (Test-Path $zip) -or (Get-FileHash -Algorithm SHA256 $zip).Hash.ToLowerInvariant() -ne $archives[$name]) {
        Invoke-WebRequest -Uri "https://hyperos.mi.com/font-download/$name" -OutFile $zip
    }
    if ((Get-FileHash -Algorithm SHA256 $zip).Hash.ToLowerInvariant() -ne $archives[$name]) {
        Remove-Item $zip
        throw "$name does not match the checksum this script knows; Xiaomi may have published a new version."
    }
}

Add-Type -AssemblyName System.IO.Compression
Add-Type -AssemblyName System.IO.Compression.FileSystem

# The name a font file is kept under, or $null to skip it (variable fonts, macOS metadata, ...).
function Get-FontName([string]$entryName) {
    if ($entryName -match '__MACOSX') { return $null }
    $file = ($entryName -split '/')[-1]
    if ($file -eq 'MiSans L3.ttf') { return 'MiSansL3-Regular.ttf' }
    if ($file -match "^Mi[Ss]ans([A-Za-z]*)-($weights)\.(ttf|otf)$") {
        return "MiSans$($Matches[1])-$($Matches[2]).$($Matches[3])"
    }
    # Some scripts name the regular weight without a suffix (MiSansThai.ttf).
    if ($file -notmatch 'VF\.' -and $file -match '^Mi[Ss]ans([A-Za-z]+)\.(ttf|otf)$') { return "MiSans$($Matches[1])-Regular.$($Matches[2])" }
    return $null
}

# Copies the wanted fonts of an archive into $Dest; nested zips are opened in memory.
# $skipNested: inner archives not to open.
function Expand-Fonts([System.IO.Compression.ZipArchive]$archive, [string[]]$skipNested) {
    foreach ($entry in $archive.Entries) {
        if ($entry.FullName -match '__MACOSX') { continue }
        $file = ($entry.FullName -split '/')[-1]
        if ($file -like '*.zip') {
            if ($skipNested -contains $file) { continue }
            $buf = New-Object System.IO.MemoryStream
            $s = $entry.Open(); try { $s.CopyTo($buf) } finally { $s.Dispose() }
            $buf.Position = 0
            $inner = New-Object System.IO.Compression.ZipArchive($buf, [System.IO.Compression.ZipArchiveMode]::Read)
            try { Expand-Fonts $inner @() } finally { $inner.Dispose(); $buf.Dispose() }
            continue
        }
        $out = Get-FontName $entry.FullName
        if ($out) {
            [System.IO.Compression.ZipFileExtensions]::ExtractToFile($entry, (Join-Path $Dest $out), $true)
        }
    }
}

if (Test-Path $Dest) { Remove-Item -Recurse -Force $Dest }
New-Item -ItemType Directory -Force -Path $Dest | Out-Null
foreach ($name in $archives.Keys) {
    $archive = [System.IO.Compression.ZipFile]::OpenRead((Join-Path $deps $name))
    # The global set carries an older copy of MiSans.zip; the standalone one is current.
    try { Expand-Fonts $archive @('MiSans.zip') } finally { $archive.Dispose() }
}
foreach ($name in $archives.Keys) { Remove-Item (Join-Path $deps $name) }
# Most scripts come as both TrueType and OpenType (CFF); keep one, TrueType where there is one.
Get-ChildItem $Dest -Filter *.otf | Where-Object { Test-Path ([IO.Path]::ChangeExtension($_.FullName, '.ttf')) } | Remove-Item

$fonts = Get-ChildItem $Dest
$mb = [math]::Round(($fonts | Measure-Object Length -Sum).Sum / 1MB)
Write-Host "Installed $($fonts.Count) MiSans fonts ($mb MB) to $((Resolve-Path $Dest).Path)"
