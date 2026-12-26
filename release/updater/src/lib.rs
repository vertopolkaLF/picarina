#[path = "../../../locales/localized.rs"]
pub mod localized;

pub fn ui_lang() -> localized::UiLang {
    match std::env::var("PICARINA_UI_LANGUAGE").as_deref() {
        Ok("ru") => localized::UiLang::Ru,
        Ok("en") => localized::UiLang::En,
        _ => {
            // Standalone launch without a parent process to supply the preference.
            let config = std::env::var_os("APPDATA")
                .map(|base| PathBuf::from(base).join(r"Picarina\config.json"))
                .and_then(|path| fs::read(path).ok())
                .and_then(|bytes| serde_json::from_slice::<Value>(&bytes).ok());
            match config.as_ref().and_then(|v| v["language"].as_str()) {
                Some("ru") => localized::UiLang::Ru,
                Some("auto") => {
                    #[link(name = "kernel32")]
                    extern "system" { fn GetUserDefaultUILanguage() -> u16; }
                    // SAFETY: this Windows API takes no arguments or pointers.
                    if unsafe { GetUserDefaultUILanguage() } & 0x3ff == 0x19 {
                        localized::UiLang::Ru
                    } else {
                        localized::UiLang::En
                    }
                }
                _ => localized::UiLang::En,
            }
        }
    }
}

pub mod win32;

use serde_json::Value;
use sha2::{Digest, Sha256};
use std::fs::{self, OpenOptions};
use std::io::{self, Read, Seek, SeekFrom, Write};
use std::os::windows::process::CommandExt;
use std::path::{Path, PathBuf};
use std::process::{Command, Stdio};
use win32::{ProcessHandle, RegKey};
use zip::ZipArchive;

pub const ASSET_NAME: &str = "Picarina-portable.zip";
pub const UNINSTALL_KEY: &str = r"Software\Microsoft\Windows\CurrentVersion\Uninstall\Picarina_is1";
pub const LINK_COMMAND_KEY: &str = r"Software\Classes\picarina\shell\open\command";
pub const LIMIT: usize = 256 * 1024 * 1024;
pub const JSON_LIMIT: usize = 2 * 1024 * 1024;

pub const FILES: &[&str] = &[
    "picarina.exe",
    "Picarina.Update.exe",
    "picarina_codecs.dll",
    "Codecs-LICENSES.txt",
    "release.txt",
    "assets/fonts/GoogleSans-Regular.ttf",
    "assets/fonts/GoogleSans-Medium.ttf",
    "assets/fonts/GoogleSans-SemiBold.ttf",
    "assets/fonts/GoogleSans-Bold.ttf",
    "assets/fonts/GoogleSans-OFL.txt",
];

// Files shipped by older releases that must be removed on upgrade and restored on rollback.
pub const RETIRED_FILES: &[&str] = &["Picarina.Studio.exe"];

pub const BUILD_REPO: &str = env!("PICARINA_BUILD_REPO");
pub const BUILD_VERSION: &str = env!("PICARINA_BUILD_VERSION");

#[derive(Debug, Clone, PartialEq, Eq)]
pub struct Asset {
    pub name: String,
    pub digest: String,
    pub browser_download_url: String,
}

#[derive(Debug, Clone, PartialEq, Eq)]
pub struct Release {
    pub tag_name: String,
    pub draft: bool,
    pub prerelease: bool,
    pub assets: Vec<Asset>,
}

fn invalid_data(msg: &str) -> io::Error {
    io::Error::new(io::ErrorKind::InvalidData, msg)
}

fn require(ok: bool, msg: &str) -> io::Result<()> {
    if ok {
        Ok(())
    } else {
        Err(invalid_data(msg))
    }
}

pub fn parse_semver(s: &str) -> Option<(u32, u32, u32)> {
    let mut parts = s.split('.');
    let a = parse_semver_part(parts.next()?)?;
    let b = parse_semver_part(parts.next()?)?;
    let c = parse_semver_part(parts.next()?)?;
    if parts.next().is_some() {
        return None;
    }
    Some((a, b, c))
}

fn parse_semver_part(part: &str) -> Option<u32> {
    if part.is_empty() || part.len() > 5 {
        return None;
    }
    if part.len() > 1 && part.starts_with('0') {
        return None;
    }
    if !part.bytes().all(|b| b.is_ascii_digit()) {
        return None;
    }
    part.parse().ok()
}

pub fn is_valid_repo(repo: &str) -> bool {
    let Some((owner, name)) = repo.split_once('/') else {
        return false;
    };
    if owner.is_empty() || name.is_empty() || name.contains('/') {
        return false;
    }
    owner
        .bytes()
        .all(|b| b.is_ascii_alphanumeric() || b == b'-')
        && name
            .bytes()
            .all(|b| b.is_ascii_alphanumeric() || b == b'_' || b == b'.' || b == b'-')
}

pub fn is_valid_digest(digest: &str) -> bool {
    let Some(hex) = digest.strip_prefix("sha256:") else {
        return false;
    };
    hex.len() == 64 && hex.bytes().all(|b| matches!(b, b'0'..=b'9' | b'a'..=b'f'))
}

pub fn parse_release_json(bytes: &[u8]) -> io::Result<Release> {
    let v: Value = serde_json::from_slice(bytes).map_err(|_| invalid_data("invalid json"))?;
    let obj = v.as_object().ok_or_else(|| invalid_data("release not object"))?;
    let tag_name = obj
        .get("tag_name")
        .and_then(Value::as_str)
        .ok_or_else(|| invalid_data("missing tag_name"))?
        .to_string();
    let draft = match obj.get("draft") {
        None | Some(Value::Null) => false,
        Some(Value::Bool(b)) => *b,
        _ => return Err(invalid_data("invalid draft flag")),
    };
    let prerelease = match obj.get("prerelease") {
        None | Some(Value::Null) => false,
        Some(Value::Bool(b)) => *b,
        _ => return Err(invalid_data("invalid prerelease flag")),
    };
    let assets_val = obj
        .get("assets")
        .and_then(Value::as_array)
        .ok_or_else(|| invalid_data("missing assets"))?;
    let mut assets = Vec::with_capacity(assets_val.len());
    for item in assets_val {
        let a = item.as_object().ok_or_else(|| invalid_data("asset not object"))?;
        let name = a
            .get("name")
            .and_then(Value::as_str)
            .unwrap_or_default()
            .to_string();
        let digest = a
            .get("digest")
            .and_then(Value::as_str)
            .unwrap_or_default()
            .to_string();
        let browser_download_url = a
            .get("browser_download_url")
            .and_then(Value::as_str)
            .unwrap_or_default()
            .to_string();
        assets.push(Asset {
            name,
            digest,
            browser_download_url,
        });
    }
    Ok(Release {
        tag_name,
        draft,
        prerelease,
        assets,
    })
}

pub fn select<'a>(release: &'a Release, repo: &str, current: &str) -> io::Result<Option<&'a Asset>> {
    require(!release.draft && !release.prerelease, "draft or prerelease")?;
    let tag_ver = release
        .tag_name
        .strip_prefix('v')
        .and_then(parse_semver)
        .ok_or_else(|| invalid_data("invalid tag_name"))?;
    let cur_ver = parse_semver(current).ok_or_else(|| invalid_data("invalid current version"))?;
    if tag_ver <= cur_ver {
        return Ok(None);
    }
    let mut matched: Option<&Asset> = None;
    for asset in &release.assets {
        if asset.name == ASSET_NAME {
            if matched.is_some() {
                return Err(invalid_data("duplicate release asset"));
            }
            matched = Some(asset);
        }
    }
    let asset = matched.ok_or_else(|| invalid_data("missing release asset"))?;
    let expected_url = format!(
        "https://github.com/{repo}/releases/download/{}/{ASSET_NAME}",
        release.tag_name
    );
    require(
        asset.browser_download_url == expected_url && is_valid_digest(&asset.digest),
        "invalid asset metadata",
    )?;
    Ok(Some(asset))
}

pub fn sha256_digest<R: Read + Seek>(mut reader: R) -> io::Result<String> {
    reader.seek(SeekFrom::Start(0))?;
    let mut hasher = Sha256::new();
    let mut buf = [0u8; 65536];
    loop {
        let n = reader.read(&mut buf)?;
        if n == 0 {
            break;
        }
        hasher.update(&buf[..n]);
    }
    let hash = hasher.finalize();
    let mut out = String::with_capacity(7 + 64);
    out.push_str("sha256:");
    for b in hash {
        use std::fmt::Write as _;
        let _ = write!(&mut out, "{b:02x}");
    }
    Ok(out)
}

pub fn stage<R: Read + Seek>(
    mut zip_stream: R,
    digest: &str,
    dir: &Path,
    version: &str,
) -> io::Result<()> {
    require(is_valid_digest(digest), "invalid digest format")?;
    let actual = sha256_digest(&mut zip_stream)?;
    require(actual == digest, "sha256 mismatch")?;
    zip_stream.seek(SeekFrom::Start(0))?;

    let mut archive = ZipArchive::new(zip_stream).map_err(|_| invalid_data("invalid zip"))?;
    require(archive.len() == FILES.len(), "unexpected archive entry count")?;

    let mut declared_total: u64 = 0;
    for i in 0..archive.len() {
        let entry = archive
            .by_index_raw(i)
            .map_err(|_| invalid_data("zip entry unreadable"))?;
        declared_total = declared_total
            .checked_add(entry.size())
            .ok_or_else(|| invalid_data("zip size overflow"))?;
        require(declared_total <= LIMIT as u64, "zip uncompressed limit exceeded")?;
    }

    let mut seen = [false; FILES.len()];
    let mut remaining_budget = LIMIT as u64;
    let mut copy_buf = vec![0u8; 65536];

    for i in 0..archive.len() {
        let mut entry = archive
            .by_index(i)
            .map_err(|_| invalid_data("zip entry failed"))?;
        require(!entry.is_dir() && !entry.is_symlink(), "invalid zip entry type")?;
        let name = entry.name().to_string();
        let idx = FILES
            .iter()
            .position(|&expected| expected == name)
            .ok_or_else(|| invalid_data("unexpected zip entry"))?;
        require(!seen[idx], "duplicate zip entry")?;
        seen[idx] = true;

        let declared = entry.size();
        require(declared > 0, "empty zip entry")?;

        let target = join_rel(dir, FILES[idx]);
        if let Some(parent) = target.parent() {
            fs::create_dir_all(parent)?;
        }
        let mut output = OpenOptions::new()
            .write(true)
            .create_new(true)
            .open(&target)?;

        let mut written: u64 = 0;
        loop {
            let n = entry.read(&mut copy_buf)?;
            if n == 0 {
                break;
            }
            let n64 = n as u64;
            if n64 > remaining_budget {
                return Err(invalid_data("decompressed size exceeded limit"));
            }
            remaining_budget -= n64;
            written += n64;
            if written > declared {
                return Err(invalid_data("entry exceeded declared size"));
            }
            output.write_all(&copy_buf[..n])?;
        }
        require(written > 0 && written == declared, "entry size mismatch")?;
    }

    require(seen.iter().all(|&s| s), "missing required file in zip")?;

    let release_txt = fs::read_to_string(dir.join("release.txt"))?;
    require(release_txt.trim() == version, "release.txt version mismatch")?;
    Ok(())
}

fn join_rel(base: &Path, rel: &str) -> PathBuf {
    let mut out = base.to_path_buf();
    for segment in rel.split('/') {
        out.push(segment);
    }
    out
}

pub fn installed(root: &Path, key: &str) -> Option<RegKey> {
    let info = RegKey::open_hkcu(key, false).ok()??;
    let path = info.get_string(Some("InstallLocation")).ok()??;
    if path.is_empty() {
        return None;
    }
    if !win32::paths_equal_ignore_case(Path::new(&path), root).unwrap_or(false) {
        return None;
    }
    drop(info);
    RegKey::open_hkcu(key, true).ok()?
}

fn format_link_command(root: &Path, exe_name: &str) -> io::Result<String> {
    let full = win32::full_path(root)?;
    let trimmed = full.to_string_lossy();
    let trimmed = trimmed.trim_end_matches('\\');
    Ok(format!("\"{trimmed}\\{exe_name}\" --link \"%1\""))
}

// Stage and backups are on the same volume as the destination. Roll back in reverse order.
pub fn apply<F>(
    root: &Path,
    stage_dir: &Path,
    version: &str,
    installed_key: Option<&RegKey>,
    restart: F,
) -> io::Result<()>
where
    F: FnOnce() -> io::Result<()>,
{
    apply_with_link_key(root, stage_dir, version, installed_key, Some(LINK_COMMAND_KEY), restart)
}

pub fn apply_with_link_key<F>(
    root: &Path,
    stage_dir: &Path,
    version: &str,
    installed_key: Option<&RegKey>,
    link_key_path: Option<&str>,
    restart: F,
) -> io::Result<()>
where
    F: FnOnce() -> io::Result<()>,
{
    let backup = stage_dir.join("previous");
    let old_version = match installed_key {
        Some(key) => key.get_string(Some("DisplayVersion")).ok().flatten(),
        None => None,
    };

    let mut done = 0usize;
    let mut retired_done: Vec<&str> = Vec::new();
    let mut link_rollback: Option<(RegKey, String)> = None;
    let mut version_written = false;

    let result: io::Result<()> = (|| {
        for &name in FILES {
            let dest = join_rel(root, name);
            let source = join_rel(stage_dir, name);
            let saved = join_rel(&backup, name);
            if let Some(parent) = saved.parent() {
                fs::create_dir_all(parent)?;
            }
            if let Some(parent) = dest.parent() {
                fs::create_dir_all(parent)?;
            }
            if dest.exists() {
                win32::replace_file(&dest, &source, Some(&saved))?;
            } else {
                fs::rename(&source, &dest)?;
            }
            done += 1;
        }

        for &name in RETIRED_FILES {
            let dest = join_rel(root, name);
            if win32::is_regular_file(&dest) {
                let saved = join_rel(&backup, name);
                if let Some(parent) = saved.parent() {
                    fs::create_dir_all(parent)?;
                }
                win32::move_file_replace(&dest, &saved)?;
                retired_done.push(name);
            }
        }

        if let Some(link_path) = link_key_path {
            if let Ok(Some(link_key)) = RegKey::open_hkcu(link_path, false) {
                if let Ok(Some(current_cmd)) = link_key.get_string(None) {
                    let old_studio_cmd = format_link_command(root, "Picarina.Studio.exe")?;
                    if win32::equals_ignore_case_str(&current_cmd, &old_studio_cmd) {
                        drop(link_key);
                        if let Ok(Some(writable_key)) = RegKey::open_hkcu(link_path, true) {
                            let new_cmd = format_link_command(root, "picarina.exe")?;
                            writable_key.set_string(None, &new_cmd)?;
                            link_rollback = Some((writable_key, current_cmd));
                        }
                    }
                }
            }
        }

        if let Some(key) = installed_key {
            key.set_string(Some("DisplayVersion"), version)?;
            version_written = true;
        }

        restart()?;
        Ok(())
    })();

    if let Err(err) = result {
        if let Some((link_key, prev_cmd)) = link_rollback {
            let _ = link_key.set_string(None, &prev_cmd);
        }
        if version_written {
            if let Some(key) = installed_key {
                match &old_version {
                    Some(old) => {
                        let _ = key.set_string(Some("DisplayVersion"), old);
                    }
                    None => {
                        let _ = key.delete_value("DisplayVersion");
                    }
                }
            }
        }
        for &name in retired_done.iter().rev() {
            let dest = join_rel(root, name);
            let saved = join_rel(&backup, name);
            if saved.exists() {
                let _ = win32::move_file_replace(&saved, &dest);
            }
        }
        while done > 0 {
            done -= 1;
            let name = FILES[done];
            let dest = join_rel(root, name);
            let saved = join_rel(&backup, name);
            if saved.exists() {
                if dest.exists() {
                    let _ = win32::replace_file(&dest, &saved, None);
                } else {
                    let _ = win32::move_file_replace(&saved, &dest);
                }
            } else {
                let _ = fs::remove_file(&dest);
            }
        }
        return Err(err);
    }

    Ok(())
}

fn signal_stdout(value: &str) -> io::Result<()> {
    let mut out = io::stdout().lock();
    out.write_all(value.as_bytes())?;
    out.flush()
}

fn spawn_picarina(exe: &Path, root: &Path, args: &[&str]) -> io::Result<()> {
    Command::new(exe)
        .args(args)
        .current_dir(root)
        .stdin(Stdio::null())
        .stdout(Stdio::null())
        .stderr(Stdio::null())
        .creation_flags(win32::CREATE_NO_WINDOW)
        .spawn()
        .map(|_| ())
}

pub fn default_download(url: &str, dest: &mut dyn Write, limit: usize) -> io::Result<()> {
    let agent = format!("Picarina/{BUILD_VERSION}");
    win32::download_https(url, &agent, dest, limit)
}

fn latest_release<D>(repo: &str, download: &mut D) -> io::Result<Option<Release>>
where
    D: FnMut(&str, &mut dyn Write, usize) -> io::Result<()>,
{
    let base = format!("https://api.github.com/repos/{repo}/releases");
    let mut bytes = Vec::new();
    match download(&format!("{base}/latest"), &mut bytes, JSON_LIMIT) {
        Ok(()) => {
            require(bytes.len() <= JSON_LIMIT, "release json too large")?;
            parse_release_json(&bytes).map(Some)
        }
        Err(err) if err.kind() == io::ErrorKind::NotFound => {
            // GitHub also returns 404 for an inaccessible repository. Confirm that
            // the public release list is reachable before reporting no updates.
            bytes.clear();
            download(&format!("{base}?per_page=1"), &mut bytes, JSON_LIMIT)?;
            require(bytes.len() <= JSON_LIMIT, "release list too large")?;
            let list: Vec<Value> = serde_json::from_slice(&bytes)
                .map_err(|_| invalid_data("invalid release list"))?;
            if list.is_empty() {
                Ok(None)
            } else {
                Err(err)
            }
        }
        Err(err) => Err(err),
    }
}

pub fn run<D>(args: &[String], repo: &str, current: &str, mut download: D) -> i32
where
    D: FnMut(&str, &mut dyn Write, usize) -> io::Result<()>,
{
    let exe_path = match std::env::current_exe() {
        Ok(p) => p,
        Err(_) => return 1,
    };
    let root = match exe_path.parent() {
        Some(p) => p.to_path_buf(),
        None => return 1,
    };
    let mut stage_dir: Option<PathBuf> = None;
    let mut committing = false;

    let res: io::Result<()> = (|| {
        require(
            args.len() == 3 && args[2] == current && (args[0] == "install" || args[0] == "check"),
            "invalid arguments",
        )?;
        require(is_valid_repo(repo), "invalid repository")?;

        let pid: u32 = args[1]
            .parse()
            .map_err(|_| invalid_data("invalid parent pid"))?;
        let parent = ProcessHandle::open(pid)?;
        let parent_exe = parent.image_path()?;
        let expected_exe = root.join("picarina.exe");
        require(
            win32::paths_equal_ignore_case(&expected_exe, &parent_exe)?,
            "unexpected parent executable",
        )?;

        let Some(release) = latest_release(repo, &mut download)? else {
            return Ok(());
        };

        let Some(asset) = select(&release, repo, current)? else {
            return Ok(());
        };
        let version = release
            .tag_name
            .strip_prefix('v')
            .ok_or_else(|| invalid_data("missing v prefix"))?;

        if args[0] == "check" {
            signal_stdout(version)?;
            return Ok(());
        }

        let id = win32::random_hex_128()?;
        let dir = root.join(format!(".update-{id}"));
        fs::create_dir(&dir)?;
        stage_dir = Some(dir.clone());

        {
            let mut zip_file = OpenOptions::new()
                .read(true)
                .write(true)
                .create_new(true)
                .open(dir.join("release.zip"))?;
            download(&asset.browser_download_url, &mut zip_file, LIMIT)?;
            let meta_len = zip_file.metadata()?.len();
            require(meta_len <= LIMIT as u64, "archive exceeded limit")?;
            stage(&mut zip_file, &asset.digest, &dir, version)?;
        }

        for rel in ["assets", "assets/fonts"] {
            let path = join_rel(&root, rel);
            if path.exists() {
                require(!win32::is_reparse_point(&path), "reparse point rejected")?;
            }
        }

        let installed_key = installed(&root, UNINSTALL_KEY);
        signal_stdout("R")?;

        let mut answer = [0u8; 1];
        if io::stdin().lock().read_exact(&mut answer).is_err() {
            return Err(invalid_data("no handoff byte"));
        }
        if answer[0] != b'V' && answer[0] != b'B' {
            return Err(invalid_data("invalid handoff byte"));
        }

        require(parent.wait_for_exit(120_000), "parent exit timed out")?;
        committing = true;

        let launch_flags: &[&str] = if answer[0] == b'V' {
            &[]
        } else {
            &["--background"]
        };

        let apply_res = apply(&root, &dir, version, installed_key.as_ref(), || {
            spawn_picarina(&parent_exe, &root, launch_flags)
        });
        match apply_res {
            Ok(()) => {
                committing = false;
                Ok(())
            }
            Err(err) => {
                let _ = spawn_picarina(&parent_exe, &root, &["--update-failed", "--background"]);
                Err(err)
            }
        }
    })();

    if !committing {
        if let Some(dir) = stage_dir {
            if dir.exists() {
                let _ = fs::remove_dir_all(&dir);
            }
        }
    }

    if res.is_ok() {
        0
    } else {
        1
    }
}

#[cfg(test)]
mod tests {
    use super::*;
    use std::io::Cursor;
    use zip::write::SimpleFileOptions;
    use zip::ZipWriter;

    #[test]
    fn empty_repository_is_not_an_update_failure() {
        let mut calls = Vec::new();
        let release = latest_release("test/app", &mut |url, out, _| {
            calls.push(url.to_owned());
            if url.ends_with("/latest") {
                return Err(io::ErrorKind::NotFound.into());
            }
            out.write_all(b"[]")
        }).unwrap();
        assert_eq!(release, None);
        assert_eq!(calls, [
            "https://api.github.com/repos/test/app/releases/latest",
            "https://api.github.com/repos/test/app/releases?per_page=1",
        ]);
    }

    #[test]
    fn missing_repo_bad_feed_and_network_errors_are_still_failures() {
        for kind in [io::ErrorKind::NotFound, io::ErrorKind::TimedOut] {
            let mut calls = 0;
            let err = latest_release("test/app", &mut |_, _, _| {
                calls += 1;
                Err(kind.into())
            }).unwrap_err();
            assert_eq!(err.kind(), kind);
            assert_eq!(calls, if kind == io::ErrorKind::NotFound { 2 } else { 1 });
        }
        for body in ["{}", "invalid", "[{}]"] {
            assert!(latest_release("test/app", &mut |url, out, _| {
                if url.ends_with("/latest") {
                    return Err(io::ErrorKind::NotFound.into());
                }
                out.write_all(body.as_bytes())
            }).is_err());
        }
    }

    fn make_zip(version: &str, extra_entry: Option<&str>, skip_file: Option<&str>) -> Cursor<Vec<u8>> {
        let mut cursor = Cursor::new(Vec::new());
        {
            let mut zip = ZipWriter::new(&mut cursor);
            let opts = SimpleFileOptions::default();
            for &name in FILES {
                if skip_file == Some(name) {
                    continue;
                }
                zip.start_file(name, opts).unwrap();
                if name == "release.txt" {
                    zip.write_all(version.as_bytes()).unwrap();
                } else {
                    zip.write_all(b"new").unwrap();
                }
            }
            if let Some(extra) = extra_entry {
                zip.start_file(extra, opts).unwrap();
                zip.write_all(b"bad").unwrap();
            }
            zip.finish().unwrap();
        }
        cursor.set_position(0);
        cursor
    }

    fn temp_dir(prefix: &str) -> PathBuf {
        let id = win32::random_hex_128().unwrap();
        let dir = std::env::temp_dir().join(format!("Picarina-{prefix}-{id}"));
        fs::create_dir_all(&dir).unwrap();
        dir
    }

    #[test]
    fn select_validates_versions_and_security() {
        let asset = Asset {
            name: ASSET_NAME.to_string(),
            digest: format!("sha256:{}", "0".repeat(64)),
            browser_download_url: format!(
                "https://github.com/test/app/releases/download/v1.10.0/{ASSET_NAME}"
            ),
        };
        let mut release = Release {
            tag_name: "v1.10.0".to_string(),
            draft: false,
            prerelease: false,
            assets: vec![
                Asset {
                    name: "setup.exe".to_string(),
                    digest: String::new(),
                    browser_download_url: String::new(),
                },
                asset.clone(),
            ],
        };

        assert_eq!(select(&release, "test/app", "1.9.9").unwrap(), Some(&asset));
        assert_eq!(select(&release, "test/app", "1.10.0").unwrap(), None);
        assert_eq!(select(&release, "test/app", "2.0.0").unwrap(), None);

        // Wrong repo
        assert!(select(&release, "other/app", "1.0.0").is_err());

        // Prerelease rejected
        release.prerelease = true;
        assert!(select(&release, "test/app", "1.0.0").is_err());
        release.prerelease = false;

        // Draft rejected
        release.draft = true;
        assert!(select(&release, "test/app", "1.0.0").is_err());
        release.draft = false;

        // Leading zero in version rejected
        release.tag_name = "v01.10.0".to_string();
        assert!(select(&release, "test/app", "1.0.0").is_err());
        release.tag_name = "v1.10.0".to_string();

        // Duplicate asset rejected
        release.assets.push(asset.clone());
        assert!(select(&release, "test/app", "1.0.0").is_err());
        release.assets.pop();

        // Uppercase hex or short digest rejected
        release.assets[1].digest = format!("sha256:{}", "A".repeat(64));
        assert!(select(&release, "test/app", "1.0.0").is_err());
        release.assets[1].digest = "sha256:1234".to_string();
        assert!(select(&release, "test/app", "1.0.0").is_err());
    }

    #[test]
    fn repo_and_url_validation() {
        assert!(is_valid_repo("vertopolkaLF/picarina"));
        assert!(is_valid_repo("a-1/b_2.c-3"));
        assert!(!is_valid_repo(""));
        assert!(!is_valid_repo("onlyowner"));
        assert!(!is_valid_repo("a/b/c"));
        assert!(!is_valid_repo("a_b/c"));

        let parsed = win32::crack_https_url(
            "https://api.github.com/repos/test/app/releases/latest?per_page=1",
        )
        .unwrap();
        assert_eq!(parsed.host, "api.github.com");
        assert_eq!(parsed.port, 443);
        assert_eq!(parsed.object, "/repos/test/app/releases/latest?per_page=1");

        assert!(win32::crack_https_url("http://github.com/test/app").is_err());
        assert!(win32::crack_https_url("https://user:pass@github.com/test/app").is_err());
    }

    #[test]
    fn stage_rejects_bad_archives_and_studio_exe() {
        assert!(!FILES.contains(&"Picarina.Studio.exe"));
        assert!(RETIRED_FILES.contains(&"Picarina.Studio.exe"));

        let root = temp_dir("stage");

        // Zip slip / extra entry rejected
        let mut bad_zip = make_zip("1.10.0", Some("../outside"), None);
        let h = sha256_digest(&mut bad_zip).unwrap();
        assert!(stage(&mut bad_zip, &h, &root.join("s1"), "1.10.0").is_err());

        // Legacy archive still containing Picarina.Studio.exe rejected
        let mut studio_zip = make_zip("1.10.0", Some("Picarina.Studio.exe"), None);
        let h = sha256_digest(&mut studio_zip).unwrap();
        assert!(stage(&mut studio_zip, &h, &root.join("s2"), "1.10.0").is_err());

        // Missing file rejected
        let mut missing_zip = make_zip("1.10.0", None, Some("release.txt"));
        let h = sha256_digest(&mut missing_zip).unwrap();
        assert!(stage(&mut missing_zip, &h, &root.join("s3"), "1.10.0").is_err());

        // Bad digest rejected
        let mut good_zip = make_zip("1.10.0", None, None);
        assert!(stage(&mut good_zip, "bad", &root.join("s4"), "1.10.0").is_err());

        // Wrong release.txt version rejected
        let h = sha256_digest(&mut good_zip).unwrap();
        assert!(stage(&mut good_zip, &h, &root.join("s5"), "1.11.0").is_err());

        // Valid archive succeeds
        stage(&mut good_zip, &h, &root.join("s6"), "1.10.0").unwrap();
        assert_eq!(
            fs::read_to_string(root.join("s6").join("release.txt")).unwrap(),
            "1.10.0"
        );

        let _ = fs::remove_dir_all(&root);
    }

    #[test]
    fn apply_rollback_registry_and_legacy_studio_cleanup() {
        let id = win32::random_hex_128().unwrap();
        let uninstall_key = format!(r"Software\PicarinaTests-{id}");
        let link_root = format!(r"Software\PicarinaLinkTests-{id}");
        let link_cmd_key = format!(r"{link_root}\shell\open\command");
        let root = temp_dir("apply");
        let stage_dir = root.join("stage");

        let cleanup = || {
            RegKey::delete_tree_hkcu(&uninstall_key);
            RegKey::delete_tree_hkcu(&link_root);
            let _ = fs::remove_dir_all(&root);
        };

        let result = std::panic::catch_unwind(|| {
            let exe = root.join("picarina.exe");
            let studio = root.join("Picarina.Studio.exe");
            let other = root.join("other");
            fs::write(&exe, b"old").unwrap();
            fs::write(&studio, b"old-studio").unwrap();
            fs::write(&other, b"mine").unwrap();

            let mut zip = make_zip("1.10.0", None, None);
            let digest = sha256_digest(&mut zip).unwrap();
            stage(&mut zip, &digest, &stage_dir, "1.10.0").unwrap();

            let info = RegKey::create_hkcu(&uninstall_key).unwrap();
            let root_with_slash = format!("{}\\", root.to_string_lossy());
            info.set_string(Some("InstallLocation"), &root_with_slash)
                .unwrap();
            info.set_string(Some("DisplayVersion"), "1.9.9").unwrap();

            let link = RegKey::create_hkcu(&link_cmd_key).unwrap();
            let old_link_cmd = format_link_command(&root, "Picarina.Studio.exe").unwrap();
            let new_link_cmd = format_link_command(&root, "picarina.exe").unwrap();
            link.set_string(None, &old_link_cmd).unwrap();

            // Non-matching path returns None
            assert!(installed(&stage_dir, &uninstall_key).is_none());

            let inst = installed(&root, &uninstall_key).expect("matching install key");

            // Rollback on restart failure restores files, retired Studio exe, DisplayVersion, and link handler
            let err = apply_with_link_key(
                &root,
                &stage_dir,
                "1.10.0",
                Some(&inst),
                Some(&link_cmd_key),
                || Err(invalid_data("simulated restart failure")),
            );
            assert!(err.is_err());
            assert_eq!(fs::read_to_string(&exe).unwrap(), "old");
            assert_eq!(fs::read_to_string(&studio).unwrap(), "old-studio");
            assert!(!root.join("release.txt").exists());
            assert_eq!(
                info.get_string(Some("DisplayVersion")).unwrap().as_deref(),
                Some("1.9.9")
            );
            assert_eq!(
                link.get_string(None).unwrap().as_deref(),
                Some(old_link_cmd.as_str())
            );

            // Re-stage and apply successfully
            let _ = fs::remove_dir_all(&stage_dir);
            stage(&mut zip, &digest, &stage_dir, "1.10.0").unwrap();
            apply_with_link_key(
                &root,
                &stage_dir,
                "1.10.0",
                Some(&inst),
                Some(&link_cmd_key),
                || Ok(()),
            )
            .unwrap();

            assert_eq!(fs::read_to_string(&exe).unwrap(), "new");
            assert_eq!(fs::read_to_string(&other).unwrap(), "mine");
            assert!(!studio.exists(), "legacy Picarina.Studio.exe must be removed");
            assert_eq!(
                info.get_string(Some("DisplayVersion")).unwrap().as_deref(),
                Some("1.10.0")
            );
            assert_eq!(
                link.get_string(None).unwrap().as_deref(),
                Some(new_link_cmd.as_str())
            );

            // Portable apply (no registry key, no Studio exe)
            let portable = root.join("portable");
            let stage2 = root.join("stage2");
            stage(&mut zip, &digest, &stage2, "1.10.0").unwrap();
            apply_with_link_key(&portable, &stage2, "1.10.0", None, None, || Ok(())).unwrap();
            assert_eq!(
                fs::read_to_string(portable.join("picarina.exe")).unwrap(),
                "new"
            );
        });

        cleanup();
        if let Err(payload) = result {
            std::panic::resume_unwind(payload);
        }
    }

    #[test]
    fn parse_release_json_defaults_and_strictness() {
        let json = br#"{
            "tag_name": "v1.1.0",
            "assets": [{
                "name": "Picarina-portable.zip",
                "digest": "sha256:0000000000000000000000000000000000000000000000000000000000000000",
                "browser_download_url": "https://github.com/test/app/releases/download/v1.1.0/Picarina-portable.zip"
            }]
        }"#;
        let rel = parse_release_json(json).unwrap();
        assert!(!rel.draft);
        assert!(!rel.prerelease);
        assert_eq!(rel.tag_name, "v1.1.0");
        assert!(select(&rel, "test/app", "1.0.0").unwrap().is_some());

        assert!(parse_release_json(br#"{"tag_name":"v1.1.0","draft":"yes","assets":[]}"#).is_err());
    }

    #[test]
    fn apply_rollback_deletes_previously_absent_display_version() {
        let id = win32::random_hex_128().unwrap();
        let uninstall_key = format!(r"Software\PicarinaTestsNoVer-{id}");
        let root = temp_dir("apply-nover");
        let stage_dir = root.join("stage");

        let cleanup = || {
            RegKey::delete_tree_hkcu(&uninstall_key);
            let _ = fs::remove_dir_all(&root);
        };

        let result = std::panic::catch_unwind(|| {
            let mut zip = make_zip("1.10.0", None, None);
            let digest = sha256_digest(&mut zip).unwrap();
            stage(&mut zip, &digest, &stage_dir, "1.10.0").unwrap();

            let info = RegKey::create_hkcu(&uninstall_key).unwrap();
            info.set_string(Some("InstallLocation"), &root.to_string_lossy())
                .unwrap();
            // DisplayVersion intentionally absent before update.
            let inst = installed(&root, &uninstall_key).expect("matching install key");
            let err = apply_with_link_key(
                &root,
                &stage_dir,
                "1.10.0",
                Some(&inst),
                None,
                || Err(invalid_data("boom")),
            );
            assert!(err.is_err());
            assert_eq!(info.get_string(Some("DisplayVersion")).unwrap(), None);
        });

        cleanup();
        if let Err(payload) = result {
            std::panic::resume_unwind(payload);
        }
    }

    #[test]
    fn stage_rejects_empty_file_entry() {
        let root = temp_dir("empty-entry");
        let mut cursor = Cursor::new(Vec::new());
        {
            let mut zip = ZipWriter::new(&mut cursor);
            let opts = SimpleFileOptions::default();
            for &name in FILES {
                zip.start_file(name, opts).unwrap();
                if name == "release.txt" {
                    zip.write_all(b"1.10.0").unwrap();
                } else if name != "picarina.exe" {
                    zip.write_all(b"new").unwrap();
                }
            }
            zip.finish().unwrap();
        }
        cursor.set_position(0);
        let h = sha256_digest(&mut cursor).unwrap();
        assert!(stage(&mut cursor, &h, &root.join("s1"), "1.10.0").is_err());
        let _ = fs::remove_dir_all(&root);
    }

    #[test]
    fn run_rejects_bad_args_and_empty_repo() {
        let noop = |_url: &str, _dest: &mut dyn Write, _limit: usize| -> io::Result<()> {
            panic!("download must not be called for invalid arguments");
        };
        assert_eq!(run(&[], "test/app", "1.0.0", noop), 1);
        assert_eq!(
            run(
                &["check".into(), "123".into(), "1.0.0".into()],
                "",
                "1.0.0",
                noop
            ),
            1
        );
        assert_eq!(
            run(
                &["other".into(), "123".into(), "1.0.0".into()],
                "test/app",
                "1.0.0",
                noop
            ),
            1
        );
        assert_eq!(
            run(
                &["check".into(), "123".into(), "9.9.9".into()],
                "test/app",
                "1.0.0",
                noop
            ),
            1
        );
    }
}
