#!/usr/bin/env bash
# Build the WebGPURenderBackend test page into spikes/webgpu-backend/out/.
# Requires Emscripten 7.0.4. Uses $EMSDK_ENV if set, else the repo's emsdk/, else ~/emsdk/.
set -euo pipefail

HERE="$(cd "$(dirname "$0")" && pwd)"
REPO="$(cd "$HERE/../.." && pwd)"
BACKEND="$REPO/OpenClaw/Engine/Graphics/Backend"

if [ -n "${EMSDK_ENV:-}" ]; then
  EMSDK_ENV_FILE="$EMSDK_ENV"
elif [ -f "$REPO/emsdk/emsdk_env.sh" ]; then
  EMSDK_ENV_FILE="$REPO/emsdk/emsdk_env.sh"
else
  EMSDK_ENV_FILE="$HOME/emsdk/emsdk_env.sh"
fi
if [ ! -f "$EMSDK_ENV_FILE" ]; then
  echo "error: emsdk_env.sh not found at $EMSDK_ENV_FILE (set EMSDK_ENV)" >&2
  exit 1
fi
# shellcheck disable=SC1090
source "$EMSDK_ENV_FILE" >/dev/null

OUT="$HERE/out"
mkdir -p "$OUT"

# ASYNCIFY is required: Init() waits for the adapter and device with emscripten_sleep.
# emdawnwebgpu is C++ only: build and link with em++ and pass --use-port.
em++ "$HERE/main.cpp" "$BACKEND/WebGPURenderBackend.cpp" \
  -std=c++17 -O2 -Wall -Wextra \
  -I"$BACKEND" \
  --use-port=emdawnwebgpu \
  -sASYNCIFY \
  -o "$OUT/backend_test.js"

cp "$HERE/index.html" "$OUT/index.html"
echo "built: $OUT/index.html (+ backend_test.js, backend_test.wasm)"
