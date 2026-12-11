# Render inventory: OpenClaw SDL renderer surface (WASM build)

Date: 2026-12-09. Analysis only; no code or build state was changed.

Paths are relative to `OpenClaw/` unless they start with another root (for example `Build_Release/` or `scripts/`). `Engine/...` means `OpenClaw/Engine/...`.

## 0. Method and scope

- **Compiled set.** `build/CMakeFiles/openclaw.dir/build.make` is the configured Emscripten build graph. It lists 139 OpenClaw `.cpp` files. That set matches the CMakeLists tree, which I read in full. Two `.cpp` files are not compiled and touch no rendering: `Engine/Audio/WebAudioAPI.cpp` and `Engine/Util/Memory/MemoryPool.cpp`. The non-Emscripten renderer `Engine/Graphics/WebGL/WebGLRenderer.cpp` is also not compiled (see section 2).
- **Call counts.** Grep over the 139 compiled `.cpp` files, matching call tokens only. Declarations in headers were checked separately. Commented-out code is excluded where noted.
- **SDL behaviour.** Checked against the sources the build links. The compiler in `build/CMakeFiles/openclaw.dir/flags.make` is `~/emsdk/upstream/emscripten/em++`, so the ports come from the same emsdk: SDL `2.32.10` (`~/emsdk/upstream/emscripten/cache/ports/sdl2/SDL-release-2.32.10`) and SDL_ttf `2.20.2`. The emsdk SDL port is the one used; the repo does not pin a version.
- **Frequency.** `load` means init, resource load, or level load. `frame` means once per requestAnimationFrame render pass (`BaseGameApp.cpp:463`, `:494`). `tick` means once per fixed logic update (`m_fixedTimestep` = 1/60, `BaseGameApp.cpp:69`, `:243-246`). `event` means input-driven. These come from control-flow reading, not from profiling.

### Counts (compiled `.cpp`, grep-verified)

| Symbol | Call sites in compiled code | Reachable | Notes |
|---|---|---|---|
| SDL_RenderCopy | 30 | 29 | `Engine/UserInterface/HumanView.cpp:1648` is in unused `FadingLine::Render` |
| SDL_RenderCopyEx | 2 | 2 | |
| SDL_CreateTextureFromSurface | 9 | 8 | `Engine/Util/Util.cpp:470` is in unused `CreateSDLTextureFromRenderer` |
| SDL_DestroyTexture | 21 | 21 | |
| SDL_QueryTexture | 9 | 9 | |
| SDL_FreeSurface | 9 | 8 | `Util.cpp:472` (unused function) |
| SDL_SetRenderDrawColor | 7 | 6 | `Engine/Physics/PhysicsDebugDrawer.cpp:81` is debug-only |
| SDL_RenderClear | 4 | 4 | |
| SDL_RenderFillRect | 1 | 1 | Only via `RenderRectangle` (2 calls) |
| SDL_RenderDrawPoint | 1 | 0 | `PhysicsDebugDrawer::DrawPoint`, unreachable |
| SDL_RenderReadPixels | 1 | 0 | `Util.cpp:469`, unused |
| SDL_RenderPresent | 2 | 2 | `HumanView.cpp:157`, `Util.cpp:498` |
| SDL_RenderSetScale | 4 | 4 | |
| SDL_RenderGetScale | 2 | 2 | |
| SDL_RenderSetViewport | 2 | 2 | |
| SDL_SetTextureAlphaMod / ColorMod | 1 / 1 | 1 / 1 | `Engine/Scene/ActorSceneNode.cpp:76`, `:79` |
| TTF_RenderText_Blended | 2 | 2 | |
| TTF_OpenFont / TTF_CloseFont | 2 / 2 | 2 / 2 | |
| TTF_SizeText | 3 | 2 | `Console.cpp:295` is in unused constructor |
| polygonRGBA / circleRGBA | 1 / 1 | 1 / 1 | Debug-only (see section 2, gfx) |
| filledPolygonRGBA | 1 | 0 | Inside a `/* */` comment (`PhysicsDebugDrawer.cpp:52`) |
| IMG_LoadTexture | 2 | 1 | `Console.cpp:299` is in unused constructor |
| SDL_CreateRGBSurface / SDL_FillRect / SDL_SetColorKey | 3 / 3 / 1 | all live | |
| SDL_CreateRenderer / SDL_DestroyRenderer | 1 / 1 | 1 / 1 | |
| SDL_SetWindowSize / SDL_SetWindowFullscreen | 1 / 2 | 1 / 2 | Fullscreen calls only run if flags set |
| GetScale() call lines | 14 | 13 | `Engine/UserInterface/ScoreScreen/EndLevelScoreScreen.cpp:292` is in unused `GetScreenRect` helper |
| Names in OpenClaw that are never used | 0 | 0 | Grep found no `SDL_SetHint`, `SDL_HINT_`, `SDL_SetRenderTarget`, `SDL_RenderSetLogicalSize`, `SDL_RenderSetIntegerScale`, `SDL_RenderSetClipRect`, `SDL_RenderGeometry*`, `SDL_RenderDrawLine*`, `SDL_RenderDrawRect*`, `SDL_SetTextureBlendMode`, `SDL_SetTextureScaleMode`, `SDL_SetRenderDrawBlendMode`, `SDL_RenderWindowToLogical`, `SDL_RenderSetVSync` |

## 1. Premise check

**Confirmed.** All live 2D drawing goes through `SDL_Renderer`. The renderer is created unconditionally in `BaseGameApp::InitializeDisplay` (`Engine/GameApp/BaseGameApp.cpp:1013`, no `#ifdef`). On Emscripten, SDL's GLES2 driver runs on the WebGL2 context of `#canvas`. The reference output therefore includes SDL's GLES2 shader path, modified by `patch_sdl2_shaders.sh` (see CLAUDE.md).

**Correction: there is a second GL path, but it never draws.**

- `BaseGameApp.cpp:1963` calls `GraphicsAdapter::Initialize()`. That builds `GraphicsManager`, which constructs `GenericWebGLRenderer` (`Engine/Graphics/Generic/WASM/PureWebGLRenderer.cpp`), `PostProcessor`, `SpriteRenderer`, `ParticleSystem`, and `TextureManager`.
- The draw entry points have **no callers** outside `Engine/Graphics/`: `GenericWebGLRenderer::BeginFrame/EndFrame/Clear/SetViewport/RenderSprite/RenderQuad/RenderText` (lines 137, 150, 160, 167, 217, 225, 284), `GraphicsAdapter::BeginFrame/EndFrame/RenderBackground/RenderMenuItem`, and `PostProcessor` (`Engine/Graphics/WASM/PostProcessor.cpp:207`, `glClear`).
- At startup it only creates GL objects and sets global GL state: `InitializeWebGL` (lines 359-393: `glEnable(GL_DEPTH_TEST)`, `glEnable(GL_BLEND)`, `glBlendFunc`, `glClearColor`), `CreateDefaultShaders` (394), `CreateScreenQuad` (436). It does **not** create a second context. It uses SDL's current context and only checks `glGetError`.
- `Engine/Graphics/WASM/TextureManager.cpp:26-36` runs `EM_ASM` that calls `window.textureBridge.initialize()`. `Build_Release/graphics-bridge.js:58-60` then calls `Module.canvas.getContext('webgl2')`, which is the same canvas SDL uses.

## 2. Operation inventory

All paths are under `OpenClaw/`. Frequency keys are in section 0.

### 2a. Window, renderer lifecycle

| Operation | Live sites | Args that matter | Frequency |
|---|---|---|---|
| SDL_CreateWindow | `Engine/GameApp/BaseGameApp.cpp:988` | `SDL_WINDOW_SHOWN`; size from canvas (`BaseGameApp.cpp:964-975`, `EM_ASM`) or config `Size` (`Build_Release/config.xml:4`) | load |
| SDL_SetWindowFullscreen | `BaseGameApp.cpp:997`, `:1001` | `FULLSCREEN` / `FULLSCREEN_DESKTOP`; both config flags are false (`config.xml:7-8`) | load (not hit by default config) |
| SDL_GetWindowSize | `BaseGameApp.cpp:998`, `:1002`; `Engine/UserInterface/Console.cpp:333` | window px, before renderer scale | load |
| SDL_SetWindowSize | `BaseGameApp.cpp:600` (in `SetWindowSize`) | width, height; also calls `SetScale` (`:603`) | event: `Engine/Platform/Video/WASM/WasmVideoPlatform.cpp:334-338` (`OnJSResolutionChange`, scale 1.0); console `setwindowsize` at `Engine/GameApp/CommandHandler.cpp:197` takes an arbitrary scale |
| SDL_CreateRenderer | `BaseGameApp.cpp:1013` | `-1`, `SDL_RENDERER_ACCELERATED`; `PRESENTVSYNC` only if `UseVerticalSync` (config `config.xml:6` = false) | load |
| SDL_DestroyRenderer / SDL_DestroyWindow | `BaseGameApp.cpp:274-275` | | shutdown |
| SDL_GetWindowFlags | `BaseGameApp.cpp:1676` (`GetWindowFlags`) | | callers not enumerated |

### 2b. Scale and viewport

| Operation | Live sites | Args that matter | Frequency |
|---|---|---|---|
| SDL_RenderSetScale | `BaseGameApp.cpp:1020` (init, `gameOptions.scale`, config `Scale` = 1 at `config.xml:5`); `BaseGameApp.cpp:1673` (`SetScale`, called from `BaseGameApp.cpp:603` and `EndLevelScoreScreen.cpp:359`, `:382`); `UserInterface.cpp:533` (sets 1.0,1.0 at start of each menu frame); `UserInterface.cpp:619` (restores game scale at end of menu frame) | float sx, sy; menu draws at 1.0 then restores | load (1020); frame (533, 619, 382); event (603); once (359, score screen dtor) |
| SDL_RenderGetScale | `BaseGameApp.cpp:1665` (`GetScale`); `Engine/UserInterface/Console.cpp:334` (ctor) | returns float | see GetScale callers below |
| SDL_RenderSetViewport | `Engine/UserInterface/ScoreScreen/EndLevelScoreScreen.cpp:405` (rect `{offset.x, 0, 640*s, 480*s}`), `:410` (NULL reset) | int rect. SDL floors the scaled rect (`SDL_render.c:2419-2421`, `:366-369`) | frame (score screen only) |

**GetScale() callers** (14 call lines; `BaseGameApp.cpp:1660` is the definition):

- `Engine/GameApp/BaseGameLogic.cpp:328` (level load, loading screen geometry). Load.
- `Engine/Scene/HUDSceneNode.cpp:30`. Frame, per HUD actor.
- `Engine/Scene/SceneNodes.cpp:439` (camera ctor, load); `:461` (`SetViewPosition`, frame).
- `Engine/UserInterface/GameHUD.cpp:89` (frame), `:167` (frame, boss bar), `:269` (`UpdateCameraPosition`, tick).
- `Engine/UserInterface/HumanView.cpp:1381` (fade start, once).
- `Engine/UserInterface/UserInterface.cpp:121` (`GetScreenRect`, used at page background `:949`, frame).
- `Engine/UserInterface/ScoreScreen/EndLevelScoreScreen.cpp:752` (init, once); `:292` (unused helper, dead).
- `Engine/Util/Converters.h:1391` (HUD element creation, load).

### 2c. Clear, fill, present

| Operation | Live sites | Args that matter | Frequency |
|---|---|---|---|
| SDL_SetRenderDrawColor | `Engine/GameApp/BaseGameLogic.cpp:243` (loading); `Engine/UserInterface/HumanView.cpp:95` (frame); `Engine/UserInterface/UserInterface.cpp:555` (frame, main menu only); `Engine/UserInterface/ScoreScreen/EndLevelScoreScreen.cpp:385` (frame); `Engine/UserInterface/Console.cpp:48`, `:52` (inside `RenderRectangle`) | `(0,0,0,255)`, or the fill colour | load; frame; frame while console visible |
| SDL_GetRenderDrawColor | `Engine/UserInterface/Console.cpp:46` | saves draw colour, restored at `:52` | frame while console visible |
| SDL_RenderClear | `BaseGameLogic.cpp:244` (loading); `HumanView.cpp:97` (frame); `UserInterface.cpp:556` (frame, main menu, not ingame menu); `EndLevelScoreScreen.cpp:386` (frame) | black. Clears the whole target, not the viewport: the GLES2 clear disables the scissor and calls `glClear` (`SDL_render_gles2.c:1240-1260`) | load; frame |
| SDL_RenderFillRect | `Engine/UserInterface/Console.cpp:49` (in `RenderRectangle`) | opaque colours: `COLOR_BLACK_LIGHTER` (30,30,30,255), `COLOR_RED`. Draw blend is default NONE. Calls at `Console.cpp:554` (console background, no texture) and `:602` (red separator) | frame while console visible |
| SDL_RenderPresent | `Engine/UserInterface/HumanView.cpp:157` (once per frame unless `m_bPostponeRenderPresent`, which is true during fades at `HumanView.cpp:1389` and `:1686`); `Util.cpp:498` via `RenderForcePresent` (`Util.cpp:497-502`), called from `BaseGameLogic.cpp:304` (load, per progress step), `HumanView.cpp:1519` (tick, death fade), `HumanView.cpp:1798` (tick, teleport fade) | `RenderForcePresent` also calls `emscripten_sleep(0)` (`Util.cpp:501`), which yields to the browser | frame; load; tick during fades |

### 2d. Texture draws

| Operation | Live sites | Args that matter | Frequency |
|---|---|---|---|
| SDL_RenderCopy (30 sites, 29 live) | `BaseGameLogic.cpp:284` (bg, src+dst rect), `:301`, `:302` (progress bars, NULL src); `Console.cpp:38` (`RenderText`, NULL src), `:156` (`ConsoleText::Render`, NULL src), `:595` (console bg tile, src rect); `EndLevelScoreScreen.cpp:396` (bg, src+dst); `GameHUD.cpp:98`, `:112`, `:126`, `:140`, `:150` (digit groups, NULL src), `:160` (position text), `:177` (boss bar); `HumanView.cpp:152` (cursor, NULL src), `:1496`, `:1501`, `:1507`, `:1512` (death fade rects, NULL src), `:1788`, `:1793` (teleport fade rects); `Engine/Scene/TilePlaneSceneNode.cpp:100` (tiles, NULL src); `UserInterface.cpp:583` (menu bg, dst), `:588` (ingame bg, NULL,NULL), `:611` (claw, NULL src), `:955` (page bg, src+dst), `:986`, `:987` (coins, NULL src), `:1652` (menu item images, NULL src) | all rotation 0, flip none. Dst rects are ints built from float math with `(int)` casts; src rect only in `Console.cpp:595`, `UserInterface.cpp:955`, `EndLevelScoreScreen.cpp:396`, `BaseGameLogic.cpp:284` | load (`BaseGameLogic.cpp:284-302`); frame (menu, HUD, cursor, score screen, console, tiles); tick (death and teleport fades, `HumanView.cpp:1496-1793`) |
| SDL_RenderCopyEx (2) | `Engine/Scene/ActorSceneNode.cpp:82` (flip H if `IsMirrored()`, angle 0, center NULL, NULL src); `Engine/Scene/HUDSceneNode.cpp:72` (same, for HUD actors) | flip H or none. Alpha and colour come from texture state (next rows) | frame, per drawn actor, after culling (`ActorSceneNode.cpp:68-72`) |
| SDL_SetTextureAlphaMod | `Engine/Scene/ActorSceneNode.cpp:76` | `arc->GetAlpha()` (0-255). Sticky: never restored | frame, per actor |
| SDL_SetTextureColorMod | `Engine/Scene/ActorSceneNode.cpp:79` | `arc->GetColorMod()` r,g,b. Sticky: never restored | frame, per actor |
| SDL_SetTextureBlendMode / SDL_SetTextureScaleMode | none | Blend comes from the surface at creation (`SDL_render.c:1536-1549`). Scale mode is NEAREST by default (`SDL_render.c:1277-1281`, `:1333`) | n/a |

### 2e. Texture creation, destruction, query, CPU surfaces

| Operation | Live sites | Args that matter | Frequency |
|---|---|---|---|
| SDL_CreateTextureFromSurface (9, 8 live) | `Engine/Graphics2D/Image.cpp:101` (PID texels, via `PidLoader.cpp:39`); `:138` (PCX, `PcxLoader.cpp:17`); `:171` (PNG, `PngLoader.cpp:17`); `:198` (solid colour, `RenderComponent.cpp:623`); `Engine/Util/Util.cpp:480` (4-arg rect); `Util.cpp:490` (alpha rect, `UserInterface.cpp:719`); `Engine/UserInterface/Console.cpp:20` (TTF text); `GameHUD.cpp:278` (position text). Dead: `Util.cpp:470` | surface alpha mask decides BLEND vs NONE (see section 3) | load (Image, Util 480/490); frame (Console.cpp:20 via RenderText); tick (GameHUD.cpp:278, Util 480 via fades and boss bar) |
| SDL_DestroyTexture (21) | `BaseGameLogic.cpp:306`, `:307`; `Image.cpp:30` (dtor), `:152`, `:185`, `:213` (error paths); `Console.cpp:39` (`RenderText`), `:134` (`ConsoleText` dtor), `:366` (Console dtor); `GameHUD.cpp:45`, `:46` (dtor), `:260` (position text, replaced each tick), `:312`, `:322`, `:333` (boss bar); `HumanView.cpp:1514`-`1517`, `:1795`, `:1796` (fade rects) | | load; frame (Console.cpp:39); tick (GameHUD.cpp:260, HumanView fades) |
| SDL_QueryTexture (9) | `Image.cpp:24`, `:248` (load); `Console.cpp:29` (`GetRenderRectFromTexture`, per RenderText), `:559` (console bg, frame); `GameHUD.cpp:157`, `:174` (frame); `UserInterface.cpp:1590`, `:1622` (slider, event); `:2175` (`GetMenuItemRect`, frame, called from `ScreenElementMenuPage::VOnRender` at `UserInterface.cpp:942`) | sizes only | load; frame; event |
| SDL_FreeSurface (9, 8 live) | `Image.cpp:104`, `:139`, `:172`, `:200`; `Util.cpp:482`, `:492`; `Console.cpp:21`; `GameHUD.cpp:279`. Dead: `Util.cpp:472` | | same as creator |
| SDL_CreateRGBSurface (3) | `Image.cpp:196` (solid colour); `Util.cpp:463` (wrapper, endian masks at `Util.cpp:450-461`: little-endian R=0xff, G=0xff00, B=0xff0000, A=0xff000000); `Util.cpp:478` (4-arg, masks 0) | masks decide format. Masks 0 at 32 bpp gives `SDL_PIXELFORMAT_RGB888` (`SDL_pixels.c` case 32), no alpha | load |
| SDL_FillRect (3) | `Image.cpp:197`; `Util.cpp:479`, `:489` | | load |
| SDL_MapRGB / SDL_MapRGBA | `Image.cpp:98` (per PID texel, in `GetTextureFromPid`, `Image.cpp:79-105`), `:135`, `:197`; `Util.cpp:479`, `:489` | | load |
| SDL_SetColorKey | `Image.cpp:135` (only when `useColorKey`) | colour `{255,0,132}`, used only for cursor frames (`HumanView.cpp:123`) | load |
| SDL_RWFromMem / IMG_LoadPCX_RW / IMG_LoadPNG_RW | `Image.cpp:124-125`, `:162-163` | | load |
| IMG_LoadTexture | `Console.cpp:350` (live ctor, `HumanView.cpp:49`) | | load |

### 2f. Text (SDL_ttf 2.20.2)

| Operation | Live sites | Args that matter | Frequency |
|---|---|---|---|
| TTF_Init | `BaseGameApp.cpp:1127` | | load |
| TTF_OpenFont | `BaseGameApp.cpp:1132` (HUD/console font: config `ConsoleFont`, `Build_Release/config.xml:23`, `clacon.ttf`, size 20); `Console.cpp:347` (console config font) | | load |
| TTF_CloseFont | `BaseGameApp.cpp:281`; `Console.cpp:370` | | shutdown |
| TTF_SizeText | `Console.cpp:215` (`ConsoleLine::GetLinePixelWidth`); `:356` (config ctor) | | load; event (on command commit) |
| TTF_FontHeight | `Console.cpp:197` (`ConsoleLine` ctor) | | load; event |
| TTF_RenderText_Blended (2) | `Console.cpp:19` (`GetTextureFromTtfText`, used by `RenderText` at `:34-39` for the prompt and the current command at `:623-630`, and by `ConsoleText::Init` at `:139-143`); `GameHUD.cpp:277` (position text) | white or console colour, ARGB8888 surface, then `SDL_CreateTextureFromSurface` | frame (console); tick (`GameHUD.cpp:277`, every logic tick while `showPosition`) |

Hinting is SDL_ttf's default (`SDL_ttf.c:1858` `FT_LOAD_TARGET_NORMAL`, `:2096` `FT_LOAD_DEFAULT`). The game never sets hinting or style. `TTF_SetFontStyle` appears only in the unused `WebGL/WebGLRenderer.cpp:323-326`.

### 2g. gfx primitives (SDL2_gfx) — debug only

| Operation | Live sites | Args that matter | Frequency |
|---|---|---|---|
| polygonRGBA | `Engine/Physics/PhysicsDebugDrawer.cpp:32` (`DrawPolygon`) | RGBA scaled by 255, not antialiased | frame, per Box2D polygon, only if `showPhysicsDebug` (`ClawPhysics.cpp:908`; default false at `BaseGameApp.h:113`; toggled by console `PhysicsDebug`, `CommandHandler.cpp:82`) |
| circleRGBA | `PhysicsDebugDrawer.cpp:61` (`DrawCircle`) | same gating | same |
| filledPolygonRGBA | none live (`PhysicsDebugDrawer.cpp:52` is in a comment) | | |
| SDL_RenderDrawPoint / SetRenderDrawColor | `PhysicsDebugDrawer.cpp:81`, `:83` (`DrawPoint`) | | unreachable: the drawer sets only `e_shapeBit` (`PhysicsDebugDrawer.cpp:12`), so Box2D never calls `DrawPoint`. `DrawSegment` and `DrawTransform` are empty (`PhysicsDebugDrawer.cpp:69`, `:74`) |

### 2h. Direct GL and JS canvas access

| Where | What | Frequency |
|---|---|---|
| `Engine/Graphics/Generic/WASM/PureWebGLRenderer.cpp` (`GenericWebGLRenderer`) | Init, shaders, screen quad, GL state, texture upload (`CreateWebGLTexture` 512, `CompileShader` 543, `CreateShaderProgram` 572). Draw entries have no callers (section 1) | startup only |
| `Engine/Graphics/WASM/PostProcessFramebuffer.cpp`, `PostProcessShader.cpp`, `PostProcessor.cpp:207` | FBO, post-process program, `glClear` | startup; no draw callers |
| `Engine/Graphics/WASM/TextureManager.cpp:26-36` | `EM_ASM` calling `window.textureBridge.initialize()` | startup |
| `Build_Release/graphics-bridge.js:58-60` | `Module.canvas.getContext('webgl2')` | startup |
| `Build_Release/claw-web.html:679-688` | Patches `HTMLCanvasElement.prototype.getContext` for WebGL only when `?hdr` is present, and loads `hdr-poc.js` | startup, opt-in |

### 2i. Readback

- `SDL_RenderReadPixels`: only in `Util.cpp:466-474` (`CreateSDLTextureFromRenderer`). Its only reference is the declaration in `Util.h:37`. **Dead.**

### 2j. Dead and uncompiled code

| Code | Location | Why it is dead |
|---|---|---|
| SDL_Renderer-based GL renderer `WebGLRenderer` | `Engine/Graphics/WebGL/WebGLRenderer.{h,cpp}` (uses `SDL_CreateRenderer` at `.cpp:37`, `RenderTexture` at `:267-289`, `CreateTextTexture` at `:311-341`, `SDL_RenderPresent` at `:200`) | Not compiled. Only referenced from the non-Emscripten branch of `Engine/Graphics/CMakeLists.txt` and `GraphicsManager.cpp:13`. Excluded from my grep counts |
| WebGPU renderer | `Engine/Graphics/CMakeLists.txt` non-Emscripten branch lists `WebGPU/WebGPURenderer.{h,cpp}` | Those files do not exist. The non-Emscripten configure would fail. Not compiled for WASM |
| `Util::CreateSDLTextureFromRenderer` | `Engine/Util/Util.cpp:466-474` (+ `Util.h:37`) | No callers. Only use of `SDL_RenderReadPixels` |
| Console ctor `Console(uint16_t, uint16_t, TTF_Font*, SDL_Renderer*, const char*)` | `Engine/UserInterface/Console.cpp:273-300` (incl. `TTF_SizeText` `:295`, `IMG_LoadTexture` `:299`) | Only reference is commented out at `Engine/UserInterface/HumanView.cpp:46` |
| `FadingLine::Render` | `Engine/UserInterface/HumanView.cpp:1615-1651` (incl. `SDL_RenderCopy` `:1648`) | No callers. The teleport fade's `m_Lines` loop is commented out (`HumanView.cpp:1727-1745`) |
| `ScreenElementScoreScreen` `GetScreenRect` helper | `Engine/UserInterface/ScoreScreen/EndLevelScoreScreen.cpp:289-295` | No callers |
| `PhysicsDebugDrawer::DrawPoint`, `DrawSegment`, `DrawTransform` | `Engine/Physics/PhysicsDebugDrawer.cpp:79-84`; `DrawSegment` `:69` and `DrawTransform` `:74` are empty | Unreachable (flag set only to `e_shapeBit`, `:12`) |
| Filled polygon in debug drawer | `PhysicsDebugDrawer.cpp:41-53` (comment) | Commented out |
| Death-fade commented render call | `Engine/UserInterface/HumanView.cpp:1474-1476` | Commented out |
| `GraphicsAdapter::RenderBackground`, `RenderMenuItem`, `BeginFrame`, `EndFrame` | `Engine/Graphics/GraphicsAdapter.cpp` | Compiled but never called |
| GL draw entry points and `PostProcessor` render | see 2h | Compiled but never called |

## 3. Renderer state relied on implicitly

1. **Renderer scale (float).** Initialised from config `Scale` = 1 (`config.xml:5`). Changed by `SetWindowSize` (`BaseGameApp.cpp:603`), the menu (`UserInterface.cpp:533`, `:619`, set to 1.0 then restored), and the score screen (`EndLevelScoreScreen.cpp:382`, uniform `windowH/480`). Game code reads it through `GetScale()` and divides coordinates by it. SDL stores it as a float (`SDL_render.c:2565-2571`).
2. **How SDL applies scale.** GLES2 multiplies vertex positions by the float scale (`SDL_render_gles2.c:865-866`, `:904-905`). The projection uses the integer viewport size (`:932-940`). Destination rects are converted from int to float in `SDL_RenderCopy` (`SDL_render.c:3426-3438`). SDL adds no integer snapping of its own. Any integer truncation is in game code.
3. **Viewport.** Default is the whole output. Set only in the score screen (`EndLevelScoreScreen.cpp:405`, reset at `:410`). SDL computes `viewport = (double)rect * scale` and then `SDL_floor`s it into an int rect (`SDL_render.c:2419-2421`, `:366-369`).
4. **Clip.** No clip rect is ever set. `SDL_RenderClear` disables the scissor and clears the whole target, so clears ignore the viewport (`SDL_render_gles2.c:1240-1260`).
5. **Draw colour.** Starts at SDL's default. Only `Clear` and `FillRect` read it. Every clear site sets `(0,0,0,255)` first. `RenderRectangle` restores the previous colour (`Console.cpp:46-52`).
6. **Draw blend mode.** Never set. Default is NONE, so `FillRect` overwrites the destination and ignores the colour's alpha. The console colours are opaque (`Console.h:11-16`), so this has no visible effect today.
7. **Texture blend mode.** Set from the surface when the texture is created: `SDL_BLENDMODE_BLEND` when the surface has an alpha mask (`SDL_surface.c:175-177`, `SDL_render.c:1536-1549`), otherwise NONE (zero-initialised). Texture sources:
   - PID images (`Image.cpp:79-105`) use the endian-dependent wrapper masks (`Util.cpp:450-461`), which include alpha. So BLEND.
   - PNG images (`Image.cpp:162-172`) with alpha. BLEND.
   - PCX with colour key (`Image.cpp:135-138`): SDL promotes to ARGB (`SDL_render.c:1418-1437`) and sets BLEND (`:1546`).
   - `Util::CreateSDLTextureRect` 4-arg (`Util.cpp:476-483`, used for fades and loading bars): masks 0 gives RGB888, so NONE.
   - Alpha `Util::CreateSDLTextureRect` (`Util.cpp:486-492`, ingame menu background at alpha 127, `UserInterface.cpp:719`): BLEND.
8. **Texture alpha and colour mod.** Persistent per-texture state. Actors set it every draw (`ActorSceneNode.cpp:76`, `:79`) and nothing resets it. If an actor's `Image` is shared with a UI or HUD draw, that draw inherits the mods. Whether any shared path exists is open (section 6).
9. **Texture scale mode.** NEAREST, from the hint being unset (`SDL_render.c:1277-1281`, stored at creation `:1333`). The GLES2 driver uses `GL_NEAREST` for both min and mag (`SDL_render_gles2.c:1476`, `:1510-1537`). No mipmaps.
10. **Pixel formats.** `SDL_CreateTextureFromSurface` picks the first texture format in the driver list that matches the alpha need (`SDL_render.c:1460-1470`). On little-endian, the `Util` masks give R,G,B,A byte order in memory.
11. **Coordinate rounding in game code.** Almost every destination rect is built from `(int)` casts of float positions and scales: `UserInterface.cpp:583-611`, `:955-987`, `:1652`; `GameHUD.cpp:98-177`; `EndLevelScoreScreen.cpp:396`; `Engine/Util/Converters.h:1391`. The loading screen and fades build rects from int math (`BaseGameLogic.cpp:231-307`, `HumanView.cpp:1468-1521`).
12. **Presentation cadence.** One `Present` per rAF frame (`BaseGameApp.cpp:463`, `HumanView.cpp:157`). Extra presents during loading (per ~1% progress, `BaseGameLogic.cpp:471`), and during fades on logic ticks (`HumanView.cpp:1519`, `:1798`). `HumanView::VOnRender` returns early when `m_bRendering` is false (`HumanView.cpp:83`, cleared during fades). The `m_LastDraw` early-out at `HumanView.cpp:78` compares against a member that is never written or initialised (`HumanView.h:106`). Treat it as indeterminate and dead for reasoning.
13. **Vsync.** Off by default (`config.xml:6`), so no `PRESENTVSYNC` flag.
14. **Draw order.** Painter's order. Screen elements are sorted each frame (`HumanView.cpp:100`), then scene render passes run (`Scene.cpp:34-44`).
15. **Hints.** None set anywhere in C++ or in repo JS/HTML (the only hits are `spikes/webgpu-hdr`). Defaults apply: scale quality nearest.

## 4. Proposed minimal interface

Covers only the operations in section 2 that are live. It omits dead paths (`ReadPixels`, `DrawPoint`), unused features (render target, logical size, clip, blend setters, hints), and text rasterisation (kept on the CPU via SDL_ttf, which feeds `CreateTexture`).

```cpp
// RenderBackend.h: the complete set of renderer operations OpenClaw uses today.
#pragma once
#include <cstdint>

struct RBRect  { int x, y, w, h; };       // same meaning as SDL_Rect, so call sites port 1:1
struct RBColor { uint8_t r, g, b, a; };
using RBTexture = uint32_t;               // 0 = none

enum class RBBlend : uint8_t { None, Alpha };   // None = SDL_BLENDMODE_NONE; Alpha = SDL_BLENDMODE_BLEND
enum class RBFlip  : uint8_t { None, Horizontal };

class RenderBackend {
public:
    virtual ~RenderBackend() = default;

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

    // Debug overlay only (PhysicsDebugDrawer, gated by showPhysicsDebug). Drop with the overlay.
    virtual void PolygonOutline(const int16_t* xs, const int16_t* ys, int n, RBColor c) = 0;
    virtual void CircleOutline(int cx, int cy, int radius, RBColor c) = 0;
};
```

Callers map one-to-one onto these methods: `SDL_RenderCopy` and `SDL_RenderCopyEx` to `Copy` with `RBFlip`; the `SDL_Texture*` argument to `RBTexture`; the `SDL_Renderer*` parameters in `Scene`, `HumanView`, `Console`, and the UI classes to a `RenderBackend&`.

## 5. Hardest parts and risks for pixel parity

1. **The reference is the current build, not the spec.** The golden output includes SDL's GLES2 shader path with `patch_sdl2_shaders.sh` applied. Capture golden frames from the current build before touching anything. Otherwise the target is undefined.
2. **Float32 scale versus game double math.** SDL multiplies by a float scale (`SDL_render_gles2.c:865-905`). Game code computes in double (`g_MenuScale`, `UserInterface.cpp:406`; `EndLevelScoreScreen.cpp:369-412`) and truncates with `(int)`. The new backend must multiply in float32 and floor viewports exactly as SDL does. Do not change the game's arithmetic. A backend that uses double or rounds instead of floors will shift pixels at non-integer scales, which appear whenever the window height is not a multiple of 480.
3. **Nearest sampling at fractional scale.** SDL draws textured quads with float edges and nearest sampling. A WebGPU rasteriser with different pixel-centre, fill, or sampler conventions can move every sprite edge by a texel. Only golden frames at several fractional scales can prove parity.
4. **Colour pipeline and canvas alpha.** SDL's WebGL2 canvas and the default WebGPU canvas differ in format (`rgba8unorm` / `bgra8unorm`) and in alpha mode (`premultipliedAlpha`, `alphaMode`). BLEND edges and the 127-alpha ingame menu depend on how the canvas composites with the page. Confirm the attributes SDL's context uses; not traced here.
5. **Blend and mod maths.** SDL applies colour and alpha mods in the shader in float with 8-bit output. BLEND uses `SRC_ALPHA` / `ONE_MINUS_SRC_ALPHA` factors (`SDL_render_gles2.c:323-383`; blend factors per SDL docs, not traced row by row). Matching rounding is required for actor alpha, actor colour mods, and the 127-alpha menu background.
6. **Sticky texture mods.** Actor mods persist on the texture. If the new backend makes them per-draw, any shared texture changes behaviour. If it keeps them sticky, the bug stays. Either way the decision must be explicit (section 6).
7. **Clear ignores viewport.** `EndLevelScoreScreen.cpp:385-386` clears before the viewport is set at `:405`. A backend that scissors clears to the viewport breaks the score screen's letterbox.
8. **FillRect with NONE.** Console background and separator write opaque colours, so overwrite and blend look the same today. A new backend must still honour `RBBlend::None` if any future colour is non-opaque.
9. **TTF stays on the CPU.** SDL_ttf (FreeType, hinting `FT_LOAD_TARGET_NORMAL`) must keep producing the glyphs, or every text pixel changes. Feed its ARGB8888 output to `CreateTexture`. Console text and the position HUD are rebuilt every frame or tick. Caching is pixel-neutral only if the key includes text, colour, and font.
10. **Present cadence.** `RenderForcePresent` presents mid-frame and yields (`Util.cpp:501`). Fades present on logic ticks, not rAF. A WebGPU backend must present complete frames on each call and keep the same cadence, or partial frames will show.
11. **Canvas ownership and JS.** WebGPU needs `getContext('webgpu')` on `#canvas`. SDL owns the WebGL2 context there, and `TextureManager.cpp:26-36`, `graphics-bridge.js:58-60`, and `claw-web.html:679-688` all touch it. Removing SDL means removing or migrating these, or they fail at startup.
12. **Resize and fractional scale.** `SetWindowSize` runs on canvas resize (`WasmVideoPlatform.cpp:334-338`) and on the console `setwindowsize` command with any scale (`CommandHandler.cpp:197`). The backend must rebuild its swapchain and handle fractional scales.
13. **Debug gfx primitives.** `polygonRGBA` and `circleRGBA` are integer, non-antialiased SDL2_gfx rasterisers. Reproducing them on the GPU is not pixel-identical. Either port the gfx code to CPU into a texture or drop the overlay from the parity scope. Default is off.
14. **Init-time GL state leaks during migration.** `InitializeWebGL` sets depth test, blend, and clear colour on the shared context (`PureWebGLRenderer.cpp:380-388`). If both paths coexist during migration, that state can leak into SDL draws. Remove the init path in the same change as the SDL removal.
15. **Repo hazards.** Two classes named `PureWebGLRenderer` exist (`Engine/Graphics/WASM/` and `Engine/Graphics/Generic/WASM/`). The non-Emscripten CMake branch references missing WebGPU sources. Neither affects WASM output, but both will block a native build.

**Validation.** There are no automated tests (CLAUDE.md). Parity needs a golden-frame harness on a pinned browser and GPU, because float32 raster output can vary across drivers. Suggested cases: main menu at 640x480 and 1281x720 (config `Size`) and a fractional size such as 1000x700; in-level with actors and tiles; console open; death fade; teleport fade; loading screen; score screen (viewport); physics debug on; resize mid-run. Frame-hash each case before and after.

## 6. Not determined, and caveats

- **No runtime capture.** Frequencies and call counts come from reading control flow and grep, not from running the game or profiling. Per-frame actor, tile, and digit counts depend on level content and were not measured.
- **GetScale and GetWindowFlags callers.** Only the 14 `GetScale()` lines were enumerated. `GetWindowFlags` callers were not traced.
- **Texture sharing.** Whether an actor's `Image` (from `ResourceCache`, keyed by path) is ever returned to a UI or HUD draw was not determined. This decides whether sticky mods can leak between draws.
- **SDL present path on Emscripten.** `Util.cpp:500` says `SDL_RenderPresent` "does nothing". I did not trace SDL's Emscripten present, so that comment is unverified.
- **SDL GLES2 blend table.** The exact factor mapping (`SDL_render_gles2.c:323-383`) was not traced row by row. BLEND semantics are stated from SDL's documented blend mode.
- **Canvas context attributes.** The alpha and premultiplied attributes that SDL's WebGL2 context is created with were not checked.
- **Console font source.** `ConsoleConfig.fontPath` (used in `Console.cpp:347`) was not traced to its XML element. The HUD uses `ConsoleFont` (`config.xml:23`).
- **`ConsoleText` copy behaviour.** `ConsoleLine::Render` iterates `for (ConsoleText text : _texts)` by value (`Console.cpp:254`), so each copy creates a texture via `ConsoleText::Render` (`:156`) and destroys it when the loop variable goes out of scope. The originals never receive a texture, so there is no dangling pointer. This is from reading only.
- **Unused TTF text in `HumanView` fades.** `m_pFadingTexture` (`HumanView.cpp:1700`) is created and never destroyed (`HumanView.h:250`). This leaks one texture per teleport. Pixel-neutral.
- **Not inspected.** `Build_Release/hdr-poc*.js` and `spikes/webgpu-hdr/` were not read. They are relevant to the proposed WebGPU work.
- **emsdk port versions.** SDL 2.32.10 and SDL_ttf 2.20.2 are taken from the emsdk ports directory. The sdl2_gfx port version was not checked; it only affects the debug overlay.
- **`RenderComponent.cpp:623`** (`CreateImageFromColor`) was not traced for when it runs; it is treated as load-time.
