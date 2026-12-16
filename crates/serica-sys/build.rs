// SPDX-License-Identifier: GPL-3.0-or-later
// Builds the vendored Serica library and the C ABI shim.
use std::env;
use std::path::{Path, PathBuf};
use std::process::Command;

fn cmake_on_path() -> bool {
    Command::new("cmake")
        .arg("--version")
        .output()
        .map(|output| output.status.success())
        .unwrap_or(false)
}

fn find_cmake() -> Option<PathBuf> {
    if let Ok(explicit) = env::var("SERICA_CMAKE") {
        let path = PathBuf::from(explicit);
        if path.is_file() {
            return Some(path);
        }
    }
    if cmake_on_path() {
        return None; // let the cmake crate resolve it through PATH
    }
    let mut candidates = Vec::new();
    if let Ok(program_files) = env::var("ProgramFiles") {
        candidates.push(PathBuf::from(program_files).join("CMake/bin/cmake.exe"));
    }
    if let Ok(program_files) = env::var("ProgramFiles(x86)") {
        candidates.push(
            PathBuf::from(program_files)
                .join("Microsoft Visual Studio/2022/BuildTools/Common7/IDE/CommonExtensions/Microsoft/CMake/CMake/bin/cmake.exe"),
        );
    }
    if let Ok(program_files) = env::var("ProgramFiles") {
        for edition in ["Community", "Professional", "Enterprise", "BuildTools"] {
            candidates.push(
                PathBuf::from(&program_files)
                    .join("Microsoft Visual Studio/2022")
                    .join(edition)
                    .join("Common7/IDE/CommonExtensions/Microsoft/CMake/CMake/bin/cmake.exe"),
            );
        }
    }
    candidates.into_iter().find(|path| path.is_file())
}

fn emit_rerun_for_tree(root: &Path) {
    let Ok(entries) = std::fs::read_dir(root) else {
        return;
    };
    for entry in entries.flatten() {
        let path = entry.path();
        if path.is_dir() {
            emit_rerun_for_tree(&path);
        } else {
            println!("cargo:rerun-if-changed={}", path.display());
        }
    }
}

fn emit_link_search(prefix: &Path) {
    for directory in ["lib", "lib64"] {
        let path = prefix.join(directory);
        if path.is_dir() {
            println!("cargo:rustc-link-search=native={}", path.display());
        }
    }
}

fn find_android_ndk() -> Option<PathBuf> {
    for variable in ["ANDROID_NDK_HOME", "ANDROID_NDK_ROOT", "ANDROID_NDK"] {
        if let Ok(value) = env::var(variable) {
            let candidate = PathBuf::from(value);
            if candidate
                .join("build/cmake/android.toolchain.cmake")
                .is_file()
            {
                return Some(candidate);
            }
        }
    }
    let target = env::var("TARGET").ok()?;
    let upper = target.replace('-', "_").to_uppercase();
    let cxx = env::var(format!("CXX_{upper}")).ok()?;
    let mut path = PathBuf::from(cxx);
    while path.pop() {
        if path.join("build/cmake/android.toolchain.cmake").is_file() {
            return Some(path);
        }
    }
    None
}

fn android_abi(target_arch: &str) -> Option<&'static str> {
    match target_arch {
        "aarch64" => Some("arm64-v8a"),
        "arm" => Some("armeabi-v7a"),
        "x86_64" => Some("x86_64"),
        "x86" => Some("x86"),
        _ => None,
    }
}

fn main() {
    let manifest_dir = PathBuf::from(env::var("CARGO_MANIFEST_DIR").expect("CARGO_MANIFEST_DIR"));
    let serica_dir = manifest_dir.join("../../vendor/serica");
    if !serica_dir.join("CMakeLists.txt").is_file() {
        panic!("vendored Serica not found at {}", serica_dir.display());
    }

    println!("cargo:rerun-if-changed=include/serica_bridge.h");
    println!("cargo:rerun-if-changed=src/serica_bridge.cpp");
    println!(
        "cargo:rerun-if-changed={}",
        serica_dir.join("CMakeLists.txt").display()
    );
    emit_rerun_for_tree(&serica_dir.join("src"));
    emit_rerun_for_tree(&serica_dir.join("include"));
    emit_rerun_for_tree(&serica_dir.join("cmake"));
    println!("cargo:rerun-if-env-changed=SERICA_CMAKE");
    for variable in [
        "ANDROID_NDK_HOME",
        "ANDROID_NDK_ROOT",
        "ANDROID_NDK",
        "ANDROID_PLATFORM",
    ] {
        println!("cargo:rerun-if-env-changed={variable}");
    }

    if let Some(cmake) = find_cmake() {
        env::set_var("CMAKE", cmake);
    }

    // MSBuild on this host otherwise uses a TEMP directory that is not
    // writable by the build account. Keep compiler scratch files inside the
    // Cargo output tree.
    if let Ok(out_dir) = env::var("OUT_DIR") {
        let temp = PathBuf::from(out_dir).join("build-tmp");
        if std::fs::create_dir_all(&temp).is_ok() {
            env::set_var("TEMP", &temp);
            env::set_var("TMP", &temp);
        }
    }

    // Keep all C++ objects on one MSVC CRT/_ITERATOR_DEBUG_LEVEL. The bridge
    // is a C ABI; Rust's debug/release profile does not need a debug C++ CRT.
    let build_type = "Release";
    let target_os = env::var("CARGO_CFG_TARGET_OS").unwrap_or_default();
    let is_android = target_os == "android";

    // Serica 的 CMake 构建在桌面与 Android 上都产出静态库，C++17。
    // Keep GLES off for the sys crate: the Rust host owns the GPU backend;
    // Phase 1 uses the CPU compositor through the producer.
    let mut cmake = cmake::Config::new(&serica_dir);
    cmake
        .define("SERICA_GLES", "OFF")
        .define("CMAKE_BUILD_TYPE", build_type)
        .profile(build_type);
    if is_android {
        // Android 上 Serica 静态链入宿主 so；公共 C++ API 的所有权与异常
        // 只在同一个 so 内跨 bridge/Serica，不涉及跨库 C++ ABI。
        // C++ 运行时仍用 c++_shared（oboe/cpal 也依赖它）。
        let ndk = find_android_ndk().expect(
            "Android NDK not found: set ANDROID_NDK_HOME/ANDROID_NDK_ROOT or CXX_<target>",
        );
        let arch = env::var("CARGO_CFG_TARGET_ARCH").unwrap_or_default();
        let abi = android_abi(&arch).unwrap_or_else(|| panic!("unsupported Android arch: {arch}"));
        let platform = env::var("ANDROID_PLATFORM").unwrap_or_else(|_| "android-24".to_owned());
        cmake
            .define(
                "CMAKE_TOOLCHAIN_FILE",
                ndk.join("build/cmake/android.toolchain.cmake"),
            )
            .define("ANDROID_ABI", abi)
            .define("ANDROID_PLATFORM", platform)
            .define("ANDROID_STL", "c++_shared")
            .define("SERICA_ANDROID_SHARED", "OFF");
    }
    let destination = cmake.build();
    emit_link_search(&destination);

    let mut bridge = cc::Build::new();
    bridge
        .cpp(true)
        .std("c++17")
        .file("src/serica_bridge.cpp")
        .include("include")
        .include(serica_dir.join("include"))
        .debug(false)
        .define("NOMINMAX", None)
        .flag_if_supported("/utf-8")
        .flag_if_supported("/EHsc")
        .flag_if_supported("-fexceptions");
    bridge.compile("serica_bridge");

    if is_android {
        // Android 上 Serica 静态链入宿主 so，不再单独分发 libserica.so；
        // C++ 运行时仍由 libc++_shared.so 提供。
        println!("cargo:rustc-link-lib=static=serica");
        println!("cargo:rustc-link-lib=dylib=c++_shared");
    } else {
        // Emit after the shim so static link order is bridge -> Serica.
        println!("cargo:rustc-link-lib=static=serica");
        match target_os.as_str() {
            "linux" | "freebsd" => {
                println!("cargo:rustc-link-lib=dylib=stdc++");
            }
            "macos" | "ios" => {
                println!("cargo:rustc-link-lib=dylib=c++");
            }
            _ => {}
        }
    }
}
