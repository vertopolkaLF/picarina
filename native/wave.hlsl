struct PpWaveAxis {
    float p, fade, sa, ca, sb, cb, sc, cc;
};
#define uint32_t uint
#define floorf floor
#include "wave_field.h"

cbuffer Dimensions : register(b0) { uint width, height; }
ByteAddressBuffer data : register(t0);
RWTexture2D<unorm float> outputImage : register(u0);

PpWaveAxis axis_at(uint offset) {
    float4 a = asfloat(data.Load4(offset));
    float4 b = asfloat(data.Load4(offset + 16));
    PpWaveAxis axis = {a.x, a.y, a.z, a.w, b.x, b.y, b.z, b.w};
    return axis;
}

[numthreads(16, 16, 1)]
void main(uint3 id : SV_DispatchThreadID) {
    uint2 p = id.xy * 2;
    if (p.x >= width || p.y >= height) return;
    uint3 info = data.Load3(0);
    [unroll] for (uint dy = 0; dy < 2; ++dy) {
        uint y = p.y + dy;
        if (y >= height) continue;
        uint offset = 16 + width * 32 + y * 40;
        uint2 sheet = data.Load2(offset + 32);
        [unroll] for (uint dx = 0; dx < 2; ++dx) {
            uint x = p.x + dx;
            if (x >= width) continue;
            [branch] if (x >= sheet.x && x < sheet.y) {
                // Initialize the flat backing once per texture or layout change.
                if (info.z != 0) outputImage[uint2(x, y)] = 0;
                continue;
            }
            uint index = wave_index(axis_at(16 + x * 32), axis_at(offset), asfloat(info.x), asfloat(info.y));
            outputImage[uint2(x, y)] = index * (1.f / 255.f);
        }
    }
}
