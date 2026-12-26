use picarina_updater::{run, sha256_digest, ASSET_NAME, FILES};
use serde_json::json;
use std::fs::File;
use std::io::{self, Cursor, Write};
use zip::write::SimpleFileOptions;
use zip::ZipWriter;

fn build_mock_archive() -> io::Result<Vec<u8>> {
    let exe_path = std::env::current_exe()?;
    let root = exe_path
        .parent()
        .ok_or_else(|| io::Error::other("missing executable directory"))?;
    let mut cursor = Cursor::new(Vec::new());
    {
        let mut zip = ZipWriter::new(&mut cursor);
        let opts = SimpleFileOptions::default();
        for &name in FILES {
            zip.start_file(name, opts)
                .map_err(|e| io::Error::other(e.to_string()))?;
            if name.ends_with(".exe") {
                let mut src = File::open(root.join(name))?;
                io::copy(&mut src, &mut zip)?;
            } else {
                zip.write_all(b"1.1.0")?;
            }
        }
        zip.finish()
            .map_err(|e| io::Error::other(e.to_string()))?;
    }
    Ok(cursor.into_inner())
}

fn main() {
    let args: Vec<String> = std::env::args().skip(1).collect();
    let archive = match build_mock_archive() {
        Ok(bytes) => bytes,
        Err(_) => std::process::exit(1),
    };
    let digest = match sha256_digest(Cursor::new(&archive)) {
        Ok(d) => d,
        Err(_) => std::process::exit(1),
    };
    let release = json!({
        "tag_name": "v1.1.0",
        "draft": false,
        "prerelease": false,
        "assets": [{
            "name": ASSET_NAME,
            "digest": digest,
            "browser_download_url": format!("https://github.com/test/app/releases/download/v1.1.0/{ASSET_NAME}"),
        }]
    });
    let release_json = match serde_json::to_vec(&release) {
        Ok(b) => b,
        Err(_) => std::process::exit(1),
    };

    let code = run(&args, "test/app", "1.0.0", |url, dest, limit| {
        let data: &[u8] = if url.ends_with(".zip") {
            &archive
        } else {
            &release_json
        };
        if data.len() > limit {
            return Err(io::Error::new(io::ErrorKind::InvalidData, "limit exceeded"));
        }
        dest.write_all(data)
    });
    std::process::exit(code);
}
