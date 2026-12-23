# Builds a2w_native.dll (the arm64 emulation layer) with cargo.
# The toolchains live outside PATH on this machine; their locations are in tools\paths.json.
#   .\native\build.ps1            release build
#   .\native\build.ps1 test       run the tests

$ErrorActionPreference = 'Stop'
. (Join-Path $PSScriptRoot '..\tools\env.ps1')

$tools = $A2W.Tools
$msvc = $A2W.Msvc
$kits = $A2W.WinSdk
$kitsVer = $A2W.WinSdkVersion
# The dynarmic JIT backend is built from source (git clone --recursive azahar-emu/dynarmic) and
# needs Boost headers. Build without it: .\native\build.ps1 --no-default-features
$env:A2W_DYNARMIC_SRC = $A2W.Dynarmic
$env:A2W_BOOST = $A2W.Boost

# Local patches to the dynarmic checkout (native\dynarmic\patches\*.patch), applied once.
if (Test-Path "$env:A2W_DYNARMIC_SRC\.git") {
    foreach ($p in Get-ChildItem (Join-Path $PSScriptRoot 'dynarmic\patches') -Filter *.patch -ErrorAction SilentlyContinue) {
        git -C $env:A2W_DYNARMIC_SRC apply --reverse --check $p.FullName 2>$null
        if ($LASTEXITCODE -ne 0) {
            git -C $env:A2W_DYNARMIC_SRC apply $p.FullName
            if ($LASTEXITCODE -ne 0) { throw "dynarmic patch $($p.Name) does not apply" }
            Write-Host "applied dynarmic patch $($p.Name)"
        }
    }
}

$env:RUSTUP_HOME = "$tools\rustup"
$env:CARGO_HOME = "$tools\cargo"
$llvm = $A2W.Llvm
# unicorn-engine-sys (only with --features unicorn) runs bindgen, which needs libclang: the NDK ships one.
$env:LIBCLANG_PATH = "$llvm\bin"
$clangVer = (Get-ChildItem "$llvm\lib\clang" | Select-Object -First 1).Name
$env:BINDGEN_EXTRA_CLANG_ARGS = "--target=x86_64-pc-windows-msvc -resource-dir " + ("$llvm\lib\clang\$clangVer" -replace '\\', '/')
# A vcvars-style environment for libclang, cl.exe and link.exe.
$env:INCLUDE = "$msvc\include;$kits\Include\$kitsVer\ucrt;$kits\Include\$kitsVer\shared;$kits\Include\$kitsVer\um"
$env:LIB = "$msvc\lib\x64;$kits\Lib\$kitsVer\ucrt\x64;$kits\Lib\$kitsVer\um\x64"
$ninja = "$msvc\..\..\..\..\Common7\IDE\CommonExtensions\Microsoft\CMake\Ninja"  # ships with VS Build Tools
$toolchainBin = "$tools\rustup\toolchains\stable-x86_64-pc-windows-msvc\bin"
$cargoBin = if (Test-Path $toolchainBin) { "$toolchainBin;$tools\cargo\bin" } else { "$tools\cargo\bin" }
$env:PATH = "$cargoBin;$tools\cmake\bin;$msvc\bin\HostX64\x64;$kits\bin\$kitsVer\x64;$ninja;$env:PATH"
if (-not $env:CARGO_BUILD_JOBS) { $env:CARGO_BUILD_JOBS = '3' }

Push-Location $PSScriptRoot
# cargo reports progress on stderr; with 'Stop' Windows PowerShell would treat that as a failure.
$ErrorActionPreference = 'Continue'
try {
    if ($args.Count -gt 0 -and $args[0] -eq 'test') {
        cargo test --release @($args | Select-Object -Skip 1)
    } else {
        cargo build --release @args
    }
    if ($LASTEXITCODE -ne 0) { exit $LASTEXITCODE }
} finally {
    Pop-Location
}
