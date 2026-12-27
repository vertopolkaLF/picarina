# Opt-in backend for the pinned Blood UI. Never patch the package cache.
param([Parameter(Mandatory)][string]$Work)
$ErrorActionPreference = 'Stop'
$work = (Resolve-Path -LiteralPath $Work).ProviderPath
if ((Split-Path -Leaf $work) -notmatch '^ui-[0-9a-f]{32}$' -or $work -match '[\\/]\.blood[\\/]pkgs[\\/]') {
    throw 'UiD3D11 requires the temporary build workspace.'
}
$ui = Join-Path $work 'pkg\ui'
$win = Join-Path $ui 'win'
$utf8 = [Text.UTF8Encoding]::new($false)
$pkgPath = Join-Path $ui 'package.blood'
$pkg = Replace-HostFragment ([IO.File]::ReadAllText($pkgPath)) '"win/d3d12_win.c"' '"win/d3d11_win.c"'
$pkg = Replace-HostFragment $pkg '"d3d12"' '"d3d11"'
[IO.File]::WriteAllText($pkgPath, $pkg, $utf8)

$iconsPath = "$work\app\src\icons.blood"
$icons = Replace-HostFragment ([IO.File]::ReadAllText($iconsPath)) 'const PACK_ICON_SHEET: bool = false' 'const PACK_ICON_SHEET: bool = true'
$icons = Replace-HostFragment $icons 'const PALETTE_ICONS: bool = false' 'const PALETTE_ICONS: bool = true'
[IO.File]::WriteAllText($iconsPath, $icons, $utf8)

# Both renderers use the same scene lowering, layer order, device-generation
# policy and PNG writer. Keep a single source of truth in the locked package.
# Once shared upstream these fragments can become ordinary Blood UI headers.
$source = [IO.File]::ReadAllText("$win\d3d12_win.c")
function Get-HostSection([string]$From, [string]$Until) {
    $begin = $source.IndexOf($From, [StringComparison]::Ordinal)
    $end = $source.IndexOf($Until, [StringComparison]::Ordinal)
    if ($begin -lt 0 -or $end -le $begin -or
        $begin -ne $source.LastIndexOf($From, [StringComparison]::Ordinal) -or
        $end -ne $source.LastIndexOf($Until, [StringComparison]::Ordinal)) {
        throw "Blood UI changed. Review the shared host code between '$From' and '$Until'."
    }
    $source.Substring($begin, $end - $begin)
}
$limits = Get-HostSection '#define MAX_QUADS ' '// Shader-visible SRV descriptor heap'
$timer = Get-HostSection 'static uint64_t now_us(' '// Process-wide refcounted generation-based'
[IO.File]::WriteAllText("$win\ui_limits.inc", $limits + $timer, $utf8)

$ownership = Get-HostSection 'static UiWinShared *shared_acquire(' '// Per-window D3D12 Renderer State'
[IO.File]::WriteAllText("$win\ui_ownership.inc", $ownership, $utf8)
$recovery = Get-HostSection '#define RECOVER_BACKOFF_MIN_US' '// Draw helpers (6 fixed'
$recovery = $recovery.Replace('ID3D12Device_GetDeviceRemovedReason', 'ID3D11Device_GetDeviceRemovedReason')
[IO.File]::WriteAllText("$win\ui_recovery.inc", $recovery, $utf8)

$layers = Get-HostSection '// Whether strokes' 'uint64_t ui_gpu_render('
$layers = Replace-HostFragment $layers 'ID3D12GraphicsCommandList *cmd' 'UiEncoder *cmd'
foreach ($name in 'tri', 'stroke', 'glyph') {
    $layers = $layers.Replace("g->shared->$($name)_pso", "UI11_$($name.ToUpperInvariant())")
}
[IO.File]::WriteAllText("$win\ui_layers.inc", $layers, $utf8)
$scene = Get-HostSection '// 1. Partition quads' 'uint32_t upload_cn = cn;'
$scene = Replace-HostFragment $scene 'uint32_t in_n = base_i + ov_i;' 'uint32_t in_n = base_i + ov_i;
    pp_icon_uv(g, in_n);'
[IO.File]::WriteAllText("$win\ui_scene.inc", $scene, $utf8)

$png = Get-HostSection 'static uint32_t crc32_of(' 'uint64_t ui_gpu_debug_error_count('
$debug = $source.Substring($source.IndexOf('uint64_t ui_gpu_debug_error_count('))
$debug = $debug.Replace('D3D12','D3D11').Replace('d3d12_debug','d3d11_debug')
[IO.File]::WriteAllText("$win\ui_inspect.inc", $png + $debug, $utf8)

foreach ($name in 'ui_instances.h','ui_chrome.h','blood_paint.h','background_upload.h') {
    Copy-Item -LiteralPath "$PSScriptRoot\$name" -Destination $win
}
Copy-Item "$PSScriptRoot\d3d11\*.h","$PSScriptRoot\d3d11\d3d11_win.c" -Destination $win
& "$PSScriptRoot\d3d11\Shaders.ps1" -UiWin $win
