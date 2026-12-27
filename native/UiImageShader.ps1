# Used by both shader compilers, with Replace-HostFragment from Build.ps1.
param([Parameter(Mandatory)][string]$UiWin)
$ErrorActionPreference = 'Stop'

# Preserve the stock tint, premultiplication and clip code. Fetch the
# constant sRGB color once per icon sample instead of storing an entire
# additional 48x48 image for every tone.
$hlsl = [IO.File]::ReadAllText("$UiWin\shaders.hlsl")
$waveSample = [IO.File]::ReadAllText("$PSScriptRoot\wave_sample.hlsl")
$hlsl = Replace-HostFragment $hlsl 'float4 image_fs(ImageVOut inp)' ($waveSample + "`nfloat4 image_fs(ImageVOut inp)")
$sample = 'float4 c = image_tex.SampleLevel(image_samp, inp.uv, 0.0);'
$hlsl = Replace-HostFragment $hlsl $sample 'float4 c;
    [branch] if ((image_flags & 2u) != 0u)
        c = pp_sample_wave(inp.uv);
    else
        c = image_tex.SampleLevel(image_samp, inp.uv, 0.0);
    if ((m.image & 0xf0000000u) == 0x50000000u)
        c.rgb = image_tex.Load(int3((m.image >> 11u) & 511u, 255, 0)).rgb;'
$hlsl
