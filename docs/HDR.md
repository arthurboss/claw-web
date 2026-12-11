# HDR rendering (WebGPU)

Developer guide to the HDR path in the WebGPU render backend: how it works, how to change it, and how to test it.

Code lives in:

- `OpenClaw/Engine/Graphics/Backend/WebGPURenderBackend.cpp`: surface setup, the blit shader (`kBlitShader`), per-frame encode, URL and JS hooks
- `OpenClaw/Engine/Graphics/Backend/WebGPUBloom.{h,cpp}`: glow passes
- `Build_Release/hdr-controls.js` and `hdr-controls-init.js`: live tuning panel (hide with `?hdrui=0`)
- `CMakeLists.txt`: Emscripten port and exported functions

## 1. Overview

The game's art is palettized 8-bit SDR. Nothing in the assets describes a brightness above SDR white, so HDR here is an **authored enhancement**: a shader rule picks pixels that are bright and saturated (flames, explosions, gold, magic) and pushes them above white. The canvas is able to show those values on HDR displays. On SDR displays the same values are tone-mapped down, so the change is subtle there.

Principles:

- The draw path is unchanged. Game output is still 8-bit, and the SDR path is bit-identical when HDR is off.
- Only the final blit to the canvas does HDR work.
- Text is kept close to SDR. Text pixels get a fraction of the boost (see section 6).

## 2. Requirements

- **Browser:** a Chromium-based browser with WebGPU and `rgba16float` canvas support, with extended tone mapping. If the canvas does not offer `rgba16float`, `Init` logs `canvas does not offer rgba16float` and the backend fails.
- **Display:** an HDR-capable display to see the effect. Without one, expect a mild change only.
- **Secure context:** serve over `localhost`, as for the rest of the project.
- **Toolchain:** Emscripten 7.0.4 with `--use-port=emdawnwebgpu`. The Dawn port downloads on first use into the Emscripten cache. The repo's `emsdk/` or `~/emsdk` both work (see `CLAUDE.md`).
- **Assets:** `CLAW.REZ` uploaded once to IndexedDB, as usual.

## 3. Pipeline

```text
game ops (queued quads, text draws)
        |
        v
+---------------------------+      +-------------------------------+
| draw target               |      | text mask (r8unorm)           |
| rgba8unorm, scene size    |      | 1 = HDR applies, 0 = UI text  |
+-------------+-------------+      +---------------+---------------+
              |                                    |
              v                                    |
   bright pass (half res, soft knee)               |
              |                                    |
   downsample (up to 2 levels, 5-tap)              |
              |                                    |
   upsample (tent, additive into each level)       |
              |                                    |
          glow (rgba16float, half res)             |
              |                                    |
              +----------------+-------------------+
                               v
            blit (fs_blit): sRGB -> linear, boost, saturation,
            add glow, linear -> sRGB (unclamped), mix by mask
                               |
                               v
   canvas: rgba16float, colorSpace srgb, toneMapping extended
```

Per frame, `Present()` calls `EncodeAndSubmit()`:

1. Begin the draw-target pass (clears to the last `Clear` colour). Each queued op is drawn into the colour target and the mask target.
2. If glow is on, `bloom.Encode(encoder, targetView)`. This reads the draw target and writes only its own level textures.
3. Write `HdrParams` (32 bytes) to the uniform buffer.
4. Blit: one fullscreen triangle reads the draw target, glow and mask, and writes the canvas.
5. Submit.

## 4. Implementation steps

These are the steps used in the current code. Follow them in order if you rebuild the path or port it.

1. **Canvas format and colour management.** In `ConfigureSurface()`, set the surface format to `WGPUTextureFormat_RGBA16Float`, attach `WGPUSurfaceColorManagement` with `colorSpace = SRGB` and `toneMappingMode = Extended`, and check the format is offered.
2. **Keep the draw target 8-bit.** The target is `rgba8unorm`, the same quantisation as the SDL framebuffer. Do not change it to float for HDR. Highlights come from the blit.
3. **Add the text mask.** A second colour attachment, `r8unorm`, the same size as the target. The mask is cleared to 1. Text draws (`fs_text`) write 0 and everything else (`fs_main`) writes 1. The mask uses the same blend as colour, so it follows alpha.
4. **Create glow.** `bloom.Init(device, queue, WGPUTextureFormat_RGBA16Float)` after the device exists. Call `bloom.Resize(width, height)` from `CreateFrameTargets()`, which also runs on resize. If glow is not ready, the blit must still be able to run; see the pitfalls.
5. **Blit bind group.** Six entries in group 0: source texture (binding 0), nearest sampler (1), `HdrParams` uniform (2), glow texture (3), linear sampler (4), mask texture (5). Rebuild this bind group whenever the draw target, mask or glow views change. `CreateFrameTargets()` does this.
6. **Encode order.** Draw passes, then `bloom.Encode`, then the uniform write, then the blit pass onto the canvas view. Never open the blit pass while a draw pass is open.
7. **Expose the controls.** `SetHdrParams(...)` sets the state. `Init` reads the URL overrides (section 7). `OnJSHdrParams` and `GetJSHdrParam` are the `extern "C"` hooks used by `hdr-controls-init.js`. Both are listed in `EXPORTED_FUNCTIONS` in `CMakeLists.txt`. Without them in that list, the JS side cannot call the functions.
8. **Service worker.** `hdr-controls.js` and `hdr-controls-init.js` are in `SHELL_ASSETS` in `Build_Release/sw.js`. Any change to those files, or to `claw-web.html`, must bump `CACHE_VERSION` (currently `v21`).

## 5. Shader walkthrough

`kBlitShader` runs per pixel on the blit. The input is the sRGB-encoded draw target.

```wgsl
let texel = textureSampleLevel(srcTex, srcSampler, bin.uv, 0.0);
let glow  = textureSampleLevel(bloomTex, bloomSampler, bin.uv, 0.0).rgb;
if (hdr.enabled < 0.5) { return texel; }            // bit-identical SDR path
var lin = srgb_to_linear(texel.rgb);
```

Steps:

- **Mask (which pixels get boosted).** `maxc` is the largest linear channel. `mask = smoothstep(threshold, 1.0, maxc)`. The threshold is clamped to 0.999 so the `smoothstep` edges stay ordered.
- **Chroma weight.** `chroma = (maxc - minc) / maxc` is 0 for grey and 1 for fully saturated. `chroma_w = mix(0.5, 1.0, chroma)`. Neutral pixels get half the boost, saturated ones the full boost.
- **Boost.** `lin *= 1 + strength * mask * chroma_w * (...)`. The `(...)` term is the optional warm/gold hue weighting (see below). It adds more boost to red/orange-dominant pixels. The gain is one scalar for all three channels, so hue is preserved, and it is capped so the brightest channel never exceeds `kPeak` (3.0 linear, about 3x SDR white). Saturation above 1 is limited so no channel goes negative, since clamping a negative channel would shift hue.
- **Saturation.** `lin = mix(luma, lin, saturation)`, with luma from BT.709 weights.
- **Glow.** `lin = max(lin + glow * bloom * (...), 0)`. The glow carries the same optional warm weighting, computed from the glow's own colour.
- **Output.** `mix(texel.rgb, linear_to_srgb(lin), m)`, where `m` comes from the mask (section 6). `linear_to_srgb` is not clamped, so values above 1.0 reach the `rgba16float` canvas. Keep it that way. Clamping here removes the HDR range.

The warm/gold weighting lives in `kBlitShader`; check it there for the current constants.

## 6. Bloom (glow)

`WebGPUBloom` does a half-resolution glow:

- **Bright pass.** Samples the sRGB draw target, converts to linear, and keeps the part above a soft knee on the max channel. The backend does not call `SetParams`, so the defaults apply: threshold 0.7 (linear), knee = threshold / 2. Output is half resolution, `rgba16float`.
- **Downsample.** Up to 4 levels, each half the previous. Five taps per level (centre x4 plus four diagonals, weights 4/8 and 1/8).
- **Upsample.** Walks back up with a tent filter (edges 2, corners 1, total 12). Each step is added into the next larger level, so level 0 holds the sum of the blurred levels. Level 0 is the glow.

The glow is only added to the blit output. The draw target is never written, so the pixel art stays crisp and only the halo is soft.

Intensity comes from `HdrParams.bloom` (default 0.08 in the backend, clamped to 0.2). The 16-byte bloom params buffer also has an intensity field, but the blit does not read it, so treat the backend value as the one that matters.

**Text mask.** UI text (menu labels and buttons) is drawn with mask 0. In the blit those pixels get 30% of the boost, no extra warm emphasis, a quarter of the glow, and a lower ceiling: `textScale` is the brightest linear value text may reach (default 1.3, the "text peak" slider). A soft shoulder (`softcap`) eases brightness toward the ceiling above SDR white instead of clipping, so gradients keep their order.

## 7. Uniform layout

`HdrParams` in WGSL has eight `f32` fields: `strength`, `threshold`, `saturation`, `enabled`, `bloom`, `textScale`, `pad1`, `pad2`. The C++ side writes `float hdrUniform[8]`, which is 32 bytes (`kHdrUniformSize`).

Pitfall: a `vec3f` member forces 16-byte alignment. That changes the struct size and offsets, and it can fail validation without a clear error. Keep every member a scalar, and keep the pads so the total stays 32 bytes. If you add a field, update both the WGSL struct and the C++ array together.

## 8. Runtime tuning and testing

Values are read once at start-up from the page URL in `Init`. A missing or non-numeric value keeps the default. Out-of-range values are clamped.

| URL | Default | Effect |
| --- | --- | --- |
| `?hdr=1` | off | Enables the boost. `0` disables it, giving the SDR blit. |
| `?hdrstrength=<0..6>` | 2.0 | Boost strength. |
| `?hdrthreshold=<0..0.999>` | 0.05 | Linear max-channel cutoff for the mask. |
| `?hdrsat=<0..>` | 1.15 | Saturation after the boost. |
| `?bloom=0` | on | Sets glow intensity to 0. |
| `?bloomintensity=<0..0.2>` | 0.08 | Glow intensity, clamped to 0.2. |
| `?renderer=sdl` | WebGPU | Uses the SDL/WebGL2 renderer. Also `?renderer=webgl`. |
| `?hdrui=0` | panel shown | Hides the live sliders panel. |

**HDR is off by default.** The live panel starts collapsed (`?hdrui=0` hides it). Settings, including HDR on or off, persist in `localStorage` (`clawHdrParams`), as does whether the panel is open (`clawHdrPanelOpen`). URL overrides win over saved values. Reset restores the tuning without changing HDR on or off. Sliders for strength, threshold, saturation, glow, and text peak, plus an HDR toggle and reset. Shift+H toggles HDR, but only while the panel is loaded, because the key handler lives in `hdr-controls.js`. The panel is a no-op on the SDL/WebGL fallback.

**Testing loop:**

1. `source ./emsdk/emsdk_env.sh`, then `./build_wasm.sh` (or `cd build && make -j$(nproc)` for C++-only changes).
2. `yarn dev` and open `http://localhost:5173/` (Vite rewrites `/` to `/claw-web.html`). Use the port the project uses for your session.
3. Check the console for `WebGPU backend:` messages.
4. Compare with `?hdr=0` and with `?renderer=sdl`. `tools/hdr/compare.sh` captures the three variants for a diff (see `tools/hdr/README.md`). Screenshots are SDR, so use them for layout and colour checks, not for judging HDR range.
5. Judge highlights on a real HDR display.

## 9. Pitfalls

- **Glow failure path is broken.** `WebGPUBloom` is meant to fall back to the plain blit if it fails to initialise, but `CreateFrameTargets()` returns false when `bloomOk` is false, because the blit bind group needs a glow view. Fix this before relying on the fallback.
- **Stale comment in `WebGPUBloom.h`.** The header still says glow is "not wired yet" and lists manual integration steps. It is wired. Use `WebGPURenderBackend.cpp` as the reference.
- **Clamping.** Do not clamp the blit output to 1.0. Values above 1.0 are the feature.
- **Glow near menu text.** The menu sprites carry their own baked halo, and bloom spilling next to it reads as a smudge. The blit samples the text mask on rings at 1, 2 and 3 px; background pixels close to text get most of their glow removed, and the glow moves into the letter fill (bright text pixels). Assets are untouched.
- **Selective glow.** Glow is opt-in by sprite class, not global. The mask is `rgba8unorm` with one flag per channel, so soft sprite edges blend as partial membership instead of reading as another class: `r` text, `g` lit sprite, `b` character, `g`+`b` together = wide lit, and wide lit with `r` = 0 is magic. `SDL2ActorSceneNode` tags treasure, powerup pickups, glitter, sparkles and light effects as narrow lit (glow reaches 3 px from the sprite), and fire (torches, candles, lanterns, lamps, fire pits, lava, explosions, matched by substring on the actor's image set name) plus magic as wide lit (6 px). The HUD is drawn in the character class, so it never glows. The blit lights tagged sprites and the air around them; backgrounds, characters and text get none, apart from the bright fill of menu text. Nothing within 5 to 10 px of a character glows. Inside fire and magic, warm, saturated and very bright glow counts most; treasure and other narrow lit sprites glow at the plain slider value.
- **Per-class glow.** The mask texture is `rgba8unorm`: `r` is the text mask, `g`, `b` are the sprite flags (see Selective glow). Fire and explosions get 4x the glow slider value; magic gets 2.25x and still glows next to a character. Add new glowing things by extending the classifier in `ActorSceneNode.cpp`.
- **Dither.** After the sRGB encode the shader adds triangular-PDF noise of one 8-bit step (interleaved gradient noise, per channel, zero mean) so boosted gradients do not band once the display quantises. It runs only when HDR is on, so the disabled path stays bit-identical.
- **Resize ghosting.** `WebGPUBloom` caches its scene bind group by view pointer. After a resize (widescreen toggle, fullscreen) the new draw target can reuse the freed view's address, so the cached bind group kept the old texture alive and the bloom read a frozen frame, which showed up as ghost glow. `Resize()` now drops the cached bind group.
- **Smoothstep edges.** `threshold` must stay below 1.0 (`smoothstep` is undefined otherwise). The C++ side clamps to 0.999.
- **Uniform size.** Keep `HdrParams` at 32 bytes. Check `kHdrUniformSize` and the `float hdrUniform[8]` upload together.
- **Draw target format.** Keep the draw target `rgba8unorm`. Changing it to float alters the SDR output and the mask/glow inputs.
- **Bind group lifetime.** The blit bind group refers to glow views, the glow sampler and the glow params buffer. Release it before `bloom.Shutdown()` (done in `ReleaseDevice()`). `Shutdown` does not release the device or queue.
- **PoC overlay.** `Build_Release/hdr-poc*.js` is a throwaway overlay from the first prototype and is separate from the backend. Its gate in `claw-web.html` checks `has('hdr')`, so `?hdr=0` turns it on. Change the check to "present and not `0`" or remove the overlay.
- **Service worker.** Changes to `hdr-controls*.js` or `claw-web.html` need a `CACHE_VERSION` bump in `Build_Release/sw.js`, or returning users keep the old files.
- **Build artifacts.** Do not commit `build/`, `Build_Release/openclaw.{wasm,js,data}` or `ASSETS.ZIP`.

## 10. Future work

- **Native port (Dawn/Metal, Android).** The shader can be reused as is. The surface configuration has to be re-derived per platform, because the canvas colour management and extended tone mapping are browser APIs. Not done.
- **Android WebView.** Not verified whether the Capacitor WebView supports the WebGPU HDR canvas path. Verify before relying on it.
- **Tuning on hardware.** Values are from an unmeasured first pass. Re-tune on an HDR display and record the new numbers here.
- **Warm/gold weighting.** Finish tuning the optional hue term for flames, treasure and magic.
- **Emissive mask.** A game-side layer so only tagged sprites can glow. This needs C++ work.
- **Performance.** Measure the extra GPU time against `?hdr=0`. Timestamp queries are not wired up yet.
- **Glow fallback.** Fix the failure path described in section 9.
