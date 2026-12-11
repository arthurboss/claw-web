#!/usr/bin/env bash
# Build the WebGPU HDR spike into spikes/webgpu-hdr/out/.
# Requires Emscripten 7.0.4 (sourced from the repo's emsdk, or EMSDK_ENV=/abs/path/emsdk_env.sh).
set -euo pipefail

HERE="$(cd "$(dirname "$0")" && pwd)"
REPO="$(cd "$HERE/../.." && pwd)"
EMSDK_ENV="${EMSDK_ENV:-$REPO/emsdk/emsdk_env.sh}"

if [ ! -f "$EMSDK_ENV" ]; then
  echo "error: emsdk_env.sh not found at $EMSDK_ENV (set EMSDK_ENV)" >&2
  exit 1
fi
# shellcheck disable=SC1090
source "$EMSDK_ENV" >/dev/null

OUT="$HERE/out"
mkdir -p "$OUT"

# emdawnwebgpu is C++ only: must use em++ and pass --use-port at compile and link.
em++ "$HERE/main.cpp" \
  -std=c++17 -O2 -Wall -Wextra \
  --use-port=emdawnwebgpu \
  --closure=1 \
  -o "$OUT/spike.js"

cp "$HERE/index.html" "$OUT/index.html"
echo "built: $OUT/index.html (+ spike.js, spike.wasm)"
