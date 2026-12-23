//! Builds the dynarmic backend (C++, via CMake) when the `dynarmic` feature is on.
//! A2W_DYNARMIC_SRC: dynarmic checkout with its submodules; A2W_BOOST: Boost root (headers only).

fn main() {
    println!("cargo:rerun-if-changed=dynarmic/shim.cpp");
    println!("cargo:rerun-if-changed=dynarmic/CMakeLists.txt");
    // build.ps1 applies these to the dynarmic checkout; a new patch means rebuilding it.
    println!("cargo:rerun-if-changed=dynarmic/patches");
    println!("cargo:rerun-if-env-changed=A2W_DYNARMIC_SRC");
    println!("cargo:rerun-if-env-changed=A2W_BOOST");
    if std::env::var_os("CARGO_FEATURE_DYNARMIC").is_none() {
        return;
    }
    let src = std::env::var("A2W_DYNARMIC_SRC").unwrap_or_else(|_| "E:/DevTools/tools/src/dynarmic".into());
    let boost = std::env::var("A2W_BOOST").unwrap_or_else(|_| "E:/DevTools/tools/src/boost".into());
    let dst = cmake::Config::new("dynarmic")
        .generator("Ninja")
        .profile("Release")
        .define("A2W_DYNARMIC_SRC", src.replace('\\', "/"))
        .define("BOOST_ROOT", boost.replace('\\', "/"))
        .build();
    println!("cargo:rustc-link-search=native={}", dst.join("lib").display());
    for lib in ["a2w_dynarmic", "dynarmic", "mcl", "fmt", "Zydis", "Zycore"] {
        println!("cargo:rustc-link-lib=static={lib}");
    }
}
