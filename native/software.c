// CPU backend for the Windows Blood UI host used by Picarina. The shell still
// owns windows, input, accessibility, animation, layout and DirectWrite shaping.
// One top-down BGRA DIB per surface, with no D3D device or swap chain.
#include <windows.h>
#include <stdlib.h>
#include "ui_win.h"
#include "../ui_clips.h"
#include "ui_icon_sheet.h"

extern void pp_bind_glyph_output(UiText *t, GlyphInst *output);

enum { IMAGE_SLOTS = 256, MAX_GLYPHS = 32768, MAX_CLIPS = UI_CLIP_CAP };
typedef blood_f32x4 Color;
typedef struct { int w, h; uint8_t *bgra; bool opaque; } Texture;
typedef struct { int l, t, r, b; } Bounds;
typedef struct { Color rect, radii; bool rounded; } Mask;
typedef struct { uint32_t count, pixel; } Span;

// The ambient background is made of large, static, translucent triangles.
// Save its flat stretches rather than keeping another full-size DIB around.
typedef struct {
    QuadInst base;
    TriInst *triangles;
    unsigned count, used;
    Span *spans;
} Background;

struct UiGpu {
    HWND window;
    HDC dc;
    HBITMAP bitmap;
    HGDIOBJ previous;
    uint32_t *pixels;
    int w, h;
    float scale;
    bool layered, ready;
    UiText *text;
    GlyphInst *glyphs;
    ClipRect *clips;
    uint32_t clip_count;
    Texture image[IMAGE_SLOTS + 1], external[UI_MAX_EXTERNAL + 1];
    float linear[256];
    uint8_t srgb[4097];
    Background background;
};

static inline float low(float a, float b) { return a < b ? a : b; }
static inline float high(float a, float b) { return a > b ? a : b; }
static inline float sat(float a) { return low(high(a, 0.f), 1.f); }
static inline float sq(float v) { return v * v; }

// Blood's binary16 fields can be either _Float16 or uint16_t vectors.
// Decode the packed bytes explicitly so no F16C instruction is required.
static float half_value(uint16_t v) {
    int exponent = (v >> 10) & 31;
    uint32_t bits = (uint32_t)(exponent + 112) << 23 | (v & 1023u) << 13;
    float f;
    memcpy(&f, &bits, 4);
    if (!exponent) f = (v & 1023u) * 0x1p-24f;
    if (exponent == 31) f = 0;
    return v & 32768 ? -f : f;
}
static Color unpack(blood_f16x4 v) {
    uint16_t a[4];
    memcpy(a, &v, sizeof a);
    return (Color){half_value(a[0]), half_value(a[1]), half_value(a[2]), half_value(a[3])};
}

static inline unsigned encode(const UiGpu *g, float v) {
    return g->srgb[(int)(sat(v) * 4096.f + .5f)];
}
static inline uint32_t pack(const UiGpu *g, Color c) {
    return (unsigned)(sat(c[3]) * 255.f + .5f) << 24 | encode(g,c[0]) << 16 |
           encode(g,c[1]) << 8 | encode(g,c[2]);
}
// Match the sRGB render target: source-over in premultiplied linear light.
// A layered HWND needs premultiplication in sRGB, done once before presentation.
static inline void over(const UiGpu *g, uint32_t *p, Color c) {
    if (c[3] <= .0005f) return;
    if (c[3] < .9999f) {
        uint32_t d = *p;
        Color dst = {g->linear[(d >> 16) & 255], g->linear[(d >> 8) & 255],
                     g->linear[d & 255], (float)(d >> 24) * (1.f / 255.f)};
        c += dst * (1.f - c[3]);
    }
    *p = pack(g,c);
}

static Mask mask_for(const UiGpu *g, uint32_t ix, Color fallback) {
    Color r = fallback, radii = {0};
    if (ix < g->clip_count) {
        r = g->clips[ix].rect;
        radii = g->clips[ix].radii * g->scale;
    }
    if (r[0] == 0 && r[1] == 0 && r[2] == 0 && r[3] == 0)
        return (Mask){.rect = {0,0,(float)g->w,(float)g->h}};
    r *= g->scale;
    r[2] += r[0]; r[3] += r[1];
    return (Mask){r, radii, radii[0] > 0 || radii[1] > 0 || radii[2] > 0 || radii[3] > 0};
}
static Mask instance_mask(const UiGpu *g, uint32_t flags, Color clip) {
    return mask_for(g, flags & UI_FLAG_CLIP_INDEX ? flags >> 16 : UI_NO_CLIP, clip);
}
static Bounds bounds(const UiGpu *g, Mask m, float l, float t, float r, float b) {
    return (Bounds){
        (int)low(g->w, high(0, high(l,m.rect[0]) + .5f)),
        (int)low(g->h, high(0, high(t,m.rect[1]) + .5f)),
        (int)low(g->w, high(0, low(r,m.rect[2]) + .5f)),
        (int)low(g->h, high(0, low(b,m.rect[3]) + .5f))};
}
static inline float corner(float x, float y, float r) {
    if (x >= r || y >= r) return 1.f;
    return sat(.5f + r - sqrtf(sq(r-x) + sq(r-y)));
}
static inline float coverage(const Mask *m, float x, float y) {
    if (!m->rounded) return 1.f;
    float l = x - m->rect[0], t = y - m->rect[1], r = m->rect[2] - x, b = m->rect[3] - y;
    return low(low(corner(l,t,m->radii[0]), corner(r,t,m->radii[1])),
               low(corner(r,b,m->radii[2]), corner(l,b,m->radii[3])));
}

static inline float distance_box(float x, float y, float hw, float hh, Color radii, bool smooth) {
    float r = low(radii[y > 0 ? (x > 0 ? 2 : 3) : (x > 0 ? 1 : 0)], low(hw,hh));
    float dx = fabsf(x) - hw, dy = fabsf(y) - hh;
    if (dx <= -r || dy <= -r) return high(dx, dy);
    dx += r; dy += r;
    if (smooth && r > 1.5f && r < .95f * low(hw,hh)) {
        float t = sat((r / low(hw,hh) - .55f) * 2.5f);
        float power = 2.7f - .7f * t * t * (3.f - 2.f * t);
        return powf(powf(dx,power) + powf(dy,power), 1.f / power) - r;
    }
    return sqrtf(dx*dx + dy*dy) - r;
}

static void quad(UiGpu *g, const QuadInst *q) {
    Color rect = q->rect * g->scale, radius = unpack(q->radii) * g->scale;
    Color fill = unpack(q->fill), ink = unpack(q->second_ink), shadow = unpack(q->shadow);
    float bw = unpack(q->border)[0] * g->scale;
    float hw = rect[2] * .5f, hh = rect[3] * .5f, cx = rect[0] + hw, cy = rect[1] + hh;
    if (hw <= 0 || hh <= 0) return;
    bool rounded = radius[0] > 0 || radius[1] > 0 || radius[2] > 0 || radius[3] > 0;
    bool sh = q->kind == 0 && shadow[0] > .01f && shadow[3] > .001f;
    bool gradient = q->kind == 5, vertical = gradient && shadow[0] > .5f;
    float sigma = shadow[0] * g->scale, offset = shadow[1] * g->scale;
    float pad = sh ? 2.4f*sigma + fabsf(offset) + 2 : rounded ? 1 : 0;
    Mask m = instance_mask(g, q->flags, q->clip);
    Bounds b = bounds(g,m,cx-hw-pad,cy-hh-pad,cx+hw+pad,cy+hh+pad);
    if (b.r <= b.l || b.b <= b.t) return;
    float edge = high(high(radius[0],radius[1]),high(radius[2],radius[3])) + bw + 1;
    int left = (int)high(b.l, low(b.r, cx - hw + edge));
    int right = (int)high(b.l, low(b.r, cx + hw - edge));
    if (m.rounded) {
        left = (int)low(b.r,high(left,m.rect[0]+high(m.radii[0],m.radii[3])+1));
        right = (int)high(b.l,low(right,m.rect[2]-high(m.radii[1],m.radii[2])-1));
    }
    if ((gradient && !vertical) || q->kind == 4 || sh) right = left;
    for (int y = b.t; y < b.b; ++y) {
        uint32_t *row = g->pixels + (size_t)y*g->w;
        float dy = y + .5f - cy;
        Color base = vertical ? fill + (ink-fill)*sat(.5f + dy/(2*hh)) : fill;
        // Opaque constant stretches cover most of the settings window.
        bool solid = right > left && fabsf(dy) + bw + 1.f < hh;
        for (int x = b.l; x < b.r; ++x) {
            if (solid && x == left) {
                if (base[3] >= 1.f) {
                    uint32_t px = pack(g,base);
                    for (; x < right; x++) row[x] = px;
                } else if (base[3] <= .0005f) {
                    x = right;
                } else {
                    // A translucent row over the dithered wave sees the same
                    // handful of colors many times. Reuse exact blends within
                    // this row only (the gradient changes on the next row).
                    uint64_t cache[64] = {0};
                    while (x < right) {
                        uint32_t src = row[x];
                        unsigned slot = (src * 2654435769u) >> 26;
                        uint64_t entry = cache[slot];
                        uint32_t dst = (uint32_t)entry;
                        if (!src || (entry >> 32) != src) {
                            dst = src;
                            over(g,&dst,base);
                            cache[slot] = (uint64_t)src << 32 | dst;
                        }
                        do row[x++] = dst; while (x < right && row[x] == src);
                    }
                }
                if (x == b.r) break;
            }
            float dx = x + .5f - cx;
            float mask = coverage(&m,x+.5f,y+.5f);
            if (q->kind == 4) {
                float v = sq(dx/hw) + sq(dy/hh);
                if (v >= 1) continue;
                float k = .5f / sq(shadow[0] > .01f ? shadow[0] : .45f);
                float fade = (expf(-k*v)-expf(-k)) / high(.00001f,1.f-expf(-k));
                over(g,row+x,fill*(fade*(1-v)*mask));
                continue;
            }
            float d = distance_box(dx,dy,hw,hh,radius,q->flags & 1);
            float cover = rounded ? sat(.5f-d) : d <= 0;
            float ring = bw > 0 ? sat(cover - sat(.5f-d-bw)) : 0;
            Color src;
            if (gradient) {
                Color grad = vertical ? base : fill + (ink-fill)*sat(.5f + dx/(2*hw));
                float rim = sat(shadow[1]*ring);
                src = grad * high(cover - rim,0) + (Color){rim,rim,rim,rim};
            } else {
                src = ink * ring + base * high(cover - ink[3]*ring,0);
            }
            if (sh && src[3] < 1.f) {
                float sd = distance_box(dx,dy-offset,hw,hh,radius,false);
                src[3] += (1.f-src[3]) * .5f * erfcf(.707107f*sd/sigma) * shadow[3];
            }
            over(g,row+x,src*mask);
        }
    }
}


static void triangle(UiGpu *g, const TriInst *tri) {
    float x[3] = {tri->a[0]*g->scale,tri->b[0]*g->scale,tri->c[0]*g->scale};
    float y[3] = {tri->a[1]*g->scale,tri->b[1]*g->scale,tri->c[1]*g->scale};
    float area = (x[1]-x[0])*(y[2]-y[0]) - (x[2]-x[0])*(y[1]-y[0]);
    if (fabsf(area) < .00001f) return;
    Mask m = mask_for(g,tri->meta[0],(Color){0});
    Bounds b = bounds(g,m,low(x[0],low(x[1],x[2]))-1,low(y[0],low(y[1],y[2]))-1,
                          high(x[0],high(x[1],x[2]))+1,high(y[0],high(y[1],y[2]))+1);
    float dx[3], dy[3], inv[3], sign = area > 0 ? 1.f : -1.f;
    bool top_left[3];
    for (int k = 0; k < 3; k++) {
        dx[k] = (x[(k+1)%3]-x[k])*sign;
        dy[k] = (y[(k+1)%3]-y[k])*sign;
        inv[k] = 1.f / high(.00001f,sqrtf(sq(dx[k])+sq(dy[k])));
        top_left[k] = dy[k] < 0 || (dy[k] == 0 && dx[k] > 0);
    }
    Color a = unpack(tri->ink_a), v = unpack(tri->ink_b), c = unpack(tri->ink_c);
    for (int j = b.t; j < b.b; ++j) {
        uint32_t *row = g->pixels + (size_t)j*g->w;
        for (int i = b.l; i < b.r; ++i) {
            float d[3], alpha = 1.f;
            for (int k = 0; k < 3; k++) {
                float f = dx[k]*(j+.5f-y[k])-dy[k]*(i+.5f-x[k]);
                if (tri->meta[1] & (8u << k)) {
                    if (f < 0 || (f == 0 && !top_left[k])) { alpha = 0; break; }
                } else {
                    alpha = low(alpha,.5f+f*inv[k]);
                    if (alpha <= 0) break;
                }
                d[k] = high(0,f);
            }
            if (alpha <= 0) continue;
            alpha *= coverage(&m,i+.5f,j+.5f) / high(.00001f,d[0]+d[1]+d[2]);
            over(g,row+i,(a*d[1]+v*d[2]+c*d[0])*alpha);
        }
    }
}

// Picarina uses canvas lines for control outlines and separators. Subdivide
// curved segments once per shape and union their coverage before blending.
static void stroke(UiGpu *g, const StrokeInst *s) {
    Mask m = mask_for(g,s->meta[0],(Color){0});
    Color ctrl = s->ctrl*g->scale, end = s->end_w*g->scale;
    Color ink = unpack(s->ink), arc = unpack(s->arc);
    bool circle = s->meta[3] == 2, round_ends = s->meta[2] & 1;
    float bend = fabsf(ctrl[0]-2*ctrl[2]+end[0])+fabsf(ctrl[1]-2*ctrl[3]+end[1]);
    int steps = circle ? 48 : (int)low(48,1+sqrtf(bend));
    float x[49], y[49], inv[48], l = g->w, t = g->h, r = 0, bot = 0;
    for (int k = 0; k <= steps; k++) {
        float u = arc[0] + (arc[1]-arc[0])*(float)k/steps, v = 1-u;
        if (circle) {
            float angle = v*s->ctrl[2] + u*s->ctrl[3];
            x[k] = ctrl[0] + end[0]*cosf(angle);
            y[k] = ctrl[1] + end[0]*sinf(angle);
        } else {
            x[k] = v*v*ctrl[0] + 2*v*u*ctrl[2] + u*u*end[0];
            y[k] = v*v*ctrl[1] + 2*v*u*ctrl[3] + u*u*end[1];
        }
        l = low(l,x[k]); t = low(t,y[k]); r = high(r,x[k]); bot = high(bot,y[k]);
        if (k) inv[k-1] = 1.f / high(.000001f,sq(x[k]-x[k-1])+sq(y[k]-y[k-1]));
    }
    float pad = end[2]+1;
    Bounds b = bounds(g,m,l-pad,t-pad,r+pad,bot+pad);
    for (int j = b.t; j < b.b; ++j) {
        uint32_t *row = g->pixels + (size_t)j*g->w;
        for (int i = b.l; i < b.r; ++i) {
            float best = pad*pad, along = 0;
            for (int k = 0; k < steps; k++) {
                float dx = x[k+1]-x[k], dy = y[k+1]-y[k];
                float px = i+.5f-x[k], py = j+.5f-y[k];
                float u = (dx*px + dy*py)*inv[k];
                if (!round_ends && ((!k && u < 0) || (k == steps-1 && u > 1))) continue;
                u = sat(u);
                float d = sq(px-u*dx)+sq(py-u*dy);
                if (d < best) { best = d; along = (k+u)/steps; }
            }
            float alpha = sat(.5f + (end[2]-sqrtf(best))/.75f);
            if (arc[2] > .01f) alpha *= sq(sat(along*(arc[1]-arc[0])*end[3]/arc[2]));
            over(g,row+i,ink*(alpha*coverage(&m,i+.5f,j+.5f)));
        }
    }
}

static inline Color texel(const UiGpu *g, const Texture *img, int x, int y) {
    const uint8_t *p = img->bgra + 4*((size_t)y*img->w + x);
    return (Color){g->linear[p[2]], g->linear[p[1]], g->linear[p[0]], p[3]*(1.f/255.f)};
}
static void image_rect(UiGpu *g, const ImageInst *inst) {
    unsigned id = inst->image;
    bool packed = (id & 0xc0000000u) == 0x40000000u;
    if (packed) id = pp_icon_slot(id);
    Texture *img = NULL;
    if (id <= IMAGE_SLOTS) img = &g->image[id];
    if ((id & UI_IMAGE_EXTERNAL) && (id & ~UI_IMAGE_EXTERNAL) <= UI_MAX_EXTERNAL)
        img = &g->external[id & ~UI_IMAGE_EXTERNAL];
    if (!img || !img->bgra) return;
    Color r = inst->rect * g->scale, uv = inst->uv, tint = unpack(inst->tint);
    Color ink = {0};
    bool palette = pp_palette_icon(inst->image);
    if (packed) {
        if (!pp_icon_cell(inst->image, img->w, img->h, &uv)) return;
        if (palette) {
            int index = (inst->image >> 11) & 511u;
            if (index >= img->w || img->h < 256) return;
            ink = texel(g, img, index, 255);
        }
    }
    if (r[2] <= 0 || r[3] <= 0) return;
    Mask m = instance_mask(g,inst->flags,inst->clip);
    Bounds b = bounds(g,m,r[0],r[1],r[0]+r[2],r[1]+r[3]);
    if (b.l >= b.r || b.t >= b.b) return;
    bool plain = !m.rounded && uv[0] == 0 && uv[1] == 0 && uv[2] == 1 && uv[3] == 1 &&
        tint[0] == 1 && tint[1] == 1 && tint[2] == 1 && tint[3] == 1;
    // The settings backdrop is generated at device resolution. Its logical
    // bounds may round by half a device pixel at fractional DPI. Copy it
    // directly instead of bilinear sampling and blending four texels per pixel.
    if (plain && img->opaque && img->w == g->w && img->h == g->h &&
        b.l == 0 && b.t == 0 && b.r == g->w && b.b == g->h &&
        r[0] == 0 && r[1] == 0 && fabsf(r[2]-g->w) <= .5f && fabsf(r[3]-g->h) <= .5f) {
        memcpy(g->pixels, img->bgra, (size_t)g->w*g->h*4);
        return;
    }
    // The viewer has already filtered the filmstrip to its final size.
    // Copy opaque tiles, skip transparent gaps and blend only partial alpha.
    if (plain && r[2] == img->w && r[3] == img->h && r[0] == floorf(r[0]) && r[1] == floorf(r[1])) {
        int x = b.l - (int)r[0], width = b.r - b.l;
        for (int j = b.t; j < b.b; ++j) {
            int y = j - (int)r[1];
            const uint8_t *src = img->bgra + 4*((size_t)y*img->w + x);
            uint32_t *dst = g->pixels + (size_t)j*g->w + b.l;
            if (img->opaque) {
                memcpy(dst, src, (size_t)width*4);
                continue;
            }
            for (int i = 0; i < width; ++i) {
                uint8_t a = src[4*i+3];
                if (a == 255) memcpy(dst+i, src+4*i, 4);
                else if (a) {
                    Color c = texel(g, img, x+i, y);
                    over(g, dst+i, (Color){c[0]*c[3], c[1]*c[3], c[2]*c[3], c[3]});
                }
            }
        }
        return;
    }
    // Pixel inspection on pins can opt out of smoothing. Only change
    // the full-window bitmap, never the command strip or its SVG icons.
    bool nearest = g->window && r[0] == 0 && r[1] == 0 &&
        fabsf(r[2]-g->w) <= .5f && fabsf(r[3]-g->h) <= .5f &&
        GetPropW(g->window, L"Picarina.Nearest");
    float du = (uv[2]-uv[0])*img->w/r[2], dv = (uv[3]-uv[1])*img->h/r[3];
    for (int j = b.t; j < b.b; j++) {
        uint32_t *row = g->pixels + (size_t)j*g->w;
        float v = low(img->h-1,high(0,uv[1]*img->h+(j+.5f-r[1])*dv-.5f));
        if (nearest) v = floorf(v + .5f);
        int y = (int)v, y2 = y+1 < img->h ? y+1 : y;
        v -= y;
        for (int i = b.l; i < b.r; i++) {
            float u = low(img->w-1,high(0,uv[0]*img->w+(i+.5f-r[0])*du-.5f));
            if (nearest) u = floorf(u + .5f);
            int x = (int)u, x2 = x+1 < img->w ? x+1 : x;
            u -= x;
            Color a = texel(g,img,x,y)*(1.f-u)+texel(g,img,x2,y)*u;
            Color z = texel(g,img,x,y2)*(1.f-u)+texel(g,img,x2,y2)*u;
            Color c = a*(1.f-v)+z*v;
            float alpha = c[3];
            if (palette) c = ink;
            c *= alpha; c[3] = alpha;
            over(g,row+i,c*tint*coverage(&m,i+.5f,j+.5f));
        }
    }
}


// DirectWrite already rasterized and cached glyphs. Sample the same atlas at
// pixel positions, including the subpixel shift and light/dark ink correction.
static float corrected(const UiGpu *g, float a, float ink, float target, float bg) {
    int base = (int)(bg*255.f+.5f);
    float delta = ink - g->linear[base];
    if (fabsf(delta) < .02f) return a;
    int v = (int)(base + (target-base)*a + .5f);
    return sat((g->linear[v] - g->linear[base])/delta);
}
static void glyphs(UiGpu *g, uint32_t count) {
    const uint8_t *atlas = ui_text_atlas(g->text);
    if (!atlas) return;
    // Consecutive glyphs normally share ink and polarity.
    Color ink = {0};
    unsigned prev = UINT_MAX;
    float table[256];
    for (uint32_t i = 0; i < count; ++i) {
        const GlyphInst *a = g->glyphs + i;
        Color c = unpack(a->color);
        if (c[3] <= 0) continue;
        unsigned pol = a->clip_ix >> 30;
        if (prev != pol || memcmp(&ink,&c,sizeof c)) {
            ink = c; prev = pol;
            float lum = sat((.2126f*c[0]+.7152f*c[1]+.0722f*c[2])/c[3]);
            float target = encode(g,lum);
            float t = sat((target/255.f-.35f)/.3f);
            float mix = pol == 1 ? 0 : pol == 2 ? 1 : t*t*(3.f-2.f*t);
            for (int n = 0; n < 256; ++n) {
                float alpha = n/255.f;
                float light = corrected(g,alpha,lum,target,.94f);
                float dark = corrected(g,alpha,lum,target,.06f);
                table[n] = light + mix*(dark-light);
            }
        }
        uint16_t sz[2], uv[2];
        memcpy(sz,&a->size,4); memcpy(uv,&a->uv_pos,4);
        int w = (int)half_value(sz[0]), h = (int)half_value(sz[1]);
        int u = (int)(half_value(uv[0])*UI_ATLAS_DIM), v = (int)(half_value(uv[1])*UI_ATLAS_DIM);
        if (w <= 0 || h <= 0 || u < 0 || v < 0 || u+w > (int)UI_ATLAS_DIM || v+h > (int)UI_ATLAS_DIM) continue;
        int x = (int)floorf(a->pos[0]), y = (int)floorf(a->pos[1]);
        float fx = a->pos[0]-x, fy = a->pos[1]-y;
        unsigned slot = a->clip_ix & 65535, feather = (a->clip_ix >> 16) & 16383;
        Mask m = mask_for(g,slot,(Color){0});
        Bounds b = bounds(g,m,x,y,x+w+(fx>0),y+h+(fy>0));
        const uint8_t *src = atlas + (size_t)v*UI_ATLAS_DIM + u;
        for (int j = b.t; j < b.b; ++j) {
            uint32_t *row = g->pixels + (size_t)j*g->w;
            int sy = j-y;
            float fade = 1;
            if (feather && slot < g->clip_count)
                fade = sat(low(j+.5f-m.rect[1],m.rect[3]-j-.5f)*64.f/(feather*g->scale));
            for (int k = b.l; k < b.r; ++k) {
                int sx = k-x;
                size_t off = (size_t)sy*UI_ATLAS_DIM+sx;
                float a0 = sx < w && sy < h ? src[off] : 0;
                if (fx && sy < h) a0 += ((sx ? src[off-1] : 0)-a0)*fx;
                if (fy) {
                    float a1 = sy && sx < w ? src[off-UI_ATLAS_DIM] : 0;
                    if (fx && sy) a1 += ((sx ? src[off-UI_ATLAS_DIM-1] : 0)-a1)*fx;
                    a0 += (a1-a0)*fy;
                }
                if (a0 >= .5f) over(g,row+k,c*(table[(int)(a0+.5f)]*fade*coverage(&m,k+.5f,j+.5f)));
            }
        }
    }
}

static bool store(Texture *dst, const uint8_t *src, uint64_t len, uint32_t w,
                  uint32_t h, uint32_t stride, bool bgra) {
    if (!src || !w || !h || w > 16384 || h > 16384) return false;
    if (stride < w*4) stride = w*4;
    if (len < (uint64_t)stride*h) return false;
    uint8_t *buf = malloc((size_t)w*h*4);
    if (!buf) return false;
    // Normalize once at upload. The DIB and all stored textures now share
    // channel order. Preserve straight alpha for the general sampler.
    uint32_t opaque = UINT32_MAX;
    for (unsigned y = 0; y < h; y++) {
        const uint8_t *in = src + (size_t)y*stride;
        uint32_t *out = (uint32_t *)buf + (size_t)y*w;
        for (unsigned x = 0; x < w; x++) {
            uint32_t pixel;
            memcpy(&pixel, in + x*4, sizeof pixel);
            opaque &= pixel;
            out[x] = bgra ? pixel : (pixel & 0xff00ff00u) |
                ((pixel & 0xffu) << 16) | ((pixel >> 16) & 0xffu);
        }
    }
    free(dst->bgra);
    *dst = (Texture){(int)w,(int)h,buf,(opaque >> 24) == 255};
    return true;
}
uint32_t ui_gpu_upload_image(UiGpu *g, uint32_t id, const uint8_t *rgba, uint64_t len,
                             uint32_t w, uint32_t h) {
    if (!g) return 0;
    if (!id) for (id = 1; id <= IMAGE_SLOTS && g->image[id].bgra; ++id) {}
    return id <= IMAGE_SLOTS && store(g->image+id,rgba,len,w,h,0,false) ? id : 0;
}
void ui_gpu_release_image(UiGpu *g, uint32_t id) {
    if (g && id && id <= IMAGE_SLOTS) {
        free(g->image[id].bgra);
        g->image[id] = (Texture){0};
    }
}
bool ui_gpu_upload_external_pixels(UiGpu *g, uint32_t slot, const uint8_t *pixels, uint64_t len,
                                   uint32_t w, uint32_t h, uint32_t stride, uint32_t order) {
    return g && slot && slot <= UI_MAX_EXTERNAL &&
        store(g->external+slot,pixels,len,w,h,stride,order == PixelOrder_Bgra8);
}
bool ui_gpu_clear_external_texture(UiGpu *g, uint32_t slot) {
    if (!g || !slot || slot > UI_MAX_EXTERNAL) return false;
    free(g->external[slot].bgra);
    g->external[slot] = (Texture){0};
    return true;
}


static void clear_background(Background *bg) {
    free(bg->triangles);
    free(bg->spans);
    *bg = (Background){0};
}

// Cache only a self-contained, unclipped first band. Every input is compared
// byte-for-byte. A different viewport or scale invalidates the cache on resize.
static unsigned background_count(const UiGpu *g, const QuadInst *q, unsigned nq,
                                 const TriInst *tri, unsigned nt) {
    if (g->layered || !nq || g->w*g->h < 250000 || ui_draw_band(q->flags) ||
        (q->flags & (UI_FLAG_CLIP_INDEX | UI_FLAG_OVERLAY))) return 0;
    for (unsigned i = 1; i < nq; ++i)
        if (!ui_draw_band(q[i].flags) && !(q[i].flags & UI_FLAG_OVERLAY)) return 0;
    unsigned n = 0;
    while (n < nt && !ui_tri_band(tri+n) && tri[n].meta[0] == UI_NO_CLIP &&
           !(tri[n].meta[1] & UI_FLAG_OVERLAY)) ++n;
    return n >= 24 ? n : 0;
}
static bool restore_background(UiGpu *g, const QuadInst *q, const TriInst *tri, unsigned n) {
    Background *bg = &g->background;
    if (!n || !bg->used || bg->count != n || memcmp(&bg->base,q,sizeof *q) ||
        memcmp(bg->triangles,tri,n*sizeof *tri)) return false;
    uint32_t *p = g->pixels;
    for (unsigned i = 0; i < bg->used; ++i) {
        Span span = bg->spans[i];
        for (unsigned j = 0; j < span.count; ++j) *p++ = span.pixel;
    }
    return true;
}
static void save_background(UiGpu *g, const QuadInst *q, const TriInst *tri, unsigned n) {
    Background *bg = &g->background;
    clear_background(bg);
    if (!n) return;
    enum { MAX_SPANS = 262144 };
    bg->spans = malloc(MAX_SPANS*sizeof(Span));
    bg->triangles = malloc(n*sizeof *tri);
    if (!bg->spans || !bg->triangles) { clear_background(bg); return; }
    bg->base = *q;
    memcpy(bg->triangles,tri,n*sizeof *tri);
    bg->count = n;
    for (int i = 0, end = g->w*g->h; i < end;) {
        if (bg->used == MAX_SPANS) { clear_background(bg); return; }
        int start = i;
        uint32_t v = g->pixels[i++];
        while (i < end && g->pixels[i] == v) ++i;
        bg->spans[bg->used++] = (Span){(unsigned)(i-start),v};
    }
    Span *compact = realloc(bg->spans,bg->used*sizeof(Span));
    if (compact) bg->spans = compact;
}

bool ui_gpu_resize(UiGpu *g, uint32_t width, uint32_t height, float scale) {
    if (!g || !(scale > 0)) return false;
    int w = (int)low(16384,high(1,width*scale+.5f));
    int h = (int)low(16384,high(1,height*scale+.5f));
    if (w != g->w || h != g->h) {
        BITMAPINFO info = {.bmiHeader = {
            .biSize = sizeof(BITMAPINFOHEADER), .biWidth = w, .biHeight = -h,
            .biPlanes = 1, .biBitCount = 32, .biCompression = BI_RGB}};
        void *pixels = NULL;
        HBITMAP bitmap = CreateDIBSection(g->dc,&info,DIB_RGB_COLORS,&pixels,NULL,0);
        if (!bitmap) return false;
        HGDIOBJ old = SelectObject(g->dc,bitmap);
        if (!old || old == HGDI_ERROR) { DeleteObject(bitmap); return false; }
        if (!g->bitmap) g->previous = old;
        else DeleteObject(g->bitmap);
        g->bitmap = bitmap;
        g->pixels = pixels;
        g->w = w; g->h = h;
        g->ready = false;
        clear_background(&g->background);
    }
    if (scale != g->scale) {
        clear_background(&g->background);
        ui_text_set_scale(g->text,scale);
    }
    g->scale = scale;
    return true;
}

UiGpu *ui_gpu_create(const UiWinSurface *surface, uint32_t w, uint32_t h, float scale) {
    UiGpu *g = calloc(1,sizeof *g);
    if (!g) return NULL;
    g->window = surface->hwnd;
    g->layered = g->window && (GetWindowLongPtrW(g->window,GWL_EXSTYLE) & WS_EX_LAYERED);
    g->dc = CreateCompatibleDC(NULL);
    g->text = ui_text_create(scale);
    // The packaged DirectWrite host commits only the rows of glyphs it emits.
    g->glyphs = VirtualAlloc(NULL, MAX_GLYPHS*sizeof(GlyphInst), MEM_RESERVE, PAGE_READWRITE);
    g->clips = malloc(MAX_CLIPS*sizeof(ClipRect));
    if (!g->dc || !g->text || !g->glyphs || !g->clips || !ui_gpu_resize(g,w,h,scale)) {
        ui_gpu_destroy(g);
        return NULL;
    }
    pp_bind_glyph_output(g->text, g->glyphs);
    for (unsigned i = 0; i < 256; i++) g->linear[i] = ui_win_srgb_to_lin((uint8_t)i);
    for (unsigned i = 0; i <= 4096; i++) {
        float v = i/4096.f;
        float srgb = v <= .0031308f ? 12.92f*v : 1.055f*powf(v,1.f/2.4f)-.055f;
        g->srgb[i] = (uint8_t)(srgb*255+.5f);
    }
    return g;
}
void ui_gpu_destroy(UiGpu *g) {
    if (!g) return;
    if (g->previous) SelectObject(g->dc,g->previous);
    if (g->bitmap) DeleteObject(g->bitmap);
    if (g->dc) DeleteDC(g->dc);
    if (g->text) ui_text_destroy(g->text);
    for (unsigned i = 1; i <= IMAGE_SLOTS; ++i) ui_gpu_release_image(g,i);
    for (unsigned i = 1; i <= UI_MAX_EXTERNAL; ++i) ui_gpu_clear_external_texture(g,i);
    clear_background(&g->background);
    if (g->glyphs) VirtualFree(g->glyphs, 0, MEM_RELEASE);
    free(g->clips); free(g);
}
void pp_software_paint(UiGpu *g, HDC dc, const RECT *r) {
    if (!g->ready || g->layered) return;
    BitBlt(dc,r->left,r->top,r->right-r->left,r->bottom-r->top,g->dc,r->left,r->top,SRCCOPY);
}
static void present(UiGpu *g) {
    if (g->layered) {
        for (int i = 0; i < g->w*g->h; i++) {
            uint32_t v = g->pixels[i];
            unsigned a = v >> 24;
            if (!a) { g->pixels[i] = 0; continue; }
            if (a == 255) continue;
            float k = 255.f/a;
            uint32_t r = (encode(g,g->linear[(v>>16)&255]*k)*a+127)/255;
            uint32_t b = (encode(g,g->linear[v&255]*k)*a+127)/255;
            uint32_t green = (encode(g,g->linear[(v>>8)&255]*k)*a+127)/255;
            g->pixels[i] = a << 24 | r << 16 | green << 8 | b;
        }
        SIZE size = {g->w, g->h};
        POINT origin = {0};
        BLENDFUNCTION blend = {AC_SRC_OVER,0,255,AC_SRC_ALPHA};
        UpdateLayeredWindow(g->window,NULL,NULL,&size,g->dc,&origin,0,&blend,ULW_ALPHA);
    } else {
        HDC dc = GetDC(g->window);
        if (!dc) return;
        RECT r = {0,0,g->w,g->h};
        pp_software_paint(g,dc,&r);
        ReleaseDC(g->window,dc);
    }
}

uint64_t ui_gpu_render(UiGpu *g, const QuadInst *quads, uint32_t nq, const TriInst *tris, uint32_t nt,
                       const TextRun *runs, uint32_t nr, const uint8_t *text, uint64_t bytes,
                       const StrokeInst *strokes, uint32_t ns, const ImageInst *images, uint32_t ni,
                       const ClipRect *clips, uint32_t nc, float sidebar, uint64_t flags) {
    (void)sidebar;
    if (!g || nc > MAX_CLIPS) return 0;
    LARGE_INTEGER start, end, freq;
    QueryPerformanceCounter(&start);
    GdiFlush();
    unsigned prefix = background_count(g,quads,nq,tris,nt);
    bool reused = restore_background(g,quads,tris,prefix);
    if (g->layered) memset(g->pixels,0,(size_t)g->w*g->h*4);
    else if (!reused) for (int i = 0; i < g->w*g->h; ++i) g->pixels[i] = 0xff161618;
    if (nc) memcpy(g->clips,clips,nc*sizeof *clips);
    g->clip_count = nc;
    ui_text_begin_frame(g->text);
    uint32_t bands[8] = {0};
    for (unsigned i = 0; i < nq; ++i) ui_band_mask_set(bands,ui_draw_band(quads[i].flags));
    for (unsigned i = 0; i < nt; ++i) ui_band_mask_set(bands,ui_tri_band(tris+i));
    for (unsigned i = 0; i < ni; ++i) ui_band_mask_set(bands,ui_draw_band(images[i].flags));
    for (unsigned i = 0; i < ns; ++i) ui_band_mask_set(bands,ui_stroke_band(strokes+i));
    for (unsigned i = 0; i < nr; ++i) ui_band_mask_set(bands,ui_run_band(runs+i));
    for (unsigned pass = 0; pass < 2; pass++) {
        unsigned layer = pass ? UI_FLAG_OVERLAY : 0;
        for (unsigned b = ui_band_mask_next(bands,0); b <= UI_MAX_DRAW_BAND; b = ui_band_mask_next(bands,b+1)) {
            for (unsigned i = reused ? 1 : 0; i < nq; ++i)
                if ((quads[i].flags & UI_FLAG_OVERLAY) == layer && ui_draw_band(quads[i].flags) == b)
                    quad(g,quads+i);
            if (!pass && !b && prefix && !reused) {
                for (unsigned i = 0; i < prefix; ++i) triangle(g,tris+i);
                save_background(g,quads,tris,prefix);
            }
            for (unsigned i = prefix; i < nt; ++i)
                if ((tris[i].meta[1] & UI_FLAG_OVERLAY) == layer && ui_tri_band(tris+i) == b)
                    triangle(g,tris+i);
            for (unsigned i = 0; i < ni; ++i)
                if ((images[i].flags & UI_FLAG_OVERLAY) == layer && ui_draw_band(images[i].flags) == b)
                    image_rect(g,images+i);
            for (unsigned i = 0; i < ns; ++i)
                if ((strokes[i].meta[2] & UI_STROKE_OVERLAY) == layer && ui_stroke_band(strokes+i) == b)
                    stroke(g,strokes+i);
            uint32_t count = ui_text_shape_band(g->text,runs,nr,text,bytes,pass != 0,b,
                g->glyphs,0,MAX_GLYPHS,g->clips,&g->clip_count,MAX_CLIPS,nc);
            glyphs(g,count);
        }
    }
    g->ready = true;
    if (g->window && !(flags & UI_PRESENT_OFFSCREEN)) present(g);
    QueryPerformanceCounter(&end);
    QueryPerformanceFrequency(&freq);
    return 1 + (end.QuadPart-start.QuadPart)*1000000/freq.QuadPart;
}

uint64_t ui_gpu_read_pixels(UiGpu *g, uint8_t *dst, uint64_t cap) {
    if (!g) return 0;
    if (!dst || !cap) return (uint64_t)g->w << 32 | (uint32_t)g->h;
    uint64_t size = (uint64_t)g->w*g->h*4;
    if (!g->ready || cap < size) return 0;
    memcpy(dst,g->pixels,size);
    return size;
}
UiText *ui_gpu_text(UiGpu *g) { return g ? g->text : NULL; }
bool ui_gpu_register_face(UiGpu *g, uint32_t face, const uint8_t *s, uint64_t n, uint32_t w) {
    return g && ui_text_register_face(g->text,face,s,n,w);
}

// Synchronous CPU presentation has no fence, swap chain or device loss.
uint64_t ui_gpu_pending_fence(UiGpu *g, uint64_t token) { (void)g; (void)token; return 0; }
void ui_gpu_set_icon_run_prefix(UiGpu *g, uint32_t n) { (void)g; (void)n; }
void *ui_gpu_swapchain(UiGpu *g) { (void)g; return NULL; }
uint64_t ui_gpu_swapchain_gen(const UiGpu *g) { (void)g; return 0; }
void *ui_gpu_frame_latency_handle(const UiGpu *g) { (void)g; return NULL; }
void ui_gpu_note_frame_latency_ready(UiGpu *g) { (void)g; }
bool ui_gpu_is_warp(const UiGpu *g) { (void)g; return false; }
uint64_t ui_gpu_device_removed_count(const UiGpu *g) { (void)g; return 0; }
uint64_t ui_gpu_recover_backoff_us(const UiGpu *g) { (void)g; return 0; }
bool ui_gpu_recover_device_removed(UiGpu *g) { (void)g; return false; }
uint64_t ui_gpu_debug_error_count(const UiGpu *g) { (void)g; return 0; }
bool ui_gpu_save_png(UiGpu *g, const char *path) { (void)g; (void)path; return false; }
