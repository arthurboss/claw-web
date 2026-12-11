# HDR comparison captures

Captures the same game scenes with HDR off, default HDR, and the SDL renderer, so the HDR look can be checked against the acceptance list in `docs/superpowers/specs/2026-12-09-hdr-look-design.md`.

## Files

- `compare.sh`: drives Orca's embedded browser and writes PNGs plus `manifest.txt` to an output directory.

## Procedure

1. Start the dev server yourself, on the port you choose. The default base URL is `http://localhost:5180`, which is the origin that holds `CLAW.REZ` in IndexedDB. Use another port if 5180 is taken, and pass it as the second argument.
2. Make sure `CLAW.REZ` is already uploaded for that origin. The script does not upload it.
3. Keep the Orca window focused and visible. Background tabs throttle `requestAnimationFrame`, and captures taken then are not usable.
4. Run:

   ```bash
   tools/hdr/compare.sh "$SCRATCH/hdr-compare-$(date +%H%M%S)" http://localhost:5180
   ```

   `$SCRATCH` should be a scratch directory outside the repo (the session scratchpad is fine).
5. Read `manifest.txt`. Each line has a label (`hdr0-menu`, `hdr-level`, and so on) and an md5 for the PNG.

## What the script does

For each variant (`hdr0` = `?hdr=0`, `hdr` = no query, `sdl` = `?renderer=sdl`):

1. Opens a new tab with `orca tab create --url`, then waits about 10 s for load.
2. Unregisters service workers and deletes caches for the origin, then reloads. This avoids a stale `openclaw.wasm` / loader pair. It affects only the origin you pass.
3. Clicks `#startOverlay` (the tap-to-start overlay), waits, and captures the menu.
4. Presses Enter four times to reach level 1, waits, and captures the level.
5. Closes the tab.

Timings are fixed sleeps. If a capture shows the menu when you expected a level, raise the waits in `capture_variant`.

## Comparing the results

- `hdr0` against a no-overlay build of the same commit must be byte-identical (acceptance: SDR identity). Compare the md5 values or run `cmp`.
- Use `cmp -l` or a pixel diff (for example, a short Python script run with `python3 -I`) to find the changed pixels between `hdr0` and `hdr`. Changed pixels should fall in flames, explosions, sparkle or magic, and no text rectangle should change.
- `sdl` is a baseline for the renderer, not for HDR. Record whether the overlay appears on that path.

## Checks done on this script

- `bash -n tools/hdr/compare.sh` passes. It has not been run against the live build. Run it on your own dev server only.

## Limits

- Orca screenshots are in CSS pixels at the viewport size. They are not HDR captures: the PNG is SDR, so the screenshot shows the tone-mapped result on the capture display, not the extended range. Judge HDR highlights on a real HDR display as well.
- Fixed sleeps are a rough sync. Use a steady, focused window and repeat the run before trusting a difference.
- The script does not measure GPU time. Use the perf checks in the spec, not these PNGs, for the 1 ms budget.
