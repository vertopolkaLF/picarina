fn main() {
    println!("cargo:rerun-if-changed=shell.cpp");
    cc::Build::new()
        .cpp(true)
        .file("shell.cpp")
        .compile("shell");
    for lib in ["user32", "gdi32", "msimg32", "comctl32", "ole32", "uuid"] {
        println!("cargo:rustc-link-lib={lib}");
    }
}
