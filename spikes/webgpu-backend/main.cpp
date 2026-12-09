// Standalone test for WebGPURenderBackend. Draws every RenderBackend operation with generated
// textures into #canvas (640x480) and prints BACKEND_OK or the errors to the console.
// Nothing here is checked pixel by pixel: the coordinator inspects the canvas in a browser.

#include "WebGPURenderBackend.h"

#include <emscripten/emscripten.h>

#include <cstdio>
#include <vector>

namespace {

constexpr int kCheckerSize = 8;
constexpr int kGradientW = 16;
constexpr int kGradientH = 16;

// 8x8 opaque checkerboard of four colours.
std::vector<uint8_t> MakeChecker() {
    std::vector<uint8_t> px(kCheckerSize * kCheckerSize * 4);
    for (int y = 0; y < kCheckerSize; ++y) {
        for (int x = 0; x < kCheckerSize; ++x) {
            uint8_t* p = &px[(y * kCheckerSize + x) * 4];
            const bool a = ((x / 2) + (y / 2)) % 2 == 0;
            p[0] = a ? 230 : 30;
            p[1] = (x < 4) ? 200 : 60;
            p[2] = (y < 4) ? 40 : 220;
            p[3] = 255;
        }
    }
    return px;
}

// 16x16 gradient with varying alpha. Stored with a 12-byte row padding to exercise repacking.
std::vector<uint8_t> MakeGradient(int pitch) {
    std::vector<uint8_t> px(static_cast<size_t>(pitch) * kGradientH, 0xEE);
    for (int y = 0; y < kGradientH; ++y) {
        for (int x = 0; x < kGradientW; ++x) {
            uint8_t* p = &px[static_cast<size_t>(y) * pitch + x * 4];
            p[0] = static_cast<uint8_t>(x * 255 / (kGradientW - 1));
            p[1] = static_cast<uint8_t>(y * 255 / (kGradientH - 1));
            p[2] = 128;
            p[3] = static_cast<uint8_t>(64 + x * 191 / (kGradientW - 1));
        }
    }
    return px;
}

bool CheckTextureId(RBTexture t, const char* what) {
    if (t != 0) return true;
    printf("BACKEND_FAIL could not create texture: %s\n", what);
    return false;
}

// Frame A: every draw op in its first form, one Present at the end.
void DrawSceneA(WebGPURenderBackend& r, RBTexture checker, RBTexture gradient) {
    r.Clear(RBColor{40, 40, 48, 255});

    // Copy: full texture, source subrect, source rect partly outside the texture (clipped).
    r.Copy(checker, nullptr, RBRect{0, 0, 64, 64}, RBFlip::None);
    const RBRect subrect{2, 2, 4, 4};
    r.Copy(checker, &subrect, RBRect{80, 0, 64, 64}, RBFlip::None);
    const RBRect overhang{-4, -4, 12, 12};
    r.Copy(checker, &overhang, RBRect{160, 0, 64, 64}, RBFlip::None);

    // Flip horizontal.
    r.Copy(checker, nullptr, RBRect{240, 0, 64, 64}, RBFlip::Horizontal);

    // Colour mod plus alpha mod on a BLEND texture (sticky until changed).
    r.SetColorMod(gradient, 255, 128, 0);
    r.SetAlphaMod(gradient, 160);
    r.Copy(gradient, nullptr, RBRect{320, 0, 64, 64}, RBFlip::None);
    r.SetColorMod(gradient, 255, 255, 255);
    r.SetAlphaMod(gradient, 255);

    // Fill: BLEND over the clear colour, then NONE.
    r.FillRect(RBRect{400, 0, 64, 64}, RBColor{255, 0, 0, 128}, RBBlend::Alpha);
    r.FillRect(RBRect{480, 0, 64, 64}, RBColor{0, 255, 0, 255}, RBBlend::None);

    // BLEND gradient at 1x, flipped.
    r.Copy(gradient, nullptr, RBRect{0, 80, 128, 128}, RBFlip::None);
    r.Copy(gradient, nullptr, RBRect{160, 80, 128, 128}, RBFlip::Horizontal);

    // Float scale 1.5: rects are scaled in float32.
    r.SetScale(1.5f, 1.5f);
    r.Copy(checker, nullptr, RBRect{0, 240, 50, 50}, RBFlip::None);
    r.FillRect(RBRect{80, 240, 33, 33}, RBColor{255, 255, 0, 255}, RBBlend::None);
    r.SetScale(1.0f, 1.0f);

    // Viewport: fill is clipped to the viewport; clear would not be.
    const RBRect viewport{320, 240, 160, 120};
    r.SetViewport(&viewport);
    r.FillRect(RBRect{0, 0, 640, 480}, RBColor{0, 0, 255, 255}, RBBlend::None);
    r.Copy(checker, nullptr, RBRect{300, 220, 80, 80}, RBFlip::None);
    r.SetViewport(nullptr);

    // Debug overlay primitives.
    const int16_t xs[3] = {400, 600, 500};
    const int16_t ys[3] = {260, 260, 400};
    r.PolygonOutline(xs, ys, 3, RBColor{255, 0, 255, 255});
    r.CircleOutline(560, 400, 40, RBColor{0, 255, 255, 255});

    r.Present();
}

// Frame B: a Clear in the middle wipes earlier draws, and later draws survive.
void DrawSceneB(WebGPURenderBackend& r) {
    r.Clear(RBColor{0, 0, 0, 255});
    r.FillRect(RBRect{10, 10, 100, 100}, RBColor{255, 0, 0, 255}, RBBlend::None);
    r.Clear(RBColor{10, 60, 10, 255});
    r.FillRect(RBRect{20, 20, 40, 40}, RBColor{255, 255, 255, 255}, RBBlend::None);
    r.Present();
}

// Frame C: texture destroyed before Present must still draw. Unknown ids are no-ops.
void DrawSceneC(WebGPURenderBackend& r, const std::vector<uint8_t>& checkerPx) {
    RBTexture temp = r.CreateTexture(kCheckerSize, kCheckerSize, checkerPx.data(), kCheckerSize * 4, RBBlend::None);
    if (!CheckTextureId(temp, "temporary")) return;
    r.Clear(RBColor{20, 20, 20, 255});
    r.Copy(temp, nullptr, RBRect{0, 0, 64, 64}, RBFlip::None);
    r.DestroyTexture(temp);
    r.Copy(temp, nullptr, RBRect{100, 0, 64, 64}, RBFlip::None);  // stale id: no-op
    r.Present();
}

}  // namespace

int main() {
    WebGPURenderBackend r;
    if (!r.Init(640, 480, false)) {
        printf("BACKEND_FAIL Init returned false (WebGPU unavailable, or no #canvas)\n");
        return 1;
    }
    printf("backend ready: canvas 640x480 rgba16float\n");

    // Generated textures. Gradient is uploaded with a padded pitch.
    const std::vector<uint8_t> checkerPx = MakeChecker();
    const std::vector<uint8_t> gradientPx = MakeGradient(kGradientW * 4 + 12);
    RBTexture checker = r.CreateTexture(kCheckerSize, kCheckerSize, checkerPx.data(), kCheckerSize * 4, RBBlend::None);
    RBTexture gradient = r.CreateTexture(kGradientW, kGradientH, gradientPx.data(), kGradientW * 4 + 12, RBBlend::Alpha);
    if (!CheckTextureId(checker, "checker") || !CheckTextureId(gradient, "gradient")) return 1;

    int w = 0, h = 0;
    r.QuerySize(gradient, w, h);
    if (w != kGradientW || h != kGradientH) printf("BACKEND_FAIL QuerySize gave %dx%d\n", w, h);

    DrawSceneA(r, checker, gradient);  // frame 1
    DrawSceneB(r);                     // frame 2: clear wipes earlier draws
    emscripten_sleep(0);               // yield, as the game does during fades and loading
    DrawSceneC(r, checkerPx);          // frame 3: deferred destroy

    // Resize: target and canvas change size, then back.
    r.Resize(800, 600);
    int ow = 0, oh = 0;
    r.GetOutputSize(ow, oh);
    if (ow != 800 || oh != 600) printf("BACKEND_FAIL GetOutputSize after Resize gave %dx%d\n", ow, oh);
    r.Clear(RBColor{60, 0, 60, 255});
    r.FillRect(RBRect{600, 400, 200, 200}, RBColor{255, 255, 255, 255}, RBBlend::None);
    r.Present();
    r.Resize(640, 480);
    r.Copy(checker, nullptr, RBRect{0, 0, 640, 480}, RBFlip::None);
    r.Present();

    r.DestroyTexture(checker);
    r.DestroyTexture(gradient);
    r.Present();

    const int errors = r.ErrorCount();
    if (errors == 0) {
        printf("BACKEND_OK frames=5 errors=0\n");
    } else {
        printf("BACKEND_FAIL errors=%d (see messages above)\n", errors);
    }
    r.Shutdown();
    return errors == 0 ? 0 : 1;
}
