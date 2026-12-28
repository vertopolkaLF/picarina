# Building Picarina for Windows x64

Picarina is in development. There are no public releases. Build locally with `.\tools\Build.ps1`. The update check stays enabled. Support for older builds and data migrations is outside the current scope.

Set `APP_VERSION` (for example, `1.2.3`) and `RELEASE_REPO` (`vertopolkaLF/picarina`) in `src/release.blood`. An empty repository name disables GitHub requests. Users of an offline build must install a connected build manually to start receiving updates. To move the update channel, publish a build that points to the new repository in the old repository first.

## Interface translations

The app embeds English and Russian resources. Edit the UTF-8 catalogs in `locales/`, run `python tools/Localize.py`, then verify them with `python tools/Localize.py --check` and `python tools/LocalizeTests.py`. Include the regenerated files with the catalogs. [Localization API](../docs/localization-api.md) describes the shared Blood, Rust and C bindings. The installer uses Inno Setup language resources in `release/Setup.iss`. The portable ZIP needs no extra files.

## Build and test

Install Blood and the project dependencies, Python 3, Windows PowerShell and Inno Setup 6 with x64compatible support and the Russian message file. The test host also needs MinGW-w64 GCC on PATH.

The codec library requires stable Rust for `x86_64-pc-windows-msvc`, Visual Studio with C++ tools (and the Windows SDK), CMake, Ninja, NASM, and Perl. If Perl is missing from `PATH`, the script looks for it in Git for Windows. `tools/Codecs.ps1` builds the dependencies pinned in `codecs/Cargo.lock`. The built-in MP4 screen recorder from `clot-win` is integrated via Git subtree in `codecs/vendor/clot` and compiled directly into `picarina_codecs.dll`, so MP4 recording does not require FFmpeg or a standalone `clot.exe`. Keep `picarina_codecs.dll` and `Codecs-LICENSES.txt` beside the executable when moving the app.

For local changes, run `python tools/Check.py` from the repository root. It runs the build, Blood tests, native session tests and localization tests in parallel. The default output is `dist/check/picarina.exe`. Use `--output path/to/picarina.exe` to choose another location. The command reports each result and exits with an error if any step fails. It leaves the running tray app alone.

For full release verification and packaging, run these commands from the repository root.

```powershell
blood test
.\tools\Release.ps1 -TestOnly
.\tools\Release.ps1 -RequireRepo
```

For a local build with an empty repository name, omit `-RequireRepo`. The packaging script builds the update helper, verifies the ZIP with the updater's own extraction code, and creates the installer. The offline tests simulate a download in a separate process and check file replacement, rollback, registry updates under a temporary HKCU key, and background restart.

Run `python tools/ViewerOcrTests.py dist/picarina.exe` with the English and Russian Windows OCR packs to check recognition, selection and cache recovery on an inactive desktop. It uses a temporary cache and leaves the clipboard alone.

### Native tools verification

Use 64-bit Python with Pillow, psutil and pywin32. The optional WinML test runs a self-contained ONNX graph on the CPU. All interactive tests below use temporary profiles and inactive desktops.

~~~powershell
$env:PICARINA_TEST_WINML = '1'
.\tools\Build.ps1
.\tools\Codecs.ps1 -Destination dist -Test
python tools/NativeToolsTests.py dist/picarina.exe --live
python tools/TrayToolsTests.py dist/picarina.exe --language ru
python tools/ViewerTests.py dist/picarina.exe
python tools/ViewerOcrTests.py dist/picarina.exe
~~~

The tray tests click through the English and Russian menus in a headless scene. The native prompt tests open tools on an inactive desktop, verify the first dialog, then cancel before file selection. They also exercise a failed tool launch with the codecs DLL missing.

The tray and Blood UI use the same executable as the native tool workers. The capture overlay passes a read-only frame mapping to the worker. The reverse handoff uses a private stdout pipe. The optional selector test builds a separate copy with synthetic source pixels. The native tests check command routing, PNG pixels, action cards, migration of legacy capture settings, pin windows and editor startup. They reject managed runtime modules in the UI and worker.

The installed application uses picarina.exe, picarina_codecs.dll, Picarina.Update.exe, the fonts and license files. Rust handles the full-resolution document, and `picarina_codecs.dll` also includes the `clot-win` MP4 screen recording backend (no separate `clot.exe` is shipped; HEVC depends on an available encoder, and system audio captures the entire audio device). Blood receives preview pixels and a short-lived UI model. File, folder and print dialogs come from Windows. FFmpeg remains an optional local dependency for GIF recording (`Record GIF` under `Video and GIF`), video conversion, video trimming, and video thumbnails; ONNX models remain optional for background removal.

The updater checks the latest public release. When the repository has no releases, the check reports that no updates are available.

## File Explorer integration

Setup registers the viewer under the current user's **Default apps** and **Open with** entries, independently of the context menu. The optional final step opens Windows Settings. Only Windows changes the user's defaults. Registration includes the built-in formats and image extensions advertised by installed WIC decoders.

Use `picarina.exe --register-viewer` to refresh registration or `picarina.exe --viewer-defaults` to register and open Windows Settings. Before removing a portable copy, run `picarina.exe --unregister-viewer`. Uninstalling a copy leaves registration owned by another path intact.

The installer offers to add **Convert with Picarina** for the current user. In either build, you can toggle **File Explorer menu** under **General** in the **Behavior** section. On Windows 11, select **Show more options** to open the classic context menu.

Run `picarina.exe "photo.jpg"` or `picarina.exe --view "photo.jpg"` to view a single file directly. Run `python tools/ViewerTests.py dist/picarina.exe` to check window sizing, pinning, zoom, pan and reset. The native viewer suite in Release.ps1 also checks opacity, source-pixel measurements, sampling, contrast and asynchronous QR decoding with a private clipboard stub. To measure the time from process launch through the first successful GDI image paint, run `python tools/ViewerBench.py dist/picarina.exe`. Both tools use an inactive desktop and can run alongside the tray. The benchmark excludes Explorer and monitor refresh latency.

To compare two builds, run `python tools/ViewerBench.py dist/picarina.exe --baseline path/to/previous/picarina.exe --cycles 10`. Each pair opens the same JPEG or PNG with the same command line. The benchmark alternates which build runs first and reports the median time to the first completed image, including the toolbar and selected thumbnail.

The submenu supports PNG, JPEG, WebP, BMP, GIF, ICO, AVIF, TIFF, and JPEG XL (JXL) output. Picarina can open all of these formats plus SVG. It saves copies beside the originals and adds a suffix if a name is taken.

File Explorer invokes the command once per selected file. For larger batches, drag files into the main window or use **Open files**. The **Converter** tab shows the file count and the first few names. Choose a format and click **Convert**. Picarina processes files one at a time and skips unreadable files. Click **Stop after this file** to finish the current file and stop the queue.

AVIF supports adjustable quality. TIFF and JXL preserve the pixels losslessly after conversion to RGBA8. The AVIF, TIFF, JXL and SVG codecs accept up to 67,108,864 pixels per image. JXL output requires a width and height of at least two pixels.

The viewer, converter and Explorer previews share the resvg renderer. It uses installed fonts and supports embedded images, while ignoring external image paths.

Disable the menu before moving or deleting a portable copy. For automation, use `picarina.exe --register-explorer-menu` and `picarina.exe --unregister-explorer-menu`.

### Explorer thumbnails and preview pane

The three switches in Viewer are opt-in. Use `picarina.exe --register-previews` to enable all three and `picarina.exe --unregister-previews` before deleting a portable copy. Setup removes registrations owned by its executable on uninstall. Per-user overrides take precedence over machine registrations. Picarina preserves existing user providers and leaves subsequent changes intact.

The codec DLL also exports the COM factories for Windows x64. Explorer loads a versioned copy in `%LOCALAPPDATA%\Picarina\Shell` so the updater can replace the original. The tray refreshes opted-in registrations at startup. The shell consumes streams up to 64 MiB, limits SVG to 8 MiB of UTF-8 XML, ignores external SVG image paths and renders to at most 2048 pixels on the longer side. Windows handles thumbnail caching.

Enabling a thumbnail provider starts a low-priority cache refresh for that format. The worker checks open folders and the desktop first, then queries Windows Search if available. It skips cache misses, network drives, offline files and reparse points. To repeat a pass, run the registered executable with `--refresh-svg-thumbnails` or `--refresh-jxl-thumbnails`.

For a live smoke test after opting in, use fresh SVG and JXL copies to avoid cached thumbnails. This test checks the selected providers, thumbnail-only requests and a hidden preview hosted by Windows.

```powershell
g++ -D_WIN32_WINNT=0x0A00 -Wall -Wextra -municode -static release/PreviewTests.cpp -o dist/PreviewTests.exe -lshlwapi -lshell32 -lgdi32 -lole32 -luuid
.\dist\PreviewTests.exe "$PWD\sample.svg" "$PWD\sample.jxl"
```

## Build and measure memory use

The viewer toolbar and filmstrip use unmodified SVGs from [MingCute](https://github.com/Richard9394/MingCute) (mingcute_icon 2.9.72, Apache 2.0) in `assets/viewer`. After updating these assets, run `python tools/BuildViewerIcons.py` with Pillow and resvg-py to regenerate the embedded masks. The regular build uses the checked-in header and bundles the license with the third-party notices.

Use `tools/Build.ps1` to build without an installer. `Release.ps1` calls the same script. It verifies the versions in `package.lock`, copies dependencies to a temporary workspace under `dist`, and adjusts DirectWrite clipping to preserve glyph overhang. The shared package cache stays unchanged.

Blood UI renders settings and dialogs with Direct3D 11 and presents them through DirectComposition when available. The renderer prefers hardware and falls back to WARP if it cannot create a hardware device. Capture controls and the standalone viewer render offscreen into a CPU bitmap using `native/software.c` and the same DirectWrite text layout. Cards and menus use layered windows backed by these bitmaps. If a bitmap surface cannot be created, the host retries with the selected Direct3D backend. The first opening of Settings can take longer because it may start the graphics driver.

The normal build and release scripts use the [Direct3D 11 host](../native/d3d11/README.md). Install FXC from the Windows SDK to compile the custom shaders. To build a Direct3D 12 fallback with DXC, run `tools/Build.ps1 -Renderer D3D12 -Output dist/d3d12/picarina.exe`. Each executable links one backend.

Direct3D 11 grows its scene buffers on demand. The Direct3D 12 variant sizes its upload ring from actual frame counts. Both stage changed glyph rows. Settings and tray icons share one texture per window. `Build.ps1` enables packed icon IDs together with their decoder in `native/ui_instances.h`. Plain `blood build` uses individual textures. After a Blood UI upgrade, test both configurations and run `python tools/RecordPanelGap.py` to check the packaged renderer at 125% scale.

On Windows, `native/text_storage.h` reserves address space for DirectWrite caches and commits memory as glyphs arrive. The GPU atlas starts at 64 rows and grows to 2048. On compatible hardware the settings backdrop is generated by a compute shader into a single-channel texture. The CPU path generates RGBA pixels if compute is unavailable. The packaged window host also waits on the tray command event, so idle settings can sleep between backdrop updates. The plain Blood build keeps the 20 ms polling interval. Run `tools/Build.ps1 -TextTests` to check cache growth and DPI resets. The session tests in `tools/Release.ps1 -TestOnly` check that the command event remains signaled through a buffer retry.

The tray owns the system hooks and command queue. A hotkey can start a UI session on the tray's main thread while the hook thread continues to process input. Assigning an area selection shortcut keeps the fonts and small control surfaces ready. Preparation never reads the desktop. On large screens the selector shades independent bands of the frozen image while Windows prepares the popup. It joins the work before drawing controls or releasing the screen buffers on close. The separate result card can keep the selected region until the card expires.

Without a shortcut that needs the selector, the tray can delegate other UI requests to a short-lived copy of the executable. Both paths drop the UI state when the last window closes and all jobs finish. Picarina can keep the original images for repeat pastes and manual conversion in two temporary files with exclusive access and `CryptProtectMemory` protection. Windows deletes the files when their handles close.

To measure offscreen capture preparation and image processing while the tray stays open, use the dedicated benchmark with Python x64, psutil and Pillow. It substitutes a generated PNG for clipboard input and skips sending the paste keystroke. Add `--baseline path/to/another/PerfBench.exe` to alternate builds and compare the output files and previews byte for byte.

```powershell
.\tools\Build.ps1 -PerfBench -Output dist/PerfBench.exe
python tools/PerfBench.py dist/PerfBench.exe --runs 7 --output dist/performance.json
```

The separate tray benchmark requires Windows x64, Python x64, pywin32, psutil, and Pillow. Close Picarina and set `RELEASE_REPO` to an empty string before building. It uses a temporary profile and a separate, inactive Windows desktop.

```powershell
.\tools\Build.ps1
python tools/Benchmark.py dist/picarina.exe --cycles 2 --seconds 30
```

The benchmark sums the working sets of the tray process and its children, so shared pages may count twice. It reports CPU usage as a percentage of total system capacity. Conversion measurements include the time the notification remains visible. Sampling can miss brief memory spikes. The benchmark uses a fresh profile without an area shortcut and fails if a child process remains idle or the idle working set exceeds 20 MiB. Measure a profile with a prepared selector separately to include the resident fonts and controls.

## Publish on GitHub

1. Update the version and build both assets from the same commit. A clean build requires the Google Sans fonts and their license in `assets/fonts`.
2. Create a draft release with a matching tag such as `v1.2.3` for version `1.2.3`. Attach `dist/Picarina-Setup.exe` and `dist/Picarina-portable.zip` using those exact filenames.
3. Publish a stable release and mark it as **Latest**. Check the [public releases API](https://api.github.com/repos/vertopolkaLF/picarina/releases/latest) for the expected tag, ZIP download URL, and a ZIP `digest` of the form `sha256:…`. GitHub's automatic source archives cannot be used for updates.
4. When a previous connected release is available, test upgrades from both an installed copy and an extracted portable copy. With automatic installation off, check the notification and manual update button. With it on, close Settings to the tray. Check the installed version in Windows after both scenarios.

## How updates work

Picarina checks for updates at startup and every six hours. In **About**, you can check immediately or disable automatic installation. Update notices remain in the sidebar and tray menu. Before restarting automatically, Picarina waits for conversions to finish and for the cards and Settings to close.

The installer uses the current user's local Programs folder. The helper changes `DisplayVersion` under `HKCU\Software\Microsoft\Windows\CurrentVersion\Uninstall\Picarina_is1` only when `InstallLocation` matches the app directory. Portable copies need a writable folder. Updates leave AppData settings, unrelated files, and the uninstaller intact.

Updates rely on GitHub and the repository's release permissions. SHA-256 verifies that the download matches GitHub's digest. There is no separate publisher signature. When renaming the product, keep the archive name, filenames, and AppId compatible or publish a transitional release. The ZIP contents are fixed in `release/updater/src/lib.rs (FILES)`. Ship support for any new archive layout before using it.

The helper creates temporary files next to the app. If replacement or launch fails, it tries to restore the files and registry version. After a crash during replacement, inspect `.update-*/previous`. Automatic rollback does not cover power loss or errors after the new version starts.
