#!/usr/bin/env bash
# Capture the same game scenes under three renderer/HDR settings using Orca's
# embedded browser, so the HDR look can be compared frame by frame.
#
#   usage: tools/hdr/compare.sh <output-dir> [base-url]
#
# Variants (each gets a fresh tab and a fresh load):
#   hdr0   ?hdr=0            HDR overlay off (SDR baseline)
#   hdr    (no query)        default HDR (overlay on, once the gate allows it)
#   sdl    ?renderer=sdl     SDL_Renderer / WebGL2 path
#
# Scenes per variant: <variant>-menu.png and <variant>-level.png.
# Requires the Orca CLI (ORCA_CLI_COMMAND or `orca` on PATH), python3 for JSON
# parsing, and a dev server already running at base-url (default
# http://localhost:5180, the origin that holds CLAW.REZ in IndexedDB).
# Never run this against a shared or production build.

set -euo pipefail

if [ "$#" -lt 1 ]; then
  echo "usage: $0 <output-dir> [base-url]" >&2
  exit 2
fi

OUT=$1
BASE=${2:-${HDR_BASE:-http://localhost:5180}}
ORCA=${ORCA_CLI_COMMAND:-orca}

if ! command -v "$ORCA" >/dev/null 2>&1; then
  echo "Orca CLI not found: set ORCA_CLI_COMMAND or put orca on PATH" >&2
  exit 1
fi

mkdir -p "$OUT"
MANIFEST="$OUT/manifest.txt"
: > "$MANIFEST"

PAGE=""

# json_field <field-path-in-result> reads JSON on stdin, prints the value.
json_field() {
  python3 -I -c 'import json,sys
d=json.load(sys.stdin)
for k in sys.argv[1].split("."):
    d=d[k]
print(d)' "$1"
}

ev() {
  "$ORCA" eval --page "$PAGE" --expression "$1" 2>&1
}

wait_ms() {
  sleep "$(python3 -I -c 'import sys;print(int(sys.argv[1])/1000)' "$1")"
}

shot() {
  local label=$1 path
  path=$("$ORCA" screenshot --page "$PAGE" --json | json_field result.path)
  cp "$path" "$OUT/$label.png"
  echo "$label $(md5 -q "$OUT/$label.png" 2>/dev/null || shasum "$OUT/$label.png" | cut -d' ' -f1)" >> "$MANIFEST"
}

capture_variant() {
  local label=$1 query=$2 url
  url="$BASE/$query"
  echo "== $label: $url"

  PAGE=$("$ORCA" tab create --url "$url" --json | json_field result.browserPageId)
  wait_ms 10000

  # Drop cached service workers and caches so this load runs the current build.
  ev "(async()=>{for(const r of await navigator.serviceWorker.getRegistrations())await r.unregister();for(const k of await caches.keys())await caches.delete(k);setTimeout(()=>location.reload(),200);return 1})()" >/dev/null
  wait_ms 12000

  # Start the game (the tap-to-start overlay is needed for audio on web).
  ev "startOverlay.click();1" >/dev/null
  wait_ms 10000
  shot "$label-menu"

  # Enter four times reaches level 1, as in the scratchpad shoot.sh helper.
  for _ in 1 2 3 4; do
    "$ORCA" keypress --key Enter --page "$PAGE" >/dev/null 2>&1 || true
    wait_ms 5000
  done
  wait_ms 8000
  shot "$label-level"

  printf '%s url=%s\n' "$label" "$url" >> "$MANIFEST"
  close_tab
}

close_tab() {
  if [ -n "$PAGE" ]; then
    "$ORCA" tab close --page "$PAGE" >/dev/null 2>&1 || true
    PAGE=""
  fi
}

trap 'close_tab' EXIT

capture_variant hdr0 "?hdr=0"
capture_variant hdr ""
capture_variant sdl "?renderer=sdl"

echo "Captures written to $OUT"
cat "$MANIFEST"
