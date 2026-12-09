// WebGPURenderBackend.h: RenderBackend implemented with WebGPU on the #canvas element.
//
// Behaviour follows SDL 2.32 SDL_Renderer on the GLES2 driver (see WebGPURenderBackend.cpp):
// float32 scale applied to int rects, floored int viewports, nearest sampling, texture
// colour and alpha mods captured per draw, BLEND as SRC_ALPHA / ONE_MINUS_SRC_ALPHA, and
// SDL_RenderCopy source clipping. Drawing goes to an rgba8unorm target, then Present copies it
// to an rgba16float canvas (sRGB, extended tone mapping) with an optional HDR colour boost.
//
// Init() must run in an ASYNCIFY build (it waits for the adapter and device with emscripten_sleep).
// The game links with -sASYNCIFY already. Init returns false when WebGPU or the canvas is missing.
#pragma once
#include "RenderBackend.h"

#include <cstdint>
#include <memory>

struct WebGPUBackendState;

class WebGPURenderBackend final : public RenderBackend {
public:
    WebGPURenderBackend();
    ~WebGPURenderBackend() override;
    WebGPURenderBackend(const WebGPURenderBackend&) = delete;
    WebGPURenderBackend& operator=(const WebGPURenderBackend&) = delete;

    const char* Name() const override { return "webgpu"; }

    // Blocks (ASYNCIFY) until the adapter and device exist. Only then is #canvas bound to a WebGPU context, so a
    // false return from any step before that leaves the canvas free for the SDL/WebGL backend. False = unusable.
    bool Init(int width, int height, bool vsync) override;
    void Shutdown() override;
    void Resize(int width, int height) override;
    void GetOutputSize(int& w, int& h) const override;

    void Clear(RBColor c) override;
    // Submits everything queued since the last Present. Does not depend on requestAnimationFrame.
    void Present() override;

    void SetScale(float sx, float sy) override;
    void SetTextDraw(bool isText) override;
    void SetDrawClass(int cls) override;
    void GetScale(float& sx, float& sy) const override;
    void SetViewport(const RBRect* rect) override;

    RBTexture CreateTexture(int w, int h, const uint8_t* pixels, int pitch, RBBlend blend) override;
    void DestroyTexture(RBTexture t) override;
    void QuerySize(RBTexture t, int& w, int& h) const override;
    void SetAlphaMod(RBTexture t, uint8_t a) override;
    void SetColorMod(RBTexture t, uint8_t r, uint8_t g, uint8_t b) override;

    void Copy(RBTexture t, const RBRect* src, const RBRect& dst, RBFlip flip) override;
    void FillRect(const RBRect& r, RBColor c, RBBlend blend) override;
    void CopyToFullTarget(RBTexture t) override;

    // Debug overlay. Not bit-identical to SDL2_gfx (which draws through SDL_RenderDrawLine/Point).
    void PolygonOutline(const int16_t* xs, const int16_t* ys, int n, RBColor c) override;
    void CircleOutline(int cx, int cy, int radius, RBColor c) override;

    // HDR colour boost applied in the final blit to the rgba16float canvas. Defaults: strength 2.0,
    // threshold 0.55, saturation 1.15, enabled. Init() first reads ?hdr=0 (disable), ?hdrstrength=,
    // ?hdrthreshold= and ?hdrsat= from the page URL; a call here overrides that. enabled=false makes
    // the blit output bit-identical to the SDR path.
    void SetHdrParams(float strength, float threshold, float saturation, bool enabled);

    // Number of WebGPU errors and device losses reported since Init. Zero means clean.
    int ErrorCount() const;

private:
    std::unique_ptr<WebGPUBackendState> m_impl;
};
