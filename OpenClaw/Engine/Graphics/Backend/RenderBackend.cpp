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

// WebGPU is the default. ?renderer=sdl (or ?renderer=webgl) forces the SDL/WebGL2 backend instead.
bool RequestsWebGPURenderer()
{
#ifdef __EMSCRIPTEN__
    return EM_ASM_INT({
        try {
            var r = new URLSearchParams(location.search).get('renderer');
            return (r === 'sdl' || r === 'webgl') ? 0 : 1;
        } catch (e) {
            return 1;
        }
    }) != 0;
#else
    return false;
#endif
}

// navigator.gpu must exist and expose requestAdapter. A bare 'gpu' in navigator check is not enough: some
// browsers define the property as undefined or null, and entering WebGPU Init then hangs.
bool BrowserHasWebGPU()
{
#ifdef __EMSCRIPTEN__
    return EM_ASM_INT({
        try {
            return (navigator.gpu && typeof navigator.gpu.requestAdapter === 'function') ? 1 : 0;
        } catch (e) {
            return 0;
        }
    }) != 0;
#else
    return false;
#endif
}

}  // namespace

#ifdef __EMSCRIPTEN__
// Probes WebGPU on a throwaway device and a detached canvas, so #canvas is never bound to a WebGPU
// context unless the full surface setup is known to work. Every await is bounded; any exception is 0.
// Returns 1 when the probe passes, 0 otherwise. Needs ASYNCIFY.
EM_ASYNC_JS(int, openclaw_probe_webgpu, (), {
    const timeoutMs = 3000;
    const bounded = (promise, what) => new Promise((resolve, reject) => {
        const timer = setTimeout(() => reject(new Error(what + ' timed out')), timeoutMs);
        promise.then((value) => { clearTimeout(timer); resolve(value); },
                     (err) => { clearTimeout(timer); reject(err); });
    });
    let device = null;
    try {
        const adapter = await bounded(navigator.gpu.requestAdapter(), 'requestAdapter');
        if (!adapter) return 0;
        device = await bounded(adapter.requestDevice(), 'requestDevice');
        if (!device) return 0;
        const canvas = document.createElement('canvas');
        canvas.width = 1;
        canvas.height = 1;
        const ctx = canvas.getContext('webgpu');
        if (!ctx) return 0;
        ctx.configure({
            device: device,
            format: 'rgba16float',
            colorSpace: 'srgb',
            toneMapping: { mode: 'extended' },
            alphaMode: 'opaque'
        });
        ctx.unconfigure();
        return 1;
    } catch (e) {
        console.warn('[render] webgpu probe failed:', e && e.message ? e.message : e);
        return 0;
    } finally {
        if (device) {
            try { device.destroy(); } catch (e) { /* already gone */ }
        }
    }
});
#endif

namespace {

// Returns nullptr when WebGPU looks usable, otherwise a short reason for the fallback warning.
const char* WebGPUUnavailableReason()
{
    if (!BrowserHasWebGPU()) {
        return "navigator.gpu is missing or unusable";
    }
#ifdef __EMSCRIPTEN__
    if (openclaw_probe_webgpu() == 0) {
        return "adapter, device or rgba16float canvas probe failed";
    }
#endif
    return nullptr;
}

}  // namespace

std::unique_ptr<RenderBackend> CreateRenderBackend(SDL_Window* window, int width, int height, bool vsync)
{
    if (RequestsWebGPURenderer()) {
        // The probe and Init both run before anything binds #canvas, so any failure leaves it free for SDL.
        const char* reason = WebGPUUnavailableReason();
        if (reason == nullptr) {
            std::unique_ptr<RenderBackend> gpu(new WebGPURenderBackend());
            if (gpu->Init(width, height, vsync)) {
                printf("[render] backend: %s\n", gpu->Name());
                return gpu;
            }
            reason = "WebGPU init failed, see messages above";
        }
        fprintf(stderr, "[render] WARNING: webgpu unavailable (%s); falling back to sdl\n", reason);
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
