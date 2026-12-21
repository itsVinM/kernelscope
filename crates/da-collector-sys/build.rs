use std::env;
use std::path::{Path, PathBuf};

fn main() {
    let manifest = PathBuf::from(env::var("CARGO_MANIFEST_DIR").unwrap());
    let root = manifest
        .parent()
        .and_then(Path::parent)
        .expect("crates/da-collector-sys lives two levels below the repo root")
        .to_path_buf();
    let include = root.join("c").join("include");
    let src = root.join("c").join("src");

    let sources = [
        "api.c",
        "queue.c",
        "proc_modules.c",
        "sysfs.c",
        "kmsg.c",
        "uevent.c",
        "udev.c",
        "bpf.c",
    ];

    let mut build = cc::Build::new();
    build
        .include(&include)
        .flag_if_supported("-std=c11")
        .flag_if_supported("-D_GNU_SOURCE")
        .flag_if_supported("-Wall")
        .flag_if_supported("-Wextra");
    for name in sources {
        let path = src.join(name);
        build.file(&path);
        println!("cargo:rerun-if-changed={}", path.display());
    }
    println!(
        "cargo:rerun-if-changed={}",
        include.join("da_collector.h").display()
    );
    println!(
        "cargo:rerun-if-changed={}",
        src.join("da_internal.h").display()
    );

    if env::var_os("CARGO_FEATURE_UDEV").is_some() {
        build.define("DA_WITH_UDEV", None);
        println!("cargo:rustc-link-lib=udev");
    }
    if env::var_os("CARGO_FEATURE_EBPF").is_some() {
        build.define("DA_WITH_EBPF", None);
        println!("cargo:rustc-link-lib=bpf");
        println!("cargo:rustc-link-lib=elf");
        println!("cargo:rustc-link-lib=z");
    }

    build.compile("da_collector");

    let bindings = bindgen::Builder::default()
        .header(include.join("da_collector.h").to_string_lossy())
        .allowlist_function("da_.*")
        .allowlist_type("da_.*")
        .allowlist_var("DA_.*")
        .layout_tests(true)
        .derive_default(true)
        .generate()
        .expect("failed to generate da_collector bindings");

    let out = PathBuf::from(env::var("OUT_DIR").unwrap());
    bindings
        .write_to_file(out.join("bindings.rs"))
        .expect("failed to write da_collector bindings");
}
