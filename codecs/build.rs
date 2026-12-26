fn main() {
    println!("cargo:rerun-if-changed=shell.cpp");
    println!("cargo:rerun-if-changed=desktop.cpp");
    cc::Build::new()
        .cpp(true)
        .file("shell.cpp")
        .file("desktop.cpp")
        .compile("shell");
    println!("cargo:rerun-if-changed=vendor/clot");
    cc::Build::new()
        .file("vendor/clot/clot.c")
        .std("c17")
        .define("WIN32_LEAN_AND_MEAN", None)
        .define("NOMINMAX", None)
        .define("UNICODE", None)
        .define("_UNICODE", None)
        .define("COBJMACROS", None)
        .compile("clot");
    for lib in [
        "mfplat",
        "mfreadwrite",
        "mfuuid",
        "runtimeobject",
        "d3d11",
        "dxguid",
        "user32",
        "gdi32",
        "msimg32",
        "dwmapi",
        "iphlpapi",
        "propsys",
        "shell32",
        "comctl32",
        "ole32",
        "uuid",
    ] {
        println!("cargo:rustc-link-lib={lib}");
    }
}
