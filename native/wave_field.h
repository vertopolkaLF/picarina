// Shared C/HLSL surface sampling. Trigonometric terms are prepared per axis
// so the same three oblique waves can be evaluated without per-pixel trig.
static inline float wave_clamp(float t) {
    return t < 0.f ? 0.f : (t > 1.f ? 1.f : t);
}

// Stable variation in surface coordinates: a point keeps its color and size
// as the mesh moves. All arithmetic here is unsigned and wraps at 32 bits.
static inline uint32_t wave_seed(int x, int y) {
    uint32_t n = (uint32_t)x * 0x9e3779b9u + (uint32_t)y * 0x85ebca6bu;
    n ^= n >> 16;
    n *= 0x7feb352du;
    return n ^ (n >> 15);
}

static inline uint32_t wave_index(PpWaveAxis x, PpWaveAxis y, float extent, float scale) {
    float a = x.sa * y.ca + x.ca * y.sa;
    float b = x.sb * y.cb + x.cb * y.sb;
    float c = x.sc * y.cc + x.cc * y.sc;
    float slope = x.ca * y.ca - x.sa * y.sa;
    float z = .54f * a + .31f * b + .15f * c;
    float diag = (y.p + .94f * x.p) / extent;
    float envelope = wave_clamp(1.45f - diag + .21f * z);
    envelope *= envelope * (3.f - 2.f * envelope);
    float light = wave_clamp(.49f + .53f * z + .21f * slope + .13f * c);
    float glow = envelope * (.44f + .56f * light);
    float base = 2.f + 27.f * glow;
    uint32_t background = (uint32_t)(base + .5f);
    if (envelope < .01f) return background;

    // Inverse projection: the near rows spread out, then bend around the
    // relief. Rotate the surface lattice into two crossing diagonal families.
    float u = (x.p + 4.5f * b - 2.f * a + 1.3f * c) * .25f;
    float v = (y.p * (.91f + .18f * y.p / extent) + 17.f * z) * .25f;
    float s = .8f * u + .6f * v;
    float t = .8f * v - .6f * u;
    int i = (int)floorf(s + .5f), j = (int)floorf(t + .5f);
    uint32_t seed = wave_seed(i, j);
    float sparkle = (float)(seed & 255u) / 255.f;
    float energy = envelope * (.15f + .85f * light) * (.55f + .64f * sparkle) * y.fade;
    float radius = .075f + .161f * energy + .045f * sparkle;
    float ds = s - i, dt = t - j;
    float coverage = wave_clamp(.5f + (radius - sqrt(ds * ds + dt * dt)) * (4.f * scale));
    float ink = wave_clamp(energy * coverage);
    if (ink < .014f) return background;
    uint32_t hue = (seed >> 12) & 3u;
    float value = glow * 7.f + ink * (55.f - glow * 7.f);
    return 32u + hue * 56u + (uint32_t)(value + .5f);
}
