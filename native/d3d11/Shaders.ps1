param([Parameter(Mandatory)][string]$UiWin)

$ErrorActionPreference = 'Stop'
$UiWin = (Get-Item -LiteralPath $UiWin).FullName
$fxc = Get-Command fxc.exe -ErrorAction SilentlyContinue | Select-Object -First 1 -ExpandProperty Source
if (!$fxc) {
    $kits = (Get-ItemProperty 'HKLM:\SOFTWARE\Microsoft\Windows Kits\Installed Roots').KitsRoot10
    $fxc = Get-Item "$kits\bin\10.*\x64\fxc.exe" -ErrorAction SilentlyContinue |
        Sort-Object { [version]$_.Directory.Parent.Name } -Descending |
        Select-Object -First 1 -ExpandProperty FullName
}
if (!$fxc) { throw 'D3D11 shaders require fxc.exe from the Windows SDK.' }

$hlsl = & "$PSScriptRoot\..\UiImageShader.ps1" -UiWin $UiWin
# FXC lowers an inlined early return followed by the other path to two
# independent conditionals, then reports X4000 for the implicit return value.
# Make the paths exhaustive without changing expressions or branch hints.
$rounded = 'float rad = clamp(r, 0.0, min(half_size.x, half_size.y));'
$roundedEnd = 'return saturate(lerp(base, arc, corner_w));'
$filtered = 'int2 b = clamp(a + 1, 0, last);'
$filteredEnd = 'return lerp(top, bottom, f.y);'
$hlsl = Replace-HostFragment $hlsl $rounded "else { $rounded"
$hlsl = Replace-HostFragment $hlsl $roundedEnd "$roundedEnd }"
$hlsl = Replace-HostFragment $hlsl $filtered "else { $filtered"
$hlsl = Replace-HostFragment $hlsl $filteredEnd "$filteredEnd }"

# A 1:1 opaque backdrop maps physical pixels directly to palette indices.
$hlsl += @'

float4 backdrop_fs(ImageVOut inp) : SV_Target0 {
    return pp_wave_color(int2(inp.pos.xy));
}
'@
$entries = 'quad_vs','quad_fs','vibrancy_fs','tri_vs','tri_fs','glyph_vs','glyph_fs',
           'stroke_vs','stroke_fs','image_vs','image_fs','backdrop_fs','main'
$header = [Text.StringBuilder]::new("#pragma once`n#include <stdint.h>`n")
$source = Join-Path $UiWin ([IO.Path]::GetRandomFileName() + '.hlsl')
$binary = "$source.dxbc"
try {
    [IO.File]::WriteAllText($source, $hlsl)
    foreach ($name in $entries) {
        $inputPath = $source
        $symbol = "ui_dxbc_$name"
        $profile = if ($name.EndsWith('_vs')) { 'vs_5_0' } else { 'ps_5_0' }
        $flags = @()
        if ($name -eq 'main') {
            $inputPath = "$PSScriptRoot\..\wave.hlsl"
            $symbol = 'pp_wave_dxbc'
            $profile = 'cs_5_0'
            $flags = @('/Gis')
        }
        & $fxc /nologo /WX /O3 /Qstrip_debug /Qstrip_reflect @flags /T $profile /E $name /Fo $binary $inputPath | Out-Null
        if ($LASTEXITCODE) { throw "fxc failed for $name ($profile)" }
        $bytes = [IO.File]::ReadAllBytes($binary)
        [void]$header.AppendLine("static const uint8_t $symbol[] = {")
        for ($i = 0; $i -lt $bytes.Length; $i += 16) {
            $hex = [BitConverter]::ToString($bytes, $i, [Math]::Min(16, $bytes.Length - $i))
            [void]$header.AppendLine('    0x' + $hex.Replace('-', ',0x') + ',')
        }
        [void]$header.AppendLine('};')
    }
    [IO.File]::WriteAllText("$UiWin\d3d11_shaders.h", $header.ToString())
} finally {
    Remove-Item -LiteralPath $source,$binary -ErrorAction SilentlyContinue
}
