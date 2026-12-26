use picarina_updater::{sha256_digest, stage, win32};
use std::fs::{self, File};
use std::path::PathBuf;

fn run_verify() -> Result<(), Box<dyn std::error::Error>> {
    let args: Vec<String> = std::env::args().skip(1).collect();
    if args.len() != 2 {
        return Err("Usage: updater-verify <zip> <version>".into());
    }
    let id = win32::random_hex_128()?;
    let stage_dir: PathBuf = std::env::temp_dir().join(format!("Picarina-Verify-{id}"));
    fs::create_dir_all(&stage_dir)?;
    let res = (|| -> Result<(), Box<dyn std::error::Error>> {
        let mut zip = File::open(&args[0])?;
        let digest = sha256_digest(&mut zip)?;
        stage(&mut zip, &digest, &stage_dir, &args[1])?;
        println!("Release archive verified");
        Ok(())
    })();
    let _ = fs::remove_dir_all(&stage_dir);
    res
}

fn main() {
    if let Err(err) = run_verify() {
        eprintln!("{err}");
        std::process::exit(1);
    }
}
