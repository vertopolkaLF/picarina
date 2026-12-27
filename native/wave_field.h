// Shared C/HLSL surface sampling. Trigonometric terms are prepared per axis
// so the same three oblique waves can be evaluated without per-pixel trig.
static const float WAVE_AX = .026f, WAVE_AY = .027f;
static const float WAVE_BX = -.038f, WAVE_BY = .019f;
static const float WAVE_CX = .017f, WAVE_CY = .049f;
// Displacement in logical pixels, shared by the projection and its derivative.
static const float WAVE_UA = -1.2f, WAVE_UB = 2.4f, WAVE_UC = .8f;
static const float WAVE_VA = 3.5f, WAVE_VB = 2.7f, WAVE_VC = 1.4f;
// The bright dots use indices 1..206. Reserve the rest for the muted
// graphite-to-violet ramp seen through the settings sheet.
#define WAVE_PEAK 206
#define WAVE_GLASS (WAVE_PEAK + 1)
#define WAVE_GLASS_RANGE (255 - WAVE_GLASS)

static inline float wave_clamp(float t) {
    return t < 0.f ? 0.f : (t > 1.f ? 1.f : t);
}

// Stable variation in surface coordinates: a point keeps its identity
// as the mesh moves. All arithmetic here is unsigned and wraps at 32 bits.
static inline uint32_t wave_seed(int x, int y) {
    uint32_t n = (uint32_t)x * 0x9e3779b9u + (uint32_t)y * 0x85ebca6bu;
    n ^= n >> 16;
    n *= 0x7feb352du;
    return n ^ (n >> 15);
}

// Compact falloff lets the sky show through between raised areas.
static inline float wave_hill(float dx, float dy) {
    float h = wave_clamp(1.f - dx * dx - dy * dy);
    return h * h;
}

// Invert the local Jacobian of the projection. This measures distance in
// screen space so each dot and its halo stay round on stretched rows.
static inline float wave_distance(PpWaveAxis x, PpWaveAxis y, float depth, float du, float dv) {
    float ca = x.ca * y.ca - x.sa * y.sa;
    float cb = x.cb * y.cb - x.sb * y.sb;
    float cc = x.cc * y.cc - x.sc * y.sc;
    float ux = 1.f + WAVE_UA * WAVE_AX * ca + WAVE_UB * WAVE_BX * cb + WAVE_UC * WAVE_CX * cc;
    float uy = WAVE_UA * WAVE_AY * ca + WAVE_UB * WAVE_BY * cb + WAVE_UC * WAVE_CY * cc;
    float vx = WAVE_VA * WAVE_AX * ca + WAVE_VB * WAVE_BX * cb + WAVE_VC * WAVE_CX * cc;
    float vy = .92f + .25f * depth + WAVE_VA * WAVE_AY * ca + WAVE_VB * WAVE_BY * cb + WAVE_VC * WAVE_CY * cc;
    float dx = vy * du - uy * dv, dy = ux * dv - vx * du;
    float det = ux * vy - uy * vx;
    return sqrtf(dx * dx + dy * dy) / (det > .05f ? det : .05f);
}

static inline uint32_t wave_index(PpWaveAxis x, PpWaveAxis y, float extent, float inv_extent, float scale,
                                  bool sheet, float corner_span, float nav_depth) {
    // Reuse the mirrored axes with a half-turn on the second wave so
    // the two corners don't pulse in lockstep. Keep the header glow short.
    float strength = 1.f;
    if (corner_span) {
        extent *= .5f;
        inv_extent *= 2.f;
        x.sb = -x.sb;
        x.cb = -x.cb;
        float t = wave_clamp((corner_span - x.p) * (1.f / 190.f));
        strength = t * t * (3.f - 2.f * t);
        x.fade = .80f;
    }
    float diag = (y.p + .94f * x.p) * inv_extent;
    float sky = wave_clamp(1.25f - diag);
    sky *= sky * (3.f - 2.f * sky) * strength;
    float base = 3.f + 21.f * sky;
    // Stretch the light past the navigation, keeping the dot grid continuous.
    float lx = x.p > 155.f ? 155.f + .42f * (x.p - 155.f) : x.p;
    float dy = y.p - nav_depth;
    bool nav = !sheet && !corner_span && x.p < 110.f && dy > -36.f && dy < 36.f;
    if (!nav && (lx > 280.f || y.p > 1.07f * extent + 36.f)) return sheet ? 0 : (uint32_t)(base + .5f);

    // Sample separate pools of light on the displaced surface. Lighting
    // the same periodic wave that bends the rows would expose its stripes.
    float a = x.sa * y.ca + x.ca * y.sa;
    float b = x.sb * y.cb + x.cb * y.sb;
    float c = x.sc * y.cc + x.cc * y.sc;
    float z = WAVE_VA * a + WAVE_VB * b + WAVE_VC * c;
    float px = lx + 13.f * b - 9.f * a + 6.f * c;
    float py = (y.p + 3.2f * z + 12.f * c) * inv_extent;
    float light = wave_hill((px - 48.f) * (1.f / 105.f), (py - .25f) * (1.f / .31f))
        + .82f * wave_hill((px - 166.f) * (1.f / 78.f), (py - .115f) * (1.f / .21f))
        + .67f * wave_hill((px - 18.f) * (1.f / 96.f), (py - .75f) * (1.f / .32f))
        + .56f * wave_hill((px - 127.f) * (1.f / 73.f), (py - .55f) * (1.f / .22f));
    light = wave_clamp(light * (.94f + .14f * b - .11f * c)) * strength;
    // Light the existing mesh, including where it would normally fade to black.
    // The crest follows the bend of the dots and falls off before the label.
    float rim = 0.f;
    if (nav) {
        float bend = dy + z;
        rim = .63f * wave_hill(x.p * (1.f / 47.f), bend * (1.f / 27.f))
            + .55f * wave_hill(x.p * (1.f / 110.f), bend * (1.f / 20.f));
        light += (1.f - light) * wave_clamp(rim);
        base += 22.f * wave_hill(x.p * (1.f / 105.f), dy * (1.f / 31.f))
            + 73.f * wave_hill(x.p * (1.f / 46.f), dy * (1.f / 30.f)) / (1.f + .23f * x.p);
    }
    base += 14.f * light;
    float tint = x.fade * (.18f * sky + .48f * light);
    uint32_t background = sheet ? WAVE_GLASS + (uint32_t)(WAVE_GLASS_RANGE * tint + .5f) : (uint32_t)(base + .5f);
    if (light < .015f) return background;

    // Foreshortening and a local bend vary the pitch across each hill.
    const float pitch = 5.3f;
    const float diagonal = .70710678f;
    float depth = y.p * inv_extent;
    // FXC folds 1 / 5.3 at higher precision than C's 1.f / 5.3f. Use exact
    // operands so the subtraction in the rotated grid gets identical inputs.
    const float inv_pitch = 10.f / 53.f;
    float u = (x.p + WAVE_UA * a + WAVE_UB * b + WAVE_UC * c) * inv_pitch;
    float v = (y.p * (.92f + .125f * depth) + z) * inv_pitch;
    float s = (u + v) * diagonal;
    float t = (v - u) * diagonal;
    int i = (int)floorf(s + .5f), j = (int)floorf(t + .5f);
    uint32_t seed = wave_seed(i, j);
    float variation = (float)(seed & 255u) * (1.f / 255.f);
    float threshold = (float)((seed >> 8) & 255u) * (1.f / 255.f);
    float presence = wave_clamp((light - .38f * threshold) * 4.5f);
    if (presence == 0.f) return background;

    // Keep the jitter anchored to each point as it fades in and out.
    float ds = s - i + .06f * ((float)((seed >> 16) & 255u) * (1.f / 255.f) - .5f);
    float dt = t - j + .06f * ((float)(seed >> 24) * (1.f / 255.f) - .5f);
    float du = (ds - dt) * diagonal, dv = (ds + dt) * diagonal;
    float distance_pt = pitch * wave_distance(x, y, depth, du, dv);
    float energy = wave_clamp(light * (.75f + .32f * variation)) * wave_clamp(y.fade + .30f * rim) * presence;
    if (sheet) {
        // Widen the procedural point spread under the sheet instead of
        // blurring a second full-size texture. No foreground pixels enter it.
        float glow = wave_hill(distance_pt * (2.f * inv_pitch), 0.f);
        tint += .34f * x.fade * energy * glow;
        return WAVE_GLASS + (uint32_t)(WAVE_GLASS_RANGE * tint + .5f);
    }
    float radius = .14f + .65f * energy + .12f * variation;
    float core = wave_clamp(.5f + (radius - distance_pt) * scale);
    // The glow falls away within the cell, leaving dark gaps between dots.
    float halo = wave_hill(distance_pt / (1.4f + radius), 0.f);
    float coverage = core + (1.f - core) * .69f * energy * halo;
    return (uint32_t)(base + (WAVE_PEAK - base) * (energy * coverage) + .5f);
}
