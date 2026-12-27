// Extend only image sampling. The library owns instance decoding, clipping,
// tint and premultiplication in image_fs.
#define UI11_CUSTOM_IMAGE
#include "ui11.hlsl"
#include "wave_sample.hlsl"

float4 ui11_sample_image(ImageInst m, float2 uv) {
    float4 c;
    [branch] if ((image_flags & 2u) != 0u)
        c = pp_sample_wave(uv);
    else
        c = image_tex.SampleLevel(image_samp, uv, 0.0);
    if ((m.image & 0xf0000000u) == 0x50000000u)
        c.rgb = image_tex.Load(int3((m.image >> 11u) & 511u, 255, 0)).rgb;
    return c;
}

float4 backdrop_fs(ImageVOut inp) : SV_Target0 {
    return pp_wave_color(int2(inp.pos.xy));
}
