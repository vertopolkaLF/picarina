// Adapted from Blood pkg/ui/win/d3d12_win.c, Copyright (c) 2026 Anomaly
// SPDX-License-Identifier: MIT
static uint32_t crc32_of(uint32_t crc, const uint8_t *p, size_t n) {
    crc = ~crc;
    for (size_t i = 0u; i < n; i++) {
        crc ^= p[i];
        for (int k = 0; k < 8; k++) crc = (crc >> 1) ^ (0xEDB88320u & (0u - (crc & 1u)));
    }
    return ~crc;
}

static void put_be32(uint8_t *p, uint32_t v) {
    p[0] = (uint8_t)(v >> 24); p[1] = (uint8_t)(v >> 16); p[2] = (uint8_t)(v >> 8); p[3] = (uint8_t)v;
}

static bool write_chunk(FILE *fp, const char *type, const uint8_t *data, uint32_t len) {
    uint8_t head[8];
    put_be32(head, len);
    memcpy(head + 4, type, 4u);
    uint32_t crc = crc32_of(crc32_of(0u, head + 4, 4u), data, len);
    uint8_t tail[4];
    put_be32(tail, crc);
    return fwrite(head, 1u, 8u, fp) == 8u && (len == 0u || fwrite(data, 1u, len, fp) == len) && fwrite(tail, 1u, 4u, fp) == 4u;
}

typedef struct {
    uint8_t *out;
    size_t   cap;
    size_t   len;
    uint32_t bits;
    uint32_t nbits;
    bool     full;
} PngBitW;

static void png_bw_put(PngBitW *bw, uint32_t val, uint32_t n) {
    if (bw->full) return;
    bw->bits |= val << bw->nbits;
    bw->nbits += n;
    while (bw->nbits >= 8u) {
        if (bw->len >= bw->cap) { bw->full = true; bw->nbits = 0u; bw->bits = 0u; return; }
        bw->out[bw->len++] = (uint8_t)bw->bits;
        bw->bits >>= 8u;
        bw->nbits -= 8u;
    }
}

static void png_bw_huff(PngBitW *bw, uint32_t code, uint32_t n) {
    uint32_t rev = 0u;
    for (uint32_t i = 0u; i < n; i++) rev = (rev << 1u) | ((code >> i) & 1u);
    png_bw_put(bw, rev, n);
}

static void png_bw_sym(PngBitW *bw, uint32_t sym) {
    if (sym <= 143u)      png_bw_huff(bw, 0x30u + sym, 8u);
    else if (sym <= 255u) png_bw_huff(bw, 0x190u + (sym - 144u), 9u);
    else if (sym <= 279u) png_bw_huff(bw, sym - 256u, 7u);
    else                  png_bw_huff(bw, 0xC0u + (sym - 280u), 8u);
}

static uint32_t adler32_of(const uint8_t *p, size_t n) {
    uint32_t a = 1u, b = 0u;
    size_t i = 0u;
    while (i < n) {
        size_t chunk = n - i;
        if (chunk > 5552u) chunk = 5552u;
        for (size_t k = 0u; k < chunk; k++) { a += p[i + k]; b += a; }
        a %= 65521u;
        b %= 65521u;
        i += chunk;
    }
    return (b << 16u) | a;
}

// Single-block RFC 1950/1951 fixed-Huffman LZ77 deflate; avoids loading WIC (which keeps DLL/COM
// handles open across the first call) and preserves zero extra SDK libs. Returns 0 if cap is hit.
static size_t zlib_deflate_fixed(const uint8_t *src, size_t n, uint8_t *out, size_t cap, uint32_t adler) {
    static const uint16_t lbase[29] = {
        3, 4, 5, 6, 7, 8, 9, 10, 11, 13, 15, 17, 19, 23, 27, 31,
        35, 43, 51, 59, 67, 83, 99, 115, 131, 163, 195, 227, 258
    };
    static const uint8_t lext[29] = {
        0, 0, 0, 0, 0, 0, 0, 0, 1, 1, 1, 1, 2, 2, 2, 2,
        3, 3, 3, 3, 4, 4, 4, 4, 5, 5, 5, 5, 0
    };
    static const uint16_t dbase[30] = {
        1, 2, 3, 4, 5, 7, 9, 13, 17, 25, 33, 49, 65, 97, 129, 193,
        257, 385, 513, 769, 1025, 1537, 2049, 3073, 4097, 6145, 8193, 12289, 16385, 24577
    };
    static const uint8_t dext[30] = {
        0, 0, 0, 0, 1, 1, 2, 2, 3, 3, 4, 4, 5, 5, 6, 6,
        7, 7, 8, 8, 9, 9, 10, 10, 11, 11, 12, 12, 13, 13
    };
    enum { HASH_BITS = 14, HASH_SIZE = 1 << HASH_BITS, HASH_MASK = HASH_SIZE - 1 };
    if (cap < 10u) return 0u;
    uint32_t *ht = calloc((size_t)HASH_SIZE, sizeof(uint32_t));
    if (!ht) return 0u;
    out[0] = 0x78u;
    out[1] = 0x01u;
    PngBitW bw = { .out = out + 2, .cap = cap - 6u };
    png_bw_put(&bw, 3u, 3u); // BFINAL=1, BTYPE=01 (fixed Huffman)
    size_t i = 0u;
    while (i < n && !bw.full) {
        size_t best_len = 0u, best_dist = 0u;
        if (i + 3u <= n) {
            uint32_t h = ((uint32_t)src[i] << 16u) | ((uint32_t)src[i + 1u] << 8u) | src[i + 2u];
            h = (h * 0x1E35A7BDu) >> (32u - HASH_BITS);
            uint32_t prev1 = ht[h & HASH_MASK];
            ht[h & HASH_MASK] = (uint32_t)(i + 1u); // 1-based so 0 marks empty; n <= 0x7FFFFFFF
            if (prev1 > 0u) {
                size_t p = (size_t)(prev1 - 1u);
                size_t dist = i - p;
                if (dist >= 1u && dist <= 32768u &&
                    src[p] == src[i] && src[p + 1u] == src[i + 1u] && src[p + 2u] == src[i + 2u]) {
                    size_t lim = n - i;
                    if (lim > 258u) lim = 258u;
                    size_t ml = 3u;
                    while (ml < lim && src[p + ml] == src[i + ml]) ml++;
                    best_len = ml;
                    best_dist = dist;
                }
            }
        }
        if (best_len >= 3u) {
            uint32_t li = 0u;
            while (li < 28u && best_len >= (size_t)lbase[li + 1u]) li++;
            png_bw_sym(&bw, 257u + li);
            if (lext[li]) png_bw_put(&bw, (uint32_t)(best_len - lbase[li]), lext[li]);
            uint32_t di = 0u;
            while (di < 29u && best_dist >= (size_t)dbase[di + 1u]) di++;
            png_bw_huff(&bw, di, 5u);
            if (dext[di]) png_bw_put(&bw, (uint32_t)(best_dist - dbase[di]), dext[di]);
            i += best_len;
        } else {
            png_bw_sym(&bw, src[i++]);
        }
    }
    free(ht);
    png_bw_sym(&bw, 256u);
    if (bw.nbits > 0u) png_bw_put(&bw, 0u, 8u - bw.nbits);
    if (bw.full) return 0u;
    size_t total = 2u + bw.len;
    put_be32(out + total, adler);
    return total + 4u;
}

static bool write_png_rgba(const char *path, const uint8_t *rgba, uint32_t w, uint32_t h) {
    // PNG output always comes from a D3D11 texture. Enforce the same
    // dimension limit before computing the four-byte row and filter byte.
    if (!path || !rgba || !w || !h || w > MAX_IMAGE_DIM || h > MAX_IMAGE_DIM) return false;
    int wlen = MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, path, -1, NULL, 0);
    if (wlen <= 0) return false;
    size_t bpr = (size_t)w * 4u;
    size_t row = bpr + 1u;
    if ((size_t)h > SIZE_MAX / row) return false;
    size_t raw_len = row * (size_t)h;
    if (raw_len > 0x7FFFFFFFu) return false;
    size_t blocks = (raw_len + 65534u) / 65535u;
    size_t z_cap = 2u + raw_len + blocks * 5u + 4u;
    if (z_cap > 0x7FFFFFFFu) return false;
    uint8_t *raw = malloc(raw_len);
    uint8_t *z = malloc(z_cap);
    wchar_t *wpath = malloc((size_t)wlen * sizeof(wchar_t));
    if (!raw || !z || !wpath) { free(raw); free(z); free(wpath); return false; }
    if (MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, path, -1, wpath, wlen) <= 0) {
        free(raw); free(z); free(wpath);
        return false;
    }
    // PNG Sub filter (1): turns flat UI fills and horizontal gradients into zero runs.
    for (uint32_t y = 0u; y < h; y++) {
        uint8_t *dst = raw + (size_t)y * row;
        const uint8_t *src = rgba + (size_t)y * bpr;
        dst[0] = 1u;
        for (size_t x = 0u; x < bpr; x++) dst[1u + x] = (uint8_t)(src[x] - (x >= 4u ? src[x - 4u] : 0u));
    }
    uint32_t adler = adler32_of(raw, raw_len);
    size_t o = zlib_deflate_fixed(raw, raw_len, z, z_cap, adler);
    if (o == 0u) {
        z[0] = 0x78u;
        z[1] = 0x01u;
        o = 2u;
        size_t left = raw_len, pos = 0u;
        while (left > 0u) {
            uint16_t n = (uint16_t)(left > 65535u ? 65535u : left);
            z[o++] = left <= 65535u ? 1u : 0u;
            uint16_t nn = (uint16_t)~n;
            z[o++] = (uint8_t)n; z[o++] = (uint8_t)(n >> 8u);
            z[o++] = (uint8_t)nn; z[o++] = (uint8_t)(nn >> 8u);
            memcpy(z + o, raw + pos, n);
            o += n;
            pos += n;
            left -= n;
        }
        put_be32(z + o, adler);
        o += 4u;
    }
    free(raw);
    FILE *fp = NULL;
    (void)_wfopen_s(&fp, wpath, L"wb");
    free(wpath);
    bool ok = fp != NULL;
    if (ok) {
        static const uint8_t sig[8] = { 0x89, 'P', 'N', 'G', '\r', '\n', 0x1A, '\n' };
        uint8_t ihdr[13];
        put_be32(ihdr, w);
        put_be32(ihdr + 4, h);
        ihdr[8] = 8u; ihdr[9] = 6u; ihdr[10] = 0u; ihdr[11] = 0u; ihdr[12] = 0u;
        static const uint8_t srgb_intent[1] = { 0u };
        ok = fwrite(sig, 1u, 8u, fp) == 8u && write_chunk(fp, "IHDR", ihdr, 13u) &&
             write_chunk(fp, "sRGB", srgb_intent, 1u) &&
             write_chunk(fp, "IDAT", z, (uint32_t)o) && write_chunk(fp, "IEND", NULL, 0u);
        ok = fclose(fp) == 0 && ok;
    }
    free(z);
    return ok;
}

bool ui_gpu_save_png(UiGpu *g, const char *path) {
    if (!g || !path || (!g->have_offscreen && !g->latest_presented)) return false;
    uint64_t dims = ui_gpu_read_pixels(g, NULL, 0uLL);
    uint32_t w = (uint32_t)(dims >> 32), h = (uint32_t)(dims & 0xFFFFFFFFuLL);
    if (w == 0u || h == 0u) return false;
    size_t total = (size_t)w * (size_t)h * 4u;
    uint8_t *px = malloc(total);
    if (!px) return false;
    bool ok = read_latest_frame(g, px, total) == total;
    if (ok) {
        // BGRA -> RGBA in place.
        for (size_t i = 0u; i < total; i += 4u) {
            uint8_t b = px[i + 0u];
            px[i + 0u] = px[i + 2u];
            px[i + 2u] = b;
        }
        ok = write_png_rgba(path, px, w, h);
    }
    free(px);
    return ok;
}

UiText *ui_gpu_text(UiGpu *g) { return g ? g->text : NULL; }
void   *ui_gpu_swapchain(UiGpu *g) { return g ? (void *)g->swapchain : NULL; }
uint64_t ui_gpu_swapchain_gen(const UiGpu *g) { return g ? g->swapchain_gen : 0uLL; }

void *ui_gpu_frame_latency_handle(const UiGpu *g) {
    if (!g || g->device_lost || !g->swapchain_waitable || !g->frame_waitable || g->frame_latency_ready) {
        return NULL;
    }
    return (void *)g->frame_waitable;
}

void ui_gpu_note_frame_latency_ready(UiGpu *g) {
    if (!g || g->device_lost || !g->frame_waitable) return;
    g->frame_latency_ready = true;
}
bool    ui_gpu_is_warp(const UiGpu *g) { return g && g->shared && g->shared->is_warp; }
uint64_t ui_gpu_device_removed_count(const UiGpu *g) { return g ? g->device_removed_count : 0uLL; }
uint64_t ui_gpu_recover_backoff_us(const UiGpu *g) { return g ? g->recover_backoff_us : 0uLL; }

uint64_t ui_gpu_debug_error_count(const UiGpu *g) {
    if (!g || !g->shared || !g->shared->device) return 0uLL;
    ID3D11InfoQueue *iq = NULL;
    if (FAILED(ID3D11Device_QueryInterface(g->shared->device, &IID_ID3D11InfoQueue, (void **)&iq)) || !iq) {
        return 0uLL;
    }
    UINT64 n = ID3D11InfoQueue_GetNumStoredMessages(iq);
    uint64_t bad = 0uLL;
    for (UINT64 i = 0uLL; i < n; i++) {
        SIZE_T len = 0u;
        if (FAILED(ID3D11InfoQueue_GetMessage(iq, i, NULL, &len)) || len == 0u) continue;
        D3D11_MESSAGE *msg = malloc(len);
        if (!msg) continue;
        if (SUCCEEDED(ID3D11InfoQueue_GetMessage(iq, i, msg, &len))) {
            if (msg->Severity == D3D11_MESSAGE_SEVERITY_CORRUPTION ||
                msg->Severity == D3D11_MESSAGE_SEVERITY_ERROR ||
                msg->Severity == D3D11_MESSAGE_SEVERITY_WARNING) {
                bad++;
                fprintf(stderr, "d3d11_debug[%d]: %s\n", (int)msg->Severity, msg->pDescription ? msg->pDescription : "");
            }
        }
        free(msg);
    }
    ID3D11InfoQueue_ClearStoredMessages(iq);
    COM_RELEASE(iq);
    return bad;
}
