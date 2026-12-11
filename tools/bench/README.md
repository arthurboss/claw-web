# Renderer benchmark

Measures the running game page so the WebGL2 / SDL_Renderer path can be compared with a future WebGPU renderer under the same conditions.

## Run

1. Serve the game (`yarn dev`) and open it in a visible, focused browser window. Load a level and let it settle.
2. Inject the script (paste `tools/bench/bench.js` into the console, or send it with `page.evaluate` / an eval call).
3. Run:

```js
await window.clawBench.run(10)   // measure for 10 seconds; returns a JSON object
window.clawBench.startup()       // startup timings; synchronous
```

Run each renderer several times on the same scene, viewport and devicePixelRatio, and compare medians.

## What the numbers mean

`run(seconds)` returns:

| Field | Meaning |
| --- | --- |
| `seconds` | Actual measured window length. |
| `frames` | Number of `requestAnimationFrame` callbacks the game ran in the window. |
| `effectiveFps` | `frames / seconds`. Capped by the display refresh rate (see limits). |
| `rafIntervalMs` | Gap between consecutive frame callback starts: `mean`, `p50`, `p95`, `p99`, `max`. Ideal at 60 Hz is about 16.7. |
| `intervalsOver25ms` | Count of frame gaps longer than 25 ms (dropped or stalled frames). |
| `cpuMsPerFrame` | Synchronous duration of each frame callback: `mean`, `p50`, `p95`, `p99`, `max`, `total`. This is the game's own CPU cost per frame, excluding the browser's compositing and GPU work. |
| `drawCallsTotal` / `drawCallsPerFrame` | `drawArrays`, `drawElements`, and the instanced variants issued on any WebGL2 context. |
| `textureUploadsTotal` / `textureUploadsPerFrame` | `texImage2D` and `texSubImage2D` calls. |
| `timeoutsInFrame` | `setTimeout` calls made from inside a frame callback. Emscripten's `emscripten_sleep` (ASYNCIFY yield) uses `setTimeout`, so this shows frames that yielded. |
| `viewport` | Window size and devicePixelRatio, to make runs comparable. |

`startup()` returns the navigation timing (response start, DOM interactive, DOMContentLoaded, load), first paint entries, and resource timings for `openclaw.wasm`, `openclaw.js`, `openclaw.data`, `ASSETS.ZIP`, `game-init.js` and `claw-web.html` (duration, transfer and decoded sizes). It also lists any `performance` marks and measures on the page. The game sets none of its own, so those lists are empty unless a build adds them.

## How it works

- The game loop is `emscripten_set_main_loop_arg(Loop, this, 0, 1)` (`OpenClaw/Engine/GameApp/BaseGameApp.cpp:494`), which runs in `requestAnimationFrame` mode. The emscripten runner re-registers itself with `requestAnimationFrame` every frame, so wrapping the global `requestAnimationFrame` sees every game frame.
- The wrapper times each callback synchronously. Each frame is one callback, so `cpuMsPerFrame` covers the whole frame.
- Timers are restored and WebGL methods are put back on `WebGL2RenderingContext.prototype` when the run ends, even on error.

## Limits

- **vsync caps fps.** `requestAnimationFrame` runs at the display refresh rate, so `effectiveFps` tops out at 60 on a 60 Hz display (or 120/144/165 on higher-refresh screens). Compare `cpuMsPerFrame` and draw counts for renderer cost, not fps. For a headroom test, use a high-refresh display or unlocked-fps setup if one is available.
- **Yielding frames are split.** When a frame calls `emscripten_sleep` (loading screens, `RenderForcePresent` in `Util.cpp:497`, and `Util::Sleep` when `cpudelay` is set), the frame continues in a later task. `cpuMsPerFrame` then covers only the part before the yield. `timeoutsInFrame` flags this. Keep `cpudelay` at 0 for benchmarks; the console command is `cpudelay <ms>` (`CommandHandler.cpp:172`).
- **Background tabs.** Browsers throttle or pause `requestAnimationFrame` in hidden tabs. Results from a hidden window are meaningless.
- **`timeoutsInFrame` is approximate.** It counts all `setTimeout` calls made during a frame, including the game's own (for example `safeSetTimeout` in `openclaw.js`), not only yields.
- **Counts are page-wide.** Draw and upload counts include every WebGL2 context on the page, and every rAF callback is measured, not only the game's.
- **Profiler overhead.** Wrapping adds a few microseconds per call. Compare runs with the same script, not against numbers taken without it.
- **Startup is coarse.** Times come from browser navigation and resource entries. They do not separate WASM compile from instantiation or from the `openclaw.data` mount. Add `performance.mark` calls in the game for finer detail.
- **Single run is noisy.** Thermal throttling, other tabs and GC can shift results; repeat runs and compare medians.
