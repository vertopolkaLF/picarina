// A backdrop draw binds its R8 indices to t6 and a 256-entry sRGB
// palette to t7. Resolve the color before filtering. Interpolating indices
// instead would cause visible banding during a resize.
float4 pp_wave_color(int2 pixel) {
    uint index = (uint)round(atlas.Load(int3(pixel, 0)) * 255.0);
    return image_tex.Load(int3(index, 0, 0));
}

float4 pp_sample_wave(float2 uv) {
    uint w, h;
    atlas.GetDimensions(w, h);
    float2 p = uv * float2(w, h) - 0.5;
    int2 a = (int2)floor(p);
    float2 f = round(frac(p) * 256.0) / 256.0;
    int2 last = int2(w, h) - 1;
    [branch] if (all(f == round(f))) {
        return pp_wave_color(clamp(a + (int2)f, 0, last));
    } else {
        int2 b = clamp(a + 1, 0, last);
        a = clamp(a, 0, last);
        float4 top = lerp(pp_wave_color(a), pp_wave_color(int2(b.x, a.y)), f.x);
        float4 bottom = lerp(pp_wave_color(int2(a.x, b.y)), pp_wave_color(b), f.x);
        return lerp(top, bottom, f.y);
    }
}
