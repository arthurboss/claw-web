// HDR spike: WebGPU canvas with rgba16float + extended tone mapping (emdawnwebgpu port).
// Uses only the standard webgpu.h C API plus the Emscripten surface source and
// WGPUSurfaceColorManagement chain. No EM_JS. Async requests use callbacks that
// are completed from the browser event loop (emscripten_set_main_loop).

#include <webgpu/webgpu.h>
#include <emscripten/emscripten.h>
#include <emscripten/html5.h>

#include <cstdint>
#include <cstdio>
#include <cstring>
#include <string>

namespace {

constexpr const char* kFormatName = "rgba16float";
constexpr const char* kToneMappingName = "extended";
constexpr const char* kColorSpaceName = "srgb";
constexpr uint32_t kWidth = 640;
constexpr uint32_t kHeight = 480;

// Layout (uv: (0,0) top-left):
//   row 1: SDR white 1.0 | 2.0 | 4.0 (grey-white, same value in rgb)
//   row 2: warm orange base at 1x | 3x
// Background is black (0,0,0).
const char* kShader = R"WGSL(
struct VSOut {
  @builtin(position) pos: vec4f,
  @location(0) uv: vec2f,
};

@vertex
fn vs_main(@builtin(vertex_index) vi: u32) -> VSOut {
  var corners = array<vec2f, 3>(
    vec2f(-1.0, -1.0),
    vec2f( 3.0, -1.0),
    vec2f(-1.0,  3.0));
  let q = corners[vi];
  var out: VSOut;
  out.pos = vec4f(q, 0.0, 1.0);
  out.uv = vec2f(q.x * 0.5 + 0.5, 0.5 - q.y * 0.5);
  return out;
}

fn in_rect(uv: vec2f, x0: f32, x1: f32, y0: f32, y1: f32) -> bool {
  return uv.x >= x0 && uv.x < x1 && uv.y >= y0 && uv.y < y1;
}

@fragment
fn fs_main(inp: VSOut) -> @location(0) vec4f {
  let uv = inp.uv;
  let orange = vec3f(1.0, 0.45, 0.10);
  var c = vec3f(0.0);

  let row1 = uv.y >= 0.10 && uv.y < 0.45;
  let row2 = uv.y >= 0.55 && uv.y < 0.90;

  if (row1) {
    if (in_rect(uv, 0.05, 0.31, 0.10, 0.45)) { c = vec3f(1.0); }
    if (in_rect(uv, 0.36, 0.64, 0.10, 0.45)) { c = vec3f(2.0); }
    if (in_rect(uv, 0.69, 0.95, 0.10, 0.45)) { c = vec3f(4.0); }
  }
  if (row2) {
    if (in_rect(uv, 0.05, 0.47, 0.55, 0.90)) { c = orange * 1.0; }
    if (in_rect(uv, 0.53, 0.95, 0.55, 0.90)) { c = orange * 3.0; }
  }
  return vec4f(c, 1.0);
}
)WGSL";

WGPUInstance g_instance = nullptr;
WGPUSurface g_surface = nullptr;
WGPUAdapter g_adapter = nullptr;
WGPUDevice g_device = nullptr;
WGPUQueue g_queue = nullptr;
WGPURenderPipeline g_pipeline = nullptr;

bool g_adapterDone = false;
bool g_deviceDone = false;
bool g_failed = false;
bool g_printedOk = false;
int g_frame = 0;

enum class Stage { RequestAdapter, RequestDevice, Render };
Stage g_stage = Stage::RequestAdapter;

WGPUStringView SV(const char* s) { return WGPUStringView{s, WGPU_STRLEN}; }

void Fail(const char* what, const char* detail) {
  fprintf(stderr, "SPIKE_FAIL %s: %s\n", what, detail ? detail : "(no detail)");
  g_failed = true;
}

std::string ToStd(WGPUStringView v) {
  if (!v.data) return std::string();
  if (v.length == WGPU_STRLEN) return std::string(v.data);
  return std::string(v.data, v.length);
}

void OnAdapter(WGPURequestAdapterStatus status, WGPUAdapter adapter, WGPUStringView message,
               void* /*u1*/, void* /*u2*/) {
  if (status != WGPURequestAdapterStatus_Success || adapter == nullptr) {
    Fail("requestAdapter", ToStd(message).c_str());
    return;
  }
  g_adapter = adapter;
  g_adapterDone = true;
}

void OnDevice(WGPURequestDeviceStatus status, WGPUDevice device, WGPUStringView message,
              void* /*u1*/, void* /*u2*/) {
  if (status != WGPURequestDeviceStatus_Success || device == nullptr) {
    Fail("requestDevice", ToStd(message).c_str());
    return;
  }
  g_device = device;
  g_deviceDone = true;
}

void OnDeviceLost(WGPUDevice const* /*device*/, WGPUDeviceLostReason reason, WGPUStringView message,
                  void* /*u1*/, void* /*u2*/) {
  if (reason == WGPUDeviceLostReason_Destroyed) return;
  Fail("device lost", ToStd(message).c_str());
}

void OnUncapturedError(WGPUDevice const* /*device*/, WGPUErrorType type, WGPUStringView message,
                       void* /*u1*/, void* /*u2*/) {
  fprintf(stderr, "SPIKE_FAIL WebGPU error (type %d): %s\n", static_cast<int>(type),
          ToStd(message).c_str());
  g_failed = true;
}

bool SurfaceSupportsFormat(WGPUTextureFormat wanted) {
  WGPUSurfaceCapabilities caps = {};
  if (wgpuSurfaceGetCapabilities(g_surface, g_adapter, &caps) != WGPUStatus_Success) {
    Fail("surfaceGetCapabilities", "call failed");
    return false;
  }
  bool found = false;
  for (size_t i = 0; i < caps.formatCount; ++i) {
    if (caps.formats[i] == wanted) found = true;
  }
  wgpuSurfaceCapabilitiesFreeMembers(caps);
  return found;
}

bool BuildResources() {
  g_queue = wgpuDeviceGetQueue(g_device);
  if (!g_queue) {
    Fail("deviceGetQueue", "null queue");
    return false;
  }

  if (!SurfaceSupportsFormat(WGPUTextureFormat_RGBA16Float)) {
    Fail("surface format", "rgba16float not listed in surface capabilities");
    return false;
  }

  // Configure the canvas: rgba16float, sRGB color space, extended tone mapping.
  WGPUSurfaceColorManagement colorManagement = {};
  colorManagement.chain.sType = WGPUSType_SurfaceColorManagement;
  colorManagement.colorSpace = WGPUPredefinedColorSpace_SRGB;
  colorManagement.toneMappingMode = WGPUToneMappingMode_Extended;

  WGPUSurfaceConfiguration config = {};
  config.nextInChain = &colorManagement.chain;
  config.device = g_device;
  config.format = WGPUTextureFormat_RGBA16Float;
  config.usage = WGPUTextureUsage_RenderAttachment;
  config.width = kWidth;
  config.height = kHeight;
  config.alphaMode = WGPUCompositeAlphaMode_Opaque;
  config.presentMode = WGPUPresentMode_Fifo;
  wgpuSurfaceConfigure(g_surface, &config);

  // Shader + pipeline.
  WGPUShaderSourceWGSL wgsl = {};
  wgsl.chain.sType = WGPUSType_ShaderSourceWGSL;
  wgsl.code = SV(kShader);

  WGPUShaderModuleDescriptor moduleDesc = {};
  moduleDesc.nextInChain = &wgsl.chain;
  WGPUShaderModule module = wgpuDeviceCreateShaderModule(g_device, &moduleDesc);
  if (!module) {
    Fail("createShaderModule", "null module");
    return false;
  }

  WGPUColorTargetState target = {};
  target.format = WGPUTextureFormat_RGBA16Float;
  target.writeMask = WGPUColorWriteMask_All;

  WGPUFragmentState fragment = {};
  fragment.module = module;
  fragment.entryPoint = SV("fs_main");
  fragment.targetCount = 1;
  fragment.targets = &target;

  WGPURenderPipelineDescriptor pipelineDesc = {};
  pipelineDesc.vertex.module = module;
  pipelineDesc.vertex.entryPoint = SV("vs_main");
  pipelineDesc.primitive.topology = WGPUPrimitiveTopology_TriangleList;
  pipelineDesc.multisample.count = 1;
  pipelineDesc.multisample.mask = 0xFFFFFFFFu;
  pipelineDesc.fragment = &fragment;

  g_pipeline = wgpuDeviceCreateRenderPipeline(g_device, &pipelineDesc);
  wgpuShaderModuleRelease(module);
  if (!g_pipeline) {
    Fail("createRenderPipeline", "null pipeline");
    return false;
  }
  return true;
}

void RenderFrame() {
  WGPUSurfaceTexture surfaceTexture = {};
  wgpuSurfaceGetCurrentTexture(g_surface, &surfaceTexture);
  if (surfaceTexture.status != WGPUSurfaceGetCurrentTextureStatus_SuccessOptimal &&
      surfaceTexture.status != WGPUSurfaceGetCurrentTextureStatus_SuccessSuboptimal) {
    char buf[96];
    snprintf(buf, sizeof(buf), "status %d", static_cast<int>(surfaceTexture.status));
    Fail("surfaceGetCurrentTexture", buf);
    return;
  }

  WGPUTextureView view = wgpuTextureCreateView(surfaceTexture.texture, nullptr);

  WGPURenderPassColorAttachment attachment = {};
  attachment.view = view;
  attachment.depthSlice = WGPU_DEPTH_SLICE_UNDEFINED;
  attachment.loadOp = WGPULoadOp_Clear;
  attachment.storeOp = WGPUStoreOp_Store;
  attachment.clearValue = WGPUColor{0.0, 0.0, 0.0, 1.0};

  WGPURenderPassDescriptor passDesc = {};
  passDesc.colorAttachmentCount = 1;
  passDesc.colorAttachments = &attachment;

  WGPUCommandEncoder encoder = wgpuDeviceCreateCommandEncoder(g_device, nullptr);
  WGPURenderPassEncoder pass = wgpuCommandEncoderBeginRenderPass(encoder, &passDesc);
  wgpuRenderPassEncoderSetPipeline(pass, g_pipeline);
  wgpuRenderPassEncoderDraw(pass, 3, 1, 0, 0);
  wgpuRenderPassEncoderEnd(pass);
  WGPUCommandBuffer commands = wgpuCommandEncoderFinish(encoder, nullptr);
  wgpuQueueSubmit(g_queue, 1, &commands);

  wgpuCommandBufferRelease(commands);
  wgpuRenderPassEncoderRelease(pass);
  wgpuCommandEncoderRelease(encoder);
  wgpuTextureViewRelease(view);
  wgpuTextureRelease(surfaceTexture.texture);

  // WebGPU has no present acknowledgement. The canvas is composited between
  // requestAnimationFrame callbacks, so the start of frame 1 means frame 0 was shown.
  if (!g_printedOk && g_frame == 1) {
    g_printedOk = true;
    printf("SPIKE_OK format=%s toneMapping=%s colorSpace=%s\n", kFormatName, kToneMappingName,
           kColorSpaceName);
  }
}

void MainLoopFrame() {
  if (g_failed) {
    emscripten_cancel_main_loop();
    return;
  }
  wgpuInstanceProcessEvents(g_instance);

  switch (g_stage) {
    case Stage::RequestAdapter:
      if (g_adapterDone) {
        WGPUDeviceDescriptor deviceDesc = {};
        deviceDesc.label = SV("hdr-spike-device");
        deviceDesc.deviceLostCallbackInfo.mode = WGPUCallbackMode_AllowSpontaneous;
        deviceDesc.deviceLostCallbackInfo.callback = OnDeviceLost;
        deviceDesc.uncapturedErrorCallbackInfo.callback = OnUncapturedError;

        WGPURequestDeviceCallbackInfo deviceCb = {};
        deviceCb.mode = WGPUCallbackMode_AllowSpontaneous;
        deviceCb.callback = OnDevice;
        wgpuAdapterRequestDevice(g_adapter, &deviceDesc, deviceCb);
        g_stage = Stage::RequestDevice;
      }
      break;
    case Stage::RequestDevice:
      if (g_deviceDone) {
        if (!BuildResources()) {
          emscripten_cancel_main_loop();
          return;
        }
        g_stage = Stage::Render;
      }
      break;
    case Stage::Render:
      RenderFrame();
      ++g_frame;
      break;
  }

  if (g_failed) emscripten_cancel_main_loop();
}

}  // namespace

int main() {
  g_instance = wgpuCreateInstance(nullptr);
  if (!g_instance) {
    fprintf(stderr, "SPIKE_FAIL wgpuCreateInstance returned null (WebGPU unavailable?)\n");
    return 1;
  }

  WGPUEmscriptenSurfaceSourceCanvasHTMLSelector canvasSource = {};
  canvasSource.chain.sType = WGPUSType_EmscriptenSurfaceSourceCanvasHTMLSelector;
  canvasSource.selector = SV("#canvas");

  WGPUSurfaceDescriptor surfaceDesc = {};
  surfaceDesc.nextInChain = &canvasSource.chain;
  surfaceDesc.label = SV("hdr-spike-canvas");
  g_surface = wgpuInstanceCreateSurface(g_instance, &surfaceDesc);
  if (!g_surface) {
    fprintf(stderr, "SPIKE_FAIL wgpuInstanceCreateSurface: no #canvas or no webgpu context\n");
    return 1;
  }

  WGPURequestAdapterOptions adapterOptions = {};
  adapterOptions.compatibleSurface = g_surface;

  WGPURequestAdapterCallbackInfo adapterCb = {};
  adapterCb.mode = WGPUCallbackMode_AllowSpontaneous;
  adapterCb.callback = OnAdapter;
  wgpuInstanceRequestAdapter(g_instance, &adapterOptions, adapterCb);

  emscripten_set_main_loop(MainLoopFrame, 0, true);
  return 0;
}
