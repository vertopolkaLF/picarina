# Tune the locked Blood UI D3D12 and DirectWrite hosts in a private workspace.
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
    $app = Replace-HostFragment $app '"-std=c23"' '"-std=c23", "-DPP_DIRECT_WAVE"'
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
    & "$root\native\UiFrameMemory.ps1" -Ui $ui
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
    Copy-Item native\text_storage.h "$ui\win"
    $textHost = Replace-HostFragment $textHost 'struct UiText {' 'struct UiText {
    size_t pp_atlas_bytes, pp_glyph_bytes, pp_text_bytes;'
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
    if (!pp_commit_text(t->atlas, &t->pp_atlas_bytes, (size_t)(ay + gh + 1u) * UI_ATLAS_DIM, PP_ATLAS_BYTES)) return NULL;'
    $textHost = Replace-HostFragment $textHost "t->dirty_y1 = UI_ATLAS_DIM;`n    t->atlas_full = false;" "t->dirty_y1 = 0u;`n    t->atlas_full = false;"
    $textHost = Replace-HostFragment $textHost 'if (ay + gh > t->dirty_y1) t->dirty_y1 = ay + gh;' 'if (ay + gh + 1u > t->dirty_y1) t->dirty_y1 = ay + gh + 1u;'
    # Device recovery may request the whole atlas. Never upload uncommitted rows.
    $textHost = Replace-HostFragment $textHost 't->dirty_y1 = UI_ATLAS_DIM;' 't->dirty_y1 = (uint32_t)(t->pp_atlas_bytes / UI_ATLAS_DIM);'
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

    # Allocate upload buffers on first use, after the host knows the actual
    # instance counts. Keep its normal resource release and device recovery.
    Copy-Item native\d3d12_upload.h "$ui\win"
    Copy-Item native\background_upload.h "$ui\win"
    $gpuPath = "$ui\win\d3d12_win.c"
    $gpu = [IO.File]::ReadAllText($gpuPath).Replace("`r`n", "`n")
    $iconsPath = "$work\app\src\icons.blood"
    $icons = Replace-HostFragment ([IO.File]::ReadAllText($iconsPath)) 'const PACK_ICON_SHEET: bool = false' 'const PACK_ICON_SHEET: bool = true'
    [IO.File]::WriteAllText($iconsPath,$icons,$utf8)
    $gpu = Replace-HostFragment $gpu 'uint32_t in_n = base_i + ov_i;' 'uint32_t in_n = base_i + ov_i;
    pp_icon_uv(g, in_n);'
    $gpu = Replace-HostFragment $gpu 'struct UiGpu {' 'struct UiGpu {
    uint32_t pp_capacity[6], pp_rows, pp_atlas_height;'
    $gpu = Replace-HostFragment $gpu 'static bool create_gpu_objects(UiGpu *g) {' '#include "d3d12_upload.h"
static bool create_gpu_objects(UiGpu *g) {'
    $start = $gpu.IndexOf('    // 3. Persistent triple-buffered UPLOAD ring')
    $end = $gpu.IndexOf('    write_tex_srv(dev, g->atlas_tex,')
    if ($start -lt 0 -or $end -le $start) { throw 'Blood D3D12 upload layout changed' }
    $gpu = Replace-HostFragment $gpu ($gpu.Substring($start, $end - $start)) @'
    g->pp_atlas_height = PP_ATLAS_MIN_ROWS;
    g->atlas_tex = create_tex2d(dev, UI_ATLAS_DIM, g->pp_atlas_height, DXGI_FORMAT_R8_UNORM,
                                D3D12_RESOURCE_FLAG_NONE, D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE, NULL);
    if (!g->atlas_tex) return false;

'@
    $gpu = Replace-HostFragment $gpu 'uint32_t ri = g->ring_ix;' 'if (!pp_prepare_atlas(g, gn)) return 0uLL;
    if (!pp_reserve_frame(g, qn, tn, gn, upload_cn, sn, in_n)) return 0uLL;
    uint32_t ri = g->ring_ix;'
    $gpu = Replace-HostFragment $gpu 'memcpy(g->atlas_upload_ptr + (size_t)dy0 * UI_ATLAS_DIM,' @'
if (!pp_reserve_rows(g, rows)) {
            ui_text_mark_dirty_range(g->text, dy0, dy1);
            (void)ID3D12GraphicsCommandList_Close(g->cmd);
            return 0uLL;
        }
        memcpy(g->atlas_upload_ptr,
'@
    $gpu = Replace-HostFragment $gpu '.Offset = (uint64_t)dy0 * UI_ATLAS_DIM,' '.Offset = 0uLL,'
    # Same-size RGBA replacements (notably the animated settings backdrop)
    # can overwrite the texture once the host has fenced previous draws.
    # AddRef keeps the original slot valid on every upload failure path.
    $gpu = Replace-HostFragment $gpu 'DXGI_FORMAT tex_fmt, ID3D12Resource **out_tex' 'DXGI_FORMAT tex_fmt, ID3D12Resource *reuse, const PpWave *wave, ID3D12Resource **out_tex'
    $gpu = Replace-HostFragment $gpu 'ID3D12Resource *tex = create_tex2d(dev, w, h, tex_fmt,' 'ID3D12Resource *tex = reuse;
    if (reuse) ID3D12Resource_AddRef(reuse);
    else tex = create_tex2d(dev, w, h, tex_fmt,'
    $gpu = Replace-HostFragment $gpu "D3D12_TEXTURE_COPY_LOCATION dst_loc = {`n        .pResource = tex," 'if (reuse) barrier_transition(g->cmd, tex, D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE, D3D12_RESOURCE_STATE_COPY_DEST);
    D3D12_TEXTURE_COPY_LOCATION dst_loc = {
        .pResource = tex,'
    # Generate the wave directly in the D3D12 upload footprint. All ordinary
    # images and external pixels continue to use the original row copy.
    $gpu = '#include "background_upload.h"' + "`n" + $gpu
    $gpu = Replace-HostFragment $gpu '!g->shared->device || !pixels || w == 0u' '!g->shared->device || (!pixels && !wave) || w == 0u'
    $gpu = Replace-HostFragment $gpu "uint32_t tight = w * 4u;`n    for (uint32_t y = 0u; y < h; y++) {" @'
if (wave && !pp_draw_wave(mapped, aligned_pitch, w, h, wave)) {
        ID3D12Resource_Unmap(stage, 0u, NULL);
        COM_RELEASE(stage);
        COM_RELEASE(tex);
        return false;
    }
    uint32_t tight = w * 4u;
    for (uint32_t y = 0u; !wave && y < h; y++) {
'@
    $gpu = Replace-HostFragment $gpu 'UNORM_SRGB, &g->dummy_tex)' 'UNORM_SRGB, NULL, NULL, &g->dummy_tex)'
    $gpu = Replace-HostFragment $gpu 'rb, fmt, &tex)' 'rb, fmt, NULL, NULL, &tex)'
    $gpu = Replace-HostFragment $gpu 'uint32_t ui_gpu_upload_image(UiGpu *g, uint32_t image, const uint8_t *rgba, uint64_t len, uint32_t w, uint32_t h) {' @'
uint32_t pp_gpu_image(UiGpu *, uint32_t, const uint8_t *, uint64_t, uint32_t, uint32_t, const PpWave *);
uint32_t ui_gpu_upload_image(UiGpu *g, uint32_t image, const uint8_t *rgba, uint64_t len, uint32_t w, uint32_t h) {
    return pp_gpu_image(g, image, rgba, len, w, h, NULL);
}
uint32_t pp_gpu_image(UiGpu *g, uint32_t image, const uint8_t *rgba, uint64_t len, uint32_t w, uint32_t h, const PpWave *wave) {
'@
    $gpu = Replace-HostFragment $gpu 'if (!g || !rgba || w == 0u' 'if (!g || (!rgba && !wave) || w == 0u'
    $gpu = Replace-HostFragment $gpu 'if (len < need) return 0u;' 'if (!wave && len < need) return 0u;'
    $gpu = Replace-HostFragment $gpu 'if (!upload_rgba_to_tex(g, rgba, w, h, w * 4u, DXGI_FORMAT_R8G8B8A8_UNORM_SRGB, &tex))' 'TexSlot *old = &g->images[slot - 1u];
    ID3D12Resource *reuse = (old->w == w && old->h == h) ? old->tex : NULL;
    if (!upload_rgba_to_tex(g, rgba, w, h, w * 4u, DXGI_FORMAT_R8G8B8A8_UNORM_SRGB, reuse, wave, &tex))'
    [IO.File]::WriteAllText($gpuPath,$gpu,$utf8)

    # Wake a sleeping settings window on the tray's existing command event.
    # Windows messages and the GPU frame-latency handle keep their own wakeups.
    $shell = [IO.File]::ReadAllText("$ui\win\shell_win.c")
    $shell = Replace-HostFragment $shell 'uint64_t blood_ui_image(uint64_t host,' @'
#include "background_upload.h"
extern uint32_t pp_gpu_image(UiGpu *, uint32_t, const uint8_t *, uint64_t, uint32_t, uint32_t, const PpWave *);
uint32_t pp_ui_upload_wave(uint64_t host, uint32_t image, uint32_t w, uint32_t h, const PpWave *wave) {
    BORROW_SHELL(s, host);
    return s && s->gpu ? pp_gpu_image(s->gpu, image, NULL, 0, w, h, wave) : 0;
}
uint64_t blood_ui_image(uint64_t host,
'@
    $shell = Replace-HostFragment $shell 'HANDLE handles[2] = { NULL, NULL };' 'HANDLE handles[3] = { NULL, NULL, NULL };'
    $shell = Replace-HostFragment $shell 'DWORD wr = MsgWaitForMultipleObjectsEx(' 'extern HANDLE pp_win_session_pending(void);
            HANDLE pending = pp_win_session_pending();
            if (pending) handles[n_handles++] = pending;
            DWORD wr = MsgWaitForMultipleObjectsEx('
    $mainPath = "$work\app\src\main.blood"
    $mainSource = Replace-HostFragment ([IO.File]::ReadAllText($mainPath)) 'const SESSION_WAKE: bool = false' 'const SESSION_WAKE: bool = true'
    [IO.File]::WriteAllText($mainPath,$mainSource,$utf8)
    if ($RecordGapTest) {
        # Blood exposes only 1x/2x for headless surfaces. Use the Windows 120 DPI scale.
        $shell = Replace-HostFragment $shell 's->scale = (kind & UI_WINDOW_SCALE_1X) != 0uLL ? 1.0f : 2.0f;' 's->scale = 1.25f;'
    }
    [IO.File]::WriteAllText("$ui\win\shell_win.c",$shell,$utf8)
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
