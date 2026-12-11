// RenderBackend.h: the complete set of renderer operations OpenClaw uses today.
#pragma once
#include <cstdint>
#include <memory>

struct RBRect  { int x, y, w, h; };       // same meaning as SDL_Rect, so call sites port 1:1
struct RBColor { uint8_t r, g, b, a; };
using RBTexture = uint32_t;               // 0 = none

enum class RBBlend : uint8_t { None, Alpha };   // None = SDL_BLENDMODE_NONE; Alpha = SDL_BLENDMODE_BLEND
enum class RBFlip  : uint8_t { None, Horizontal };

class RenderBackend {
public:
    virtual ~RenderBackend() = default;

    // Backend identifier for logs and feature gates: "sdl" or "webgpu".
    virtual const char* Name() const { return "sdl"; }

    // Marks following draws as UI text. The WebGPU backend leaves text out of the HDR boost and glow;
    // other backends ignore it.
    virtual void SetTextDraw(bool /*isText*/) {}

    // Tags following draws with a sprite class (0 normal, 1 character, 2 magic, 3 glows: treasure, fire, lights) so the WebGPU backend can
    // scale glow per class. Other backends ignore it.
    virtual void SetDrawClass(int /*cls*/) {}

    // Lifecycle and output size
    virtual bool Init(int width, int height, bool vsync) = 0;   // BaseGameApp.cpp:988-1013
    virtual void Shutdown() = 0;                                 // BaseGameApp.cpp:274-275
    virtual void Resize(int width, int height) = 0;              // BaseGameApp.cpp:600
    virtual void GetOutputSize(int& w, int& h) const = 0;        // Console.cpp:333

    // Frame
    virtual void Clear(RBColor c) = 0;                           // whole target; ignores viewport
    virtual void Present() = 0;

    // Scale and viewport: float scale, int viewport (floored, as SDL does)
    virtual void SetScale(float sx, float sy) = 0;               // BaseGameApp.cpp:1673; UserInterface.cpp:533, :619
    virtual void GetScale(float& sx, float& sy) const = 0;       // BaseGameApp.cpp:1665; Console.cpp:334
    virtual void SetViewport(const RBRect* rect) = 0;            // nullptr = full output; EndLevelScoreScreen.cpp:405, :410

    // Textures. pixels are 8888 in the byte order produced by the Util masks (R,G,B,A on little-endian), not premultiplied.
    virtual RBTexture CreateTexture(int w, int h, const uint8_t* pixels, int pitch, RBBlend blend) = 0;
    virtual void DestroyTexture(RBTexture t) = 0;
    virtual void QuerySize(RBTexture t, int& w, int& h) const = 0;
    virtual void SetAlphaMod(RBTexture t, uint8_t a) = 0;                         // ActorSceneNode.cpp:76
    virtual void SetColorMod(RBTexture t, uint8_t r, uint8_t g, uint8_t b) = 0;   // ActorSceneNode.cpp:79

    // Drawing. Rotation is always 0 and the centre is always NULL in OpenClaw, so neither is exposed.
    virtual void Copy(RBTexture t, const RBRect* src, const RBRect& dst, RBFlip flip) = 0;
    virtual void FillRect(const RBRect& r, RBColor c, RBBlend blend) = 0;       // Console.cpp:49

    // Added: copies the whole texture to the full target (SDL_RenderCopy with dstrect NULL, UserInterface.cpp:588).
    // SDL sizes that rect as float viewport / scale, which an int RBRect cannot hold, so the SDL backend overrides
    // this to keep SDL's exact rule. This default is an integer approximation for other backends.
    virtual void CopyToFullTarget(RBTexture t) {
        int w = 0, h = 0;
        GetOutputSize(w, h);
        float sx = 1.0f, sy = 1.0f;
        GetScale(sx, sy);
        Copy(t, nullptr, RBRect{ 0, 0, (int)(w / sx), (int)(h / sy) }, RBFlip::None);
    }

    // Debug overlay only (PhysicsDebugDrawer, gated by showPhysicsDebug). Drop with the overlay.
    virtual void PolygonOutline(const int16_t* xs, const int16_t* ys, int n, RBColor c) = 0;
    virtual void CircleOutline(int cx, int cy, int radius, RBColor c) = 0;
};

// --- Added for the backend seam (no existing signature above was changed) ---

// Field-wise copy of any rect-like type with x, y, w, h (SDL_Rect, etc.) into RBRect.
template <typename TRect>
inline RBRect RBRectFrom(const TRect& r) { return RBRect{ r.x, r.y, r.w, r.h }; }

struct SDL_Window;
struct SDL_Surface;

// Chooses and initialises the backend for the process. WebGPU is the default; ?renderer=sdl (or webgl)
// forces the SDL backend. If WebGPU cannot work in the client, the SDL backend is used instead (with a console warning).
// Returns nullptr when the chosen backend cannot be initialised.
std::unique_ptr<RenderBackend> CreateRenderBackend(SDL_Window* window, int width, int height, bool vsync);

// Uploads an SDL surface as a texture. Reproduces SDL_CreateTextureFromSurface: colour-key and
// palette handling, blend mode from the surface, and the surface's colour and alpha mods.
// Returns 0 on failure. Defined in RenderBackend.cpp.
RBTexture RBCreateTextureFromSurface(RenderBackend* backend, SDL_Surface* surface);

// Same as IMG_LoadTexture(renderer, path). Returns 0 on failure.
RBTexture RBLoadTexture(RenderBackend* backend, const char* path);
