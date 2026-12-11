#include "SdlRenderBackend.h"

#include <SDL2/SDL.h>
#include <SDL2/SDL2_gfxPrimitives.h>

// Every method maps 1:1 onto the SDL_Render* call the game used before the backend existed.

SdlRenderBackend::SdlRenderBackend(SDL_Window* window)
    : m_pWindow(window), m_pRenderer(nullptr), m_NextId(1)
{
}

SdlRenderBackend::~SdlRenderBackend()
{
    Shutdown();
}

bool SdlRenderBackend::Init(int width, int height, bool vsync)
{
    // The window is created by the caller, so width and height are not needed here.
    (void)width;
    (void)height;

    uint32_t rendererFlags = SDL_RENDERER_ACCELERATED;
    if (vsync) {
        rendererFlags |= SDL_RENDERER_PRESENTVSYNC;
    }

    m_pRenderer = SDL_CreateRenderer(m_pWindow, -1, rendererFlags);
    return m_pRenderer != nullptr;
}

void SdlRenderBackend::Shutdown()
{
    if (m_pRenderer) {
        SDL_DestroyRenderer(m_pRenderer);
        m_pRenderer = nullptr;
    }
    m_Textures.clear();
}

void SdlRenderBackend::Resize(int width, int height)
{
    SDL_SetWindowSize(m_pWindow, width, height);
}

void SdlRenderBackend::GetOutputSize(int& w, int& h) const
{
    SDL_GetRendererOutputSize(m_pRenderer, &w, &h);
}

void SdlRenderBackend::Clear(RBColor c)
{
    SDL_SetRenderDrawColor(m_pRenderer, c.r, c.g, c.b, c.a);
    SDL_RenderClear(m_pRenderer);
}

void SdlRenderBackend::Present()
{
    SDL_RenderPresent(m_pRenderer);
}

void SdlRenderBackend::SetScale(float sx, float sy)
{
    SDL_RenderSetScale(m_pRenderer, sx, sy);
}

void SdlRenderBackend::GetScale(float& sx, float& sy) const
{
    SDL_RenderGetScale(m_pRenderer, &sx, &sy);
}

void SdlRenderBackend::SetViewport(const RBRect* rect)
{
    if (rect == nullptr) {
        SDL_RenderSetViewport(m_pRenderer, nullptr);
        return;
    }
    SDL_Rect viewport = { rect->x, rect->y, rect->w, rect->h };
    SDL_RenderSetViewport(m_pRenderer, &viewport);
}

SDL_Texture* SdlRenderBackend::Find(RBTexture t) const
{
    auto it = m_Textures.find(t);
    return it == m_Textures.end() ? nullptr : it->second;
}

RBTexture SdlRenderBackend::CreateTexture(int w, int h, const uint8_t* pixels, int pitch, RBBlend blend)
{
    // Byte order R,G,B,A on little-endian is SDL_PIXELFORMAT_ABGR8888.
    SDL_Texture* texture = SDL_CreateTexture(m_pRenderer, SDL_PIXELFORMAT_ABGR8888, SDL_TEXTUREACCESS_STATIC, w, h);
    if (texture == nullptr) {
        return 0;
    }

    SDL_UpdateTexture(texture, NULL, pixels, pitch);
    SDL_SetTextureBlendMode(texture, blend == RBBlend::Alpha ? SDL_BLENDMODE_BLEND : SDL_BLENDMODE_NONE);

    RBTexture id = m_NextId++;
    m_Textures[id] = texture;
    return id;
}

void SdlRenderBackend::DestroyTexture(RBTexture t)
{
    auto it = m_Textures.find(t);
    if (it == m_Textures.end()) {
        return;
    }
    SDL_DestroyTexture(it->second);
    m_Textures.erase(it);
}

void SdlRenderBackend::QuerySize(RBTexture t, int& w, int& h) const
{
    SDL_Texture* texture = Find(t);
    if (texture) {
        SDL_QueryTexture(texture, NULL, NULL, &w, &h);
    }
}

void SdlRenderBackend::SetAlphaMod(RBTexture t, uint8_t a)
{
    SDL_Texture* texture = Find(t);
    if (texture) {
        SDL_SetTextureAlphaMod(texture, a);
    }
}

void SdlRenderBackend::SetColorMod(RBTexture t, uint8_t r, uint8_t g, uint8_t b)
{
    SDL_Texture* texture = Find(t);
    if (texture) {
        SDL_SetTextureColorMod(texture, r, g, b);
    }
}

void SdlRenderBackend::Copy(RBTexture t, const RBRect* src, const RBRect& dst, RBFlip flip)
{
    SDL_Texture* texture = Find(t);
    if (texture == nullptr) {
        return;
    }

    SDL_Rect srcRect;
    SDL_Rect* srcPtr = nullptr;
    if (src) {
        srcRect = { src->x, src->y, src->w, src->h };
        srcPtr = &srcRect;
    }
    SDL_Rect dstRect = { dst.x, dst.y, dst.w, dst.h };

    SDL_RendererFlip sdlFlip = (flip == RBFlip::Horizontal) ? SDL_FLIP_HORIZONTAL : SDL_FLIP_NONE;
    SDL_RenderCopyEx(m_pRenderer, texture, srcPtr, &dstRect, 0.0, NULL, sdlFlip);
}

void SdlRenderBackend::CopyToFullTarget(RBTexture t)
{
    SDL_Texture* texture = Find(t);
    if (texture) {
        SDL_RenderCopy(m_pRenderer, texture, NULL, NULL);
    }
}

void SdlRenderBackend::FillRect(const RBRect& r, RBColor c, RBBlend blend)
{
    SDL_SetRenderDrawBlendMode(m_pRenderer, blend == RBBlend::Alpha ? SDL_BLENDMODE_BLEND : SDL_BLENDMODE_NONE);
    SDL_SetRenderDrawColor(m_pRenderer, c.r, c.g, c.b, c.a);

    SDL_Rect rect = { r.x, r.y, r.w, r.h };
    SDL_RenderFillRect(m_pRenderer, &rect);
}

void SdlRenderBackend::PolygonOutline(const int16_t* xs, const int16_t* ys, int n, RBColor c)
{
    polygonRGBA(m_pRenderer, xs, ys, n, c.r, c.g, c.b, c.a);
}

void SdlRenderBackend::CircleOutline(int cx, int cy, int radius, RBColor c)
{
    circleRGBA(m_pRenderer, (Sint16)cx, (Sint16)cy, (Sint16)radius, c.r, c.g, c.b, c.a);
}
