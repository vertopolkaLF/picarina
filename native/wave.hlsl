struct PpWaveAxis {
    float p, fade, sa, ca, sb, cb, sc, cc;
};
#define uint32_t uint
#define floorf floor
#define sqrtf sqrt
#include "wave_field.h"

cbuffer Dimensions : register(b0) { uint width, height, dispatchX, totalGroups; }
ByteAddressBuffer data : register(t0);
RWTexture2D<unorm float> outputImage : register(u0);

PpWaveAxis axis_at(uint offset) {
    float4 a = asfloat(data.Load4(offset));
    float4 b = asfloat(data.Load4(offset + 16));
    PpWaveAxis axis = {a.x, a.y, a.z, a.w, b.x, b.y, b.z, b.w};
    return axis;
}

[numthreads(16, 16, 1)]
void main(uint3 gid : SV_GroupID, uint3 gtid : SV_GroupThreadID) {
    uint groupIdx = gid.y * dispatchX + gid.x;
    if (groupIdx >= totalGroups) return;
    uint rectCount = data.Load(20);
    uint4 rect = uint4(0, 0, 0, 0);
    [loop] for (uint i = 0; i < rectCount; ++i) {
        uint4 r = data.Load4(32 + i * 16);
        if (groupIdx < r.w) { rect = r; break; }
    }
    uint2 origin = uint2(rect.x & 0xffffu, rect.x >> 16);
    uint2 limit = uint2(rect.y & 0xffffu, rect.y >> 16);
    if (limit.x <= origin.x || limit.y <= origin.y) return;
    uint gx = (limit.x - origin.x + 31u) >> 5;
    uint local = groupIdx - rect.z;
    uint2 p = origin + uint2(local % gx, local / gx) * 32u + gtid.xy * 2u;
    if (p.x >= limit.x || p.y >= limit.y) return;
    uint4 info = data.Load4(0);
    float navDepth = asfloat(data.Load(16));
    float2 layout = asfloat(data.Load2(24));
    const uint header = 192;
    [unroll] for (uint dy = 0; dy < 2; ++dy) {
        uint y = p.y + dy;
        if (y >= limit.y) continue;
        uint offset = header + width * 32 + y * 40;
        uint2 sheet = data.Load2(offset + 32);
        uint split = y < height / 2 ? info.w : width;
        [unroll] for (uint dx = 0; dx < 2; ++dx) {
            uint x = p.x + dx;
            if (x >= limit.x) continue;
            bool inside = x >= sheet.x && x < sheet.y;
            bool corner = x >= split;
            PpWaveAxis col = axis_at(header + (corner ? width - 1 - x : x) * 32);
            [branch] if (inside && !corner && col.fade == 0.f) {
                // Initialize the flat backing once per texture or layout change.
                if (info.z != 0) outputImage[uint2(x, y)] = 0;
                continue;
            }
            uint row = corner ? header + width * 32 + (height - 1 - y) * 40 : offset;
            uint index = wave_index(col, axis_at(row), asfloat(info.x), layout.x, asfloat(info.y),
                                    inside, corner ? layout.y : 0.f, navDepth);
            outputImage[uint2(x, y)] = index * (1.f / 255.f);
        }
    }
}
