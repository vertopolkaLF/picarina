# Use the locked Blood UI D3D12 host. Apply the DirectWrite fix in a private workspace.
param([string]$Output = "dist\picarina.exe", [switch]$ViewerTests, [switch]$SyntheticCapture, [switch]$CodecCheck, [switch]$SkipUpdater, [switch]$RecordGapTest, [switch]$TextTests, [ValidateSet('uilab','fontlab')][string]$Lab)
if ($RecordGapTest -and ($TextTests -or $Lab -or $ViewerTests -or $SyntheticCapture -or $CodecCheck -or !$PSBoundParameters.ContainsKey('Output'))) {
    throw 'RecordGapTest requires its own explicit test output path and no other test mode'
}
$ErrorActionPreference = 'Stop'
$root = Split-Path -Parent $PSScriptRoot
$work = $null
$target = $ExecutionContext.SessionState.Path.GetUnresolvedProviderPathFromPSPath($Output)
$utf8 = [Text.UTF8Encoding]::new($false)
function Replace-HostFragment([string]$Text, [string]$From, [string]$To) {
    if ($Text.IndexOf($From) -lt 0 -or $Text.IndexOf($From) -ne $Text.LastIndexOf($From)) {
        throw "Blood UI changed. Review the Windows renderer integration at '$From'."
    }
    $Text.Replace($From, $To)
}
Push-Location $root
try {
    if (!$Lab) {
        python "$PSScriptRoot\Localize.py" --check
        if ($LASTEXITCODE) { throw 'Invalid or stale localization. Run python tools/Localize.py' }
    }
    blood pkg fetch --frozen
    if ($LASTEXITCODE) { throw 'Unable to verify locked packages' }
    $parent = [IO.Directory]::CreateDirectory("$root\dist").FullName
    $work = [IO.Directory]::CreateDirectory("$parent\ui-$([Guid]::NewGuid().ToString('N'))").FullName
    [void][IO.Directory]::CreateDirectory("$work\app")
    Copy-Item src,native "$work\app" -Recurse
    if ($RecordGapTest) { Copy-Item "$PSScriptRoot\record_gap.blood.in" "$work\app\src\gap.blood" }
    $app = [IO.File]::ReadAllText("$root\package.blood").Replace(', source: .Blood','')
    $app = $app.Replace(', allow_callbacks: ["blood_ui_live_relayout_cb"]','')
    if ($ViewerTests) {
        # Link the first-frame pixel tests to the actual Blood renderer. The
        # test entry point never starts the tray, hooks, or normal UI session.
        [void][IO.Directory]::CreateDirectory("$work\app\release")
        Copy-Item release\ViewerColorTests.c,release\NativeTheme.h "$work\app\release"
        $app = Replace-HostFragment $app '"native/viewer.c"' '"release/ViewerColorTests.c"'
        $ffi = "$work\app\src\win32.blood"
        $source = Replace-HostFragment ([IO.File]::ReadAllText($ffi)) '    fn viewer_theme(' '    fn viewer_tests() -> i32 = "pp_win_viewer_tests"
    fn viewer_theme('
        [IO.File]::WriteAllText($ffi,$source,$utf8)
        $main = "$work\app\src\main.blood"
        $source = Replace-HostFragment ([IO.File]::ReadAllText($main)) 'pub fn main() -> u8 {' 'pub fn main() -> u8 {
    provide { std.sys.Host, ui.WindowHost, std.tasks.PoolTasks, Win32Sys } {
        let id = start_native_paint()
        defer stop_native_paint(id)
        return if Win32Sys.viewer_tests() == 0i32 { 0u8 } else { 1u8 }
    }
}

fn application_main() -> u8 {'
        [IO.File]::WriteAllText($main,$source,$utf8)
    }
    [IO.File]::WriteAllText("$work\app\package.blood",$app,$utf8)
    if ($SyntheticCapture) {
        # Inactive Windows desktops deny CAPTUREBLT. Only the test build injects
        # a deterministic source, keeping the selector, pipe and dispatcher intact.
        $capture = "$work\app\native\screenshot.h"
        $frame = 'BitBlt(s->original.dc, 0, 0, s->w, s->h, screen, s->x, s->y, SRCCOPY | CAPTUREBLT)'
        $testFrame = 'PatBlt(s->original.dc, 0, 0, s->w, s->h, WHITENESS)'
        $source = Replace-HostFragment ([IO.File]::ReadAllText($capture)) $frame $testFrame
        [IO.File]::WriteAllText($capture,$source,$utf8)
    }
    $members = @('"app"')
    $lock = [IO.File]::ReadAllText("$root\package.lock")
    foreach ($dep in [regex]::Matches($lock,'(?s)LockedDep\s*\{([^}]*)\}')) {
        $spec = $dep.Groups[1].Value
        if ($spec -notmatch 'hash: "blake3:([a-f0-9]{64})"') { throw 'Missing dependency hash' }
        $cache = "$root\.blood\pkgs\$($Matches[1])"
        if ($spec -notmatch 'path: "(pkg/(?:[a-z_]+/)*[a-z_]+)"') { throw 'Unexpected dependency path' }
        $path = $Matches[1]
        $members += '"'+$path+'"'
        $dir = [IO.Directory]::CreateDirectory("$work\$path").FullName
        Copy-Item "$cache\*" $dir -Recurse -Force
        # verify is only a test dependency of the upstream workspace.
        $pkg = [IO.File]::ReadAllText("$dir\package.blood").Replace('test_deps: [Dep { name: "verify" }]','')
        [IO.File]::WriteAllText("$dir\package.blood",$pkg,$utf8)
    }
    $workspace = 'Workspace { members: [' + ($members -join ', ') + '] }'
    [IO.File]::WriteAllText("$work\workspace.blood",$workspace,$utf8)
    $ui = "$work\pkg\ui"
    # DirectWrite advances and cap height describe layout, not the painted
    # pixels. Allow overhang before intersecting with the actual viewport.
    # Keep the original layout rectangle for wrapping, alignment and ellipsis.
    $textPath = "$ui\win\text_win.c"
    $textHost = [IO.File]::ReadAllText($textPath)
    $textHost = Replace-HostFragment $textHost 'float cx = tr->rect[0] + shift_x, cy = tr->rect[1] + shift_y, cw = tr->rect[2], ch = tr->rect[3];' @'
float em_size = fmaxf(6.0f, (float)tr->size_milli / 16.0f);
        float side = 0.25f * em_size + 1.0f / t->scale;
        float vertical = 0.5f * em_size + 1.0f / t->scale;
        float cx = tr->rect[0] + shift_x - side, cy = tr->rect[1] + shift_y - vertical;
        float cw = tr->rect[2] + 2.0f * side, ch = tr->rect[3] + 2.0f * vertical;
'@
    [IO.File]::WriteAllText($textPath,$textHost,$utf8)
    if ($TextTests -or $ViewerTests) {
        gcc -Wall -Wextra -D_WIN32_WINNT=0x0A00 -std=c23 -DWIN32_LEAN_AND_MEAN -DNOMINMAX -DUNICODE -D_UNICODE -I "$ui\win" -O2 -static release/TextBoundsTests.c $textPath -o "$work\TextBoundsTests.exe" -luser32 -lgdi32 -ldwrite -lole32 -luuid
        if ($LASTEXITCODE) { throw 'DirectWrite test compilation failed' }
        & "$work\TextBoundsTests.exe"
        if ($LASTEXITCODE) { throw 'DirectWrite clipped a glyph or escaped its viewport' }
        if ($TextTests) { return }
    }
    $pkg = [IO.File]::ReadAllText("$ui\package.blood")
    $pkg = Replace-HostFragment $pkg '"-DCOBJMACROS"' '"-DCOBJMACROS", "-O3"'
    [IO.File]::WriteAllText("$ui\package.blood",$pkg,$utf8)

    if ($RecordGapTest) {
        $shell = [IO.File]::ReadAllText("$ui\win\shell_win.c")
        # Blood exposes only 1x/2x for headless surfaces. Use the Windows 120 DPI scale.
        $shell = Replace-HostFragment $shell 's->scale = (kind & UI_WINDOW_SCALE_1X) != 0uLL ? 1.0f : 2.0f;' 's->scale = 1.25f;'
        [IO.File]::WriteAllText("$ui\win\shell_win.c",$shell,$utf8)
    }
    [void][IO.Directory]::CreateDirectory((Split-Path -Parent $target))
    if (!$ViewerTests -and !$SyntheticCapture -and !$CodecCheck -and !$RecordGapTest -and !$Lab) {
        & "$PSScriptRoot\Codecs.ps1" -Destination (Split-Path -Parent $target)
        if (!$SkipUpdater) {
            & "$PSScriptRoot\Updater.ps1" -Destination (Split-Path -Parent $target)
        }
    }
    Push-Location $work
    try {
        $entry = if ($RecordGapTest) { 'gaplab.main' } elseif ($Lab) { "$Lab.main" } elseif ($CodecCheck) { 'codeccheck.main' } else { 'picarina.main' }
        blood build $entry --release -o $target
        if ($LASTEXITCODE) { throw 'Blood build failed' }
        & "$PSScriptRoot\CheckWindowsApp.ps1" -Exe $target
    } finally { Pop-Location }
} finally {
    Pop-Location
    if ($work -and $parent -and (Split-Path -Parent $work) -eq $parent -and
        (Split-Path -Leaf $work) -match '^ui-[0-9a-f]{32}$') {
        Remove-Item -LiteralPath $work -Recurse -Force
    }
}
