use std::env;
use std::fs;
use std::path::Path;

fn extract_const(source: &str, name: &str) -> Option<String> {
    let marker = format!("pub const {name}: str = \"");
    let start = source.find(&marker)? + marker.len();
    let rest = &source[start..];
    let end = rest.find('"')?;
    Some(rest[..end].to_string())
}

fn main() {
    println!("cargo:rerun-if-env-changed=PICARINA_RELEASE_REPO");
    println!("cargo:rerun-if-env-changed=PICARINA_APP_VERSION");
    println!("cargo:rerun-if-changed=updater.manifest");

    let manifest_dir = env::var("CARGO_MANIFEST_DIR").expect("CARGO_MANIFEST_DIR");
    let manifest_path = Path::new(&manifest_dir).join("updater.manifest");
    println!("cargo:rustc-link-arg=/MANIFEST:EMBED");
    println!(
        "cargo:rustc-link-arg=/MANIFESTINPUT:{}",
        manifest_path.display()
    );

    let release_blood = Path::new(&manifest_dir).join("../../src/release.blood");
    if release_blood.exists() {
        println!("cargo:rerun-if-changed={}", release_blood.display());
    }

    let source = fs::read_to_string(&release_blood).unwrap_or_default();

    let repo = match env::var("PICARINA_RELEASE_REPO") {
        Ok(val) => val,
        Err(_) => extract_const(&source, "RELEASE_REPO").unwrap_or_default(),
    };
    let version = match env::var("PICARINA_APP_VERSION") {
        Ok(val) => val,
        Err(_) => extract_const(&source, "APP_VERSION").unwrap_or_else(|| "0.0.0".to_string()),
    };

    println!("cargo:rustc-env=PICARINA_BUILD_REPO={repo}");
    println!("cargo:rustc-env=PICARINA_BUILD_VERSION={version}");
}
