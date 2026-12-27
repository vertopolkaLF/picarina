# Adapt the pinned Blood UI host only in Build.ps1's temporary workspace.
# Replace-HostFragment is supplied by the caller and rejects ambiguous anchors.
param([Parameter(Mandatory)][string]$Work)
$ErrorActionPreference = 'Stop'
$work = (Resolve-Path -LiteralPath $Work).ProviderPath
if ((Split-Path -Leaf $work) -notmatch '^ui-[0-9a-f]{32}$' -or $work -match '[\\/]\.blood[\\/]pkgs[\\/]') {
    throw 'UiD3D12 requires the temporary build workspace.'
}
$ui = Join-Path $work 'pkg\ui'
$utf8 = [Text.UTF8Encoding]::new($false)
Push-Location (Split-Path -Parent $PSScriptRoot)
try {
    # Compile only the two shaders that differ from the pinned UI backend.
    Copy-Item native\d3d12_upload.h,native\d3d12_queue.h,native\d3d12_paint.h "$ui\win"
    Copy-Item native\d3d12_chrome.h,native\blood_paint.h "$ui\win"
    Copy-Item native\background_upload.h,native\d3d12_wave.h "$ui\win"
    $dxc = Get-Command dxc.exe -ErrorAction SilentlyContinue | Select-Object -First 1 -ExpandProperty Source
    if (!$dxc) {
        $dxc = Get-ChildItem "${env:ProgramFiles(x86)}\Windows Kits\10\bin\*\x64\dxc.exe" -ErrorAction SilentlyContinue |
            Sort-Object { [version]$_.Directory.Parent.Name } -Descending | Select-Object -First 1 -ExpandProperty FullName
    }
    if ($dxc) {
        & $dxc -T cs_6_0 -E main -WX -O3 -Gis -Qstrip_debug -Qstrip_reflect -Vn pp_wave_dxil -Fh "$ui\win\pp_wave_dxil.h" native\wave.hlsl
        if ($LASTEXITCODE) { throw 'Settings backdrop shader compilation failed' }
    } else {
        Write-Warning 'DXC not installed. Using the CPU backdrop generator with D3D12 presentation.'
    }
    $gpuPath = "$ui\win\d3d12_win.c"
    $gpu = [IO.File]::ReadAllText($gpuPath).Replace("`r`n", "`n")
    # DXGI admits one queued frame. Keep the three command allocators and
    # upload slots, but only the display and drawing buffers in the flip chain.
    $gpu = Replace-HostFragment $gpu '#define SWAPCHAIN_BUFFERS     3u' '#define SWAPCHAIN_BUFFERS     2u'
    $iconsPath = "$work\app\src\icons.blood"
    $icons = Replace-HostFragment ([IO.File]::ReadAllText($iconsPath)) 'const PACK_ICON_SHEET: bool = false' 'const PACK_ICON_SHEET: bool = true'
    if ($dxc) {
        # Preserve the stock tint, premultiplication and clip code. Fetch the
        # constant sRGB color once per icon sample instead of storing an entire
        # additional 48x48 image for every tone.
        $hlsl = [IO.File]::ReadAllText("$ui\win\shaders.hlsl")
        $waveSample = [IO.File]::ReadAllText("$PSScriptRoot\wave_sample.hlsl")
        $hlsl = Replace-HostFragment $hlsl 'float4 image_fs(ImageVOut inp)' ($waveSample + "`nfloat4 image_fs(ImageVOut inp)")
        $sample = 'float4 c = image_tex.SampleLevel(image_samp, inp.uv, 0.0);'
        $hlsl = Replace-HostFragment $hlsl $sample 'float4 c;
    [branch] if ((image_flags & 2u) != 0u)
        c = pp_sample_wave(inp.uv);
    else
        c = image_tex.SampleLevel(image_samp, inp.uv, 0.0);
    if ((m.image & 0xf0000000u) == 0x50000000u)
        c.rgb = image_tex.Load(int3((m.image >> 11u) & 511u, 255, 0)).rgb;'
        [IO.File]::WriteAllText("$ui\win\shaders.hlsl",$hlsl,$utf8)
        & $dxc -T ps_6_0 -E image_fs -O3 -Qstrip_debug -Qstrip_reflect -Vn pp_image_dxil -Fh "$ui\win\pp_image_dxil.h" "$ui\win\shaders.hlsl"
        if ($LASTEXITCODE) { throw 'UI image shader compilation failed' }
        $gpu = Replace-HostFragment $gpu '#include "shaders_dxil.inc"' '#include "shaders_dxil.inc"
#include "pp_image_dxil.h"
#define ui_dxil_image_fs pp_image_dxil'
        $icons = Replace-HostFragment $icons 'const PALETTE_ICONS: bool = false' 'const PALETTE_ICONS: bool = true'
    }
    [IO.File]::WriteAllText($iconsPath,$icons,$utf8)
    $gpu = Replace-HostFragment $gpu 'uint32_t raw = g->imgs[i].image;' 'uint32_t raw = pp_texture_slot(g->imgs[i].image);'
    $gpu = Replace-HostFragment $gpu 'g->imgs[j].image == raw' 'pp_texture_slot(g->imgs[j].image) == raw'
    $gpu = Replace-HostFragment $gpu 'uint32_t in_n = base_i + ov_i;' 'uint32_t in_n = base_i + ov_i;
    pp_icon_uv(g, in_n);'
    $gpu = Replace-HostFragment $gpu 'struct UiGpu {' 'struct UiGpu {
    size_t pp_instance_bytes[4];
    uint32_t pp_capacity[6], pp_rows, pp_atlas_height, pp_strip_slot, pp_pending_wave;
    uint32_t pp_blit_w, pp_blit_h, pp_target_w, pp_target_h;
    uint64_t pp_blit_fence;
    bool pp_unfenced, pp_native;
    struct PpGpuWave *pp_wave;
    struct PpIconSheet *pp_icons;'
    $gpu = Replace-HostFragment $gpu 'bool            premul;' 'bool            premul, pp_computed;'
    $gpu = Replace-HostFragment $gpu '.NumDescriptors = SRV_HEAP_CAP,' '.NumDescriptors = SRV_HEAP_CAP + 2,'
    $gpu = Replace-HostFragment $gpu 'srv_slot = SRV_SLOT_IMAGES + (raw - 1u);' 'srv_slot = SRV_SLOT_IMAGES + (raw - 1u);
            if (g->images[raw - 1u].pp_computed) {
                ID3D12GraphicsCommandList_SetGraphicsRootDescriptorTable(cmd, 3u, srv_gpu(g, srv_slot));
                srv_slot = SRV_HEAP_CAP + 1;
                img_flags = 2;
            }'
    $gpu = Replace-HostFragment $gpu 'ID3D12GraphicsCommandList_DrawInstanced(cmd, 6u, j - i, 0u, i);
        }
        i = j;' 'ID3D12GraphicsCommandList_DrawInstanced(cmd, 6u, j - i, 0u, i);
            if (img_flags & 2) ID3D12GraphicsCommandList_SetGraphicsRootDescriptorTable(cmd, 3u, srv_gpu(g, SRV_SLOT_ATLAS));
        }
        i = j;'
    $gpu = Replace-HostFragment $gpu 'COM_RELEASE(g->dummy_tex);' 'pp_release_wave(g);
    g->pp_pending_wave = 0;
    g->pp_strip_slot = 0;
    free(g->pp_icons);
    g->pp_icons = NULL;'
    $gpu = Replace-HostFragment $gpu 'static void drop_targets(UiGpu *g) {' '#include "d3d12_paint.h"
static void drop_targets(UiGpu *g) {
    g->pp_target_w = g->pp_target_h = 0;
    g->pp_blit_w = g->pp_blit_h = 0;
    g->pp_blit_fence = 0;'
    $gpu = Replace-HostFragment $gpu 'if (have_target && g->px_w == pw && g->px_h == ph) return true;' 'if (have_target && g->px_w == pw && g->px_h == ph) return true;
    uint32_t tw = pw, th = ph;
    if (pp_fit_paint_target(g, &tw, &th)) return true;'
    $gpu = Replace-HostFragment $gpu 'dev, pw, ph, DXGI_FORMAT_B8G8R8A8_TYPELESS,' 'dev, tw, th, DXGI_FORMAT_B8G8R8A8_TYPELESS,'
    $gpu = Replace-HostFragment $gpu 'ID3D12Device_CreateRenderTargetView(dev, g->target_tex, &rtvd,' 'g->pp_target_w = tw;
        g->pp_target_h = th;
        ID3D12Device_CreateRenderTargetView(dev, g->target_tex, &rtvd,'
    $gpu = Replace-HostFragment $gpu 'ID3D12GraphicsCommandList_ClearRenderTargetView(g->cmd, rtv, clear_rgba, 0u, NULL);' 'D3D12_RECT area = {0, 0, (LONG)g->px_w, (LONG)g->px_h};
    bool partial = g->pp_native && (g->px_w != g->pp_target_w || g->px_h != g->pp_target_h);
    ID3D12GraphicsCommandList_ClearRenderTargetView(g->cmd, rtv, clear_rgba, partial ? 1 : 0, partial ? &area : NULL);'
    $gpu = Replace-HostFragment $gpu 'ID3D12GraphicsCommandList_CopyTextureRegion(g->cmd, &dst_loc, 0u, 0u, 0u, &src_loc, NULL);
    barrier_transition(g->cmd, g->target_tex,' 'D3D12_BOX region = {0, 0, 0, g->px_w, g->px_h, 1};
    ID3D12GraphicsCommandList_CopyTextureRegion(g->cmd, &dst_loc, 0u, 0u, 0u, &src_loc, &region);
    barrier_transition(g->cmd, g->target_tex,'
    $gpu = Replace-HostFragment $gpu 'static void release_gpu_objects(UiGpu *g, bool skip_wait) {' '#include "d3d12_upload.h"
#include "d3d12_wave.h"
static void release_gpu_objects(UiGpu *g, bool skip_wait) {'
    $gpu = Replace-HostFragment $gpu 'if (FAILED(ID3D12GraphicsCommandList_Close(g->cmd))) {
        if (atlas_dirty' 'bool copied = pp_record_blit(g);
    if (FAILED(ID3D12GraphicsCommandList_Close(g->cmd))) {
        if (atlas_dirty'
    $gpu = Replace-HostFragment $gpu 'if (atlas_dirty) g->atlas_fence = sig;' 'if (atlas_dirty) g->atlas_fence = sig;
    g->pp_blit_fence = copied ? sig : 0;'
    # Every render already signals its own fence, after Present. Only a copy
    # or a failed submission needs another signal. Never reset an allocator or
    # replace a descriptor until the window's last submission has completed.
    $execute = 'ID3D12CommandQueue_ExecuteCommandLists(g->shared->queue, 1u, lists);'
    if ([regex]::Matches($gpu, [regex]::Escape($execute)).Count -ne 3) { throw 'Blood D3D12 command submission changed' }
    $gpu = $gpu.Replace($execute, 'pp_execute(g, lists);')
    $start = $gpu.IndexOf('static void wait_gpu_idle(UiGpu *g) {')
    $end = $gpu.IndexOf('static void barrier_transition(')
    if ($start -lt 0 -or $end -le $start) { throw 'Blood D3D12 fence code changed' }
    $gpu = Replace-HostFragment $gpu ($gpu.Substring($start, $end - $start)) ('#include "d3d12_queue.h"' + "`n")
    $gpu = Replace-HostFragment $gpu 'g->fence_next = 0uLL;' 'g->fence_next = 0uLL;
    g->pp_unfenced = false;
    g->ring_ix = 0;'
    $gpu = Replace-HostFragment $gpu 'uint64_t sig = ++g->fence_next;
    HRESULT shr = ID3D12CommandQueue_Signal(g->shared->queue, g->fence, sig);
    if (shr == DXGI_ERROR_DEVICE_REMOVED || shr == DXGI_ERROR_DEVICE_RESET)' 'if (!pp_signal(g))'
    $gpu = Replace-HostFragment $gpu 'g->ring_fence[ri] = sig;' 'uint64_t sig = g->fence_next;
    g->ring_fence[ri] = sig;'
    $gpu = Replace-HostFragment $gpu 'wait_gpu_idle(g);
    drop_targets(g);
    if (!g->shared' 'if (!wait_gpu_idle(g)) return false;
    drop_targets(g);
    if (!g->shared'
    $gpu = Replace-HostFragment $gpu 'wait_gpu_idle(g);
    COM_RELEASE(g->images[image' 'if (!wait_gpu_idle(g)) return;
    COM_RELEASE(g->images[image'
    $gpu = Replace-HostFragment $gpu 'wait_gpu_idle(g);
    COM_RELEASE(g->externals[slot' 'if (!wait_gpu_idle(g)) return false;
    COM_RELEASE(g->externals[slot'
    # Copy and readback use the same allocator. A failed wait must not
    # publish a texture, read stale data, or reuse that allocator.
    $start = $gpu.IndexOf('static bool upload_rgba_to_tex(')
    $end = $gpu.IndexOf('#include "d3d12_upload.h"')
    if ($start -lt 0 -or $end -le $start) { throw 'Blood texture copy code changed' }
    $copy = $gpu.Substring($start, $end - $start)
    $gpu = Replace-HostFragment $gpu $copy ($copy.Replace('wait_gpu_idle(g);', 'if (!wait_gpu_idle(g)) { COM_RELEASE(stage); COM_RELEASE(tex); return false; }'))
    $gpu = Replace-HostFragment $gpu "wait_gpu_idle(g);`n    ID3D12CommandAllocator *alloc" "if (!wait_gpu_idle(g)) return 0;`n    ID3D12CommandAllocator *alloc"
    $gpu = Replace-HostFragment $gpu "pp_execute(g, lists);`n    wait_gpu_idle(g);" "pp_execute(g, lists);`n    if (!wait_gpu_idle(g)) return 0;"
    $gpu = Replace-HostFragment $gpu 'i < RING_COUNT; i++) {
        if (FAILED(ID3D12Device_CreateCommandAllocator' 'i < pp_frame_slots(g); i++) {
        if (FAILED(ID3D12Device_CreateCommandAllocator'
    $gpu = Replace-HostFragment $gpu 'g->ring_ix = (g->ring_ix + 1u) % RING_COUNT;' 'if (!g->headless) g->ring_ix = (ri + 1u) % RING_COUNT;'
    # Reserve frame scratch now, commit its pages on first use.
    $gpu = Replace-HostFragment $gpu 'g->quads    = calloc(MAX_QUADS, sizeof(QuadInst));
    g->tris     = calloc(MAX_TRIS, sizeof(TriInst));
    g->glyphs   = calloc(MAX_GLYPHS, sizeof(GlyphInst));
    g->clips    = calloc(MAX_CLIPS, sizeof(ClipRect));
    g->imgs     = calloc(MAX_IMAGE_INSTS, sizeof(ImageInst));' 'pp_create_instances(g);'
    $gpu = Replace-HostFragment $gpu 'g->text     = ui_text_create(g->scale);' 'g->text = ui_text_create(g->scale);
    pp_bind_glyph_output(g->text, g->glyphs);'
    $gpu = Replace-HostFragment $gpu 'ui_text_begin_frame(g->text);' 'if (!pp_reserve_instances(g, quad_count, tri_count, image_count, clip_count, run_count)) return 0;
    ui_text_begin_frame(g->text);'
    $gpu = Replace-HostFragment $gpu 'free(g->imgs);
    free(g->clips);
    free(g->glyphs);
    free(g->tris);
    free(g->quads);' 'if (g->quads) VirtualFree(g->quads, 0, MEM_RELEASE);'
    $start = $gpu.IndexOf('    // 3. Persistent triple-buffered UPLOAD ring')
    $end = $gpu.IndexOf('    return configure_targets(g);', [Math]::Max(0, $start))
    if ($start -lt 0 -or $end -le $start) { throw 'Blood D3D12 upload layout changed' }
    $gpu = Replace-HostFragment $gpu ($gpu.Substring($start, $end - $start)) @'
    // Explicitly typed null SRVs return transparent black. Allocate the real
    // glyph texture once shaping has established the initial row count.
    g->pp_atlas_height = 0;
    write_tex_srv(dev, NULL, DXGI_FORMAT_R8_UNORM, srv_cpu(g, SRV_SLOT_ATLAS));
    write_tex_srv(dev, NULL, DXGI_FORMAT_R8G8B8A8_UNORM_SRGB, srv_cpu(g, SRV_SLOT_DUMMY));

'@
    $gpu = Replace-HostFragment $gpu 'uint32_t ri = g->ring_ix;' 'if (!pp_prepare_atlas(g, gn)) return 0uLL;
    if (!pp_reserve_frame(g, qn, tn, gn, upload_cn, sn, in_n)) return 0uLL;
    uint32_t ri = g->ring_ix;'
    $gpu = Replace-HostFragment $gpu 'memcpy(g->atlas_upload_ptr + (size_t)dy0 * UI_ATLAS_DIM,' @'
if (!pp_reserve_rows(g, rows)) {
            ui_text_mark_dirty_range(g->text, dy0, dy1);
            (void)ID3D12GraphicsCommandList_Close(g->cmd);
            return 0uLL;
        }
        memcpy(g->atlas_upload_ptr,
'@
    $gpu = Replace-HostFragment $gpu '.Offset = (uint64_t)dy0 * UI_ATLAS_DIM,' '.Offset = 0uLL,'
    # Same-size RGBA replacements (notably the animated settings backdrop)
    # can overwrite the texture once the host has fenced previous draws.
    # AddRef keeps the original slot valid on every upload failure path.
    $gpu = Replace-HostFragment $gpu 'DXGI_FORMAT tex_fmt, ID3D12Resource **out_tex' 'DXGI_FORMAT tex_fmt, ID3D12Resource *reuse, const PpWave *wave, ID3D12Resource **out_tex'
    $gpu = Replace-HostFragment $gpu 'ID3D12Resource *tex = create_tex2d(dev, w, h, tex_fmt,' 'ID3D12Resource *tex = reuse;
    if (reuse) ID3D12Resource_AddRef(reuse);
    else tex = create_tex2d(dev, w, h, tex_fmt,'
    $gpu = Replace-HostFragment $gpu "D3D12_TEXTURE_COPY_LOCATION dst_loc = {`n        .pResource = tex," 'if (reuse) barrier_transition(g->cmd, tex, D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE, D3D12_RESOURCE_STATE_COPY_DEST);
    D3D12_TEXTURE_COPY_LOCATION dst_loc = {
        .pResource = tex,'
    # Without compute support, draw directly into the copy footprint. Ordinary
    # images and external pixels continue to use the original row copy.
    $gpu = '#include "background_upload.h"' + "`n" + $gpu
    $gpu = Replace-HostFragment $gpu '!g->shared->device || !pixels || w == 0u' '!g->shared->device || (!pixels && !wave) || w == 0u'
    $gpu = Replace-HostFragment $gpu "uint32_t tight = w * 4u;`n    for (uint32_t y = 0u; y < h; y++) {" @'
if (wave && !pp_draw_wave(mapped, aligned_pitch, w, h, wave)) {
        ID3D12Resource_Unmap(stage, 0u, NULL);
        COM_RELEASE(stage);
        COM_RELEASE(tex);
        return false;
    }
    uint32_t tight = w * 4u;
    for (uint32_t y = 0u; !wave && y < h; y++) {
'@
    $gpu = Replace-HostFragment $gpu 'rb, fmt, &tex)' 'rb, fmt, NULL, NULL, &tex)'
    $gpu = Replace-HostFragment $gpu 'uint32_t ui_gpu_upload_image(UiGpu *g, uint32_t image, const uint8_t *rgba, uint64_t len, uint32_t w, uint32_t h) {' @'
uint32_t pp_gpu_image(UiGpu *, uint32_t, const uint8_t *, uint64_t, uint32_t, uint32_t, const PpWave *);
#include "d3d12_chrome.h"
uint32_t ui_gpu_upload_image(UiGpu *g, uint32_t image, const uint8_t *rgba, uint64_t len, uint32_t w, uint32_t h) {
    return pp_gpu_image(g, image, rgba, len, w, h, NULL);
}
uint32_t pp_gpu_image(UiGpu *g, uint32_t image, const uint8_t *rgba, uint64_t len, uint32_t w, uint32_t h, const PpWave *wave) {
'@
    $gpu = Replace-HostFragment $gpu 'if (!g || !rgba || w == 0u' 'if (!g || g->device_lost || !g->shared || (!rgba && !wave) || w == 0u'
    $gpu = Replace-HostFragment $gpu 'if (len < need) return 0u;' 'if (!wave && len < need) return 0u;'
    $gpu = Replace-HostFragment $gpu 'if (!upload_rgba_to_tex(g, rgba, w, h, w * 4u, DXGI_FORMAT_R8G8B8A8_UNORM_SRGB, &tex))' 'TexSlot *old = &g->images[slot - 1u];
    ID3D12Resource *reuse = (old->w == w && old->h == h) ? old->tex : NULL;
    bool computed = wave && pp_stage_wave(g, slot, old->pp_computed ? reuse : NULL, w, h, wave, &tex);
    if (computed && tex == reuse) return slot;
    if (g->device_lost) return 0;
    if (old->pp_computed) reuse = NULL;
    if (!computed && !upload_rgba_to_tex(g, rgba, w, h, w * 4u, DXGI_FORMAT_R8G8B8A8_UNORM_SRGB, reuse, wave, &tex))'
    $gpu = Replace-HostFragment $gpu 'COM_RELEASE(g->images[image - 1u].tex);' 'if (g->pp_pending_wave == image) g->pp_pending_wave = 0;
    COM_RELEASE(g->images[image - 1u].tex);'
    $gpu = Replace-HostFragment $gpu 'g->images[slot - 1u] = (TexSlot){ .tex = tex, .w = w, .h = h, .premul = false };' 'g->images[slot - 1u] = (TexSlot){ .tex = tex, .w = w, .h = h, .pp_computed = computed };'
    $gpu = Replace-HostFragment $gpu 'write_tex_srv(g->shared->device, tex, DXGI_FORMAT_R8G8B8A8_UNORM_SRGB, srv_cpu(g, SRV_SLOT_IMAGES' 'write_tex_srv(g->shared->device, tex, computed ? DXGI_FORMAT_R8_UNORM : DXGI_FORMAT_R8G8B8A8_UNORM_SRGB, srv_cpu(g, SRV_SLOT_IMAGES'
    $gpu = Replace-HostFragment $gpu 'ID3D12GraphicsCommandList_SetGraphicsRootSignature(g->cmd, g->shared->root_sig);' 'pp_record_wave(g, ri);
    ID3D12GraphicsCommandList_SetGraphicsRootSignature(g->cmd, g->shared->root_sig);'
    $gpu = Replace-HostFragment $gpu 'if (!use_offscreen && g->swapchain) {' 'g->pp_pending_wave = 0;
    if (!use_offscreen && g->swapchain) {'
    [IO.File]::WriteAllText($gpuPath,$gpu,$utf8)
} finally { Pop-Location }
