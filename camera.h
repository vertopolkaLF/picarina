#include <math.h>

// Normalized source -> output: p' = p * scale - offset. Interpolate the
// transform itself so every point follows a straight line, including on
// a second click in the middle of an existing move.
typedef struct {
    double scale, x, y;
} View;
typedef struct {
    View from, to, view;
    POINT focus;
    double clicked;
    BOOL down;
} Camera;

static double ease(double t) {
    if (t <= 0) return 0;
    if (t >= 1) return 1;
    return t * t * t * (10 + t * (6 * t - 15));
}

static double offset(double point, double scale) {
    double target = point * scale - 0.5;
    return target < 0 ? 0 : target > scale - 1 ? scale - 1 : target;
}

static View between(View a, View b, double f) {
    if (f >= 1) return b;
    return (View){a.scale + (b.scale - a.scale) * f, a.x + (b.x - a.x) * f, a.y + (b.y - a.y) * f};
}

static View camera_view(Camera *cam, double time, POINT pt, BOOL down, int sw, int sh, BOOL zoom) {
    View full = {1, 0, 0};
    if (down && !cam->down && pt.x >= 0 && pt.x < sw && pt.y >= 0 && pt.y < sh) {
        cam->clicked = time;
        cam->focus = pt;
        cam->from = cam->view;
        double scale = 1.65;
        cam->to = (View){scale, offset((double)pt.x / sw, scale), offset((double)pt.y / sh, scale)};
    }
    cam->down = down;
    double age = time - cam->clicked;
    if (!zoom || age >= 2.15)
        cam->view = full;
    else if (age < 1.45)
        cam->view = between(cam->from, cam->to, ease(age / 0.58));
    else
        cam->view = between(cam->to, full, ease((age - 1.45) / 0.70));
    return cam->view;
}

// Sample at fractional source coordinates. Rounding a GDI crop to whole
// pixels causes visible stepping at the beginning and end of a slow zoom.
static inline DWORD interpolate(DWORD a, DWORD b, UINT f) {
    const DWORD mask = 0x00ff00ff;
    DWORD rb = ((a & mask) * (256 - f) + (b & mask) * f + 0x00800080) >> 8;
    DWORD ga = (((a >> 8) & mask) * (256 - f) + ((b >> 8) & mask) * f + 0x00800080);
    return (rb & mask) | (ga & ~mask);
}

typedef struct {
    int index;
    UINT weight;
} Tap;
static Tap tap(double at, int length) {
    if (at <= 0) return (Tap){0, 0};
    if (at >= length - 1) return (Tap){length - 2, 256};
    int i = (int)at;
    return (Tap){i, (UINT)((at - i) * 256 + 0.5)};
}

static void zoom_pixels(DWORD *dst, const DWORD *src, int w, int h, int sw, int sh, View v) {
    Tap columns[3840];
    for (int x = 0; x < w; x++)
        columns[x] = tap(((x + 0.5) / w + v.x) * sw / v.scale - 0.5, sw);
    for (int y = 0; y < h; y++) {
        Tap row = tap(((y + 0.5) / h + v.y) * sh / v.scale - 0.5, sh);
        const DWORD *top = src + (size_t)row.index * sw, *bottom = top + sw;
        for (int x = 0; x < w; x++) {
            Tap c = columns[x];
            DWORD a = interpolate(top[c.index], top[c.index + 1], c.weight);
            DWORD b = interpolate(bottom[c.index], bottom[c.index + 1], c.weight);
            *dst++ = interpolate(a, b, row.weight);
        }
    }
}

static POINT project(View v, POINT pt, int w, int h, int sw, int sh) {
    return (POINT){(LONG)lround((pt.x * v.scale / sw - v.x) * w),
                   (LONG)lround((pt.y * v.scale / sh - v.y) * h)};
}

static void click_ring(DWORD *dst, int w, int h, POINT center, double age) {
    double phase = age / 0.52;
    if (phase < 0 || phase >= 1) return;
    double radius = 10 + 34 * phase * (2 - phase);
    for (int dy = -48; dy <= 48; dy++) {
        int y = center.y + dy;
        if (y < 0 || y >= h) continue;
        for (int dx = -48; dx <= 48; dx++) {
            int x = center.x + dx;
            if (x < 0 || x >= w) continue;
            double edge = fabs(sqrt(dx * dx + dy * dy) - radius);
            if (edge >= 4) continue;
            DWORD *pixel = dst + y * w + x;
            double opacity = 1 - ease(phase);
            *pixel = interpolate(*pixel, 0x00102035, (UINT)(130 * opacity * ease(4 - edge)));
            *pixel = interpolate(*pixel, 0x00ffffff, (UINT)(255 * opacity * ease(2.5 - edge)));
        }
    }
}
