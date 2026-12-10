// WebGPUBloom.cpp: glow pass for the WebGPU backend. See WebGPUBloom.h for the pipeline and the
// integration steps.

#include "WebGPUBloom.h"

#include <webgpu/webgpu.h>

#include <algorithm>
#include <cstdint>

namespace {

constexpr uint64_t kParamsSize = 16;  // struct Params: 4 x f32

// One WGSL module holds all four entry points. They share group 0: params, source texture,
// linear clamp sampler. Every pass is a fullscreen triangle with no vertex buffers.
const char kBloomShader[] = R"WGSL(
struct Params {
  threshold: f32,
  knee: f32,
  radius: f32,
  intensity: f32,
};

@group(0) @binding(0) var<uniform> P: Params;
@group(0) @binding(1) var srcTex: texture_2d<f32>;
@group(0) @binding(2) var srcSampler: sampler;

struct FsIn {
  @builtin(position) pos: vec4f,
  @location(0) uv: vec2f,
};

@vertex
fn vs_full(@builtin(vertex_index) vi: u32) -> FsIn {
  var corners = array<vec2f, 3>(
    vec2f(-1.0, -1.0),
    vec2f( 3.0, -1.0),
    vec2f(-1.0,  3.0));
  let q = corners[vi];
  var o: FsIn;
  o.pos = vec4f(q, 0.0, 1.0);
  o.uv = vec2f(q.x * 0.5 + 0.5, 0.5 - q.y * 0.5);
  return o;
}

fn tap(uv: vec2f) -> vec3f {
  return textureSampleLevel(srcTex, srcSampler, uv, 0.0).rgb;
}

fn srgb_to_linear(c: vec3f) -> vec3f {
  let lo = c / 12.92;
  let hi = pow((c + vec3f(0.055)) / 1.055, vec3f(2.4));
  return select(lo, hi, c > vec3f(0.04045));
}

// Bright pass. Source is the sRGB-encoded scene. Soft knee (Unity-style) on the linear max
// channel. The colour is scaled, not clamped, so hue is kept.
@fragment
fn fs_bright(i: FsIn) -> @location(0) vec4f {
  let c = srgb_to_linear(tap(i.uv));
  let m = max(c.r, max(c.g, c.b));
  let hard = max(m - P.threshold, 0.0);
  let soft0 = clamp(m - P.threshold + P.knee, 0.0, 2.0 * P.knee);
  let soft = soft0 * soft0 / max(4.0 * P.knee, 1e-5);
  let w = max(soft, hard) / max(m, 1e-5);
  return vec4f(c * w, 1.0);
}

// Dual-filter downsample: centre x4 plus four diagonals, weights 4/8 and 1/8 each.
@fragment
fn fs_down(i: FsIn) -> @location(0) vec4f {
  let t = P.radius / vec2f(textureDimensions(srcTex, 0));
  let c = tap(i.uv) * 4.0
        + tap(i.uv + vec2f(-t.x, -t.y))
        + tap(i.uv + vec2f( t.x, -t.y))
        + tap(i.uv + vec2f(-t.x,  t.y))
        + tap(i.uv + vec2f( t.x,  t.y));
  return vec4f(c * 0.125, 1.0);
}

// Dual-filter upsample: tent filter, edges weight 2, corners 1, total 12.
@fragment
fn fs_up(i: FsIn) -> @location(0) vec4f {
  let t = P.radius / vec2f(textureDimensions(srcTex, 0));
  let edges = tap(i.uv + vec2f(-t.x, 0.0)) + tap(i.uv + vec2f(t.x, 0.0))
            + tap(i.uv + vec2f(0.0, -t.y)) + tap(i.uv + vec2f(0.0, t.y));
  let corners = tap(i.uv + vec2f(-t.x, -t.y)) + tap(i.uv + vec2f(t.x, -t.y))
              + tap(i.uv + vec2f(-t.x,  t.y)) + tap(i.uv + vec2f(t.x,  t.y));
  let c = edges * 2.0 + corners;
  return vec4f(c * (1.0 / 12.0), 1.0);
}
)WGSL";

WGPUStringView SV(const char* s) { return WGPUStringView{s, WGPU_STRLEN}; }

WGPUBindGroupLayoutEntry LayoutParams() {
    WGPUBindGroupLayoutEntry e = {};
    e.binding = 0;
    e.visibility = WGPUShaderStage_Fragment;
    e.buffer.type = WGPUBufferBindingType_Uniform;
    e.buffer.minBindingSize = kParamsSize;
    return e;
}

WGPURenderPipeline MakePipeline(WGPUDevice device, WGPUPipelineLayout layout, WGPUShaderModule mod,
                                const char* fsEntry, WGPUTextureFormat format, const WGPUBlendState* blend) {
    WGPUColorTargetState ct = {};
    ct.format = format;
    ct.blend = blend;
    ct.writeMask = WGPUColorWriteMask_All;

    WGPUFragmentState fs = {};
    fs.module = mod;
    fs.entryPoint = SV(fsEntry);
    fs.targetCount = 1;
    fs.targets = &ct;

    WGPURenderPipelineDescriptor pd = {};
    pd.layout = layout;
    pd.vertex.module = mod;
    pd.vertex.entryPoint = SV("vs_full");
    pd.primitive.topology = WGPUPrimitiveTopology_TriangleList;
    pd.primitive.frontFace = WGPUFrontFace_CCW;
    pd.primitive.cullMode = WGPUCullMode_None;
    pd.multisample.count = 1;
    pd.multisample.mask = 0xFFFFFFFFu;
    pd.fragment = &fs;
    return wgpuDeviceCreateRenderPipeline(device, &pd);
}

// Records one fullscreen pass. Bright and downsample overwrite their target, so they clear.
// Upsample accumulates into the level that already holds its downsample result, so it loads.
void RunPass(WGPUCommandEncoder encoder, WGPUTextureView dst, WGPURenderPipeline pipe, WGPUBindGroup bind,
             bool additive) {
    WGPURenderPassColorAttachment att = {};
    att.view = dst;
    att.depthSlice = WGPU_DEPTH_SLICE_UNDEFINED;
    att.loadOp = additive ? WGPULoadOp_Load : WGPULoadOp_Clear;
    att.storeOp = WGPUStoreOp_Store;
    att.clearValue = WGPUColor{0.0, 0.0, 0.0, 0.0};

    WGPURenderPassDescriptor rpd = {};
    rpd.colorAttachmentCount = 1;
    rpd.colorAttachments = &att;

    WGPURenderPassEncoder pass = wgpuCommandEncoderBeginRenderPass(encoder, &rpd);
    wgpuRenderPassEncoderSetPipeline(pass, pipe);
    wgpuRenderPassEncoderSetBindGroup(pass, 0, bind, 0, nullptr);
    wgpuRenderPassEncoderDraw(pass, 3, 1, 0, 0);
    wgpuRenderPassEncoderEnd(pass);
    wgpuRenderPassEncoderRelease(pass);
}

}  // namespace

WebGPUBloom::~WebGPUBloom() { Shutdown(); }

bool WebGPUBloom::Init(WGPUDevice device, WGPUQueue queue, WGPUTextureFormat hdrFormat) {
    Shutdown();
    if (!device || !queue) return false;
    m_device = device;
    m_queue = queue;
    m_format = hdrFormat;

    WGPUBindGroupLayoutEntry entries[3] = {};
    entries[0] = LayoutParams();
    entries[1].binding = 1;
    entries[1].visibility = WGPUShaderStage_Fragment;
    entries[1].texture.sampleType = WGPUTextureSampleType_Float;
    entries[1].texture.viewDimension = WGPUTextureViewDimension_2D;
    entries[1].texture.multisampled = WGPU_FALSE;
    entries[2].binding = 2;
    entries[2].visibility = WGPUShaderStage_Fragment;
    entries[2].sampler.type = WGPUSamplerBindingType_Filtering;
    WGPUBindGroupLayoutDescriptor bld = {};
    bld.entryCount = 3;
    bld.entries = entries;
    m_layout = wgpuDeviceCreateBindGroupLayout(m_device, &bld);

    WGPUSamplerDescriptor sd = {};
    sd.label = SV("openclaw-bloom-linear");
    sd.addressModeU = WGPUAddressMode_ClampToEdge;
    sd.addressModeV = WGPUAddressMode_ClampToEdge;
    sd.addressModeW = WGPUAddressMode_ClampToEdge;
    sd.magFilter = WGPUFilterMode_Linear;
    sd.minFilter = WGPUFilterMode_Linear;
    sd.mipmapFilter = WGPUMipmapFilterMode_Nearest;
    sd.lodMinClamp = 0.0f;
    sd.lodMaxClamp = 32.0f;
    sd.maxAnisotropy = 1;
    m_sampler = wgpuDeviceCreateSampler(m_device, &sd);

    WGPUBufferDescriptor bd = {};
    bd.label = SV("openclaw-bloom-params");
    bd.usage = static_cast<WGPUBufferUsage>(WGPUBufferUsage_Uniform | WGPUBufferUsage_CopyDst);
    bd.size = kParamsSize;
    m_params = wgpuDeviceCreateBuffer(m_device, &bd);

    if (!m_layout || !m_sampler || !m_params) {
        Shutdown();
        return false;
    }

    WGPUPipelineLayoutDescriptor pld = {};
    pld.bindGroupLayoutCount = 1;
    pld.bindGroupLayouts = &m_layout;
    m_pipeLayout = wgpuDeviceCreatePipelineLayout(m_device, &pld);

    WGPUShaderSourceWGSL wgsl = {};
    wgsl.chain.sType = WGPUSType_ShaderSourceWGSL;
    wgsl.code = SV(kBloomShader);
    WGPUShaderModuleDescriptor smd = {};
    smd.nextInChain = &wgsl.chain;
    WGPUShaderModule mod = wgpuDeviceCreateShaderModule(m_device, &smd);
    if (!m_pipeLayout || !mod) {
        if (mod) wgpuShaderModuleRelease(mod);
        Shutdown();
        return false;
    }

    // Upsample adds into the existing level: colour One/One. Alpha is not used, so keep it 1.
    WGPUBlendState addBlend = {};
    addBlend.color.operation = WGPUBlendOperation_Add;
    addBlend.color.srcFactor = WGPUBlendFactor_One;
    addBlend.color.dstFactor = WGPUBlendFactor_One;
    addBlend.alpha.operation = WGPUBlendOperation_Add;
    addBlend.alpha.srcFactor = WGPUBlendFactor_One;
    addBlend.alpha.dstFactor = WGPUBlendFactor_Zero;

    m_brightPipe = MakePipeline(m_device, m_pipeLayout, mod, "fs_bright", m_format, nullptr);
    m_downPipe = MakePipeline(m_device, m_pipeLayout, mod, "fs_down", m_format, nullptr);
    m_upPipe = MakePipeline(m_device, m_pipeLayout, mod, "fs_up", m_format, &addBlend);
    wgpuShaderModuleRelease(mod);

    if (!m_brightPipe || !m_downPipe || !m_upPipe) {
        Shutdown();
        return false;
    }
    m_pipelinesReady = true;
    WriteParams();
    return true;
}

void WebGPUBloom::Shutdown() {
    ReleaseLevels();
    if (m_sceneBind) wgpuBindGroupRelease(m_sceneBind);
    m_sceneBind = nullptr;
    m_sceneView = nullptr;
    if (m_upPipe) wgpuRenderPipelineRelease(m_upPipe);
    if (m_downPipe) wgpuRenderPipelineRelease(m_downPipe);
    if (m_brightPipe) wgpuRenderPipelineRelease(m_brightPipe);
    m_upPipe = m_downPipe = m_brightPipe = nullptr;
    if (m_pipeLayout) wgpuPipelineLayoutRelease(m_pipeLayout);
    m_pipeLayout = nullptr;
    if (m_params) wgpuBufferRelease(m_params);
    m_params = nullptr;
    if (m_sampler) wgpuSamplerRelease(m_sampler);
    m_sampler = nullptr;
    if (m_layout) wgpuBindGroupLayoutRelease(m_layout);
    m_layout = nullptr;
    m_pipelinesReady = false;
    m_device = nullptr;
    m_queue = nullptr;
}

void WebGPUBloom::ReleaseLevels() {
    for (Level& L : m_levels) {
        if (L.bind) wgpuBindGroupRelease(L.bind);
        if (L.view) wgpuTextureViewRelease(L.view);
        if (L.texture) wgpuTextureRelease(L.texture);
        L = Level{};
    }
    m_levelCount = 0;
}

void WebGPUBloom::Resize(int width, int height) {
    ReleaseLevels();
    // The scene bind group is cached by view pointer. A new draw target can get the old view's address,
    // which would keep the bloom reading the destroyed, frozen frame (ghost glow after a resize).
    if (m_sceneBind) wgpuBindGroupRelease(m_sceneBind);
    m_sceneBind = nullptr;
    m_sceneView = nullptr;
    if (!m_pipelinesReady || width <= 0 || height <= 0) return;

    // Level 0 is half the scene. Each further level is half the previous one, stopping at
    // kMaxLevels or when a level would drop under 4 texels on a side.
    const int baseW = std::max(1, width / 2);
    const int baseH = std::max(1, height / 2);
    for (int i = 0; i < kMaxLevels; ++i) {
        const int lw = std::max(1, baseW >> i);
        const int lh = std::max(1, baseH >> i);
        if (i > 0 && (lw < 4 || lh < 4)) break;

        WGPUTextureDescriptor td = {};
        td.label = SV("openclaw-bloom-level");
        td.usage = static_cast<WGPUTextureUsage>(WGPUTextureUsage_RenderAttachment | WGPUTextureUsage_TextureBinding);
        td.dimension = WGPUTextureDimension_2D;
        td.size = WGPUExtent3D{static_cast<uint32_t>(lw), static_cast<uint32_t>(lh), 1};
        td.format = m_format;
        td.mipLevelCount = 1;
        td.sampleCount = 1;
        Level& L = m_levels[i];
        L.texture = wgpuDeviceCreateTexture(m_device, &td);
        if (!L.texture) {
            ReleaseLevels();
            return;
        }
        L.view = wgpuTextureCreateView(L.texture, nullptr);
        if (!L.view) {
            ReleaseLevels();
            return;
        }
        m_levelCount = i + 1;
    }

    // Each level's bind group samples that level. The downsample of level i+1 and the upsample of
    // level i-1 use it. Built once here, reused every frame.
    for (int i = 0; i < m_levelCount; ++i) {
        WGPUBindGroupEntry e[3] = {};
        e[0].binding = 0;
        e[0].buffer = m_params;
        e[0].offset = 0;
        e[0].size = kParamsSize;
        e[1].binding = 1;
        e[1].textureView = m_levels[i].view;
        e[2].binding = 2;
        e[2].sampler = m_sampler;
        WGPUBindGroupDescriptor bgd = {};
        bgd.layout = m_layout;
        bgd.entryCount = 3;
        bgd.entries = e;
        m_levels[i].bind = wgpuDeviceCreateBindGroup(m_device, &bgd);
        if (!m_levels[i].bind) {
            ReleaseLevels();
            return;
        }
    }
}

void WebGPUBloom::Encode(WGPUCommandEncoder encoder, WGPUTextureView sceneSrc) {
    if (!encoder || !sceneSrc || !IsReady()) return;

    // The scene bind group is rebuilt only when the caller hands over a different view.
    if (sceneSrc != m_sceneView || !m_sceneBind) {
        if (m_sceneBind) wgpuBindGroupRelease(m_sceneBind);
        m_sceneBind = nullptr;
        m_sceneView = nullptr;

        WGPUBindGroupEntry e[3] = {};
        e[0].binding = 0;
        e[0].buffer = m_params;
        e[0].offset = 0;
        e[0].size = kParamsSize;
        e[1].binding = 1;
        e[1].textureView = sceneSrc;
        e[2].binding = 2;
        e[2].sampler = m_sampler;
        WGPUBindGroupDescriptor bgd = {};
        bgd.layout = m_layout;
        bgd.entryCount = 3;
        bgd.entries = e;
        m_sceneBind = wgpuDeviceCreateBindGroup(m_device, &bgd);
        if (!m_sceneBind) return;
        m_sceneView = sceneSrc;
    }

    // 1. Bright pass: scene -> level 0 (half res).
    RunPass(encoder, m_levels[0].view, m_brightPipe, m_sceneBind, false);
    // 2. Downsample: level i-1 -> level i.
    for (int i = 1; i < m_levelCount; ++i) {
        RunPass(encoder, m_levels[i].view, m_downPipe, m_levels[i - 1].bind, false);
    }
    // 3. Upsample with additive blend: level i+1 is added into level i, from the bottom up.
    //    Level 0 ends up as the glow.
    for (int i = m_levelCount - 2; i >= 0; --i) {
        RunPass(encoder, m_levels[i].view, m_upPipe, m_levels[i + 1].bind, true);
    }
}

WGPUTextureView WebGPUBloom::GetBloomView() const {
    return m_levelCount > 0 ? m_levels[0].view : nullptr;
}

void WebGPUBloom::SetParams(float threshold, float intensity, float radius) {
    m_threshold = std::max(0.0f, threshold);
    m_intensity = std::max(0.0f, intensity);
    m_radius = std::clamp(radius, 0.25f, 4.0f);
    WriteParams();
}

void WebGPUBloom::WriteParams() {
    if (!m_queue || !m_params) return;
    const float data[4] = {m_threshold, m_threshold * 0.5f, m_radius, m_intensity};  // knee = half threshold
    wgpuQueueWriteBuffer(m_queue, m_params, 0, data, sizeof(data));
}

bool WebGPUBloom::IsReady() const {
    return m_pipelinesReady && m_levelCount > 0;
}
