param(
    [Parameter(Mandatory)][string]$Work,
    [Parameter(Mandatory)][ValidateSet('D3D11','D3D12')][string]$Renderer,
    [switch]$DebugLayer
)
$ErrorActionPreference = 'Stop'
$Work = (Resolve-Path -LiteralPath $Work).ProviderPath
$win = "$Work\pkg\ui\win"
$native = "$Work\app\native"
$exe = "$Work\RendererSmoke.exe"
$flags = @('-DUI_WIN_TEST','-D_WIN32_WINNT=0x0A00','-DWIN32_LEAN_AND_MEAN','-DNOMINMAX','-DUNICODE','-D_UNICODE')
if ($Renderer -eq 'D3D11') {
    # The upstream leak check assumes a fixed process-wide handle count.
    # Only this diagnostic executable uses a single WARP worker.
    $flags += '-DPP_SMOKE_D3D11','-DUI11_CUSTOM_HOST','-DUI11_SERIAL_WARP_SMOKE'
    Write-Host 'Running upstream handle checks with serial WARP and the normal hardware adapter.'
    $smoke = [IO.File]::ReadAllText("$win\smoke_win.c")
    $smoke = $smoke.Replace('d3d12_errs=', 'd3d11_errs=').Replace('BLOOD_UI_D3D12_DEBUG', 'BLOOD_UI_D3D11_DEBUG')
    [IO.File]::WriteAllText("$win\smoke_d3d11.c", $smoke)
}
$lib = '-l' + $Renderer.ToLowerInvariant()
gcc -std=c23 -O2 -static @flags -I $win -I $native "$PSScriptRoot\..\release\RendererSmoke.c" `
    "$win\text_win.c" "$native\background.c" -o $exe $lib -ldxgi -ldwrite -lole32 -ldxguid -luuid -luser32 -lgdi32
if ($LASTEXITCODE) { throw "$Renderer smoke compilation failed" }

$arguments = @('--headless-render','--both')
if ($DebugLayer) { $arguments += '--debug' }
Push-Location $Work
try {
    & $exe @arguments
    if ($LASTEXITCODE) { throw "$Renderer smoke failed ($LASTEXITCODE)" }
} finally { Pop-Location }
