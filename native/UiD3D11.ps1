# Install the standalone D3D11 renderer into a private copy of the locked UI.
param([Parameter(Mandatory)][string]$Work, [Parameter(Mandatory)][string]$UiHash)
$ErrorActionPreference = 'Stop'
$work = (Resolve-Path -LiteralPath $Work).ProviderPath
if ((Split-Path -Leaf $work) -notmatch '^ui-[0-9a-f]{32}$' -or $work -match '[\\/]\.blood[\\/]pkgs[\\/]') {
    throw 'UiD3D11 requires the temporary build workspace.'
}
if ($UiHash -ne 'ba006ec0627757f1e1b53ea642fc2f28ef4b506ee068c5f06714096e9d806da4') {
    throw 'Review the blood-ui-d3d11 ABI and the Windows host before changing Blood UI.'
}
$core = Join-Path (Split-Path -Parent $PSScriptRoot) 'vendor\blood-ui-d3d11'
$ui = Join-Path $work 'pkg\ui'
$win = Join-Path $ui 'win'
Copy-Item -LiteralPath "$PSScriptRoot\d3d11\package.blood.in" -Destination "$ui\package.blood" -Force
Copy-Item "$core\*.c","$core\*.h","$core\*.inc","$core\ui11.hlsl" -Destination $win
Copy-Item "$PSScriptRoot\d3d11\*.h","$PSScriptRoot\d3d11\*.inc","$PSScriptRoot\d3d11\ui11_image.hlsl" -Destination $win
foreach ($name in 'ui_instances.h','ui_chrome.h','blood_paint.h','background_upload.h','wave_sample.hlsl') {
    Copy-Item -LiteralPath "$PSScriptRoot\$name" -Destination $win
}
$image = "$win\ui11_image.hlsl"
$extra = @(
    @{ Source = $image; Entry = 'backdrop_fs'; Profile = 'ps_5_0'; Symbol = 'ui_dxbc_backdrop_fs' },
    @{ Source = "$PSScriptRoot\wave.hlsl"; Entry = 'main'; Profile = 'cs_5_0'; Symbol = 'pp_wave_dxbc'; Strict = $true }
)
& "$core\Compile.ps1" -Source $image -Output "$win\d3d11_shaders.h" -ExtraPrograms $extra
Write-UiFlags -Palette $true
