#pragma once

// Compile-time extensions to the shared Blood D3D11 translation unit.
#define UI11_HOST_PROGRAMS UI11_BACKDROP,
#define UI11_HOST_SHADERS UI_PROGRAM(image, backdrop)
#define UI11_HOST_TEXTURE_FIELDS bool pp_computed;
#define UI11_HOST_FIELDS \
    size_t pp_instance_bytes[4]; \
    uint32_t pp_strip_slot, pp_pending_wave; \
    uint32_t pp_blit_w, pp_blit_h; \
    uint32_t pp_copy_w, pp_copy_h; \
    uint64_t pp_blit_fence; \
    bool pp_native; \
    struct PpGpuWave *pp_wave; \
    struct PpIconSheet *pp_icons;

#define ui11_host_reuse_target(g) ((g)->pp_native)
#define ui11_host_invalidate(g) ((g)->pp_blit_fence = 0)
#define ui11_host_cancel(g) ((g)->pp_blit_w = (g)->pp_blit_h = 0)
#define ui11_host_opaque(program) ((program) == UI11_BACKDROP)
