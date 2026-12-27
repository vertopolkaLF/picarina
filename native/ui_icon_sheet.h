#pragma once

// Shared by the two GPU adapters and the layered-panel rasterizer. These
// bit fields and the one-pixel gutter match pack_icon_batch and icon_color.
enum { PP_ICON_SIDE = 48, PP_ICON_CELL = PP_ICON_SIDE + 2 };

static inline bool pp_palette_icon(uint32_t id) {
    return (id & 0xf0000000u) == 0x50000000u;
}

static inline uint32_t pp_icon_slot(uint32_t id) {
    return pp_palette_icon(id) ? id & 0x7ffu : id & 0xffffu;
}

static inline bool pp_icon_cell(uint32_t id, uint32_t w, uint32_t h, blood_f32x4 *uv) {
    uint32_t index = pp_palette_icon(id) ? (id >> 20) & 63u : (id >> 16) & 0xfffu;
    uint32_t cols = w / PP_ICON_CELL;
    if (index >= cols * (h / PP_ICON_CELL)) return false;
    float x = (float)(index % cols * PP_ICON_CELL + 1);
    float y = (float)(index / cols * PP_ICON_CELL + 1);
    float side = (id & 0x20000000u) ? 40 : PP_ICON_SIDE;
    *uv = (blood_f32x4){x/w, y/h, (x+side)/w, (y+side)/h};
    return true;
}
