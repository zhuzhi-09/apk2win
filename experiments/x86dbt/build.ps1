# Builds the feasibility test (see README.md): dbt.exe, and bench.c for three targets.
$ErrorActionPreference = 'Stop'
$here = $PSScriptRoot
$out = Join-Path $here 'out'
New-Item -ItemType Directory -Force $out | Out-Null

$ndk = 'G:\android-sdk\ndk\30.0.16248370'
$msvc = 'D:\BuildTools\VC\Tools\MSVC\14.44.35207'
$kits = 'D:\Windows Kits\10'
$kitsVer = '10.0.22621.0'
$llvm = "$ndk\toolchains\llvm\prebuilt\windows-x86_64"
$clang = "$llvm\bin\clang.exe"
$sysroot = "$llvm\sysroot"
$env:INCLUDE = "$msvc\include;$kits\Include\$kitsVer\ucrt;$kits\Include\$kitsVer\shared;$kits\Include\$kitsVer\um"
$env:LIB = "$msvc\lib\x64;$kits\Lib\$kitsVer\ucrt\x64;$kits\Lib\$kitsVer\um\x64"
$env:PATH = "$msvc\bin\HostX64\x64;$kits\bin\$kitsVer\x64;$env:PATH"

function Run($exe) {
    & $exe @args
    if ($LASTEXITCODE -ne 0) { throw "$exe failed ($LASTEXITCODE)" }
}

$bench = Join-Path $here 'bench.c'
# Android static executables (bionic), same compiler and flags for both ISAs.
foreach ($t in 'x86_64', 'aarch64') {
    Run $clang --target=$t-linux-android30 --sysroot=$sysroot -O2 -static '-Wl,--image-base=0x30000000' -o "$out\bench-$t" $bench
}
# Native Windows baseline, same compiler (the NDK has no lld-link: MSVC's linker links it).
Run $clang --target=x86_64-pc-windows-msvc -O2 -c -o "$out\bench-native.obj" $bench
Run "$msvc\bin\HostX64\x64\link.exe" /nologo "/OUT:$out\bench-native.exe" "$out\bench-native.obj" libcmt.lib

# dbt.exe: the translator, with Zydis (decoder + encoder) from the dynarmic checkout.
$ext = 'G:\tools\src\dynarmic\externals'
# The formatter is not needed (and its String.c would clash with Zycore's String.obj).
$zsrc = @(Get-ChildItem "$ext\zydis\src\*.c", "$ext\zycore\src\*.c", "$ext\zycore\src\API\*.c" |
    Where-Object { $_.Name -notmatch '^(Formatter|Disassembler)' -and !($_.Name -eq 'String.c' -and $_.DirectoryName -like '*zydis*') } |
    ForEach-Object { $_.FullName })
Push-Location $out
try {
    Run cl.exe /nologo /O2 /MT /EHsc /std:c++20 /W3 /DZYDIS_STATIC_BUILD /DZYCORE_STATIC_BUILD `
        "/I$ext\zydis\include" "/I$ext\zycore\include" "/I$ext\zydis\src" `
        (Join-Path $here 'dbt.cpp') @zsrc /Fe:dbt.exe /link /DYNAMICBASE:NO /FIXED
} finally { Pop-Location }
Write-Host "built: $out"
