use picarina_updater::{default_download, run, BUILD_REPO, BUILD_VERSION};

fn main() {
    let args: Vec<String> = std::env::args().skip(1).collect();
    let code = run(&args, BUILD_REPO, BUILD_VERSION, default_download);
    std::process::exit(code);
}
