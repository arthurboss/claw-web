#include "RenderBackend.h"
#include "SdlRenderBackend.h"
#include "WebGPURenderBackend.h"

#include <SDL2/SDL.h>
#include <SDL2/SDL_image.h>

#include <cstdio>

#ifdef __EMSCRIPTEN__
#include <emscripten.h>
#endif

namespace {

// True when the page URL carries ?renderer=webgpu. Any other value, or no option, keeps the SDL backend.
bool RequestsWebGPURenderer()
{
#ifdef __EMSCRIPTEN__
    return EM_ASM_INT({
        try {
            return new URLSearchParams(location.search).get('renderer') === 'webgpu' ? 1 : 0;
        } catch (e) {
            return 0;
        }
    }) != 0;
#else
    return false;
#endif
}

bool BrowserHasWebGPU()
{
#ifdef __EMSCRIPTEN__
    return EM_ASM_INT({ return ('gpu' in navigator) ? 1 : 0; }) != 0;
#else
    return false;
#endif
}

}  // namespace

std::unique_ptr<RenderBackend> CreateRenderBackend(SDL_Window* window, int width, int height, bool vsync)
{
    if (RequestsWebGPURenderer()) {
        // WebGPU init runs before anything touches #canvas, so a failure there leaves the canvas free for SDL.
        std::unique_ptr<RenderBackend> gpu(new WebGPURenderBackend());
        if (BrowserHasWebGPU() && gpu->Init(width, height, vsync)) {
            printf("[render] backend: %s\n", gpu->Name());
            return gpu;
        }
        fprintf(stderr, "[render] WARNING: ?renderer=webgpu requested but WebGPU is unavailable (%s); "
                        "falling back to the SDL backend\n",
                BrowserHasWebGPU() ? "adapter, device or canvas setup failed" : "navigator.gpu is missing");
    }

    std::unique_ptr<RenderBackend> sdl(new SdlRenderBackend(window));
    if (!sdl->Init(width, height, vsync)) {
        return nullptr;
    }
    printf("[render] backend: %s\n", sdl->Name());
    return sdl;
}

RBTexture RBCreateTextureFromSurface(RenderBackend* backend, SDL_Surface* surface)
{
    if (backend == nullptr || surface == nullptr) {
        return 0;
    }

    // Same conversion SDL_CreateTextureFromSurface performs. The target is always RGBA8 (ABGR8888 naming),
    // so colour-key and palette surfaces take the same SDL_ConvertSurface path they take inside SDL.
    SDL_Surface* rgba = SDL_ConvertSurfaceFormat(surface, SDL_PIXELFORMAT_ABGR8888, 0);
    if (rgba == nullptr) {
        return 0;
    }

    Uint32 colorKeyValue = 0;
    const bool colorKey = SDL_GetColorKey(surface, &colorKeyValue) == 0;  // 0 means the surface has a colour key

    // SDL uploads an opaque RGB surface as RGB, which samples with alpha 1. The RGBA copy needs alpha forced to 255.
    if (!surface->format->palette && !surface->format->Amask && !colorKey) {
        Uint8* row = (Uint8*)rgba->pixels;
        for (int y = 0; y < rgba->h; ++y, row += rgba->pitch) {
            for (int x = 0; x < rgba->w; ++x) {
                row[x * 4 + 3] = 255;
            }
        }
    }

    // Blend mode as SDL_CreateTextureFromSurface sets it: BLEND for colour-keyed surfaces, else the surface's own mode.
    SDL_BlendMode blendMode = SDL_BLENDMODE_NONE;
    if (colorKey) {
        blendMode = SDL_BLENDMODE_BLEND;
    } else {
        SDL_GetSurfaceBlendMode(surface, &blendMode);
    }

    RBTexture texture = backend->CreateTexture(rgba->w, rgba->h, (const uint8_t*)rgba->pixels, rgba->pitch,
        blendMode == SDL_BLENDMODE_NONE ? RBBlend::None : RBBlend::Alpha);

    if (texture != 0) {
        Uint8 r, g, b, a;
        SDL_GetSurfaceColorMod(surface, &r, &g, &b);
        backend->SetColorMod(texture, r, g, b);
        SDL_GetSurfaceAlphaMod(surface, &a);
        backend->SetAlphaMod(texture, a);
    }

    SDL_FreeSurface(rgba);
    return texture;
}

RBTexture RBLoadTexture(RenderBackend* backend, const char* path)
{
    // IMG_LoadTexture is IMG_Load followed by SDL_CreateTextureFromSurface.
    SDL_Surface* surface = IMG_Load(path);
    if (surface == nullptr) {
        return 0;
    }

    RBTexture texture = RBCreateTextureFromSurface(backend, surface);
    SDL_FreeSurface(surface);
    return texture;
}
