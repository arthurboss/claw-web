// WebGPURenderBackend.cpp
//
// SDL parity notes (SDL 2.32.10, src/render/SDL_render.c and opengles2/SDL_render_gles2.c):
//  - SDL_RenderCopy: srcrect is intersected with the texture; dstrect stays as given (no src
//    rescale). Copies go through the geometry path: position = logical float * renderer scale.
//    Right edge is (x + w) * scale.
//  - SDL_RenderFillRect: x * scale and w * scale are computed separately, right edge = x*s + w*s.
//  - Flip H swaps the x positions only; uv stays as the source rect.
//  - Viewport: stored as double (rect * scale when set; output size when reset), floored to int
//    when queued. Projection is GL's ortho: clip.x = (2/vw)*x - 1, clip.y = (-2/vh)*y + 1, mapped
//    into the viewport. Anything outside the viewport is clipped; here that is a scissor rect.
//  - Clear ignores the viewport and clears the whole target.
//  - Textures: GL_NEAREST, GL_CLAMP_TO_EDGE. Colour and alpha mods are copied into each vertex at
//    queue time (texture->color), so they are per draw, not sticky in the GPU state.
//  - Opaque (RGB) textures get alpha 1.0 in the shader, so they are uploaded with alpha 255.
//  - BLEND: colour = src*srcA + dst*(1-srcA); alpha = srcA + dst*(1-srcA).
//
// Output path: draws land in an rgba16float target (sRGB-encoded values, no 8-bit banding), and
// Present blits that target to the rgba16float canvas with nearest sampling. With HDR disabled
// the blit writes the same encoded values, so output matches SDL to within ~1 LSB of blend rounding. With HDR enabled the blit
// applies the colour boost from Build_Release/hdr-poc-shader.js (values above 1.0 reach the extended range).

#include "WebGPURenderBackend.h"
#include "WebGPUBloom.h"

#include <webgpu/webgpu.h>
#include <emscripten/emscripten.h>
#include <emscripten/html5.h>

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <string>
#include <unordered_map>
#include <vector>


// Numeric page URL query value (window.location.search). NaN when the key is absent or not a number.
// Defined at file scope: EM_JS inside an anonymous namespace left the wasm import without a JS body.
EM_JS(double, js_HdrQueryNumber, (const char* key), {
    const v = new URLSearchParams(window.location.search).get(UTF8ToString(key));
    if (v === null) return NaN;
    return parseFloat(v);
});

namespace {

constexpr const char* kCanvasSelector = "#canvas";
constexpr WGPUTextureFormat kCanvasFormat = WGPUTextureFormat_RGBA16Float;
// 16-bit float scene target: no 8-bit banding before the HDR boost. Values stay sRGB-encoded.
constexpr WGPUTextureFormat kTargetFormat = WGPUTextureFormat_RGBA16Float;
constexpr double kInitTimeoutMs = 15000.0;
constexpr uint64_t kUniformSize = 16;
constexpr uint64_t kHdrUniformSize = 32;  // WGSL HdrParams: 5 f32 + vec3f padding

const char kDrawShader[] = R"WGSL(
struct Globals {
  invSize: vec2f,
  pad: vec2f,
};

@group(0) @binding(0) var<uniform> globals: Globals;
@group(1) @binding(0) var srcTex: texture_2d<f32>;
@group(1) @binding(1) var srcSampler: sampler;

struct VertexIn {
  @location(0) pos: vec2f,
  @location(1) uv: vec2f,
  @location(2) color: vec4f,
};

struct VertexOut {
  @builtin(position) clip: vec4f,
  @location(0) uv: vec2f,
  @location(1) color: vec4f,
};

@vertex
fn vs_main(vin: VertexIn) -> VertexOut {
  var vout: VertexOut;
  vout.clip = vec4f(vin.pos.x * globals.invSize.x - 1.0, 1.0 - vin.pos.y * globals.invSize.y, 0.0, 1.0);
  vout.uv = vin.uv;
  vout.color = vin.color;
  return vout;
}

struct FragOut {
  @location(0) color: vec4f,
  @location(1) mask: vec4f,  // r: 1 = HDR applies, 0 = UI text; g: lit sprite; b: character; blended like colour
};

@fragment
fn fs_main(vin: VertexOut) -> FragOut {
  let c = textureSampleLevel(srcTex, srcSampler, vin.uv, 0.0) * vin.color;
  return FragOut(c, vec4f(1.0, 0.0, 0.0, c.a));
}

@fragment
fn fs_text(vin: VertexOut) -> FragOut {
  let c = textureSampleLevel(srcTex, srcSampler, vin.uv, 0.0) * vin.color;
  return FragOut(c, vec4f(0.0, 0.0, 0.0, c.a));
}

@fragment
fn fs_char(vin: VertexOut) -> FragOut {
  let c = textureSampleLevel(srcTex, srcSampler, vin.uv, 0.0) * vin.color;
  return FragOut(c, vec4f(1.0, 0.0, 1.0, c.a));
}

@fragment
fn fs_glow(vin: VertexOut) -> FragOut {
  let c = textureSampleLevel(srcTex, srcSampler, vin.uv, 0.0) * vin.color;
  return FragOut(c, vec4f(1.0, 1.0, 0.0, c.a));
}

@fragment
fn fs_magic(vin: VertexOut) -> FragOut {
  let c = textureSampleLevel(srcTex, srcSampler, vin.uv, 0.0) * vin.color;
  return FragOut(c, vec4f(1.0, 1.0, 1.0, c.a));
}

@fragment
fn fs_arcane(vin: VertexOut) -> FragOut {
  let c = textureSampleLevel(srcTex, srcSampler, vin.uv, 0.0) * vin.color;
  return FragOut(c, vec4f(0.0, 1.0, 1.0, c.a));
}
)WGSL";

// HDR boost, ported from Build_Release/hdr-poc-shader.js (HDR_SHADER). Input and output are
// sRGB-encoded; linear_to_srgb is unclamped on top so values above 1.0 survive into rgba16float.
const char kBlitShader[] = R"WGSL(
struct HdrParams {
  strength: f32,
  threshold: f32,
  saturation: f32,
  enabled: f32,
  bloom: f32,
  textScale: f32,  // brightest linear value UI text (mask 0) may reach; the rest uses kPeak
  pad1: f32,
  pad2: f32,
};

@group(0) @binding(0) var srcTex: texture_2d<f32>;
@group(0) @binding(1) var srcSampler: sampler;
@group(0) @binding(2) var<uniform> hdr: HdrParams;
@group(0) @binding(3) var bloomTex: texture_2d<f32>;
@group(0) @binding(4) var bloomSampler: sampler;
@group(0) @binding(5) var maskTex: texture_2d<f32>;

// Linear value the brightest channel may reach (3.0 = about 3x SDR white; display headroom permitting).
const kPeak: f32 = 3.0;

// Soft shoulder: identity up to SDR white (1.0), then eases toward `p` without ever flattening, so
// gradients above white keep their ordering instead of clipping to one value.
fn softcap(x: f32, p: f32) -> f32 {
  let top = max(p, 1.05);
  return select(1.0 + (top - 1.0) * (1.0 - exp(-(x - 1.0) / (top - 1.0))), x, x <= 1.0);
}

fn srgb_to_linear(c: vec3f) -> vec3f {
  let x = max(c, vec3f(0.0));
  let lo = x / 12.92;
  let hi = pow((x + vec3f(0.055)) / 1.055, vec3f(2.4));
  return select(hi, lo, x <= vec3f(0.04045));
}

fn linear_to_srgb(c: vec3f) -> vec3f {
  let x = max(c, vec3f(0.0));
  let lo = x * 12.92;
  let hi = 1.055 * pow(x, vec3f(1.0 / 2.4)) - vec3f(0.055);
  return select(hi, lo, x <= vec3f(0.0031308));
}

// Interleaved gradient noise in [0,1): cheap, no texture, no visible pattern at pixel scale.
fn ign(p: vec2f) -> f32 {
  return fract(52.9829189 * fract(dot(p, vec2f(0.06711056, 0.00583715))));
}

struct BlitOut {
  @builtin(position) clip: vec4f,
  @location(0) uv: vec2f,
};

@vertex
fn vs_blit(@builtin(vertex_index) vi: u32) -> BlitOut {
  var corners = array<vec2f, 3>(
    vec2f(-1.0, -1.0),
    vec2f( 3.0, -1.0),
    vec2f(-1.0,  3.0));
  let q = corners[vi];
  var bout: BlitOut;
  bout.clip = vec4f(q, 0.0, 1.0);
  bout.uv = vec2f(q.x * 0.5 + 0.5, 0.5 - q.y * 0.5);
  return bout;
}

@fragment
fn fs_blit(bin: BlitOut) -> @location(0) vec4f {
  // Sample before any branch so the sample stays in uniform control flow.
  let texel = textureSampleLevel(srcTex, srcSampler, bin.uv, 0.0);
  let glow = textureSampleLevel(bloomTex, bloomSampler, bin.uv, 0.0).rgb;
  // Disabled: return the texel untouched (bit-identical to the SDR blit).
  if (hdr.enabled < 0.5) {
    return texel;
  }

  var lin = srgb_to_linear(texel.rgb);

  let maxc = max(lin.r, max(lin.g, lin.b));
  let minc = min(lin.r, min(lin.g, lin.b));

  // smoothstep is undefined when edge0 >= edge1, so keep the threshold below 1.
  let th = min(hdr.threshold, 0.999);
  let mask = smoothstep(th, 1.0, maxc);

  // Chroma in [0,1]: 0 for neutral grey/white, 1 for fully saturated.
  // Neutral gets half the boost, saturated warm colours get the full boost.
  let chroma = (maxc - minc) / max(maxc, 1e-4);
  let chroma_w = mix(0.5, 1.0, clamp(chroma, 0.0, 1.0));

  // Warm emphasis: flames, gold and gems are red/orange/yellow (r well above b),
  // so they get extra boost on top of the general one.
  let warm = smoothstep(0.35, 0.85, (lin.r - lin.b) / max(lin.r, 1e-4));
  // One gain for all three channels, so chromaticity (hue) is untouched. The brightest channel is
  // capped at kPeak (linear, 1.0 = SDR white); gain never drops below 1.
  // UI text (mask 0) gets a lower ceiling and less glow, so lettering does not blow out.
  let mk = textureSampleLevel(maskTex, srcSampler, bin.uv, 0.0);
  // Sprite flags: g = lit sprite, b = character, g and b together = wide glow (fire, lights, magic).
  // Magic is wide with r = 0; r + wide stays 1 for it, so it is not mistaken for text.
  let wideW = min(mk.g, mk.b);
  let magicW = min(wideW, 1.0 - mk.r);
  let m = min(mk.r + wideW, 1.0);
  let glowW = mk.g - wideW;
  let charW = mk.b - wideW;
  // Characters (player, enemies) get half the boost and a low ceiling: unboosted they look dull, fully
  // boosted their bright whites (plumes, collars) read as glow.
  let peak = mix(mix(max(hdr.textScale, 1.0), kPeak, m), 1.6, charW);
  // Extra warm emphasis only on bright warm pixels (flames, gold), never on UI text or dim backgrounds.
  let warmBoost = warm * smoothstep(0.4, 0.9, maxc) * m;
  var gain = 1.0 + hdr.strength * mask * chroma_w * (1.0 + warmBoost + 1.5 * glowW * warm) * mix(0.3, 1.0, m) * mix(1.0, 0.5, charW);
  gain = max(1.0, softcap(maxc * gain, peak) / max(maxc, 1e-4));
  lin = lin * gain;

  // Saturation about luma. When boosting past 1, limit it so no channel goes negative: clamping a
  // negative channel to 0 would shift hue, so the dark channel stops at 0 instead.
  let luma = dot(lin, vec3f(0.2126, 0.7152, 0.0722));
  let minl = min(lin.r, min(lin.g, lin.b));
  let satLimit = luma / max(luma - minl, 1e-5);
  let sat = select(hdr.saturation, min(hdr.saturation, satLimit), hdr.saturation > 1.0);
  lin = mix(vec3f(luma), lin, sat);
  let gwarm = smoothstep(0.35, 0.85, (glow.r - glow.b) / max(glow.r, 1e-4));
  // Glow around menu text: the sprites carry their own baked halo, and bloom spilling onto the
  // background beside them shows up as a smudge next to that halo. Look for text within a few pixels:
  // pixels near text get little glow, and the glow moves into the letter fill (bright text pixels).
  // Two reaches. Wide lit sprites (fire, lights, magic: g and b together) spread glow out to 6 px;
  // narrow ones (treasure, glitter, pickups: g alone) only to 3 px. Text suppresses glow out to 6 px.
  let px = 1.0 / vec2f(textureDimensions(maskTex));
  var near = 0.0;
  var litNarrow = 0.0;
  var litWide = 0.0;
  var litFire = 0.0;
  var radii = array<f32, 5>(1.0, 2.0, 3.0, 4.0, 6.0);
  var nWgt = array<f32, 5>(1.0, 0.6, 0.25, 0.0, 0.0);
  var wWgt = array<f32, 5>(0.0, 1.0, 0.0, 0.6, 0.25);
  for (var ring = 0; ring < 5; ring = ring + 1) {
    var rmin = 1.0;
    var lnN = 0.0;
    var lnW = 0.0;
    var lnF = 0.0;
    for (var k = 0; k < 8; k = k + 1) {
      let ang = 0.7853982 * f32(k);
      let o = vec2f(cos(ang), sin(ang)) * radii[ring] * px;
      let sm = textureSampleLevel(maskTex, srcSampler, bin.uv + o, 0.0);
      let wideS = min(sm.g, sm.b);
      rmin = min(rmin, min(sm.r + wideS, 1.0));
      lnN = max(lnN, sm.g - wideS);
      lnW = max(lnW, wideS);
      lnF = max(lnF, wideS - min(wideS, 1.0 - sm.r));
    }
    near = max(near, (1.0 - rmin) * wWgt[ring]);
    litNarrow = max(litNarrow, lnN * nWgt[ring]);
    litWide = max(litWide, lnW * wWgt[ring]);
    if (wWgt[ring] > 0.0) {
      litFire = max(litFire, lnF);
    }
  }
  let litNear = max(litNarrow, litWide);
  let mnear = min(m, 1.0 - near);
  // Glow never hugs a character: look a little further out (5 and 10 px) for character pixels.
  var charNear = 0.0;
  for (var cr = 0; cr < 2; cr = cr + 1) {
    let crad = select(10.0, 5.0, cr == 0);
    for (var ck = 0; ck < 8; ck = ck + 1) {
      let cang = 0.7853982 * f32(ck);
      let cs = textureSampleLevel(maskTex, srcSampler, bin.uv + vec2f(cos(cang), sin(cang)) * crad * px, 0.0);
      charNear = max(charNear, cs.b - min(cs.g, cs.b));
    }
  }
  charNear = max(charNear, charW);
  // Letter fill: text pixels that are themselves bright. The dim halo around them stays untouched.
  let fill = (1.0 - m) * smoothstep(0.35, 0.8, maxc);
  let glowMask = mix(0.12, 1.0, mnear) * (1.0 - fill) + 0.7 * fill;
  // Glow only where it makes sense. Sprites the engine tags as glowing (treasure, fire, lights) and magic
  // light up, together with the air around them (rings above); everything else, backgrounds, characters
  // and text included, gets none. Inside a lit sprite, bright warm or saturated light glows the most.
  let gmax = max(glow.r, max(glow.g, glow.b));
  let gmin = min(glow.r, min(glow.g, glow.b));
  let gsat = smoothstep(0.35, 0.7, (gmax - gmin) / max(gmax, 1e-4)) * smoothstep(0.03, 0.12, gmax);
  let gbright = smoothstep(0.6, 1.2, gmax);
  let worthy = max(max(gwarm, gsat), gbright);
  let litSelf = max(glowW, wideW);
  // Bright letter fill of menu text lights up too (kept inside the letters by glowMask).
  let lit = max(max(litSelf, litNear * 0.85), fill * 0.8);
  // Nothing near a character glows (player and enemies), even next to a light.
  // Magic is exempt (it flies out of and sparkles around the player) and gets its own boost.
  // Fire and explosions get four times the glow slider's value.
  // Treasure, pickups and sparkles (narrow) glow at about a tenth of the slider's value; the colour-based multiplier
  // is only for fire, magic and menu text.
  let narrowAmt = max(glowW, litNarrow);
  let treasure = narrowAmt / max(narrowAmt + max(wideW, litWide), 1e-4);
  var glowScale = lit * mix(mix(0.8, 3.5, worthy), 1.0, treasure) * (1.0 - charNear * (1.0 - magicW)) *
                  mix(1.0, 4.0, max(wideW - magicW, litFire)) * mix(1.0, 2.25, magicW);
  lin = max(lin + glow * hdr.bloom * (1.0 + 1.5 * gwarm) * glowMask * glowScale, vec3f(0.0));

  // Triangular-PDF dither of one 8-bit step after the sRGB encode: hides banding in the boosted
  // gradients once the display quantises. Uncorrelated per channel, and zero-mean so it adds no tint.
  let p = bin.clip.xy;
  let n = vec3f(ign(p) + ign(p + vec2f(17.0, 31.0)) - 1.0,
                ign(p + vec2f(53.0, 7.0)) + ign(p + vec2f(29.0, 61.0)) - 1.0,
                ign(p + vec2f(5.0, 43.0)) + ign(p + vec2f(71.0, 13.0)) - 1.0);
  let enc = linear_to_srgb(lin);
  return vec4f(max(enc + n / 255.0, vec3f(0.0)), texel.a);
}
)WGSL";

// Vertex is 20 bytes: device-pixel position, uv, and an unorm8 colour (mod or draw colour).
struct Vertex {
    float x, y;
    float u, v;
    uint8_t r, g, b, a;
};
static_assert(sizeof(Vertex) == 20, "vertex layout must match the pipeline attributes");

WGPUStringView SV(const char* s) { return WGPUStringView{s, WGPU_STRLEN}; }

std::string ToStd(WGPUStringView v) {
    if (!v.data) return std::string();
    if (v.length == WGPU_STRLEN) return std::string(v.data);
    return std::string(v.data, v.length);
}

struct RectI {
    int x, y, w, h;
};

// SDL_IntersectRect semantics for int rects: false when the result is empty.
bool IntersectRectI(const RBRect& a, const RBRect& b, RectI& out) {
    const int minx = std::max(a.x, b.x);
    const int miny = std::max(a.y, b.y);
    const int maxx = std::min(a.x + a.w, b.x + b.w);
    const int maxy = std::min(a.y + a.h, b.y + b.h);
    if (maxx <= minx || maxy <= miny) return false;
    out = RectI{minx, miny, maxx - minx, maxy - miny};
    return true;
}

struct Viewport {
    int x, y, w, h;
    bool operator==(const Viewport& o) const { return x == o.x && y == o.y && w == o.w && h == o.h; }
};

struct TextureEntry {
    WGPUTexture texture = nullptr;
    WGPUTextureView view = nullptr;
    WGPUBindGroup bindGroup = nullptr;
    int w = 0;
    int h = 0;
    RBBlend blend = RBBlend::None;
    uint8_t mod[4] = {255, 255, 255, 255};  // r, g, b, alpha mod

    TextureEntry() = default;
    TextureEntry(const TextureEntry&) = delete;
    TextureEntry& operator=(const TextureEntry&) = delete;
    ~TextureEntry() {
        if (bindGroup) wgpuBindGroupRelease(bindGroup);
        if (view) wgpuTextureViewRelease(view);
        if (texture) wgpuTextureRelease(texture);
    }
};

// One entry per Clear or per run of draws that share texture, blend, and viewport.
struct Op {
    bool isClear = false;
    RBColor clear{0, 0, 0, 255};
    const TextureEntry* tex = nullptr;  // owned by m_textures or m_graveyard until Present ends
    bool alphaBlend = false;
    bool text = false;  // UI text: written to the mask as 0
    int cls = 0;        // sprite class, written to the mask's g channel (0, 0.5, 1)
    uint32_t first = 0;
    uint32_t count = 0;
    Viewport vp{0, 0, 0, 0};
};

// Heap-allocated so a callback that fires after Init gave up never writes into a dead stack frame.
// If the caller times out it sets `abandoned` and the callback frees the request (and any object it
// returns) when it eventually fires.
struct AdapterRequest {
    bool done = false;
    bool ok = false;
    bool abandoned = false;
    WGPUAdapter adapter = nullptr;
};

struct DeviceRequest {
    bool done = false;
    bool ok = false;
    bool abandoned = false;
    WGPUDevice device = nullptr;
};

void OnAdapter(WGPURequestAdapterStatus status, WGPUAdapter adapter, WGPUStringView message,
               void* userdata1, void* /*userdata2*/) {
    auto* req = static_cast<AdapterRequest*>(userdata1);
    if (req->abandoned) {
        if (adapter) wgpuAdapterRelease(adapter);
        delete req;
        return;
    }
    req->done = true;
    if (status != WGPURequestAdapterStatus_Success || adapter == nullptr) {
        fprintf(stderr, "WebGPU backend: requestAdapter failed: %s\n", ToStd(message).c_str());
        return;
    }
    req->ok = true;
    req->adapter = adapter;
}

void OnDevice(WGPURequestDeviceStatus status, WGPUDevice device, WGPUStringView message,
              void* userdata1, void* /*userdata2*/) {
    auto* req = static_cast<DeviceRequest*>(userdata1);
    if (req->abandoned) {
        if (device) {
            wgpuDeviceDestroy(device);
            wgpuDeviceRelease(device);
        }
        delete req;
        return;
    }
    req->done = true;
    if (status != WGPURequestDeviceStatus_Success || device == nullptr) {
        fprintf(stderr, "WebGPU backend: requestDevice failed: %s\n", ToStd(message).c_str());
        return;
    }
    req->ok = true;
    req->device = device;
}

}  // namespace

struct WebGPUBackendState {

    WGPUInstance instance = nullptr;
    WGPUSurface surface = nullptr;
    WGPUAdapter adapter = nullptr;
    WGPUDevice device = nullptr;
    WGPUQueue queue = nullptr;

    WGPUBindGroupLayout uniformLayout = nullptr;
    WGPUBindGroupLayout texLayout = nullptr;
    WGPUBindGroupLayout blitLayout = nullptr;  // group 0 of the blit: draw target, sampler, HDR params
    WGPUSampler sampler = nullptr;
    WGPUPipelineLayout drawPipelineLayout = nullptr;
    WGPUPipelineLayout blitPipelineLayout = nullptr;
    WGPURenderPipeline drawPipelines[12] = {};  // [kind*2 + alpha], kind: 0 normal, 1 text, 2 character, 3 fire/lights, 4 glows, 5 magic
    WGPURenderPipeline blitPipeline = nullptr;

    WGPUBuffer uniformBuffer = nullptr;
    WGPUBindGroup uniformBindGroup = nullptr;
    WGPUBuffer hdrBuffer = nullptr;  // HdrParams for fs_blit, kHdrUniformSize bytes

    // HDR boost settings (see SetHdrParams). Defaults match the POC tuning.
    float hdrStrength = 2.0f;
    float hdrThreshold = 0.05f;
    float hdrSaturation = 1.15f;
    bool hdrEnabled = false;  // opt-in from the HDR panel
    bool textDraw = false;  // set by SetTextDraw, copied into each queued op
    int drawClass = 0;      // set by SetDrawClass: 0 normal, 1 no glow, 2 fire/lights, 3 glows, 4 magic
    float bloomIntensity = 0.08f;
    float textScale = 1.3f;  // brightest linear value text-marked draws may reach (1 = SDR white)
    WebGPUBloom bloom;
    bool bloomOk = false;
    WGPUBuffer vertexBuffer = nullptr;
    uint64_t vertexCapacity = 0;

    WGPUTexture target = nullptr;      // rgba16float, draw target, same size as the canvas
    WGPUTextureView targetView = nullptr;
    WGPUTexture maskTex = nullptr;     // rgba8unorm flags, blended like colour so soft edges stay partial: r 1 = apply HDR / 0 = UI text, g = lit sprite, b = character (g and b together = magic)
    WGPUTextureView maskView = nullptr;
    WGPUBindGroup blitBindGroup = nullptr;

    std::unique_ptr<TextureEntry> solid;  // 1x1 white, used by FillRect
    std::unordered_map<RBTexture, std::unique_ptr<TextureEntry>> textures;
    std::vector<std::unique_ptr<TextureEntry>> graveyard;  // destroyed, released after Present
    uint32_t nextTextureId = 1;

    int width = 0;
    int height = 0;
    float scaleX = 1.0f;
    float scaleY = 1.0f;
    double vpX = 0.0, vpY = 0.0, vpW = 0.0, vpH = 0.0;
    bool viewportExplicit = false;

    std::vector<Vertex> verts;
    std::vector<Op> ops;

    bool ready = false;
    bool deviceLost = false;
    int errorCount = 0;

    // ---- helpers -------------------------------------------------------------------------

    Viewport CurrentViewport() const {
        return Viewport{static_cast<int>(std::floor(vpX)), static_cast<int>(std::floor(vpY)),
                        static_cast<int>(std::floor(vpW)), static_cast<int>(std::floor(vpH))};
    }

    void ResetDefaultViewport() {
        vpX = 0.0;
        vpY = 0.0;
        vpW = static_cast<double>(width);
        vpH = static_cast<double>(height);
    }

    // Same float steps as GL: clip = proj * (x, y, 0, 1), then viewport transform.
    static float DeviceX(float xs, const Viewport& vp) {
        const float vw = static_cast<float>(vp.w);
        const float clip = xs * (2.0f / vw) + (-1.0f);
        return (clip * 0.5f + 0.5f) * vw + static_cast<float>(vp.x);
    }

    static float DeviceY(float ys, const Viewport& vp) {
        const float vh = static_cast<float>(vp.h);
        const float clip = ys * (-2.0f / vh) + 1.0f;
        return ((1.0f - clip) * 0.5f) * vh + static_cast<float>(vp.y);
    }

    // Queue two triangles (0,1,2) and (0,2,3) for a quad given in already-scaled logical coords.
    // Positions are converted to device pixels here; the shader only maps pixels to NDC.
    void PushQuad(float xs0, float ys0, float xs1, float ys1, float u0, float v0, float u1, float v1,
                  const uint8_t color[4], const TextureEntry* tex, bool alphaBlend) {
        const Viewport vp = CurrentViewport();
        if (vp.w <= 0 || vp.h <= 0) return;

        const float c0 = DeviceX(xs0, vp), c1 = DeviceX(xs1, vp);
        const float r0 = DeviceY(ys0, vp), r1 = DeviceY(ys1, vp);

        const Vertex v[4] = {
            {c0, r0, u0, v0, color[0], color[1], color[2], color[3]},
            {c1, r0, u1, v0, color[0], color[1], color[2], color[3]},
            {c1, r1, u1, v1, color[0], color[1], color[2], color[3]},
            {c0, r1, u0, v1, color[0], color[1], color[2], color[3]},
        };
        const uint32_t first = static_cast<uint32_t>(verts.size());
        verts.push_back(v[0]);
        verts.push_back(v[1]);
        verts.push_back(v[2]);
        verts.push_back(v[0]);
        verts.push_back(v[2]);
        verts.push_back(v[3]);

        if (!ops.empty()) {
            Op& last = ops.back();
            if (!last.isClear && last.tex == tex && last.alphaBlend == alphaBlend && last.text == textDraw && last.cls == drawClass && last.vp == vp &&
                last.first + last.count == first) {
                last.count += 6;
                return;
            }
        }
        Op op;
        op.tex = tex;
        op.alphaBlend = alphaBlend;
        op.text = textDraw;
        op.cls = drawClass;
        op.first = first;
        op.count = 6;
        op.vp = vp;
        ops.push_back(op);
    }

    void ReleaseFrameTargets() {
        if (blitBindGroup) wgpuBindGroupRelease(blitBindGroup), blitBindGroup = nullptr;
        if (maskView) wgpuTextureViewRelease(maskView), maskView = nullptr;
        if (maskTex) wgpuTextureRelease(maskTex), maskTex = nullptr;
        if (targetView) wgpuTextureViewRelease(targetView), targetView = nullptr;
        if (target) wgpuTextureRelease(target), target = nullptr;
    }

    bool CreateFrameTargets() {
        WGPUTextureDescriptor td = {};
        td.label = SV("openclaw-draw-target");
        td.usage = static_cast<WGPUTextureUsage>(WGPUTextureUsage_RenderAttachment | WGPUTextureUsage_TextureBinding);
        td.dimension = WGPUTextureDimension_2D;
        td.size = WGPUExtent3D{static_cast<uint32_t>(width), static_cast<uint32_t>(height), 1};
        td.format = kTargetFormat;
        td.mipLevelCount = 1;
        td.sampleCount = 1;
        target = wgpuDeviceCreateTexture(device, &td);
        if (!target) return false;
        targetView = wgpuTextureCreateView(target, nullptr);
        if (!targetView) return false;

        WGPUTextureDescriptor md = td;
        md.label = SV("openclaw-hdr-mask");
        md.format = WGPUTextureFormat_RGBA8Unorm;
        maskTex = wgpuDeviceCreateTexture(device, &md);
        if (!maskTex) return false;
        maskView = wgpuTextureCreateView(maskTex, nullptr);
        if (!maskView) return false;

        if (bloomOk) bloom.Resize(width, height);
        WGPUTextureView bloomView = bloomOk ? bloom.GetBloomView() : nullptr;
        if (!bloomView) return false;

        WGPUBindGroupEntry entries[6] = {};
        entries[0].binding = 0;
        entries[0].textureView = targetView;
        entries[1].binding = 1;
        entries[1].sampler = sampler;
        entries[2].binding = 2;
        entries[2].buffer = hdrBuffer;
        entries[2].offset = 0;
        entries[2].size = kHdrUniformSize;
        entries[3].binding = 3;
        entries[3].textureView = bloomView;
        entries[4].binding = 4;
        entries[4].sampler = bloom.GetSampler();
        entries[5].binding = 5;
        entries[5].textureView = maskView;
        WGPUBindGroupDescriptor bd = {};
        bd.layout = blitLayout;
        bd.entryCount = 6;
        bd.entries = entries;
        blitBindGroup = wgpuDeviceCreateBindGroup(device, &bd);
        return blitBindGroup != nullptr;
    }

    bool ConfigureSurface() {
        WGPUSurfaceColorManagement colorManagement = {};
        colorManagement.chain.sType = WGPUSType_SurfaceColorManagement;
        colorManagement.colorSpace = WGPUPredefinedColorSpace_SRGB;
        colorManagement.toneMappingMode = WGPUToneMappingMode_Extended;

        WGPUSurfaceConfiguration config = {};
        config.nextInChain = &colorManagement.chain;
        config.device = device;
        config.format = kCanvasFormat;
        config.usage = WGPUTextureUsage_RenderAttachment;
        config.width = static_cast<uint32_t>(width);
        config.height = static_cast<uint32_t>(height);
        config.alphaMode = WGPUCompositeAlphaMode_Opaque;
        config.presentMode = WGPUPresentMode_Fifo;
        wgpuSurfaceConfigure(surface, &config);
        return true;
    }

    bool SurfaceHasCanvasFormat() {
        WGPUSurfaceCapabilities caps = {};
        if (wgpuSurfaceGetCapabilities(surface, adapter, &caps) != WGPUStatus_Success) return false;
        bool found = false;
        for (size_t i = 0; i < caps.formatCount; ++i) {
            if (caps.formats[i] == kCanvasFormat) found = true;
        }
        wgpuSurfaceCapabilitiesFreeMembers(caps);
        return found;
    }

    // Pump events and yield to the browser until done() or the timeout. Needs ASYNCIFY.
    template <typename Done>
    bool WaitUntil(Done done) {
        const double start = emscripten_get_now();
        while (!done()) {
            wgpuInstanceProcessEvents(instance);
            if (done()) break;
            if (emscripten_get_now() - start > kInitTimeoutMs) return false;
            emscripten_sleep(1);
        }
        return true;
    }

    std::unique_ptr<TextureEntry> MakeTextureEntry(int w, int h, const uint8_t* rgba, RBBlend blend) {
        auto entry = std::make_unique<TextureEntry>();
        entry->w = w;
        entry->h = h;
        entry->blend = blend;

        WGPUTextureDescriptor td = {};
        td.usage = static_cast<WGPUTextureUsage>(WGPUTextureUsage_TextureBinding | WGPUTextureUsage_CopyDst);
        td.dimension = WGPUTextureDimension_2D;
        td.size = WGPUExtent3D{static_cast<uint32_t>(w), static_cast<uint32_t>(h), 1};
        td.format = WGPUTextureFormat_RGBA8Unorm;
        td.mipLevelCount = 1;
        td.sampleCount = 1;
        entry->texture = wgpuDeviceCreateTexture(device, &td);
        if (!entry->texture) return nullptr;

        WGPUTexelCopyTextureInfo dst = {};
        dst.texture = entry->texture;
        dst.mipLevel = 0;
        dst.aspect = WGPUTextureAspect_All;
        WGPUTexelCopyBufferLayout layout = {};
        layout.offset = 0;
        layout.bytesPerRow = static_cast<uint32_t>(w * 4);
        layout.rowsPerImage = static_cast<uint32_t>(h);
        WGPUExtent3D extent = {static_cast<uint32_t>(w), static_cast<uint32_t>(h), 1};
        wgpuQueueWriteTexture(queue, &dst, rgba, static_cast<size_t>(w) * h * 4, &layout, &extent);

        entry->view = wgpuTextureCreateView(entry->texture, nullptr);
        if (!entry->view) return nullptr;

        WGPUBindGroupEntry entries[2] = {};
        entries[0].binding = 0;
        entries[0].textureView = entry->view;
        entries[1].binding = 1;
        entries[1].sampler = sampler;
        WGPUBindGroupDescriptor bd = {};
        bd.layout = texLayout;
        bd.entryCount = 2;
        bd.entries = entries;
        entry->bindGroup = wgpuDeviceCreateBindGroup(device, &bd);
        if (!entry->bindGroup) return nullptr;
        return entry;
    }

    bool CreatePipelines() {
        WGPUBindGroupLayoutEntry uniformEntry = {};
        uniformEntry.binding = 0;
        uniformEntry.visibility = WGPUShaderStage_Vertex;
        uniformEntry.buffer.type = WGPUBufferBindingType_Uniform;
        uniformEntry.buffer.minBindingSize = kUniformSize;
        WGPUBindGroupLayoutDescriptor uld = {};
        uld.entryCount = 1;
        uld.entries = &uniformEntry;
        uniformLayout = wgpuDeviceCreateBindGroupLayout(device, &uld);

        WGPUBindGroupLayoutEntry texEntries[2] = {};
        texEntries[0].binding = 0;
        texEntries[0].visibility = WGPUShaderStage_Fragment;
        texEntries[0].texture.sampleType = WGPUTextureSampleType_Float;
        texEntries[0].texture.viewDimension = WGPUTextureViewDimension_2D;
        texEntries[0].texture.multisampled = WGPU_FALSE;
        texEntries[1].binding = 1;
        texEntries[1].visibility = WGPUShaderStage_Fragment;
        texEntries[1].sampler.type = WGPUSamplerBindingType_Filtering;
        WGPUBindGroupLayoutDescriptor tld = {};
        tld.entryCount = 2;
        tld.entries = texEntries;
        texLayout = wgpuDeviceCreateBindGroupLayout(device, &tld);

        WGPUBindGroupLayoutEntry blitEntries[6] = {};
        blitEntries[0].binding = 0;
        blitEntries[0].visibility = WGPUShaderStage_Fragment;
        blitEntries[0].texture.sampleType = WGPUTextureSampleType_Float;
        blitEntries[0].texture.viewDimension = WGPUTextureViewDimension_2D;
        blitEntries[0].texture.multisampled = WGPU_FALSE;
        blitEntries[1].binding = 1;
        blitEntries[1].visibility = WGPUShaderStage_Fragment;
        blitEntries[1].sampler.type = WGPUSamplerBindingType_Filtering;
        blitEntries[2].binding = 2;
        blitEntries[2].visibility = WGPUShaderStage_Fragment;
        blitEntries[2].buffer.type = WGPUBufferBindingType_Uniform;
        blitEntries[2].buffer.minBindingSize = kHdrUniformSize;
        blitEntries[3].binding = 3;
        blitEntries[3].visibility = WGPUShaderStage_Fragment;
        blitEntries[3].texture.sampleType = WGPUTextureSampleType_Float;
        blitEntries[3].texture.viewDimension = WGPUTextureViewDimension_2D;
        blitEntries[3].texture.multisampled = WGPU_FALSE;
        blitEntries[4].binding = 4;
        blitEntries[4].visibility = WGPUShaderStage_Fragment;
        blitEntries[4].sampler.type = WGPUSamplerBindingType_Filtering;
        blitEntries[5].binding = 5;
        blitEntries[5].visibility = WGPUShaderStage_Fragment;
        blitEntries[5].texture.sampleType = WGPUTextureSampleType_Float;
        blitEntries[5].texture.viewDimension = WGPUTextureViewDimension_2D;
        blitEntries[5].texture.multisampled = WGPU_FALSE;
        WGPUBindGroupLayoutDescriptor bld = {};
        bld.entryCount = 6;
        bld.entries = blitEntries;
        blitLayout = wgpuDeviceCreateBindGroupLayout(device, &bld);
        if (!uniformLayout || !texLayout || !blitLayout) return false;

        WGPUSamplerDescriptor sd = {};
        sd.label = SV("openclaw-nearest");
        sd.addressModeU = WGPUAddressMode_ClampToEdge;
        sd.addressModeV = WGPUAddressMode_ClampToEdge;
        sd.addressModeW = WGPUAddressMode_ClampToEdge;
        sd.magFilter = WGPUFilterMode_Nearest;
        sd.minFilter = WGPUFilterMode_Nearest;
        sd.mipmapFilter = WGPUMipmapFilterMode_Nearest;
        sd.lodMinClamp = 0.0f;
        sd.lodMaxClamp = 32.0f;
        sd.maxAnisotropy = 1;
        sampler = wgpuDeviceCreateSampler(device, &sd);
        if (!sampler) return false;

        WGPUBindGroupLayout drawLayouts[2] = {uniformLayout, texLayout};
        WGPUPipelineLayoutDescriptor pld = {};
        pld.bindGroupLayoutCount = 2;
        pld.bindGroupLayouts = drawLayouts;
        drawPipelineLayout = wgpuDeviceCreatePipelineLayout(device, &pld);

        WGPUPipelineLayoutDescriptor bpld = {};
        bpld.bindGroupLayoutCount = 1;
        bpld.bindGroupLayouts = &blitLayout;
        blitPipelineLayout = wgpuDeviceCreatePipelineLayout(device, &bpld);
        if (!drawPipelineLayout || !blitPipelineLayout) return false;

        WGPUShaderSourceWGSL drawWgsl = {};
        drawWgsl.chain.sType = WGPUSType_ShaderSourceWGSL;
        drawWgsl.code = SV(kDrawShader);
        WGPUShaderModuleDescriptor drawModuleDesc = {};
        drawModuleDesc.nextInChain = &drawWgsl.chain;
        WGPUShaderModule drawModule = wgpuDeviceCreateShaderModule(device, &drawModuleDesc);

        WGPUShaderSourceWGSL blitWgsl = {};
        blitWgsl.chain.sType = WGPUSType_ShaderSourceWGSL;
        blitWgsl.code = SV(kBlitShader);
        WGPUShaderModuleDescriptor blitModuleDesc = {};
        blitModuleDesc.nextInChain = &blitWgsl.chain;
        WGPUShaderModule blitModule = wgpuDeviceCreateShaderModule(device, &blitModuleDesc);
        if (!drawModule || !blitModule) {
            if (drawModule) wgpuShaderModuleRelease(drawModule);
            if (blitModule) wgpuShaderModuleRelease(blitModule);
            return false;
        }

        WGPUVertexAttribute attrs[3] = {};
        attrs[0].format = WGPUVertexFormat_Float32x2;
        attrs[0].offset = 0;
        attrs[0].shaderLocation = 0;
        attrs[1].format = WGPUVertexFormat_Float32x2;
        attrs[1].offset = 8;
        attrs[1].shaderLocation = 1;
        attrs[2].format = WGPUVertexFormat_Unorm8x4;
        attrs[2].offset = 16;
        attrs[2].shaderLocation = 2;
        WGPUVertexBufferLayout vbl = {};
        vbl.stepMode = WGPUVertexStepMode_Vertex;
        vbl.arrayStride = sizeof(Vertex);
        vbl.attributeCount = 3;
        vbl.attributes = attrs;

        WGPUBlendState alphaBlend = {};
        alphaBlend.color.operation = WGPUBlendOperation_Add;
        alphaBlend.color.srcFactor = WGPUBlendFactor_SrcAlpha;
        alphaBlend.color.dstFactor = WGPUBlendFactor_OneMinusSrcAlpha;
        alphaBlend.alpha.operation = WGPUBlendOperation_Add;
        alphaBlend.alpha.srcFactor = WGPUBlendFactor_One;
        alphaBlend.alpha.dstFactor = WGPUBlendFactor_OneMinusSrcAlpha;

        for (int i = 0; i < 12; ++i) {
            WGPUColorTargetState cts[2] = {};
            cts[0].format = kTargetFormat;
            cts[0].blend = (i & 1) ? &alphaBlend : nullptr;
            cts[0].writeMask = WGPUColorWriteMask_All;
            cts[1].format = WGPUTextureFormat_RGBA8Unorm;
            cts[1].blend = (i & 1) ? &alphaBlend : nullptr;
            cts[1].writeMask = WGPUColorWriteMask_All;

            WGPUFragmentState fs = {};
            fs.module = drawModule;
            static const char* const kEntries[6] = {"fs_main", "fs_text", "fs_char", "fs_magic", "fs_glow", "fs_arcane"};
            fs.entryPoint = SV(kEntries[i >> 1]);
            fs.targetCount = 2;
            fs.targets = cts;

            WGPURenderPipelineDescriptor pd = {};
            pd.layout = drawPipelineLayout;
            pd.vertex.module = drawModule;
            pd.vertex.entryPoint = SV("vs_main");
            pd.vertex.bufferCount = 1;
            pd.vertex.buffers = &vbl;
            pd.primitive.topology = WGPUPrimitiveTopology_TriangleList;
            pd.primitive.frontFace = WGPUFrontFace_CCW;
            pd.primitive.cullMode = WGPUCullMode_None;
            pd.multisample.count = 1;
            pd.multisample.mask = 0xFFFFFFFFu;
            pd.fragment = &fs;
            drawPipelines[i] = wgpuDeviceCreateRenderPipeline(device, &pd);
            if (!drawPipelines[i]) {
                wgpuShaderModuleRelease(drawModule);
                wgpuShaderModuleRelease(blitModule);
                return false;
            }
        }

        WGPUColorTargetState blitTarget = {};
        blitTarget.format = kCanvasFormat;
        blitTarget.writeMask = WGPUColorWriteMask_All;
        WGPUFragmentState blitFs = {};
        blitFs.module = blitModule;
        blitFs.entryPoint = SV("fs_blit");
        blitFs.targetCount = 1;
        blitFs.targets = &blitTarget;
        WGPURenderPipelineDescriptor bpd = {};
        bpd.layout = blitPipelineLayout;
        bpd.vertex.module = blitModule;
        bpd.vertex.entryPoint = SV("vs_blit");
        bpd.primitive.topology = WGPUPrimitiveTopology_TriangleList;
        bpd.primitive.frontFace = WGPUFrontFace_CCW;
        bpd.primitive.cullMode = WGPUCullMode_None;
        bpd.multisample.count = 1;
        bpd.multisample.mask = 0xFFFFFFFFu;
        bpd.fragment = &blitFs;
        blitPipeline = wgpuDeviceCreateRenderPipeline(device, &bpd);

        wgpuShaderModuleRelease(drawModule);
        wgpuShaderModuleRelease(blitModule);
        return blitPipeline != nullptr;
    }

    bool CreateUniforms() {
        WGPUBufferDescriptor ubd = {};
        ubd.usage = static_cast<WGPUBufferUsage>(WGPUBufferUsage_Uniform | WGPUBufferUsage_CopyDst);
        ubd.size = kUniformSize;
        uniformBuffer = wgpuDeviceCreateBuffer(device, &ubd);
        if (!uniformBuffer) return false;

        WGPUBindGroupEntry entry = {};
        entry.binding = 0;
        entry.buffer = uniformBuffer;
        entry.offset = 0;
        entry.size = kUniformSize;
        WGPUBindGroupDescriptor bd = {};
        bd.layout = uniformLayout;
        bd.entryCount = 1;
        bd.entries = &entry;
        uniformBindGroup = wgpuDeviceCreateBindGroup(device, &bd);
        if (!uniformBindGroup) return false;

        WGPUBufferDescriptor hbd = {};
        hbd.usage = static_cast<WGPUBufferUsage>(WGPUBufferUsage_Uniform | WGPUBufferUsage_CopyDst);
        hbd.size = kHdrUniformSize;
        hdrBuffer = wgpuDeviceCreateBuffer(device, &hbd);
        return hdrBuffer != nullptr;
    }

    void ReleaseDevice() {
        ReleaseFrameTargets();
        bloom.Shutdown();
        bloomOk = false;
        if (uniformBindGroup) wgpuBindGroupRelease(uniformBindGroup), uniformBindGroup = nullptr;
        if (uniformBuffer) wgpuBufferRelease(uniformBuffer), uniformBuffer = nullptr;
        if (hdrBuffer) wgpuBufferRelease(hdrBuffer), hdrBuffer = nullptr;
        if (vertexBuffer) wgpuBufferRelease(vertexBuffer), vertexBuffer = nullptr;
        vertexCapacity = 0;
        if (blitPipeline) wgpuRenderPipelineRelease(blitPipeline), blitPipeline = nullptr;
        for (auto& p : drawPipelines) {
            if (p) wgpuRenderPipelineRelease(p), p = nullptr;
        }
        if (blitPipelineLayout) wgpuPipelineLayoutRelease(blitPipelineLayout), blitPipelineLayout = nullptr;
        if (drawPipelineLayout) wgpuPipelineLayoutRelease(drawPipelineLayout), drawPipelineLayout = nullptr;
        if (sampler) wgpuSamplerRelease(sampler), sampler = nullptr;
        if (blitLayout) wgpuBindGroupLayoutRelease(blitLayout), blitLayout = nullptr;
        if (texLayout) wgpuBindGroupLayoutRelease(texLayout), texLayout = nullptr;
        if (uniformLayout) wgpuBindGroupLayoutRelease(uniformLayout), uniformLayout = nullptr;
        if (queue) wgpuQueueRelease(queue), queue = nullptr;
        if (device) {
            wgpuDeviceDestroy(device);
            wgpuDeviceRelease(device), device = nullptr;
        }
        if (adapter) wgpuAdapterRelease(adapter), adapter = nullptr;
    }

    // Encodes every queued op into one or more passes on the draw target, then blits the
    // target to the canvas and submits. Called only from Present().
    void EncodeAndSubmit() {
        WGPUSurfaceTexture surfaceTexture = {};
        wgpuSurfaceGetCurrentTexture(surface, &surfaceTexture);
        if (surfaceTexture.status != WGPUSurfaceGetCurrentTextureStatus_SuccessOptimal &&
            surfaceTexture.status != WGPUSurfaceGetCurrentTextureStatus_SuccessSuboptimal) {
            fprintf(stderr, "WebGPU backend: canvas texture unavailable (status %d); frame dropped\n",
                    static_cast<int>(surfaceTexture.status));
            ++errorCount;
            if (surfaceTexture.texture) wgpuTextureRelease(surfaceTexture.texture);
            return;
        }
        WGPUTextureView canvasView = wgpuTextureCreateView(surfaceTexture.texture, nullptr);

        const size_t vertexBytes = verts.size() * sizeof(Vertex);
        if (vertexBytes > 0) {
            if (!vertexBuffer || vertexCapacity < vertexBytes) {
                if (vertexBuffer) wgpuBufferRelease(vertexBuffer);
                uint64_t cap = std::max<uint64_t>(vertexBytes, std::max<uint64_t>(vertexCapacity * 2, 1u << 16));
                WGPUBufferDescriptor vbd = {};
                vbd.usage = static_cast<WGPUBufferUsage>(WGPUBufferUsage_Vertex | WGPUBufferUsage_CopyDst);
                vbd.size = cap;
                vertexBuffer = wgpuDeviceCreateBuffer(device, &vbd);
                vertexCapacity = vertexBuffer ? cap : 0;
            }
            if (vertexBuffer) wgpuQueueWriteBuffer(queue, vertexBuffer, 0, verts.data(), vertexBytes);
        }

        const float uniform[4] = {2.0f / static_cast<float>(width), 2.0f / static_cast<float>(height), 0.0f, 0.0f};
        wgpuQueueWriteBuffer(queue, uniformBuffer, 0, uniform, sizeof(uniform));

        WGPUCommandEncoder encoder = wgpuDeviceCreateCommandEncoder(device, nullptr);
        WGPURenderPassEncoder pass = nullptr;
        RBColor pendingClear{0, 0, 0, 255};  // frames start cleared, as the browser clears the canvas
        int currentPipeline = -1;

        auto beginPass = [&]() {
            WGPURenderPassColorAttachment attachments[2] = {};
            WGPURenderPassColorAttachment& attachment = attachments[0];
            attachments[1].view = maskView;
            attachments[1].depthSlice = WGPU_DEPTH_SLICE_UNDEFINED;
            attachments[1].loadOp = WGPULoadOp_Clear;
            attachments[1].storeOp = WGPUStoreOp_Store;
            attachments[1].clearValue = WGPUColor{1.0, 0.0, 0.0, 1.0};
            attachment.view = targetView;
            attachment.depthSlice = WGPU_DEPTH_SLICE_UNDEFINED;
            attachment.loadOp = WGPULoadOp_Clear;
            attachment.storeOp = WGPUStoreOp_Store;
            attachment.clearValue = WGPUColor{pendingClear.r / 255.0, pendingClear.g / 255.0,
                                              pendingClear.b / 255.0, pendingClear.a / 255.0};
            WGPURenderPassDescriptor passDesc = {};
            passDesc.colorAttachmentCount = 2;
            passDesc.colorAttachments = attachments;
            pass = wgpuCommandEncoderBeginRenderPass(encoder, &passDesc);
            wgpuRenderPassEncoderSetBindGroup(pass, 0, uniformBindGroup, 0, nullptr);
            if (vertexBuffer && vertexBytes > 0) {
                wgpuRenderPassEncoderSetVertexBuffer(pass, 0, vertexBuffer, 0, vertexBytes);
            }
            currentPipeline = -1;
            pendingClear = RBColor{0, 0, 0, 255};
        };
        auto endPass = [&]() {
            if (!pass) return;
            wgpuRenderPassEncoderEnd(pass);
            wgpuRenderPassEncoderRelease(pass);
            pass = nullptr;
        };

        // A Clear ends the current pass; the next pass loads with that colour. Clears are
        // whole-target, so earlier draws are wiped and the viewport is ignored.
        for (const Op& op : ops) {
            if (op.isClear) {
                endPass();
                pendingClear = op.clear;
                continue;
            }
            if (!pass) beginPass();

            const int x0 = std::max(0, op.vp.x);
            const int y0 = std::max(0, op.vp.y);
            const int x1 = std::min(width, op.vp.x + op.vp.w);
            const int y1 = std::min(height, op.vp.y + op.vp.h);
            if (x1 <= x0 || y1 <= y0) continue;
            wgpuRenderPassEncoderSetScissorRect(pass, static_cast<uint32_t>(x0), static_cast<uint32_t>(y0),
                                                static_cast<uint32_t>(x1 - x0), static_cast<uint32_t>(y1 - y0));
            const int kind = op.text ? 1 : (op.cls == 1 ? 2 : (op.cls == 2 ? 3 : (op.cls == 3 ? 4 : (op.cls == 4 ? 5 : 0))));
            const int want = kind * 2 + (op.alphaBlend ? 1 : 0);
            if (currentPipeline != want) {
                wgpuRenderPassEncoderSetPipeline(pass, drawPipelines[want]);
                currentPipeline = want;
            }
            wgpuRenderPassEncoderSetBindGroup(pass, 1, op.tex->bindGroup, 0, nullptr);
            wgpuRenderPassEncoderDraw(pass, op.count, 1, op.first, 0);
        }
        if (!pass) beginPass();  // empty frame, or a trailing Clear
        endPass();

        // Glow: reads the draw target, writes its own half-res texture that the blit adds on top.
        const bool hdrOn = hdrEnabled;
        const bool glowOn = bloomOk && hdrOn && bloomIntensity > 0.0f;
        if (glowOn) bloom.Encode(encoder, targetView);

        const float hdrUniform[8] = {hdrStrength, hdrThreshold, hdrSaturation, hdrOn ? 1.0f : 0.0f,
                                     glowOn ? bloomIntensity : 0.0f, textScale, 0.0f, 0.0f};
        wgpuQueueWriteBuffer(queue, hdrBuffer, 0, hdrUniform, sizeof(hdrUniform));

        WGPURenderPassColorAttachment blitAttachment = {};
        blitAttachment.view = canvasView;
        blitAttachment.depthSlice = WGPU_DEPTH_SLICE_UNDEFINED;
        blitAttachment.loadOp = WGPULoadOp_Clear;
        blitAttachment.storeOp = WGPUStoreOp_Store;
        blitAttachment.clearValue = WGPUColor{0.0, 0.0, 0.0, 1.0};
        WGPURenderPassDescriptor blitDesc = {};
        blitDesc.colorAttachmentCount = 1;
        blitDesc.colorAttachments = &blitAttachment;
        WGPURenderPassEncoder blitPass = wgpuCommandEncoderBeginRenderPass(encoder, &blitDesc);
        wgpuRenderPassEncoderSetPipeline(blitPass, blitPipeline);
        wgpuRenderPassEncoderSetBindGroup(blitPass, 0, blitBindGroup, 0, nullptr);
        wgpuRenderPassEncoderDraw(blitPass, 3, 1, 0, 0);
        wgpuRenderPassEncoderEnd(blitPass);
        wgpuRenderPassEncoderRelease(blitPass);

        WGPUCommandBuffer commands = wgpuCommandEncoderFinish(encoder, nullptr);
        wgpuQueueSubmit(queue, 1, &commands);
        wgpuCommandBufferRelease(commands);
        wgpuCommandEncoderRelease(encoder);
        wgpuTextureViewRelease(canvasView);
        wgpuTextureRelease(surfaceTexture.texture);
    }
};

using Impl = WebGPUBackendState;

// Live backend for the JS controls panel (OnJSHdrParams / GetJSHdrParam). Null while no WebGPU backend is up.
static Impl* g_liveHdrImpl = nullptr;

namespace {

void OnDeviceLost(WGPUDevice const* /*device*/, WGPUDeviceLostReason reason, WGPUStringView message,
                  void* userdata1, void* /*userdata2*/) {
    if (reason == WGPUDeviceLostReason_Destroyed) return;
    auto* impl = static_cast<Impl*>(userdata1);
    fprintf(stderr, "WebGPU backend: device lost: %s\n", ToStd(message).c_str());
    impl->deviceLost = true;
    ++impl->errorCount;
}

void OnUncapturedError(WGPUDevice const* /*device*/, WGPUErrorType type, WGPUStringView message,
                       void* userdata1, void* /*userdata2*/) {
    auto* impl = static_cast<Impl*>(userdata1);
    fprintf(stderr, "WebGPU backend: error (type %d): %s\n", static_cast<int>(type), ToStd(message).c_str());
    ++impl->errorCount;
}

}  // namespace

WebGPURenderBackend::WebGPURenderBackend() : m_impl(std::make_unique<Impl>()) {}

WebGPURenderBackend::~WebGPURenderBackend() { Shutdown(); }

bool WebGPURenderBackend::Init(int width, int height, bool /*vsync*/) {
    Impl& s = *m_impl;
    if (s.ready) return true;
    if (width <= 0 || height <= 0) return false;
    s.width = width;
    s.height = height;
    s.scaleX = 1.0f;
    s.scaleY = 1.0f;
    s.viewportExplicit = false;
    s.ResetDefaultViewport();
    s.errorCount = 0;
    s.deviceLost = false;
    g_liveHdrImpl = &s;

    // HDR overrides from the page URL. A missing or non-numeric value keeps the current setting.
    // ?hdr=0 turns the boost off; any other number turns it on.
    {
        const double flag = js_HdrQueryNumber("hdr");
        const double strength = js_HdrQueryNumber("hdrstrength");
        const double threshold = js_HdrQueryNumber("hdrthreshold");
        const double saturation = js_HdrQueryNumber("hdrsat");
        const double bloomFlag = js_HdrQueryNumber("bloom");
        const double bloomInt = js_HdrQueryNumber("bloomintensity");
        if (!std::isnan(bloomInt)) s.bloomIntensity = std::clamp(static_cast<float>(bloomInt), 0.0f, 0.2f);
        if (!std::isnan(bloomFlag) && bloomFlag == 0.0) s.bloomIntensity = 0.0f;
        SetHdrParams(std::isnan(strength) ? s.hdrStrength : static_cast<float>(strength),
                     std::isnan(threshold) ? s.hdrThreshold : static_cast<float>(threshold),
                     std::isnan(saturation) ? s.hdrSaturation : static_cast<float>(saturation),
                     std::isnan(flag) ? s.hdrEnabled : (flag != 0.0));
    }

    s.instance = wgpuCreateInstance(nullptr);
    if (!s.instance) {
        fprintf(stderr, "WebGPU backend: wgpuCreateInstance failed (WebGPU unavailable?)\n");
        Shutdown();
        return false;
    }

    // Adapter and device come first, without a surface. A canvas can hold only one context type, so nothing
    // before the surface below may bind #canvas: if these steps fail, the caller falls back to WebGL on #canvas.
    auto* adapterReq = new AdapterRequest();
    WGPURequestAdapterOptions adapterOptions = {};
    WGPURequestAdapterCallbackInfo adapterCb = {};
    adapterCb.mode = WGPUCallbackMode_AllowSpontaneous;
    adapterCb.callback = OnAdapter;
    adapterCb.userdata1 = adapterReq;
    wgpuInstanceRequestAdapter(s.instance, &adapterOptions, adapterCb);
    if (!s.WaitUntil([adapterReq] { return adapterReq->done; })) {
        adapterReq->abandoned = true;  // OnAdapter frees it if it ever fires
        fprintf(stderr, "WebGPU backend: no adapter (timed out)\n");
        Shutdown();
        return false;
    }
    const bool adapterOk = adapterReq->ok;
    s.adapter = adapterReq->adapter;
    delete adapterReq;
    if (!adapterOk) {
        fprintf(stderr, "WebGPU backend: no adapter\n");
        Shutdown();
        return false;
    }

    auto* deviceReq = new DeviceRequest();
    WGPUDeviceDescriptor deviceDesc = {};
    deviceDesc.label = SV("openclaw-device");
    deviceDesc.deviceLostCallbackInfo.mode = WGPUCallbackMode_AllowSpontaneous;
    deviceDesc.deviceLostCallbackInfo.callback = OnDeviceLost;
    deviceDesc.deviceLostCallbackInfo.userdata1 = m_impl.get();
    deviceDesc.uncapturedErrorCallbackInfo.callback = OnUncapturedError;
    deviceDesc.uncapturedErrorCallbackInfo.userdata1 = m_impl.get();
    WGPURequestDeviceCallbackInfo deviceCb = {};
    deviceCb.mode = WGPUCallbackMode_AllowSpontaneous;
    deviceCb.callback = OnDevice;
    deviceCb.userdata1 = deviceReq;
    wgpuAdapterRequestDevice(s.adapter, &deviceDesc, deviceCb);
    if (!s.WaitUntil([deviceReq] { return deviceReq->done; })) {
        deviceReq->abandoned = true;  // OnDevice releases a late device and frees the request
        fprintf(stderr, "WebGPU backend: no device (timed out)\n");
        Shutdown();
        return false;
    }
    const bool deviceOk = deviceReq->ok;
    s.device = deviceReq->device;
    delete deviceReq;
    if (!deviceOk) {
        fprintf(stderr, "WebGPU backend: no device\n");
        Shutdown();
        return false;
    }
    s.queue = wgpuDeviceGetQueue(s.device);

    // Binds #canvas to a WebGPU context. From here on a failure cannot fall back to WebGL on the same canvas.
    emscripten_set_canvas_element_size(kCanvasSelector, width, height);
    WGPUEmscriptenSurfaceSourceCanvasHTMLSelector canvasSource = {};
    canvasSource.chain.sType = WGPUSType_EmscriptenSurfaceSourceCanvasHTMLSelector;
    canvasSource.selector = SV(kCanvasSelector);
    WGPUSurfaceDescriptor surfaceDesc = {};
    surfaceDesc.nextInChain = &canvasSource.chain;
    surfaceDesc.label = SV("openclaw-canvas");
    s.surface = wgpuInstanceCreateSurface(s.instance, &surfaceDesc);
    if (!s.surface) {
        fprintf(stderr, "WebGPU backend: no #canvas or no webgpu context\n");
        Shutdown();
        return false;
    }

    if (!s.SurfaceHasCanvasFormat()) {
        fprintf(stderr, "WebGPU backend: canvas does not offer rgba16float\n");
        Shutdown();
        return false;
    }
    s.ConfigureSurface();

    wgpuDevicePushErrorScope(s.device, WGPUErrorFilter_Validation);
    s.bloomOk = s.bloom.Init(s.device, s.queue, WGPUTextureFormat_RGBA16Float);
    if (!s.bloomOk) fprintf(stderr, "WebGPU backend: bloom init failed, glow disabled\n");
    const bool resourcesOk = s.bloomOk && s.CreatePipelines() && s.CreateUniforms() && s.CreateFrameTargets();
    {
        bool scopeDone = false;
        WGPUPopErrorScopeCallbackInfo popInfo = {};
        popInfo.mode = WGPUCallbackMode_AllowSpontaneous;
        popInfo.userdata1 = &scopeDone;
        popInfo.callback = [](WGPUPopErrorScopeStatus, WGPUErrorType type, WGPUStringView message, void* u1, void*) {
            if (type != WGPUErrorType_NoError) {
                fprintf(stderr, "WebGPU backend: init validation error: %s\n", ToStd(message).c_str());
            }
            *static_cast<bool*>(u1) = true;
        };
        wgpuDevicePopErrorScope(s.device, popInfo);
        s.WaitUntil([&] { return scopeDone; });
    }
    if (!resourcesOk) {
        fprintf(stderr, "WebGPU backend: resource creation failed\n");
        Shutdown();
        return false;
    }

    const uint8_t white[4] = {255, 255, 255, 255};
    s.solid = s.MakeTextureEntry(1, 1, white, RBBlend::Alpha);
    if (!s.solid) {
        fprintf(stderr, "WebGPU backend: solid texture creation failed\n");
        Shutdown();
        return false;
    }

    s.ready = true;
    return true;
}

void WebGPURenderBackend::Shutdown() {
    Impl& s = *m_impl;
    if (g_liveHdrImpl == &s) g_liveHdrImpl = nullptr;
    s.ops.clear();
    s.verts.clear();
    s.textures.clear();
    s.graveyard.clear();
    s.solid.reset();
    s.ReleaseDevice();
    if (s.surface) {
        wgpuSurfaceUnconfigure(s.surface);
        wgpuSurfaceRelease(s.surface), s.surface = nullptr;
    }
    if (s.instance) wgpuInstanceRelease(s.instance), s.instance = nullptr;
    s.ready = false;
}

void WebGPURenderBackend::Resize(int width, int height) {
    Impl& s = *m_impl;
    if (width <= 0 || height <= 0) return;
    const bool changed = (width != s.width || height != s.height);
    s.width = width;
    s.height = height;
    if (!s.viewportExplicit) s.ResetDefaultViewport();
    if (!s.ready || !changed) return;
    emscripten_set_canvas_element_size(kCanvasSelector, width, height);
    s.ConfigureSurface();
    s.ReleaseFrameTargets();
    if (!s.CreateFrameTargets()) {
        fprintf(stderr, "WebGPU backend: could not recreate draw target after resize\n");
        ++s.errorCount;
    }
}

void WebGPURenderBackend::GetOutputSize(int& w, int& h) const {
    w = m_impl->width;
    h = m_impl->height;
}

void WebGPURenderBackend::Clear(RBColor c) {
    Impl& s = *m_impl;
    if (!s.ready) return;
    Op op;
    op.isClear = true;
    op.clear = c;
    s.ops.push_back(op);
}

void WebGPURenderBackend::Present() {
    Impl& s = *m_impl;
    if (!s.ready || s.deviceLost) {
        s.ops.clear();
        s.verts.clear();
        return;
    }
    s.EncodeAndSubmit();
    s.ops.clear();
    s.verts.clear();
    s.graveyard.clear();
}

void WebGPURenderBackend::SetHdrParams(float strength, float threshold, float saturation, bool enabled) {
    Impl& s = *m_impl;
    s.hdrStrength = std::max(0.0f, strength);
    s.hdrThreshold = std::clamp(threshold, 0.0f, 0.999f);  // smoothstep needs edge0 < edge1 = 1
    s.hdrSaturation = std::max(0.0f, saturation);
    s.hdrEnabled = enabled;
}

void WebGPURenderBackend::SetTextDraw(bool isText) { m_impl->textDraw = isText; }
void WebGPURenderBackend::SetDrawClass(int cls) { m_impl->drawClass = std::clamp(cls, 0, 4); }

void WebGPURenderBackend::SetScale(float sx, float sy) {
    m_impl->scaleX = sx;
    m_impl->scaleY = sy;
}

void WebGPURenderBackend::GetScale(float& sx, float& sy) const {
    sx = m_impl->scaleX;
    sy = m_impl->scaleY;
}

void WebGPURenderBackend::SetViewport(const RBRect* rect) {
    Impl& s = *m_impl;
    if (rect) {
        // SDL: viewport = rect * scale (double), floored when queued.
        s.vpX = static_cast<double>(rect->x) * s.scaleX;
        s.vpY = static_cast<double>(rect->y) * s.scaleY;
        s.vpW = static_cast<double>(rect->w) * s.scaleX;
        s.vpH = static_cast<double>(rect->h) * s.scaleY;
        s.viewportExplicit = true;
    } else {
        s.ResetDefaultViewport();
        s.viewportExplicit = false;
    }
}

RBTexture WebGPURenderBackend::CreateTexture(int w, int h, const uint8_t* pixels, int pitch, RBBlend blend) {
    Impl& s = *m_impl;
    if (!s.ready || w <= 0 || h <= 0 || !pixels || pitch < w * 4) return 0;

    // Repack to tight rows. Opaque (RGB) textures get alpha 255, matching SDL's RGB shader path.
    std::vector<uint8_t> tight(static_cast<size_t>(w) * h * 4);
    for (int y = 0; y < h; ++y) {
        std::memcpy(&tight[static_cast<size_t>(y) * w * 4], pixels + static_cast<size_t>(y) * pitch,
                    static_cast<size_t>(w) * 4);
    }
    if (blend == RBBlend::None) {
        for (size_t i = 3; i < tight.size(); i += 4) tight[i] = 255;
    }

    auto entry = s.MakeTextureEntry(w, h, tight.data(), blend);
    if (!entry) {
        ++s.errorCount;
        return 0;
    }
    const RBTexture id = s.nextTextureId++;
    s.textures[id] = std::move(entry);
    return id;
}

void WebGPURenderBackend::DestroyTexture(RBTexture t) {
    Impl& s = *m_impl;
    auto it = s.textures.find(t);
    if (it == s.textures.end()) return;
    // Queued draws may still reference this texture until Present, so keep it alive until then.
    s.graveyard.push_back(std::move(it->second));
    s.textures.erase(it);
}

void WebGPURenderBackend::QuerySize(RBTexture t, int& w, int& h) const {
    const auto it = m_impl->textures.find(t);
    if (it == m_impl->textures.end()) {
        w = 0;
        h = 0;
        return;
    }
    w = it->second->w;
    h = it->second->h;
}

void WebGPURenderBackend::SetAlphaMod(RBTexture t, uint8_t a) {
    auto it = m_impl->textures.find(t);
    if (it != m_impl->textures.end()) it->second->mod[3] = a;
}

void WebGPURenderBackend::SetColorMod(RBTexture t, uint8_t r, uint8_t g, uint8_t b) {
    auto it = m_impl->textures.find(t);
    if (it != m_impl->textures.end()) {
        it->second->mod[0] = r;
        it->second->mod[1] = g;
        it->second->mod[2] = b;
    }
}

void WebGPURenderBackend::Copy(RBTexture t, const RBRect* src, const RBRect& dst, RBFlip flip) {
    Impl& s = *m_impl;
    if (!s.ready) return;
    const auto it = s.textures.find(t);
    if (it == s.textures.end()) return;
    const TextureEntry* te = it->second.get();

    // SDL_RenderCopy: clip srcrect to the texture. dstrect is used unchanged.
    RectI real{0, 0, te->w, te->h};
    if (src) {
        RectI clipped;
        if (!IntersectRectI(*src, RBRect{0, 0, te->w, te->h}, clipped)) return;
        real = clipped;
    }

    const float tw = static_cast<float>(te->w);
    const float th = static_cast<float>(te->h);
    const float minu = static_cast<float>(real.x) / tw;
    const float minv = static_cast<float>(real.y) / th;
    const float maxu = static_cast<float>(real.x + real.w) / tw;
    const float maxv = static_cast<float>(real.y + real.h) / th;

    // Logical float rect from the int dst, then the renderer scale per corner.
    const float dx = static_cast<float>(dst.x);
    const float dy = static_cast<float>(dst.y);
    const float dr = dx + static_cast<float>(dst.w);
    const float db = dy + static_cast<float>(dst.h);
    float minx = dx, maxx = dr;
    if (flip == RBFlip::Horizontal) {
        minx = dr;
        maxx = dx;
    }
    const float xs0 = minx * s.scaleX;
    const float ys0 = dy * s.scaleY;
    const float xs1 = maxx * s.scaleX;
    const float ys1 = db * s.scaleY;

    s.PushQuad(xs0, ys0, xs1, ys1, minu, minv, maxu, maxv, te->mod, te, te->blend == RBBlend::Alpha);
}

void WebGPURenderBackend::FillRect(const RBRect& r, RBColor c, RBBlend blend) {
    Impl& s = *m_impl;
    if (!s.ready || !s.solid) return;
    // SDL_RenderFillRect: x*s and w*s are scaled separately, right edge = x*s + w*s.
    const float xs0 = static_cast<float>(r.x) * s.scaleX;
    const float ys0 = static_cast<float>(r.y) * s.scaleY;
    const float xs1 = xs0 + static_cast<float>(r.w) * s.scaleX;
    const float ys1 = ys0 + static_cast<float>(r.h) * s.scaleY;
    const uint8_t color[4] = {c.r, c.g, c.b, c.a};
    s.PushQuad(xs0, ys0, xs1, ys1, 0.0f, 0.0f, 0.0f, 0.0f, color, s.solid.get(), blend == RBBlend::Alpha);
}

void WebGPURenderBackend::CopyToFullTarget(RBTexture t) {
    Impl& s = *m_impl;
    if (!s.ready) return;
    const auto it = s.textures.find(t);
    if (it == s.textures.end()) return;
    const TextureEntry* te = it->second.get();

    // SDL_RenderCopy with NULL src and dst (SDL_render.c RenderGetViewportSize): the logical destination is
    // viewport / scale, computed in double and rounded to float. Corners are then scaled by the float scale.
    // The viewport is the SDL_DRect in double, as SDL keeps it, so the full-target size is not truncated to int.
    const float dstW = static_cast<float>(s.vpW / static_cast<double>(s.scaleX));
    const float dstH = static_cast<float>(s.vpH / static_cast<double>(s.scaleY));
    s.PushQuad(0.0f, 0.0f, dstW * s.scaleX, dstH * s.scaleY, 0.0f, 0.0f, 1.0f, 1.0f, te->mod, te,
               te->blend == RBBlend::Alpha);
}

void WebGPURenderBackend::PolygonOutline(const int16_t* xs, const int16_t* ys, int n, RBColor c) {
    if (!m_impl->ready || n < 2) return;
    // Bresenham per edge, one 1x1 fill per pixel (blend chosen from alpha, as SDL2_gfx does).
    const RBColor col = c;
    for (int i = 0; i < n; ++i) {
        const int j = (i + 1) % n;
        int x0 = xs[i], y0 = ys[i];
        const int x1 = xs[j], y1 = ys[j];
        const int dx = std::abs(x1 - x0), sxStep = x0 < x1 ? 1 : -1;
        const int dy = -std::abs(y1 - y0), syStep = y0 < y1 ? 1 : -1;
        int err = dx + dy;
        for (;;) {
            FillRect(RBRect{x0, y0, 1, 1}, col, col.a == 255 ? RBBlend::None : RBBlend::Alpha);
            if (x0 == x1 && y0 == y1) break;
            const int e2 = 2 * err;
            if (e2 >= dy) { err += dy; x0 += sxStep; }
            if (e2 <= dx) { err += dx; y0 += syStep; }
        }
    }
}

void WebGPURenderBackend::CircleOutline(int cx, int cy, int radius, RBColor c) {
    if (!m_impl->ready || radius < 0) return;
    const RBBlend blend = c.a == 255 ? RBBlend::None : RBBlend::Alpha;
    int x = radius, y = 0, d = 1 - radius;
    while (x >= y) {
        FillRect(RBRect{cx + x, cy + y, 1, 1}, c, blend);
        FillRect(RBRect{cx - x, cy + y, 1, 1}, c, blend);
        FillRect(RBRect{cx + x, cy - y, 1, 1}, c, blend);
        FillRect(RBRect{cx - x, cy - y, 1, 1}, c, blend);
        FillRect(RBRect{cx + y, cy + x, 1, 1}, c, blend);
        FillRect(RBRect{cx - y, cy + x, 1, 1}, c, blend);
        FillRect(RBRect{cx + y, cy - x, 1, 1}, c, blend);
        FillRect(RBRect{cx - y, cy - x, 1, 1}, c, blend);
        ++y;
        if (d < 0) {
            d += 2 * y + 1;
        } else {
            --x;
            d += 2 * (y - x) + 1;
        }
    }
}

int WebGPURenderBackend::ErrorCount() const { return m_impl->errorCount; }

// JS controls panel hooks (hdr-controls.js). Both are no-ops without a live WebGPU backend.
extern "C" {

EMSCRIPTEN_KEEPALIVE void OnJSHdrParams(float strength, float threshold, float saturation, int enabled, float bloom,
                                        float textScale) {
    Impl* s = g_liveHdrImpl;
    if (!s) return;
    s->hdrStrength = std::max(0.0f, strength);
    s->hdrThreshold = std::clamp(threshold, 0.0f, 0.999f);
    s->hdrSaturation = std::max(0.0f, saturation);
    s->hdrEnabled = enabled != 0;
    s->bloomIntensity = std::clamp(bloom, 0.0f, 0.2f);  // glow above 0.2 looks absurd
    s->textScale = std::clamp(textScale, 1.0f, 3.0f);
}

// 0 strength, 1 threshold, 2 saturation, 3 enabled, 4 bloom intensity, 5 text scale. NaN when WebGPU is not active.
EMSCRIPTEN_KEEPALIVE double GetJSHdrParam(int index) {
    const Impl* s = g_liveHdrImpl;
    if (!s) return std::nan("");
    switch (index) {
        case 0: return s->hdrStrength;
        case 1: return s->hdrThreshold;
        case 2: return s->hdrSaturation;
        case 3: return s->hdrEnabled ? 1.0 : 0.0;
        case 4: return s->bloomIntensity;
        case 5: return s->textScale;
        default: return std::nan("");
    }
}

}  // extern "C"
