// Compare actual DirectWrite pixels against the glyph atlas before applying
// text layout clipping. No visible window or screen capture is needed.
#include <stdio.h>
#include "../native/software.c"

#define CHECK(x) do { if (!(x)) { fprintf(stderr, "Text test failed at %d: %s\n", __LINE__, #x); return 1; } } while (0)

int main(void) {
    static const char *weights[] = {"Regular", "Medium", "SemiBold", "Bold"};
    static const char *labels[] = {"Both recording", "g", "gyjpq", "jiffy", "Apply", "f", "Settings",
        "Big", "Save as", "AV", "j", "y", "Tj", "Q", "ÁgÉ", "Драйвер", "файл", "ёж", "Цифры", "长文本"};
    static const float scales[] = {1, 1.25f, 1.5f, 1.75f, 2, 2.5f, 3};
    static const float sizes[] = {10.5f, 12, 12.5f, 13.5f, 16, 20};
    UiGpu *g = ui_gpu_create(&(UiWinSurface){0}, 800, 180, 1);
    CHECK(g);
    const uint8_t *storage = ui_text_atlas(g->text);
    MEMORY_BASIC_INFORMATION region;
    CHECK(VirtualQuery(storage, &region, sizeof region) && region.State == MEM_RESERVE);
    uint32_t first, end;
    ui_text_mark_all_dirty(g->text);
    CHECK(!ui_text_take_dirty(g->text, &first, &end));
    int tested = 0, cropped = 0, bottom = 0, sides = 0;
    for (unsigned f = 0; f < ARRAYSIZE(weights); ++f) {
        wchar_t relative[256], full[MAX_PATH];
        char path[MAX_PATH * 4];
        swprintf(relative, ARRAYSIZE(relative), L"assets\\fonts\\GoogleSans-%hs.ttf", weights[f]);
        DWORD length = GetFullPathNameW(relative, ARRAYSIZE(full), full, NULL);
        CHECK(length && length < ARRAYSIZE(full));
        CHECK(WideCharToMultiByte(CP_UTF8, 0, full, -1, path, sizeof path, NULL, NULL));
        CHECK(ui_gpu_register_face(g, 16 + f, (const uint8_t *)path, strlen(path), f));
    }
    for (unsigned d = 0; d < ARRAYSIZE(scales); ++d) {
        const float scale = scales[d];
        CHECK(ui_gpu_resize(g, 800, 180, scale));
        ui_text_begin_frame(g->text);
        CHECK(ui_text_atlas(g->text) == storage);
        CHECK(VirtualQuery(storage, &region, sizeof region) && region.State == MEM_RESERVE);
        for (unsigned f = 0; f < ARRAYSIZE(weights); ++f)
        for (unsigned i = 0; i < ARRAYSIZE(sizes); ++i)
        for (unsigned j = 0; j < ARRAYSIZE(labels); ++j)
        for (unsigned mode = 0; mode < 3; ++mode) {
            const uint8_t *text = (const uint8_t *)labels[j];
            const size_t len = strlen(labels[j]);
            const float pt = sizes[i];
            float metrics[4];
            ui_text_begin_frame(g->text);
            CHECK(ui_text_font_metrics(g->text, pt, 16 + f, metrics));
            float w = ui_text_measure(g->text, scale, text, len, pt, 16 + f, NULL, 0);
            // Natural labels, cap-height controls, and tight fixed captions like
            // the old 10.5 pt "Both recording" line at y=25 in an 11 pt box.
            float h = mode == 2 ? pt + 0.5f : mode == 1 ? metrics[3] : metrics[0] + metrics[1] + metrics[2];
            TextRun run = {.rect = {9.25f, mode == 2 ? 25.0f : 12.5f, w, h}, .byte_len = len,
                           .size_milli = (uint16_t)(pt * 16), .face = 16 + f, .align = mode ? UI_RUN_TRIM_CAP : 0,
                           .rgba = {255,255,255,255}};
            g->clip_count = 0;
            uint32_t count = ui_text_shape(g->text, &run, 1, text, len, false,
                g->glyphs, 0, MAX_GLYPHS, g->clips, &g->clip_count, MAX_CLIPS, 0);
            CHECK(count && g->clip_count == 1);
            const uint8_t *atlas = ui_text_atlas(g->text);
            Mask m = mask_for(g, 0, (Color){0});
            Bounds b = bounds(g, m, 0, 0, 800, 180);
            int cut = 0;
            for (unsigned k = 0; k < count; ++k) {
                GlyphInst *a = &g->glyphs[k];
                uint16_t sz[2], uv[2];
                memcpy(sz, &a->size, 4);
                memcpy(uv, &a->uv_pos, 4);
                int u = (int)(half_value(uv[0]) * UI_ATLAS_DIM);
                int v = (int)(half_value(uv[1]) * UI_ATLAS_DIM);
                for (int y = 0; y < (int)half_value(sz[1]); ++y)
                for (int x = 0; x < (int)half_value(sz[0]); ++x) {
                    if (!atlas[(v + y) * UI_ATLAS_DIM + u + x]) continue;
                    int px = (int)a->pos[0] + x, py = (int)a->pos[1] + y;
                    if (px < b.l || px >= b.r) { ++sides; cut = 1; }
                    if (py >= b.b) { ++bottom; cut = 1; }
                    if (py < b.t) cut = 1;
                }
            }
            cropped += cut;
            tested++;
            // An explicit parent viewport must still win, including its corners.
            run.align |= UI_RUN_CLIP_INDEX | UI_RUN_BANDED;
            float top = run.rect[1] + 0.5f;
            g->clips[0] = (ClipRect){.rect = {10, top, 2, 3}, .radii = {1,1,1,1}};
            g->clip_count = 1;
            CHECK(ui_text_shape(g->text, &run, 1, text, len, false, g->glyphs, 0,
                MAX_GLYPHS, g->clips, &g->clip_count, MAX_CLIPS, 1));
            Color clip = g->clips[1].rect;
            CHECK(clip[0] >= 10 && clip[1] >= top && clip[0]+clip[2] <= 12.001f && clip[1]+clip[3] <= top+3.001f);
        }
        // A rebuilt GPU atlas needs all populated rows and no uncommitted memory.
        CHECK(ui_text_take_dirty(g->text, &first, &end) && first == 0 && end > 0);
        const uint32_t written = end;
        ui_text_mark_all_dirty(g->text);
        CHECK(ui_text_take_dirty(g->text, &first, &end) && first == 0 && end >= written);
        CHECK(VirtualQuery(storage, &region, sizeof region) && region.State == MEM_COMMIT);
        CHECK((size_t)end * UI_ATLAS_DIM <= region.RegionSize);
    }
    // Cross allocation boundaries and roll over the shaped-glyph cache.
    char line[768];
    for (int i = 0; i < 200; ++i) {
        int n = snprintf(line, sizeof line, "%0750d", i);
        CHECK(n == 750 && ui_text_measure(g->text, 3, (uint8_t *)line, n, 13, 16, NULL, 0) > 0);
    }
    // Re-registering a face after drawing must invalidate and rebuild cleanly.
    {
        wchar_t full[MAX_PATH];
        char path[MAX_PATH * 4];
        DWORD length = GetFullPathNameW(L"assets\\fonts\\GoogleSans-Regular.ttf", ARRAYSIZE(full), full, NULL);
        CHECK(length && length < ARRAYSIZE(full));
        CHECK(WideCharToMultiByte(CP_UTF8, 0, full, -1, path, sizeof path, NULL, NULL));
        CHECK(ui_gpu_register_face(g, 16, (const uint8_t *)path, strlen(path), 0));
        ui_text_begin_frame(g->text);
        CHECK(VirtualQuery(storage, &region, sizeof region) && region.State == MEM_RESERVE);
        static const uint8_t sample[] = "Apply";
        TextRun run = {.rect = {10, 10, 200, 40}, .byte_len = 5, .size_milli = 16 * 16,
                       .face = 16, .rgba = {255,255,255,255}};
        g->clip_count = 0;
        CHECK(ui_text_shape(g->text, &run, 1, sample, 5, false, g->glyphs, 0,
            MAX_GLYPHS, g->clips, &g->clip_count, MAX_CLIPS, 0) == 5);
        CHECK(ui_text_take_dirty(g->text, &first, &end) && first == 0 && end > 0);
    }
    // Overflow the glyph atlas, then verify begin_frame resets without lost glyphs.
    {
        static const uint8_t big[] = "ABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789";
        bool overflowed = false;
        for (uint16_t sm = 40 * 16; sm < 80 * 16 && !overflowed; sm += 4) {
            TextRun run = {.rect = {0, 0, 100000, 180}, .byte_len = 36, .size_milli = sm,
                           .face = 16, .align = UI_RUN_TRIM_CAP, .rgba = {255,255,255,255}};
            g->clip_count = 0;
            uint32_t n = ui_text_shape(g->text, &run, 1, big, 36, false, g->glyphs, 0,
                MAX_GLYPHS, g->clips, &g->clip_count, MAX_CLIPS, 0);
            if (n < 36) overflowed = true;
        }
        CHECK(overflowed);
        ui_text_begin_frame(g->text);
        CHECK(VirtualQuery(storage, &region, sizeof region) && region.State == MEM_RESERVE);
        static const uint8_t sample[] = "Apply";
        TextRun run = {.rect = {10, 10, 200, 40}, .byte_len = 5, .size_milli = 16 * 16,
                       .face = 16, .rgba = {255,255,255,255}};
        g->clip_count = 0;
        CHECK(ui_text_shape(g->text, &run, 1, sample, 5, false, g->glyphs, 0,
            MAX_GLYPHS, g->clips, &g->clip_count, MAX_CLIPS, 0) == 5);
    }
    ui_gpu_destroy(g);
    printf("DirectWrite: %d cases, %d cropped runs, %d bottom and %d side pixels lost\n",
           tested, cropped, bottom, sides);
    CHECK(cropped == 0);
    return 0;
}
