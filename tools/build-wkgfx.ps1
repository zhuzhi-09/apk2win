# Builds android-rootfs/system/lib64/libwkgfx.so (native/guest/wkgfx.c) with the NDK.
# run-apk.ps1 preloads it into every Android process (LD_PRELOAD).
$ErrorActionPreference = 'Stop'
$root = Split-Path -Parent $PSScriptRoot
. (Join-Path $PSScriptRoot 'env.ps1')
$bin = Join-Path $A2W.Llvm 'bin'
$cc = Join-Path $bin 'clang.exe'
$src = Join-Path $root 'native\guest\wkgfx.c'
$out = Join-Path $root 'android-rootfs\system\lib64\libwkgfx.so'
$flags = @('--target=aarch64-linux-android30', '-O2', '-fPIC', '-shared', '-Wall', '-Wextra',
    '-Wno-unused-parameter', '-fvisibility=hidden', '-Wl,-soname,libwkgfx.so', '-Wl,--hash-style=both')
& $cc @flags -o $out $src -ldl
if ($LASTEXITCODE -ne 0) { throw "clang failed ($LASTEXITCODE)" }
& (Join-Path $bin 'llvm-strip.exe') --strip-unneeded $out
Write-Host "libwkgfx.so -> $out ($((Get-Item $out).Length) bytes)"
