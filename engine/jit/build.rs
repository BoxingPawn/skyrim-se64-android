//! Build script: compiles our clean-room Clang -O2 NEON hot kernels (`nt_engfixes64.h`,
//! `nt_lz4zlib64.h`, `nt_mnfix64.h`) into `libse64jit_kernels.a` and links it into `libse64jit.so`.

use std::env;
use std::path::PathBuf;
use std::process::Command;

fn main() {
    let manifest_dir = PathBuf::from(env::var("CARGO_MANIFEST_DIR").unwrap());
    let engine_dir = manifest_dir
        .parent()
        .expect("engine/jit must live inside engine/")
        .to_path_buf();
    let out_dir = PathBuf::from(env::var("OUT_DIR").unwrap());
    let target = env::var("TARGET").unwrap();

    let nt_py = engine_dir.join("native_tier64.py");
    let gen_py = manifest_dir.join("gen_kernels.py");

    println!("cargo:rerun-if-changed={}", gen_py.display());
    println!("cargo:rerun-if-changed={}", nt_py.display());
    for hdr in [
        "runtime.h",
        "approx_zen4_table64.h",
        "nt_engfixes64.h",
        "nt_lz4zlib64.h",
        "nt_mnfix64.h",
    ] {
        println!("cargo:rerun-if-changed={}", engine_dir.join(hdr).display());
    }

    // 1. Generate hot_kernels_glue.c + hot_kernels_table.rs into OUT_DIR.
    let status = Command::new("python3")
        .arg("-B")
        .arg(&gen_py)
        .arg(&nt_py)
        .arg(&out_dir)
        .status()
        .expect("failed to execute python3 gen_kernels.py");
    assert!(status.success(), "gen_kernels.py failed");

    // 2. Compile hot_kernels_glue.c with the exact target C compiler (-O2 -fPIC).
    let (cc, ar, extra_flags): (String, String, Vec<&str>) = if target.contains("aarch64-linux-android") {
        let ndk_bin = env::var("ANDROID_NDK_BIN").unwrap_or_else(|_| {
            "/opt/android-ndk/toolchains/llvm/prebuilt/linux-x86_64/bin".to_string()
        });
        let cc = env::var("CARGO_TARGET_AARCH64_LINUX_ANDROID_LINKER")
            .unwrap_or_else(|_| format!("{ndk_bin}/aarch64-linux-android33-clang"));
        let ar = format!("{ndk_bin}/llvm-ar");
        (cc, ar, vec!["-march=armv8.2-a+rcpc"])
    } else {
        let cc = env::var("CC").unwrap_or_else(|_| "cc".to_string());
        let ar = env::var("AR").unwrap_or_else(|_| "ar".to_string());
        (cc, ar, vec![])
    };

    let c_src = out_dir.join("hot_kernels_glue.c");
    let obj = out_dir.join("hot_kernels_glue.o");
    let lib = out_dir.join("libse64jit_kernels.a");

    let mut cmd = Command::new(&cc);
    cmd.arg("-O2")
        .arg("-fPIC")
        .arg("-fno-fast-math")
        .arg("-ffp-contract=off")
        .arg("-Wno-unused-function")
        .arg(format!("-I{}", engine_dir.display()));
    for f in &extra_flags {
        cmd.arg(f);
    }
    cmd.arg("-c").arg(&c_src).arg("-o").arg(&obj);
    let st = cmd
        .status()
        .unwrap_or_else(|e| panic!("failed to run C compiler {cc}: {e}"));
    assert!(st.success(), "C compilation of hot_kernels_glue.c failed");

    let st_ar = Command::new(&ar)
        .arg("rcs")
        .arg(&lib)
        .arg(&obj)
        .status()
        .unwrap_or_else(|e| panic!("failed to run archiver {ar}: {e}"));
    assert!(st_ar.success(), "ar failed on hot_kernels_glue.o");

    println!("cargo:rustc-link-search=native={}", out_dir.display());
    println!("cargo:rustc-link-lib=static=se64jit_kernels");
}
