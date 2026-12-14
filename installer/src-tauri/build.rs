fn main() {
    println!("cargo:rustc-check-cfg=cfg(renewos_included_package)");
    println!("cargo:rerun-if-env-changed=RENEWOS_PACKAGE_DIGEST");
    if std::env::var_os("RENEWOS_PACKAGE_DIGEST").is_some() {
        println!("cargo:rustc-cfg=renewos_included_package");
    }

    // Direct Cargo tests don't run Tauri's beforeBuildCommand.
    let catalog = "../../tools/theme_catalog.py";
    println!("cargo:rerun-if-changed={catalog}");
    println!("cargo:rerun-if-changed=../../showcase/themes/studio/catalog.js");
    let python = if cfg!(windows) { "python" } else { "python3" };
    let status = std::process::Command::new(python)
        .args([catalog, "--installer", "../src/lib/themeCatalog.json"])
        .status()
        .expect("Python 3 is required to prepare RenewOS themes");
    assert!(status.success(), "Could not prepare RenewOS themes");

    if std::env::var("CARGO_CFG_TARGET_OS").as_deref() == Ok("macos") {
        println!("cargo:rerun-if-changed=src/system_appearance.m");
        cc::Build::new()
            .file("src/system_appearance.m")
            .flag("-fobjc-arc")
            .compile("renewos_system_appearance");
        println!("cargo:rustc-link-lib=framework=AppKit");
        println!("cargo:rustc-link-lib=framework=Foundation");
        println!("cargo:rustc-link-lib=objc");
    }
    tauri_build::build()
}
