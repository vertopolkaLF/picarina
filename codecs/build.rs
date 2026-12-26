fn main() {
    println!("cargo:rerun-if-changed=shell.cpp");
    println!("cargo:rerun-if-changed=desktop.cpp");
    cc::Build::new()
        .cpp(true)
        .file("shell.cpp")
        .file("desktop.cpp")
        .compile("shell");
    for lib in [
        "user32", "gdi32", "msimg32", "dwmapi", "iphlpapi", "propsys", "shell32", "comctl32",
        "ole32", "uuid",
    ] {
        println!("cargo:rustc-link-lib={lib}");
    }
}
