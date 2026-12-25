static int view_max(int a, int b) { return a > b ? a : b; }
static int view_min(int a, int b) { return a < b ? a : b; }

static DWORD source_pixel(const Picture *pic, int x, int y) {
    DWORD value;
    const BYTE *src = pic->source ? pic->source : pic->pixels;
    memcpy(&value, src + 4 * (y * pic->w + x), 4);
    return pic->gif && !(value >> 24) ? 0 : value;
}

static double linear_channel(BYTE v) {
    double s = v / 255.0;
    return s <= 0.04045 ? s / 12.92 : pow((s + 0.055) / 1.055, 2.4);
}

static double luminance(DWORD c) {
    return 0.2126 * linear_channel(c >> 16) + 0.7152 * linear_channel(c >> 8) +
           0.0722 * linear_channel(c);
}

static double contrast_ratio(DWORD a, DWORD b) {
    double x = luminance(a) + 0.05, y = luminance(b) + 0.05;
    return x > y ? x / y : y / x;
}

static void format_oklch(DWORD color, wchar_t out[64]) {
    double r = linear_channel(color >> 16), g = linear_channel(color >> 8), b = linear_channel(color);
    double l = cbrt(0.4122214708*r + 0.5363325363*g + 0.0514459929*b);
    double m = cbrt(0.2119034982*r + 0.6806995451*g + 0.1073969566*b);
    double s = cbrt(0.0883024619*r + 0.2817188376*g + 0.6299787005*b);
    double light = 0.2104542553*l + 0.7936177850*m - 0.0040720468*s;
    double a = 1.9779984951*l - 2.4285922050*m + 0.4505937099*s;
    double z = 0.0259040371*l + 0.7827717662*m - 0.8086757660*s;
    double chroma = hypot(a, z);
    double hue = chroma < 1e-6 ? 0 : fmod(atan2(z, a) * 57.295779513 + 360, 360);
    swprintf(out, 64, L"oklch(%.2f%% %.4f %.2f)", light * 100, chroma, hue);
}

static int color_distance(DWORD a, DWORD b) {
    int d = 0;
    for (int i = 0; i < 32; i += 8) {
        int delta = abs((int)(BYTE)(a >> i) - (int)(BYTE)(b >> i));
        if (delta > d) d = delta;
    }
    return d;
}

// Estimate the background by the median brightness in a small patch.
// Prefer the strongest foreground stroke on light and dark backgrounds.
static DWORD text_color(const Picture *pic, POINT at) {
    int hist[256] = {0}, count = 0;
    DWORD colors[17*17];
    int levels[17*17];
    for (int y = view_max(0, at.y-8); y <= view_min((int)pic->h-1, at.y+8); ++y)
        for (int x = view_max(0, at.x-8); x <= view_min((int)pic->w-1, at.x+8); ++x) {
            DWORD c = source_pixel(pic, x, y);
            if (!(c >> 24)) continue;
            int level = (77*(BYTE)(c >> 16) + 150*(BYTE)(c >> 8) + 29*(BYTE)c) >> 8;
            ++hist[level];
            colors[count] = c;
            levels[count++] = level;
        }
    int median = 0, n = count / 2;
    while (median < 255 && (n -= hist[median]) >= 0) ++median;
    DWORD result = source_pixel(pic, at.x, at.y);
    int best = 0;
    for (int i = 0; i < count; ++i) {
        int score = abs(levels[i] - median);
        if (score > best) { best = score; result = colors[i]; }
    }
    return result;
}

static DWORD mean_color(const Picture *pic, RECT r) {
    uint64_t sum[4] = {0};
    UINT count = (r.right - r.left) * (r.bottom - r.top);
    for (int y = r.top; y < r.bottom; ++y)
        for (int x = r.left; x < r.right; ++x) {
            DWORD c = source_pixel(pic, x, y);
            for (int k = 0; k < 4; ++k) sum[k] += (BYTE)(c >> (8*k));
        }
    DWORD result = 0;
    for (int k = 0; k < 4; ++k)
        result |= (DWORD)((sum[k] + count/2) / count) << (8*k);
    return result;
}

// Compare adjacent samples so gradual changes never accumulate into an edge.
// The composited image hides RGB noise under transparent pixels; keep alpha
// as a fourth channel so a dark shape still has edges on a dark canvas.
static const int ruler_thresholds[] = {96, 64, 40, 24, 12, 8, 5, 3, 2, 1};
enum { RULER_LEVELS = ARRAYSIZE(ruler_thresholds) };

static int ruler_run(const DWORD *origin, int stride, int limit, int threshold) {
    int n = 0;
    while (n < limit && color_distance(*origin, origin[stride]) < threshold) {
        origin += stride;
        ++n;
    }
    return n;
}

static RECT measure_gap(const Picture *pic, POINT p) {
    int level = view_max(1, view_min(RULER_LEVELS, pic->ruler_level));
    int threshold = ruler_thresholds[level-1];
    int w = (int)pic->w, h = (int)pic->h;
    const DWORD *at = (const DWORD *)pic->pixels + p.y*w + p.x;
    return (RECT){
        p.x - ruler_run(at, -1, p.x, threshold),
        p.y - ruler_run(at, -w, p.y, threshold),
        p.x + 1 + ruler_run(at, 1, w-p.x-1, threshold),
        p.y + 1 + ruler_run(at, w, h-p.y-1, threshold)
    };
}
