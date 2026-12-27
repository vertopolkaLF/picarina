// Exercise the actual software renderer without opening windows or loading fonts.
#include <stdio.h>
#include "../native/software.c"

UiText *ui_text_create(float scale) { return (UiText *)(uintptr_t)1; }
void pp_bind_glyph_output(UiText *t, GlyphInst *output) {}
void ui_text_destroy(UiText *t) {}
void ui_text_set_scale(UiText *t, float scale) {}
void ui_text_begin_frame(UiText *t) {}
const uint8_t *ui_text_atlas(const UiText *t) { return NULL; }
bool ui_text_register_face(UiText *t, uint32_t face, const uint8_t *name, uint64_t n, uint32_t w) { return false; }
uint32_t ui_text_shape_band(UiText *t, const TextRun *runs, uint32_t nr, const uint8_t *text, uint64_t n,
                            bool overlay, uint32_t band, GlyphInst *out, uint32_t start, uint32_t capacity,
                            ClipRect *clips, uint32_t *count, uint32_t cap, uint32_t original) { return 0; }

#define CHECK(x) do { if (!(x)) { fprintf(stderr, "Software test failure line %d: %s\n", __LINE__, #x); return 1; } } while (0)

int main(void) {
    UiGpu *g = ui_gpu_create(&(UiWinSurface){0}, 4, 2, 1);
    CHECK(g);
    uint8_t data[40] = {0}; // Two rows of four pixels, four bytes of padding.
    for (int i = 0; i < 8; i++) {
        uint8_t *p = data + i/4*20 + i%4*4;
        p[0] = i*21; p[1] = 79; p[2] = 210-i; p[3] = 255;
    }
    CHECK(store(g->image+1, data, sizeof data, 4, 2, 20, false));
    CHECK(g->image[1].opaque);
    ImageInst img = {.image=1, .rect={0,0,4,2}, .uv={0,0,1,1}};
    const uint16_t white[] = {0x3c00,0x3c00,0x3c00,0x3c00};
    memcpy(&img.tint,white,sizeof white);
    image_rect(g,&img);
    uint32_t direct[8];
    memcpy(direct,g->pixels,sizeof direct);
    CHECK(direct[0]==0xff004fd2 && direct[7]==0xff934fcb);
    g->image[1].opaque = false;
    memset(g->pixels,0,sizeof direct);
    image_rect(g,&img);
    CHECK(!memcmp(g->pixels,direct,sizeof direct));

    CHECK(ui_gpu_upload_external_pixels(g,1,data,sizeof data,4,2,20,PixelOrder_Bgra8));
    img.image = 1 | UI_IMAGE_EXTERNAL;
    image_rect(g,&img);
    CHECK(g->pixels[0]==0xffd24f00 && g->pixels[7]==0xffcb4f93);
    data[3] = 0;
    CHECK(store(g->image+1,data,sizeof data,4,2,20,false));
    CHECK(!g->image[1].opaque);
    img.image = 1;
    image_rect(g,&img);
    CHECK(g->pixels[0]==0xffd24f00 && g->pixels[7]==direct[7]);
    img.image = 1 | UI_IMAGE_EXTERNAL;
    img.clip = (Color){0,0,2,2};
    image_rect(g,&img);
    CHECK(g->pixels[7]==direct[7] && g->pixels[1]==0xffd14f15);

    // A 1:1 thumbnail sheet can start before the visible rows and columns.
    // It may contain transparent gaps, opaque tiles and partially covered edges.
    data[20+4+3] = 0;
    data[20+8+3] = 128;
    CHECK(store(g->image+1,data,sizeof data,4,2,20,false));
    img.image = 1;
    img.rect = (Color){-1,-1,4,2};
    img.clip = (Color){0,0,3,1};
    for (int i = 0; i < 8; ++i) g->pixels[i] = 0xff081422;
    uint32_t half = g->pixels[1];
    Color edge = texel(g,g->image+1,2,1);
    over(g,&half,(Color){edge[0]*edge[3],edge[1]*edge[3],edge[2]*edge[3],edge[3]});
    image_rect(g,&img);
    CHECK(g->pixels[0]==0xff081422 && g->pixels[1]==half && g->pixels[2]==direct[7]);
    for (int i = 3; i < 8; ++i) CHECK(g->pixels[i]==0xff081422);
    data[3] = data[20+4+3] = data[20+8+3] = 255;
    CHECK(store(g->image+1,data,sizeof data,4,2,20,false));
    img.clip = (Color){1,0,1,1};
    image_rect(g,&img);
    CHECK(g->pixels[0]==0xff081422 && g->pixels[1]==direct[6] && g->pixels[2]==direct[7]);

    // Repeated colors, collisions, transparent black and changing gradient rows.
    CHECK(ui_gpu_resize(g,513,12,1));
    QuadInst q = {.rect={0,0,513,12},.kind=5};
    const uint16_t fill[] = {0x3000,0,0,0x3800}, end[] = {0,0,0x3000,0x3800};
    memcpy(&q.fill,fill,8); memcpy(&q.second_ink,end,8); memcpy(&q.shadow,white,8);
    uint32_t expected[513*12];
    for (int i=0;i<513*12;i++) {
        uint32_t pixel = i%6 ? (0xff000000u | (i%19)*0x070607u) : 0;
        g->pixels[i] = expected[i] = pixel;
        float k = .5f + (i/513+.5f-6.f)/12.f;
        over(g,expected+i,unpack(q.fill)+(unpack(q.second_ink)-unpack(q.fill))*k);
    }
    quad(g,&q);
    CHECK(!memcmp(expected,g->pixels,sizeof expected));

    // Cards pack tinted images; menus look up the color in the last row.
    // Both must select the intended cell, with transparent one-pixel gutters.
    BYTE *sheet = calloc(512*256, 4);
    CHECK(sheet);
    for (int y = 1; y <= 48; y++) for (int x = 51; x <= 98; x++) {
        BYTE *p = sheet + (512*y+x)*4;
        p[0] = 255;
        p[3] = 255;
    }
    sheet[(512*255+6)*4+1] = 255;
    CHECK(ui_gpu_upload_image(g, 2, sheet, 512*256*4, 512, 256) == 2);
    free(sheet);
    img.rect = (Color){0,0,12,12};
    img.clip = (Color){0,0,12,12};
    img.image = 0x40000000u | (1u<<16) | 2u;
    image_rect(g,&img);
    CHECK(g->pixels[0] == 0xffff0000u && g->pixels[11*513+11] == 0xffff0000u);
    img.image = 0x50000000u | (1u<<20) | (6u<<11) | 2u;
    image_rect(g,&img);
    CHECK(g->pixels[0] == 0xff00ff00u && g->pixels[11*513+11] == 0xff00ff00u);
    img.image = 0x40000000u | (99u<<16) | 2u;
    image_rect(g,&img);
    CHECK(g->pixels[0] == 0xff00ff00u);
    ui_gpu_destroy(g);
    puts("Software backdrop, channel order, alpha, clipping and gradient tests passed");
    return 0;
}
