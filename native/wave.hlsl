// Same Bayer pattern, bell thresholds and integer palette as background.c.
// CPU tables keep transcendental functions and rounded sheet geometry identical
// across GPUs. Each group evaluates a 16x16 cell tile plus a one-cell halo.
cbuffer Dimensions : register(b0) { uint width, height; }
ByteAddressBuffer data : register(t0);
RWTexture2D<unorm float> outputImage : register(u0);
groupshared uint cells[18][18];

float column(uint x, uint field, uint cols) {
    return asfloat(data.Load(5120 + (field * cols + x) * 4));
}

uint4 geometry(uint y, uint cols) {
    return data.Load4(5120 + cols * 24 + y * 16);
}

float bell(float t) {
    return asfloat(data.Load(min((uint)(abs(t) * 256), 1023u) * 4));
}

uint wave(uint x, uint y, uint cols) {
    uint4 cuts = data.Load4(4096 + ((y & 7) * 8 + (x & 7)) * 16);
    uint rank = cuts.w;
    if (rank <= 1) return 1;
    float v = asfloat(geometry(y * 2, cols).x);
    float3 centers = float3(column(x, 0, cols), column(x, 1, cols), column(x, 3, cols));
    if (any(abs((v - centers) * float3(.018, .017, .016)) < asfloat(cuts.xyz))) return 1;
    if (rank >= 47) return 0;
    precise float t = (v - column(x, 2, cols)) * column(x, 4, cols);
    if (abs(t) >= 4) return 0;
    precise float peak = .53 * bell(t);
    precise float t2 = (t - 1.34) * 2.15;
    if (abs(t2) < 4) peak += .17 * bell(t2);
    return (.033 + peak) * 64 > rank + .5 ? 1 : 0;
}

uint vertical(uint x, uint y, uint above) {
    return above * cells[y - 1][x] + 10 * cells[y][x] + (6 - above) * cells[y + 1][x];
}

[numthreads(16, 16, 1)]
void main(uint3 group : SV_GroupID, uint3 local : SV_GroupThreadID, uint index : SV_GroupIndex) {
    uint cols = (width + 1) / 2;
    uint rows = (height + 1) / 2;
    for (uint i = index; i < 324; i += 256) {
        int2 p = int2(group.xy * 16) + int2(i % 18, i / 18) - 1;
        p = clamp(p, 0, int2(cols, rows) - 1);
        cells[i / 18][i % 18] = wave(p.x, p.y, cols);
    }
    GroupMemoryBarrierWithGroupSync();
    uint2 cell = group.xy * 16 + local.xy;
    if (cell.x >= cols || cell.y >= rows) return;
    uint x = local.x + 1, y = local.y + 1;
    float fade = column(cell.x, 5, cols);
    [unroll] for (uint dy = 0; dy < 2; ++dy) {
        uint py = cell.y * 2 + dy;
        if (py >= height) continue;
        uint4 row = geometry(py, cols);
        uint above = dy == 0 ? 5 : 1;
        uint l = vertical(x - 1, y, above);
        uint c = vertical(x, y, above);
        uint r = vertical(x + 1, y, above);
        precise float dim = (256 - row.w) * fade * fade * (3 - 2 * fade) + .5;
        uint sharp = cells[y][x] * (256 - (uint)dim);
        [unroll] for (uint dx = 0; dx < 2; ++dx) {
            uint px = cell.x * 2 + dx;
            if (px >= width) continue;
            uint left = dx == 0 ? 5 : 1;
            uint blur = left * l + 10 * c + (6 - left) * r;
            uint level = px >= row.y && px < row.z ? blur : sharp;
            // The last two levels have identical colors. UNORM saturates
            // both to 255, leaving one byte per pixel for the palette index.
            outputImage[uint2(px, py)] = level * (1.0 / 255.0);
        }
    }
}
