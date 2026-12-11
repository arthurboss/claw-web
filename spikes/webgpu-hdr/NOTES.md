# WebGPU HDR spike: notes

## Toolchain
- Emscripten 7.0.4. `--use-port=emdawnwebgpu` downloads on first use: Dawn release `v20261105.214757`, into `emsdk/upstream/emscripten/cache/ports/emdawnwebgpu/`.
- Must link with `em++` (emcc refuses: "emdawnwebgpu requires C++").
- Header: `.../cache/ports/emdawnwebgpu/emdawnwebgpu_pkg/webgpu/include/webgpu/webgpu.h`.
- Port JS: `.../emdawnwebgpu_pkg/webgpu/src/library_webgpu.js`.

## HDR API (native C API, no EM_JS needed)
- Surface source: `WGPUEmscriptenSurfaceSourceCanvasHTMLSelector` (sType `WGPUSType_EmscriptenSurfaceSourceCanvasHTMLSelector`, `selector` = `"#canvas"`), chained into `WGPUSurfaceDescriptor.nextInChain`, passed to `wgpuInstanceCreateSurface`.
- Color management: `WGPUSurfaceColorManagement` (sType `WGPUSType_SurfaceColorManagement`) with `colorSpace = WGPUPredefinedColorSpace_SRGB` and `toneMappingMode = WGPUToneMappingMode_Extended`, chained into **`WGPUSurfaceConfiguration.nextInChain`** before `wgpuSurfaceConfigure`. The header comment says "chained in WGPUSurfaceDescriptor", but the port only reads it in `surfaceConfigure`.
- Format: `WGPUTextureFormat_RGBA16Float`. Check it with `wgpuSurfaceGetCapabilities(surface, adapter, &caps)` and free with `wgpuSurfaceCapabilitiesFreeMembers`.
- Usage: `WGPUTextureUsage_RenderAttachment`; `alphaMode = WGPUCompositeAlphaMode_Opaque`; `presentMode = WGPUPresentMode_Fifo`.

## Async requests
- `wgpuInstanceRequestAdapter(instance, &opts, WGPURequestAdapterCallbackInfo)` and `wgpuAdapterRequestDevice(adapter, &desc, WGPURequestDeviceCallbackInfo)`.
- Set `callbackInfo.mode = WGPUCallbackMode_AllowSpontaneous`. Callbacks then complete without `wgpuInstanceWaitAny` and without ASYNCIFY.
- The spike drives everything from `emscripten_set_main_loop`, calling `wgpuInstanceProcessEvents` each frame.
- Device errors: `WGPUDeviceDescriptor.uncapturedErrorCallbackInfo` and `deviceLostCallbackInfo`.

## Gotchas
- `wgpuSurfaceConfigure` does not set the canvas size. The `<canvas>` width/height attributes must be 640x480.
- The selector is read as a NUL-terminated C string (`findCanvasEventTarget`), so use a literal, not a non-terminated view.
- The port maps `toneMappingMode` 1 to `'standard'` and 2 to `'extended'`, and `colorSpace` 1 to `'srgb'`.
- WebGPU has no present acknowledgement. `SPIKE_OK` is printed at the start of frame 1, which is after frame 0 was composited between rAF callbacks. This is a frame-boundary approximation, not a real present callback.
- Must use `WGPUStringView` for entry points and labels. `WGPU_STRLEN` means NUL-terminated.
- Pipeline needs `multisample.mask = 0xFFFFFFFF` set explicitly; zero is not the default.

## Layout (uv, origin top-left)
- Row 1: white `1.0`, `2.0`, `4.0` (rgb equal), three patches side by side.
- Row 2: warm orange `(1.0, 0.45, 0.10)` at 1x and 3x.
- Background `(0,0,0)`.
- Output values are written as-is; the spike does not apply its own transfer function.

## Verified (in this environment)
- `build.sh` compiles with `-Wall -Wextra` and no warnings.
- Output: `index.html` 934 B, `spike.js` 19,528 B, `spike.wasm` 46,258 B.
- Headless Chrome (SwiftShader, `navigator.gpu` present): page logs `SPIKE_OK format=rgba16float toneMapping=extended colorSpace=srgb`. No WebGPU error lines appeared.
- Screenshot shows the five patches in the expected layout. The screenshot is SDR, so the 2x/4x patches clamp to white and 3x orange clamps to yellow.

## Not verified
- True HDR brightness on an HDR display.
- Whether Chrome interprets the rgba16float `srgb` + `extended` values as linear light or as sRGB-encoded. This decides whether 2.0 and 4.0 read as 2x and 4x SDR white on screen.
- Safari and Firefox. Only Chrome was run.
