// SdlRenderBackend.h: RenderBackend implemented on SDL_Renderer (SDL2 2D renderer, GLES2 on WASM).
#pragma once
#include <cstdint>
#include <unordered_map>
#include "RenderBackend.h"

struct SDL_Window;
struct SDL_Renderer;
struct SDL_Texture;

class SdlRenderBackend final : public RenderBackend {
public:
    explicit SdlRenderBackend(SDL_Window* window);
    ~SdlRenderBackend() override;

    const char* Name() const override { return "sdl"; }

    bool Init(int width, int height, bool vsync) override;
    void Shutdown() override;
    void Resize(int width, int height) override;
    void GetOutputSize(int& w, int& h) const override;

    void Clear(RBColor c) override;
    void Present() override;

    void SetScale(float sx, float sy) override;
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

    void PolygonOutline(const int16_t* xs, const int16_t* ys, int n, RBColor c) override;
    void CircleOutline(int cx, int cy, int radius, RBColor c) override;

private:
    SDL_Texture* Find(RBTexture t) const;

    SDL_Window* m_pWindow;
    SDL_Renderer* m_pRenderer;
    RBTexture m_NextId;
    std::unordered_map<RBTexture, SDL_Texture*> m_Textures;
};
