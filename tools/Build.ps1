# Build the locked Blood UI renderer and DirectWrite host in a private workspace.
param(
    [string]$Output = "dist\picarina.exe",
    [switch]$ViewerTests, [switch]$SyntheticCapture, [switch]$CodecCheck, [switch]$SkipUpdater,
    [switch]$RecordGapTest, [switch]$TextTests, [ValidateSet('uilab','fontlab')][string]$Lab,
    [ValidateSet('D3D11','D3D12')][string]$Renderer = 'D3D11',
    [switch]$RendererSmoke, [switch]$DebugLayer, [switch]$RendererBench, [switch]$PerfBench
)
$offscreen = $RecordGapTest -or $RendererBench
if ($PerfBench -and ($offscreen -or $RendererSmoke -or $TextTests -or $Lab -or $ViewerTests -or
    $SyntheticCapture -or $CodecCheck -or !$PSBoundParameters.ContainsKey('Output'))) {
    throw 'PerfBench requires a separate explicit test output path'
}
if (($offscreen -or $RendererSmoke) -and ($TextTests -or $Lab -or $ViewerTests -or $SyntheticCapture -or $CodecCheck)) {
    throw 'Select just one renderer test mode'
}
if ($RendererSmoke -and $offscreen) { throw 'RendererSmoke is a standalone test mode' }
if ($DebugLayer -and !$RendererSmoke) { throw 'DebugLayer is only available for RendererSmoke' }
if ($offscreen -and (($RecordGapTest -and $RendererBench) -or !$PSBoundParameters.ContainsKey('Output'))) {
    throw 'RecordGapTest and RendererBench require separate explicit test output paths'
}
$ErrorActionPreference = 'Stop'
$root = Split-Path -Parent $PSScriptRoot
$work = $null
$target = $ExecutionContext.SessionState.Path.GetUnresolvedProviderPathFromPSPath($Output)
$utf8 = [Text.UTF8Encoding]::new($false)
function Replace-HostFragment([string]$Text, [string]$From, [string]$To) {
    # Windows PowerShell may parse multiline literals as CRLF even when
    # the locked source file is LF-only.
    if (!$Text.Contains("`r`n")) {
        $From = $From.Replace("`r`n", "`n")
        $To = $To.Replace("`r`n", "`n")
    }
    if ($Text.IndexOf($From) -lt 0 -or $Text.IndexOf($From) -ne $Text.LastIndexOf($From)) {
        throw "Blood UI changed. Review the Windows renderer integration at '$From'."
    }
    $Text.Replace($From, $To)
}
function Write-UiFlags([bool]$Palette) {
    $enabled = $Palette.ToString().ToLowerInvariant()
    $flags = @"
namespace picarina

const SESSION_WAKE: bool = true
const PACK_ICON_SHEET: bool = true
const PALETTE_ICONS: bool = $enabled
"@
    [IO.File]::WriteAllText("$work\app\src\renderer_flags.blood", $flags, $utf8)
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
    if ($RendererBench) { Copy-Item "$PSScriptRoot\renderer_bench.blood.in" "$work\app\src\gap.blood" }
    if ($PerfBench) {
        Copy-Item "$PSScriptRoot\perf_bench.blood.in" "$work\app\src\perf_bench.blood"
        # Feed the real shortcut dispatcher a fixture. Never open the system clipboard.
        $main = "$work\app\src\main.blood"
        $source = Replace-HostFragment ([IO.File]::ReadAllText($main)) 'match win32_clipboard_read() {' 'let fixture = try { std.sys.Fs.read("input.png")? } catch { _ => return .None }
    let clipboard = ClipboardRead.Png { bytes: move fixture }
    match move clipboard {'
        [IO.File]::WriteAllText($main,$source,$utf8)
    }
    $app = [IO.File]::ReadAllText("$root\package.blood").Replace(', source: .Blood','')
    $app = $app.Replace(', allow_callbacks: ["blood_ui_live_relayout_cb"]','')
    $app = Replace-HostFragment $app '"-std=c23"' '"-std=c23", "-DPP_DIRECT_WAVE", "-DPP_CHROME_ATLAS"'
    if ($ViewerTests) {
        # Link the first-frame pixel tests to the actual Blood renderer. The
        # test entry point never starts the tray, hooks, or normal UI session.
        [void][IO.Directory]::CreateDirectory("$work\app\release")
        Copy-Item release\ViewerColorTests.c,release\NativeTheme.h "$work\app\release"
        Copy-Item release\GpuFrames.blood.in "$work\app\src\gpu_frames.blood"
        $app = Replace-HostFragment $app '"native/viewer.c"' '"release/ViewerColorTests.c"'
        $ffi = "$work\app\src\win32.blood"
        $source = Replace-HostFragment ([IO.File]::ReadAllText($ffi)) '    fn viewer_theme(' '    fn viewer_tests(gpu_only: i32) -> i32 = "pp_win_viewer_tests"
    fn viewer_theme('
        [IO.File]::WriteAllText($ffi,$source,$utf8)
        $main = "$work\app\src\main.blood"
        $source = Replace-HostFragment ([IO.File]::ReadAllText($main)) 'pub fn main() -> u8 {' 'pub fn main() -> u8 {
    provide { std.sys.Host, ui.WindowHost, std.tasks.PoolTasks, Win32Sys } {
        let id = start_native_paint()
        defer stop_native_paint(id)
        let check = check_gpu_frames()
        if Win32Sys.viewer_tests(1i32) != 0i32 { return 1u8 }
        clear_native_paint(id)
        if Win32Sys.viewer_tests(0i32) != 0i32 { return 1u8 }
        return check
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
        $frame = 'BitBlt(s->original.dc, x, y, w, h, screen, s->x+x, s->y+y, SRCCOPY | CAPTUREBLT)'
        $testFrame = '((void)screen, PatBlt(s->original.dc, x, y, w, h, WHITENESS))'
        $source = Replace-HostFragment ([IO.File]::ReadAllText($capture)) $frame $testFrame
        [IO.File]::WriteAllText($capture,$source,$utf8)
    }
    $members = @('"app"')
    $uiHash = $null
    $lock = [IO.File]::ReadAllText("$root\package.lock")
    foreach ($dep in [regex]::Matches($lock,'(?s)LockedDep\s*\{([^}]*)\}')) {
        $spec = $dep.Groups[1].Value
        if ($spec -notmatch 'hash: "blake3:([a-f0-9]{64})"') { throw 'Missing dependency hash' }
        $cache = "$root\.blood\pkgs\$($Matches[1])"
        if ($spec -notmatch 'path: "(pkg/(?:[a-z_]+/)*[a-z_]+)"') { throw 'Unexpected dependency path' }
        $path = $Matches[1]
        if ($path -eq 'pkg/ui') { $uiHash = Split-Path -Leaf $cache }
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
    & "$root\native\UiFrameMemory.ps1" -Ui $ui
    # A covered swap chain can run out of in-flight slots. Immediate retries
    # cannot retire a GPU fence. Retry at the regular animation cadence while
    # still waking immediately for input, tray commands and worker messages.
    $runnerPath = "$ui\app\runner.blood"
    $runner = Replace-HostFragment ([IO.File]::ReadAllText($runnerPath)) 'if r.live[i].session.has_work() || r.live[i].sh.has_pending_submit() {
            return 0u64
        }' 'if r.live[i].session.has_work() { return 0u64 }
        if r.live[i].sh.has_pending_submit() {
            if r.live[i].sh.core.gpu.error is .None { return 0u64 }
            best = std.num.min<u64>(best, ui.app.ACTIVE_WAIT_MS)
        }'
    [IO.File]::WriteAllText($runnerPath,$runner,$utf8)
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
    # Resetting the atlas invalidates all old glyphs. Start the next upload
    # at row zero and stop at the last newly packed glyph plus its gutter.
    $textHost = $textHost.Replace("`r`n", "`n")
    Copy-Item native\text_storage.h,native\ui_storage.h,native\ui_icon_sheet.h "$ui\win"
    $textHost = Replace-HostFragment $textHost 'struct UiText {' 'struct UiText {
    size_t pp_atlas_bytes, pp_glyph_bytes, pp_text_bytes, pp_output_bytes;
    GlyphInst *pp_output;'
    $textHost = Replace-HostFragment $textHost 'static DWRITE_FONT_WEIGHT map_weight(' '#include "text_storage.h"
static DWRITE_FONT_WEIGHT map_weight('
    $textHost = Replace-HostFragment $textHost 't->atlas = calloc((size_t)UI_ATLAS_DIM * UI_ATLAS_DIM, 1u);' 'pp_reserve_text(t);'
    $textHost = Replace-HostFragment $textHost 't->sc_glyphs = malloc((size_t)SHAPE_CACHE_GLYPH_CAP * sizeof(ShapedGlyph));' ''
    $textHost = Replace-HostFragment $textHost 't->sc_text = malloc(SHAPE_CACHE_TEXT_CAP);' ''
    $textHost = Replace-HostFragment $textHost 'free(t->sc_text);' ''
    $textHost = Replace-HostFragment $textHost 'free(t->sc_glyphs);' ''
    $textHost = Replace-HostFragment $textHost 'free(t->atlas);' 'if (t->atlas) VirtualFree(t->atlas, 0, MEM_RELEASE);'
    $textHost = Replace-HostFragment $textHost 'memset(t->atlas, 0, (size_t)UI_ATLAS_DIM * UI_ATLAS_DIM);' 'pp_reset_atlas(t);'
    $textHost = Replace-HostFragment $textHost 'memcpy(t->sc_text + t_off, utf8, utf8_len);' 'if (!pp_cache_shape(t, g_off + n, t_off + utf8_len)) return n;
        memcpy(t->sc_text + t_off, utf8, utf8_len);'
    $textHost = Replace-HostFragment $textHost 'uint32_t ax = t->shelf_x, ay = t->shelf_y;' 'uint32_t ax = t->shelf_x, ay = t->shelf_y;
    if (!pp_commit_pages(t->atlas, &t->pp_atlas_bytes, (size_t)(ay + gh + 1u) * UI_ATLAS_DIM, PP_ATLAS_BYTES)) return NULL;'
    $textHost = Replace-HostFragment $textHost 'GlyphInst *g = &em->out[em->n++];' 'if (em->out == t->pp_output && !pp_commit_pages(em->out, &t->pp_output_bytes,
            (size_t)(em->n + 1) * sizeof(GlyphInst), (size_t)em->cap * sizeof(GlyphInst))) return;
    GlyphInst *g = &em->out[em->n++];'
    $textHost = Replace-HostFragment $textHost "t->dirty_y1 = UI_ATLAS_DIM;`n    t->atlas_full = false;" "t->dirty_y1 = 0u;`n    t->atlas_full = false;"
    $textHost = Replace-HostFragment $textHost 'if (ay + gh > t->dirty_y1) t->dirty_y1 = ay + gh;' 'if (ay + gh + 1u > t->dirty_y1) t->dirty_y1 = ay + gh + 1u;'
    # Device recovery may request the whole atlas. Never upload uncommitted rows.
    $textHost = Replace-HostFragment $textHost 't->dirty_y1 = UI_ATLAS_DIM;' 't->dirty_y1 = (uint32_t)(t->pp_atlas_bytes / UI_ATLAS_DIM);'
    $textHost = & "$root\native\UiGlyphStorage.ps1" -TextHost $textHost
    [IO.File]::WriteAllText($textPath,$textHost,$utf8)
    if ($TextTests -or $ViewerTests) {
        gcc -Wall -Wextra -D_WIN32_WINNT=0x0A00 -std=c23 -DWIN32_LEAN_AND_MEAN -DNOMINMAX -DUNICODE -D_UNICODE -I "$ui\win" -O2 -static release/TextBoundsTests.c $textPath -o "$work\TextBoundsTests.exe" -luser32 -lgdi32 -ldwrite -lole32 -luuid
        if ($LASTEXITCODE) { throw 'DirectWrite test compilation failed' }
        & "$work\TextBoundsTests.exe"
        if ($LASTEXITCODE) { throw 'DirectWrite clipped a glyph or escaped its viewport' }
        if ($TextTests) { return }
    }
    if ($Renderer -eq 'D3D11') {
        & "$root\native\UiD3D11.ps1" -Work $work -UiHash $uiHash
    } else {
        $pkg = [IO.File]::ReadAllText("$ui\package.blood")
        $pkg = Replace-HostFragment $pkg '"-DCOBJMACROS"' '"-DCOBJMACROS", "-O3"'
        [IO.File]::WriteAllText("$ui\package.blood",$pkg,$utf8)
        & "$root\native\UiD3D12.ps1" -Work $work
    }
    if ($RendererSmoke) {
        & "$root\tools\RendererSmoke.ps1" -Work $work -Renderer $Renderer -DebugLayer:$DebugLayer
        return
    }

    # Compile both implementations of the locked surface ABI in the private
    # workspace. Viewer and capture controls opt into CPU-backed surfaces.
    $raster = [IO.File]::ReadAllText("$root\native\software.c")
    $raster = $raster.Replace('UiGpu', 'PpRaster').Replace('ui_gpu_', 'pp_raster_')
    [IO.File]::WriteAllText("$ui\win\viewer_raster.inc", $raster, $utf8)
    Copy-Item native\ui_surface.h "$ui\win"
    $shell = [IO.File]::ReadAllText("$ui\win\shell_win.c")
    # Our tool subclass removes the entire frame in WM_NCCALCSIZE. Adding it
    # back during UI scaling grows the HWND without growing the scene.
    $shell = Replace-HostFragment $shell '    (void)AdjustWindowRectExForDpi(&rc, style, FALSE, ex_style, dpi);
    s->resizing_programmatic_depth++;' '    if (!GetPropW(s->hwnd, L"Picarina.ToolProc"))
        (void)AdjustWindowRectExForDpi(&rc, style, FALSE, ex_style, dpi);
    s->resizing_programmatic_depth++;'
    # On the HWND fallback, click-through HUDs need per-pixel alpha too.
    # SetLayeredWindowAttributes would block UpdateLayeredWindow.
    $shell = Replace-HostFragment $shell '        if (!use_dcomp && s->ignores_mouse) {
            (void)SetLayeredWindowAttributes(hwnd, 0u, 255u, LWA_ALPHA);
        }' ''
    # Short-lived cards and menus have no reason to start a graphics driver.
    # Try a per-pixel alpha DIB first. Keep both stock fallbacks, as well as
    # the normal GPU path for Settings, pins, recording and all other tools.
    $shell = Replace-HostFragment $shell 'bool try_dcomp = SUCCEEDED(DCompositionCreateDevice(NULL, &DCOMP_IID_Device, (void **)&dcomp_dev)) && dcomp_dev != NULL;

    for (int attempt = 0; attempt < 2; attempt++) {
        bool use_dcomp = (attempt == 0) && try_dcomp;' 'bool panel = s->is_panel && !s->ignores_mouse &&
        (!strncmp(s->title, "Picarina Card ", 14) || !strcmp(s->title, "Picarina Menu"));
    for (int attempt = panel ? -1 : 0; attempt < 2; attempt++) {
        bool use_dcomp = attempt == 0 &&
            SUCCEEDED(DCompositionCreateDevice(NULL, &DCOMP_IID_Device, (void **)&dcomp_dev)) && dcomp_dev != NULL;'
    $shell = Replace-HostFragment $shell 'DWORD ex_style = ex_base |' 'DWORD ex_style = ex_base | (attempt < 0 ? WS_EX_LAYERED : 0u) |'
    $shell = Replace-HostFragment $shell 'if (use_dcomp) continue;' 'if (attempt < 0 || use_dcomp) continue;'
    $shell = $shell -creplace '\bUiGpu\b', 'PpSurface'
    $shell = $shell -creplace '\bui_gpu_(create|destroy)\(', 'pp_surface_$1('
    $shell = $shell -creplace '\bui_gpu_(\w+)\(', 'PP_SURFACE_CALL($1, '
    $shell = Replace-HostFragment $shell '#include "ui_win.h"' '#include "ui_win.h"
#include "ui_surface.h"'
    $shell = Replace-HostFragment $shell 'uint64_t blood_ui_image(uint64_t host,' @'
#include "background_upload.h"
struct BloodPaint;
extern void pp_gpu_prepare_paint(UiGpu *, struct BloodPaint *);
void pp_ui_prepare_paint(uint64_t host, struct BloodPaint *frame) {
    BORROW_SHELL(s, host);
    if (!s || !s->gpu || !frame) return;
    if (s->gpu->dib) pp_raster_prepare(s->gpu, frame);
    else pp_gpu_prepare_paint(s->gpu->device, frame);
}
extern int32_t pp_gpu_finish_paint(UiGpu *, HDC, const RECT *);
int32_t pp_ui_finish_paint(uint64_t host, HDC target, const RECT *rect) {
    BORROW_SHELL(s, host);
    if (!s || !s->gpu) return 0;
    if (s->gpu->dib) return pp_raster_blit(s->gpu->dib, target, rect);
    return pp_gpu_finish_paint(s->gpu->device, target, rect);
}
extern uint32_t pp_gpu_image(UiGpu *, uint32_t, const uint8_t *, uint64_t, uint32_t, uint32_t, const PpWave *);
uint32_t pp_ui_upload_wave(uint64_t host, uint32_t image, uint32_t w, uint32_t h, const PpWave *wave) {
    BORROW_SHELL(s, host);
    return s && s->gpu && s->gpu->device ? pp_gpu_image(s->gpu->device, image, NULL, 0, w, h, wave) : 0;
}
uint64_t blood_ui_image(uint64_t host,
'@
    # Wake a sleeping settings window on the tray's existing command event.
    # Windows messages and the GPU frame-latency handle keep their own wakeups.
    Copy-Item native\ui_wait.h "$ui\win"
    $shell = Replace-HostFragment $shell 'typedef struct WinShell {' '#include "ui_wait.h"
typedef struct WinShell {'
    $shell = Replace-HostFragment $shell 'HANDLE            wake_event;' 'HANDLE            wake_event, pp_frame_timer;'
    $shell = Replace-HostFragment $shell 'CloseHandle(s->wake_event);' 'CloseHandle(s->wake_event);
        if (s->pp_frame_timer && s->pp_frame_timer != INVALID_HANDLE_VALUE) CloseHandle(s->pp_frame_timer);'
    $shell = Replace-HostFragment $shell 'HANDLE handles[2] = { NULL, NULL };' 'HANDLE handles[5] = {0};'
    $shell = Replace-HostFragment $shell 'DWORD wr = MsgWaitForMultipleObjectsEx(
                n_handles, n_handles > 0u ? handles : NULL, timeout, QS_ALLINPUT, MWMO_INPUTAVAILABLE
            );' 'DWORD wr = pp_wait_for_ui(handles, n_handles, timeout, frame_ev ? NULL : &s->pp_frame_timer);'
    $shell = Replace-HostFragment $shell '(void)MsgWaitForMultipleObjectsEx(0u, NULL, timeout, QS_ALLINPUT, MWMO_INPUTAVAILABLE);' 'HANDLE handles[2] = {0};
    (void)pp_wait_for_ui(handles, 0, timeout, NULL);'
    if ($offscreen) {
        # Blood exposes only 1x/2x for headless surfaces. Use the Windows 120 DPI scale.
        $shell = Replace-HostFragment $shell 's->scale = (kind & UI_WINDOW_SCALE_1X) != 0uLL ? 1.0f : 2.0f;' 's->scale = 1.25f;'
    }
    [IO.File]::WriteAllText("$ui\win\shell_win.c",$shell,$utf8)
    [void][IO.Directory]::CreateDirectory((Split-Path -Parent $target))
    if (!$ViewerTests -and !$SyntheticCapture -and !$CodecCheck -and !$offscreen -and !$Lab -and !$PerfBench) {
        & "$PSScriptRoot\Codecs.ps1" -Destination (Split-Path -Parent $target)
        if (!$SkipUpdater) {
            & "$PSScriptRoot\Updater.ps1" -Destination (Split-Path -Parent $target)
        }
    }
    Push-Location $work
    try {
        $entry = if ($offscreen) { 'gaplab.main' } elseif ($PerfBench) { 'perfbench.main' } elseif ($Lab) { "$Lab.main" } elseif ($CodecCheck) { 'codeccheck.main' } else { 'picarina.main' }
        # A tray with an area shortcut primes its renderer at startup.
        # Other paths only resolve UI and codec DLLs when first needed.
        $priorLink = $env:LINK
        try {
            $env:LINK = "$priorLink /defaultlib:delayimp.lib /delayload:$($Renderer.ToLowerInvariant()).dll /delayload:dxgi.dll /delayload:DWrite.dll /delayload:dcomp.dll /delayload:propsys.dll /delayload:WindowsCodecs.dll /delayload:COMDLG32.dll /delayload:COMCTL32.dll /delayload:CRYPT32.dll /delayload:dwmapi.dll"
            blood build $entry --release -o $target
            if ($LASTEXITCODE) { throw 'Blood build failed' }
        } finally { $env:LINK = $priorLink }
        & "$PSScriptRoot\CheckWindowsApp.ps1" -Exe $target
    } finally { Pop-Location }
} finally {
    Pop-Location
    if ($work -and $parent -and (Split-Path -Parent $work) -eq $parent -and
        (Split-Path -Leaf $work) -match '^ui-[0-9a-f]{32}$') {
        Remove-Item -LiteralPath $work -Recurse -Force
    }
}
