# Experimental Direct3D 11 host for Blood UI

This is the Picarina experiment on Windows x64. The stock build uses D3D12. Select the experimental host at build time. Each executable loads its own graphics API on demand. No registry setting or additional renderer process is involved.

## Build and verify

Use the normal Picarina build environment and the Windows SDK with FXC. D3D12 uses DXC for its palette and compute shaders. Keep the output directories separate.

```powershell
.\tools\Build.ps1 -Renderer D3D11 -Output dist\d3d11\picarina.exe
.\tools\Build.ps1 -Renderer D3D12 -Output dist\d3d12\picarina.exe
.\tools\Build.ps1 -Renderer D3D11 -RendererSmoke
.\tools\Build.ps1 -Renderer D3D12 -RendererSmoke
python tools\RecordPanelGap.py --renderer D3D11
python tools\RecordPanelGap.py --renderer D3D12
```

The smoke test uses GCC, WARP and a real hardware adapter. It creates no HWND. It checks odd-width readback, layers, glyphs, the compute backdrop, slot replacement, device recovery and DirectComposition swapchain resize. D3D11 additionally checks idle completion, shared-device concurrent frames and clipped outline coverage. Use `-DebugLayer` with the Windows Graphics Tools installed to validate resource bindings.

For a paired offscreen measurement, install Python 3.10+ with psutil and run the following from the project root.

```powershell
.\tools\Build.ps1 -Renderer D3D12 -RendererBench -Output dist\bench-d3d12.exe
.\tools\Build.ps1 -Renderer D3D11 -RendererBench -Output dist\bench-d3d11.exe
python tools\RendererBench.py dist\bench-d3d12.exe dist\bench-d3d11.exe --runs 4
```

The driver alternates execution order. Each process creates the General settings scene from the default configuration at 125% scale, renders a first frame, warms up, then measures 75 cached-scene backdrop updates and 600 full redraws at a 100 Hz target. The headless path waits for GPU completion. The timings include CPU scene work and synchronization. They do not measure the monitor refresh rate. The benchmark writes per-run data to `dist/renderer-bench.json`. Private bytes measure committed memory. USS counts resident pages unique to the process. The final BGRA images must have identical alpha and differ by at most one level per color channel.

## Integration boundary

* `../UiD3D11.ps1` selects the compiled host and its import library in a private build directory. It takes scene partitioning, text shaping, draw order, generation management and PNG output from the locked Blood UI package. Each section has unique anchors. Review those anchors and rerun both backends when updating the lockfile.
* `device.h` owns the adapter, the immediate context and the shared shaders. `sync.h` provides completion tokens. `targets.h` manages the flip chain and readback staging. `draw.h` uploads the six scene streams and issues the instanced draws. Window handles, DirectComposition visuals, the message pump and input remain with Blood.
* `Shaders.ps1` compiles the pinned HLSL to Shader Model 5 DXBC during the build. Both renderers use `../UiImageShader.ps1` to apply the same image and palette sampling rules. A direct lookup is restricted to the untinted, unclipped, full-size backdrop. Large transparent outlines use disjoint scissor rectangles with the original vertices and pixel shader.
* Picarina supplies the packed icon IDs, native GDI paint bridge, viewer strip and animated backdrop. Those hooks live in `../ui_instances.h`, `../ui_chrome.h`, `images.h`, `targets.h` and `wave.h`. A standalone Blood package would need shared upstream scene headers and a separate adapter for those application hooks.

The selector's parallel first-frame shading is independent of the graphics API. Compare builds of the same revision to isolate backend effects. Comparing against an older executable also measures the selector change.
