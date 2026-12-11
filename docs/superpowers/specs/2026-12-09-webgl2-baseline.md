# WebGL2 baseline (SDL_Renderer), 2026-12-09

Build: master 4ce5bdc plus uncommitted HDR POC (not active). Orca browser, 1639x703 viewport, DPR 2, level 1 start, character idle.
Tool: tools/bench/bench.js, 15 s runs.

| Scene | CPU ms per rendered frame | WebGL draw calls per rendered frame |
|---|---|---|
| Main menu | about 0.2 | about 11 |
| Level 1 | about 6-8 | about 160 |

Per-rendered-frame values are derived from p95 CPU time and total draws / long intervals, because most rAF callbacks do no work.

Not valid from this run: fps and frame intervals. Orca's browser delivered rAF callbacks in bursts (about 80 ms apart, sometimes 1 s). Measure fps in a focused foreground window before comparing renderers.

## Rerun with steady frame delivery: SDL vs WebGPU

Same day, level 1 idle, two 15 s runs each, steady rAF (no interval over 25 ms). Supersedes the CPU figures above.

| Renderer | CPU ms mean | p95 | p99 | Total CPU ms in 15 s |
|---|---|---|---|---|
| SDL (WebGL2) | 0.39-0.40 | 2.45-2.51 | 3.48-3.49 | 2110-2162 |
| WebGPU | 0.40-0.43 | 2.54-2.68 | 3.45-3.54 | 2135-2292 |

No meaningful CPU difference. GPU time is not measured.
