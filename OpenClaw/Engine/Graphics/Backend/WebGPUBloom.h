// WebGPUBloom.h: glow (bloom) pass for the WebGPU render backend.
//
// Pipeline (all textures rgba16float, linear light):
//   1. Bright pass: samples the rgba16float scene (sRGB-encoded values, as drawn), converts to
//      linear, keeps the part above a soft-knee threshold on the max channel. Output is half res.
//   2. Dual-filter downsample: up to 2 levels, each half the previous (5-tap, 4 diagonal + centre).
//   3. Dual-filter upsample: walks back up with additive blending into each level, so level 0
//      ends up holding the sum of the blurred levels. Level 0 is the glow.
// The glow is only ever added on top of the scene (the scene texture is never written), so the
// nearest-sampled pixel art stays crisp and only the halo is soft.
//
// Allocation: pipelines, samplers, the params buffer and the per-level textures and bind groups
// are created in Init/Resize only. Encode() creates one bind group, and only when the scene
// view it is handed changes (normally never after the first frame).
//
// INTEGRATION (WebGPURenderBackend.cpp). Not wired yet. The backend is being edited elsewhere.
//
//   a. Impl: add a member `WebGPUBloom bloom;`.
//   b. After the device and queue exist (in Init, after ConfigureSurface):
//        bloom.Init(device, queue, WGPUTextureFormat_RGBA16Float);
//        bloom.SetParams(0.7f /*threshold, linear*/, 0.5f /*intensity*/, 1.0f /*radius*/);
//      Init returns false on failure. Treat that as "no bloom" and keep the old blit.
//   c. In CreateFrameTargets(), after the draw target exists, and again on every Resize:
//        bloom.Resize(width, height);
//      Resize recreates the glow textures, so the blit bind group (step e) must be rebuilt
//      whenever bloom.GetBloomView() changes. CreateFrameTargets already runs on resize.
//   d. In EncodeAndSubmit(), after the draw loop's final endPass() and BEFORE the blit pass
//      that targets canvasView:
//        if (bloom.IsReady()) bloom.Encode(encoder, targetView);
//      Encode only records passes into `encoder`. It does not submit.
//   e. Blit layout and bind group. Replace the blit's 2-entry layout with a 5-entry group 0:
//        binding 0  texture_2d<f32>   scene draw target          (existing, nearest sampler)
//        binding 1  sampler           nearest                    (existing)
//        binding 2  texture_2d<f32>   bloom.GetBloomView()       (filterable float)
//        binding 3  sampler           bloom.GetSampler()         (linear clamp)
//        binding 4  uniform buffer    bloom.GetParamsBuffer()    (16 bytes; .w = intensity)
//      Blit shader additions:
//        struct BloomParams { threshold: f32, knee: f32, radius: f32, intensity: f32 };
//        @group(0) @binding(2) var bloomTex: texture_2d<f32>;
//        @group(0) @binding(3) var bloomSampler: sampler;
//        @group(0) @binding(4) var<uniform> bloomP: BloomParams;
//      and in fs_blit:
//        var lin = srgb_to_linear(textureSampleLevel(srcTex, srcSampler, uv, 0.0).rgb);
//        lin += textureSampleLevel(bloomTex, bloomSampler, uv, 0.0).rgb * bloomP.intensity;
//        return vec4f(linear_to_srgb(lin), 1.0);   // unclamped, like the existing blit
//      srgb_to_linear / linear_to_srgb are the usual piecewise sRGB curves. Use the same
//      curves in both places.
//      With intensity 0 the blit is the old SDR path, up to float rounding.
//   f. Shutdown: call bloom.Shutdown() in ReleaseDevice() after the blit bind group is
//      released, because the blit group references bloom's view, sampler and params buffer.
//      Shutdown does NOT release the device or queue (borrowed).
//
// Thread/ASYNCIFY: nothing here blocks. Init and Encode are plain calls.
#pragma once

#include <webgpu/webgpu.h>

class WebGPUBloom {
public:
    WebGPUBloom() = default;
    ~WebGPUBloom();
    WebGPUBloom(const WebGPUBloom&) = delete;
    WebGPUBloom& operator=(const WebGPUBloom&) = delete;

    // Creates the pipelines, sampler, params buffer and layouts. hdrFormat is the glow texture
    // format and must be blendable and filterable (rgba16float). Returns false on failure, and
    // the object is then left in the shut-down state.
    bool Init(WGPUDevice device, WGPUQueue queue, WGPUTextureFormat hdrFormat);
    void Shutdown();

    // Recreates the level textures and bind groups for a scene of width x height (the size of
    // the draw target). Safe to call repeatedly. Cheap enough to call on every resize.
    void Resize(int width, int height);

    // Records the bright pass, downsample and upsample into `encoder`. sceneSrc is the rgba16float
    // draw target view. The caller must not call this while a render pass on `encoder` is open.
    void Encode(WGPUCommandEncoder encoder, WGPUTextureView sceneSrc);

    // Half-resolution glow in linear light, valid after Encode. Owned by this object: do not
    // release it. Returns nullptr when not ready.
    WGPUTextureView GetBloomView() const;
    WGPUSampler GetSampler() const { return m_sampler; }
    // 16-byte uniform: {threshold, knee, radius, intensity}.
    WGPUBuffer GetParamsBuffer() const { return m_params; }

    // threshold: linear-light max-channel cutoff (default 0.7). intensity: blit multiplier
    // (default 0.5). radius: tap spacing scale, clamped to [0.25, 4] (default 1). Cheap; can be
    // called every frame. Writes the uniform with queue.WriteBuffer.
    void SetParams(float threshold, float intensity, float radius);
    float Intensity() const { return m_intensity; }

    // True after Init succeeded and Resize created at least one level.
    bool IsReady() const;

private:
    static constexpr int kMaxLevels = 2;  // fewer levels = shorter glow reach

    struct Level {
        WGPUTexture texture = nullptr;
        WGPUTextureView view = nullptr;
        WGPUBindGroup bind = nullptr;  // group 0 with this level's view as the source
    };

    void ReleaseLevels();
    void WriteParams();

    WGPUDevice m_device = nullptr;  // borrowed, not released here
    WGPUQueue m_queue = nullptr;    // borrowed, not released here
    WGPUTextureFormat m_format = WGPUTextureFormat_RGBA16Float;

    WGPUBindGroupLayout m_layout = nullptr;
    WGPUPipelineLayout m_pipeLayout = nullptr;
    WGPUSampler m_sampler = nullptr;
    WGPUBuffer m_params = nullptr;
    WGPURenderPipeline m_brightPipe = nullptr;
    WGPURenderPipeline m_downPipe = nullptr;
    WGPURenderPipeline m_upPipe = nullptr;
    bool m_pipelinesReady = false;

    Level m_levels[kMaxLevels];
    int m_levelCount = 0;

    // Scene bind group for the bright pass. Rebuilt only when the scene view changes. The bind
    // group holds a reference to the view, so comparing the pointer is safe.
    WGPUTextureView m_sceneView = nullptr;
    WGPUBindGroup m_sceneBind = nullptr;

    float m_threshold = 0.7f;
    float m_intensity = 0.5f;
    float m_radius = 1.0f;  // blur tap spacing in texels
};
