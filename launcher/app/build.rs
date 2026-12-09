//! Puts the Windows resources into MTF Recomp.exe: the project's icon and manifest (the brand's, the game's own) and
//! the version, from launcher.rc, compiled by the llvm-mingw toolchain's llvm-windres and linked into the launcher
//! program only. tools/build/build.py names both through the environment:
//!
//! - `MTF_WINDRES`: the llvm-windres beside the toolchain's clang (`MTF_CLANG`);
//! - `MTF_BRAND_DIR`: build/brand, made by tools/brand/make_icon.py.
//!
//! Without them (`cargo test`, `cargo clippy`, a bare `cargo build`) the program has no icon, manifest or version
//! and works the same. With them, a resource that does not compile fails the build.
//! doc: docs/dev/reference/launcher.md#building

use std::env;
use std::path::PathBuf;
use std::process::Command;

fn main() {
    println!("cargo:rerun-if-changed=launcher.rc");
    println!("cargo:rerun-if-env-changed=MTF_WINDRES");
    println!("cargo:rerun-if-env-changed=MTF_BRAND_DIR");
    let windows = env::var("CARGO_CFG_TARGET_OS").is_ok_and(|os| os == "windows");
    let (Some(windres), Some(brand), Some(out)) =
        (env::var_os("MTF_WINDRES"), env::var_os("MTF_BRAND_DIR"), env::var_os("OUT_DIR"))
    else {
        return;
    };
    if !windows {
        return;
    }
    let (brand, out) = (PathBuf::from(brand), PathBuf::from(out));
    for f in ["mtf-recomp.rc", "mtf-recomp.ico", "mtf-recomp.manifest"] {
        println!("cargo:rerun-if-changed={}", brand.join(f).display());
    }
    let part = |name: &str| env::var(name).unwrap_or_else(|_| "0".into());
    let header = format!(
        "#define MTF_V0 {}\n#define MTF_V1 {}\n#define MTF_V2 {}\n#define MTF_VTEXT \"{}\"\n",
        part("CARGO_PKG_VERSION_MAJOR"),
        part("CARGO_PKG_VERSION_MINOR"),
        part("CARGO_PKG_VERSION_PATCH"),
        part("CARGO_PKG_VERSION")
    );
    let object = out.join("launcher-res.o");
    let made = std::fs::write(out.join("launcher_version.h"), header).is_ok()
        && Command::new(&windres)
            .arg("--target=x86_64-w64-mingw32")
            .arg("-I")
            .arg(&brand)
            .arg("-I")
            .arg(&out)
            .arg("-i")
            .arg("launcher.rc")
            .arg("-o")
            .arg(&object)
            .status()
            .is_ok_and(|s| s.success());
    if !made {
        eprintln!(
            "launcher.rc did not compile with {} (brand folder {})",
            PathBuf::from(windres).display(),
            brand.display()
        );
        std::process::exit(1);
    }
    println!("cargo:rustc-link-arg-bin=mtf-launcher={}", object.display());
}
