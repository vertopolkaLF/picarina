// Included by the private D3D12 host. The CPU path in background.c remains
// available for WARP, missing shader tools, or any resource creation failure.
#if __has_include("pp_wave_dxil.h")
#include "pp_wave_dxil.h"

struct PpGpuWave {
    ID3D12RootSignature *root;
    ID3D12PipelineState *pipeline;
    ID3D12Resource *inputs, *palette;
    uint8_t *mapped;
    size_t stride;
    uint32_t slot, width, height;
    PpWave next, surface, previous[RING_COUNT];
};

static void pp_release_wave(UiGpu *g) {
    struct PpGpuWave *state = g->pp_wave;
    if (!state) return;
    if (state->mapped) ID3D12Resource_Unmap(state->inputs, 0, NULL);
    COM_RELEASE(state->palette);
    COM_RELEASE(state->inputs);
    COM_RELEASE(state->pipeline);
    COM_RELEASE(state->root);
    free(state);
    g->pp_wave = NULL;
}

static void pp_create_wave(UiGpu *g) {
    ID3D12Device *dev = g->shared->device;
    struct PpGpuWave *state = g->pp_wave = calloc(1, sizeof(*state));
    if (!state) return;
    D3D12_FEATURE_DATA_FORMAT_SUPPORT support = { .Format = DXGI_FORMAT_R8_UNORM };
    if (FAILED(ID3D12Device_CheckFeatureSupport(dev, D3D12_FEATURE_FORMAT_SUPPORT, &support, sizeof(support))) ||
        !(support.Support2 & D3D12_FORMAT_SUPPORT2_UAV_TYPED_STORE)) return;
    D3D12_DESCRIPTOR_RANGE out = {
        .RangeType = D3D12_DESCRIPTOR_RANGE_TYPE_UAV, .NumDescriptors = 1
    };
    D3D12_ROOT_PARAMETER params[] = {
        { .ParameterType = D3D12_ROOT_PARAMETER_TYPE_32BIT_CONSTANTS, .Constants = { .Num32BitValues = 4 } },
        { .ParameterType = D3D12_ROOT_PARAMETER_TYPE_SRV, .Descriptor = {0} },
        { .ParameterType = D3D12_ROOT_PARAMETER_TYPE_DESCRIPTOR_TABLE, .DescriptorTable = {1, &out} }
    };
    D3D12_ROOT_SIGNATURE_DESC desc = { .NumParameters = ARRAYSIZE(params), .pParameters = params };
    ID3DBlob *blob = NULL;
    if (FAILED(D3D12SerializeRootSignature(&desc, D3D_ROOT_SIGNATURE_VERSION_1, &blob, NULL))) return;
    HRESULT hr = ID3D12Device_CreateRootSignature(dev, 0, ID3D10Blob_GetBufferPointer(blob),
        ID3D10Blob_GetBufferSize(blob), &IID_ID3D12RootSignature, (void **)&state->root);
    COM_RELEASE(blob);
    if (FAILED(hr)) return;
    D3D12_COMPUTE_PIPELINE_STATE_DESC pipeline = {
        .pRootSignature = state->root, .CS = { pp_wave_dxil, sizeof(pp_wave_dxil) }
    };
    // A failed pipeline is remembered until the next device generation.
    if (FAILED(ID3D12Device_CreateComputePipelineState(dev, &pipeline, &IID_ID3D12PipelineState, (void **)&state->pipeline))) return;
    if (!upload_rgba_to_tex(g, pp_wave_palette(), 256, 1, 1024, DXGI_FORMAT_R8G8B8A8_UNORM_SRGB,
                            NULL, NULL, &state->palette)) return;
    write_tex_srv(dev, state->palette, DXGI_FORMAT_R8G8B8A8_UNORM_SRGB, srv_cpu(g, SRV_HEAP_CAP + 1));
}

static bool pp_stage_wave(UiGpu *g, uint32_t slot, ID3D12Resource *reuse, uint32_t w, uint32_t h,
                          const PpWave *wave, ID3D12Resource **result) {
    if (!g->shared || !g->shared->device || g->shared->is_warp || g->device_lost ||
        !pp_wave_valid(w, h, wave)) return false;
    // A surface has one backdrop. Coalesce changes to the same slot until
    // the next frame. Independent slots can still take the normal copy path.
    if (g->pp_pending_wave && g->pp_pending_wave != slot) return false;
    if (!g->pp_wave) pp_create_wave(g);
    struct PpGpuWave *state = g->pp_wave;
    if (!state || !state->palette) return false;
    // Same output, same descriptors. Wait only for the normal frame slot
    // before writing its inputs, without draining unrelated frames.
    if (reuse && state->slot == slot) {
        state->next = *wave;
        g->pp_pending_wave = slot;
        *result = reuse;
        return true;
    }
    if (!wait_gpu_idle(g)) return false;
    ID3D12Device *dev = g->shared->device;
    ID3D12Resource *tex = reuse;
    if (!tex) tex = create_tex2d(dev, w, h, DXGI_FORMAT_R8_UNORM,
        D3D12_RESOURCE_FLAG_ALLOW_UNORDERED_ACCESS, D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE, NULL);
    if (!tex) return false;
    size_t stride = (size_t)align_up(pp_wave_bytes(w, h), 16);
    if (stride > state->stride) {
        if (!pp_map_upload(dev, stride * pp_frame_slots(g), &state->inputs, &state->mapped)) {
            if (!reuse) COM_RELEASE(tex);
            return false;
        }
        state->stride = stride;
    }
    memset(state->previous, 0, sizeof(state->previous));
    state->surface = (PpWave){0};
    state->width = 0;
    state->height = 0;
    state->slot = slot;
    state->next = *wave;
    D3D12_UNORDERED_ACCESS_VIEW_DESC uav = {
        .Format = DXGI_FORMAT_R8_UNORM, .ViewDimension = D3D12_UAV_DIMENSION_TEXTURE2D
    };
    ID3D12Device_CreateUnorderedAccessView(dev, tex, NULL, &uav, srv_cpu(g, SRV_HEAP_CAP));
    g->pp_pending_wave = slot;
    *result = tex;
    return true;
}

// Record after the descriptor heap is bound, before any graphics draws.
// The transition orders the dispatch and the UI draw in the same command
// list. The regular frame fence protects both the texture and its inputs.
static void pp_record_wave(UiGpu *g, uint32_t ri) {
    if (!g->pp_pending_wave) return;
    const TexSlot *slot = &g->images[g->pp_pending_wave - 1u];
    if (!slot->tex || !slot->pp_computed) return; // Released before present.
    struct PpGpuWave *state = g->pp_wave;
    size_t offset = state->stride * ri;
    bool resized = state->width != slot->w || state->height != slot->h;
    bool surface_reset = resized || !pp_wave_same_layout(&state->next, &state->surface);
    bool buffer_reset = resized || !pp_wave_same_layout(&state->next, &state->previous[ri]);
    uint32_t total_groups = pp_wave_prepare(state->mapped + offset, slot->w, slot->h, &state->next,
                                            surface_reset ? NULL : &state->surface, buffer_reset);
    // Ring slots have separate tables but write a single texture. Invalidate
    // stale geometry when the viewport scale or sheet bounds change.
    for (uint32_t i = 0; i < RING_COUNT; ++i) {
        PpWave *prev = &state->previous[i];
        if (resized || !pp_wave_same_layout(&state->next, prev)) prev->scale = 0;
    }
    state->previous[ri] = state->next;
    state->surface = state->next;
    state->width = slot->w;
    state->height = slot->h;
    if (!total_groups) return;
    uint32_t gx = 0, gy = 0;
    pp_wave_dispatch_grid(total_groups, &gx, &gy);
    const uint32_t dims[4] = {slot->w, slot->h, gx, total_groups};
    ID3D12GraphicsCommandList *cmd = g->cmd;
    barrier_transition(cmd, slot->tex, D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE,
                       D3D12_RESOURCE_STATE_UNORDERED_ACCESS);
    ID3D12GraphicsCommandList_SetPipelineState(cmd, state->pipeline);
    ID3D12GraphicsCommandList_SetComputeRootSignature(cmd, state->root);
    ID3D12GraphicsCommandList_SetComputeRoot32BitConstants(cmd, 0, 4, dims, 0);
    ID3D12GraphicsCommandList_SetComputeRootShaderResourceView(cmd, 1,
        ID3D12Resource_GetGPUVirtualAddress(state->inputs) + offset);
    ID3D12GraphicsCommandList_SetComputeRootDescriptorTable(cmd, 2, srv_gpu(g, SRV_HEAP_CAP));
    ID3D12GraphicsCommandList_Dispatch(cmd, gx, gy, 1);
    barrier_transition(cmd, slot->tex, D3D12_RESOURCE_STATE_UNORDERED_ACCESS,
                       D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE);
}
#else
static void pp_release_wave(UiGpu *g) { (void)g; }
static void pp_record_wave(UiGpu *g, uint32_t ri) { (void)g; (void)ri; }
static bool pp_stage_wave(UiGpu *g, uint32_t slot, ID3D12Resource *reuse, uint32_t w, uint32_t h,
                          const PpWave *wave, ID3D12Resource **result) {
    (void)slot;
    (void)g; (void)reuse; (void)w; (void)h; (void)wave; (void)result;
    return false;
}
#endif
