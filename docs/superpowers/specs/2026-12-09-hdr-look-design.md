# HDR look for Captain Claw, design

Date: 2026-12-09. Status: draft, numbers untuned on real HDR hardware.
Scope: the look of the WebGPU HDR overlay on the `rgba16float` extended-tone-mapping canvas. Renderer and backend work is owned elsewhere.

## 1. Constraints

- **Source art is palettized 8-bit SDR.** The original assets carry no HDR information. Any highlight above SDR white is an authored enhancement chosen by a shader rule, not data from the art. Boosts multiply in linear light, so palette steps can turn into visible banding if the boost is too strong.
- **Canvas.** `rgba16float`, `colorSpace: 'srgb'`, `toneMapping: { mode: 'extended' }`. Values above 1.0 are brighter than SDR white on HDR displays. On SDR displays they are tone-mapped down, so the SDR look must survive unchanged.
- **Pipeline.** A WebGPU post-process overlay (`Build_Release/hdr-poc.js`, shader in `hdr-poc-shader.js`) samples the WebGL game canvas (`#canvas`). The game canvas and C++ are not modified.
- **Principle.** HDR adds highlights to a few emissive elements. It is not a re-grade. With HDR off, the game must look exactly as it does without the overlay.

## 2. Elements that get headroom

The shader cannot tell sprites apart. Which pixels are boosted is decided by luminance (threshold) and chroma, so the art has to make an element bright to get headroom. Priority, strongest first:

| Element | Treatment | Why |
| --- | --- | --- |
| Explosions, impact and muzzle flashes | Strongest peak, short-lived | Brightest real-world light source in the game |
| Flames and torches | Strong, full chroma boost on orange/yellow cores | Core of the existing "glow" read |
| Treasure sparkle (gold, gems, pickup flashes) | Strong, small area | Sparkle reads as a specular highlight |
| Magic effects (power-ups, magic claw shots) | Medium, saturated hues | Colour is the effect; headroom adds energy |
| UI highlights (selected menu icon, HUD pickup icons) | Small accent only, peak at most 1.5x | Keeps the cursor and pickups readable |

Explicitly excluded (no boost, ever):

- All text and fonts, including HUD numbers and menu labels.
- Menu and title backgrounds, parallax backgrounds, and dark environment tiles.
- Skin tones and the character palette (the player must not look sunburnt).
- The fullscreen overlay itself and any DOM UI (the overlay sits under the DOM controls panel).

Future option, not in scope now: an emissive mask layer rendered by the game, so only tagged sprites can glow. This needs C++ work, owned by the backend agents.

## 3. Starting parameters

Values from `Build_Release/hdr-poc.js` (the `params` object) and `hdr-poc-shader.js`:

| Parameter | Start value | Range (UI) | Meaning |
| --- | --- | --- | --- |
| `strength` | 2.0 | 0 to 6 | Boost gain: `lin *= 1 + strength * mask * chroma_w`. Full mask and full chroma gives 3.0x. |
| `threshold` | 0.55 | 0 to 0.95 | Linear luminance where the mask starts (`smoothstep(th, 1.0, maxc)`). |
| `saturation` | 1.15 | 0.8 to 1.6 | Saturation after boost, applied around BT.709 luma. |
| `chroma_w` | 0.5 to 1.0 | fixed | Neutral pixels get half the boost; saturated pixels get the full boost. |
| Bloom threshold | 0.85 | fixed (not built) | Linear luminance, measured before the boost. Only the brightest pixels bleed. |
| Bloom intensity | 0.30 | 0 to 1 | Additive weight of the blurred bright pass. |
| Bloom radius | 2 mip levels (1/2 and 1/4 res) | fixed | Separable 9-tap tent blur per level. Keeps the cost low. |

Bloom is a suggestion. It is not in the PoC shader yet.

## 4. Peak brightness cap

- **Cap** = `min(3.0, display headroom)`, applied as a clamp on the linear output before `linear_to_srgb`. The shader currently has no upper clamp (`lin = max(lin, 0)` only), so this must be added.
- **Display headroom** is not exposed as a number by WebGPU or CSS. Use `matchMedia('(dynamic-range: high)')` as a boolean:
  - matches: cap 3.0 (this equals the 1 + 2.0 maximum boost),
  - does not match: cap 1.0, so the boost is off and the output is SDR.
- **Why 3x.** Keeps fire and sparkle clearly brighter than white without blowing out large areas or hurting eyes in a dark game.
- **Area rule.** Boosted pixels should stay below about 5% of the frame on average in the level 1 scene. If a scene breaks this, lower `strength` before lowering the cap.

## 5. URL toggles

All values are read once at start-up. Out-of-range or non-numeric values fall back to the default and are clamped to the range. Shift+H and the on-screen sliders still change values at runtime.

| URL | Default | Effect |
| --- | --- | --- |
| `?hdr=0` | HDR on (once accepted) | Overlay not created. Output equals the no-overlay build. |
| `?hdrstrength=<0..6>` | 2.0 | Overrides `strength`. |
| `?hdrthreshold=<0..0.95>` | 0.55 | Overrides `threshold`. |
| `?hdrsat=<0.8..1.6>` | 1.15 | Overrides `saturation`. |
| `?bloom=0` | bloom on (once built) | Skips the bloom passes. |
| `?bloomintensity=<0..1>` | 0.30 | Overrides bloom intensity. |
| `?renderer=sdl` | WebGPU default (commit 41ffe49) | Selects the SDL_Renderer / WebGL2 path, used as a baseline in `tools/hdr/compare.sh`. |

Gate fix needed: `Build_Release/claw-web.html` currently enables the PoC with `has('hdr')`, so `?hdr=0` would turn it on. The check must become "present and not `0`".

## 6. Acceptance checklist

- [ ] **SDR identity.** With `?hdr=0`, screenshots of the menu and level 1 match a no-overlay build with zero differing pixels (`tools/hdr/compare.sh`, `hdr0` vs baseline).
- [ ] **Only intended elements change.** Diff of default HDR vs `hdr=0` lies inside explosions, flames, sparkle and magic. Checked by eye on three level 1 scenes.
- [ ] **No clipping artifacts.** No hard edge at the threshold boundary, no banding in gradients, no flat pure-white patches larger than a small sprite.
- [ ] **Text and UI legible.** No pixel in a text rectangle changes in the diff. Menu and HUD contrast unchanged.
- [ ] **Peak cap.** No output above the cap on an HDR display. On an SDR display, default output equals `hdr=0` output.
- [ ] **Perf budget.** Extra GPU time below 1 ms per frame versus `hdr=0`, median of 3 runs on the same scene, viewport and DPR. If timestamp queries are unavailable, record that as unmeasured; do not claim a pass.
- [ ] **No per-frame allocations.** The PoC currently allocates in `frame()`: a new `Float32Array` for uniforms, `createView()` per frame, and `getComputedStyle()` per frame in `syncLayout()`. Hoist or cache these before sign-off. The source texture is reallocated only on size change, which is allowed.
- [ ] **Failure path.** A lost device or a thrown frame leaves the SDR game visible and shows the status line. Shift+H toggles without reload.
- [ ] **Renderer parity.** Behaviour under `?renderer=sdl` is recorded (overlay on or off, and why), so the comparison is not silently one-sided.

## 7. Risks

- Banding from palettized source art amplified in linear light. Mitigation: keep `strength` at or below 2.0 until checked on device.
- Untuned values. These numbers come from the PoC and have not been checked on a real HDR display. Re-tune after the first device pass and record the new values here.
- Overlay sync. The overlay copies the game canvas per frame, so any game-side scaling or CSS transform must be mirrored (`syncLayout()` handles transform and z-index only).
