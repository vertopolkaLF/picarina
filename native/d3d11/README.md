# Direct3D 11 host for Blood UI

The standard Windows build uses [blood-ui-d3d11 v0.1.0](https://github.com/vertopolkaLF/blood-ui-d3d11/tree/v0.1.0). Picarina keeps an exact source snapshot in `vendor/blood-ui-d3d11` so builds also work without a sibling checkout. The alternative D3D12 build uses the original Blood renderer. Each binary loads its own graphics API on demand. The area hotkey runs in the tray process. A standalone viewer can start without the tray.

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

The upstream smoke test counts handles for the entire process, so its diagnostic executable uses a fixed WARP worker count. The normal build keeps parallel software rasterization. The standalone library tests check waitable handle lifetime across 512 resizes on parallel WARP.

For a paired offscreen measurement, install Python 3.10+ with psutil and run the following from the project root.

```powershell
.\tools\Build.ps1 -Renderer D3D12 -RendererBench -Output dist\bench-d3d12.exe
.\tools\Build.ps1 -Renderer D3D11 -RendererBench -Output dist\bench-d3d11.exe
python tools\RendererBench.py dist\bench-d3d12.exe dist\bench-d3d11.exe --runs 4
```

The driver alternates execution order. Each process creates the General settings scene from the default configuration at 125% scale, renders a first frame, warms up, then measures 75 cached-scene backdrop updates and 600 full redraws at a 100 Hz target. The headless path waits for GPU completion. The timings include CPU scene work and synchronization. They do not measure the monitor refresh rate. The benchmark writes per-run data to `dist/renderer-bench.json`. Private bytes measure committed memory. USS counts resident pages unique to the process. The final BGRA images must have identical alpha and differ by at most one level per color channel.

## Integration boundary

The snapshot owns device sharing and recovery, the flip chain, staging, clipping, instance streams, GPU completion, the stock shaders and PNG output. The Blood API, window handles, DirectComposition visuals, message pump and input continue to come from the locked Blood UI package.

`../UiD3D11.ps1` validates the locked UI hash and installs a fixed Windows manifest in the temporary build workspace. It does not parse Direct3D 12 source. The `UI11_CUSTOM_HOST` build flag enables the adapter in this directory. The adapter owns the icon sheet, text and scene memory policies, animated palette and native GDI paint bridge. The shader in `ui11_image.hlsl` supplies the custom image sampler and direct backdrop lookup. FXC compiles the shader variants offline. Users do not need a shader compiler.

The Windows shell chooses a backend once per surface in `../ui_surface.h`. Only the standalone viewer's offscreen controls request the software renderer. Its DIB can be blitted straight to the layered window, avoiding hardware initialization and GPU readback. Settings, capture and renderer benchmarks keep the selected Direct3D backend. The viewer can also use that backend if the software surface fails to initialize.

To import a reviewed release from a local checkout, run the following in Picarina. Omit `-Check` on the first command to update the snapshot. Review the diff, then run both renderer smoke tests and the gap checks above.

```powershell
.\tools\SyncD3D11.ps1 -Source ..\blood-ui-d3d11 -Check
```

The selector prepares its first backdrop in parallel with window creation. Compare both renderers at the same revision to keep that optimization constant.
